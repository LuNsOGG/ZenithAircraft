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
#define LOG_CSV_VERSION "3"
#define CSV_EMPTY_IMU_VALUES ",,,,,,,"
#define CSV_EMPTY_IMU_STATUS ",,,"
#define CSV_EMPTY_IMU_FIELDS CSV_EMPTY_IMU_VALUES CSV_EMPTY_IMU_STATUS
#define CSV_EMPTY_BARO_AFTER_VALID ",,,,,,,,,,"

static const char csv_header[] =
    "format_version,record,time_us,sequence,pressure_pa,temperature_c,valid,"
    "reference_pa,bmp_flags,bmp_result,sd_samples_dropped,sd_events_dropped,bmp_events_overrun,"
    "relative_altitude_m,estimated_altitude_m,relative_valid,estimated_valid,"
    "imu_ax_mm_s2,imu_ay_mm_s2,imu_az_mm_s2,imu_gx_mdeg_s,imu_gy_mdeg_s,imu_gz_mdeg_s,"
    "imu_saturated_axes,sd_imu_samples_dropped,bmi_errors,bmi_last_error\r\n";

typedef enum { SAMPLE, IMU_SAMPLE, REFERENCE_SET, REFERENCE_CLEAR } record_kind_t;

typedef struct {
    double pressure_pa;
    double temperature_c;
    uint32_t flags;
    bmp388_result_t result;
    sd_log_altitudes_t altitudes;
} baro_record_t;

typedef struct {
    int32_t accel_mm_s2[3];
    int32_t gyro_mdeg_s[3];
    uint8_t saturated_axes;
} imu_record_t;

typedef struct {
    uint64_t time_us;
    uint32_t sequence;
    record_kind_t kind;
    union {
        baro_record_t baro;
        imu_record_t imu;
        double reference_pa;
    } data;
} log_record_t;

_Static_assert(sizeof(log_record_t) <= 64U, "Keep the shared logger queue within 32 KiB");

volatile sd_logger_state_t g_sd_logger_state;
volatile uint32_t g_sd_logger_fs_result;
volatile uint32_t g_sd_logger_session_number;
volatile uint32_t g_sd_logger_queue_high_water;
volatile uint32_t g_sd_logger_sample_drops;
volatile uint32_t g_sd_logger_imu_sample_drops;
volatile uint32_t g_sd_logger_event_drops;
volatile uint32_t g_sd_logger_rows_written;
volatile uint32_t g_sd_logger_rows_synced;
volatile uint32_t g_sd_logger_unconfirmed_rows;

static FATFS volume;
static FIL session;
static log_record_t queue[LOG_QUEUE_CAPACITY];
static uint32_t head, tail, queued;
static uint32_t bmp_sequence;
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
    const bool is_sample = record.kind == SAMPLE || record.kind == IMU_SAMPLE;
    const uint32_t limit = is_sample ? LOG_QUEUE_CAPACITY - LOG_EVENT_RESERVE :
                                      LOG_QUEUE_CAPACITY;
    if (queued >= limit || g_sd_logger_state == SD_LOGGER_FAILED) {
        if (record.kind == SAMPLE) {
            ++g_sd_logger_sample_drops;
        } else if (record.kind == IMU_SAMPLE) {
            ++g_sd_logger_imu_sample_drops;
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
    ++bmp_sequence;
    Enqueue((log_record_t){
        .kind = SAMPLE, .time_us = Timestamp(time_us), .sequence = bmp_sequence,
        .data.baro = {
            .pressure_pa = sample->pressure_pa, .temperature_c = sample->temperature_c,
            .result = result, .flags = flags, .altitudes = altitudes
        }
    });
    return bmp_sequence;
}

void SdLogger_ImuSample(uint32_t time_us, const bmi160_sample_t *sample)
{
    if (!sample->valid) {
        return;
    }
    log_record_t record = {
        .kind = IMU_SAMPLE, .time_us = Timestamp(time_us), .sequence = sample->sequence,
        .data.imu.saturated_axes = sample->saturated_axes
    };
    memcpy(record.data.imu.accel_mm_s2, sample->accel_mm_s2, sizeof sample->accel_mm_s2);
    memcpy(record.data.imu.gyro_mdeg_s, sample->gyro_mdeg_s, sizeof sample->gyro_mdeg_s);
    Enqueue(record);
}

void SdLogger_ReferenceSet(uint32_t time_us, uint32_t sample_sequence, double pressure_pa)
{
    Enqueue((log_record_t){
        .kind = REFERENCE_SET, .time_us = Timestamp(time_us),
        .sequence = sample_sequence, .data.reference_pa = pressure_pa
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
        return snprintf(out, size, LOG_CSV_VERSION ",reference_set,%s,%lu,,,,%.3f,,,,,,,,,"
                        CSV_EMPTY_IMU_FIELDS "\r\n",
                        time, (unsigned long)record->sequence, record->data.reference_pa);
    }
    if (record->kind == REFERENCE_CLEAR) {
        return snprintf(out, size, LOG_CSV_VERSION ",reference_clear,%s,,,,,,,,,,,,,,"
                        CSV_EMPTY_IMU_FIELDS "\r\n", time);
    }
    if (record->kind == IMU_SAMPLE) {
        const imu_record_t *imu = &record->data.imu;
        return snprintf(out, size, LOG_CSV_VERSION ",imu,%s,%lu,,,1"
                        CSV_EMPTY_BARO_AFTER_VALID ",%ld,%ld,%ld,%ld,%ld,%ld,%u"
                        CSV_EMPTY_IMU_STATUS "\r\n",
                        time, (unsigned long)record->sequence,
                        (long)imu->accel_mm_s2[0], (long)imu->accel_mm_s2[1],
                        (long)imu->accel_mm_s2[2], (long)imu->gyro_mdeg_s[0],
                        (long)imu->gyro_mdeg_s[1], (long)imu->gyro_mdeg_s[2],
                        (unsigned)imu->saturated_axes);
    }
    const baro_record_t *baro = &record->data.baro;
    const unsigned valid =
        (baro->flags & (BMP388_SAMPLE_VALID | BMP388_TIME_UNCERTAIN)) == BMP388_SAMPLE_VALID;
    const bool relative_valid = baro->altitudes.relative_valid &&
        isfinite(baro->altitudes.relative_m);
    const bool estimated_valid = baro->altitudes.estimated_valid &&
        isfinite(baro->altitudes.estimated_m);
    char relative[24], estimated[24];
    FormatAltitude(relative, baro->altitudes.relative_m, relative_valid);
    FormatAltitude(estimated, baro->altitudes.estimated_m, estimated_valid);
    if ((baro->result == BMP388_OK || baro->result == BMP388_OUT_OF_RANGE) &&
        isfinite(baro->pressure_pa) && isfinite(baro->temperature_c)) {
        return snprintf(out, size, LOG_CSV_VERSION ",sample,%s,%lu,%.3f,%.3f,%u,,%lu,%u,,,,%s,%s,%u,%u"
                        CSV_EMPTY_IMU_FIELDS "\r\n",
                        time, (unsigned long)record->sequence, baro->pressure_pa,
                        baro->temperature_c, valid, (unsigned long)baro->flags,
                        (unsigned)baro->result, relative, estimated,
                        (unsigned)relative_valid, (unsigned)estimated_valid);
    }
    return snprintf(out, size, LOG_CSV_VERSION ",sample,%s,%lu,,,0,,%lu,%u,,,,%s,%s,%u,%u"
                    CSV_EMPTY_IMU_FIELDS "\r\n",
                    time, (unsigned long)record->sequence,
                    (unsigned long)baro->flags, (unsigned)baro->result, relative, estimated,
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
        LOG_CSV_VERSION ",status,%s,,,,,,,,%lu,%lu,%lu,,,," CSV_EMPTY_IMU_VALUES ",%lu,%lu,%u\r\n",
        time,
        (unsigned long)g_sd_logger_sample_drops, (unsigned long)g_sd_logger_event_drops,
        (unsigned long)g_bmp388_event_overrun_count,
        (unsigned long)g_sd_logger_imu_sample_drops, (unsigned long)g_bmi160_status.errors,
        (unsigned)g_bmi160_status.error);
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
