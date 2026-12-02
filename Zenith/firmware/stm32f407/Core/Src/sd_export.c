#include "sd_export.h"

#include "ff.h"
#include "main.h"
#include "sd_logger.h"
#include "serial_output.h"

#include <stdio.h>
#include <string.h>

#define EXPORT_CHUNK_BYTES 192U
#define EXPORT_TIMEOUT_US 10000000U

typedef enum { IDLE, FINISH_REQUESTED, WAIT_FINISH, GET_REQUESTED, STREAM } export_state_t;

static export_state_t state;
static bool cancel_pending, file_open;
static uint32_t requested_session, last_progress_us;
static uint32_t total_bytes, offset, crc;
static FIL file;
static uint8_t chunk[EXPORT_CHUNK_BYTES];
static char frame[512];
static size_t frame_length;

static bool ParseSession(const char *name, uint32_t *number)
{
    if (strlen(name) != 12U || memcmp(name, "LOG", 3U) != 0 || strcmp(name + 8, ".CSV") != 0) {
        return false;
    }
    uint32_t value = 0U;
    for (size_t i = 3U; i < 8U; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
        value = value * 10U + (uint32_t)(name[i] - '0');
    }
    *number = value;
    return value != 0U;
}

bool SdExport_Request(const char *command)
{
    if (strcmp(command, "SD CANCEL") == 0) {
        cancel_pending = true;
        return true;
    }
    if (state != IDLE || frame_length != 0U || cancel_pending) {
        return false;
    }
    if (strcmp(command, "SD FINISH") == 0) {
        state = FINISH_REQUESTED;
    } else if (strcmp(command, "SD GET") == 0) {
        requested_session = 0U;
        state = GET_REQUESTED;
    } else if (strncmp(command, "SD GET ", 7U) == 0 &&
               ParseSession(command + 7, &requested_session)) {
        state = GET_REQUESTED;
    } else {
        return false;
    }
    last_progress_us = Platform_TimeUs();
    return true;
}

static FRESULT CloseFile(void)
{
    FRESULT result = FR_OK;
    if (file_open) {
        result = f_close(&file);
        file_open = false;
    }
    return result;
}

static void SetFrameLength(int length)
{
    frame_length = length > 0 && (size_t)length < sizeof frame ? (size_t)length : 0U;
}

static void ReportError(const char *code, unsigned detail)
{
    (void)CloseFile();
    state = IDLE;
    SetFrameLength(snprintf(frame, sizeof frame,
        "{\"sd\":1,\"type\":\"error\",\"code\":\"%s\",\"detail\":%u}\n", code, detail));
}

static void BeginFile(void)
{
    const uint32_t current = g_sd_logger_session_number;
    const uint32_t number = requested_session == 0U ? current : requested_session;
    const sd_logger_state_t logger = g_sd_logger_state;
    if (number == 0U || number > 99999U ||
        (logger != SD_LOGGER_RECORDING && logger != SD_LOGGER_FINISHED)) {
        ReportError("not_ready", (unsigned)logger);
        return;
    }
    if (logger == SD_LOGGER_RECORDING && number == current) {
        ReportError("session_active", (unsigned)current);
        return;
    }
    char path[] = "0:/LOG00000.CSV";
    (void)snprintf(path, sizeof path, "0:/LOG%05lu.CSV", (unsigned long)number);
    const FRESULT result = f_open(&file, path, FA_READ | FA_OPEN_EXISTING);
    if (result != FR_OK) {
        ReportError("open", (unsigned)result);
        return;
    }
    file_open = true;
    total_bytes = f_size(&file);
    offset = 0U;
    crc = UINT32_MAX;
    state = STREAM;
    SetFrameLength(snprintf(frame, sizeof frame,
        "{\"sd\":1,\"type\":\"begin\",\"file\":\"%s\",\"size\":%lu}\n",
        path + 3, (unsigned long)total_bytes));
}

static void EncodeChunk(UINT length)
{
    static const char hex[] = "0123456789abcdef";
    static const uint32_t crc_nibble[] = {
        0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
        0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
        0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU
    };
    const int prefix = snprintf(frame, sizeof frame,
        "{\"sd\":1,\"type\":\"data\",\"offset\":%lu,\"hex\":\"", (unsigned long)offset);
    if (prefix < 0 || (size_t)prefix + 2U * length + 3U >= sizeof frame) {
        ReportError("encoding", 0U);
        return;
    }
    size_t cursor = (size_t)prefix;
    for (UINT i = 0U; i < length; ++i) {
        const uint8_t byte = chunk[i];
        frame[cursor++] = hex[byte >> 4U];
        frame[cursor++] = hex[byte & 15U];
        crc ^= byte;
        crc = crc_nibble[crc & 15U] ^ (crc >> 4U);
        crc = crc_nibble[crc & 15U] ^ (crc >> 4U);
    }
    memcpy(frame + cursor, "\"}\n", 3U);
    frame_length = cursor + 3U;
    offset += length;
}

static void StreamFile(void)
{
    if (offset == total_bytes) {
        const FRESULT result = CloseFile();
        if (result != FR_OK) {
            ReportError("close", (unsigned)result);
            return;
        }
        state = IDLE;
        SetFrameLength(snprintf(frame, sizeof frame,
            "{\"sd\":1,\"type\":\"end\",\"size\":%lu,\"crc32\":\"%08lx\"}\n",
            (unsigned long)offset, (unsigned long)(crc ^ UINT32_MAX)));
        return;
    }
    const uint32_t remaining = total_bytes - offset;
    const UINT wanted = remaining < sizeof chunk ? (UINT)remaining : sizeof chunk;
    UINT count = 0U;
    const FRESULT result = f_read(&file, chunk, wanted, &count);
    if (result != FR_OK || count != wanted) {
        ReportError("read", (unsigned)result);
        return;
    }
    EncodeChunk(count);
}

void SdExport_Poll(void)
{
    const uint32_t now = Platform_TimeUs();
    if (g_usb_connected == 0U || cancel_pending ||
        (uint32_t)(now - last_progress_us) >= EXPORT_TIMEOUT_US) {
        (void)CloseFile();
        state = IDLE;
        frame_length = 0U;
        cancel_pending = false;
        return;
    }
    if (frame_length != 0U) {
        if (SerialOutput_TrySendExport(frame, frame_length)) {
            frame_length = 0U;
            last_progress_us = now;
        }
        return;
    }
    switch (state) {
        case FINISH_REQUESTED:
            if (SdLogger_RequestFinish()) {
                state = WAIT_FINISH;
            } else {
                ReportError("not_ready", (unsigned)g_sd_logger_state);
            }
            break;
        case WAIT_FINISH:
            if (g_sd_logger_state == SD_LOGGER_FINISHED) {
                state = IDLE;
                SetFrameLength(snprintf(frame, sizeof frame,
                    "{\"sd\":1,\"type\":\"finished\",\"file\":\"LOG%05lu.CSV\"}\n",
                    (unsigned long)g_sd_logger_session_number));
            } else if (g_sd_logger_state == SD_LOGGER_FAILED) {
                ReportError("finish", (unsigned)g_sd_logger_fs_result);
            }
            break;
        case GET_REQUESTED:
            BeginFile();
            break;
        case STREAM:
            StreamFile();
            break;
        case IDLE:
            break;
    }
}
