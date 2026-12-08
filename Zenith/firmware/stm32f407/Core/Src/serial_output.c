#include "serial_output.h"
#include "application.h"
#include "barometric_altitude.h"
#include "bmi160.h"
#include "bz251.h"
#include "main.h"
#include "qmc5883.h"
#include "sd_export.h"
#include "usart2.h"

#include "stm32f4xx.h"
#include "tusb.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TELEMETRY_PERIOD_US 50000U
#define GPS_TELEMETRY_PERIOD_US 100000U
#define MAG_TELEMETRY_PERIOD_US 100000U
#define COMMAND_LIMIT 32U
#define TELEMETRY_FRAME_BYTES 512U

volatile uint32_t g_usb_ready;
volatile uint32_t g_usb_error;
volatile uint32_t g_usb_mounted;
volatile uint32_t g_usb_connected;
volatile uint32_t g_usb_irq_count;
volatile uint32_t g_usb_frame_count;
volatile uint32_t g_usb_drop_count;
volatile uint32_t g_usb_imu_drop_count;
volatile uint32_t g_usb_gps_drop_count;
volatile uint32_t g_usb_mag_drop_count;
volatile uint32_t g_usb_zero_count;
volatile uint32_t g_usb_command_error_count;

static uint32_t last_tx_us;
static uint32_t last_gps_tx_us;
static uint32_t last_mag_tx_us;
static uint32_t sequence;
static uint32_t command_length;
static uint32_t command_overflow;
static char command[COMMAND_LIMIT];
static bool imu_streaming;
static bool gps_streaming;
static bool mag_streaming;

/* Private development VID/PID, not a production USB identity. */
static const tusb_desc_device_t device_descriptor = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200, .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = 0xCAFE, .idProduct = 0x4001,
    .bcdDevice = 0x0100, .iManufacturer = 1, .iProduct = 2,
    .iSerialNumber = 3, .bNumConfigurations = 1
};
enum { USB_CONFIG_LENGTH = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN };
static const uint8_t configuration_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, USB_CONFIG_LENGTH, 0, 100),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, 64)
};

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&device_descriptor; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    return index == 0U ? configuration_descriptor : NULL;
}
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t descriptor[64];
    static char serial[25];
    (void)langid;
    const char *value;
    if (index == 0U) {
        descriptor[0] = (uint16_t)((TUSB_DESC_STRING << 8) | 4U);
        descriptor[1] = 0x0409;
        return descriptor;
    }
    if (index == 1U) value = "ZenithAircraft";
    else if (index == 2U) value = "Zenith Altitudes CDC";
    else if (index == 3U) {
        const volatile uint32_t *uid = (const volatile uint32_t *)UID_BASE;
        (void)snprintf(serial, sizeof(serial), "%08lX%08lX%08lX",
                       (unsigned long)uid[0], (unsigned long)uid[1], (unsigned long)uid[2]);
        value = serial;
    } else if (index == 4U) value = "Altitudes";
    else return NULL;
    size_t length = strlen(value);
    if (length > 63U) length = 63U;
    for (size_t i = 0U; i < length; ++i) descriptor[i + 1U] = (uint8_t)value[i];
    descriptor[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2U * length + 2U));
    return descriptor;
}

uint32_t tusb_time_millis_api(void) { return g_tim2_irq_count; }

void tud_cdc_line_state_cb(uint8_t interface, bool dtr, bool rts)
{
    (void)interface;
    (void)rts;
    if (!dtr) {
        imu_streaming = false;
        gps_streaming = false;
        mag_streaming = false;
    }
}

void OTG_FS_IRQHandler(void)
{
    ++g_usb_irq_count;
    tud_int_handler(0);
}

void SerialOutput_Init(void)
{
    g_usb_ready = g_usb_error = g_usb_mounted = g_usb_connected = 0U;
    g_usb_irq_count = g_usb_frame_count = g_usb_drop_count = 0U;
    g_usb_imu_drop_count = g_usb_gps_drop_count = 0U;
    g_usb_mag_drop_count = 0U;
    g_usb_zero_count = g_usb_command_error_count = 0U;
    sequence = command_length = command_overflow = 0U;
    imu_streaming = false;
    gps_streaming = false;
    mag_streaming = false;
    last_mag_tx_us = last_gps_tx_us = last_tx_us = Platform_TimeUs();
    g_usb_error = Platform_USB_Init();
    if (g_usb_error != 0U) return; /* Acquisition still runs if USB clock fails. */
    NVIC_SetPriority(OTG_FS_IRQn, 10U); /* Below sensor EXTI0 (8), above TIM2 (15). */
    if (!tusb_init()) {
        g_usb_error = 4U;
        return;
    }
    g_usb_ready = 1U;
}

static void ReceiveCommands(void)
{
    /* Bounded RX work. Storage commands are only queued here. */
    uint32_t budget = 64U;
    while (budget-- != 0U && tud_cdc_available() != 0U) {
        const char byte = (char)tud_cdc_read_char();
        if (byte == '\r') continue;
        if (byte == '\n') {
            command[command_length] = '\0';
            if (command_overflow != 0U) {
                ++g_usb_command_error_count;
            } else if (strcmp(command, "ZERO") == 0) {
                g_baro_zero_request = 1U;
                ++g_usb_zero_count;
            } else if (strcmp(command, "IMU ON") == 0) {
                imu_streaming = g_usb_connected != 0U;
            } else if (strcmp(command, "IMU OFF") == 0) {
                imu_streaming = false;
            } else if (strcmp(command, "GPS ON") == 0) {
                gps_streaming = g_usb_connected != 0U;
            } else if (strcmp(command, "GPS OFF") == 0) {
                gps_streaming = false;
            } else if (strcmp(command, "MAG ON") == 0) {
                mag_streaming = g_usb_connected != 0U;
            } else if (strcmp(command, "MAG OFF") == 0) {
                mag_streaming = false;
            } else if (!SdExport_Request(command)) {
                ++g_usb_command_error_count;
            }
            command_length = command_overflow = 0U;
        } else if (command_length < COMMAND_LIMIT - 1U && command_overflow == 0U) {
            command[command_length++] = byte;
        } else {
            command_overflow = 1U;
        }
    }
}

bool SerialOutput_TrySendExport(const char *frame, size_t length)
{
    if (g_usb_connected == 0U ||
        tud_cdc_write_available() < length + TELEMETRY_FRAME_BYTES) {
        return false;
    }
    if (tud_cdc_write(frame, (uint32_t)length) != length) {
        return false;
    }
    (void)tud_cdc_write_flush();
    return true;
}

static bool SendTelemetry(const char *frame, int length, size_t capacity)
{
    if (length <= 0 || (size_t)length >= capacity ||
        tud_cdc_write_available() < (uint32_t)length ||
        tud_cdc_write(frame, (uint32_t)length) != (uint32_t)length) {
        return false;
    }
    (void)tud_cdc_write_flush();
    return true;
}

static void SendBmi160(char *line, size_t capacity)
{
    const uint32_t tick_ms = g_tim2_irq_count;
    const bool valid = Bmi160_IsFresh(tick_ms);
    const bmi160_sample_t sample = g_bmi160_sample;
    const bmi160_status_t status = g_bmi160_status;
    const char *motion = "\"a_mm_s2\":null,\"g_mdps\":null";
    char axes[96];
    if (valid) {
        const int length = snprintf(axes, sizeof axes,
            "\"a_mm_s2\":[%ld,%ld,%ld],\"g_mdps\":[%ld,%ld,%ld]",
            (long)sample.accel_mm_s2[0], (long)sample.accel_mm_s2[1], (long)sample.accel_mm_s2[2],
            (long)sample.gyro_mdeg_s[0], (long)sample.gyro_mdeg_s[1], (long)sample.gyro_mdeg_s[2]);
        if (length <= 0 || (size_t)length >= sizeof axes) {
            ++g_usb_imu_drop_count;
            return;
        }
        motion = axes;
    }
    const int length = snprintf(line, capacity,
        "{\"imu\":1,\"seq\":%lu,\"ms\":%lu,\"age_ms\":%lu,\"ok\":%u,\"sat\":%u,"
        "\"addr\":%u,\"id\":%u,\"state\":%u,\"err\":%u,\"errors\":%lu,\"drops\":%lu,%s}\n",
        (unsigned long)sample.sequence, (unsigned long)sample.time_ms,
        (unsigned long)(valid ? tick_ms - sample.time_ms : 0U),
        valid ? 1U : 0U, valid ? (unsigned)sample.saturated_axes : 0U,
        (unsigned)status.address, (unsigned)status.chip_id, (unsigned)status.state,
        (unsigned)status.error, (unsigned long)status.errors, (unsigned long)g_usb_imu_drop_count,
        motion);
    if (!SendTelemetry(line, length, capacity)) {
        ++g_usb_imu_drop_count;
    }
}

static void SendGps(void)
{
    const bz251_fix_t fix = g_bz251_fix;
    const usart2_status_t uart = g_usart2_status;
    const int32_t age_ms = Bz251_AgeMs(&fix, g_tim2_irq_count);
    const bool fresh = age_ms >= 0;
    char line[TELEMETRY_FRAME_BYTES];
    const int length = snprintf(line, sizeof line,
        "{\"gps\":1,\"seq\":%lu,\"ms\":%lu,\"age_ms\":%ld,\"proto\":%u,\"valid\":%u,"
        "\"lat_e7\":%ld,\"lon_e7\":%ld,\"alt_msl_mm\":%ld,\"speed_mm_s\":%lu,"
        "\"cog_e5\":%lu,\"sv\":%u,\"hdop_centi\":%u,\"utc_ms\":%lu,\"baud\":%lu,"
        "\"rx\":%lu,\"uart_err\":%lu,\"rx_lost\":%lu,\"bad\":%lu,\"drops\":%lu}\n",
        (unsigned long)fix.sequence, (unsigned long)fix.time_ms, (long)age_ms,
        fresh ? (unsigned)fix.protocol : 0U, fresh ? (unsigned)fix.valid : 0U,
        (long)fix.latitude_e7, (long)fix.longitude_e7, (long)fix.altitude_msl_mm,
        (unsigned long)fix.ground_speed_mm_s, (unsigned long)fix.course_e5,
        (unsigned)fix.satellites, (unsigned)fix.hdop_centi, (unsigned long)fix.utc_ms,
        (unsigned long)g_bz251_status.baud, (unsigned long)uart.bytes,
        (unsigned long)uart.errors, (unsigned long)uart.dropped,
        (unsigned long)g_bz251_status.bad_packets, (unsigned long)g_usb_gps_drop_count);
    /* Keep room in the FIFO for the next barometer and IMU frames. */
    if (length <= 0 || tud_cdc_write_available() < (uint32_t)length + TELEMETRY_FRAME_BYTES ||
        !SendTelemetry(line, length, sizeof line)) {
        ++g_usb_gps_drop_count;
    }
}

static void SendMag(void)
{
    const qmc5883_sample_t sample = g_qmc5883_sample;
    const qmc5883_status_t status = g_qmc5883_status;
    const uint32_t age = g_tim2_irq_count - sample.time_ms;
    const bool fresh = sample.valid && age < QMC5883_FRESH_MS;
    char axes[26] = "null";
    char heading[6] = "null";
    if (fresh) {
        (void)snprintf(axes, sizeof axes, "[%d,%d,%d]", (int)sample.axes[0],
                       (int)sample.axes[1], (int)sample.axes[2]);
        const int16_t x = sample.axes[0];
        const int16_t y = sample.axes[1];
        if (x != 0 || y != 0) {
            /* Level sensor with +X forward, +Y left and +Z up. Raw field only. */
            const long centidegrees = lroundf(atan2f((float)y, (float)x) * (18000.0f / 3.141592654f));
            const unsigned long wrapped = (36000UL + (unsigned long)centidegrees) % 36000UL;
            (void)snprintf(heading, sizeof heading, "%lu", wrapped);
        }
    }
    char line[192];
    const int length = snprintf(line, sizeof line,
        "{\"mag\":1,\"seq\":%lu,\"ms\":%lu,\"age_ms\":%ld,\"ok\":%u,"
        "\"model\":%u,\"err\":%u,\"errors\":%lu,\"drops\":%lu,\"b_lsb\":%s,\"heading_cdeg\":%s}\n",
        (unsigned long)sample.sequence, (unsigned long)sample.time_ms,
        fresh ? (long)age : -1L, fresh ? 1U : 0U, (unsigned)status.model,
        (unsigned)status.error, (unsigned long)status.errors, (unsigned long)g_usb_mag_drop_count, axes, heading);
    if (length <= 0 || tud_cdc_write_available() < (uint32_t)length + TELEMETRY_FRAME_BYTES ||
        !SendTelemetry(line, length, sizeof line)) {
        ++g_usb_mag_drop_count;
    }
}

void SerialOutput_Poll(void)
{
    if (g_usb_ready == 0U) return;
    tud_task_ext(0U, false);
    g_usb_mounted = tud_mounted() ? 1U : 0U;
    g_usb_connected = tud_cdc_connected() ? 1U : 0U;
    if (g_usb_connected == 0U) {
        imu_streaming = false;
        gps_streaming = false;
        mag_streaming = false;
    }
    ReceiveCommands();
    const uint32_t now = Platform_TimeUs();
    const uint32_t since_legacy_us = now - last_tx_us;
    if (since_legacy_us < TELEMETRY_PERIOD_US) {
        if (gps_streaming && since_legacy_us >= TELEMETRY_PERIOD_US / 2U &&
            (uint32_t)(now - last_gps_tx_us) >= GPS_TELEMETRY_PERIOD_US) {
            last_gps_tx_us = now;
            SendGps();
        } else if (mag_streaming && since_legacy_us >= TELEMETRY_PERIOD_US / 2U &&
                   (uint32_t)(now - last_mag_tx_us) >= MAG_TELEMETRY_PERIOD_US) {
            last_mag_tx_us = now;
            SendMag();
        }
        return;
    }
    last_tx_us = now;
    if (g_usb_connected == 0U) return;
    const uint32_t rel_ok = g_baro_valid != 0U && g_baro_reference_ready != 0U;
    const uint32_t asl_ok = g_baro_estimated_valid;
    char line[TELEMETRY_FRAME_BYTES];
    const int length = snprintf(line, sizeof(line),
        "{\"v\":1,\"seq\":%lu,\"ms\":%lu,\"p\":%.2f,\"t\":%.2f,"
        "\"rel\":%.3f,\"asl\":%.3f,\"rel_ok\":%lu,\"asl_ok\":%lu,"
        "\"state\":%lu,\"elapsed\":%lu,\"ref\":%.2f,\"n\":%lu,\"std\":%.2f,"
        "\"hz\":%.1f,\"drops\":%lu,\"err\":%lu,\"overruns\":%lu,\"zero\":%lu}\n",
        (unsigned long)++sequence, (unsigned long)g_tim2_irq_count,
        isfinite(g_bmp388_pressure_pa) ? g_bmp388_pressure_pa : 0.0,
        isfinite(g_bmp388_temperature_c) ? g_bmp388_temperature_c : 0.0,
        rel_ok != 0U ? g_baro_altitude_filtered_m : 0.0,
        asl_ok != 0U ? g_baro_altitude_estimated_filtered_m : 0.0,
        (unsigned long)rel_ok, (unsigned long)asl_ok, (unsigned long)g_baro_state,
        (unsigned long)g_baro_state_elapsed_ms, g_baro_reference_pa,
        (unsigned long)g_baro_reference_samples, g_baro_reference_std_pa,
        g_bmp388_rate_valid != 0U ? g_bmp388_sample_rate_hz : 0.0,
        (unsigned long)g_usb_drop_count, (unsigned long)g_bmp388_error_count,
        (unsigned long)g_bmp388_event_overrun_count, (unsigned long)g_usb_zero_count);
    if (!SendTelemetry(line, length, sizeof line)) {
        ++g_usb_drop_count;
        if (imu_streaming) {
            ++g_usb_imu_drop_count;
        }
        return;
    }
    ++g_usb_frame_count;
    if (imu_streaming) {
        SendBmi160(line, sizeof line);
    }
}
