#include "sd_logger.h"

#include "application.h"
#include "barometric_altitude.h"
#include "bz251.h"
#include "ff.h"
#include "main.h"
#include "qmc5883.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LOG_QUEUE_CAPACITY 512U
#define LOG_ROW_PERIOD_US 5000U
#define LOG_SENSOR_AGE_LIMIT_US 100000U
#define LOG_STAGE_BYTES 4096U
#define LOG_ROW_BYTES 576U
#define LOG_MOUNT_RETRY_US 2000000U
#define LOG_SYNC_PERIOD_US 1000000U
#define LOG_LAST_SESSION 99999U

static const char csv_header[] =
    "format_version,time_us,sequence,bmp_sequence,bmp_age_us,pressure_pa,temperature_c,bmp_valid,"
    "relative_altitude_m,estimated_altitude_m,relative_valid,estimated_valid,"
    "reference_revision,reference_time_us,reference_pa,imu_sequence,imu_age_us,imu_valid,"
    "imu_ax_mm_s2,imu_ay_mm_s2,imu_az_mm_s2,imu_gx_mdeg_s,imu_gy_mdeg_s,imu_gz_mdeg_s,"
    "imu_saturated_axes,sd_rows_dropped,schedule_rows_missed,bmp_events_overrun,bmi_errors,"
    "gps_sequence,gps_age_ms,gps_protocol,gps_valid,gps_lat_e7,gps_lon_e7,gps_alt_msl_mm,"
    "gps_speed_mm_s,gps_cog_e5,gps_sv,gps_hdop_centi,gps_utc_ms,"
    "imu_time_ms,mag_sequence,mag_time_ms,mag_age_ms,mag_valid,mag_model,mag_error,"
    "mag_bx_lsb,mag_by_lsb,mag_bz_lsb\r\n";

typedef struct {
    uint64_t time_us, reference_time_us;
    double pressure_pa, temperature_c, reference_pa;
    sd_log_altitudes_t altitudes;
    uint32_t sequence, bmp_sequence, imu_sequence, reference_revision;
    uint32_t imu_time_ms, mag_sequence, mag_time_ms;
    uint32_t row_drops, missed_rows, bmp_overruns, bmi_errors;
    int32_t bmp_age_us, imu_age_us, gps_age_ms;
    int32_t accel_mm_s2[3], gyro_mdeg_s[3];
    bz251_fix_t gps;
    int16_t mag_axes[3], mag_age_ms;
    uint8_t saturated_axes;
    uint8_t mag_model, mag_error;
    bool bmp_values, bmp_valid, imu_valid, reference_ready, reference_changed;
} log_record_t;

volatile sd_logger_state_t g_sd_logger_state;
volatile uint32_t g_sd_logger_fs_result;
volatile uint32_t g_sd_logger_session_number;
volatile uint32_t g_sd_logger_queue_high_water;
volatile uint32_t g_sd_logger_row_drops;
volatile uint32_t g_sd_logger_missed_rows;
volatile uint32_t g_sd_logger_rows_written;
volatile uint32_t g_sd_logger_rows_synced;
volatile uint32_t g_sd_logger_unconfirmed_rows;

static FATFS volume;
static FIL session;
static log_record_t latest;
static uint64_t last_bmp_us, last_imu_us;
static bool have_bmp, have_imu;
static log_record_t queue[LOG_QUEUE_CAPACITY];
static uint32_t head, tail, queued, sequence;
static uint32_t last_clock_low;
static uint64_t clock_us, next_row_us, next_mount_us, next_sync_us;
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

void SdLogger_BaroSample(uint32_t time_us, const bmp388_sample_t *sample,
                        bmp388_result_t result, uint32_t flags, sd_log_altitudes_t altitudes)
{
    last_bmp_us = Timestamp(time_us);
    have_bmp = true;
    ++latest.bmp_sequence;
    latest.pressure_pa = sample->pressure_pa;
    latest.temperature_c = sample->temperature_c;
    altitudes.relative_valid = altitudes.relative_valid && isfinite(altitudes.relative_m);
    altitudes.estimated_valid = altitudes.estimated_valid && isfinite(altitudes.estimated_m);
    latest.altitudes = altitudes;
    latest.bmp_values = (result == BMP388_OK || result == BMP388_OUT_OF_RANGE) &&
        isfinite(sample->pressure_pa) && isfinite(sample->temperature_c);
    latest.bmp_valid =
        (flags & (BMP388_SAMPLE_VALID | BMP388_TIME_UNCERTAIN)) == BMP388_SAMPLE_VALID;
}

void SdLogger_ImuSample(const bmi160_sample_t *sample)
{
    if (!sample->valid) {
        return;
    }
    last_imu_us = Timestamp(sample->time_us);
    have_imu = true;
    latest.imu_sequence = sample->sequence;
    latest.imu_time_ms = sample->time_ms;
    memcpy(latest.accel_mm_s2, sample->accel_mm_s2, sizeof latest.accel_mm_s2);
    memcpy(latest.gyro_mdeg_s, sample->gyro_mdeg_s, sizeof latest.gyro_mdeg_s);
    latest.saturated_axes = sample->saturated_axes;
}

static void ChangeReference(uint32_t time_us, double pressure_pa, bool ready)
{
    ++latest.reference_revision;
    latest.reference_time_us = Timestamp(time_us);
    latest.reference_pa = pressure_pa;
    latest.reference_ready = ready;
    latest.reference_changed = true;
}

void SdLogger_ReferenceSet(uint32_t time_us, double pressure_pa)
{
    ChangeReference(time_us, pressure_pa, true);
}

void SdLogger_ReferenceClear(uint32_t time_us)
{
    ChangeReference(time_us, 0.0, false);
}

static int32_t AgeUs(uint64_t now, uint64_t acquired, bool available)
{
    const uint64_t age = now - acquired;
    return available && age < LOG_SENSOR_AGE_LIMIT_US ? (int32_t)age : -1;
}

void SdLogger_Capture(bool imu_fresh)
{
    if (g_sd_logger_state == SD_LOGGER_FINISHING || g_sd_logger_state == SD_LOGGER_FINISHED) {
        return;
    }
    const uint64_t now = ClockNow();
    if (now < next_row_us) {
        return;
    }
    /* Keep the grid phase through delays. Record one real snapshot, with no
     * invented intermediate rows if the foreground missed scheduled slots. */
    if (next_row_us == 0U) {
        next_row_us = now;
    }
    const uint64_t slots = (now - next_row_us) / LOG_ROW_PERIOD_US + 1U;
    next_row_us += slots * LOG_ROW_PERIOD_US;
    sequence += (uint32_t)slots;
    g_sd_logger_missed_rows += (uint32_t)(slots - 1U);
    if (queued == LOG_QUEUE_CAPACITY || g_sd_logger_state == SD_LOGGER_FAILED) {
        ++g_sd_logger_row_drops;
        return;
    }

    log_record_t *const row = &queue[head];
    *row = latest;
    row->time_us = now;
    row->sequence = sequence;
    row->bmp_age_us = AgeUs(now, last_bmp_us, have_bmp);
    row->imu_age_us = AgeUs(now, last_imu_us, have_imu);
    row->bmp_values = row->bmp_values && row->bmp_age_us >= 0;
    row->bmp_valid = row->bmp_values && row->bmp_valid && g_bmp388_sample_valid != 0U;
    row->altitudes.relative_valid = row->altitudes.relative_valid &&
        row->bmp_age_us >= 0 && g_baro_valid != 0U && row->reference_ready;
    row->altitudes.estimated_valid = row->altitudes.estimated_valid &&
        row->bmp_age_us >= 0 && g_baro_estimated_valid != 0U;
    row->imu_valid = imu_fresh && row->imu_age_us >= 0;
    const uint32_t tick_ms = g_tim2_irq_count;
    row->gps = g_bz251_fix;
    row->gps_age_ms = Bz251_AgeMs(&row->gps, tick_ms);
    const qmc5883_sample_t mag = g_qmc5883_sample;
    const uint32_t mag_age_ms = tick_ms - mag.time_ms;
    row->mag_sequence = mag.sequence;
    row->mag_time_ms = mag.time_ms;
    row->mag_age_ms = mag.valid && mag_age_ms < QMC5883_FRESH_MS ? (int16_t)mag_age_ms : -1;
    row->mag_model = (uint8_t)g_qmc5883_status.model;
    row->mag_error = (uint8_t)g_qmc5883_status.error;
    memcpy(row->mag_axes, mag.axes, sizeof row->mag_axes);
    row->row_drops = g_sd_logger_row_drops;
    row->missed_rows = g_sd_logger_missed_rows;
    row->bmp_overruns = g_bmp388_event_overrun_count;
    row->bmi_errors = g_bmi160_status.errors;
    latest.reference_changed = false;

    head = (head + 1U) % LOG_QUEUE_CAPACITY;
    ++queued;
    if (queued > g_sd_logger_queue_high_water) {
        g_sd_logger_queue_high_water = queued;
    }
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
    const unsigned long seconds = (unsigned long)(time_us / 1000000U);
    const unsigned long remainder = (unsigned long)(time_us % 1000000U);
    if (seconds == 0UL) {
        (void)snprintf(out, 21, "%lu", remainder);
    } else {
        (void)snprintf(out, 21, "%lu%06lu", seconds, remainder);
    }
}

static void FormatValue(char out[24], double value, bool available)
{
    out[0] = '\0';
    if (available) {
        (void)snprintf(out, 24, "%.3f", value);
    }
}

static void FormatGpsValue(char out[12], int32_t value, unsigned valid, unsigned field)
{
    out[0] = '\0';
    if ((valid & field) != 0U) {
        (void)snprintf(out, 12, "%ld", (long)value);
    }
}

static int FormatRecord(char *out, size_t size, const log_record_t *row)
{
    char time[21], reference_time[21] = "";
    char pressure_temperature[48] = ",";
    char relative[24], estimated[24], reference_pa[24];
    char motion[80] = ",,,,,,";
    FormatTime(time, row->time_us);
    if (row->reference_changed) {
        FormatTime(reference_time, row->reference_time_us);
    }
    FormatValue(reference_pa, row->reference_pa, row->reference_ready);
    FormatValue(relative, row->altitudes.relative_m, row->altitudes.relative_valid);
    FormatValue(estimated, row->altitudes.estimated_m, row->altitudes.estimated_valid);
    if (row->bmp_values) {
        (void)snprintf(pressure_temperature, sizeof pressure_temperature, "%.3f,%.3f",
                       row->pressure_pa, row->temperature_c);
    }
    if (row->imu_valid) {
        (void)snprintf(motion, sizeof motion, "%ld,%ld,%ld,%ld,%ld,%ld,%u",
                       (long)row->accel_mm_s2[0], (long)row->accel_mm_s2[1],
                       (long)row->accel_mm_s2[2], (long)row->gyro_mdeg_s[0],
                       (long)row->gyro_mdeg_s[1], (long)row->gyro_mdeg_s[2],
                       (unsigned)row->saturated_axes);
    }
    const bz251_fix_t *gps = &row->gps;
    const unsigned gps_valid = row->gps_age_ms >= 0 ? gps->valid : 0U;
    const unsigned gps_protocol = row->gps_age_ms >= 0 ? (unsigned)gps->protocol : BZ251_NO_PROTOCOL;
    char lat[12], lon[12], alt[12], speed[12], course[12], sv[12], hdop[12], utc[12];
    FormatGpsValue(lat, gps->latitude_e7, gps_valid, BZ251_POSITION);
    FormatGpsValue(lon, gps->longitude_e7, gps_valid, BZ251_POSITION);
    FormatGpsValue(alt, gps->altitude_msl_mm, gps_valid, BZ251_ALTITUDE);
    FormatGpsValue(speed, (int32_t)gps->ground_speed_mm_s, gps_valid, BZ251_SPEED);
    FormatGpsValue(course, (int32_t)gps->course_e5, gps_valid, BZ251_COURSE);
    FormatGpsValue(sv, gps->satellites, gps_valid, BZ251_SATELLITES);
    FormatGpsValue(hdop, gps->hdop_centi, gps_valid, BZ251_HDOP);
    FormatGpsValue(utc, (int32_t)gps->utc_ms, gps_valid, BZ251_UTC);
    const unsigned mag_valid = row->mag_age_ms >= 0;
    char mag_axes[21] = ",,";
    if (mag_valid) {
        (void)snprintf(mag_axes, sizeof mag_axes, "%d,%d,%d",
                       (int)row->mag_axes[0], (int)row->mag_axes[1], (int)row->mag_axes[2]);
    }
    return snprintf(out, size,
        "6,%s,%lu,%lu,%ld,%s,%u,%s,%s,%u,%u,%lu,%s,%s,%lu,%ld,%u,%s,%lu,%lu,%lu,%lu,"
        "%lu,%ld,%u,%u,%s,%s,%s,%s,%s,%s,%s,%s,"
        "%lu,%lu,%lu,%d,%u,%u,%u,%s\r\n",
        time, (unsigned long)row->sequence, (unsigned long)row->bmp_sequence,
        (long)row->bmp_age_us, pressure_temperature, (unsigned)row->bmp_valid,
        relative, estimated, (unsigned)row->altitudes.relative_valid, (unsigned)row->altitudes.estimated_valid,
        (unsigned long)row->reference_revision, reference_time, reference_pa,
        (unsigned long)row->imu_sequence, (long)row->imu_age_us, (unsigned)row->imu_valid, motion,
        (unsigned long)row->row_drops, (unsigned long)row->missed_rows,
        (unsigned long)row->bmp_overruns, (unsigned long)row->bmi_errors,
        (unsigned long)gps->sequence, (long)row->gps_age_ms, gps_protocol, gps_valid,
        lat, lon, alt, speed, course, sv, hdop, utc,
        (unsigned long)row->imu_time_ms, (unsigned long)row->mag_sequence,
        (unsigned long)row->mag_time_ms, (int)row->mag_age_ms, mag_valid,
        (unsigned)row->mag_model, (unsigned)row->mag_error, mag_axes);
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

static void SyncSession(bool finish)
{
    if (!FlushStage()) {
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
                SyncSession(finishing);
            } else if (queued != 0U) {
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
