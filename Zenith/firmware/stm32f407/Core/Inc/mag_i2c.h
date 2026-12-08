#ifndef ZENITH_MAG_I2C_H
#define ZENITH_MAG_I2C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* GPIO bus dedicated to the magnetometer, independent of hardware I2C1. */
void MagI2c_Init(void);
bool MagI2c_Read(uint8_t address, uint8_t reg, uint8_t *data, size_t length);
bool MagI2c_Write(uint8_t address, uint8_t reg, uint8_t value);

#endif
