#include "bz251.h"
#include "usart2.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define RX_BUDGET 96U
#define NMEA_CAPACITY 128U
#define UBX_PVT_LENGTH 92U
#define UBX_MAX_PAYLOAD 2048U
#define NMEA_PAIR_MS 500U
#define DAY_MS 86400000U

enum rx_state { SYNC, NMEA, UBX_SYNC, UBX_HEADER, UBX_DATA, UBX_CKA, UBX_CKB };
enum nmea_kind { NO_NMEA, GGA, RMC };

/* The connected BZ-251 streams at 230400; retain the other documented rates. */
static const uint32_t rates[] = {230400U, 115200U, 38400U, 9600U, 57600U};
static unsigned rate_index;
static uint32_t rate_started_ms;
static uint32_t seen_uart_errors;
static uint32_t seen_uart_drops;
static enum nmea_kind last_nmea;

static enum rx_state state;
static uint16_t used;
static char nmea[NMEA_CAPACITY];
static uint8_t ubx_header[4];
static uint8_t ubx_pvt[UBX_PVT_LENGTH];
static uint16_t ubx_length;
static bool ubx_is_pvt;
static uint8_t ck_a;
static uint8_t ck_b;

volatile bz251_fix_t g_bz251_fix;
volatile bz251_status_t g_bz251_status;

static bool IsDigit(char c)
{
    return c >= '0' && c <= '9';
}

/* Integer fixed point, truncating excess fractional places and checking overflow. */
static bool Decimal(const char *field, unsigned places, int32_t *out)
{
    const bool negative = *field == '-';
    field += negative;
    if (!IsDigit(*field)) {
        return false;
    }
    uint32_t value = 0U;
    do {
        const uint32_t digit = (uint32_t)(*field++ - '0');
        if (value > (INT32_MAX - digit) / 10U) {
            return false;
        }
        value = value * 10U + digit;
    } while (IsDigit(*field));

    if (*field == '.') {
        ++field;
        if (!IsDigit(*field)) {
            return false;
        }
        while (IsDigit(*field)) {
            const uint32_t digit = (uint32_t)(*field++ - '0');
            if (places != 0U) {
                if (value > (INT32_MAX - digit) / 10U) {
                    return false;
                }
                value = value * 10U + digit;
                --places;
            }
        }
    }
    if (*field != '\0') {
        return false;
    }
    for (; places != 0U; --places) {
        if (value > INT32_MAX / 10U) {
            return false;
        }
        value *= 10U;
    }
    *out = negative ? -(int32_t)value : (int32_t)value;
    return true;
}

static bool Digits(const char *field, unsigned count, uint32_t *value)
{
    *value = 0U;
    for (unsigned i = 0U; i < count; ++i) {
        if (!IsDigit(field[i])) {
            return false;
        }
        *value = *value * 10U + (uint32_t)(field[i] - '0');
    }
    return true;
}

static bool NmeaTime(const char *field, uint32_t *utc_ms)
{
    uint32_t hours, minutes, seconds;
    int32_t second_ms;
    if (!Digits(field, 2U, &hours) || !Digits(field + 2, 2U, &minutes) ||
        !Digits(field + 4, 2U, &seconds) ||
        (field[6] != '\0' && field[6] != '.') ||
        hours >= 24U || minutes >= 60U || seconds >= 60U ||
        !Decimal(field + 4, 3U, &second_ms)) {
        return false;
    }
    *utc_ms = (hours * 60U + minutes) * 60000U + (uint32_t)second_ms;
    return true;
}

static bool Coordinate(const char *field, const char *hemisphere, unsigned digits,
                       uint32_t limit, char positive, char negative, int32_t *out)
{
    uint32_t degrees, whole_minutes;
    int32_t minutes_e7;
    if ((*hemisphere != positive && *hemisphere != negative) || hemisphere[1] != '\0' ||
        !Digits(field, digits, &degrees) || !Digits(field + digits, 2U, &whole_minutes) ||
        (field[digits + 2U] != '\0' && field[digits + 2U] != '.') ||
        !Decimal(field + digits, 7U, &minutes_e7) ||
        whole_minutes >= 60U || degrees > limit || (degrees == limit && minutes_e7 != 0)) {
        return false;
    }
    const int32_t magnitude = (int32_t)(degrees * 10000000U) + (minutes_e7 + 30) / 60;
    *out = *hemisphere == negative ? -magnitude : magnitude;
    return true;
}

static bool NmeaPosition(const char *const *field, bz251_fix_t *fix)
{
    return Coordinate(field[0], field[1], 2U, 90U, 'N', 'S', &fix->latitude_e7) &&
           Coordinate(field[2], field[3], 3U, 180U, 'E', 'W', &fix->longitude_e7);
}

static bool UnsignedField(const char *field, uint8_t *out)
{
    uint32_t value;
    const size_t length = strlen(field);
    if (length == 0U || length > 3U || !Digits(field, (unsigned)length, &value) ||
        value > UINT8_MAX) {
        return false;
    }
    *out = (uint8_t)value;
    return true;
}

static bool ReadGga(const char *const *field, size_t count, bz251_fix_t *fix)
{
    uint8_t quality;
    if (count <= 10U || !UnsignedField(field[6], &quality)) {
        return false;
    }
    if (UnsignedField(field[7], &fix->satellites)) {
        fix->valid |= BZ251_SATELLITES;
    }
    if (quality == 0U || quality > 5U || !NmeaPosition(field + 2, fix)) {
        return true;
    }
    fix->valid |= BZ251_POSITION;
    int32_t hdop;
    if (Decimal(field[8], 2U, &hdop) && hdop >= 0 && hdop <= UINT16_MAX) {
        fix->hdop_centi = (uint16_t)hdop;
        fix->valid |= BZ251_HDOP;
    }
    if (strcmp(field[10], "M") == 0 && Decimal(field[9], 3U, &fix->altitude_msl_mm)) {
        fix->valid |= BZ251_ALTITUDE;
    }
    return true;
}

static bool ReadRmc(const char *const *field, size_t count, bz251_fix_t *fix)
{
    if (count <= 9U || (strcmp(field[2], "A") != 0 && strcmp(field[2], "V") != 0)) {
        return false;
    }
    if (field[2][0] != 'A' || !NmeaPosition(field + 3, fix)) {
        return true;
    }
    if (count > 12U && field[12][0] != '\0' &&
        (field[12][1] != '\0' || strchr("ADFRP", field[12][0]) == NULL)) {
        return true;
    }
    fix->valid |= BZ251_POSITION;
    int32_t milli_knots, cog;
    if (Decimal(field[7], 3U, &milli_knots) && milli_knots >= 0) {
        fix->ground_speed_mm_s = (uint32_t)(((uint64_t)milli_knots * 1852U + 1800U) / 3600U);
        fix->valid |= BZ251_SPEED;
    }
    if (Decimal(field[8], 5U, &cog) && cog >= 0 && cog <= 36000000) {
        fix->course_e5 = (uint32_t)cog % 36000000U;
        fix->valid |= BZ251_COURSE;
    }
    return true;
}

static void Publish(bz251_fix_t *fix, uint32_t tick_ms)
{
    fix->sequence = g_bz251_fix.sequence + 1U;
    fix->time_ms = tick_ms;
    g_bz251_fix = *fix;
}

static void PublishNmea(bz251_fix_t *fix, enum nmea_kind kind, uint32_t tick_ms)
{
    const bz251_fix_t previous = g_bz251_fix;
    const uint32_t elapsed = tick_ms - previous.time_ms;
    if (previous.protocol == BZ251_UBX && elapsed < BZ251_FRESH_MS) {
        return; /* NAV-PVT carries a complete solution when both protocols are enabled. */
    }
    if (previous.protocol == BZ251_NMEA && kind != last_nmea && elapsed < NMEA_PAIR_MS &&
        (previous.valid & fix->valid & BZ251_UTC) != 0U && previous.utc_ms == fix->utc_ms) {
        if (kind == RMC) {
            fix->valid |= previous.valid & (BZ251_ALTITUDE | BZ251_SATELLITES | BZ251_HDOP);
            fix->altitude_msl_mm = previous.altitude_msl_mm;
            fix->satellites = previous.satellites;
            fix->hdop_centi = previous.hdop_centi;
        } else {
            fix->valid |= previous.valid & (BZ251_SPEED | BZ251_COURSE);
            fix->ground_speed_mm_s = previous.ground_speed_mm_s;
            fix->course_e5 = previous.course_e5;
        }
        if ((previous.valid & fix->valid & BZ251_POSITION) == 0U) {
            fix->valid &= BZ251_SATELLITES | BZ251_UTC;
        }
    }
    last_nmea = kind;
    Publish(fix, tick_ms);
}

static int HexDigit(char c)
{
    if (IsDigit(c)) return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void FinishNmea(uint32_t tick_ms)
{
    if (used != 0U && nmea[used - 1U] == '\r') {
        --used;
    }
    nmea[used] = '\0';
    char *end = strchr(nmea, '*');
    if (used < 3U || end != nmea + (used - 3U) || strchr(nmea, '\r') != NULL) {
        ++g_bz251_status.bad_packets;
        return;
    }
    const int high = HexDigit(end[1]);
    const int low = HexDigit(end[2]);
    uint8_t checksum = 0U;
    for (const char *c = nmea; c < end; ++c) {
        checksum ^= (uint8_t)*c;
    }
    if (high < 0 || low < 0 || (high * 16 + low) != checksum) {
        ++g_bz251_status.bad_packets;
        return;
    }
    *end = '\0';
    char *comma = strchr(nmea, ',');
    if (comma != nmea + 5 || nmea[0] < 'A' || nmea[0] > 'Z' ||
        nmea[1] < 'A' || nmea[1] > 'Z') {
        return;
    }
    const enum nmea_kind kind = memcmp(nmea + 2, "GGA", 3) == 0 ? GGA :
                                memcmp(nmea + 2, "RMC", 3) == 0 ? RMC : NO_NMEA;
    if (kind == NO_NMEA) {
        return;
    }
    const char *field[13] = {nmea};
    size_t count = 1U;
    for (; comma != NULL && count < sizeof field / sizeof field[0]; comma = strchr(comma, ',')) {
        *comma++ = '\0';
        field[count++] = comma;
    }
    if (comma != NULL) {
        *comma = '\0';
    }
    bz251_fix_t fix = {.protocol = BZ251_NMEA};
    if (!(kind == GGA ? ReadGga(field, count, &fix) : ReadRmc(field, count, &fix))) {
        ++g_bz251_status.bad_packets;
        return;
    }
    if (NmeaTime(field[1], &fix.utc_ms)) {
        fix.valid |= BZ251_UTC;
    }
    PublishNmea(&fix, kind, tick_ms);
}

static int32_t ReadLeI32(const uint8_t *bytes)
{
    return (int32_t)((uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
                     (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24);
}

static void PublishPvt(uint32_t tick_ms)
{
    bz251_fix_t fix = {.protocol = BZ251_UBX, .valid = BZ251_SATELLITES,
                       .satellites = ubx_pvt[23]};
    const uint8_t hour = ubx_pvt[8], minute = ubx_pvt[9], second = ubx_pvt[10];
    const int32_t nano = ReadLeI32(ubx_pvt + 16);
    if ((ubx_pvt[11] & 6U) == 6U && hour < 24U && minute < 60U && second < 60U &&
        nano >= -1000000000 && nano <= 1000000000) {
        const int32_t tod = ((int32_t)hour * 3600 + (int32_t)minute * 60 + second) * 1000;
        fix.utc_ms = ((uint32_t)(tod + nano / 1000000 + (int32_t)DAY_MS)) % DAY_MS;
        fix.valid |= BZ251_UTC;
    }
    const uint8_t type = ubx_pvt[20];
    if ((ubx_pvt[21] & 1U) != 0U && (ubx_pvt[78] & 1U) == 0U && type >= 2U && type <= 4U) {
        fix.longitude_e7 = ReadLeI32(ubx_pvt + 24);
        fix.latitude_e7 = ReadLeI32(ubx_pvt + 28);
        if (fix.longitude_e7 >= -1800000000 && fix.longitude_e7 <= 1800000000 &&
            fix.latitude_e7 >= -900000000 && fix.latitude_e7 <= 900000000) {
            fix.valid |= BZ251_POSITION;
            if (type >= 3U) {
                fix.altitude_msl_mm = ReadLeI32(ubx_pvt + 36);
                fix.valid |= BZ251_ALTITUDE;
            }
            const int32_t speed = ReadLeI32(ubx_pvt + 60);
            const int32_t course = ReadLeI32(ubx_pvt + 64);
            if (speed >= 0) {
                fix.ground_speed_mm_s = (uint32_t)speed;
                fix.valid |= BZ251_SPEED;
            }
            if (course >= -36000000 && course <= 36000000) {
                fix.course_e5 = (uint32_t)(course + 36000000) % 36000000U;
                fix.valid |= BZ251_COURSE;
            }
        }
    }
    Publish(&fix, tick_ms);
}

static void StartFrame(uint8_t byte)
{
    state = byte == '$' ? NMEA : byte == 0xB5U ? UBX_SYNC : SYNC;
    used = 0U;
}

static void AddUbxByte(uint8_t byte)
{
    ck_a = (uint8_t)(ck_a + byte);
    ck_b = (uint8_t)(ck_b + ck_a);
}

static void Feed(uint8_t byte, uint32_t tick_ms)
{
    switch (state) {
    case SYNC:
        StartFrame(byte);
        break;
    case NMEA:
        if (byte == '\n') {
            FinishNmea(tick_ms);
            state = SYNC;
        } else if (used == NMEA_CAPACITY - 1U || byte == '$' ||
                   (byte != '\r' && (byte < 32U || byte > 126U))) {
            ++g_bz251_status.bad_packets;
            StartFrame(byte);
        } else {
            nmea[used++] = (char)byte;
        }
        break;
    case UBX_SYNC:
        if (byte == 0x62U) {
            state = UBX_HEADER;
            ck_a = ck_b = 0U;
        } else {
            StartFrame(byte);
        }
        break;
    case UBX_HEADER:
        AddUbxByte(byte);
        ubx_header[used++] = byte;
        if (used == sizeof ubx_header) {
            ubx_length = (uint16_t)(ubx_header[2] | (uint16_t)ubx_header[3] << 8);
            ubx_is_pvt = ubx_header[0] == 1U && ubx_header[1] == 7U && ubx_length == UBX_PVT_LENGTH;
            used = 0U;
            if (ubx_length > UBX_MAX_PAYLOAD) {
                ++g_bz251_status.bad_packets;
                StartFrame(byte);
            } else {
                state = ubx_length == 0U ? UBX_CKA : UBX_DATA;
            }
        }
        break;
    case UBX_DATA:
        if (ubx_is_pvt) {
            ubx_pvt[used] = byte;
        }
        AddUbxByte(byte);
        if (++used == ubx_length) {
            state = UBX_CKA;
        }
        break;
    case UBX_CKA:
        if (byte == ck_a) {
            state = UBX_CKB;
        } else {
            ++g_bz251_status.bad_packets;
            StartFrame(byte);
        }
        break;
    case UBX_CKB:
        if (byte == ck_b) {
            if (ubx_is_pvt) {
                PublishPvt(tick_ms);
            }
            state = SYNC;
        } else {
            ++g_bz251_status.bad_packets;
            StartFrame(byte);
        }
        break;
    }
}

void Bz251_Init(uint32_t tick_ms)
{
    rate_index = 0U;
    rate_started_ms = tick_ms;
    seen_uart_errors = seen_uart_drops = 0U;
    last_nmea = NO_NMEA;
    StartFrame(0U);
    g_bz251_fix = (bz251_fix_t){0};
    g_bz251_status = (bz251_status_t){.baud = rates[rate_index]};
    Usart2_Init(rates[rate_index]);
}

void Bz251_Poll(uint32_t tick_ms)
{
    Usart2_Poll();
    const uint32_t errors = g_usart2_status.errors;
    const uint32_t dropped = g_usart2_status.dropped;
    if (errors != seen_uart_errors || dropped != seen_uart_drops) {
        seen_uart_errors = errors;
        Usart2_DiscardRx();
        seen_uart_drops = g_usart2_status.dropped;
        StartFrame(0U);
    }
    uint8_t byte;
    for (unsigned budget = 0U; budget < RX_BUDGET && Usart2_Read(&byte); ++budget) {
        Feed(byte, tick_ms);
    }
    if (g_bz251_fix.protocol != BZ251_NO_PROTOCOL &&
        (uint32_t)(tick_ms - g_bz251_fix.time_ms) < BZ251_FRESH_MS) {
        return;
    }
    if ((uint32_t)(tick_ms - rate_started_ms) >= BZ251_FRESH_MS) {
        rate_index = (rate_index + 1U) % (sizeof rates / sizeof rates[0]);
        rate_started_ms = tick_ms;
        g_bz251_fix.protocol = BZ251_NO_PROTOCOL;
        g_bz251_fix.valid = 0U;
        StartFrame(0U);
        g_bz251_status.baud = rates[rate_index];
        Usart2_SetBaud(rates[rate_index]);
    }
}
