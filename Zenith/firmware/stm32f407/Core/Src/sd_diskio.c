#include "ff.h"
#include "diskio.h"
#include "main.h"
#include "stm32f4xx.h"

#include <stdbool.h>
#include <string.h>

/* RM0090 §31.3.2. SDIO is the DMA flow controller, but SDIO's clock
 * hardware flow control stays off (ES0182 §2.4). One 512-byte block at a time.
 */
#define SD_SECTOR_BYTES 512U
#define SD_INIT_DIV 122U             /* 48 MHz / 124 = 387 kHz */
#define SD_TRANSFER_DIV 4U           /* 48 MHz / 6 = 8 MHz */
#define SD_COMMAND_US 5000U
#define SD_DATA_US 300000U
#define SD_BUSY_US 750000U
#define SD_INIT_US 1500000U
#define SD_OCR_VOLTAGE 0x00FF8000U
#define SD_OCR_READY (1UL << 31)
#define SD_OCR_CCS (1UL << 30)
#define SD_R1_ERRORS 0xFFFFE008U
#define SD_R1_READY (1U << 8)
#define SD_R1_APP_CMD (1U << 5)
#define SD_R1_STATE_MASK (15U << 9)
#define SD_R1_TRANSFER (4U << 9)
#define SD_R6_ERRORS 0xE000U

#define SD_COMMAND_FLAGS (SDIO_STA_CCRCFAIL | SDIO_STA_CTIMEOUT | \
                          SDIO_STA_CMDREND | SDIO_STA_CMDSENT)
#define SD_DATA_ERRORS (SDIO_STA_DCRCFAIL | SDIO_STA_DTIMEOUT | \
                        SDIO_STA_TXUNDERR | SDIO_STA_RXOVERR | SDIO_STA_STBITERR)
#define SD_DATA_DONE (SDIO_STA_DATAEND | SDIO_STA_DBCKEND)
#define SD_DMA_ERRORS (DMA_LISR_TEIF3 | DMA_LISR_DMEIF3)
#define SD_DMA_FLAGS (SD_DMA_ERRORS | DMA_LISR_FEIF3 | DMA_LISR_HTIF3 | DMA_LISR_TCIF3)

typedef enum { RESPONSE_NONE, RESPONSE_SHORT, RESPONSE_LONG, RESPONSE_OCR } response_t;
typedef enum {
    SD_DISK_OK, SD_DISK_NO_CLOCK, SD_DISK_COMMAND_TIMEOUT, SD_DISK_RESPONSE,
    SD_DISK_INIT_TIMEOUT, SD_DISK_NOT_READY, SD_DISK_DMA, SD_DISK_DATA
} disk_error_t;

volatile uint32_t g_sd_disk_error;
volatile uint32_t g_sd_disk_last_command;
volatile uint32_t g_sd_disk_host_status;
volatile uint32_t g_sd_disk_card_response;

static DSTATUS status = STA_NOINIT;
static uint32_t relative_address;
static LBA_t sector_count;
static bool block_addressing;
/* The linker places .bss in DMA-accessible SRAM, outside CCM. FatFs buffers
 * can be byte-aligned, so the DMA always uses this aligned scratch sector.
 */
_Alignas(16) static uint8_t sector_buffer[SD_SECTOR_BYTES];

static bool TimedOut(uint32_t start, uint32_t interval)
{
    return (uint32_t)(Platform_TimeUs() - start) >= interval;
}

static void Delay(uint32_t interval)
{
    const uint32_t start = Platform_TimeUs();
    while (!TimedOut(start, interval)) {
        Platform_ServiceWhileStorage();
    }
}

static bool Error(disk_error_t error)
{
    g_sd_disk_error = (uint32_t)error;
    g_sd_disk_host_status = SDIO->STA;
    return false;
}

static void ConfigurePin(GPIO_TypeDef *port, uint32_t pin, uint32_t pull)
{
    const uint32_t shift = 2U * pin;
    const uint32_t af_shift = 4U * (pin % 8U);
    port->AFR[pin / 8U] = (port->AFR[pin / 8U] & ~(15U << af_shift)) | (12U << af_shift);
    port->OTYPER &= ~(1U << pin);
    port->OSPEEDR = (port->OSPEEDR & ~(3U << shift)) | (2U << shift);
    port->PUPDR = (port->PUPDR & ~(3U << shift)) | (pull << shift);
    port->MODER = (port->MODER & ~(3U << shift)) | (2U << shift);
}

static void InitHost(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOCEN | RCC_AHB1ENR_GPIODEN | RCC_AHB1ENR_DMA2EN;
    (void)RCC->AHB1ENR;
    RCC->APB2ENR |= RCC_APB2ENR_SDIOEN;
    (void)RCC->APB2ENR;
    RCC->APB2RSTR |= RCC_APB2RSTR_SDIORST;
    RCC->APB2RSTR &= ~RCC_APB2RSTR_SDIORST;
    /* U5 on the STM32F4XX_M schematic, AF12. DAT3 must stay high
     * at CMD0 so the card enters native SD mode. The host transfers on D0.
     */
    for (uint32_t pin = 8U; pin <= 11U; ++pin) {
        ConfigurePin(GPIOC, pin, 1U); /* D0–D3, pull-up */
    }
    ConfigurePin(GPIOC, 12U, 0U);    /* CLK */
    ConfigurePin(GPIOD, 2U, 1U);     /* CMD, pull-up */
    SDIO->POWER = SDIO_POWER_PWRCTRL;
    SDIO->CLKCR = SDIO_CLKCR_CLKEN | SD_INIT_DIV;
    Delay(2000U); /* More than 74 clocks after releasing the card inputs. */
}

static bool Command(uint32_t index, uint32_t argument, response_t response)
{
    const uint32_t reply = response == RESPONSE_NONE ? 0U :
        response == RESPONSE_LONG ? SDIO_CMD_WAITRESP : SDIO_CMD_WAITRESP_0;
    /* WAITRESP=0b11 is R2 (long). 0b10 sends without waiting for a response. */
    const uint32_t complete = response == RESPONSE_NONE ? SDIO_STA_CMDSENT :
        (SDIO_STA_CMDREND | SDIO_STA_CCRCFAIL | SDIO_STA_CTIMEOUT);
    const uint32_t start = Platform_TimeUs();
    g_sd_disk_last_command = index;
    g_sd_disk_card_response = 0U;
    SDIO->ICR = SD_COMMAND_FLAGS;
    SDIO->ARG = argument;
    SDIO->CMD = index | reply | SDIO_CMD_CPSMEN;

    uint32_t flags;
    while (((flags = SDIO->STA) & complete) == 0U) {
        if (TimedOut(start, SD_COMMAND_US)) {
            return Error(SD_DISK_COMMAND_TIMEOUT);
        }
        Platform_ServiceWhileStorage();
    }
    if ((flags & SDIO_STA_CTIMEOUT) != 0U) {
        return Error(SD_DISK_COMMAND_TIMEOUT);
    }
    if (response == RESPONSE_NONE) {
        return (flags & SDIO_STA_CMDSENT) != 0U || Error(SD_DISK_RESPONSE);
    }

    g_sd_disk_card_response = SDIO->RESP1;
    /* The OCR is R3, which has no valid CRC or command index. */
    if (response == RESPONSE_OCR) {
        return (flags & (SDIO_STA_CMDREND | SDIO_STA_CCRCFAIL)) != 0U ||
            Error(SD_DISK_RESPONSE);
    }
    if ((flags & (SDIO_STA_CMDREND | SDIO_STA_CCRCFAIL)) != SDIO_STA_CMDREND ||
        (response == RESPONSE_SHORT && (SDIO->RESPCMD & SDIO_RESPCMD_RESPCMD) != index)) {
        return Error(SD_DISK_RESPONSE);
    }
    return true;
}

static bool CommandR1(uint32_t index, uint32_t argument)
{
    return Command(index, argument, RESPONSE_SHORT) &&
           ((SDIO->RESP1 & SD_R1_ERRORS) == 0U || Error(SD_DISK_RESPONSE));
}

static bool WaitTransferState(void)
{
    const uint32_t started = Platform_TimeUs();
    do {
        if (!CommandR1(13U, relative_address)) {
            return false;
        }
        if ((SDIO->RESP1 & (SD_R1_STATE_MASK | SD_R1_READY)) ==
            (SD_R1_TRANSFER | SD_R1_READY) && (GPIOC->IDR & (1U << 8)) != 0U) {
            return true;
        }
        Delay(1000U);
    } while (!TimedOut(started, SD_BUSY_US));
    return Error(SD_DISK_NOT_READY);
}

static bool ReadCapacity(void)
{
    if (!Command(9U, relative_address, RESPONSE_LONG)) {
        return false;
    }
    const uint32_t csd1 = SDIO->RESP1;
    const uint32_t csd2 = SDIO->RESP2;
    const uint32_t csd3 = SDIO->RESP3;
    uint64_t sectors;
    if ((csd1 >> 30U) == 1U && block_addressing) {
        const uint32_t size = ((csd2 & 0x3FU) << 16U) | (csd3 >> 16U);
        sectors = ((uint64_t)size + 1U) << 10U;
    } else if ((csd1 >> 30U) == 0U && !block_addressing) {
        const uint32_t block_pow = (csd2 >> 16U) & 15U;
        if (block_pow < 9U || block_pow > 11U) {
            return Error(SD_DISK_RESPONSE);
        }
        const uint32_t size = ((csd2 & 0x3FFU) << 2U) | (csd3 >> 30U);
        const uint32_t multiplier = (csd3 >> 15U) & 7U;
        sectors = ((uint64_t)size + 1U) << (block_pow - 9U + multiplier + 2U);
    } else {
        return Error(SD_DISK_RESPONSE);
    }
    if (sectors > UINT32_MAX) {
        return Error(SD_DISK_RESPONSE);
    }
    sector_count = (LBA_t)sectors;
    return true;
}

static bool InitCard(void)
{
    if (!Command(0U, 0U, RESPONSE_NONE)) {
        return false;
    }
    const bool version2 = Command(8U, 0x1AAU, RESPONSE_SHORT);
    if (version2 ? ((SDIO->RESP1 & 0xFFFU) != 0x1AAU) :
                   (g_sd_disk_error != SD_DISK_COMMAND_TIMEOUT)) {
        return Error(SD_DISK_RESPONSE);
    }

    uint32_t ocr;
    const uint32_t started = Platform_TimeUs();
    do {
        if (!CommandR1(55U, 0U)) {
            return false;
        }
        if ((SDIO->RESP1 & SD_R1_APP_CMD) == 0U) {
            return Error(SD_DISK_RESPONSE);
        }
        if (!Command(41U, SD_OCR_VOLTAGE | (version2 ? SD_OCR_CCS : 0U), RESPONSE_OCR)) {
            return false;
        }
        ocr = SDIO->RESP1;
        if ((ocr & SD_OCR_READY) != 0U) {
            break;
        }
        Delay(2000U);
        if (TimedOut(started, SD_INIT_US)) {
            return Error(SD_DISK_INIT_TIMEOUT);
        }
    } while (true);

    if ((ocr & SD_OCR_VOLTAGE) == 0U) {
        return Error(SD_DISK_RESPONSE);
    }
    block_addressing = version2 && (ocr & SD_OCR_CCS) != 0U;
    if (!Command(2U, 0U, RESPONSE_LONG) || !Command(3U, 0U, RESPONSE_SHORT)) {
        return false;
    }
    relative_address = SDIO->RESP1 & 0xFFFF0000U;
    if (relative_address == 0U || (SDIO->RESP1 & SD_R6_ERRORS) != 0U) {
        return Error(SD_DISK_RESPONSE);
    }
    if (!ReadCapacity()) {
        return false;
    }
    SDIO->CLKCR = SDIO_CLKCR_CLKEN | SD_TRANSFER_DIV;
    return CommandR1(7U, relative_address) && WaitTransferState() &&
           (block_addressing || CommandR1(16U, SD_SECTOR_BYTES));
}

static bool StopDma(void)
{
    DMA2_Stream3->CR &= ~DMA_SxCR_EN;
    const uint32_t started = Platform_TimeUs();
    while ((DMA2_Stream3->CR & DMA_SxCR_EN) != 0U) {
        if (TimedOut(started, SD_COMMAND_US)) {
            return Error(SD_DISK_DMA);
        }
        Platform_ServiceWhileStorage();
    }
    return true;
}

static bool WaitData(void)
{
    const uint32_t started = Platform_TimeUs();
    do {
        const uint32_t host = SDIO->STA;
        const uint32_t dma = DMA2->LISR;
        if ((host & SD_DATA_ERRORS) != 0U) {
            return Error(SD_DISK_DATA);
        }
        if ((dma & SD_DMA_ERRORS) != 0U) {
            return Error(SD_DISK_DMA);
        }
        /* FEIF can assert as a write starts while the DMA FIFO is filling.
         * Keep checking DMA completion and SDIO's block CRC and underrun.
         */
        if ((host & SD_DATA_DONE) == SD_DATA_DONE && (dma & DMA_LISR_TCIF3) != 0U &&
            (DMA2_Stream3->CR & DMA_SxCR_EN) == 0U) {
            return true;
        }
        Platform_ServiceWhileStorage();
    } while (!TimedOut(started, SD_DATA_US));
    return Error((DMA2->LISR & DMA_LISR_FEIF3) != 0U ? SD_DISK_DMA : SD_DISK_DATA);
}

static bool TransferSector(LBA_t sector, bool write)
{
    Platform_ServiceWhileStorage();
    if (!StopDma()) {
        return false;
    }
    SDIO->ICR = SD_DATA_ERRORS | SD_DATA_DONE;
    DMA2->LIFCR = SD_DMA_FLAGS;
    DMA2_Stream3->PAR = (uint32_t)(uintptr_t)&SDIO->FIFO;
    DMA2_Stream3->M0AR = (uint32_t)(uintptr_t)sector_buffer;
    DMA2_Stream3->NDTR = 0U; /* SDIO supplies the transfer length. */
    DMA2_Stream3->FCR = DMA_SxFCR_DMDIS | DMA_SxFCR_FTH; /* FIFO full, INCR4 */
    DMA2_Stream3->CR = DMA_SxCR_CHSEL_2 | DMA_SxCR_PBURST_0 | DMA_SxCR_MBURST_0 |
        DMA_SxCR_PL | DMA_SxCR_MSIZE_1 | DMA_SxCR_PSIZE_1 | DMA_SxCR_MINC |
        DMA_SxCR_PFCTRL | (write ? DMA_SxCR_DIR_0 : 0U);
    __DMB();
    DMA2_Stream3->CR |= DMA_SxCR_EN;
    SDIO->DTIMER = SD_DATA_US * 8U; /* SDIO_CK cycles at 8 MHz. */
    SDIO->DLEN = SD_SECTOR_BYTES;
    const uint32_t data_control = (9U << SDIO_DCTRL_DBLOCKSIZE_Pos) |
        SDIO_DCTRL_DMAEN | SDIO_DCTRL_DTEN;
    const uint32_t address = block_addressing ? sector : sector * SD_SECTOR_BYTES;
    if (!write) {
        SDIO->DCTRL = data_control | SDIO_DCTRL_DTDIR;
    }
    bool ok = CommandR1(write ? 24U : 17U, address);
    if (ok) {
        if (write) {
            SDIO->DCTRL = data_control;
        }
        ok = WaitData();
    }
    /* Stop the stream before disabling its peripheral request. */
    const bool stopped = StopDma();
    SDIO->DCTRL = 0U;
    SDIO->ICR = SD_DATA_ERRORS | SD_DATA_DONE;
    __DMB();
    return ok && stopped && (!write || WaitTransferState());
}

DSTATUS disk_initialize(BYTE drive)
{
    if (drive != 0U) {
        return STA_NOINIT;
    }
    if ((status & STA_NOINIT) == 0U) {
        return status;
    }
    if ((RCC->CR & RCC_CR_PLLRDY) == 0U) {
        g_sd_disk_error = SD_DISK_NO_CLOCK;
        return status;
    }
    InitHost();
    if (InitCard()) {
        g_sd_disk_error = SD_DISK_OK;
        status = 0U;
    }
    return status;
}

DSTATUS disk_status(BYTE drive)
{
    return drive == 0U ? status : STA_NOINIT;
}

static DRESULT CheckRange(BYTE drive, const void *buffer, LBA_t sector, UINT count)
{
    if (drive != 0U || buffer == NULL || count == 0U) {
        return RES_PARERR;
    }
    if ((status & STA_NOINIT) != 0U) {
        return RES_NOTRDY;
    }
    return sector < sector_count && count <= sector_count - sector ? RES_OK : RES_PARERR;
}

DRESULT disk_read(BYTE drive, BYTE *buffer, LBA_t sector, UINT count)
{
    const DRESULT check = CheckRange(drive, buffer, sector, count);
    if (check != RES_OK) {
        return check;
    }
    for (UINT i = 0U; i < count; ++i) {
        if (!TransferSector(sector + i, false)) {
            status = STA_NOINIT;
            return RES_ERROR;
        }
        memcpy(buffer, sector_buffer, SD_SECTOR_BYTES);
        buffer += SD_SECTOR_BYTES;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE drive, const BYTE *buffer, LBA_t sector, UINT count)
{
    const DRESULT check = CheckRange(drive, buffer, sector, count);
    if (check != RES_OK) {
        return check;
    }
    for (UINT i = 0U; i < count; ++i) {
        memcpy(sector_buffer, buffer, SD_SECTOR_BYTES);
        if (!TransferSector(sector + i, true)) {
            status = STA_NOINIT;
            return RES_ERROR;
        }
        buffer += SD_SECTOR_BYTES;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    if (drive != 0U) {
        return RES_PARERR;
    }
    if ((status & STA_NOINIT) != 0U) {
        return RES_NOTRDY;
    }
    switch (command) {
        case CTRL_SYNC:
            if (WaitTransferState()) {
                return RES_OK;
            }
            status = STA_NOINIT;
            return RES_ERROR;
        case GET_SECTOR_COUNT:
            if (buffer != NULL) {
                *(LBA_t *)buffer = sector_count;
                return RES_OK;
            }
            break;
        case GET_SECTOR_SIZE:
            if (buffer != NULL) {
                *(WORD *)buffer = SD_SECTOR_BYTES;
                return RES_OK;
            }
            break;
        default:
            break;
    }
    return RES_PARERR;
}
