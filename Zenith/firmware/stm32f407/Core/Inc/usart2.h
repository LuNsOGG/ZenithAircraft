#ifndef ZENITH_USART2_H
#define ZENITH_USART2_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t bytes;
    uint32_t errors;
    uint32_t dropped;
} usart2_status_t;

extern volatile usart2_status_t g_usart2_status;

/* Receive-only, PA3/AF7, 8N1, DMA1 Stream 5. */
void Usart2_Init(uint32_t baud);
void Usart2_SetBaud(uint32_t baud);
void Usart2_Poll(void);
void Usart2_DiscardRx(void);
bool Usart2_Read(uint8_t *byte);
void DMA1_Stream5_IRQHandler(void);

#endif
