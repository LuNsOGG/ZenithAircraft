#include "application.h"
#include "barometric_altitude.h"
#include "bmi160.h"
#include "bz251.h"
#include "main.h"
#include "qmc5883.h"
#include "sd_export.h"
#include "serial_output.h"
#include "usart2.h"
#include "tusb.h"

#include <string.h>

volatile uint32_t test_count, test_failures, test_first_failure;
#define CHECK(condition) do {                                           \
    ++test_count;                                                       \
    if (!(condition)) {                                                 \
        if (test_failures++ == 0U) test_first_failure = __LINE__;         \
    }                                                                   \
} while (0)

volatile uint32_t g_tim2_irq_count;
volatile bz251_fix_t g_bz251_fix;
volatile bz251_status_t g_bz251_status;
volatile qmc5883_sample_t g_qmc5883_sample;
volatile qmc5883_status_t g_qmc5883_status;
volatile usart2_status_t g_usart2_status;
volatile bmi160_sample_t g_bmi160_sample;
volatile bmi160_status_t g_bmi160_status;
volatile double g_bmp388_pressure_pa, g_bmp388_temperature_c, g_bmp388_sample_rate_hz;
volatile double g_baro_altitude_filtered_m, g_baro_altitude_estimated_filtered_m;
volatile double g_baro_reference_pa, g_baro_reference_std_pa;
volatile uint32_t g_bmp388_rate_valid, g_bmp388_error_count, g_bmp388_event_overrun_count;
volatile uint32_t g_baro_valid, g_baro_estimated_valid, g_baro_reference_ready, g_baro_state;
volatile uint32_t g_baro_state_elapsed_ms, g_baro_reference_samples, g_baro_zero_request;

static const char *commands;
static uint32_t time_us, free_bytes, alt_frames, imu_frames, gps_frames, sd_requests;
static bool connected;
static char gps_line[512];
static char mag_line[192];
static uint32_t mag_frames;

uint32_t Platform_TimeUs(void) { return time_us; }
bool Bmi160_IsFresh(uint32_t tick_ms) { (void)tick_ms; return true; }
bool tud_mounted(void) { return connected; }
bool tud_cdc_n_connected(uint8_t interface) { (void)interface; return connected; }
void tud_task_ext(uint32_t timeout_ms, bool in_isr) { (void)timeout_ms; (void)in_isr; }

bool SdExport_Request(const char *command)
{
    ++sd_requests;
    return strcmp(command, "SD GET") == 0;
}

uint32_t tud_cdc_n_available(uint8_t interface)
{
    (void)interface;
    return commands != NULL && *commands != '\0' ? 1U : 0U;
}

uint32_t tud_cdc_n_read(uint8_t interface, void *buffer, uint32_t size)
{
    (void)interface;
    CHECK(size == 1U && commands != NULL && *commands != '\0');
    *(uint8_t *)buffer = (uint8_t)*commands++;
    return 1U;
}

uint32_t tud_cdc_n_write_available(uint8_t interface)
{
    (void)interface;
    return free_bytes;
}

uint32_t tud_cdc_n_write(uint8_t interface, const void *buffer, uint32_t length)
{
    (void)interface;
    const char *line = buffer;
    CHECK(length < sizeof gps_line && length <= free_bytes && line[length - 1U] == '\n');
    free_bytes -= length;
    if (strncmp(line, "{\"v\":1,", 7U) == 0) {
        ++alt_frames;
    } else if (strncmp(line, "{\"imu\":1,", 9U) == 0) {
        ++imu_frames;
    } else if (strncmp(line, "{\"gps\":1,", 9U) == 0 && length < sizeof gps_line) {
        memcpy(gps_line, line, length);
        gps_line[length] = '\0';
        ++gps_frames;
    } else if (strncmp(line, "{\"mag\":1,", 9U) == 0 && length < sizeof mag_line) {
        memcpy(mag_line, line, length);
        mag_line[length] = '\0';
        ++mag_frames;
    } else {
        CHECK(false);
    }
    return length;
}

uint32_t tud_cdc_n_write_flush(uint8_t interface) { (void)interface; return 0U; }

static void Service(uint32_t now_us, uint32_t free)
{
    time_us = now_us;
    g_tim2_irq_count = now_us / 1000U;
    g_bmi160_sample.time_ms = g_tim2_irq_count;
    free_bytes = free;
    SerialOutput_Poll();
}

void Test_Done(void)
{
    for (;;) {}
}

void Test_Run(void)
{
    connected = true;
    g_usb_ready = 1U;
    g_baro_valid = g_baro_estimated_valid = g_baro_reference_ready = 1U;
    g_bmi160_status.address = 0x69U;
    g_bmi160_status.chip_id = 0xD1U;
    g_bmi160_status.state = BMI160_RUNNING;
    g_bz251_fix = (bz251_fix_t){.sequence = 12U, .time_ms = 105U, .protocol = BZ251_NMEA,
                              .valid = BZ251_POSITION, .latitude_e7 = 195000000,
                              .longitude_e7 = -992500000};
    g_bz251_status.baud = 115200U;
    commands = "IMU ON\nGPS ON\nSD GET\n";
    Service(50000U, 1024U);
    Service(100000U, 1024U);
    Service(125000U, 1024U);
    CHECK(alt_frames == 2U && imu_frames == 2U && gps_frames == 1U);
    CHECK(sd_requests == 1U && g_usb_command_error_count == 0U);
    CHECK(strstr(gps_line, "\"seq\":12,\"ms\":105,\"age_ms\":20,\"proto\":1,\"valid\":1") != NULL);
    CHECK(strstr(gps_line, "\"lat_e7\":195000000,\"lon_e7\":-992500000") != NULL);
    Service(150000U, 1024U);
    Service(200000U, 1024U);
    Service(225000U, 600U);
    CHECK(alt_frames == 4U && imu_frames == 4U && gps_frames == 1U);
    CHECK(g_usb_drop_count == 0U && g_usb_imu_drop_count == 0U && g_usb_gps_drop_count == 1U);

    commands = "GPS OFF\n";
    Service(250000U, 1024U);
    Service(325000U, 1024U);
    Service(350000U, 1024U);
    CHECK(alt_frames == 6U && imu_frames == 6U && gps_frames == 1U);
    commands = "GPS ON\n";
    Service(2650000U, 1024U);
    Service(2675000U, 1024U);
    CHECK(gps_frames == 2U && strstr(gps_line, "\"age_ms\":-1,\"proto\":0,\"valid\":0") != NULL);
    tud_cdc_line_state_cb(0U, false, false);
    Service(2700000U, 1024U);
    Service(2800000U, 1024U);
    Service(2825000U, 1024U);
    CHECK(alt_frames == 9U && imu_frames == 7U && gps_frames == 2U);

    CHECK(mag_frames == 0U);
    g_qmc5883_sample = (qmc5883_sample_t){
        .sequence = 7U, .time_ms = 2880U, .axes = {-32768, 0, 32767}, .valid = true
    };
    g_qmc5883_status.model = QMC5883_L;
    commands = "GPS ON\nMAG ON\n";
    Service(2850000U, 1024U);
    Service(2875000U, 1024U);
    Service(2885000U, 1024U);
    CHECK(gps_frames == 3U && strstr(gps_line, "\"age_ms\":-1,\"proto\":0,\"valid\":0") != NULL);
    CHECK(mag_frames == 1U && strstr(mag_line, "\"age_ms\":5,\"ok\":1,\"model\":1") != NULL);
    CHECK(strstr(mag_line, "\"b_lsb\":[-32768,0,32767]") != NULL);
    CHECK(strstr(mag_line, "\"heading_cdeg\":18000") != NULL);
    commands = "GPS OFF\n";
    g_qmc5883_sample.time_ms = 2950U;
    g_qmc5883_sample.axes[0] = 0;
    g_qmc5883_sample.axes[1] = -200;
    Service(2950000U, 1024U);
    Service(2985000U, 1024U);
    CHECK(mag_frames == 2U && strstr(mag_line, "\"heading_cdeg\":27000") != NULL);
    g_qmc5883_sample.time_ms = 3050U;
    g_qmc5883_sample.axes[1] = 0;
    Service(3050000U, 1024U);
    Service(3085000U, 1024U);
    CHECK(mag_frames == 3U && strstr(mag_line, "\"heading_cdeg\":null") != NULL);
    Service(3300000U, 1024U);
    Service(3325000U, 1024U);
    CHECK(mag_frames == 4U && strstr(mag_line, "\"age_ms\":-1,\"ok\":0") != NULL);
    CHECK(strstr(mag_line, "\"b_lsb\":null") != NULL);
    CHECK(strstr(mag_line, "\"heading_cdeg\":null") != NULL);
    commands = "MAG OFF\n";
    Service(3450000U, 1024U);
    Service(3475000U, 1024U);
    CHECK(mag_frames == 4U);
    Test_Done();
}
