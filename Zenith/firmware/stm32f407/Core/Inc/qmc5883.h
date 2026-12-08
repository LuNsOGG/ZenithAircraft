#ifndef ZENITH_QMC5883_H
#define ZENITH_QMC5883_H

#include <stdbool.h>
#include <stdint.h>

#define QMC5883_FRESH_MS 250U

typedef enum { QMC5883_NONE, QMC5883_L, QMC5883_P } qmc5883_model_t;
typedef enum {
    QMC5883_OK, QMC5883_NOT_FOUND, QMC5883_BUS_ERROR, QMC5883_OVERFLOW, QMC5883_NO_DATA
} qmc5883_error_t;

typedef struct {
    uint32_t sequence;
    uint32_t time_ms;
    int16_t axes[3];
    bool valid;
} qmc5883_sample_t;

typedef struct {
    uint32_t errors;
    qmc5883_model_t model;
    qmc5883_error_t error;
} qmc5883_status_t;

extern volatile qmc5883_sample_t g_qmc5883_sample;
extern volatile qmc5883_status_t g_qmc5883_status;

void Qmc5883_Init(void);
void Qmc5883_Poll(uint32_t tick_ms);

#endif
