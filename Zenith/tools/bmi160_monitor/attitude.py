"""Estimate attitude in aircraft axes using the accelerometer and gyro."""

from collections import deque
from dataclasses import dataclass
from math import atan2, cos, degrees, exp, hypot, isfinite, radians, sin


Vector = tuple[float, float, float]
Quaternion = tuple[float, float, float, float]
IDENTITY: Quaternion = (1, 0, 0, 0)
DOWN: Vector = (0, 0, 1)
AXES: dict[str, Vector] = {
    "+x": (1, 0, 0), "-x": (-1, 0, 0),
    "+y": (0, 1, 0), "-y": (0, -1, 0),
    "+z": (0, 0, 1), "-z": (0, 0, -1),
}
GRAVITY = 9.80665
MAX_GAP_MS = 250
MAX_GYRO_ONLY_S = 2.0
GRAVITY_TAU_S = 0.9
MIN_WEIGHT = 0.08
LEVEL_WINDOW_MS = 900
LEVEL_MIN_SPAN_MS = 650
YAW_WINDOW_MS = 2200
YAW_MIN_SPAN_MS = 1800
STATIONARY_MAX_RATE = radians(3)
STATIONARY_MIN_ALIGNMENT = cos(radians(1))
STATIONARY_MAX_RATE_CHANGE = radians(1.2)


def dot(a: Vector, b: Vector) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a: Vector, b: Vector) -> Vector:
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


@dataclass(frozen=True)
class Mounting:
    """Sensor directions pointing toward the nose and up in a level aircraft."""

    nose: str = "+y"
    up: str = "+z"

    def __post_init__(self):
        if self.nose not in AXES or self.up not in AXES or self.nose[1] == self.up[1]:
            raise ValueError("Proa y arriba requieren dos ejes distintos con su signo.")

    def to_body(self, vector: Vector) -> Vector:
        forward = AXES[self.nose]
        up = AXES[self.up]
        right = cross(forward, up)
        return dot(forward, vector), dot(right, vector), -dot(up, vector)

    def to_sensor(self, vector: Vector) -> Vector:
        forward, up = AXES[self.nose], AXES[self.up]
        right = cross(forward, up)
        x, y, z = vector
        return (x * forward[0] + y * right[0] - z * up[0],
                x * forward[1] + y * right[1] - z * up[1],
                x * forward[2] + y * right[2] - z * up[2])


@dataclass(frozen=True)
class Attitude:
    time_ms: int
    roll_deg: float   # Positive: right wing down.
    pitch_deg: float  # Positive: nose up.
    gyro_only: bool
    yaw_deg: float = 0.0  # Relative to the current heading reference.


def multiply(a: Quaternion, b: Quaternion) -> Quaternion:
    w, x, y, z = a
    v, i, j, k = b
    return (w*v - x*i - y*j - z*k, w*i + x*v + y*k - z*j,
            w*j - x*k + y*v + z*i, w*k + x*j - y*i + z*v)


def inverse(q: Quaternion) -> Quaternion:
    w, x, y, z = q
    return w, -x, -y, -z


def rotation(rate: Vector, dt: float) -> Quaternion:
    speed = hypot(*rate)
    if speed == 0:
        return IDENTITY
    half = speed * dt / 2
    scale = sin(half) / speed
    return cos(half), rate[0] * scale, rate[1] * scale, rate[2] * scale


def rotate(q: Quaternion, vector: Vector) -> Vector:
    _, x, y, z = multiply(multiply(q, (0, *vector)), inverse(q))
    return x, y, z


def angles(q: Quaternion) -> Vector:
    x, y, z = rotate(inverse(q), DOWN)
    north, east, _ = rotate(q, (1, 0, 0))
    return atan2(y, z), atan2(-x, hypot(y, z)), atan2(east, north)


def tilt_rotation(roll: float, pitch: float) -> Quaternion:
    return multiply(rotation((0, pitch, 0), 1), rotation((roll, 0, 0), 1))


def tilt_from_down(down: Vector) -> Quaternion:
    x, y, z = down
    return tilt_rotation(atan2(y, z), atan2(-x, hypot(y, z)))


class AttitudeEstimator:
    def __init__(self, mounting: Mounting = Mounting()):
        self.mounting = mounting
        self.level_offset = IDENTITY
        self.gyro_bias: Vector = (0, 0, 0)
        self.horizon_zeroed = False
        self.reset()

    def reset(self):
        self.current: Attitude | None = None
        self.orientation = IDENTITY
        self.yaw_reference = 0.0
        self.last_gyro: Vector = (0, 0, 0)
        self.gyro_only_s = 0.0
        self.stationary_samples: deque[tuple[int, Vector, Vector]] = deque(maxlen=256)

    def publish(self, time_ms: int, gyro_only: bool) -> Attitude:
        roll, pitch, heading = angles(multiply(self.orientation, self.level_offset))
        yaw = (degrees(heading - self.yaw_reference) + 180) % 360 - 180
        self.current = Attitude(time_ms, degrees(roll), degrees(pitch), gyro_only, yaw)
        return self.current

    def stationary_average(self, window_ms: int, minimum_span_ms: int) -> tuple[Vector, Vector] | None:
        current = self.current
        if current is None or current.gyro_only:
            return None
        samples = [sample for sample in self.stationary_samples
                   if ((current.time_ms - sample[0]) & 0xFFFFFFFF) <= window_ms]
        if not samples or ((current.time_ms - samples[0][0]) & 0xFFFFFFFF) < minimum_span_ms:
            return None

        mean_down = tuple(sum(sample[1][axis] for sample in samples) for axis in range(3))
        magnitude = hypot(*mean_down)
        down = tuple(value / magnitude for value in mean_down)
        rates = tuple(sum(sample[2][axis] for sample in samples) / len(samples)
                      for axis in range(3))
        if any(hypot(*(value - mean for value, mean in zip(gyro, rates))) > STATIONARY_MAX_RATE_CHANGE
               for _, _, gyro in samples):
            return None
        return down, rates

    def zero_horizon(self) -> bool:
        current = self.current
        estimate = self.stationary_average(LEVEL_WINDOW_MS, LEVEL_MIN_SPAN_MS)
        if current is None or estimate is None:
            return False
        down, rates = estimate
        # Replace the tilt component while preserving any calibrated yaw bias.
        vertical_change = dot(self.gyro_bias, down) - dot(rates, down)
        self.gyro_bias = tuple(rate + vertical_change * axis for rate, axis in zip(rates, down))
        heading = angles(self.orientation)[2]
        tilt = tilt_from_down(down)
        self.orientation = multiply(rotation((0, 0, heading), 1), tilt)
        self.level_offset = inverse(tilt)
        self.horizon_zeroed = True
        self.yaw_reference = heading - radians(current.yaw_deg)
        self.publish(current.time_ms, current.gyro_only)
        return True

    def zero_yaw(self) -> bool:
        current = self.current
        estimate = self.stationary_average(YAW_WINDOW_MS, YAW_MIN_SPAN_MS)
        if current is None or estimate is None:
            return False
        down, rates = estimate
        # Only replace the bias parallel to gravity. Roll and pitch keep their zero.
        vertical_change = dot(rates, down) - dot(self.gyro_bias, down)
        self.gyro_bias = tuple(bias + vertical_change * axis for bias, axis in zip(self.gyro_bias, down))
        self.yaw_reference = angles(multiply(self.orientation, self.level_offset))[2]
        self.publish(current.time_ms, current.gyro_only)
        return True

    def track_stationary_sample(self, time_ms: int, down: Vector, gyro: Vector, weight: float):
        samples = self.stationary_samples
        if weight < .8 or hypot(*gyro) > STATIONARY_MAX_RATE:
            samples.clear()
            return
        while samples and ((time_ms - samples[0][0]) & 0xFFFFFFFF) > YAW_WINDOW_MS:
            samples.popleft()
        if samples and dot(samples[0][1], down) < STATIONARY_MIN_ALIGNMENT:
            samples.clear()
        samples.append((time_ms, down, gyro))

    def update(self, time_ms: int, accel_m_s2: Vector, gyro_deg_s: Vector,
               saturation: int = 0) -> Attitude | None:
        if saturation & 0x38 or not all(isfinite(value) for value in (*accel_m_s2, *gyro_deg_s)):
            self.reset()
            return None

        elapsed_ms = (time_ms - self.current.time_ms) & 0xFFFFFFFF if self.current else 0
        if self.current and elapsed_ms == 0:
            return self.current
        if elapsed_ms > MAX_GAP_MS:
            self.reset()

        accel = self.mounting.to_body(accel_m_s2)
        gyro = self.mounting.to_body(tuple(radians(value) for value in gyro_deg_s))
        norm = hypot(*accel)
        gravity_error = abs(norm / GRAVITY - 1)
        measured_down = tuple(-value / norm for value in accel) if norm else (0, 0, 0)
        # Reduce the correction as specific force departs from 1 g.
        weight = max(0.0, min(1.0, (0.20 - gravity_error) / 0.12))
        if saturation & 0x07:
            weight = 0.0
        self.track_stationary_sample(time_ms, measured_down, gyro, weight)

        if self.current is None:
            if weight < 0.65 or hypot(*gyro) > radians(20):
                return None
            self.orientation = tilt_from_down(measured_down)
            self.yaw_reference = angles(multiply(self.orientation, self.level_offset))[2]
            gyro_only = False
        else:
            dt = elapsed_ms / 1000
            average_gyro = tuple((previous + value) / 2 - bias
                                 for previous, value, bias in zip(self.last_gyro, gyro, self.gyro_bias))
            orientation = multiply(self.orientation, rotation(average_gyro, dt))
            predicted = rotate(inverse(orientation), DOWN)
            # A large disagreement also occurs during translational acceleration.
            if dot(predicted, measured_down) < cos(radians(35)):
                weight = 0.0
            gyro_only = weight < MIN_WEIGHT
            self.gyro_only_s = self.gyro_only_s + dt if gyro_only else 0.0
            if self.gyro_only_s >= MAX_GYRO_ONLY_S:
                self.reset()
                return None
            correction = 0.0 if gyro_only else weight * (1 - exp(-dt / GRAVITY_TAU_S))
            blended = tuple(a + correction * (b - a) for a, b in zip(predicted, measured_down))
            magnitude = hypot(*blended)
            corrected = tuple(value / magnitude for value in blended)
            # The body-frame correction maps corrected down to predicted down.
            delta = (1 + dot(corrected, predicted), *cross(corrected, predicted))
            delta_norm = hypot(*delta)
            self.orientation = multiply(orientation, tuple(value / delta_norm for value in delta))
            norm_q = hypot(*self.orientation)
            self.orientation = tuple(value / norm_q for value in self.orientation)

        self.last_gyro = gyro
        return self.publish(time_ms, gyro_only)
