#ifndef ZENITH_I2C1_H
#define ZENITH_I2C1_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    I2C1_OK,
    I2C1_NACK,
    I2C1_TIMEOUT,
    I2C1_BUS_ERROR
} i2c1_result_t;

/* PB8/PB9, open drain with external pull-ups. Call from foreground only. */
void I2c1_Init(void);
i2c1_result_t I2c1_Read(uint8_t address, uint8_t reg, uint8_t *data, size_t length);
i2c1_result_t I2c1_Write(uint8_t address, uint8_t reg, uint8_t value);

#endif
