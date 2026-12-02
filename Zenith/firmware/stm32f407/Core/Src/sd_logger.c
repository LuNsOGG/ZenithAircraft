#include "sd_logger.h"

#include "application.h"
#include "ff.h"
#include "main.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define LOG_QUEUE_CAPACITY 512U
#define LOG_EVENT_RESERVE 16U
#define LOG_STAGE_BYTES 2048U
#define LOG_ROW_BYTES 192U
#define LOG_MOUNT_RETRY_US 2000000U
#define LOG_SYNC_PERIOD_US 1000000U
#define LOG_LAST_SESSION 99999U
#define LOG_CSV_VERSION "2"

static const char csv_header[] =
    "format_version,record,time_us,sequence,pressure_pa,temperature_c,valid,"
    "reference_pa,bmp_flags,bmp_result,sd_samples_dropped,sd_events_dropped,bmp_events_overrun,"
    "relative_altitude_m,estimated_altitude_m,relative_valid,estimated_valid\r\n";

typedef enum { SAMPLE, REFERENCE_SET, REFERENCE_CLEAR } record_kind_t;

typedef struct {
    uint64_t time_us;
    double pressure_pa;
    double temperature_c;
    uint32_t sequence;
    uint32_t flags;
    bmp388_result_t result;
    record_kind_t kind;
    sd_log_altitudes_t altitudes;
} log_record_t;

volatile sd_logger_state_t g_sd_logger_state;
volatile uint32_t g_sd_logger_fs_result;
volatile uint32_t g_sd_logger_session_number;
volatile uint32_t g_sd_logger_queue_high_water;
volatile uint32_t g_sd_logger_sample_drops;
volatile uint32_t g_sd_logger_event_drops;
volatile uint32_t g_sd_logger_rows_written;
volatile uint32_t g_sd_logger_rows_synced;
volatile uint32_t g_sd_logger_unconfirmed_rows;

static FATFS volume;
static FIL session;
static log_record_t queue[LOG_QUEUE_CAPACITY];
static uint32_t head, tail, queued;
static uint32_t sequence;
static uint32_t last_clock_low;
static uint64_t clock_us;
static uint64_t next_mount_us, next_sync_us;
static uint32_t candidate = 1U;
static char stage[LOG_STAGE_BYTES];
static UINT stage_used;
static uint32_t stage_rows;

static uint64_t ClockNow(void)
{
    const uint32_t now = Platform_TimeUs();
    clock_us += (uint32_t)(now - last_clock_low);
    last_clock_low = now;
    return clock_us;
}

static uint64_t Timestamp(uint32_t captured_us)
{
    const uint64_t now = ClockNow();
    return now - (uint32_t)(last_clock_low - captured_us);
}

static void Enqueue(log_record_t record)
{
    if (g_sd_logger_state == SD_LOGGER_FINISHING || g_sd_logger_state == SD_LOGGER_FINISHED) {
        return;
    }
    const bool sample = record.kind == SAMPLE;
    const uint32_t limit = sample ? LOG_QUEUE_CAPACITY - LOG_EVENT_RESERVE :
                                   LOG_QUEUE_CAPACITY;
    if (queued >= limit || g_sd_logger_state == SD_LOGGER_FAILED) {
        if (sample) {
            ++g_sd_logger_sample_drops;
        } else {
            ++g_sd_logger_event_drops;
        }
        return;
    }
    queue[head] = record;
    head = (head + 1U) % LOG_QUEUE_CAPACITY;
    ++queued;
    if (queued > g_sd_logger_queue_high_water) {
        g_sd_logger_queue_high_water = queued;
    }
}

uint32_t SdLogger_Sample(uint32_t time_us, const bmp388_sample_t *sample,
                         bmp388_result_t result, uint32_t flags, sd_log_altitudes_t altitudes)
{
    ++sequence;
    Enqueue((log_record_t){
        .kind = SAMPLE, .time_us = Timestamp(time_us), .sequence = sequence,
        .pressure_pa = sample->pressure_pa, .temperature_c = sample->temperature_c,
        .result = result, .flags = flags, .altitudes = altitudes
    });
    return sequence;
}

void SdLogger_ReferenceSet(uint32_t time_us, uint32_t sample_sequence, double pressure_pa)
{
    Enqueue((log_record_t){
        .kind = REFERENCE_SET, .time_us = Timestamp(time_us),
        .sequence = sample_sequence, .pressure_pa = pressure_pa
    });
}

void SdLogger_ReferenceClear(uint32_t time_us)
{
    Enqueue((log_record_t){.kind = REFERENCE_CLEAR, .time_us = Timestamp(time_us)});
}

static void Fail(FRESULT result)
{
    g_sd_logger_fs_result = (uint32_t)result;
    g_sd_logger_unconfirmed_rows = queued + stage_rows +
        (g_sd_logger_rows_written - g_sd_logger_rows_synced);
    g_sd_logger_state = SD_LOGGER_FAILED;
}

static FRESULT Write(const char *data, UINT length)
{
    UINT written;
    const FRESULT result = f_write(&session, data, length, &written);
    return result == FR_OK && written != length ? FR_DENIED : result;
}

static bool FlushStage(void)
{
    if (stage_used != 0U) {
        const FRESULT result = Write(stage, stage_used);
        if (result != FR_OK) {
            Fail(result);
            return false;
        }
        g_sd_logger_rows_written += stage_rows;
        stage_used = 0U;
        stage_rows = 0U;
    }
    return true;
}

static void OpenSession(void)
{
    char path[] = "0:/LOG00000.CSV";
    (void)snprintf(path, sizeof path, "0:/LOG%05lu.CSV", (unsigned long)candidate);
    FRESULT result = f_open(&session, path, FA_WRITE | FA_CREATE_NEW);
    if (result == FR_EXIST && candidate < LOG_LAST_SESSION) {
        ++candidate;
        return;
    }
    if (result == FR_OK) {
        g_sd_logger_session_number = candidate;
        result = Write(csv_header, sizeof csv_header - 1U);
        if (result == FR_OK) {
            result = f_sync(&session);
        }
    }
    if (result != FR_OK) {
        Fail(result);
        return;
    }
    next_sync_us = ClockNow() + LOG_SYNC_PERIOD_US;
    g_sd_logger_state = SD_LOGGER_RECORDING;
}

static void FormatTime(char out[21], uint64_t time_us)
{
    /* Newlib-nano printf need only support native unsigned long here. */
    const unsigned long seconds = (unsigned long)(time_us / 1000000U);
    const unsigned long remainder = (unsigned long)(time_us % 1000000U);
    if (seconds == 0UL) {
        (void)snprintf(out, 21, "%lu", remainder);
    } else {
        (void)snprintf(out, 21, "%lu%06lu", seconds, remainder);
    }
}

static void FormatAltitude(char out[24], double height, bool valid)
{
    out[0] = '\0';
    if (valid) {
        (void)snprintf(out, 24U, "%.3f", height);
    }
}

static int FormatRecord(char *out, size_t size, const log_record_t *record)
{
    char time[21];
    FormatTime(time, record->time_us);
    if (record->kind == REFERENCE_SET) {
        return snprintf(out, size, LOG_CSV_VERSION ",reference_set,%s,%lu,,,,%.3f,,,,,,,,,\r\n",
                        time, (unsigned long)record->sequence, record->pressure_pa);
    }
    if (record->kind == REFERENCE_CLEAR) {
        return snprintf(out, size, LOG_CSV_VERSION ",reference_clear,%s,,,,,,,,,,,,,,\r\n", time);
    }
    const unsigned valid =
        (record->flags & (BMP388_SAMPLE_VALID | BMP388_TIME_UNCERTAIN)) == BMP388_SAMPLE_VALID;
    const bool relative_valid = record->altitudes.relative_valid &&
        isfinite(record->altitudes.relative_m);
    const bool estimated_valid = record->altitudes.estimated_valid &&
        isfinite(record->altitudes.estimated_m);
    char relative[24], estimated[24];
    FormatAltitude(relative, record->altitudes.relative_m, relative_valid);
    FormatAltitude(estimated, record->altitudes.estimated_m, estimated_valid);
    if ((record->result == BMP388_OK || record->result == BMP388_OUT_OF_RANGE) &&
        isfinite(record->pressure_pa) && isfinite(record->temperature_c)) {
        return snprintf(out, size, LOG_CSV_VERSION ",sample,%s,%lu,%.3f,%.3f,%u,,%lu,%u,,,,%s,%s,%u,%u\r\n",
                        time, (unsigned long)record->sequence, record->pressure_pa,
                        record->temperature_c, valid, (unsigned long)record->flags,
                        (unsigned)record->result, relative, estimated,
                        (unsigned)relative_valid, (unsigned)estimated_valid);
    }
    return snprintf(out, size, LOG_CSV_VERSION ",sample,%s,%lu,,,0,,%lu,%u,,,,%s,%s,%u,%u\r\n",
                    time, (unsigned long)record->sequence,
                    (unsigned long)record->flags, (unsigned)record->result, relative, estimated,
                    (unsigned)relative_valid, (unsigned)estimated_valid);
}

static bool StageRow(int length)
{
    if (length < 0 || (unsigned)length >= LOG_ROW_BYTES) {
        Fail(FR_INT_ERR);
        return false;
    }
    stage_used += (UINT)length;
    ++stage_rows;
    return true;
}

static void SyncSession(uint64_t now, bool finish)
{
    char time[21];
    FormatTime(time, now);
    const int length = snprintf(stage + stage_used, LOG_ROW_BYTES,
        LOG_CSV_VERSION ",status,%s,,,,,,,,%lu,%lu,%lu,,,,\r\n", time,
        (unsigned long)g_sd_logger_sample_drops, (unsigned long)g_sd_logger_event_drops,
        (unsigned long)g_bmp388_event_overrun_count);
    if (!StageRow(length) || !FlushStage()) {
        return;
    }
    const FRESULT result = finish ? f_close(&session) : f_sync(&session);
    if (result != FR_OK) {
        Fail(result);
        return;
    }
    g_sd_logger_rows_synced = g_sd_logger_rows_written;
    if (finish) {
        g_sd_logger_state = SD_LOGGER_FINISHED;
    }
    next_sync_us = ClockNow() + LOG_SYNC_PERIOD_US;
}

bool SdLogger_RequestFinish(void)
{
    if (g_sd_logger_state == SD_LOGGER_RECORDING) {
        g_sd_logger_state = SD_LOGGER_FINISHING;
    }
    return g_sd_logger_state == SD_LOGGER_FINISHING || g_sd_logger_state == SD_LOGGER_FINISHED;
}

void SdLogger_Poll(void)
{
    const uint64_t now = ClockNow();
    switch (g_sd_logger_state) {
        case SD_LOGGER_WAITING:
            if (now >= next_mount_us) {
                const FRESULT result = f_mount(&volume, "0:", 1U);
                g_sd_logger_fs_result = (uint32_t)result;
                if (result == FR_OK) {
                    g_sd_logger_state = SD_LOGGER_OPENING;
                } else {
                    next_mount_us = ClockNow() + LOG_MOUNT_RETRY_US;
                }
            }
            break;
        case SD_LOGGER_OPENING:
            OpenSession();
            break;
        case SD_LOGGER_RECORDING:
        case SD_LOGGER_FINISHING: {
            if (stage_used + LOG_ROW_BYTES > sizeof stage && !FlushStage()) {
                return;
            }
            const bool finishing = g_sd_logger_state == SD_LOGGER_FINISHING;
            if ((!finishing && now >= next_sync_us) || (finishing && queued == 0U)) {
                SyncSession(now, finishing);
            } else if (queued != 0U) {
                /* One CSV row per pass. Disk waits may enqueue more records. */
                const int length = FormatRecord(stage + stage_used, LOG_ROW_BYTES, &queue[tail]);
                if (StageRow(length)) {
                    tail = (tail + 1U) % LOG_QUEUE_CAPACITY;
                    --queued;
                }
            }
            break;
        }
        case SD_LOGGER_FAILED:
        case SD_LOGGER_FINISHED:
            break;
    }
}
