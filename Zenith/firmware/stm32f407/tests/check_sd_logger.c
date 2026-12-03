/* Actual logger and FatFs running against a FAT12 disk in RAM. */
#include "application.h"
#include "ff.h"
#include "diskio.h"
#include "main.h"
#include "sd_logger.h"

#include <stdbool.h>
#include <string.h>

#define SECTORS 96U
#define SECTOR_SIZE 512U

volatile uint32_t test_count, test_failures, test_first_failure;
volatile uint32_t g_bmp388_event_overrun_count;
volatile bmi160_status_t g_bmi160_status;
static uint8_t disk[SECTORS][SECTOR_SIZE];
static char contents[36U * 1024U];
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
        uint32_t sequence = 0U;
        for (uint32_t i = 0U; i < 600U; ++i) {
            now_us += 5000U;
            sequence = SdLogger_Sample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, no_altitudes);
        }
        imu.sequence = 2U;
        SdLogger_ImuSample(now_us, &imu);
        SdLogger_ReferenceSet(now_us, sequence, sample.pressure_pa);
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
    now_us = UINT32_MAX - 100U;
    SdLogger_Poll();
    CHECK(g_sd_logger_state == SD_LOGGER_WAITING && g_sd_logger_fs_result == FR_NOT_READY);
    now_us += 50U;
    CHECK(SdLogger_Sample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, estimated_only) == 1U);
    SdLogger_ReferenceSet(now_us, 1U, sample.pressure_pa);
    SdLogger_ImuSample(now_us, &imu);
    now_us += 100U;
    const bmi160_sample_t invalid_imu = {.sequence = 2U};
    SdLogger_ImuSample(now_us, &invalid_imu);
    SdLogger_ReferenceClear(now_us);
    CHECK(SdLogger_Sample(now_us, &sample, BMP388_NO_NEW_DATA, 0U, no_altitudes) == 2U);
    CHECK(SdLogger_Sample(now_us, &sample, BMP388_OK,
                          BMP388_SAMPLE_VALID | BMP388_TIME_UNCERTAIN, no_altitudes) == 3U);
    CHECK(g_sd_logger_queue_high_water == 6U);

    present = true;
    now_us += 2000000U;
    SdLogger_Poll(); /* mount */
    SdLogger_Poll(); /* LOG00001 already exists */
    SdLogger_Poll(); /* LOG00002 created and header synced */
    CHECK(g_sd_logger_state == SD_LOGGER_RECORDING && g_sd_logger_session_number == 2U);
    for (uint32_t i = 0U; i < 6U; ++i) {
        SdLogger_Poll();
    }
    inject_delay = true;
    now_us += 1000000U;
    SdLogger_Poll();
    CHECK(g_sd_logger_rows_synced == 7U);
    CHECK(g_sd_logger_sample_drops == 104U && g_sd_logger_event_drops == 0U);
    CHECK(g_sd_logger_imu_sample_drops == 1U);
    CHECK(g_sd_logger_queue_high_water == 497U);
    for (uint32_t i = 0U; i < 520U; ++i) {
        now_us += 1000U;
        SdLogger_Poll();
    }
    CHECK(SdLogger_Sample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, both_altitudes) == 604U);
    imu.sequence = 3U;
    SdLogger_ImuSample(now_us, &imu);
    SdLogger_Poll();
    SdLogger_Poll();
    g_bmp388_event_overrun_count = 4U;
    g_bmi160_status.errors = 2U;
    g_bmi160_status.error = BMI160_DATA_TIMEOUT;
    now_us += 1000000U;
    SdLogger_Poll();
    CHECK(g_sd_logger_rows_synced == 507U);

    ReadFile("0:/LOG00001.CSV");
    CHECK(strcmp(contents, "vuelo previo\r\n") == 0);
    ReadFile("0:/LOG00002.CSV");
    CHECK(strstr(contents, "format_version,record,time_us,sequence,") == contents);
    CHECK(strstr(contents, "3,sample,4294967245,1,84000.125,-2.375,1,,1,1,,,,,1516.625,0,1,,,,,,,,,,\r\n") != NULL);
    CHECK(strstr(contents, "3,reference_set,4294967245,1,,,,84000.125,,,,,,,,,,,,,,,,,,,\r\n") != NULL);
    CHECK(strstr(contents, "3,reference_clear,4294967345,,,,,,,,,,,,,,,,,,,,,,,,\r\n") != NULL);
    CHECK(strstr(contents, "3,sample,4294967345,2,,,0,,0,10,,,,,,0,0,,,,,,,,,,\r\n") != NULL);
    CHECK(strstr(contents, "3,sample,4294967345,3,84000.125,-2.375,0,,3,1,,,,,,0,0,,,,,,,,,,\r\n") != NULL);
    const char *first_imu = strstr(contents, "3,imu,4294967245,1,,,1,,,,,,,,,,,9807,-9807,19613,-500000,250000,-250000,8,,,\r\n");
    const char *last_imu = strstr(contents, "3,imu,4301487345,3,,,1,,,,,,,,,,,9807,-9807,19613,-500000,250000,-250000,8,,,\r\n");
    CHECK(first_imu != NULL && last_imu != NULL && first_imu < last_imu);
    CHECK(first_imu != NULL && last_imu != NULL &&
          strstr(first_imu + sizeof "3,imu," - 1U, ",imu,") == last_imu + 1);
    CHECK(last_imu != NULL && strstr(last_imu + sizeof "3,imu," - 1U, ",imu,") == NULL);
    CHECK(strstr(contents, ",499,84000.125,") != NULL);
    CHECK(strstr(contents, ",500,84000.125,") == NULL);
    CHECK(strstr(contents, ",604,84000.125,-2.375,") != NULL);
    CHECK(strstr(contents, ",,,,,,,,104,0,4,,,,,,,,,,,,1,2,6\r\n") != NULL);
    CHECK(strstr(contents, ",604,84000.125,-2.375,1,,1,1,,,,-0.250,1516.500,1,1,,,,,,,,,,\r\n") != NULL);
    unsigned commas = 0U;
    bool rectangular = true;
    for (const char *p = contents; *p != '\0'; ++p) {
        if (*p == ',') {
            ++commas;
        } else if (*p == '\n') {
            rectangular = rectangular && commas == 26U && p[-1] == '\r';
            commas = 0U;
        }
    }
    CHECK(rectangular && commas == 0U);

    fail_write = true;
    now_us += 1000000U;
    CHECK(SdLogger_RequestFinish() && g_sd_logger_state == SD_LOGGER_FINISHING);
    imu.sequence = 4U;
    SdLogger_ImuSample(now_us, &imu);
    CHECK(g_sd_logger_imu_sample_drops == 1U);
    SdLogger_Poll();
    CHECK(g_sd_logger_state == SD_LOGGER_FAILED && g_sd_logger_fs_result == FR_DISK_ERR);
    CHECK(g_sd_logger_unconfirmed_rows != 0U);
    CHECK(SdLogger_Sample(now_us, &sample, BMP388_OK, BMP388_SAMPLE_VALID, no_altitudes) == 605U);
    CHECK(g_sd_logger_sample_drops == 105U);
    SdLogger_ImuSample(now_us, &imu);
    CHECK(g_sd_logger_imu_sample_drops == 2U);
}

void Test_Done(void) { for (;;) {} }
