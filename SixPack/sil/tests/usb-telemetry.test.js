"use strict";

const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { resolve } = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

const context = { window: {} };
vm.runInNewContext(readFileSync(resolve(__dirname, "../src/usb-telemetry.js"), "utf8"), context);
const { createDecoder, createTelemetry } = context.window.SixPackUsbTelemetry;

const barometer = changes => ({ v: 1, seq: 5, ms: 1000, p: 84000, t: 26.1, rel: -2, asl: 1550,
  rel_ok: 1, asl_ok: 1, state: 3, elapsed: 3000, ref: 84000, n: 590, std: 6.6, hz: 196,
  drops: 0, err: 0, overruns: 0, zero: 0, ...changes });
const imu = changes => ({ imu: 1, seq: 15, ms: 1000, age_ms: 5, ok: 1, sat: 0, addr: 0x69,
  id: 0xd1, state: 2, err: 0, errors: 0, drops: 0, a_mm_s2: [0, 0, 9807], g_mdps: [0, 0, 0], ...changes });
const gps = changes => ({ gps: 1, seq: 8, ms: 1000, age_ms: 20, proto: 2, valid: 127,
  lat_e7: 195000000, lon_e7: -992500000, alt_msl_mm: -12345, speed_mm_s: 5144, cog_e5: 8810000,
  sv: 9, hdop_centi: 82, utc_ms: 55800250, baud: 230400, rx: 1200, uart_err: 0, rx_lost: 0, bad: 1,
  drops: 0, ...changes });
const mag = changes => ({ mag: 1, seq: 3, ms: 1000, age_ms: 8, ok: 1, model: 1, err: 0,
  errors: 0, drops: 0, b_lsb: [1200, 0, 700], ...changes });
const invalidImu = changes => imu({ ok: 0, age_ms: 0, sat: 0, a_mm_s2: null, g_mdps: null, ...changes });
const invalidBarometer = changes => barometer({ rel_ok: 0, asl_ok: 0, p: 0, t: 0, ...changes });
const line = frame => JSON.stringify(frame);

function setup() {
  const decoder = createDecoder();
  const telemetry = createTelemetry();
  return { telemetry, ingest: (frame, nowMs) => {
    const decoded = decoder.decodeLine(line(frame));
    assert.ok(decoded, "test frame must match the wire schema");
    telemetry.ingest(decoded, nowMs);
  } };
}

function near(actual, expected, tolerance = 0.001) {
  assert.equal(typeof actual, "number");
  assert.ok(Math.abs(actual - expected) <= tolerance, `${actual} ≈ ${expected}`);
}

const angularDifference = (a, b) => ((a - b + 540) % 360) - 180;

function levelMag(heading, changes) {
  const angle = heading * Math.PI / 180;
  return mag({ b_lsb: [Math.round(1200 * Math.cos(angle)), Math.round(-1200 * Math.sin(angle)), 700], ...changes });
}

test("decodes fragmented mixed BMP388, BMI160, GPS and SD traffic", () => {
  const decoder = createDecoder();
  const bytes = Buffer.from(`${line(barometer())}\n${line({ sd: 1, type: "end" })}\n${line(imu())}\r\n${line(gps())}\n`);
  assert.equal(decoder.feed(bytes.subarray(0, 60)).length, 0);
  const [bmp388, bmi160, gnss] = decoder.feed(bytes.subarray(60));
  assert.equal(bmp388.kind, "bmp388");
  assert.equal(bmp388.rel, -2);
  assert.equal(bmi160.kind, "bmi160");
  assert.equal(bmi160.age_ms, 5);
  assert.equal(bmi160.a_mm_s2[2], 9807);
  assert.equal(gnss.kind, "gps");
  assert.equal(gnss.fix.latitudeDeg, 19.5);
  assert.equal(gnss.fix.longitudeDeg, -99.25);
  assert.equal(gnss.fix.altitudeMslM, -12.345);
  assert.equal(gnss.fix.courseDeg, 88.1);
  assert.equal(gnss.fix.hdop, .82);
  assert.equal(decoder.errors, 0);
});

test("GPS validity, repeated solutions and expired data leave airspeed and heading independent", () => {
  const decoder = createDecoder();
  for (const malformed of [gps({ gps: 2 }), gps({ valid: 4 }), gps({ age_ms: 2500 }), gps({ proto: 0 }),
    gps({ lon_e7: 1800000001 }), gps({ cog_e5: 36000000 })]) {
    assert.equal(decoder.decodeLine(line(malformed)), null);
  }

  const { ingest, telemetry } = setup();
  ingest(gps({ lat_e7: 0, lon_e7: 0 }), 100);
  let snapshot = telemetry.read(100);
  near(snapshot.fields.groundSpeed.value, 5.144 * 3600 / 1852);
  assert.equal(snapshot.fields.airspeed.valid, false);
  assert.equal(snapshot.fields.heading.valid, false);
  assert.equal(snapshot.gps.fix.latitudeDeg, 0);
  ingest(gps(), 2510);
  snapshot = telemetry.read(2580);
  assert.equal(snapshot.fields.groundSpeed.valid, false);
  assert.equal(snapshot.gps.fix, null);
  assert.equal(snapshot.gps.diagnostics.badPackets, 1);

  ingest(gps({ seq: 9, ms: 3500, proto: 1, valid: 16, sv: 0, speed_mm_s: -1 }), 2600);
  snapshot = telemetry.read(2600);
  assert.equal(snapshot.gps.fix.satellites, 0);
  assert.equal(snapshot.gps.fix.speedMps, null);
  assert.equal(snapshot.fields.groundSpeed.valid, false);
  assert.equal(telemetry.read(5100).gps, null);
  ingest(gps({ seq: 10, ms: 3600, proto: 0, valid: 0, age_ms: -1 }), 5200);
  assert.equal(telemetry.read(5200).gps.fix, null);
});

test("rejects unsupported versions and incoherent payloads, recovers after oversized lines", () => {
  const decoder = createDecoder();
  for (const bad of [barometer({ v: 2 }), barometer({ state: 2 }), barometer({ p: 0 }),
    barometer({ rel: "2" }), imu({ ok: true }), imu({ age_ms: 100 }), imu({ g_mdps: [0, 0, 500001] }),
    imu({ a_mm_s2: [0, "0", 9807] }), imu({ id: 0 }), invalidImu({ sat: 1 })]) {
    assert.equal(decoder.decodeLine(line(bad)), null);
  }
  assert.equal(decoder.feed("x".repeat(65536)).length, 0);
  const frames = decoder.feed(`garbage\n{broken}\n\xff\n${line(invalidImu())}\n${line(invalidBarometer())}\n`);
  assert.equal(frames.length, 2);
  assert.equal(frames[0].ok, 0);
  assert.equal(frames[1].asl_ok, 0);
  assert.equal(decoder.errors, 13);
});

test("handles altitude references independently and keeps airspeed unavailable", () => {
  const { ingest, telemetry } = setup();
  ingest(barometer({ rel_ok: 0, state: 2 }), 0);
  let snapshot = telemetry.read(0);
  assert.equal(snapshot.source, "usb");
  near(snapshot.fields.altitude.value, 1550 / 0.3048);
  assert.equal(snapshot.fields.airspeed.valid, false);
  assert.equal(snapshot.fields.heading.valid, false);
  assert.equal(telemetry.read(0, "rel").fields.altitude.valid, false);

  ingest(barometer({ seq: 6, ms: 1050 }), 50);
  near(telemetry.read(50, "rel").fields.altitude.value, -2 / 0.3048);
  ingest(barometer({ seq: 7, ms: 1100, asl: 20000 }), 100);
  const expected = (1550 + (20000 - 1550) * -Math.expm1(-50 / 180)) / 0.3048;
  near(telemetry.read(100).fields.altitude.value, expected);
  ingest(invalidBarometer({ seq: 8, ms: 1150 }), 150);
  snapshot = telemetry.read(150);
  assert.equal(snapshot.fields.altitude.retained, undefined);
  assert.equal(snapshot.bmp388.asl_ok, 0);
  near(snapshot.fields.altitude.value, expected);
  assert.equal(telemetry.read(601).fields.altitude.valid, false);
  assert.equal(snapshot.fields.verticalSpeed.valid, false);
});

test("a short dropout holds readings without reviving old samples or keeping the relative altitude across ZERO", () => {
  for (const [source, markAfter, timeout] of [["usb", 225, 500], ["csv", 150, 250]]) {
    const decoder = createDecoder();
    const telemetry = createTelemetry(source);
    const ingest = (frame, time) => telemetry.ingest(decoder.decodeLine(line(frame)), time);
    ingest(barometer(), 0);
    ingest(imu({ g_mdps: [0, 0, -10000] }), 0);
    ingest(imu({ seq: 16, ms: 1050, g_mdps: [0, 0, -10000] }), 50);
    ingest(invalidImu({ seq: 16, ms: 1050 }), 100);
    ingest(invalidBarometer({ seq: 6, ms: 1100 }), 100);
    let snapshot = telemetry.read(100, "rel");
    assert.equal(snapshot.fields.pitch.retained, undefined);
    assert.equal(snapshot.fields.altitude.retained, undefined);
    assert.equal(telemetry.read(markAfter, "rel").fields.altitude.retained, true);
    assert.equal(telemetry.read(markAfter + 50).fields.pitch.retained, true);
    assert.equal(snapshot.bmi160.ok, 0);
    near(snapshot.fields.heading.value, 0.5);
    ingest(imu({ seq: 17, ms: 1150, g_mdps: [0, 0, -10000] }), 150);
    ingest(barometer({ seq: 7, ms: 1150, zero: 1, rel_ok: 0, state: 2 }), 150);
    snapshot = telemetry.read(150, "rel");
    near(snapshot.fields.heading.value, 1.5);
    assert.equal(snapshot.fields.heading.retained, undefined);
    assert.equal(snapshot.fields.altitude.valid, false);
    assert.equal(telemetry.read(150).fields.altitude.valid, true);
    ingest(invalidImu({ seq: 17, ms: 1150 }), 180);
    ingest(invalidImu({ seq: 17, ms: 1150 }), 180 + timeout);
    assert.equal(telemetry.read(180 + timeout).fields.pitch.valid, false);
  }
});

test("derives VSI from board time and ASL even across clock wrap and a relative zero", () => {
  const { ingest, telemetry } = setup();
  const start = 0xffffff00;
  for (let index = 0; index <= 12; index += 1) {
    ingest(barometer({ seq: index, ms: (start + index * 50) >>> 0, asl: 1500 + index * 0.1,
      rel: index >= 6 ? 0 : -20, zero: index >= 6 ? 1 : 0 }), 100 + index * 90);
    if (index < 10) assert.equal(telemetry.read(100 + index * 90).verticalSpeedFpm, null);
  }
  near(telemetry.read(1180, "rel").fields.verticalSpeed.value, 2 * 60 / 0.3048);
  ingest(invalidBarometer({ seq: 13, ms: (start + 650) >>> 0 }), 1230);
  assert.equal(telemetry.read(1230).verticalSpeedFpm, null);
  ingest(barometer({ seq: 14, ms: (start + 700) >>> 0, asl: 1501.4 }), 1280);
  near(telemetry.read(1280).fields.verticalSpeed.value, 2 * 60 / 0.3048);
  for (let index = 15; index <= 24; index += 1) {
    ingest(invalidBarometer({ seq: index, ms: (start + index * 50) >>> 0 }), 1280 + (index - 14) * 50);
  }
  ingest(barometer({ seq: 25, ms: (start + 1250) >>> 0, asl: 1502.5 }), 1830);
  assert.equal(telemetry.read(1830).fields.altitude.valid, true);
  assert.equal(telemetry.read(1830).verticalSpeedFpm, null);
});

test("uses verified sensor mounting and relative yaw with positive right turn", () => {
  const { ingest, telemetry } = setup();
  const roll = 12 * Math.PI / 180;
  const pitch = 8 * Math.PI / 180;
  const g = 9806.65;
  const a_mm_s2 = [-g * Math.sin(roll) * Math.cos(pitch), g * Math.sin(pitch),
    g * Math.cos(roll) * Math.cos(pitch)].map(Math.round);
  ingest(imu({ a_mm_s2 }), 0);
  let snapshot = telemetry.read(0);
  near(snapshot.fields.roll.value, 12, 0.005);
  near(snapshot.fields.pitch.value, 8, 0.005);
  near(snapshot.fields.slip.value, 12 / 15, 0.001);
  near(snapshot.fields.heading.value, 0);

  telemetry.reset();
  for (let index = 0; index <= 20; index += 1) {
    ingest(imu({ seq: index, ms: index * 50, g_mdps: [0, 0, -10000] }), index * 50);
  }
  snapshot = telemetry.read(1000);
  near(snapshot.fields.heading.value, 10);
  near(snapshot.fields.turnRate.value, 10);
  assert.equal(snapshot.attitude.gyroOnly, false);
});

test("levels the three magnetic axes with BMI160 tilt before referencing the heading", () => {
  const { ingest, telemetry } = setup();
  const roll = 32 * Math.PI / 180, pitch = -24 * Math.PI / 180;
  const magneticHeading = 71;
  const yaw = magneticHeading * Math.PI / 180;
  const gravity = 9806.65;
  const a_mm_s2 = [-gravity * Math.sin(roll) * Math.cos(pitch), gravity * Math.sin(pitch),
    gravity * Math.cos(roll) * Math.cos(pitch)].map(Math.round);
  const forward = 1200 * Math.cos(yaw), right = -1200 * Math.sin(yaw), down = 700;
  const x = Math.cos(pitch) * forward - Math.sin(pitch) * down;
  const z = Math.sin(pitch) * forward + Math.cos(pitch) * down;
  const b_lsb = [x, Math.cos(roll) * right + Math.sin(roll) * z,
    -Math.sin(roll) * right + Math.cos(roll) * z].map(Math.round);

  for (let time = 0; time <= 200; time += 50) {
    ingest(imu({ seq: time / 50, ms: time, a_mm_s2 }), time);
    if (time % 100 === 0) ingest(mag({ seq: time / 100, ms: time, b_lsb }), time + 8);
  }
  const snapshot = telemetry.read(208);
  assert.equal(snapshot.fields.heading.reference, "magnetic");
  near(snapshot.fields.heading.value, magneticHeading, 0.05);
  assert.equal(snapshot.magnetometer.headingDeg, null);
});

test("both SIL readings increase clockwise across north with the ceramic face up", () => {
  const { ingest, telemetry } = setup();
  const checkpoints = new Map([[200, 350], [700, 359.5], [800, 1.5], [1200, 9.5]]);
  for (let time = 0; time <= 1200; time += 50) {
    const turning = time >= 250;
    const heading = (350 + (turning ? (time - 225) * 0.02 : 0)) % 360;
    ingest(imu({ seq: time / 50, ms: time, age_ms: 0, g_mdps: [0, 0, turning ? -20_000 : 0] }), time);
    if (time % 100 !== 0) continue;
    ingest(levelMag(heading, { seq: time / 100, ms: time, age_ms: 0,
      heading_cdeg: Math.round((360 - heading) * 100) % 36000 }), time);
    if (!checkpoints.has(time)) continue;
    const snapshot = telemetry.read(time);
    const expected = checkpoints.get(time);
    assert.equal(snapshot.fields.heading.reference, "magnetic");
    near(snapshot.fields.heading.value, expected, 0.05);
    near(snapshot.magnetometer.planarHeadingDeg, expected, 0.05);
    near(snapshot.magnetometer.headingDeg, 360 - expected);
  }
});

test("applies the installed-model hard-iron, soft-iron and yaw calibration before both heading calculations", () => {
  const window = { SixPackMagneticCalibration: { model: 1, offsetLsb: [100, -200, 30],
    inverseSoftIron: [[2, 0, 0], [0, 1, 0], [0, 0, 1]], bodyYawRotationDeg: 90 } };
  vm.runInNewContext(readFileSync(resolve(__dirname, "../src/usb-telemetry.js"), "utf8"), { window });
  const decoder = window.SixPackUsbTelemetry.createDecoder();
  const telemetry = window.SixPackUsbTelemetry.createTelemetry();
  const b_lsb = [600, -200, 730];
  for (let time = 0; time <= 200; time += 50) {
    telemetry.ingest(decoder.decodeLine(line(imu({ seq: time, ms: time }))), time);
    if (time % 100 === 0) telemetry.ingest(decoder.decodeLine(line(mag({ seq: time, ms: time, b_lsb }))), time);
  }
  const snapshot = telemetry.read(200);
  near(snapshot.magnetometer.planarHeadingDeg, 270);
  near(snapshot.fields.heading.value, 270);
  assert.equal(snapshot.fields.heading.calibrated, true);
  const otherModel = decoder.decodeLine(line(mag({ model: 2, b_lsb })));
  near(otherModel.planarHeadingDeg, Math.atan2(200, 600) * 180 / Math.PI);
});

test("aligns delayed magnetic readings with the IMU sample time during a turn", () => {
  const { ingest, telemetry } = setup();
  const trueHeading = time => 70 + (time === 0 ? 0 : (time - 25) * 0.09);
  for (let time = 0; time <= 1000; time += 50) {
    ingest(imu({ seq: time / 50, ms: time, age_ms: 0, g_mdps: [0, 0, time === 0 ? 0 : -90_000] }), time);
    if (time >= 100 && time % 100 === 0) {
      const magneticTime = time - 100;
      ingest(levelMag(trueHeading(magneticTime), { seq: time / 100, ms: magneticTime, age_ms: 100 }), time);
    }
  }
  const { heading } = telemetry.read(1000).fields;
  assert.equal(heading.reference, "magnetic");
  near(heading.value, trueHeading(1000), 0.05);
});

test("attenuates ±4° magnetic noise across north and rejects isolated changes in direction or field strength", () => {
  const { ingest, telemetry } = setup();
  let peak = 0;
  for (let time = 0; time <= 5200; time += 50) {
    ingest(imu({ seq: time / 50, ms: time }), time);
    if (time % 100 !== 0) continue;
    const noise = time <= 200 ? 0 : (time % 200 === 0 ? 4 : -4);
    ingest(levelMag(359 + noise, { seq: time / 100, ms: time }), time + 8);
    const { heading } = telemetry.read(time + 8).fields;
    assert.equal(heading.reference, time < 200 ? "relative" : "magnetic");
    if (time >= 200) peak = Math.max(peak, Math.abs(angularDifference(heading.value, 359)));
  }
  assert.ok(peak < 0.25, `peak magnetic noise residual: ${peak}°`);
  const stableHeading = telemetry.read(5208).fields.heading.value;
  ingest(imu({ seq: 105, ms: 5250 }), 5250);
  ingest(levelMag(70, { seq: 53, ms: 5250 }), 5258);
  near(telemetry.read(5258).fields.heading.value, stableHeading);
  ingest(imu({ seq: 106, ms: 5300 }), 5300);
  ingest(levelMag(8, { seq: 54, ms: 5300, b_lsb: [3600, -600, 2100] }), 5308);
  near(telemetry.read(5308).fields.heading.value, stableHeading);
});

test("keeps a referenced heading through a magnetic cut and limits correction during reacquisition", () => {
  const { ingest, telemetry } = setup();
  for (let time = 0; time <= 1250; time += 50) {
    const yawRate = time >= 250 && time <= 1200 ? -90_000 : 0;
    ingest(imu({ seq: time / 50, ms: time, g_mdps: [0, 0, yawRate] }), time);
    if (time <= 200 && time % 100 === 0) ingest(levelMag(350, { seq: time / 100, ms: time }), time + 8);
    if (time === 500) ingest(mag({ ok: 0, seq: 2, ms: 200, age_ms: -1, err: 1, b_lsb: null }), time + 8);
  }
  let heading = telemetry.read(1250).fields.heading;
  assert.equal(heading.reference, "gyro");
  near(heading.value, 80, 0.05);

  for (let time = 1300; time <= 10300; time += 50) {
    ingest(imu({ seq: time / 50, ms: time }), time);
    if (time % 100 !== 0) continue;
    const previous = heading.value;
    ingest(levelMag(125, { seq: time / 100, ms: time }), time + 8);
    heading = telemetry.read(time + 8).fields.heading;
    assert.ok(Math.abs(angularDifference(heading.value, previous)) <= 1.8001);
    assert.equal(heading.reference, time < 1500 ? "gyro" : "magnetic");
  }
  near(heading.value, 125, 3);
  ingest(imu({ seq: 220, ms: 11000 }), 11000);
  heading = telemetry.read(11000).fields.heading;
  assert.equal(heading.reference, "relative");
  near(heading.value, 0);
});

test("uses board timestamps across wrap and never renews magnetic reference with a repeated sample", () => {
  const { ingest, telemetry } = setup();
  const start = 0xffffff80;
  for (let time = 0; time <= 650; time += 50) {
    ingest(imu({ seq: time / 50, ms: (start + time) >>> 0 }), time);
    if (time <= 200 && time % 100 === 0) {
      ingest(levelMag(24, { seq: time / 100, ms: (start + time) >>> 0 }), time + 8);
    } else if (time >= 250) {
      ingest(levelMag(24, { seq: 2, ms: (start + 200) >>> 0 }), time + 8);
    }
  }
  const { heading } = telemetry.read(658).fields;
  near(heading.value, 24, 0.05);
  assert.equal(heading.reference, "gyro");
});

test("does not integrate duplicate IMU samples or extend their freshness", () => {
  const { ingest, telemetry } = setup();
  ingest(imu({ age_ms: 40, g_mdps: [0, 0, -12000] }), 100);
  ingest(imu({ age_ms: 95, g_mdps: [0, 0, -12000] }), 155);
  ingest(barometer(), 400);
  near(telemetry.read(560).fields.heading.value, 0);
  const snapshot = telemetry.read(561);
  assert.equal(snapshot.bmi160, null);
  assert.equal(snapshot.fields.roll.valid, false);
  assert.equal(snapshot.fields.altitude.valid, true);
  assert.equal(telemetry.read(901).fields.altitude.valid, false);
});

test("rejects saturated gyro, ages out gyro-only attitude and reacquires after a gap", () => {
  const { ingest, telemetry } = setup();
  ingest(imu({ ms: 0, seq: 0 }), 0);
  for (let index = 1; index <= 20; index += 1) {
    ingest(imu({ seq: index, ms: index * 100, sat: 1 }), index * 100);
    if (index < 20) assert.equal(telemetry.read(index * 100).attitude.gyroOnly, true);
  }
  assert.equal(telemetry.read(2000).attitude, null);
  ingest(imu({ seq: 21, ms: 2050 }), 2050);
  assert.equal(telemetry.read(2050).fields.pitch.valid, true);
  ingest(imu({ seq: 22, ms: 2100, sat: 32 }), 2100);
  assert.equal(telemetry.read(2100).fields.turnRate.valid, false);
  ingest(imu({ seq: 23, ms: 2150, g_mdps: [0, 0, -10000] }), 2150);
  ingest(imu({ seq: 24, ms: 2200, g_mdps: [0, 0, -10000] }), 2200);
  near(telemetry.read(2200).fields.heading.value, 0.5);
  ingest(imu({ seq: 25, ms: 2501 }), 2501);
  near(telemetry.read(2501).fields.heading.value, 0);
  ingest(invalidImu({ seq: 25, ms: 2501 }), 2601);
  assert.equal(telemetry.read(2601).fields.pitch.retained, undefined);
  assert.equal(telemetry.read(2730).fields.pitch.retained, true);
  assert.equal(telemetry.read(3002).fields.pitch.valid, false);
});
