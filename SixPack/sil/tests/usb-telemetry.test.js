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
  near(telemetry.read(100).fields.altitude.value, 20000 / 0.3048);
  ingest(invalidBarometer({ seq: 8, ms: 1150 }), 150);
  snapshot = telemetry.read(150);
  assert.equal(snapshot.fields.altitude.valid, false);
  assert.equal(snapshot.fields.verticalSpeed.valid, false);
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
  assert.equal(telemetry.read(2601).fields.pitch.valid, false);
});
