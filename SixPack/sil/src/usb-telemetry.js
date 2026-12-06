"use strict";

window.SixPackUsbTelemetry = (() => {
  const UINT32_MAX = 0xffffffff;
  const MAX_LINE_LENGTH = 511;
  const STALE_AFTER_MS = 500;
  const GPS_STALE_AFTER_MS = 2500;
  const VSI_WINDOW_MS = 2500;
  const VSI_MIN_SPAN_MS = 500;
  const VSI_MAX_SAMPLES = 64;
  const VSI_TAU_MS = 600;
  const TURN_TAU_MS = 300;
  const SLIP_TAU_MS = 450;
  const FEET_PER_METER = 1 / 0.3048;
  const KNOTS_PER_MPS = 3600 / 1852;
  const GRAVITY = 9.80665;
  const RAD = Math.PI / 180;
  const DOWN = [0, 0, 1];
  const IDENTITY = [1, 0, 0, 0];
  const MAX_ATTITUDE_GAP_MS = 250;
  const MAX_GYRO_ONLY_MS = 2000;
  const GRAVITY_TAU_S = 0.9;
  const BALL_FULL_SCALE_RAD = 15 * RAD;

  const elapsedMs = (now, then) => (now - then) >>> 0;
  const clamp = (value, low, high) => Math.max(low, Math.min(high, value));
  const uint = (value, max = UINT32_MAX) => Number.isInteger(value) && value >= 0 && value <= max;

  function decodeBarometer(data) {
    const integers = ["seq", "ms", "elapsed", "n", "drops", "err", "overruns", "zero"];
    const numbers = ["p", "t", "rel", "asl", "ref", "std", "hz"];
    if (data.v !== 1 || !integers.every(key => uint(data[key])) ||
        !numbers.every(key => Number.isFinite(data[key])) ||
        !uint(data.rel_ok, 1) || !uint(data.asl_ok, 1) || !uint(data.state, 3) ||
        (data.rel_ok && (data.state !== 3 || !data.asl_ok)) ||
        (data.asl_ok && (data.p < 30000 || data.p > 125000 || data.t < -40 || data.t > 85)) ||
        data.std < 0 || data.hz < 0 || Math.abs(data.rel) > 20000 || Math.abs(data.asl) > 20000) {
      throw new Error("Trama BMP388 inválida");
    }
    return { ...data, kind: "bmp388" };
  }

  function decodeImu(data) {
    const integers = ["seq", "ms", "errors", "drops"];
    const axes = (vector, limit) => Array.isArray(vector) && vector.length === 3 &&
      vector.every(value => Number.isInteger(value) && Math.abs(value) <= limit);
    if (data.imu !== 1 || !integers.every(key => uint(data[key])) ||
        !uint(data.ok, 1) || !uint(data.state, 3) || !uint(data.err, 6) ||
        !uint(data.id, 255) || !uint(data.age_ms, 99) || !uint(data.sat, 63) ||
        ![0, 0x68, 0x69].includes(data.addr)) {
      throw new Error("Trama BMI160 inválida");
    }
    if (data.ok ? (data.state !== 2 || data.err !== 0 || data.addr === 0 || data.id !== 0xd1 ||
                  !axes(data.a_mm_s2, 39227) || !axes(data.g_mdps, 500000)) :
                  (data.age_ms !== 0 || data.sat !== 0 || data.a_mm_s2 !== null || data.g_mdps !== null)) {
      throw new Error("Validez del BMI160 incoherente");
    }
    return { ...data, kind: "bmi160" };
  }

  function decodeGps(data) {
    const { proto, age_ms: ageMs, valid } = data;
    if (data.gps !== 1 || !uint(proto, 2) || !uint(valid, 127) ||
        !Number.isInteger(ageMs) || ageMs < -1 || ageMs >= GPS_STALE_AFTER_MS ||
        (proto === 0) !== (ageMs === -1) || (proto === 0 && valid !== 0) ||
        ((valid & 0x0e) && !(valid & 1))) {
      throw new Error("Estado de navegación GPS incoherente");
    }

    function integer(key, min = 0, max = UINT32_MAX) {
      const value = data[key];
      if (!Number.isInteger(value) || value < min || value > max) throw new Error(`Campo GPS inválido: ${key}`);
      return value;
    }

    function optional(bit, key, min, max, scale = 1) {
      return valid & (1 << bit) ? integer(key, min, max) / scale : null;
    }

    return {
      kind: "gps",
      seq: integer("seq"),
      ms: integer("ms"),
      ageMs: ageMs < 0 ? null : ageMs,
      protocol: [null, "NMEA", "UBX"][proto],
      fix: proto === 0 ? null : {
        latitudeDeg: optional(0, "lat_e7", -900_000_000, 900_000_000, 10_000_000),
        longitudeDeg: optional(0, "lon_e7", -1_800_000_000, 1_800_000_000, 10_000_000),
        altitudeMslM: optional(1, "alt_msl_mm", -0x80000000, 0x7fffffff, 1000),
        speedMps: optional(2, "speed_mm_s", 0, 0x7fffffff, 1000),
        courseDeg: optional(3, "cog_e5", 0, 35_999_999, 100_000),
        satellites: optional(4, "sv", 0, 255),
        hdop: optional(5, "hdop_centi", 0, 65535, 100),
        utcMs: optional(6, "utc_ms", 0, 86_399_999)
      },
      diagnostics: {
        baud: integer("baud", 1, 1_000_000),
        receivedBytes: integer("rx"),
        uartErrors: integer("uart_err"),
        lostBytes: integer("rx_lost"),
        badPackets: integer("bad"),
        usbDrops: integer("drops")
      }
    };
  }

  function createDecoder() {
    let buffer = "";
    let discarding = false;
    let errors = 0;

    function decodeLine(line) {
      if (!line) return null;
      try {
        if (line.length > MAX_LINE_LENGTH || /[^\x00-\x7f]/.test(line)) throw new Error("Línea inválida");
        const data = JSON.parse(line);
        if (data && typeof data === "object" && !Array.isArray(data)) {
          if (Object.hasOwn(data, "imu")) return decodeImu(data);
          if (Object.hasOwn(data, "v")) return decodeBarometer(data);
          if (Object.hasOwn(data, "gps")) return decodeGps(data);
          if (Object.hasOwn(data, "sd")) return null;
        }
        throw new Error("Trama desconocida");
      } catch {
        errors += 1;
        return null;
      }
    }

    function feed(chunk) {
      const frames = [];
      const isText = typeof chunk === "string";
      for (let i = 0; i < chunk.length; i += 1) {
        const code = isText ? chunk.charCodeAt(i) : chunk[i];
        if (code === 10) {
          const frame = discarding ? null : decodeLine(buffer);
          if (frame) frames.push(frame);
          buffer = "";
          discarding = false;
        } else if (!discarding) {
          if (buffer.length < MAX_LINE_LENGTH) {
            buffer += String.fromCharCode(code);
          } else {
            errors += 1;
            buffer = "";
            discarding = true;
          }
        }
      }
      return frames;
    }

    return { decodeLine, feed, get errors() { return errors; } };
  }

  // Montaje de banco: Y+ hacia la proa, Z+ arriba. Ejes de avión: proa, derecha, abajo.
  const toBody = ([x, y, z]) => [y, x, -z];
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const cross = ([x, y, z], [u, v, w]) => [y * w - z * v, z * u - x * w, x * v - y * u];
  const scale = (vector, factor) => vector.map(value => value * factor);
  const unit = vector => scale(vector, 1 / Math.hypot(...vector));

  function multiply([w, x, y, z], [v, i, j, k]) {
    return [w * v - x * i - y * j - z * k, w * i + x * v + y * k - z * j,
      w * j - x * k + y * v + z * i, w * k + x * j - y * i + z * v];
  }

  const inverse = ([w, x, y, z]) => [w, -x, -y, -z];
  const rotate = (q, vector) => multiply(multiply(q, [0, ...vector]), inverse(q)).slice(1);

  function rotation(rate, seconds) {
    const speed = Math.hypot(...rate);
    if (speed === 0) return IDENTITY;
    const halfAngle = speed * seconds / 2;
    return [Math.cos(halfAngle), ...scale(rate, Math.sin(halfAngle) / speed)];
  }

  const tilt = ([x, y, z]) => [Math.atan2(y, z), Math.atan2(-x, Math.hypot(y, z))];

  // Adaptación del estimador del monitor BMI160. La gravedad corrige solo la inclinación.
  function createAttitudeEstimator() {
    let current = null;
    let orientation = IDENTITY;
    let previousGyro;
    let gyroOnlyMs = 0;

    function reset() {
      current = null;
      orientation = IDENTITY;
      previousGyro = undefined;
      gyroOnlyMs = 0;
      return null;
    }

    function update(timeMs, acceleration, gyroDeg, saturation) {
      if (saturation & 0x38) return reset();
      const elapsed = current ? elapsedMs(timeMs, current.timeMs) : 0;
      if (current && elapsed === 0) return current;
      if (elapsed > MAX_ATTITUDE_GAP_MS) reset();

      const gyro = scale(gyroDeg, RAD);
      const norm = Math.hypot(...acceleration);
      const measuredDown = norm > 0 ? scale(acceleration, -1 / norm) : [0, 0, 0];
      const gravityError = Math.abs(norm / GRAVITY - 1);
      let weight = saturation & 0x07 ? 0 : clamp((0.20 - gravityError) / 0.12, 0, 1);
      let gyroOnly = false;

      if (!current) {
        if (weight < 0.65 || Math.hypot(...gyro) > 20 * RAD) return null;
        const [roll, pitch] = tilt(measuredDown);
        orientation = multiply(rotation([0, pitch, 0], 1), rotation([roll, 0, 0], 1));
      } else {
        const dt = elapsed / 1000;
        const averageGyro = gyro.map((value, axis) => (previousGyro[axis] + value) / 2);
        orientation = multiply(orientation, rotation(averageGyro, dt));
        const predictedDown = rotate(inverse(orientation), DOWN);
        if (dot(predictedDown, measuredDown) < Math.cos(35 * RAD)) weight = 0;
        gyroOnly = weight < 0.08;
        gyroOnlyMs = gyroOnly ? gyroOnlyMs + elapsed : 0;
        if (gyroOnlyMs >= MAX_GYRO_ONLY_MS) return reset();

        if (!gyroOnly) {
          const fraction = weight * (1 - Math.exp(-dt / GRAVITY_TAU_S));
          const corrected = unit(predictedDown.map((value, axis) =>
            value + fraction * (measuredDown[axis] - value)));
          const delta = unit([1 + dot(corrected, predictedDown), ...cross(corrected, predictedDown)]);
          orientation = multiply(orientation, delta);
        }
        orientation = unit(orientation);
      }

      previousGyro = gyro;
      const [roll, pitch] = tilt(rotate(inverse(orientation), DOWN));
      const [north, east] = rotate(orientation, [1, 0, 0]);
      current = { timeMs, rollDeg: roll / RAD, pitchDeg: pitch / RAD,
        yawDeg: Math.atan2(east, north) / RAD, gyroOnly };
      return current;
    }

    return { update, reset };
  }

  function turnRate(attitude, gyro) {
    if (!attitude) return null;
    const roll = attitude.rollDeg * RAD;
    const pitchCos = Math.cos(attitude.pitchDeg * RAD);
    if (pitchCos < 0.1) return null;
    return (gyro[1] * Math.sin(roll) + gyro[2] * Math.cos(roll)) / pitchCos;
  }

  function slipBall(acceleration, saturation) {
    // La bola sigue la gravedad aparente, opuesta a la fuerza específica que mide la IMU.
    const apparentDown = -acceleration[2];
    if (apparentDown <= 0 || (saturation & 0x05)) return null;
    return clamp(Math.atan2(-acceleration[1], apparentDown) / BALL_FULL_SCALE_RAD, -1, 1);
  }

  function verticalSpeed(samples) {
    if (samples.length < 3 || elapsedMs(samples.at(-1).ms, samples[0].ms) < VSI_MIN_SPAN_MS) return null;
    const start = samples[0];
    let timeSum = 0, altitudeSum = 0, timeSquared = 0, timeAltitude = 0;
    for (const sample of samples) {
      const time = elapsedMs(sample.ms, start.ms) / 1000;
      const altitude = sample.asl - start.asl;
      timeSum += time;
      altitudeSum += altitude;
      timeSquared += time * time;
      timeAltitude += time * altitude;
    }
    const count = samples.length;
    const slope = (count * timeAltitude - timeSum * altitudeSum) / (count * timeSquared - timeSum ** 2);
    return slope * FEET_PER_METER * 60;
  }

  function smoothReading(previous, value, elapsed, tau) {
    if (!Number.isFinite(value)) return null;
    if (previous === null) return value;
    const fraction = -Math.expm1(-elapsed / tau);
    return previous + (value - previous) * fraction;
  }

  function reading(value, error, reason = "signal") {
    return Number.isFinite(value) ? { valid: true, value, error: "" }
      : { valid: false, value: null, error, reason };
  }

  function createTelemetry() {
    const estimator = createAttitudeEstimator();
    const altitudeSamples = [];
    let barometer, lastValidAltitudeAt, imu, gps, attitude, vsi, turn, slip;

    function reset() {
      barometer = lastValidAltitudeAt = imu = gps = attitude = vsi = turn = slip = null;
      altitudeSamples.length = 0;
      estimator.reset();
    }

    function ingestBarometer(frame, receivedAt) {
      const previous = barometer?.frame;
      if (previous?.seq === frame.seq && previous.ms === frame.ms) return;
      const lastSample = altitudeSamples.at(-1);
      const elapsed = lastSample ? elapsedMs(frame.ms, lastSample.ms) : 0;
      if (lastSample && (elapsed > STALE_AFTER_MS || receivedAt - lastValidAltitudeAt > STALE_AFTER_MS)) {
        altitudeSamples.length = 0;
        vsi = null;
      }
      barometer = { frame, receivedAt };
      if (frame.asl_ok && (!altitudeSamples.length || elapsed > 0)) {
        lastValidAltitudeAt = receivedAt;
        altitudeSamples.push(frame);
        while (altitudeSamples.length > VSI_MAX_SAMPLES ||
               elapsedMs(frame.ms, altitudeSamples[0].ms) > VSI_WINDOW_MS) altitudeSamples.shift();
        vsi = smoothReading(vsi, verticalSpeed(altitudeSamples), elapsed, VSI_TAU_MS);
      }
    }

    function ingestImu(frame, receivedAt) {
      const sampledAt = receivedAt - frame.age_ms;
      const previous = imu?.frame;
      if (previous?.ok && frame.ok && previous.seq === frame.seq && previous.ms === frame.ms) {
        imu = { frame, receivedAt, sampledAt: Math.min(imu.sampledAt, sampledAt) };
        return;
      }
      const elapsed = previous ? elapsedMs(frame.ms, previous.ms) : 0;
      const stale = imu && receivedAt - imu.sampledAt > STALE_AFTER_MS;
      if (stale) estimator.reset();
      if (stale || elapsed > MAX_ATTITUDE_GAP_MS) turn = slip = null;
      imu = { frame, receivedAt, sampledAt };
      if (!frame.ok) {
        attitude = estimator.reset();
        turn = slip = null;
        return;
      }
      const acceleration = scale(toBody(frame.a_mm_s2), 0.001);
      const gyro = scale(toBody(frame.g_mdps), 0.001);
      attitude = estimator.update(frame.ms, acceleration, gyro, frame.sat);
      turn = smoothReading(turn, turnRate(attitude, gyro), elapsed, TURN_TAU_MS);
      slip = smoothReading(slip, slipBall(acceleration, frame.sat), elapsed, SLIP_TAU_MS);
    }

    function ingest(frame, nowMs) {
      if (frame.kind === "bmp388") ingestBarometer(frame, nowMs);
      if (frame.kind === "bmi160") ingestImu(frame, nowMs);
      if (frame.kind === "gps") {
        const repeated = gps?.frame.seq === frame.seq && gps.frame.ms === frame.ms;
        let sampledAt = frame.ageMs === null ? null : nowMs - frame.ageMs;
        if (repeated && gps.sampledAt !== null && sampledAt !== null) sampledAt = Math.min(gps.sampledAt, sampledAt);
        gps = { frame, receivedAt: nowMs, sampledAt };
      }
    }

    function readGps(nowMs) {
      if (!gps || nowMs - gps.receivedAt >= GPS_STALE_AFTER_MS) return null;
      if (gps.sampledAt !== null && nowMs - gps.sampledAt >= GPS_STALE_AFTER_MS) {
        return { ...gps.frame, ageMs: null, protocol: null, fix: null };
      }
      return gps.frame;
    }

    function read(nowMs, altitudeMode = "asl") {
      const bmp388 = barometer && nowMs - barometer.receivedAt <= STALE_AFTER_MS ? barometer.frame : null;
      const bmi160 = imu && nowMs - (imu.frame.ok ? imu.sampledAt : imu.receivedAt) <= STALE_AFTER_MS ? imu.frame : null;
      const currentGps = readGps(nowMs);
      const groundSpeedMps = currentGps?.fix?.speedMps;
      const currentAttitude = bmi160?.ok ? attitude : null;
      const usableHeading = currentAttitude && Math.cos(currentAttitude.pitchDeg * RAD) >= 0.1;
      const heightKey = altitudeMode === "rel" ? "rel" : "asl";
      const altitude = bmp388?.[`${heightKey}_ok`] ? bmp388[heightKey] * FEET_PER_METER : null;
      const verticalSpeedFpm = bmp388?.asl_ok ? vsi : null;
      const bmiNotice = bmi160?.ok ? "Esperando referencia de actitud" : "Sin dato vigente del BMI160";
      const altitudeNotice = bmp388 && heightKey === "rel" && bmp388.asl_ok
        ? "Esperando cero relativo" : "Sin dato vigente del BMP388";

      return {
        source: "usb",
        fields: {
          airspeed: reading(null, "Sensor de velocidad de aire pendiente", "unavailable"),
          groundSpeed: reading(groundSpeedMps == null ? null : groundSpeedMps * KNOTS_PER_MPS, "Sin velocidad GNSS vigente"),
          pitch: reading(currentAttitude?.pitchDeg, bmiNotice),
          roll: reading(currentAttitude?.rollDeg, bmiNotice),
          altitude: reading(altitude, altitudeNotice),
          heading: reading(usableHeading ? (currentAttitude.yawDeg + 360) % 360 : null,
            currentAttitude ? "Guiñada indefinida cerca de la vertical" : bmiNotice),
          turnRate: reading(bmi160?.ok ? turn : null, "Sin indicación de viraje vigente"),
          verticalSpeed: reading(verticalSpeedFpm, bmp388?.asl_ok ? "Calculando velocidad vertical" : "Sin dato vigente del BMP388"),
          slip: reading(bmi160?.ok ? slip : null, "Sin indicación de bola vigente")
        },
        bmp388,
        bmi160,
        gps: currentGps,
        attitude: currentAttitude,
        verticalSpeedFpm
      };
    }

    reset();
    return { ingest, read, reset };
  }

  return { createDecoder, createTelemetry };
})();
