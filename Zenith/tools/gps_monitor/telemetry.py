"""Decode BZ-251 CDC telemetry alongside the other Zenith streams."""

from dataclasses import dataclass
import json

MAG_FRESH_MS = 250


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


@dataclass(frozen=True)
class MagFrame:
    sequence: int
    time_ms: int
    age_ms: int | None
    model: str | None
    error: int
    errors: int
    usb_drops: int
    axes_lsb: tuple[int, int, int] | None
    heading_deg: float | None = None


def parse_line(line: bytes) -> Frame | MagFrame | None:
    data = json.loads(line.decode("ascii"))
    if not isinstance(data, dict):
        raise ValueError("Se esperaba una trama JSON")
    def integer(key, minimum=0, maximum=0xFFFFFFFF):
        value = data[key]
        if type(value) is not int or not minimum <= value <= maximum:
            raise ValueError(f"Valor inválido en {key}")
        return value

    if "mag" in data:
        integer("mag", 1, 1)
        model = (None, "QMC5883L", "QMC5883P")[integer("model", 0, 2)]
        valid = integer("ok", 0, 1)
        age = integer("age_ms", -1, MAG_FRESH_MS - 1)
        error = integer("err", 0, 4)
        axes = data["b_lsb"]
        heading = None if data.get("heading_cdeg") is None else integer("heading_cdeg", 0, 35999) / 100
        if valid:
            if (model is None or age < 0 or error or not isinstance(axes, list) or len(axes) != 3
                    or not all(type(axis) is int and -32768 <= axis <= 32767 for axis in axes)
                    or (heading is not None and axes[:2] == [0, 0])):
                raise ValueError("Muestra magnética inválida")
        elif age != -1 or axes is not None or heading is not None:
            raise ValueError("Validez magnética incoherente")
        return MagFrame(integer("seq"), integer("ms"), age if valid else None, model, error,
                        integer("errors"), integer("drops"), tuple(axes) if valid else None, heading)

    if "gps" not in data:
        return None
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

    def feed(self, chunk: bytes) -> list[Frame | MagFrame]:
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
