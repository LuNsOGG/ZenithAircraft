#include "usart2.h"
#include "main.h"
#include "stm32f4xx.h"

#define RX_CAPACITY 1024U
#define RX_MASK (RX_CAPACITY - 1U)
#define RX_HEADROOM (RX_CAPACITY / 4U)
#define RX_ERRORS (USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE)
#define DMA_ERRORS (DMA_HISR_TEIF5 | DMA_HISR_DMEIF5 | DMA_HISR_FEIF5)
#define DMA_FLAGS (DMA_ERRORS | DMA_HISR_HTIF5 | DMA_HISR_TCIF5)

volatile usart2_status_t g_usart2_status;
/* SRAM, in the DMA address space. The core never writes samples. */
static volatile uint8_t rx[RX_CAPACITY];
static volatile uint32_t wraps;
static volatile bool dma_fault;
static uint32_t active_baud;
static uint32_t produced;
static uint32_t consumed;

void Usart2_Init(uint32_t baud)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_DMA1EN;
    (void)RCC->AHB1ENR;
    GPIOA->PUPDR = (GPIOA->PUPDR & ~(3U << 6)) | (1U << 6);
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(15U << 12)) | (7U << 12);
    GPIOA->MODER = (GPIOA->MODER & ~(3U << 6)) | (2U << 6);

    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;
    (void)RCC->APB1ENR;
    RCC->APB1RSTR |= RCC_APB1RSTR_USART2RST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USART2RST;
    NVIC_SetPriority(DMA1_Stream5_IRQn, 11U);
    g_usart2_status = (usart2_status_t){0};
    Usart2_SetBaud(baud);
}

void Usart2_SetBaud(uint32_t baud)
{
    NVIC_DisableIRQ(DMA1_Stream5_IRQn);
    USART2->CR1 = 0U;
    USART2->CR3 = 0U;
    DMA1_Stream5->CR &= ~DMA_SxCR_EN;
    const uint32_t started_us = Platform_TimeUs();
    while ((DMA1_Stream5->CR & DMA_SxCR_EN) != 0U) {
        if ((uint32_t)(Platform_TimeUs() - started_us) >= 150U) {
            ++g_usart2_status.errors;
            return;
        }
    }
    /* PCLK1 is HSI at 16 MHz. BRR uses 16x oversampling. */
    USART2->BRR = (PLATFORM_HSI_HZ + baud / 2U) / baud;
    (void)USART2->SR;
    (void)USART2->DR;
    active_baud = baud;
    wraps = produced = consumed = 0U;
    dma_fault = false;
    DMA1->HIFCR = DMA_FLAGS;
    DMA1_Stream5->PAR = (uint32_t)(uintptr_t)&USART2->DR;
    DMA1_Stream5->M0AR = (uint32_t)(uintptr_t)rx;
    DMA1_Stream5->NDTR = RX_CAPACITY;
    DMA1_Stream5->FCR = 0U; /* Direct mode, byte transfers. */
    DMA1_Stream5->CR = DMA_SxCR_CHSEL_2 | DMA_SxCR_MINC | DMA_SxCR_CIRC |
                       DMA_SxCR_TCIE | DMA_SxCR_TEIE | DMA_SxCR_DMEIE;
    NVIC_ClearPendingIRQ(DMA1_Stream5_IRQn);
    DMA1_Stream5->CR |= DMA_SxCR_EN;
    NVIC_EnableIRQ(DMA1_Stream5_IRQn);
    USART2->CR3 = USART_CR3_DMAR;
    USART2->CR1 = USART_CR1_UE | USART_CR1_RE;
}

void DMA1_Stream5_IRQHandler(void)
{
    const uint32_t flags = DMA1->HISR & DMA_FLAGS;
    DMA1->HIFCR = flags;
    if ((flags & DMA_HISR_TCIF5) != 0U) {
        ++wraps;
    }
    if ((flags & DMA_ERRORS) != 0U) {
        dma_fault = true;
    }
    __DSB();
}

static uint32_t ProducerPosition(void)
{
    /* Account for a wrap whose interrupt has yet to run. DMA keeps moving. */
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t completed = wraps;
    uint32_t remaining = DMA1_Stream5->NDTR;
    if ((DMA1->HISR & DMA_HISR_TCIF5) != 0U) {
        ++completed;
        remaining = DMA1_Stream5->NDTR;
    }
    __set_PRIMASK(primask);
    return completed * RX_CAPACITY + ((RX_CAPACITY - remaining) & RX_MASK);
}

void Usart2_Poll(void)
{
    if (dma_fault) {
        ++g_usart2_status.errors;
        Usart2_SetBaud(active_baud);
        return;
    }
    if ((USART2->SR & RX_ERRORS) != 0U) {
        (void)USART2->DR; /* SR followed by DR clears ORE, framing and noise flags. */
        ++g_usart2_status.errors;
    }
    const uint32_t position = ProducerPosition();
    const uint32_t delta = position - produced;
    /* NDTR can reload just before TCIF5 asserts. Retry on the next poll. */
    if (delta <= INT32_MAX) {
        produced = position;
        g_usart2_status.bytes += delta;
    }
    /* Keep space for bytes arriving while the foreground decodes this window. */
    if ((uint32_t)(produced - consumed) > RX_CAPACITY - RX_HEADROOM) {
        Usart2_DiscardRx();
    }
}

void Usart2_DiscardRx(void)
{
    g_usart2_status.dropped += produced - consumed;
    consumed = produced;
}

bool Usart2_Read(uint8_t *byte)
{
    if (consumed == produced) {
        return false;
    }
    *byte = rx[consumed++ & RX_MASK];
    return true;
}
