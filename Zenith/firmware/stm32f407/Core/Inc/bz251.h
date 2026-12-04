#ifndef ZENITH_BZ251_H
#define ZENITH_BZ251_H

#include <stdint.h>

#define BZ251_FRESH_MS 2500U

typedef enum {
    BZ251_NO_PROTOCOL,
    BZ251_NMEA,
    BZ251_UBX
} bz251_protocol_t;

enum bz251_validity {
    BZ251_POSITION = 1U << 0,
    BZ251_ALTITUDE = 1U << 1,
    BZ251_SPEED = 1U << 2,
    BZ251_COURSE = 1U << 3,
    BZ251_SATELLITES = 1U << 4,
    BZ251_HDOP = 1U << 5,
    BZ251_UTC = 1U << 6
};

typedef struct {
    uint32_t sequence;
    uint32_t time_ms; /* TIM2 at decoder publication, with UART and service latency. */
    uint32_t utc_ms; /* GNSS time of day if BZ251_UTC is set. */
    int32_t latitude_e7;
    int32_t longitude_e7;
    int32_t altitude_msl_mm;
    uint32_t ground_speed_mm_s;
    uint32_t course_e5; /* True course over ground in 10^-5 degrees. */
    uint16_t hdop_centi;
    uint8_t satellites;
    uint8_t valid;
    bz251_protocol_t protocol;
} bz251_fix_t;

static inline int32_t Bz251_AgeMs(const bz251_fix_t *fix, uint32_t tick_ms)
{
    const uint32_t age_ms = tick_ms - fix->time_ms;
    return fix->protocol != BZ251_NO_PROTOCOL && age_ms < BZ251_FRESH_MS ?
        (int32_t)age_ms : -1;
}

typedef struct {
    uint32_t baud;
    uint32_t bad_packets;
} bz251_status_t;

/* Single foreground writer. Both snapshots are also available in SWD Watch. */
extern volatile bz251_fix_t g_bz251_fix;
extern volatile bz251_status_t g_bz251_status;

void Bz251_Init(uint32_t tick_ms);
void Bz251_Poll(uint32_t tick_ms);

#endif
