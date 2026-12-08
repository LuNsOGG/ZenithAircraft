#include "qmc5883.h"
#include "mag_i2c.h"

#define POLL_MS 50U
#define RETRY_MS 1000U
#define DATA_READY 1U
#define OVERFLOW 2U

typedef struct {
    uint8_t address, id_reg, id, setup_reg, setup_value, mode_reg, mode_value;
    uint8_t status_reg, data_reg;
    qmc5883_model_t model;
} device_t;

static const device_t devices[] = {
    /* L: SET/RESET period 1, continuous 50 Hz, ±8 gauss. */
    {0x0DU, 0x0DU, 0xFFU, 0x0BU, 0x01U, 0x09U, 0x15U, 0x06U, 0x00U, QMC5883_L},
    /* P: ±8 gauss with SET/RESET enabled, continuous 50 Hz. */
    {0x2CU, 0x00U, 0x80U, 0x0BU, 0x08U, 0x0AU, 0x07U, 0x09U, 0x01U, QMC5883_P},
    /* BZ-251 rev. 1.0 documents 0x0C. Require the L identity before writing. */
    {0x0CU, 0x0DU, 0xFFU, 0x0BU, 0x01U, 0x09U, 0x15U, 0x06U, 0x00U, QMC5883_L}
};

volatile qmc5883_sample_t g_qmc5883_sample;
volatile qmc5883_status_t g_qmc5883_status;
static const device_t *active;
static uint32_t next_poll, last_sample_at;

void Qmc5883_Init(void)
{
    MagI2c_Init();
    active = NULL;
    next_poll = 0U;
    last_sample_at = 0U;
    g_qmc5883_sample = (qmc5883_sample_t){0};
    g_qmc5883_status = (qmc5883_status_t){.error = QMC5883_NOT_FOUND};
}

static void RestartProbe(uint32_t now, qmc5883_error_t error)
{
    active = NULL;
    g_qmc5883_status.error = error;
    g_qmc5883_status.model = QMC5883_NONE;
    ++g_qmc5883_status.errors;
    g_qmc5883_sample.valid = false;
    next_poll = now + RETRY_MS;
}

static void Probe(uint32_t now)
{
    for (size_t i = 0U; i < sizeof devices / sizeof devices[0]; ++i) {
        const device_t *const device = &devices[i];
        uint8_t id;
        if (!MagI2c_Read(device->address, device->id_reg, &id, 1U) || id != device->id) {
            continue;
        }
        if ((device->model == QMC5883_P &&
             !MagI2c_Write(device->address, device->mode_reg, 0U)) ||
            !MagI2c_Write(device->address, device->setup_reg, device->setup_value) ||
            !MagI2c_Write(device->address, device->mode_reg, device->mode_value)) {
            RestartProbe(now, QMC5883_BUS_ERROR);
            return;
        }
        active = device;
        last_sample_at = now;
        g_qmc5883_status.model = device->model;
        g_qmc5883_status.error = QMC5883_OK;
        return;
    }
    RestartProbe(now, QMC5883_NOT_FOUND);
}

void Qmc5883_Poll(uint32_t now)
{
    if ((int32_t)(now - next_poll) < 0) {
        return;
    }
    next_poll = now + POLL_MS;
    if (active == NULL) {
        Probe(now);
        return;
    }
    uint8_t status, data[6];
    if (!MagI2c_Read(active->address, active->status_reg, &status, 1U)) {
        RestartProbe(now, QMC5883_BUS_ERROR);
        return;
    }
    if ((status & (DATA_READY | OVERFLOW)) == 0U) {
        if ((uint32_t)(now - last_sample_at) >= QMC5883_FRESH_MS) {
            RestartProbe(now, QMC5883_NO_DATA);
        }
        return;
    }
    if (!MagI2c_Read(active->address, active->data_reg, data, sizeof data)) {
        RestartProbe(now, QMC5883_BUS_ERROR);
        return;
    }
    last_sample_at = now;
    if ((status & OVERFLOW) != 0U) {
        g_qmc5883_sample.valid = false;
        g_qmc5883_status.error = QMC5883_OVERFLOW;
        ++g_qmc5883_status.errors;
        return;
    }
    qmc5883_sample_t sample = {
        .sequence = g_qmc5883_sample.sequence + 1U, .time_ms = now, .valid = true
    };
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        sample.axes[axis] = (int16_t)((uint16_t)data[axis * 2U] |
                            ((uint16_t)data[axis * 2U + 1U] << 8U));
    }
    g_qmc5883_sample = sample;
    g_qmc5883_status.error = QMC5883_OK;
}
