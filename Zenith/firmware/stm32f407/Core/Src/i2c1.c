#include "i2c1.h"
#include "main.h"
#include "stm32f4xx.h"

#include <stdbool.h>

/* ES0182: stay below 88 kHz in Standard mode for repeated START. */
#define BUS_HZ 80000U
#define TRANSFER_TIMEOUT_US 2500U
#define PCLK_MHZ (PLATFORM_HSI_HZ / 1000000U)
#define I2C_PINS ((1U << 8) | (1U << 9))
#define PIN_FIELDS ((3U << 16) | (3U << 18))

static void ResetController(void)
{
    RCC->APB1RSTR |= RCC_APB1RSTR_I2C1RST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_I2C1RST;
    I2C1->CR2 = PCLK_MHZ;
    I2C1->OAR1 = 1U << 14; /* Required bit even in 7-bit controller mode. */
    I2C1->CCR = PLATFORM_HSI_HZ / (2U * BUS_HZ);
    I2C1->TRISE = PCLK_MHZ + 1U;
    I2C1->CR1 = I2C_CR1_PE;
}

void I2c1_Init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)RCC->AHB1ENR;
    GPIOB->OTYPER |= I2C_PINS;
    GPIOB->PUPDR &= ~PIN_FIELDS;
    GPIOB->OSPEEDR = (GPIOB->OSPEEDR & ~PIN_FIELDS) | (1U << 16) | (1U << 18);
    GPIOB->AFR[1] = (GPIOB->AFR[1] & ~0xFFU) | 0x44U; /* PB8=SCL, PB9=SDA, AF4 */
    GPIOB->MODER = (GPIOB->MODER & ~PIN_FIELDS) | (2U << 16) | (2U << 18);
    RCC->APB1ENR |= RCC_APB1ENR_I2C1EN;
    (void)RCC->APB1ENR;
    ResetController();
}

static bool Expired(uint32_t started_us)
{
    return (uint32_t)(Platform_TimeUs() - started_us) >= TRANSFER_TIMEOUT_US;
}

static i2c1_result_t WaitIdle(uint32_t started_us)
{
    do {
        if ((I2C1->CR1 & (I2C_CR1_START | I2C_CR1_STOP)) == 0U &&
            (I2C1->SR2 & I2C_SR2_BUSY) == 0U &&
            (GPIOB->IDR & I2C_PINS) == I2C_PINS) {
            return I2C1_OK;
        }
    } while (!Expired(started_us));
    return I2C1_TIMEOUT;
}

static i2c1_result_t WaitFlag(uint32_t flag, uint32_t started_us)
{
    do {
        const uint32_t status = I2C1->SR1;
        if ((status & I2C_SR1_BERR) != 0U) {
            /* ES0182: a spurious BERR in controller mode does not stop the bus. */
            I2C1->SR1 = (uint16_t)~I2C_SR1_BERR;
        }
        if ((status & (I2C_SR1_ARLO | I2C_SR1_OVR | I2C_SR1_TIMEOUT)) != 0U) {
            return I2C1_BUS_ERROR;
        }
        if ((status & I2C_SR1_AF) != 0U) {
            return I2C1_NACK;
        }
        if ((status & flag) != 0U) {
            return I2C1_OK;
        }
    } while (!Expired(started_us));
    return I2C1_TIMEOUT;
}

static void ClearAddress(void)
{
    (void)I2C1->SR1;
    (void)I2C1->SR2;
}

static i2c1_result_t Address(uint8_t wire_address, uint32_t started_us)
{
    I2C1->CR1 |= I2C_CR1_START;
    const i2c1_result_t result = WaitFlag(I2C_SR1_SB, started_us);
    if (result != I2C1_OK) {
        return result;
    }
    I2C1->DR = wire_address;
    return WaitFlag(I2C_SR1_ADDR, started_us);
}

static i2c1_result_t Begin(uint8_t address, uint8_t reg, uint32_t started_us)
{
    i2c1_result_t result = WaitIdle(started_us);
    if (result != I2C1_OK) {
        return result;
    }
    I2C1->CR1 = I2C_CR1_PE | I2C_CR1_ACK;
    result = Address((uint8_t)(address << 1), started_us);
    if (result != I2C1_OK) {
        return result;
    }
    ClearAddress();
    I2C1->DR = reg;
    return WaitFlag(I2C_SR1_BTF, started_us);
}

static i2c1_result_t Finish(i2c1_result_t result, uint32_t started_us)
{
    if (result == I2C1_NACK) {
        I2C1->CR1 |= I2C_CR1_STOP;
        I2C1->SR1 = (uint16_t)~I2C_SR1_AF;
        if (WaitIdle(started_us) == I2C1_OK) {
            return result;
        }
        result = I2C1_TIMEOUT;
    } else if (result == I2C1_OK) {
        result = WaitIdle(started_us);
    }
    if (result != I2C1_OK) {
        ResetController(); /* Release only I2C1 and permit the next probe. */
    }
    return result;
}

static i2c1_result_t Receive(uint8_t *data, size_t length, uint32_t started_us)
{
    /* Keep ADDR clear and the initial STOP together for a one-byte read. */
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    if (length == 2U) {
        I2C1->CR1 |= I2C_CR1_POS;
    }
    if (length <= 2U) {
        I2C1->CR1 &= ~I2C_CR1_ACK;
    }
    ClearAddress();
    if (length == 1U) {
        I2C1->CR1 |= I2C_CR1_STOP;
    }
    __set_PRIMASK(primask);

    if (length == 1U) {
        const i2c1_result_t result = WaitFlag(I2C_SR1_RXNE, started_us);
        if (result == I2C1_OK) {
            *data = (uint8_t)I2C1->DR;
        }
        return result;
    }
    while (length > 3U) {
        const i2c1_result_t result = WaitFlag(I2C_SR1_RXNE, started_us);
        if (result != I2C1_OK) {
            return result;
        }
        *data++ = (uint8_t)I2C1->DR;
        --length;
    }
    if (length == 3U) {
        const i2c1_result_t result = WaitFlag(I2C_SR1_BTF, started_us);
        if (result != I2C1_OK) {
            return result;
        }
        /* BTF holds SCL until DR is read. NACK the last byte only. */
        I2C1->CR1 &= ~I2C_CR1_ACK;
        *data++ = (uint8_t)I2C1->DR;
    }
    const i2c1_result_t result = WaitFlag(I2C_SR1_BTF, started_us);
    if (result == I2C1_OK) {
        I2C1->CR1 |= I2C_CR1_STOP;
        data[0] = (uint8_t)I2C1->DR;
        data[1] = (uint8_t)I2C1->DR;
    }
    return result;
}

i2c1_result_t I2c1_Read(uint8_t address, uint8_t reg, uint8_t *data, size_t length)
{
    if (address > 0x7FU || data == NULL || length == 0U) {
        return I2C1_BUS_ERROR;
    }
    const uint32_t started_us = Platform_TimeUs();
    i2c1_result_t result = Begin(address, reg, started_us);
    if (result == I2C1_OK) {
        result = Address((uint8_t)((address << 1) | 1U), started_us);
    }
    if (result == I2C1_OK) {
        result = Receive(data, length, started_us);
    }
    return Finish(result, started_us);
}

i2c1_result_t I2c1_Write(uint8_t address, uint8_t reg, uint8_t value)
{
    if (address > 0x7FU) {
        return I2C1_BUS_ERROR;
    }
    const uint32_t started_us = Platform_TimeUs();
    i2c1_result_t result = Begin(address, reg, started_us);
    if (result == I2C1_OK) {
        I2C1->DR = value;
        result = WaitFlag(I2C_SR1_BTF, started_us);
        if (result == I2C1_OK) {
            I2C1->CR1 |= I2C_CR1_STOP;
        }
    }
    return Finish(result, started_us);
}
