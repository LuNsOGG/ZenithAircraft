#include "mag_i2c.h"
#include "main.h"
#include "stm32f4xx.h"

#define SCL_PIN 12U
#define SDA_PIN 11U
#define SCL (1UL << SCL_PIN)
#define SDA (1UL << SDA_PIN)
#define PINS (SCL | SDA)
#define SCL_MODE_SHIFT (2U * SCL_PIN)
#define SDA_MODE_SHIFT (2U * SDA_PIN)
#define PIN_MODES ((3UL << SCL_MODE_SHIFT) | (3UL << SDA_MODE_SHIFT))
#define OUTPUT_MODES ((1UL << SCL_MODE_SHIFT) | (1UL << SDA_MODE_SHIFT))
#define HALF_PERIOD_US 7U
#define STRETCH_LIMIT_US 60U
#define TRANSFER_LIMIT_US 2300U

void MagI2c_Init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOEEN;
    (void)RCC->AHB1ENR;
    GPIOE->BSRR = PINS; /* Release both lines before enabling open-drain outputs. */
    GPIOE->OTYPER |= PINS;
    GPIOE->PUPDR &= ~PIN_MODES;
    GPIOE->OSPEEDR &= ~PIN_MODES;
    GPIOE->MODER = (GPIOE->MODER & ~PIN_MODES) | OUTPUT_MODES;
}

static void DelayHalfPeriod(void)
{
    const uint32_t start = Platform_TimeUs();
    while ((uint32_t)(Platform_TimeUs() - start) < HALF_PERIOD_US) {
        /* TIM5 keeps running, and sensor interrupts remain enabled. */
    }
}

static bool RaiseClock(uint32_t transfer_start)
{
    GPIOE->BSRR = SCL;
    const uint32_t start = Platform_TimeUs();
    while ((GPIOE->IDR & SCL) == 0U) {
        if ((uint32_t)(Platform_TimeUs() - start) >= STRETCH_LIMIT_US) {
            return false;
        }
    }
    return (uint32_t)(Platform_TimeUs() - transfer_start) < TRANSFER_LIMIT_US;
}

static bool Start(uint32_t transfer_start)
{
    GPIOE->BSRR = SDA;
    DelayHalfPeriod();
    if (!RaiseClock(transfer_start) || (GPIOE->IDR & SDA) == 0U) {
        return false;
    }
    DelayHalfPeriod();
    GPIOE->BSRR = SDA << 16;
    DelayHalfPeriod();
    GPIOE->BSRR = SCL << 16;
    return true;
}

static bool Stop(uint32_t transfer_start)
{
    GPIOE->BSRR = PINS << 16;
    DelayHalfPeriod();
    const bool clock_high = RaiseClock(transfer_start);
    DelayHalfPeriod();
    GPIOE->BSRR = PINS;
    DelayHalfPeriod();
    return clock_high && (GPIOE->IDR & PINS) == PINS;
}

/* SDA is released for a high bit, including when the target drives ACK/data. */
static bool Bit(bool release_data, bool *received, uint32_t transfer_start)
{
    GPIOE->BSRR = release_data ? SDA : SDA << 16;
    DelayHalfPeriod();
    if (!RaiseClock(transfer_start)) {
        GPIOE->BSRR = SCL << 16;
        return false;
    }
    DelayHalfPeriod();
    *received = (GPIOE->IDR & SDA) != 0U;
    GPIOE->BSRR = SCL << 16;
    return true;
}

static bool WriteByte(uint8_t byte, uint32_t transfer_start)
{
    bool bit;
    for (unsigned mask = 0x80U; mask != 0U; mask >>= 1U) {
        if (!Bit((byte & mask) != 0U, &bit, transfer_start)) {
            return false;
        }
    }
    return Bit(true, &bit, transfer_start) && !bit;
}

static bool ReadByte(uint8_t *byte, bool acknowledge, uint32_t transfer_start)
{
    uint8_t value = 0U;
    bool bit;
    for (unsigned i = 0U; i < 8U; ++i) {
        if (!Bit(true, &bit, transfer_start)) {
            return false;
        }
        value = (uint8_t)((value << 1U) | (bit ? 1U : 0U));
    }
    *byte = value;
    return Bit(!acknowledge, &bit, transfer_start);
}

bool MagI2c_Read(uint8_t address, uint8_t reg, uint8_t *data, size_t length)
{
    const uint32_t start = Platform_TimeUs();
    bool ok = Start(start) && WriteByte((uint8_t)(address << 1U), start) &&
        WriteByte(reg, start) && Start(start) &&
        WriteByte((uint8_t)((address << 1U) | 1U), start);
    for (size_t i = 0U; ok && i < length; ++i) {
        ok = ReadByte(&data[i], i + 1U < length, start);
    }
    return Stop(start) && ok;
}

bool MagI2c_Write(uint8_t address, uint8_t reg, uint8_t value)
{
    const uint32_t start = Platform_TimeUs();
    const bool ok = Start(start) && WriteByte((uint8_t)(address << 1U), start) &&
        WriteByte(reg, start) && WriteByte(value, start);
    return Stop(start) && ok;
}
