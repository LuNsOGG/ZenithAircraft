#include "bmi160.h"
#include "i2c1.h"
#include "main.h"

#include <math.h>

#define CHIP_ID_REG 0x00U
#define CHIP_ID 0xD1U
#define ERROR_REG 0x02U
#define MOTION_REG 0x0CU
#define STATUS_REG 0x1BU
#define ACC_CONF_REG 0x40U
#define CMD_REG 0x7EU
#define SOFT_RESET 0xB6U
#define ACC_NORMAL 0x11U
#define GYRO_NORMAL 0x15U
#define ACC_GYRO_NORMAL 0x14U
#define ACC_GYRO_READY 0xC0U
#define ADDRESS_LOW 0x68U
#define ADDRESS_HIGH 0x69U
#define POLL_PERIOD_MS 2U
#define STALE_MS 100U
#define RETRY_MS 1000U

/* ACC_CONF, ACC_RANGE, GYR_CONF, GYR_RANGE. Normal filters, ODR 200 Hz. */
static const uint8_t configuration[] = {0x29U, 0x05U, 0x29U, 0x02U};
#define ACCEL_SCALE (9806.65f / 8192.0f) /* mm/s² per LSB at ±4 g */
#define GYRO_SCALE (500000.0f / 32768.0f) /* mdeg/s per LSB at ±500 deg/s */

typedef enum {
    PROBE_LOW, PROBE_HIGH, RESET, CONFIGURE, START_ACCEL, START_GYRO,
    VERIFY_MODE, VERIFY_CONFIG, CHECK_DATA
} bmi160_step_t;

volatile bmi160_sample_t g_bmi160_sample;
volatile bmi160_status_t g_bmi160_status;

static bmi160_step_t step;
static uint32_t step_tick_ms, delay_ms, last_ready_ms;
static size_t config_index;
static bool other_id_seen;

static void Schedule(bmi160_step_t next_step, uint32_t tick_ms, uint32_t wait_ms)
{
    step = next_step;
    step_tick_ms = tick_ms;
    delay_ms = wait_ms;
}

void Bmi160_Init(uint32_t tick_ms)
{
    g_bmi160_status = (bmi160_status_t){0};
    g_bmi160_sample = (bmi160_sample_t){0};
    other_id_seen = false;
    Schedule(PROBE_LOW, tick_ms, 10U);
}

static void Retry(bmi160_error_t error, uint32_t tick_ms)
{
    g_bmi160_sample.valid = false;
    g_bmi160_status.state = BMI160_RETRYING;
    g_bmi160_status.error = error;
    ++g_bmi160_status.errors;
    Schedule(PROBE_LOW, tick_ms, RETRY_MS);
}

static bool CheckBus(i2c1_result_t result, uint32_t tick_ms)
{
    switch (result) {
    case I2C1_OK: return true;
    case I2C1_NACK: Retry(BMI160_NO_RESPONSE, tick_ms); break;
    case I2C1_TIMEOUT: Retry(BMI160_BUS_TIMEOUT, tick_ms); break;
    case I2C1_BUS_ERROR: Retry(BMI160_BUS_ERROR, tick_ms); break;
    }
    return false;
}

static void Probe(uint8_t address, uint32_t tick_ms)
{
    if (address == ADDRESS_LOW) {
        other_id_seen = false;
        g_bmi160_status.address = g_bmi160_status.chip_id = 0U;
        g_bmi160_status.pmu_status = g_bmi160_status.error_reg = g_bmi160_status.status = 0U;
    }
    uint8_t id;
    const i2c1_result_t result = I2c1_Read(address, CHIP_ID_REG, &id, 1U);
    if (result == I2C1_OK) {
        g_bmi160_status.chip_id = id;
        if (id == CHIP_ID) {
            g_bmi160_status.address = address;
            g_bmi160_status.state = BMI160_CONFIGURING;
            Schedule(RESET, tick_ms, 0U);
            return;
        }
        other_id_seen = true;
    } else if (result != I2C1_NACK) {
        (void)CheckBus(result, tick_ms);
        return;
    }
    if (address == ADDRESS_LOW) {
        Schedule(PROBE_HIGH, tick_ms, 0U);
    } else {
        Retry(other_id_seen ? BMI160_ID_MISMATCH : BMI160_NO_RESPONSE, tick_ms);
    }
}

static int32_t SignedLE(const uint8_t *data)
{
    const uint32_t word = (uint32_t)data[0] | ((uint32_t)data[1] << 8);
    return word < 0x8000U ? (int32_t)word : (int32_t)word - 0x10000;
}

static void Publish(const uint8_t data[12], uint32_t tick_ms, uint32_t time_us)
{
    bmi160_sample_t sample = {
        .sequence = g_bmi160_sample.sequence + 1U,
        .time_ms = tick_ms,
        .time_us = time_us,
        .valid = true
    };
    for (size_t axis = 0; axis < 3U; ++axis) {
        const int32_t gyro = SignedLE(&data[2U * axis]);
        const int32_t accel = SignedLE(&data[6U + 2U * axis]);
        sample.gyro_mdeg_s[axis] = (int32_t)lroundf((float)gyro * GYRO_SCALE);
        sample.accel_mm_s2[axis] = (int32_t)lroundf((float)accel * ACCEL_SCALE);
        if (accel == INT16_MIN || accel == INT16_MAX) {
            sample.saturated_axes |= (uint8_t)(1U << axis);
        }
        if (gyro == INT16_MIN || gyro == INT16_MAX) {
            sample.saturated_axes |= (uint8_t)(1U << (axis + 3U));
        }
    }
    g_bmi160_sample = sample;
    last_ready_ms = tick_ms;
}

bool Bmi160_Poll(uint32_t tick_ms)
{
    if ((uint32_t)(tick_ms - step_tick_ms) < delay_ms) {
        return false;
    }
    const uint8_t address = g_bmi160_status.address;
    uint8_t data[12];
    switch (step) {
    case PROBE_LOW:
        Probe(ADDRESS_LOW, tick_ms);
        break;
    case PROBE_HIGH:
        Probe(ADDRESS_HIGH, tick_ms);
        break;
    case RESET:
        if (CheckBus(I2c1_Write(address, CMD_REG, SOFT_RESET), tick_ms)) {
            config_index = 0U;
            Schedule(CONFIGURE, tick_ms, 15U);
        }
        break;
    case CONFIGURE:
        if (CheckBus(I2c1_Write(address, (uint8_t)(ACC_CONF_REG + config_index),
                                configuration[config_index]), tick_ms)) {
            ++config_index;
            const bmi160_step_t next = config_index == sizeof configuration ? START_ACCEL : CONFIGURE;
            Schedule(next, tick_ms, 5U);
        }
        break;
    case START_ACCEL:
        if (CheckBus(I2c1_Write(address, CMD_REG, ACC_NORMAL), tick_ms)) {
            Schedule(START_GYRO, tick_ms, 8U);
        }
        break;
    case START_GYRO:
        if (CheckBus(I2c1_Write(address, CMD_REG, GYRO_NORMAL), tick_ms)) {
            Schedule(VERIFY_MODE, tick_ms, 90U);
        }
        break;
    case VERIFY_MODE:
        if (CheckBus(I2c1_Read(address, ERROR_REG, data, 2U), tick_ms)) {
            g_bmi160_status.error_reg = data[0];
            g_bmi160_status.pmu_status = data[1];
            if ((data[0] & 0x7FU) != 0U || (data[1] & 0x3CU) != ACC_GYRO_NORMAL) {
                Retry(BMI160_CONFIG_ERROR, tick_ms);
            } else {
                Schedule(VERIFY_CONFIG, tick_ms, 0U);
            }
        }
        break;
    case VERIFY_CONFIG:
        if (CheckBus(I2c1_Read(address, ACC_CONF_REG, data, sizeof configuration), tick_ms)) {
            for (size_t i = 0; i < sizeof configuration; ++i) {
                if (data[i] != configuration[i]) {
                    Retry(BMI160_CONFIG_ERROR, tick_ms);
                    return false;
                }
            }
            g_bmi160_status.state = BMI160_RUNNING;
            g_bmi160_status.error = BMI160_NO_ERROR;
            last_ready_ms = tick_ms;
            Schedule(CHECK_DATA, tick_ms, 0U);
        }
        break;
    case CHECK_DATA:
        if (!CheckBus(I2c1_Read(address, STATUS_REG, data, 1U), tick_ms)) {
            break;
        }
        g_bmi160_status.status = data[0];
        if ((data[0] & ACC_GYRO_READY) == ACC_GYRO_READY) {
            /* Read both axes groups now instead of waiting another main-loop tick. */
            const uint32_t time_us = Platform_TimeUs();
            if (CheckBus(I2c1_Read(address, MOTION_REG, data, sizeof data), tick_ms)) {
                Publish(data, tick_ms, time_us);
                Schedule(CHECK_DATA, tick_ms, POLL_PERIOD_MS);
                return true;
            }
        } else if ((uint32_t)(tick_ms - last_ready_ms) >= STALE_MS) {
            Retry(BMI160_DATA_TIMEOUT, tick_ms);
        } else {
            Schedule(CHECK_DATA, tick_ms, POLL_PERIOD_MS);
        }
        break;
    }
    return false;
}

bool Bmi160_IsFresh(uint32_t tick_ms)
{
    return g_bmi160_sample.valid &&
        (uint32_t)(tick_ms - g_bmi160_sample.time_ms) < STALE_MS;
}
