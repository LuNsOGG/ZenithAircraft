"use strict";

window.SixPackCsvReplay = (() => {
  const headerV5 = "format_version,time_us,sequence,bmp_sequence,bmp_age_us,pressure_pa,temperature_c," +
    "bmp_valid,relative_altitude_m,estimated_altitude_m,relative_valid,estimated_valid," +
    "reference_revision,reference_time_us,reference_pa,imu_sequence,imu_age_us,imu_valid," +
    "imu_ax_mm_s2,imu_ay_mm_s2,imu_az_mm_s2,imu_gx_mdeg_s,imu_gy_mdeg_s,imu_gz_mdeg_s," +
    "imu_saturated_axes,sd_rows_dropped,schedule_rows_missed,bmp_events_overrun,bmi_errors," +
    "gps_sequence,gps_age_ms,gps_protocol,gps_valid,gps_lat_e7,gps_lon_e7,gps_alt_msl_mm," +
    "gps_speed_mm_s,gps_cog_e5,gps_sv,gps_hdop_centi,gps_utc_ms";
  const magAxes = ["mag_bx_lsb", "mag_by_lsb", "mag_bz_lsb"];
  const headerV6 = headerV5 + ",imu_time_ms,mag_sequence,mag_time_ms,mag_age_ms,mag_valid,mag_model,mag_error," +
    magAxes.join(",");
  const versions = new Map([[headerV5, 5], [headerV6, 6]]);
  const gpsFieldsByBit = [["lat_e7", "lon_e7"], ["alt_msl_mm"], ["speed_mm_s"], ["cog_e5"], ["sv"], ["hdop_centi"], ["utc_ms"]];
  const CHECKPOINT_INTERVAL_MS = 5000;
  const LOG_PERIOD_MS = 5;
  const IMPORT_BATCH_ROWS = 512;

  function* prepare(text) {
    const lines = text.split(/\r?\n/);
    const header = lines[0].replace(/^\uFEFF/, "");
    const version = versions.get(header);
    if (!version) throw new Error("Selecciona un CSV v5 o v6 de ZenithAircraft.");
    const rowVersion = String(version);
    const magnetic = version === 6;
    const columns = header.split(",");
    const byName = Object.fromEntries(columns.map((name, index) => [name, index]));
    const incompleteTail = lines.length > 1 && lines.at(-1) !== "";
    if (lines.length > 1) lines.pop();
    const rows = [];
    const timeline = window.SixPackIndicationTimeline.create("csv");
    const telemetry = window.SixPackUsbTelemetry.createTelemetry("csv", timeline.append, { magnetic });
    const checkpoints = [{ timeMs: -1, next: 0, state: telemetry.save() }];
    let checkpointAt = 0;
    let firstUs, lastUs = -1, lastSequence, lastBaro, lastImu, lastGps, lastMag;
    let slots = 0;
    let quality;

    for (let i = 1; i < lines.length; i += 1) {
      if (i % IMPORT_BATCH_ROWS === 0) yield;
      const cells = lines[i].split(",");
      if (cells.length !== columns.length || cells[0] !== rowVersion) throw new Error(`Formato inválido en la línea ${i + 1}.`);
      function number(name) {
        const cell = cells[byName[name]];
        const value = Number(cell);
        if (cell.trim() === "" || !Number.isFinite(value)) throw new Error(`Campo ${name} inválido.`);
        return value;
      }
      function integer(name, min = 0, max = 0xffffffff) {
        const value = number(name);
        if (!Number.isSafeInteger(value) || value < min || value > max) throw new Error(`Campo ${name} fuera de rango.`);
        return value;
      }
      try {
        const timeUs = integer("time_us", 0, Number.MAX_SAFE_INTEGER);
        if (timeUs <= lastUs) throw new Error("El tiempo de las filas debe aumentar.");
        firstUs ??= timeUs;
        lastUs = timeUs;
        const timeMs = (timeUs - firstUs) / 1000;
        const sequence = integer("sequence");
        const slotsSinceLast = lastSequence == null ? 1 : (sequence - lastSequence) >>> 0;
        if (!slotsSinceLast || slotsSinceLast > 0x7fffffff) throw new Error("La secuencia de las filas debe avanzar.");
        lastSequence = sequence;
        slots += slotsSinceLast;
        quality = { slots, dropped: integer("sd_rows_dropped"), missed: integer("schedule_rows_missed"),
          bmpOverruns: integer("bmp_events_overrun"), bmiErrors: integer("bmi_errors") };
        const frames = [];
        const sampleMs = ageUs => Math.floor((timeUs - Math.max(ageUs, 0)) / 1000) >>> 0;

        const bmpSeq = integer("bmp_sequence");
        const bmpAge = integer("bmp_age_us", -1, 99_999);
        const aslOk = integer("estimated_valid", 0, 1);
        const relOk = integer("relative_valid", 0, 1);
        const referenceRevision = integer("reference_revision");
        if (bmpAge < 0 && (aslOk || relOk)) throw new Error("La altura válida no tiene una muestra vigente.");
        if (lastBaro?.seq !== bmpSeq || lastBaro.asl_ok !== aslOk || lastBaro.rel_ok !== relOk ||
            lastBaro.referenceRevision !== referenceRevision) {
          lastBaro = {
            kind: "bmp388", seq: bmpSeq, ms: sampleMs(bmpAge), age_ms: Math.max(0, bmpAge) / 1000,
            asl_ok: aslOk, rel_ok: relOk, referenceRevision,
            asl: aslOk ? number("estimated_altitude_m") : null,
            rel: relOk ? number("relative_altitude_m") : null
          };
          frames.push(lastBaro);
        }

        const imuSeq = integer("imu_sequence");
        const imuAge = integer("imu_age_us", -1, 99_999);
        const imuOk = integer("imu_valid", 0, 1);
        const imuMs = magnetic ? integer("imu_time_ms") : sampleMs(imuAge);
        if (imuOk && imuAge < 0) throw new Error("La IMU válida no tiene una muestra vigente.");
        if (lastImu?.seq !== imuSeq || lastImu.ok !== imuOk || (magnetic && lastImu.ms !== imuMs)) {
          lastImu = {
            kind: "bmi160", seq: imuSeq, ms: imuMs, age_ms: Math.max(0, imuAge) / 1000,
            ok: imuOk, sat: imuOk ? integer("imu_saturated_axes", 0, 63) : 0,
            a_mm_s2: imuOk ? ["x", "y", "z"].map(axis => integer(`imu_a${axis}_mm_s2`, -39_227, 39_227)) : null,
            g_mdps: imuOk ? ["x", "y", "z"].map(axis => integer(`imu_g${axis}_mdeg_s`, -500_000, 500_000)) : null
          };
          frames.push(lastImu);
        }

        if (magnetic) {
          const seq = integer("mag_sequence");
          const ms = integer("mag_time_ms");
          const ageMs = integer("mag_age_ms", -1, 249);
          const ok = integer("mag_valid", 0, 1);
          const model = integer("mag_model", 0, 2);
          const err = integer("mag_error", 0, 4);
          if (Boolean(ok) !== (ageMs >= 0) || (!ok && magAxes.some(name => cells[byName[name]] !== ""))) {
            throw new Error("Validez magnética incoherente.");
          }
          if (lastMag?.seq !== seq || lastMag.ms !== ms || lastMag.ok !== ok || lastMag.model !== model || lastMag.err !== err) {
            const bLsb = ok ? magAxes.map(name => integer(name, -32768, 32767)) : null;
            frames.push(window.SixPackUsbTelemetry.decodeRecordedMag({
              mag: 1, seq, ms, age_ms: ageMs, ok, model, err, b_lsb: bLsb
            }));
            lastMag = { seq, ms, ok, model, err };
          }
        }

        const seq = integer("gps_sequence");
        const proto = integer("gps_protocol", 0, 2);
        const age = integer("gps_age_ms", -1, 2499);
        const valid = integer("gps_valid", 0, 127);
        if ((proto === 0) !== (age === -1) || (proto === 0 && valid)) throw new Error("Vigencia del GPS incoherente.");
        if (lastGps?.seq !== seq || lastGps.proto !== proto || lastGps.valid !== valid) {
          const gpsData = { gps: 1, seq, proto, valid, age_ms: age, ms: sampleMs(age * 1000) };
          for (const [bit, names] of gpsFieldsByBit.entries()) {
            if (valid & (1 << bit)) for (const name of names) gpsData[name] = number(`gps_${name}`);
          }
          frames.push(window.SixPackUsbTelemetry.decodeRecordedGps(gpsData));
          lastGps = { seq, proto, valid };
        }
        rows.push({ timeMs, frames, skippedBefore: slotsSinceLast - 1 });
        for (const frame of frames) telemetry.ingest(frame, timeMs);
        if (timeMs >= checkpointAt) {
          checkpoints.push({ timeMs, next: rows.length, state: telemetry.save() });
          checkpointAt = timeMs + CHECKPOINT_INTERVAL_MS;
        }
      } catch (error) {
        throw new Error(`Línea ${i + 1}: ${error.message}`);
      }
    }
    if (!rows.length) throw new Error("El CSV no contiene filas completas.");
    return { version, rows, checkpoints, timeline, incompleteTail, quality };
  }

  function createPlayback({ version, rows, checkpoints, timeline, incompleteTail, quality }, clock) {
    const duration = rows.at(-1).timeMs / 1000;
    const playback = window.SixPackPlayback.create(duration || 0.001, clock);
    const telemetry = window.SixPackUsbTelemetry.createTelemetry("csv", undefined, { magnetic: version === 6 });
    let lastMs = -1;
    let next = 0;

    function findCheckpoint(elapsedMs) {
      let first = 0, end = checkpoints.length;
      while (first + 1 < end) {
        const middle = Math.floor((first + end) / 2);
        if (checkpoints[middle].timeMs <= elapsedMs) first = middle;
        else end = middle;
      }
      return checkpoints[first];
    }

    function read(altitudeMode) {
      const state = duration ? playback.read() : { state: "finished", elapsed: 0, duration: 0 };
      const elapsedMs = state.elapsed * 1000;
      const checkpoint = findCheckpoint(elapsedMs + 1e-7);
      if (elapsedMs < lastMs || checkpoint.next > next) {
        next = checkpoint.next;
        telemetry.restore(checkpoint.state);
      }
      while (next < rows.length && rows[next].timeMs <= elapsedMs + 1e-7) {
        const { timeMs, frames } = rows[next++];
        for (const frame of frames) telemetry.ingest(frame, timeMs);
      }
      lastMs = elapsedMs;
      const upcoming = rows[next];
      const previous = rows[next - 1];
      const gap = upcoming?.skippedBefore && previous && elapsedMs - previous.timeMs >= LOG_PERIOD_MS
        ? { slots: upcoming.skippedBefore, durationMs: upcoming.timeMs - previous.timeMs } : null;
      const snapshot = timeline.project(telemetry.read(elapsedMs, altitudeMode), altitudeMode, elapsedMs);
      return { ...state, gap, snapshot };
    }

    return {
      version, rowCount: rows.length, incompleteTail, quality, read,
      play: playback.play, pause: playback.pause, seek: playback.seek
    };
  }

  function create(text, clock) {
    const work = prepare(text);
    let step = work.next();
    while (!step.done) step = work.next();
    return createPlayback(step.value, clock);
  }

  async function createAsync(text, clock, yieldToUi) {
    const work = prepare(text);
    let step = work.next();
    while (!step.done) {
      await yieldToUi();
      step = work.next();
    }
    return createPlayback(step.value, clock);
  }

  return { create, createAsync };
})();
