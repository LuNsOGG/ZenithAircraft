"""Decode versioned BMI160 frames alongside the existing USB CDC traffic."""

from dataclasses import dataclass
import json


@dataclass(frozen=True)
class Frame:
    sequence: int
    time_ms: int
    age_ms: int
    valid: bool
    saturation: int
    address: int
    chip_id: int
    state: int
    error: int
    errors: int
    drops: int
    accel_m_s2: tuple[float, float, float] | None
    gyro_deg_s: tuple[float, float, float] | None


def parse_line(line: bytes) -> Frame | None:
    data = json.loads(line.decode("ascii"))
    if not isinstance(data, dict):
        raise ValueError("Trama inválida")
    if "imu" not in data:
        return None  # Barometer telemetry and SD downloads share the CDC port.

    def integer(key: str, max_value: int = 0xFFFFFFFF) -> int:
        value = data[key]
        if type(value) is not int or not 0 <= value <= max_value:
            raise ValueError(f"Campo inválido: {key}")
        return value

    def axes(key: str, limit: int) -> tuple[float, float, float] | None:
        value = data[key]
        if not valid and value is None:
            return None
        if (not valid or not isinstance(value, list) or len(value) != 3 or
                any(type(item) is not int or abs(item) > limit for item in value)):
            raise ValueError(f"Ejes inválidos: {key}")
        return value[0] / 1000, value[1] / 1000, value[2] / 1000

    if integer("imu") != 1:
        raise ValueError("Versión de BMI160 no compatible")
    valid = bool(integer("ok", 1))
    state, error = integer("state", 3), integer("err", 6)
    address, chip_id = integer("addr", 127), integer("id", 255)
    age_ms, saturation = integer("age_ms", 99), integer("sat", 63)
    if address not in (0, 0x68, 0x69) or (
        valid and (state != 2 or error != 0 or address == 0 or chip_id != 0xD1)
    ) or (not valid and (age_ms != 0 or saturation != 0)):
        raise ValueError("Validez y diagnóstico incompatibles")
    return Frame(integer("seq"), integer("ms"), age_ms, valid, saturation, address, chip_id,
                 state, error, integer("errors"), integer("drops"),
                 axes("a_mm_s2", 39227), axes("g_mdps", 500000))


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
                    except (ValueError, KeyError, TypeError):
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
