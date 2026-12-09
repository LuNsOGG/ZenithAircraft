"use strict";

window.SixPackUsbTelemetry = (() => {
  const UINT32_MAX = 0xffffffff;
  const MAX_LINE_LENGTH = 511;
  const STALE_AFTER_MS = 500;
  const GPS_STALE_AFTER_MS = 2500;
  const MAG_FRESH_MS = 250;
  const MAG_REFERENCE_HOLD_MS = 450;
  const MAG_IMU_MAX_SKEW_MS = 75;
  const MAG_CORRECTION_TAU_MS = 2500;
  const MAG_MAX_CORRECTION_INTERVAL_MS = 150;
  const MAG_MAX_CORRECTION_DEG_S = 12;
  const MAG_REQUIRED_SAMPLES = 3;
  const MAG_ACQUIRE_SPREAD_DEG = 12;
  const MAG_LARGE_INNOVATION_DEG = 30;
  const MAG_FIELD_TOLERANCE = 0.35;
  // BZ-251 con cerámica arriba. Ejes del avión (proa provisional, derecha, abajo) desde el QMC5883.
  const MAG_BODY_AXES = [1, 2, 3];
  const magneticCalibration = window.SixPackMagneticCalibration;
  const USB_RETAINED_MS = 225;
  const CSV_SAMPLE_FRESH_MS = 100;
  const CSV_RETAINED_MS = 150;
  const CSV_HOLD_MS = 250;
  const GPS_HOLD_MS = 500;
  const GPS_MISSING_RETAINED_MS = 350;
  const ALTITUDE_TAU_MS = 180;
  const ATTITUDE_TAU_MS = 90;
  const GROUND_SPEED_TAU_MS = 220;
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
  const wrapHeading = value => ((value % 360) + 360) % 360;
  const headingDelta = (target, current) => wrapHeading(target - current + 180) - 180;
  const magneticBearing = (forward, right) => wrapHeading(-Math.atan2(right, forward) / RAD);
  const hasMagneticCalibration = model => magneticCalibration?.model === model;

  function magneticBodyField(axesLsb, model) {
    const calibrated = hasMagneticCalibration(model);
    const centered = calibrated ? axesLsb.map((value, i) => value - magneticCalibration.offsetLsb[i]) : axesLsb;
    const field = calibrated ? magneticCalibration.inverseSoftIron.map(row => dot(row, centered)) : centered;
    const body = MAG_BODY_AXES.map(axis => Math.sign(axis) * field[Math.abs(axis) - 1]);
    if (!calibrated) return body;
    const angle = magneticCalibration.bodyYawRotationDeg * RAD;
    const [forward, right, down] = body;
    const cos = Math.cos(angle), sin = Math.sin(angle);
    return [cos * forward - sin * right, sin * forward + cos * right, down];
  }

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

  function decodeGps(data, includeDiagnostics = true) {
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
      diagnostics: includeDiagnostics ? {
        baud: integer("baud", 1, 1_000_000),
        receivedBytes: integer("rx"),
        uartErrors: integer("uart_err"),
        lostBytes: integer("rx_lost"),
        badPackets: integer("bad"),
        usbDrops: integer("drops")
      } : null
    };
  }

  function decodeMag(data, includeDiagnostics = true) {
    const { seq, ms, age_ms: ageMs, ok, model, err, errors, drops, b_lsb: axesLsb } = data;
    const heading = data.heading_cdeg ?? null;
    if (data.mag !== 1 || !uint(seq) || !uint(ms) ||
        (includeDiagnostics && (!uint(errors) || !uint(drops))) ||
        !uint(ok, 1) || !uint(model, 2) || !uint(err, 4) ||
        (heading !== null && !uint(heading, 35999))) {
      throw new Error("Trama magnética inválida");
    }
    if (ok ? (!model || err !== 0 || !uint(ageMs, MAG_FRESH_MS - 1) ||
              !Array.isArray(axesLsb) || axesLsb.length !== 3 ||
              !axesLsb.every(axis => Number.isInteger(axis) && axis >= -32768 && axis <= 32767) ||
              (heading !== null && axesLsb[0] === 0 && axesLsb[1] === 0)) :
             (ageMs !== -1 || axesLsb !== null || heading !== null)) {
      throw new Error("Validez magnética incoherente");
    }
    const [forward, right] = ok ? magneticBodyField(axesLsb, model) : [0, 0];
    return { kind: "mag", seq, ms, ageMs: ok ? ageMs : null, model, err, errors, drops, axesLsb,
      headingDeg: heading === null ? null : heading / 100,
      planarHeadingDeg: forward === 0 && right === 0 ? null : magneticBearing(forward, right) };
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
          if (Object.hasOwn(data, "mag")) return decodeMag(data);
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
        yawDeg: Math.atan2(east, north) / RAD, gyroOnly, orientation };
      return current;
    }

    function save() { return { current, orientation, previousGyro, gyroOnlyMs }; }
    function restore(state) { ({ current, orientation, previousGyro, gyroOnlyMs } = state); }

    return { update, reset, save, restore };
  }

  function createMagneticHeading() {
    let attitudes, reference, candidate, lastObservedMs;

    function reset() {
      attitudes = [];
      reference = candidate = lastObservedMs = null;
    }

    function rememberAttitude(attitude) {
      if (attitudes.at(-1)?.timeMs === attitude.timeMs) return;
      attitudes.push(attitude);
      const historyMs = MAG_FRESH_MS + MAG_IMU_MAX_SKEW_MS;
      while (elapsedMs(attitude.timeMs, attitudes[0].timeMs) > historyMs) attitudes.shift();
    }

    function closestAttitude(timeMs) {
      let closest = null;
      let leastSkew = MAG_IMU_MAX_SKEW_MS + 1;
      for (const attitude of attitudes) {
        const skew = Math.abs((timeMs - attitude.timeMs) | 0);
        if (skew < leastSkew) {
          closest = attitude;
          leastSkew = skew;
        }
      }
      return closest;
    }

    function confirm(offset, timeMs) {
      if (!candidate || elapsedMs(timeMs, candidate.timeMs) >= MAG_FRESH_MS ||
          Math.abs(headingDelta(offset, candidate.offset)) > MAG_ACQUIRE_SPREAD_DEG) {
        candidate = { offset, timeMs, count: 1 };
      } else {
        const count = Math.min(candidate.count + 1, MAG_REQUIRED_SAMPLES);
        offset = wrapHeading(candidate.offset + headingDelta(offset, candidate.offset) / count);
        candidate = { offset, timeMs, count };
      }
      return candidate.count >= MAG_REQUIRED_SAMPLES;
    }

    function correct(frame, sampledAt) {
      if (!frame.axesLsb || (lastObservedMs !== null && ((frame.ms - lastObservedMs) | 0) <= 0)) return false;
      lastObservedMs = frame.ms;
      const attitude = closestAttitude(frame.ms);
      if (!attitude || attitude.gyroOnly) return false;

      const bodyField = magneticBodyField(frame.axesLsb, frame.model);
      const strength = Math.hypot(...bodyField);
      // La orientación del BMI160 lleva el campo al plano nivelado de su referencia relativa.
      const [north, east] = rotate(attitude.orientation, bodyField);
      if (!strength || Math.hypot(north, east) < strength * 0.1 ||
          (reference && Math.abs(strength / reference.strength - 1) > MAG_FIELD_TOLERANCE)) {
        candidate = null;
        return false;
      }

      // El norte magnético medido en el marco relativo fija el desplazamiento de la guiñada.
      const offset = magneticBearing(north, east);
      const innovation = reference ? headingDelta(offset, reference.offset) : 0;
      if (!reference || Math.abs(innovation) > MAG_LARGE_INNOVATION_DEG) {
        if (!confirm(offset, frame.ms)) return false;
      } else {
        candidate = null;
      }

      if (!reference) {
        reference = { offset: candidate.offset, timeMs: frame.ms, sampledAt, strength,
          calibrated: hasMagneticCalibration(frame.model) };
        candidate = null;
      } else {
        const dt = Math.min(elapsedMs(frame.ms, reference.timeMs), MAG_MAX_CORRECTION_INTERVAL_MS);
        const gain = -Math.expm1(-dt / MAG_CORRECTION_TAU_MS);
        const maxStep = MAG_MAX_CORRECTION_DEG_S * dt / 1000;
        const correction = clamp(innovation * gain, -maxStep, maxStep);
        reference = { ...reference, offset: wrapHeading(reference.offset + correction), timeMs: frame.ms, sampledAt };
      }
      return true;
    }

    function referenceAt(nowMs) {
      if (!reference) return "relative";
      return nowMs - reference.sampledAt < MAG_REFERENCE_HOLD_MS ? "magnetic" : "gyro";
    }

    function save() { return { attitudes: attitudes.slice(), reference, candidate, lastObservedMs }; }

    function restore(state) {
      if (!state) { reset(); return; }
      ({ reference, candidate, lastObservedMs } = state);
      attitudes = state.attitudes.slice();
    }

    reset();
    return { rememberAttitude, correct, referenceAt, reset, save, restore,
      get offset() { return reference?.offset ?? null; },
      get calibrated() { return reference?.calibrated ?? false; } };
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

  function createTelemetry(source = "usb", onIndication, { magnetic = source === "usb" } = {}) {
    const estimator = createAttitudeEstimator();
    const recorded = source === "csv";
    const magneticHeading = magnetic ? createMagneticHeading() : null;
    const isFresh = age => recorded ? age < CSV_SAMPLE_FRESH_MS : age <= STALE_AFTER_MS;
    const retainedMs = recorded ? CSV_RETAINED_MS : USB_RETAINED_MS;
    const holdMs = recorded ? CSV_HOLD_MS : STALE_AFTER_MS;
    const maxVsiSamples = recorded ? 512 : VSI_MAX_SAMPLES;
    let altitudeSamples, indications;
    let barometer, lastValidAltitudeAt, imu, lastImuSample, gps, magnetometer, attitude, vsi, turn, slip;

    function reset() {
      barometer = lastValidAltitudeAt = imu = lastImuSample = gps = magnetometer = attitude = vsi = turn = slip = null;
      altitudeSamples = [];
      indications = {};
      estimator.reset();
      magneticHeading?.reset();
    }

    function save() {
      return { altitudeSamples: altitudeSamples.slice(), indications: { ...indications }, estimator: estimator.save(),
        magneticHeading: magneticHeading?.save(),
        barometer, lastValidAltitudeAt, imu, lastImuSample, gps, magnetometer, attitude, vsi, turn, slip };
    }

    function restore(state) {
      ({ barometer, lastValidAltitudeAt, imu, lastImuSample, gps, magnetometer, attitude, vsi, turn, slip } = state);
      altitudeSamples = state.altitudeSamples.slice();
      indications = { ...state.indications };
      estimator.restore(state.estimator);
      magneticHeading?.restore(state.magneticHeading);
    }

    // Cada indicación conserva su propia edad. La retención nunca alimenta los estimadores.
    function clearIndication(key, timeMs) {
      if (indications[key]) onIndication?.(key, timeMs, 0, null);
      indications[key] = null;
    }

    function remember(key, value, sample, tau = 0, circular = false) {
      const { receivedAt, sampledAt, frame } = sample;
      const sampleMs = frame.ms;
      if (!Number.isFinite(value)) {
        clearIndication(key, receivedAt);
        return;
      }
      const previous = indications[key];
      if (previous && tau && sampledAt - previous.sampledAt <= holdMs) {
        const elapsed = elapsedMs(sampleMs, previous.sampleMs);
        if (elapsed <= holdMs) {
          const target = circular ? previous.value + ((value - previous.value + 540) % 360) - 180 : value;
          value = smoothReading(previous.value, target, elapsed, tau);
          if (circular) value = ((value + 540) % 360) - 180;
        }
      }
      indications[key] = { value, sampledAt, sampleMs };
      onIndication?.(key, receivedAt, sampleMs, value);
    }

    function ingestBarometer(frame, receivedAt) {
      const previous = barometer?.frame;
      const referenceChanged = previous && (frame.referenceRevision ?? frame.zero) !== (previous.referenceRevision ?? previous.zero);
      if (previous?.seq === frame.seq && previous.ms === frame.ms &&
          previous.asl_ok === frame.asl_ok && previous.rel_ok === frame.rel_ok && !referenceChanged) return;
      if (referenceChanged) clearIndication("rel", receivedAt);
      const lastSample = altitudeSamples.at(-1);
      const elapsed = lastSample ? elapsedMs(frame.ms, lastSample.ms) : 0;
      if (lastSample && (elapsed > STALE_AFTER_MS || receivedAt - lastValidAltitudeAt > STALE_AFTER_MS)) {
        altitudeSamples.length = 0;
        vsi = null;
        clearIndication("vsi", receivedAt);
      }
      const sampledAt = receivedAt - (frame.age_ms ?? 0);
      barometer = { frame, sampledAt, receivedAt };
      if (frame.rel_ok) remember("rel", frame.rel * FEET_PER_METER, barometer, ALTITUDE_TAU_MS);
      if (frame.asl_ok && (!altitudeSamples.length || elapsed > 0)) {
        remember("asl", frame.asl * FEET_PER_METER, barometer, ALTITUDE_TAU_MS);
        lastValidAltitudeAt = receivedAt;
        altitudeSamples.push(frame);
        while (altitudeSamples.length > maxVsiSamples ||
               elapsedMs(frame.ms, altitudeSamples[0].ms) > VSI_WINDOW_MS) altitudeSamples.shift();
        vsi = smoothReading(vsi, verticalSpeed(altitudeSamples), elapsed, VSI_TAU_MS);
        if (Number.isFinite(vsi)) remember("vsi", vsi, barometer);
      }
    }

    function ingestImu(frame, receivedAt) {
      const sampledAt = receivedAt - frame.age_ms;
      const previous = lastImuSample?.frame;
      if (frame.ok && previous?.seq === frame.seq && previous.ms === frame.ms) {
        imu = { frame, receivedAt, sampledAt: Math.min(lastImuSample.sampledAt, sampledAt) };
        lastImuSample = imu;
        return;
      }
      imu = { frame, receivedAt, sampledAt };
      if (!frame.ok) return;
      const elapsed = previous ? elapsedMs(frame.ms, previous.ms) : 0;
      if (elapsed > MAX_ATTITUDE_GAP_MS || receivedAt - (lastImuSample?.sampledAt ?? receivedAt) > holdMs) {
        estimator.reset();
        magneticHeading?.reset();
        turn = slip = null;
        for (const key of ["pitch", "roll", "heading", "turn", "slip"]) clearIndication(key, receivedAt);
      }
      lastImuSample = imu;
      const acceleration = scale(toBody(frame.a_mm_s2), 0.001);
      const gyro = scale(toBody(frame.g_mdps), 0.001);
      attitude = estimator.update(frame.ms, acceleration, gyro, frame.sat);
      if (attitude) magneticHeading?.rememberAttitude(attitude);
      else magneticHeading?.reset();
      turn = smoothReading(turn, turnRate(attitude, gyro), elapsed, TURN_TAU_MS);
      slip = smoothReading(slip, slipBall(acceleration, frame.sat), elapsed, SLIP_TAU_MS);
      remember("pitch", attitude?.pitchDeg, imu, ATTITUDE_TAU_MS);
      remember("roll", attitude?.rollDeg, imu, ATTITUDE_TAU_MS, true);
      rememberHeading(imu);
      remember("turn", turn, imu);
      remember("slip", slip, imu);
    }

    function rememberHeading(sample) {
      const heading = attitude && Math.cos(attitude.pitchDeg * RAD) >= 0.1
        ? wrapHeading(attitude.yawDeg + (magneticHeading?.offset ?? 0)) : null;
      remember("heading", heading, sample);
    }

    function ingestMagnetometer(frame, receivedAt) {
      const repeated = magnetometer?.frame.seq === frame.seq && magnetometer.frame.ms === frame.ms;
      let sampledAt = frame.ageMs === null ? null : receivedAt - frame.ageMs;
      if (repeated && sampledAt !== null) sampledAt = Math.min(magnetometer.sampledAt ?? sampledAt, sampledAt);
      magnetometer = { frame, receivedAt, sampledAt };
      if (!magneticHeading || repeated || sampledAt === null || !imu?.frame.ok ||
          receivedAt - imu.sampledAt > MAX_ATTITUDE_GAP_MS) return;

      const acquiring = magneticHeading.offset === null;
      if (magneticHeading.correct(frame, sampledAt)) {
        if (acquiring) clearIndication("heading", receivedAt);
        rememberHeading({ ...imu, receivedAt });
      }
    }

    function ingest(frame, nowMs) {
      if (frame.kind === "bmp388") ingestBarometer(frame, nowMs);
      if (frame.kind === "bmi160") ingestImu(frame, nowMs);
      if (frame.kind === "mag") ingestMagnetometer(frame, nowMs);
      if (frame.kind === "gps") {
        const repeated = gps?.frame.seq === frame.seq && gps.frame.ms === frame.ms;
        let sampledAt = frame.ageMs === null ? null : nowMs - frame.ageMs;
        if (repeated && gps.sampledAt !== null && sampledAt !== null) sampledAt = Math.min(gps.sampledAt, sampledAt);
        gps = { frame, receivedAt: nowMs, sampledAt };
        if (!repeated && frame.fix?.speedMps != null) {
          remember("groundSpeed", frame.fix.speedMps * KNOTS_PER_MPS, gps, GROUND_SPEED_TAU_MS);
        }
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
      const bmpAge = barometer ? nowMs - barometer.sampledAt : Infinity;
      const imuAge = imu ? nowMs - (imu.frame.ok ? imu.sampledAt : imu.receivedAt) : Infinity;
      const bmp388 = isFresh(bmpAge) ? barometer.frame : null;
      const bmi160 = isFresh(imuAge) ? imu.frame : null;
      const currentGps = readGps(nowMs);
      const currentMag = magnetometer && nowMs - magnetometer.receivedAt < STALE_AFTER_MS &&
        (magnetometer.sampledAt === null || nowMs - magnetometer.sampledAt < MAG_FRESH_MS) ? magnetometer.frame : null;
      const gpsHasSpeed = currentGps?.fix?.speedMps != null;
      const currentAttitude = bmi160?.ok ? attitude : null;
      const heightKey = altitudeMode === "rel" ? "rel" : "asl";
      const verticalSpeedFpm = bmp388?.asl_ok ? vsi : null;
      const bmiNotice = bmi160?.ok ? "Esperando referencia de actitud" : "Sin dato vigente del BMI160";
      const altitudeNotice = bmp388 && heightKey === "rel" && bmp388.asl_ok
        ? "Esperando cero relativo" : "Sin dato vigente del BMP388";

      function indication(key, error, maxAge = holdMs, markAfter = retainedMs) {
        const sample = indications[key];
        if (!sample || nowMs - sample.sampledAt > maxAge) return reading(null, error);
        const field = reading(sample.value, error);
        if (nowMs - sample.sampledAt >= markAfter) field.retained = true;
        return field;
      }

      const heading = indication("heading", currentAttitude ? "Guiñada indefinida cerca de la vertical" : bmiNotice);
      if (heading.valid && magneticHeading) {
        heading.reference = magneticHeading.referenceAt(nowMs);
        heading.calibrated = magneticHeading.calibrated;
      }
      return {
        source,
        fields: {
          airspeed: reading(null, "Sensor de velocidad de aire pendiente", "unavailable"),
          groundSpeed: indication("groundSpeed", "Sin velocidad GNSS vigente",
            gpsHasSpeed ? GPS_STALE_AFTER_MS : GPS_HOLD_MS, gpsHasSpeed ? GPS_HOLD_MS : GPS_MISSING_RETAINED_MS),
          pitch: indication("pitch", bmiNotice),
          roll: indication("roll", bmiNotice),
          altitude: indication(heightKey, altitudeNotice),
          heading,
          turnRate: indication("turn", "Sin indicación de viraje vigente"),
          verticalSpeed: indication("vsi", bmp388?.asl_ok ? "Calculando velocidad vertical" : "Sin dato vigente del BMP388"),
          slip: indication("slip", "Sin indicación de bola vigente")
        },
        bmp388,
        bmi160,
        gps: currentGps,
        magnetometer: currentMag,
        attitude: currentAttitude,
        verticalSpeedFpm
      };
    }

    reset();
    return { ingest, read, reset, save, restore };
  }

  return { createDecoder, createTelemetry, decodeRecordedGps: data => decodeGps(data, false),
    decodeRecordedMag: data => decodeMag(data, false) };
})();
