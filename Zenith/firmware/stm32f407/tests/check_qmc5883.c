#include "mag_i2c.h"
#include "qmc5883.h"

volatile uint32_t test_count, test_failures, test_first_failure;
static uint8_t address, id, ready;
static unsigned writes;
static bool fail_read;

#define CHECK(condition) do { \
    ++test_count; \
    if (!(condition) && test_failures++ == 0U) test_first_failure = __LINE__; \
} while (0)

void MagI2c_Init(void) { writes = 0U; }

bool MagI2c_Read(uint8_t device, uint8_t reg, uint8_t *data, size_t length)
{
    if (device != address || fail_read) return false;
    const bool model_l = address != 0x2CU;
    if (reg == (model_l ? 0x0DU : 0U) && length == 1U) {
        *data = id;
    } else if (reg == (model_l ? 0x06U : 0x09U) && length == 1U) {
        *data = ready;
    } else if (reg == (model_l ? 0U : 1U) && length == 6U) {
        const uint8_t axes[] = {0xFEU, 0xFFU, 0x34U, 0x12U, 0x00U, 0x80U};
        for (size_t i = 0U; i < length; ++i) data[i] = axes[i];
    } else {
        CHECK(false);
        return false;
    }
    return true;
}

bool MagI2c_Write(uint8_t device, uint8_t reg, uint8_t value)
{
    CHECK(device == address);
    if (address != 0x2CU) {
        CHECK(writes % 2U == 0U ? reg == 0x0BU && value == 1U :
                                  reg == 0x09U && value == 0x15U);
    } else {
        const uint8_t regs[] = {0x0AU, 0x0BU, 0x0AU};
        const uint8_t values[] = {0U, 0x08U, 0x07U};
        CHECK(reg == regs[writes % 3U] && value == values[writes % 3U]);
    }
    ++writes;
    return true;
}

void Test_Done(void) { for (;;) {} }

void Test_Run(void)
{
    address = 0x0DU;
    id = 0xFFU;
    ready = 1U;
    Qmc5883_Init();
    Qmc5883_Poll(0U);
    CHECK(g_qmc5883_status.model == QMC5883_L && !g_qmc5883_sample.valid && writes == 2U);
    Qmc5883_Poll(49U);
    CHECK(g_qmc5883_sample.sequence == 0U);
    Qmc5883_Poll(50U);
    CHECK(g_qmc5883_sample.valid && g_qmc5883_sample.sequence == 1U);
    CHECK(g_qmc5883_sample.axes[0] == -2 && g_qmc5883_sample.axes[1] == 0x1234 &&
          g_qmc5883_sample.axes[2] == -32768);
    ready = 3U;
    Qmc5883_Poll(100U);
    CHECK(!g_qmc5883_sample.valid && g_qmc5883_status.error == QMC5883_OVERFLOW);
    ready = 1U;
    Qmc5883_Poll(150U);
    CHECK(g_qmc5883_sample.valid && g_qmc5883_sample.sequence == 2U);
    fail_read = true;
    Qmc5883_Poll(200U);
    CHECK(!g_qmc5883_sample.valid && g_qmc5883_status.error == QMC5883_BUS_ERROR);
    fail_read = false;
    Qmc5883_Poll(1199U);
    CHECK(writes == 2U);
    Qmc5883_Poll(1200U);
    CHECK(writes == 4U);
    Qmc5883_Poll(1250U);
    CHECK(g_qmc5883_sample.valid && g_qmc5883_sample.sequence == 3U);

    address = 0x2CU;
    id = 0U;
    Qmc5883_Init();
    Qmc5883_Poll(0U);
    CHECK(g_qmc5883_status.error == QMC5883_NOT_FOUND && writes == 0U);
    id = 0x80U;
    Qmc5883_Poll(1000U);
    CHECK(g_qmc5883_status.model == QMC5883_P && writes == 3U);
    Qmc5883_Poll(1050U);
    CHECK(g_qmc5883_sample.valid && g_qmc5883_sample.axes[0] == -2);
    ready = 0U;
    Qmc5883_Poll(1300U);
    CHECK(!g_qmc5883_sample.valid && g_qmc5883_status.error == QMC5883_NO_DATA);

    address = 0x0CU;
    id = 0x01U;
    Qmc5883_Init();
    Qmc5883_Poll(0U);
    CHECK(g_qmc5883_status.error == QMC5883_NOT_FOUND && writes == 0U);
    id = 0xFFU;
    ready = 1U;
    Qmc5883_Poll(1000U);
    Qmc5883_Poll(1050U);
    CHECK(g_qmc5883_status.model == QMC5883_L && writes == 2U && g_qmc5883_sample.valid);
    Test_Done();
}
