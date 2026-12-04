#include "bmi160.h"
#include "i2c1.h"
#include "main.h"

#include <string.h>

volatile uint32_t test_count, test_failures, test_first_failure;
#define CHECK(condition) do {                                           \
    ++test_count;                                                       \
    if (!(condition)) {                                                 \
        if (test_failures++ == 0U) test_first_failure = __LINE__;         \
    }                                                                   \
} while (0)

static uint32_t tick;
static uint32_t motion_epoch, consumed_slot;
static uint32_t command_times[3];
static uint32_t commands;
static uint8_t address, id, ready_flags;
static uint8_t config[4];
static bool wrong_config;
static i2c1_result_t fault;

uint32_t Platform_TimeUs(void) { return tick * 1000U + 137U; }

i2c1_result_t I2c1_Write(uint8_t slave, uint8_t reg, uint8_t value)
{
    CHECK(slave == address);
    if (reg == 0x7EU) {
        const uint8_t expected[] = {0xB6U, 0x11U, 0x15U};
        const uint32_t index = commands++ % 3U;
        CHECK(value == expected[index]);
        command_times[index] = tick;
        if (index == 0U) memset(config, 0, sizeof config);
    } else {
        CHECK(reg >= 0x40U && reg <= 0x43U);
        config[reg - 0x40U] = value;
    }
    return I2C1_OK;
}

i2c1_result_t I2c1_Read(uint8_t slave, uint8_t reg, uint8_t *data, size_t length)
{
    if (slave != address) return I2C1_NACK;
    if (fault != I2C1_OK) return fault;
    switch (reg) {
    case 0x00U:
        CHECK(length == 1U);
        data[0] = id;
        break;
    case 0x02U:
        CHECK(length == 2U);
        data[0] = 0U;
        data[1] = 0x14U;
        break;
    case 0x40U:
        CHECK(length == sizeof config);
        memcpy(data, config, sizeof config);
        if (wrong_config) data[1] = 0x03U;
        break;
    case 0x1BU:
        CHECK(length == 1U);
        data[0] = (tick - motion_epoch) / 5U == consumed_slot ? 0U : ready_flags;
        break;
    case 0x0CU: {
        /* Gyro (-32768, 16384, -16384), acceleration (8192, -8192, 16384). */
        static const uint8_t sample[] = {0x00, 0x80, 0x00, 0x40, 0x00, 0xC0,
                                         0x00, 0x20, 0x00, 0xE0, 0x00, 0x40};
        CHECK(length == sizeof sample);
        memcpy(data, sample, sizeof sample);
        consumed_slot = (tick - motion_epoch) / 5U;
        break;
    }
    default:
        CHECK(false);
        return I2C1_BUS_ERROR;
    }
    return I2C1_OK;
}

static void Advance(uint32_t milliseconds)
{
    for (uint32_t i = 0; i < milliseconds; ++i) {
        const uint32_t previous = g_bmi160_sample.sequence;
        const bool published = Bmi160_Poll(++tick);
        CHECK(g_bmi160_sample.sequence == previous + (published ? 1U : 0U));
        if (published) {
            CHECK(g_bmi160_sample.valid && g_bmi160_sample.time_ms == tick);
            CHECK(g_bmi160_sample.time_us == Platform_TimeUs());
        }
    }
}

void Test_Done(void)
{
    for (;;) {}
}

void Test_Run(void)
{
    tick = UINT32_MAX - 45U;
    motion_epoch = tick;
    consumed_slot = UINT32_MAX;
    address = 0x69U;
    id = 0xD1U;
    ready_flags = 0xC0U;
    Bmi160_Init(tick);
    Advance(200U);
    CHECK(g_bmi160_status.state == BMI160_RUNNING);
    CHECK(g_bmi160_status.address == 0x69U && g_bmi160_status.chip_id == 0xD1U);
    CHECK(config[0] == 0x29U && config[1] == 0x05U && config[2] == 0x29U && config[3] == 0x02U);
    CHECK(command_times[1] - command_times[0] >= 15U);
    CHECK(command_times[2] - command_times[1] >= 8U);
    CHECK(g_bmi160_sample.sequence > 1U && Bmi160_IsFresh(tick));
    CHECK(g_bmi160_sample.accel_mm_s2[0] == 9807 && g_bmi160_sample.accel_mm_s2[1] == -9807);
    CHECK(g_bmi160_sample.accel_mm_s2[2] == 19613);
    CHECK(g_bmi160_sample.gyro_mdeg_s[0] == -500000 && g_bmi160_sample.gyro_mdeg_s[1] == 250000);
    CHECK(g_bmi160_sample.gyro_mdeg_s[2] == -250000);
    CHECK(g_bmi160_sample.saturated_axes == (1U << 3));
    CHECK(Bmi160_IsFresh(g_bmi160_sample.time_ms + 99U));
    CHECK(!Bmi160_IsFresh(g_bmi160_sample.time_ms + 100U));

    const uint32_t rate_start = g_bmi160_sample.sequence;
    Advance(1000U);
    CHECK(g_bmi160_sample.sequence - rate_start == 200U);

    const uint32_t previous_sequence = g_bmi160_sample.sequence;
    ready_flags = 0x80U;
    Advance(130U);
    CHECK(g_bmi160_status.error == BMI160_DATA_TIMEOUT);
    CHECK(!g_bmi160_sample.valid && g_bmi160_sample.sequence == previous_sequence);
    address = 0x68U;
    ready_flags = 0xC0U;
    Advance(1250U);
    CHECK(g_bmi160_status.address == address && g_bmi160_status.errors == 1U);
    CHECK(Bmi160_IsFresh(tick) && g_bmi160_sample.sequence > previous_sequence);

    fault = I2C1_TIMEOUT;
    Advance(30U);
    CHECK(g_bmi160_status.error == BMI160_BUS_TIMEOUT && !Bmi160_IsFresh(tick));
    fault = I2C1_OK;

    id = 0x24U;
    Bmi160_Init(tick);
    Advance(20U);
    CHECK(g_bmi160_status.error == BMI160_ID_MISMATCH && g_bmi160_status.chip_id == id);
    CHECK(!g_bmi160_sample.valid && g_bmi160_status.address == 0U);

    id = 0xD1U;
    wrong_config = true;
    Bmi160_Init(tick);
    Advance(200U);
    CHECK(g_bmi160_status.error == BMI160_CONFIG_ERROR && g_bmi160_sample.sequence == 0U);
}
