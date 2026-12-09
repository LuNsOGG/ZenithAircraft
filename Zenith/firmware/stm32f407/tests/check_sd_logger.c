/* Actual logger and FatFs running against a FAT12 disk in RAM. */
#include "application.h"
#include "barometric_altitude.h"
#include "bz251.h"
#include "ff.h"
#include "diskio.h"
#include "main.h"
#include "qmc5883.h"
#include "sd_logger.h"

#include <stdbool.h>
#include <string.h>

#define SECTORS 144U
#define SECTOR_SIZE 512U

volatile uint32_t test_count, test_failures, test_first_failure;
volatile uint32_t g_bmp388_event_overrun_count, g_bmp388_sample_valid;
volatile uint32_t g_baro_valid, g_baro_estimated_valid;
volatile uint32_t g_tim2_irq_count;
volatile bmi160_status_t g_bmi160_status;
volatile bz251_fix_t g_bz251_fix;
volatile qmc5883_sample_t g_qmc5883_sample;
volatile qmc5883_status_t g_qmc5883_status = {.error = QMC5883_NOT_FOUND};
static uint8_t disk[SECTORS][SECTOR_SIZE];
static char contents[64U * 1024U];
static uint32_t now_us;
static bool present, inject_delay, fail_write;
static const bmp388_sample_t sample = {.pressure_pa = 84000.125, .temperature_c = -2.375};
static bmi160_sample_t imu = {
    .sequence = 1U, .accel_mm_s2 = {9807, -9807, 19613},
    .gyro_mdeg_s = {-500000, 250000, -250000}, .saturated_axes = 8U, .valid = true
};
static const sd_log_altitudes_t no_altitudes = {0};
static const sd_log_altitudes_t estimated_only = {.estimated_m = 1516.625, .estimated_valid = true};
static const sd_log_altitudes_t both_altitudes = {
    .relative_m = -0.250, .estimated_m = 1516.500, .relative_valid = true, .estimated_valid = true
};

#define CHECK(expression) do { ++test_count; if (!(expression)) { \
    ++test_failures; if (test_first_failure == 0U) test_first_failure = __LINE__; } } while (0)

uint32_t Platform_TimeUs(void) { return now_us; }

DSTATUS disk_initialize(BYTE drive) { return drive == 0U && present ? 0U : STA_NOINIT; }
DSTATUS disk_status(BYTE drive) { return disk_initialize(drive); }

DRESULT disk_read(BYTE drive, BYTE *buffer, LBA_t sector, UINT count)
{
    if (disk_status(drive) != 0U || sector >= SECTORS || count > SECTORS - sector) {
        return RES_ERROR;
    }
    memcpy(buffer, disk[sector], count * SECTOR_SIZE);
    return RES_OK;
}

DRESULT disk_write(BYTE drive, const BYTE *buffer, LBA_t sector, UINT count)
{
    if (disk_status(drive) != 0U || sector >= SECTORS || count > SECTORS - sector || fail_write) {
        return RES_ERROR;
    }
    if (inject_delay) {
        inject_delay = false;
        for (uint32_t i = 0U; i < 600U; ++i) {
            now_us += 5000U;
            SdLogger_Capture(false);
        }
    }
    memcpy(disk[sector], buffer, count * SECTOR_SIZE);
    return RES_OK;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    (void)buffer;
    return disk_status(drive) == 0U && command == CTRL_SYNC ? RES_OK : RES_PARERR;
}

static void PrepareCard(void)
{
    BYTE *boot = disk[0];
    boot[0] = 0xEBU;
    boot[1] = 0x3CU;
    boot[2] = 0x90U;
    boot[12] = 2U;
    boot[13] = 1U;
    boot[14] = 1U;
    boot[16] = 1U;
    boot[17] = 32U;
    boot[19] = SECTORS;
    boot[21] = 0xF8U;
    boot[22] = 1U;
    memcpy(boot + 54, "FAT12   ", 8);
    boot[510] = 0x55U;
    boot[511] = 0xAAU;
    disk[1][0] = 0xF8U;
    disk[1][1] = disk[1][2] = 0xFFU;

    FATFS volume;
    FIL existing;
    UINT written = 0U;
    present = true;
    CHECK(f_mount(&volume, "0:", 1U) == FR_OK);
    CHECK(f_open(&existing, "0:/LOG00001.CSV", FA_WRITE | FA_CREATE_NEW) == FR_OK);
    CHECK(f_write(&existing, "vuelo previo\r\n", 14U, &written) == FR_OK && written == 14U);
    CHECK(f_close(&existing) == FR_OK);
    CHECK(f_mount(NULL, "0:", 0U) == FR_OK);
    present = false;
}

static void ReadFile(const char *path)
{
    FIL file;
    UINT read = 0U;
    CHECK(f_open(&file, path, FA_READ) == FR_OK);
    CHECK(f_size(&file) < sizeof contents);
    CHECK(f_read(&file, contents, sizeof contents - 1U, &read) == FR_OK);
    CHECK(f_close(&file) == FR_OK);
    contents[read] = '\0';
}

void Test_Run(void)
{
    PrepareCard();
    now_us = UINT32_MAX - 12000U;
    SdLogger_Poll();
    CHECK(g_sd_logger_state == SD_LOGGER_WAITING && g_sd_logger_fs_result == FR_NOT_READY);

    g_bmp388_sample_valid = g_baro_estimated_valid = 1U;
    g_tim2_irq_count = UINT32_MAX - 3U;
    imu.time_us = now_us;
    imu.time_ms = g_tim2_irq_count;
    SdLogger_BaroSample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, estimated_only);
    SdLogger_ImuSample(&imu);
    SdLogger_Capture(true);
    SdLogger_Capture(true); /* One row at the same time. */

    now_us += 5000U;
    g_tim2_irq_count = 1U;
    g_bz251_fix = (bz251_fix_t){
        .sequence = 1U, .time_ms = UINT32_MAX - 2U, .utc_ms = 43212000U,
        .satellites = 4U, .valid = BZ251_SATELLITES | BZ251_UTC, .protocol = BZ251_NMEA
    };
    g_qmc5883_sample = (qmc5883_sample_t){
        .sequence = 7U, .time_ms = UINT32_MAX - 2U, .axes = {-32768, 0, 32767}, .valid = true
    };
    g_qmc5883_status = (qmc5883_status_t){.model = QMC5883_L};
    SdLogger_Capture(true); /* Reuse both sources with an explicit age. */

    now_us += 5000U;
    imu.time_us = now_us;
    g_tim2_irq_count = 6U;
    imu.time_ms = g_tim2_irq_count;
    ++imu.sequence;
    g_baro_valid = 1U;
    SdLogger_BaroSample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, both_altitudes);
    SdLogger_ImuSample(&imu);
    SdLogger_ReferenceSet(now_us, sample.pressure_pa);
    g_bz251_fix = (bz251_fix_t){
        .sequence = 2U, .time_ms = g_tim2_irq_count, .utc_ms = 43212345U,
        .latitude_e7 = 194328765, .longitude_e7 = -991334321, .altitude_msl_mm = 2245123,
        .ground_speed_mm_s = 5200U, .course_e5 = 12345678U, .satellites = 12U, .hdop_centi = 85U,
        .valid = BZ251_POSITION | BZ251_ALTITUDE | BZ251_SPEED | BZ251_COURSE |
                 BZ251_SATELLITES | BZ251_HDOP | BZ251_UTC, .protocol = BZ251_NMEA
    };
    SdLogger_Capture(true);

    now_us += 5000U; /* TIM5 wraps between the last two rows. */
    g_tim2_irq_count += 5U;
    g_qmc5883_sample.valid = false;
    g_qmc5883_status.error = QMC5883_OVERFLOW;
    SdLogger_ReferenceClear(now_us);
    SdLogger_BaroSample(now_us, &sample, BMP388_OK,
                        BMP388_SAMPLE_VALID | BMP388_TIME_UNCERTAIN, no_altitudes);
    SdLogger_Capture(false);
    CHECK(g_sd_logger_queue_high_water == 4U);

    present = true;
    now_us += 2000000U;
    SdLogger_Poll(); /* mount */
    SdLogger_Poll(); /* LOG00001 already exists */
    SdLogger_Poll(); /* LOG00002 created and header synced */
    CHECK(g_sd_logger_state == SD_LOGGER_RECORDING && g_sd_logger_session_number == 2U);
    g_tim2_irq_count = g_bz251_fix.time_ms + BZ251_FRESH_MS;
    g_qmc5883_sample.sequence = 8U;
    g_qmc5883_sample.time_ms = g_tim2_irq_count - QMC5883_FRESH_MS;
    g_qmc5883_sample.valid = true;
    g_qmc5883_status.error = QMC5883_OK;
    SdLogger_Capture(false); /* Old values become blank instead of being extrapolated. */
    CHECK(g_sd_logger_missed_rows == 399U);
    for (uint32_t i = 0U; i < 5U; ++i) {
        SdLogger_Poll();
    }

    inject_delay = true;
    now_us += 1000000U;
    SdLogger_Poll();
    CHECK(g_sd_logger_rows_synced == 5U);
    CHECK(g_sd_logger_queue_high_water == 512U && g_sd_logger_row_drops == 88U);
    for (uint32_t i = 0U; i < 520U; ++i) {
        now_us += 1000U;
        SdLogger_Poll();
    }
    imu.time_us = now_us;
    g_tim2_irq_count += 4000U;
    imu.time_ms = g_tim2_irq_count;
    ++imu.sequence;
    SdLogger_BaroSample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, both_altitudes);
    SdLogger_ReferenceSet(now_us, sample.pressure_pa);
    SdLogger_ImuSample(&imu);
    g_bmp388_event_overrun_count = 4U;
    g_bmi160_status.errors = 2U;
    g_bz251_fix = (bz251_fix_t){
        .sequence = 3U, .time_ms = g_tim2_irq_count, .utc_ms = 43216000U,
        .longitude_e7 = -1800000000, .altitude_msl_mm = -35, .satellites = 14U,
        .valid = BZ251_POSITION | BZ251_ALTITUDE | BZ251_SPEED | BZ251_COURSE |
                 BZ251_SATELLITES | BZ251_UTC, .protocol = BZ251_UBX
    };
    g_qmc5883_sample = (qmc5883_sample_t){
        .sequence = 9U, .time_ms = g_tim2_irq_count - (QMC5883_FRESH_MS - 1U),
        .axes = {120, -84, -1024}, .valid = true
    };
    SdLogger_Capture(true);
    SdLogger_Poll();
    now_us += 1000000U;
    SdLogger_Poll();
    CHECK(g_sd_logger_rows_synced == 518U);

    ReadFile("0:/LOG00001.CSV");
    CHECK(strcmp(contents, "vuelo previo\r\n") == 0);
    ReadFile("0:/LOG00002.CSV");
    CHECK(strstr(contents, "format_version,time_us,sequence,") == contents);
    CHECK(strstr(contents, "6,4294955295,1,1,0,84000.125,-2.375,1,,1516.625,0,1,0,,,1,0,1,9807,-9807,19613,-500000,250000,-250000,8,0,0,0,0,0,-1,0,0,,,,,,,,"
                           ",4294967292,0,0,-1,0,0,1,,,\r\n") != NULL);
    CHECK(strstr(contents, "6,4294960295,2,1,5000,84000.125,-2.375,1,,1516.625,0,1,0,,,1,5000,1,9807,-9807,19613,-500000,250000,-250000,8,0,0,0,0,1,4,1,80,,,,,,4,,43212000"
                           ",4294967292,7,4294967293,4,1,1,0,-32768,0,32767\r\n") != NULL);
    CHECK(strstr(contents, "6,4294965295,3,2,0,84000.125,-2.375,1,-0.250,1516.500,1,1,1,4294965295,84000.125,2,0,1,9807,-9807,19613,-500000,250000,-250000,8,0,0,0,0,2,0,1,127,194328765,-991334321,2245123,5200,12345678,12,85,43212345"
                           ",6,7,4294967293,9,1,1,0,-32768,0,32767\r\n") != NULL);
    CHECK(strstr(contents, "6,4294970295,4,3,0,84000.125,-2.375,0,,,0,0,2,4294970295,,2,5000,0,,,,,,,,0,0,0,0,2,5,1,127,194328765,-991334321,2245123,5200,12345678,12,85,43212345"
                           ",6,7,4294967293,-1,0,1,3,,,\r\n") != NULL);
    CHECK(strstr(contents, "6,4296970295,404,3,-1,,,0,,,0,0,2,,,2,-1,0,,,,,,,,0,399,0,0,2,-1,0,0,,,,,,,,"
                           ",6,8,2256,-1,0,1,0,,,\r\n") != NULL);
    CHECK(strstr(contents, ",9807,-9807,19613,-500000,250000,-250000,8,88,702,4,2,3,0,2,95,0,-1800000000,-35,0,0,14,,43216000"
                           ",6506,9,6257,249,1,1,0,120,-84,-1024\r\n") != NULL);
    CHECK(strstr(contents, "gps_sequence,gps_age_ms,gps_protocol,gps_valid,gps_lat_e7,gps_lon_e7,"
                          "gps_alt_msl_mm,gps_speed_mm_s,gps_cog_e5,gps_sv,gps_hdop_centi,gps_utc_ms,"
                          "imu_time_ms,mag_sequence,mag_time_ms,mag_age_ms,mag_valid,mag_model,mag_error,"
                          "mag_bx_lsb,mag_by_lsb,mag_bz_lsb\r\n") != NULL);
    unsigned commas = 0U, lines = 0U;
    bool rectangular = true;
    for (const char *p = contents; *p != '\0'; ++p) {
        if (*p == ',') {
            ++commas;
        } else if (*p == '\n') {
            rectangular = rectangular && commas == 50U && p[-1] == '\r';
            commas = 0U;
            ++lines;
        }
    }
    CHECK(rectangular && commas == 0U && lines == 519U);

    /* A failed close retains a count of rows without a confirmed sync. */
    SdLogger_Capture(false);
    CHECK(SdLogger_RequestFinish() && g_sd_logger_state == SD_LOGGER_FINISHING);
    now_us += 5000U;
    SdLogger_Capture(true);
    CHECK(g_sd_logger_row_drops == 88U);
    SdLogger_Poll();
    fail_write = true;
    SdLogger_Poll();
    CHECK(g_sd_logger_state == SD_LOGGER_FAILED && g_sd_logger_fs_result == FR_DISK_ERR);
    CHECK(g_sd_logger_unconfirmed_rows == 1U);
    SdLogger_Capture(false);
    CHECK(g_sd_logger_row_drops == 89U);
}

void Test_Done(void) { for (;;) {} }
