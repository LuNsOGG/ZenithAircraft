"""Decode BZ-251 CDC telemetry alongside the other Zenith streams."""

from dataclasses import dataclass
import json


@dataclass(frozen=True)
class Frame:
    sequence: int
    time_ms: int
    age_ms: int | None
    protocol: str | None
    latitude_deg: float | None
    longitude_deg: float | None
    altitude_msl_m: float | None
    speed_m_s: float | None
    course_deg: float | None
    satellites: int | None
    hdop: float | None
    utc_ms: int | None
    baud: int
    received_bytes: int
    uart_errors: int
    lost_bytes: int
    bad_packets: int
    usb_drops: int


def parse_line(line: bytes) -> Frame | None:
    data = json.loads(line.decode("ascii"))
    if not isinstance(data, dict):
        raise ValueError("Se esperaba una trama JSON")
    if "gps" not in data:
        return None

    def integer(key, minimum=0, maximum=0xFFFFFFFF):
        value = data[key]
        if type(value) is not int or not minimum <= value <= maximum:
            raise ValueError(f"Valor inválido en {key}")
        return value

    integer("gps", 1, 1)
    protocol = (None, "NMEA", "UBX")[integer("proto", 0, 2)]
    age = integer("age_ms", -1, 2499)
    valid = integer("valid", 0, 127)
    if ((protocol is None) != (age == -1) or
            (protocol is None and valid) or
            (valid & 0x0E and not valid & 1)):
        raise ValueError("Estado de navegación incoherente")

    def optional(key, flag, minimum, maximum, scale=1):
        if not valid & (1 << flag):
            return None
        value = integer(key, minimum, maximum)
        return value if scale == 1 else value / scale

    return Frame(
        sequence=integer("seq"),
        time_ms=integer("ms"),
        age_ms=None if age == -1 else age,
        protocol=protocol,
        latitude_deg=optional("lat_e7", 0, -900000000, 900000000, 10_000_000),
        longitude_deg=optional("lon_e7", 0, -1800000000, 1800000000, 10_000_000),
        altitude_msl_m=optional("alt_msl_mm", 1, -(2**31), 2**31 - 1, 1_000),
        speed_m_s=optional("speed_mm_s", 2, 0, 2**31 - 1, 1_000),
        course_deg=optional("cog_e5", 3, 0, 35_999_999, 100_000),
        satellites=optional("sv", 4, 0, 255),
        hdop=optional("hdop_centi", 5, 0, 65_535, 100),
        utc_ms=optional("utc_ms", 6, 0, 86_399_999),
        baud=integer("baud", 1, 1_000_000),
        received_bytes=integer("rx"),
        uart_errors=integer("uart_err"),
        lost_bytes=integer("rx_lost"),
        bad_packets=integer("bad"),
        usb_drops=integer("drops"),
    )


class Decoder:
    def __init__(self):
        self.buffer = bytearray()
        self.discarding = False
        self.errors = 0

    def feed(self, chunk: bytes) -> list[Frame]:
        frames = []
        for byte in chunk:
            if byte == 10:
                if self.buffer and not self.discarding:
                    try:
                        frame = parse_line(bytes(self.buffer))
                        if frame is not None:
                            frames.append(frame)
                    except (ValueError, KeyError):
                        self.errors += 1
                self.buffer.clear()
                self.discarding = False
            elif not self.discarding:
                if len(self.buffer) < 511:
                    self.buffer.append(byte)
                else:
                    self.errors += 1
                    self.buffer.clear()
                    self.discarding = True
        return frames
