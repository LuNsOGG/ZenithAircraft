#include "bz251.h"
#include "usart2.h"

#include <stddef.h>
#include <string.h>

volatile uint32_t test_count, test_failures, test_first_failure;
#define CHECK(condition) do {                                           \
    ++test_count;                                                       \
    if (!(condition)) {                                                 \
        if (test_failures++ == 0U) test_first_failure = __LINE__;         \
    }                                                                   \
} while (0)

volatile usart2_status_t g_usart2_status;
static uint8_t wire[256];
static size_t received, consumed;
static uint32_t baud;
static uint8_t pvt[100] = {0xB5, 0x62, 0x01, 0x07, 92, 0};

void Usart2_SetBaud(uint32_t rate)
{
    baud = rate;
    received = consumed = 0U;
}

void Usart2_Init(uint32_t rate)
{
    g_usart2_status = (usart2_status_t){0};
    Usart2_SetBaud(rate);
}

void Usart2_Poll(void) {}

void Usart2_DiscardRx(void)
{
    g_usart2_status.dropped += received - consumed;
    consumed = received;
}

bool Usart2_Read(uint8_t *byte)
{
    if (received == consumed) return false;
    *byte = wire[consumed++];
    return true;
}

static void Queue(const void *data, size_t length)
{
    if (received == consumed) received = consumed = 0U;
    CHECK(received + length <= sizeof wire);
    if (received + length <= sizeof wire) {
        memcpy(wire + received, data, length);
        received += length;
    }
}

static void Nmea(const char *sentence, bool corrupt, uint32_t tick)
{
    const char hex[] = "0123456789ABCDEF";
    uint8_t checksum = 0U;
    for (const char *p = sentence; *p != '\0'; ++p) checksum ^= (uint8_t)*p;
    if (corrupt) checksum ^= 1U;
    const char end[] = {'*', hex[checksum >> 4], hex[checksum & 15U], '\r', '\n'};
    Queue("$", 1U);
    Queue(sentence, strlen(sentence));
    Bz251_Poll(tick);
    Queue(end, sizeof end);
    Bz251_Poll(tick + 1U);
}

static void WriteI32(size_t offset, int32_t value)
{
    for (unsigned byte = 0U; byte < 4U; ++byte) {
        pvt[6U + offset + byte] = (uint8_t)((uint32_t)value >> (byte * 8U));
    }
}

static void Ubx(bool corrupt, uint32_t tick)
{
    uint8_t a = 0U, b = 0U;
    for (size_t i = 2U; i < sizeof pvt - 2U; ++i) {
        a = (uint8_t)(a + pvt[i]);
        b = (uint8_t)(b + a);
    }
    pvt[98] = a;
    pvt[99] = corrupt ? (uint8_t)(b ^ 1U) : b;
    Queue(pvt, sizeof pvt);
    Bz251_Poll(tick);
    CHECK(received > consumed); /* Foreground budget is bounded per poll. */
    Bz251_Poll(tick + 1U);
}

void Test_Done(void)
{
    for (;;) {}
}

void Test_Run(void)
{
    static const char gga[] = "GNGGA,153000.250,1930.00000,N,09915.00000,W,1,09,0.82,-12.345,M,0.0,M,,";
    static const char rmc[] = "GPRMC,153000.25,A,1930.00000,N,09915.00000,W,10.0,88.1,031226,,,A,V";
    Bz251_Init(0U);
    CHECK(baud == 230400U && g_bz251_fix.protocol == BZ251_NO_PROTOCOL);
    Nmea(gga, false, 42U);
    CHECK(g_bz251_fix.sequence == 1U && g_bz251_fix.time_ms == 43U);
    CHECK(g_bz251_fix.valid == (BZ251_POSITION | BZ251_ALTITUDE | BZ251_SATELLITES | BZ251_HDOP | BZ251_UTC));
    CHECK(g_bz251_fix.altitude_msl_mm == -12345 && g_bz251_fix.satellites == 9U);
    CHECK(g_bz251_fix.hdop_centi == 82U && g_bz251_fix.utc_ms == 55800250U);
    Nmea(rmc, false, 80U);
    CHECK(g_bz251_fix.protocol == BZ251_NMEA && g_bz251_fix.sequence == 2U);
    CHECK(g_bz251_fix.latitude_e7 == 195000000 && g_bz251_fix.longitude_e7 == -992500000);
    CHECK(g_bz251_fix.valid == 127U && g_bz251_fix.altitude_msl_mm == -12345);
    CHECK(g_bz251_fix.ground_speed_mm_s == 5144U && g_bz251_fix.course_e5 == 8810000U);

    Nmea("GNRMC,153000.35,A,1930.00000,N,09915.00000,W,0.0,,031226,,,A,V", false, 145U);
    CHECK(g_bz251_fix.valid == (BZ251_POSITION | BZ251_SPEED | BZ251_UTC));
    Nmea(gga, true, 150U);
    CHECK(g_bz251_status.bad_packets == 1U && g_bz251_fix.sequence == 3U);
    Nmea("GNGGA,153000.35,,,,,0,00,99.99,,,,,,", false, 160U);
    CHECK(g_bz251_fix.valid == (BZ251_SATELLITES | BZ251_UTC) && g_bz251_fix.satellites == 0U);
    Nmea("GNRMC,153000.45,A,1960.00000,N,09915.0,W,10.0,88.1,031226,,,A,V", false, 180U);
    CHECK(g_bz251_fix.valid == BZ251_UTC);
    Nmea("GNRMC,153000.55,A,1930.00000,N,09915.0,W,10.0,88.1,031226,,,E,V", false, 200U);
    CHECK(g_bz251_fix.valid == BZ251_UTC);
    Nmea("GNRMC,153000.65,A,0000.00000,S,00000.0,E,0.0,360.0,031226,,,A,V", false, 210U);
    CHECK(g_bz251_fix.valid & BZ251_POSITION);
    CHECK(g_bz251_fix.latitude_e7 == 0 && g_bz251_fix.longitude_e7 == 0 && g_bz251_fix.course_e5 == 0U);

    pvt[6 + 8] = 0U;
    pvt[6 + 9] = 0U;
    pvt[6 + 10] = 0U;
    pvt[6 + 11] = 7U;
    pvt[6 + 20] = 3U;
    pvt[6 + 21] = 1U;
    pvt[6 + 23] = 13U;
    WriteI32(16U, -50000000);
    WriteI32(24U, -992500000);
    WriteI32(28U, 195000000);
    WriteI32(36U, 2256250);
    WriteI32(60U, 8900);
    WriteI32(64U, -4500000);
    Ubx(false, 250U);
    CHECK(g_bz251_fix.protocol == BZ251_UBX && g_bz251_fix.sequence == 8U);
    CHECK(g_bz251_fix.utc_ms == 86399950U && g_bz251_fix.satellites == 13U);
    CHECK(g_bz251_fix.latitude_e7 == 195000000 && g_bz251_fix.longitude_e7 == -992500000);
    CHECK(g_bz251_fix.altitude_msl_mm == 2256250 && g_bz251_fix.course_e5 == 31500000U);
    CHECK(g_bz251_fix.ground_speed_mm_s == 8900U &&
          g_bz251_fix.valid == (127U & ~BZ251_HDOP));
    Nmea(gga, false, 270U);
    CHECK(g_bz251_fix.sequence == 8U && g_bz251_fix.protocol == BZ251_UBX);
    Ubx(true, 290U);
    CHECK(g_bz251_status.bad_packets == 2U && g_bz251_fix.sequence == 8U);
    pvt[6 + 20] = 2U;
    Ubx(false, 310U);
    CHECK((g_bz251_fix.valid & (BZ251_POSITION | BZ251_ALTITUDE)) == BZ251_POSITION);
    pvt[6 + 21] = 0U;
    Ubx(false, 350U);
    CHECK(g_bz251_fix.valid == (BZ251_SATELLITES | BZ251_UTC));
    Bz251_Poll(351U + BZ251_FRESH_MS);
    CHECK(baud == 115200U && g_bz251_fix.protocol == BZ251_NO_PROTOCOL && g_bz251_fix.valid == 0U);

    Bz251_Init(UINT32_MAX - 300U);
    Nmea(rmc, false, UINT32_MAX - 1U);
    Nmea(gga, false, 10U);
    CHECK(g_bz251_fix.valid == 127U && g_bz251_fix.time_ms == 11U);
    Queue("$GNGGA,", 7U);
    Bz251_Poll(60U);
    ++g_usart2_status.errors;
    Queue("0000", 4U);
    Bz251_Poll(70U);
    CHECK(g_usart2_status.dropped == 4U && g_bz251_fix.sequence == 2U);
    Nmea(rmc, false, 82U);
    CHECK(g_bz251_fix.sequence == 3U && g_bz251_fix.protocol == BZ251_NMEA);
    Bz251_Poll(83U + BZ251_FRESH_MS - 1U);
    CHECK(baud == 230400U);
    Bz251_Poll(83U + BZ251_FRESH_MS);
    CHECK(baud == 115200U);
    Bz251_Poll(83U + 2U * BZ251_FRESH_MS);
    CHECK(baud == 38400U);
    Nmea("$*", false, 5100U);
    CHECK(g_bz251_fix.protocol == BZ251_NO_PROTOCOL);
    Test_Done();
}
