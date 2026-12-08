"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { setImmediate: nextTurn } = require("node:timers/promises");
const { test } = require("node:test");
const vm = require("node:vm");

const source = fs.readFileSync(path.join(__dirname, "../src/usb-serial.js"), "utf8");
const encoder = new TextEncoder();
const decoder = new TextDecoder();
const startStreams = "IMU ON\nGPS ON\nMAG ON\n";
const stopStreams = "IMU OFF\nGPS OFF\nMAG OFF\n";

function fakePort({ failWrite } = {}) {
  let input;
  const events = [];
  const port = {
    readable: new ReadableStream({ start(controller) { input = controller; } }),
    writable: new WritableStream({
      write(bytes) {
        events.push(decoder.decode(bytes));
        if (failWrite) throw failWrite;
      }
    }),
    async open(options) { events.push(options.baudRate); },
    async setSignals(signals) { events.push(signals.dataTerminalReady); },
    async close() {
      assert.equal(this.readable?.locked ?? false, false);
      assert.equal(this.writable.locked, false);
      events.push("closed");
    }
  };
  return {
    port,
    events,
    send(text) { input.enqueue(encoder.encode(text)); },
    unplug(error) {
      port.readable = null;
      input.error(error);
    }
  };
}

function harness(requestPort) {
  const window = { navigator: requestPort ? { serial: { requestPort } } : {} };
  vm.runInNewContext(source, { window, TextDecoder, TextEncoder });
  const { UsbSerialSource, isUsbSerialAvailable } = window.SixPackUsbSerial;
  const lines = [];
  const disconnects = [];
  return {
    isUsbSerialAvailable,
    lines,
    disconnects,
    source: new UsbSerialSource({
      onLine: line => lines.push(line),
      onDisconnect: error => disconnects.push(error)
    })
  };
}

test("El selector, la señal DTR y los comandos siguen el protocolo de Zenith", async () => {
  const mock = fakePort();
  let prompts = 0;
  const usb = harness(({ filters: [filter] }) => {
    prompts += 1;
    assert.equal(filter.usbVendorId, 0xcafe);
    assert.equal(filter.usbProductId, 0x4001);
    return mock.port;
  });

  assert.equal(usb.isUsbSerialAvailable(), true);
  await usb.source.connect();
  await usb.source.connect();
  assert.equal(prompts, 1);
  assert.deepEqual(mock.events, [115200, true, startStreams]);

  mock.send('{"v":');
  mock.send('1}\r\n{"imu":1}\n{"gps":');
  mock.send('1}\n');
  mock.send("x".repeat(400));
  mock.send("x".repeat(112) + '{"v":7}\n');
  mock.send('{"bad":"ñ"}\n{"v":8}\n');
  mock.send("z".repeat(511) + "\n");
  mock.send('{"imu":');
  await nextTurn();
  assert.deepEqual(usb.lines, ['{"v":1}', '{"imu":1}', '{"gps":1}', '{"v":8}', "z".repeat(511)]);

  await Promise.all([usb.source.disconnect(), usb.source.disconnect()]);
  assert.deepEqual(mock.events, [115200, true, startStreams, stopStreams, "closed"]);
  assert.deepEqual(usb.disconnects, []);
});

test("Una desconexión de la placa libera el puerto y permite volver a conectar", async () => {
  const old = fakePort();
  const replacement = fakePort();
  const ports = [old.port, replacement.port];
  const usb = harness(() => ports.shift());
  await usb.source.connect();

  const error = new Error("Dispositivo retirado");
  old.unplug(error);
  await nextTurn();
  assert.deepEqual(usb.disconnects, [error]);
  assert.deepEqual(old.events, [115200, true, startStreams, "closed"]);

  await usb.source.connect();
  await usb.source.disconnect();
  assert.deepEqual(replacement.events, [115200, true, startStreams, stopStreams, "closed"]);
});

test("Cancelar el selector o fallar al enviar la suscripción devuelve el error", async () => {
  const cancel = new DOMException("Sin selección", "NotFoundError");
  const writeError = new Error("Error de escritura");
  const mock = fakePort({ failWrite: writeError });
  let firstPrompt = true;
  const usb = harness(() => {
    if (firstPrompt) {
      firstPrompt = false;
      throw cancel;
    }
    return mock.port;
  });

  await assert.rejects(usb.source.connect(), cancel);
  await assert.rejects(usb.source.connect(), writeError);
  assert.deepEqual(mock.events, [115200, true, startStreams, "closed"]);
  assert.deepEqual(usb.disconnects, []);
  assert.equal(harness().isUsbSerialAvailable(), false);
});
