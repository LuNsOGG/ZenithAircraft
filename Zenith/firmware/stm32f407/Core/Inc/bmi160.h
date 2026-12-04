#ifndef ZENITH_BMI160_H
#define ZENITH_BMI160_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BMI160_WAITING,
    BMI160_CONFIGURING,
    BMI160_RUNNING,
    BMI160_RETRYING
} bmi160_state_t;

typedef enum {
    BMI160_NO_ERROR,
    BMI160_NO_RESPONSE,
    BMI160_ID_MISMATCH,
    BMI160_BUS_TIMEOUT,
    BMI160_BUS_ERROR,
    BMI160_CONFIG_ERROR,
    BMI160_DATA_TIMEOUT
} bmi160_error_t;

typedef struct {
    uint32_t sequence;
    uint32_t time_ms; /* TIM2 tick of the poll that read this sample. */
    uint32_t time_us; /* TIM5 immediately before the six-axis read. */
    int32_t accel_mm_s2[3];
    int32_t gyro_mdeg_s[3];
    uint8_t saturated_axes; /* Bits 0-2 accel X/Y/Z, 3-5 gyro X/Y/Z. */
    bool valid;
} bmi160_sample_t;

typedef struct {
    bmi160_state_t state;
    bmi160_error_t error;
    uint32_t errors;
    uint8_t address; /* 7-bit address, 0 until an ID matches. */
    uint8_t chip_id;
    uint8_t pmu_status;
    uint8_t error_reg;
    uint8_t status;
} bmi160_status_t;

/* Single foreground writer, also visible in the SWD Watch panel. */
extern volatile bmi160_sample_t g_bmi160_sample;
extern volatile bmi160_status_t g_bmi160_status;

void Bmi160_Init(uint32_t tick_ms);
/* True only on the call that publishes a new register burst. */
bool Bmi160_Poll(uint32_t tick_ms);
bool Bmi160_IsFresh(uint32_t tick_ms);

#endif
