"use strict";

// Ejecutar con: node tests/run-tests.cjs (Node 18+; sin paquetes adicionales).
// El DOM simulado comprueba interacciones; no sustituye una revisión visual del navegador.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const root = path.resolve(__dirname, "..");
const html = fs.readFileSync(path.join(root, "index.html"), "utf8");
const scripts = [...html.matchAll(/<script defer src="([^"]+)"/g)].map(match => match[1]);

function harness(options = {}) {
  let now = 0, frameTime = 0, nextFrame = 0, drawn, exported;
  const tickers = [];
  const frames = new Map();
  const storage = new Map(options.storage || []);
  const documentEvents = new Map();
  const renderCalls = [];
  const canvasContext = new Proxy({}, {
    get(target, name) {
      if (name in target) return target[name];
      if (name === "createRadialGradient") return () => ({ addColorStop() {} });
      return (...args) => { if (name === "fillText") renderCalls.push(args[0]); };
    },
    set(target, name, value) { target[name] = value; return true; }
  });
  class Element {
    constructor() {
      this.listeners = new Map(); this.attrs = {}; this.children = []; this.dataset = {};
      this.textContent = ""; this.hidden = false; this.disabled = false; this._value = "";
      const classes = new Set();
      this.classList = { toggle(name, enabled) { if (enabled) classes.add(name); else classes.delete(name); }, contains: name => classes.has(name) };
    }
    get value() { return this._value; }
    set value(value) { this._value = String(value); }
    get lastElementChild() { return this.children.at(-1); }
    addEventListener(name, handler) {
      if (!this.listeners.has(name)) this.listeners.set(name, []);
      this.listeners.get(name).push(handler);
    }
    dispatch(name, event = {}) { return Promise.all((this.listeners.get(name) || []).map(handler => handler(event))); }
    click() { return this.disabled ? Promise.resolve() : this.dispatch("click"); }
    setAttribute(name, value) { this.attrs[name] = String(value); }
    getAttribute(name) { return this.attrs[name]; }
    appendChild(child) { this.children.push(child); return child; }
    remove() {}
    focus() {}
    getBoundingClientRect() { return { width: 300, height: 125 }; }
    getContext() { return canvasContext; }
  }
  function parseElement(attributes) {
    const element = new Element();
    for (const [, name, value] of attributes.matchAll(/([\w-]+)="([^"]*)"/g)) {
      element.attrs[name] = value;
      if (name === "value") element.value = value;
      if (name.startsWith("data-")) element.dataset[name.slice(5)] = value;
    }
    element.disabled = /\bdisabled\b/.test(attributes);
    element.hidden = /\bhidden\b/.test(attributes);
    return element;
  }
  const ids = {};
  for (const [, , attributes, id] of html.matchAll(/<([\w-]+)\b([^>]*\bid="([^"]+)"[^>]*)>/g)) ids[id] = parseElement(attributes);
  for (const [, id, content] of html.matchAll(/<select id="([^"]+)"[^>]*>([\s\S]*?)<\/select>/g)) {
    const choices = [...content.matchAll(/<option value="([^"]+)"([^>]*)>/g)];
    ids[id].value = (choices.find(match => /selected/.test(match[2])) || choices[0])[1];
  }
  const groups = Object.fromEntries(["scenario", "signal", "system"].map(group => [group,
    [...html.matchAll(new RegExp(`<button([^>]*data-${group}="[^"]+"[^>]*)>`, "g"))].map(match => parseElement(match[1]))
  ]));
  const inputs = Object.fromEntries(Object.entries(ids).filter(([, element]) => element.attrs.name));
  for (const [key, input] of Object.entries(inputs)) {
    const error = new Element(); input.labels = [{ textContent: key }];
    input.parentElement = { querySelector: () => error };
  }
  ids["flight-form"].elements = { namedItem: name => inputs[name] };
  for (const name of ["asi", "ai", "alt", "tc", "hi", "vsi"]) ids[`gauge-${name}`].parentElement = { getAttribute: () => name };
  const body = new Element();
  const doc = {
    hidden: false, fullscreenElement: null, body, documentElement: {},
    getElementById: id => ids[id] || null,
    querySelectorAll: selector => groups[selector.match(/data-(\w+)/)[1]],
    createElement: tag => {
      const element = new Element();
      if (tag === "a") element.click = () => { exported = element; };
      return element;
    },
    addEventListener(name, handler) {
      if (!documentEvents.has(name)) documentEvents.set(name, []);
      documentEvents.get(name).push(handler);
    }
  };
  const fireDocument = async (name, event = {}) => { for (const handler of documentEvents.get(name) || []) await handler(event); };
  doc.documentElement.requestFullscreen = async () => { doc.fullscreenElement = doc.documentElement; await fireDocument("fullscreenchange"); };
  doc.exitFullscreen = async () => { doc.fullscreenElement = null; await fireDocument("fullscreenchange"); };
  let csv = "";
  const context = vm.createContext({
    document: doc,
    window: {
      performance: { now: () => now }, devicePixelRatio: 1, scrollY: 20,
      requestAnimationFrame: handler => { frames.set(++nextFrame, handler); return nextFrame; },
      cancelAnimationFrame: id => frames.delete(id),
      setInterval: handler => { tickers.push(handler); }, setTimeout() {}, addEventListener() {}, scrollTo() {},
      matchMedia: () => ({ matches: false }),
      localStorage: {
        getItem: key => storage.get(key) || null,
        setItem: (key, value) => { if (options.storageFails) throw new Error("Quota"); storage.set(key, value); }
      }
    },
    Blob: class { constructor(parts) { csv = parts.join(""); } },
    URL: { createObjectURL: () => "blob:test", revokeObjectURL() {} }
  });
  for (const script of scripts) {
    // Las tramas sintéticas conservan sus propios ejes y referencia de proa.
    if (script === "src/magnetic-calibration.js" && !options.useInstalledCalibration) continue;
    if (script.endsWith("app.js")) {
      const instruments = context.window.SixPackInstruments;
      const original = instruments.renderAll;
      instruments.renderAll = (canvases, fields, source) => { drawn = fields; original(canvases, fields, source); };
      if (options.usb) {
        context.window.SixPackUsbSerial = {
          isUsbSerialAvailable: () => true,
          UsbSerialSource: class {
            constructor(handlers) { Object.assign(options.usb, handlers); }
            async connect() { options.usb.opened = true; }
            async disconnect() { options.usb.opened = false; }
          }
        };
      }
    }
    vm.runInContext(fs.readFileSync(path.join(root, script), "utf8"), context, { filename: script });
  }
  function flush() {
    let count = 0;
    while (frames.size && count++ < 400) {
      const [id, callback] = frames.entries().next().value;
      frames.delete(id); callback(frameTime = Math.max(frameTime, now) + 16);
    }
    assert.equal(frames.size, 0, "La animación debe llegar al destino");
  }
  flush();
  return {
    ids, inputs, groups, doc, storage, context, fireDocument, flush, renderCalls,
    advance(ms) { now += ms; for (const tick of tickers) tick(); flush(); },
    get drawn() { return drawn; }, get csv() { return csv; }, get exported() { return exported; }
  };
}

async function run() {
  const passed = [];
  async function check(name, body) { await body(); passed.push(name); }
  await check("Ocho resultados esperados y todos los perfiles dentro de límites", () => {
    const h = harness(); const w = h.context.window;
    assert.equal(w.SixPackVerification.run().filter(result => result.passed).length, 8);
    for (const [name, profile] of Object.entries(w.SixPackDynamics.profiles)) {
      for (let time = 0; time <= profile.duration; time += .25) {
        for (const [key, value] of Object.entries(w.SixPackDynamics.sample(name, time))) {
          const [min, max] = w.SixPackState.limits[key];
          assert.ok(Number.isFinite(value) && value >= min && value <= max, `${name}/${key}/${time}`);
        }
      }
    }
    assert.equal(w.SixPackState.parseValue(null, "airspeed").valid, false);
    assert.equal(w.SixPackState.parseValue(false, "airspeed").valid, false);
    assert.equal(w.SixPackState.approach(359, 0, "heading", .5).value, 359.5);
  });
  await check("Reloj: velocidades, pausa, salto y final sin deriva", () => {
    const h = harness(); let time = 0;
    const clock = h.context.window.SixPackPlayback.create(30, () => time);
    clock.play(); time = 4000; assert.equal(clock.read().elapsed, 4);
    clock.setRate(2); time = 7000; assert.equal(clock.read().elapsed, 10);
    clock.pause(); time = 17000; assert.equal(clock.read().elapsed, 10);
    clock.seek(8); clock.setRate(.5); clock.play(); time = 19000; assert.equal(clock.read().elapsed, 9);
    clock.seek(500); assert.equal(clock.read().state, "finished");
    clock.play(); assert.equal(clock.read().elapsed, 0);
  });
  await check("Línea de tiempo exacta, velocidad en marcha y pausa", async () => {
    const h = harness(); h.ids["dynamic-progress"].value = 8;
    await h.ids["dynamic-progress"].dispatch("input"); h.flush();
    assert.equal(h.ids["dynamic-status"].textContent, "En pausa");
    assert.equal(h.drawn.altitude.value, Number(h.inputs.altitude.value));
    h.ids["dynamic-speed"].value = 2; await h.ids["dynamic-speed"].dispatch("change");
    await h.ids["dynamic-start"].click(); h.advance(2000);
    assert.equal(Number(h.ids["dynamic-progress"].value), 12);
    h.ids["dynamic-speed"].value = .5; await h.ids["dynamic-speed"].dispatch("change"); h.advance(2000);
    assert.equal(Number(h.ids["dynamic-progress"].value), 13);
    await h.ids["dynamic-pause"].click(); h.advance(5000);
    assert.equal(Number(h.ids["dynamic-progress"].value), 13);
  });
  await check("Fallas combinadas y registro inmediato de lo dibujado", async () => {
    const h = harness(); const pitot = h.groups.system.find(b => b.dataset.system === "pitot");
    const stat = h.groups.system.find(b => b.dataset.system === "static");
    const air = h.groups.signal.find(b => b.dataset.signal === "airspeed");
    await air.click(); await pitot.click(); await stat.click(); await pitot.click();
    assert.equal(h.inputs.airspeed.disabled, true);
    await stat.click(); assert.equal(h.inputs.airspeed.disabled, true, "La falla individual debe mantenerse");
    await h.ids["restore-signals"].click(); h.flush(); assert.equal(h.inputs.airspeed.disabled, false);
    await stat.click(); await h.ids["record-button"].click();
    const log = JSON.parse(h.storage.get("sixpack-sil-tests-v1"));
    assert.equal(log[0].readouts.asi, "SIN SEÑAL"); assert.equal(log[0].readouts.alt, "SIN SEÑAL");
    assert.equal(log[0].readouts.vsi, "SIN SEÑAL"); assert.notEqual(log[0].readouts.ai, "SIN SEÑAL");
    assert.ok(h.renderCalls.includes("SIN SEÑAL"));
  });
  await check("Comprobaciones no alteran el vuelo y se guardan en CSV", async () => {
    const h = harness(); await h.ids["dynamic-start"].click(); h.advance(9000);
    const before = JSON.stringify(Object.fromEntries(Object.entries(h.inputs).map(([k, el]) => [k, el.value])));
    await h.ids["verify-button"].click();
    assert.equal(h.ids["verification-rows"].children.length, 8);
    assert.equal(h.ids["log-rows"].children.length, 8);
    assert.equal(before, JSON.stringify(Object.fromEntries(Object.entries(h.inputs).map(([k, el]) => [k, el.value]))));
    assert.equal(h.ids["dynamic-status"].textContent, "En curso");
    await h.ids["export-button"].click(); assert.ok(h.csv.includes('"Esperado"') && h.csv.includes('"PASÓ"'));
    assert.ok(h.exported.download.endsWith(".csv"));
    const reload = harness({ storage: h.storage }); assert.equal(reload.ids["log-rows"].children.length, 8);
  });
  await check("Entrada manual, Enter, cambio de perfil y pestaña oculta", async () => {
    const h = harness(); await h.ids["dynamic-start"].click(); h.advance(6000);
    h.inputs.airspeed.value = 77; await h.ids["flight-form"].dispatch("input"); h.advance(5000);
    assert.equal(h.inputs.airspeed.value, "77"); assert.equal(h.ids["topbar-source"].textContent, "ENTRADA MANUAL");
    let prevented = false; await h.ids["flight-form"].dispatch("submit", { preventDefault() { prevented = true; } }); assert.ok(prevented);
    h.ids["dynamic-profile"].value = "turn"; await h.ids["dynamic-profile"].dispatch("change");
    assert.equal(Number(h.ids["dynamic-progress"].max), 20);
    await h.ids["dynamic-start"].click(); h.advance(3000); h.doc.hidden = true;
    await h.fireDocument("visibilitychange"); h.advance(5000); assert.equal(h.ids["dynamic-status"].textContent, "En pausa");
  });
  await check("Presentación, pausa accesible y salida de pantalla completa", async () => {
    const h = harness(); await h.ids["dynamic-start"].click();
    await h.ids["presentation-toggle"].click(); h.flush(); assert.ok(h.doc.body.classList.contains("presentation"));
    assert.equal(h.ids["presentation-pause"].hidden, false);
    await h.ids["presentation-pause"].click(); assert.equal(h.ids["dynamic-status"].textContent, "En pausa");
    await h.ids["fullscreen-button"].click(); assert.ok(h.doc.fullscreenElement);
    await h.doc.exitFullscreen(); assert.equal(h.doc.body.classList.contains("presentation"), false);
    await h.ids["presentation-toggle"].click(); await h.fireDocument("keydown", { key: "Escape" });
    assert.equal(h.doc.body.classList.contains("presentation"), false);
  });
  await check("Fallo de almacenamiento conserva registros exportables", async () => {
    const h = harness({ storageFails: true }); await h.ids["record-button"].click(); await h.ids["export-button"].click();
    assert.equal(h.ids["log-rows"].children.length, 1); assert.ok(h.csv.includes("Edición manual"));
    const broken = harness({ storage: [["sixpack-sil-tests-v1", "registro dañado"]] });
    await broken.ids["record-button"].click(); assert.equal(broken.storage.get("sixpack-sil-tests-v1"), "registro dañado");
  });
  await check("USB dibuja BMP388, BMI160 y GPS, caduca las lecturas y conserva el SIL", async () => {
    const usb = {};
    const h = harness({ usb });
    await h.ids["dynamic-start"].click();
    h.advance(1700);
    await h.ids["mode-usb"].click();
    assert.equal(h.ids["dynamic-status"].textContent, "En pausa");
    assert.equal(h.ids["usb-charts"].hidden, false);
    assert.equal(h.ids["usb-gps"].hidden, false);
    assert.equal(h.ids["sil-controls"].hidden, true);
    assert.equal(h.ids["speed-code"].textContent, "GS");
    assert.equal(h.drawn.airspeed.valid, false);
    await h.ids["usb-connect"].click();
    assert.equal(usb.opened, true);
    const baro = { v: 1, seq: 118, ms: 584236, p: 84167.64, t: 24.93, rel: -0.034, asl: 1537.344,
      rel_ok: 1, asl_ok: 1, state: 3, elapsed: 3004, ref: 84162.31, n: 589, std: 4.74,
      hz: 191.5, drops: 0, err: 0, overruns: 28, zero: 0 };
    const imu = { imu: 1, seq: 117308, ms: 584183, age_ms: 6, ok: 1, sat: 0, addr: 105, id: 209,
      state: 2, err: 0, errors: 0, drops: 0, a_mm_s2: [-49, -348, 9683], g_mdps: [-412, 259, 336] };
    for (let i = 0; i <= 10; i++) {
      usb.onLine(JSON.stringify({ ...baro, seq: baro.seq + i, ms: baro.ms + i * 50, asl: baro.asl + i * .05 }));
      usb.onLine(JSON.stringify({ ...imu, seq: imu.seq + i * 10, ms: imu.ms + i * 50 }));
      h.advance(50);
    }
    assert.equal(h.ids["system-status"].textContent, "TELEMETRÍA EN VIVO");
    assert.equal(h.drawn.airspeed.valid, false);
    for (const key of ["altitude", "verticalSpeed", "heading", "pitch", "roll", "turnRate", "slip"]) {
      assert.equal(h.drawn[key].valid, true, key);
    }
    assert.ok(h.drawn.altitude.value > 5000);
    assert.match(h.ids["gauge-hi"].getAttribute("aria-label"), /guiñada relativa/);
    assert.equal(h.ids["usb-accel-values"].children[2].textContent, "Z 9.7");

    const gps = { gps: 1, seq: 5, ms: 584750, age_ms: 20, proto: 2, valid: 95,
      lat_e7: 0, lon_e7: 0, alt_msl_mm: 1610000, speed_mm_s: 2000, cog_e5: 9200000,
      sv: 9, hdop_centi: 0, utc_ms: 0, baud: 230400, rx: 4472, uart_err: 0, rx_lost: 0, bad: 0, drops: 0 };
    usb.onLine(JSON.stringify(gps));
    h.advance(10);
    assert.equal(h.drawn.airspeed.valid, false);
    assert.ok(Math.abs(h.drawn.groundSpeed.value - 3.8877) < .001);
    assert.equal(h.ids["gps-course"].textContent, "92.0°");
    assert.equal(h.ids["gps-needle"].hidden, false);
    assert.equal(h.ids["gps-utc"].textContent, "00:00:00.000");
    assert.equal(h.ids["gps-hdop"].textContent, "—");
    assert.equal(h.ids["usb-gps-speed-values"].children[0].textContent, "GS 2.0");
    assert.ok(h.drawn.altitude.value < 5100);
    usb.onLine(JSON.stringify({ ...gps, seq: 6, ms: 584850, speed_mm_s: 0 }));
    h.advance(10);
    assert.ok(Math.abs(h.drawn.groundSpeed.value - 3.8877) < .001);
    assert.equal(h.ids["gps-speed"].textContent, "0.00 m/s");
    assert.equal(h.ids["gps-needle"].hidden, true);
    assert.equal(h.ids["gps-course-note"].textContent, "Velocidad inferior a 1 m/s");
    const mag = { mag: 1, seq: 7, ms: 584850, age_ms: 12, ok: 1, model: 1, err: 0, errors: 0,
      drops: 0, b_lsb: [0, 400, 85], heading_cdeg: 9000 };
    usb.onLine(JSON.stringify(mag));
    h.advance(10);
    assert.equal(h.ids["usb-mag-reading"].hidden, false);
    assert.equal(h.ids["usb-mag-heading"].textContent, "270.0°");
    assert.equal(h.ids["gps-course"].textContent, "—");
    assert.match(h.ids["gauge-hi"].getAttribute("aria-label"), /guiñada relativa/);
    usb.onLine(JSON.stringify({ ...mag, seq: 8, ms: 584950, b_lsb: [12000, 8, 85], heading_cdeg: 4 }));
    h.advance(10);
    assert.equal(h.ids["usb-mag-heading"].textContent, "0.0°");

    h.ids["usb-altitude-mode"].value = "rel";
    await h.ids["usb-altitude-mode"].dispatch("change");
    h.flush();
    assert.ok(Math.abs(h.drawn.altitude.value) < 1);
    assert.ok(h.drawn.verticalSpeed.value > 190);
    h.advance(501);
    assert.equal(h.drawn.altitude.valid, false);
    assert.equal(h.drawn.pitch.valid, false);
    assert.equal(h.ids["usb-mag-heading"].textContent, "—");
    assert.equal(h.ids["usb-accel-values"].children[2].textContent, "Z —");
    assert.equal(h.drawn.groundSpeed.valid, true);
    h.advance(2000);
    assert.equal(h.drawn.groundSpeed.valid, false);
    assert.equal(h.ids["gps-latitude"].textContent, "—");
    await h.ids["mode-sil"].click();
    h.flush();
    assert.equal(usb.opened, false);
    assert.equal(h.ids["sil-controls"].hidden, false);
    assert.equal(h.ids["usb-gps"].hidden, true);
    assert.equal(h.ids["speed-code"].textContent, "ASI");
    assert.equal(h.ids["topbar-source"].textContent, "SECUENCIA DINÁMICA");
    assert.equal(h.drawn.airspeed.valid, true);
  });
  await check("El indicador USB muestra MAG y cambia a GIRO aunque el ángulo quede fijo", async () => {
    const usb = {};
    const h = harness({ usb });
    await h.ids["mode-usb"].click();
    await h.ids["usb-connect"].click();
    for (let time = 0; time <= 650; time += 50) {
      usb.onLine(JSON.stringify({ imu: 1, seq: time / 50, ms: time, age_ms: 0, ok: 1,
        sat: 0, addr: 105, id: 209, state: 2, err: 0, errors: 0, drops: 0,
        a_mm_s2: [0, 0, 9807], g_mdps: [0, 0, 0] }));
      if (time <= 200 && time % 100 === 0) {
        usb.onLine(JSON.stringify({ mag: 1, seq: time / 100, ms: time, age_ms: 0, ok: 1,
          model: 1, err: 0, errors: 0, drops: 0, b_lsb: [0, -1200, 800], heading_cdeg: 27000 }));
      }
      h.advance(0);
      if (time === 200) {
        assert.equal(h.drawn.heading.value, 90);
        assert.equal(h.drawn.heading.reference, "magnetic");
        assert.equal(h.ids["usb-mag-heading"].textContent, "90.0°");
        assert.match(h.ids["gauge-hi"].getAttribute("aria-label"), /rumbo magnético preliminar/);
        assert.match(h.ids["usb-hi-note"].textContent, /fusionado/);
        assert.ok(h.renderCalls.includes("MAG"));
      }
      if (time < 650) h.advance(50);
    }
    assert.equal(h.drawn.heading.value, 90);
    assert.equal(h.drawn.heading.reference, "gyro");
    assert.match(h.ids["gauge-hi"].getAttribute("aria-label"), /rumbo por giro/);
    assert.match(h.ids["usb-hi-note"].textContent, /Por giro/);
    assert.ok(h.renderCalls.includes("GIRO"));
  });
  const v5 = fs.readFileSync(path.resolve(root, "../../Zenith/firmware/stm32f407/sd/sixpack_log_v5.csv"), "utf8");
  await check("El coordinador conserva la tasa al pasar por 90° de alabeo en USB y CSV", async () => {
    const usb = {};
    const h = harness({ usb });
    await h.ids["mode-usb"].click();
    await h.ids["usb-connect"].click();
    const samples = [89, 100].map((degrees, i) => {
      const roll = degrees * Math.PI / 180;
      return { imu: 1, seq: i + 1, ms: 1000 + i * 50, age_ms: 0, ok: 1, sat: 0,
        addr: 105, id: 209, state: 2, err: 0, errors: 0, drops: 0,
        a_mm_s2: [Math.round(-9807 * Math.sin(roll)), 0, Math.round(9807 * Math.cos(roll))],
        g_mdps: [10000, i * 220000, 0] };
    });
    usb.onLine(JSON.stringify(samples[0]));
    h.advance(50);
    assert.equal(h.drawn.slip.valid, true);
    usb.onLine(JSON.stringify(samples[1]));
    h.advance(50);
    assert.equal(h.drawn.slip.valid, false);
    assert.ok(h.drawn.turnRate.valid && h.drawn.turnRate.value > 0);
    assert.match(h.ids["gauge-tc"].getAttribute("aria-label"), /viraje .* grados por segundo, bola sin dato/);
    assert.ok(h.renderCalls.includes("BOLA SIN DATO"));

    const [header, , , template] = v5.trimEnd().split(/\r?\n/);
    const columns = header.split(",");
    const rows = samples.map(({ seq, ms, a_mm_s2: [ax, ay, az], g_mdps: [gx, gy, gz] }) => {
      const cells = template.split(",");
      for (const [key, value] of Object.entries({ sequence: seq, time_us: ms * 1000,
        imu_sequence: seq, imu_age_us: 0, imu_ax_mm_s2: ax, imu_ay_mm_s2: ay, imu_az_mm_s2: az,
        imu_gx_mdeg_s: gx, imu_gy_mdeg_s: gy, imu_gz_mdeg_s: gz })) cells[columns.indexOf(key)] = value;
      return cells.join(",");
    });
    await h.ids["mode-csv"].click();
    h.ids["csv-file"].files = [{ name: "alabeo.csv", text: async () => [header, ...rows, ""].join("\n") }];
    await h.ids["csv-file"].dispatch("change");
    h.ids["csv-progress"].value = .05;
    await h.ids["csv-progress"].dispatch("change");
    h.flush();
    assert.ok(h.drawn.roll.value > 90);
    assert.equal(h.drawn.turnRate.valid, true);
    assert.equal(h.drawn.slip.valid, false);
    assert.match(h.ids["gauge-tc"].getAttribute("aria-label"), /viraje .* grados por segundo, bola sin dato/);
  });

  await check("La interpolación visual usa dos muestras válidas y conserva las tramas originales", async () => {
    const usb = {};
    const h = harness({ usb });
    await h.ids["mode-usb"].click();
    await h.ids["usb-connect"].click();
    const baro = { v: 1, seq: 1, ms: 1000, p: 84000, t: 24, rel: 0, asl: 1500,
      rel_ok: 1, asl_ok: 1, state: 3, elapsed: 3000, ref: 84000, n: 589, std: 0, hz: 195,
      drops: 0, err: 0, overruns: 0, zero: 0 };
    usb.onLine(JSON.stringify(baro));
    h.advance(50);
    usb.onLine(JSON.stringify({ ...baro, seq: 2, ms: 1050, rel_ok: 0, asl_ok: 0 }));
    h.advance(50);
    assert.equal(h.drawn.altitude.retained, undefined);
    assert.equal(h.ids["usb-altitude-values"].children[1].textContent, "Estándar —");
    usb.onLine(JSON.stringify({ ...baro, seq: 3, ms: 1100, asl: 1510 }));
    h.advance(75);
    const interpolated = (1500 + 5 * -Math.expm1(-100 / 180)) / 0.3048;
    assert.ok(Math.abs(h.drawn.altitude.value - interpolated) < 1e-6);
    assert.equal(h.ids["usb-altitude-values"].children[1].textContent, "Estándar 1510.0");
    h.advance(149);
    assert.equal(h.drawn.altitude.retained, undefined);
    h.advance(1);
    assert.equal(h.drawn.altitude.retained, true);
    usb.onDisconnect(new Error("Puerto retirado"));
    h.flush();
    assert.equal(h.drawn.altitude.valid, false);

    const [header, , , valid] = v5.trimEnd().split(/\r?\n/);
    const columns = header.split(",");
    function row(sequence, time, height) {
      const cells = valid.split(",");
      for (const [name, value] of Object.entries({ sequence, time_us: time,
        bmp_sequence: sequence, bmp_age_us: 0, estimated_altitude_m: height })) {
        cells[columns.indexOf(name)] = value;
      }
      return cells.join(",");
    }
    const csv = [header, row(1, 1000000, 1500), row(21, 1100000, 1510), row(81, 1400000, 1600), ""].join("\n");
    const playback = h.context.window.SixPackCsvReplay.create(csv, () => 0);
    playback.seek(.05);
    const snapshot = playback.read().snapshot;
    assert.ok(Math.abs(snapshot.fields.altitude.value - interpolated) < 1e-6);
    assert.equal(snapshot.bmp388.asl, 1500);
    playback.seek(.27);
    const gap = playback.read().snapshot;
    assert.equal(gap.fields.altitude.retained, true);
    assert.ok(Math.abs(gap.fields.altitude.value - (1500 + 10 * -Math.expm1(-100 / 180)) / 0.3048) < 1e-6);
    playback.seek(.05);
    assert.deepEqual(playback.read().snapshot, snapshot);
  });

  await check("La interpolación angular usa la vuelta corta y respeta los reinicios", () => {
    const h = harness();
    const timeline = h.context.window.SixPackIndicationTimeline.create("csv");
    timeline.append("heading", 0, 1000, 359);
    timeline.append("heading", 100, 1100, 1);
    timeline.append("roll", 0, 1000, 179);
    timeline.append("roll", 100, 1100, -179);
    timeline.append("rel", 0, 1000, 90);
    timeline.append("rel", 75, 0, null);
    timeline.append("rel", 75, 1075, 0);
    const snapshot = { fields: { heading: { valid: true, value: 359 }, roll: { valid: true, value: 179 },
      altitude: { valid: true, value: 90 } } };
    const { fields } = timeline.project(snapshot, "rel", 50);
    assert.equal(fields.heading.value, 0);
    assert.equal(fields.roll.value, -180);
    assert.equal(fields.altitude.value, 90);
  });
  await check("CSV v5 reproduce el GPS registrado y permite volver al simulador", async () => {
    const usb = {};
    const h = harness({ usb });
    await h.ids["mode-usb"].click();
    await h.ids["usb-connect"].click();
    await h.ids["mode-csv"].click();
    assert.equal(usb.opened, false);
    h.ids["csv-file"].files = [{ name: "sixpack_log_v5.csv", text: async () => v5 }];
    await h.ids["csv-file"].dispatch("change");
    h.flush();
    assert.equal(h.ids["usb-gps-fix"].textContent, "Sin publicación GPS vigente");
    assert.equal(h.ids["csv-quality"].hidden, false);
    assert.match(h.ids["csv-coverage"].textContent, /^100\s*%/);
    await h.ids["csv-play"].click();
    h.advance(5);
    assert.equal(h.ids["usb-gps-fix"].textContent, "NMEA · Sin posición");
    assert.equal(h.ids["gps-satellites"].textContent, "4");
    h.advance(5);
    assert.equal(h.ids["usb-gps-fix"].textContent, "NMEA · Posición válida");
    assert.equal(h.ids["gps-course"].textContent, "123.5°");
    assert.equal(h.ids["gps-diagnostics"].hidden, true);
    assert.equal(h.drawn.airspeed.valid, false);
    assert.ok(Math.abs(h.drawn.groundSpeed.value - 5.2 * 3600 / 1852) < 1e-9);
    assert.ok(h.drawn.altitude.value > 1516.526 / 0.3048 && h.drawn.altitude.value < 1516.725 / 0.3048);
    await h.ids["csv-restart"].click();
    h.flush();
    assert.equal(h.ids["gps-latitude"].textContent, "—");
    await h.ids["mode-sil"].click();
    h.flush();
    assert.equal(h.ids["speed-code"].textContent, "ASI");
  });

  await check("CSV v5 calcula el VSI con filas cada 5 ms y respeta huecos y filas incompletas", () => {
    const h = harness();
    const [header, , , valid] = v5.trimEnd().split(/\r?\n/);
    const columns = header.split(",");
    const rows = [header];
    const fixture = valid.split(",");
    for (const i of [...Array.from({ length: 121 }, (_, index) => index), 750]) {
      const row = [...fixture];
      for (const [name, value] of Object.entries({
        time_us: 13_000_000 + 5000 * i, sequence: i + 1,
        bmp_sequence: i + 1, bmp_age_us: 0, estimated_altitude_m: 1500 + i * 0.01,
        imu_sequence: i + 1, imu_age_us: 0,
        gps_sequence: 1 + Math.floor(i / 40), gps_age_ms: (i % 40) * 5
      })) row[columns.indexOf(name)] = value;
      rows.push(row.join(","));
    }
    const replay = h.context.window.SixPackCsvReplay.create([...rows, "5,170"].join("\n"), () => 0);
    assert.equal(replay.rowCount, 122);
    assert.equal(replay.incompleteTail, true);
    replay.seek(0.6);
    const validSnapshot = replay.read("rel").snapshot;
    assert.ok(Math.abs(validSnapshot.verticalSpeedFpm - 2 * 60 / 0.3048) < 1e-5);
    assert.notEqual(validSnapshot.fields.heading.value, validSnapshot.gps.fix.courseDeg);
    replay.seek(3.2);
    const { snapshot: gap, gap: missingRows } = replay.read();
    assert.equal(gap.fields.altitude.valid, false);
    assert.equal(gap.fields.pitch.valid, false);
    assert.equal(gap.fields.groundSpeed.valid, false);
    assert.equal(missingRows.slots, 629);
    assert.equal(replay.quality.slots, 751);
    replay.seek(0);
    assert.equal(replay.read().snapshot.verticalSpeedFpm, null);
    assert.throws(() => h.context.window.SixPackCsvReplay.create("format_version,time_us\n4,10", () => 0), /CSV v5/);
  });

  await check("CSV corta toda fila sin terminador y conserva los filtros al saltar", async () => {
    const h = harness();
    const builder = h.context.window.SixPackCsvReplay;
    const [header, , , valid] = v5.trimEnd().split(/\r?\n/);
    const columns = header.split(",");
    const lines = [header];
    for (let i = 0; i <= 2200; i += 1) {
      const row = valid.split(",");
      for (const [name, value] of Object.entries({
        time_us: 15_000_000 + 5000 * i, sequence: i + 5,
        bmp_sequence: i + 1, bmp_age_us: 1, estimated_altitude_m: 1515 + i * 0.01,
        imu_sequence: i + 1, imu_age_us: 0, imu_gz_mdeg_s: -2000,
        gps_sequence: 1 + Math.floor(i / 20), gps_age_ms: (i % 20) * 5,
        gps_speed_mm_s: 5000 + i, sd_rows_dropped: 3, schedule_rows_missed: 4,
        bmp_events_overrun: 5, bmi_errors: 6
      })) row[columns.indexOf(name)] = value;
      lines.push(row.join(","));
    }
    const torn = lines.slice(0, -1).concat(lines.at(-1).slice(0, -1)).join("\r\n");
    let yields = 0;
    let now = 0;
    const replay = await builder.createAsync(torn, () => now, async () => { yields += 1; });
    assert.ok(yields > 0);
    assert.equal(replay.incompleteTail, true);
    assert.equal(replay.rowCount, 2200);
    assert.deepEqual({ ...replay.quality }, { slots: 2200, dropped: 3, missed: 4, bmpOverruns: 5, bmiErrors: 6 });

    replay.play();
    now = 7500;
    const expected = replay.read().snapshot;
    replay.seek(10.9);
    replay.read();
    replay.seek(7.5);
    assert.deepEqual(replay.read().snapshot, expected);
    replay.seek(0);
    replay.read();
    replay.seek(7.5);
    assert.deepEqual(replay.read().snapshot, expected);
  });
  await check("CSV v6 comparte el rumbo calibrado de USB y lo recupera al saltar", async () => {
    const h = harness({ useInstalledCalibration: true });
    const { SixPackCsvReplay, SixPackUsbTelemetry } = h.context.window;
    const live = SixPackUsbTelemetry.createTelemetry();
    const decoder = SixPackUsbTelemetry.createDecoder();
    const [headerV5, , , template] = v5.trimEnd().split(/\r?\n/);
    const header = `${headerV5},imu_time_ms,mag_sequence,mag_time_ms,mag_age_ms,mag_valid,mag_model,mag_error,` +
      "mag_bx_lsb,mag_by_lsb,mag_bz_lsb";
    const columns = header.split(",");
    const lines = [header];
    const expected = new Map();
    const times = [...Array.from({ length: 40 }, (_, i) => i * 5),
      ...Array.from({ length: 117 }, (_, i) => 200 + i * 50)];
    const boardTime = time => (0xffffff00 + time) >>> 0;
    let magSeq = 0, magTime = 0;
    for (const time of times) {
      const imuTime = Math.floor(time / 50) * 50;
      const imu = { imu: 1, seq: imuTime / 50 + 1, ms: boardTime(imuTime), age_ms: time - imuTime,
        ok: 1, state: 2, addr: 0x69, id: 0xd1, err: 0, errors: 0, drops: 0,
        a_mm_s2: [0, 0, 9807], g_mdps: [0, 0, -2000], sat: 0 };
      if (time % 100 === 0 && (time < 4600 || time >= 5500)) {
        magSeq += 1;
        magTime = Math.max(time - 20, 0);
      }
      const magAge = time - magTime;
      const magOk = Number(magAge < 250);
      const mag = { mag: 1, seq: magSeq, ms: boardTime(magTime), age_ms: magOk ? magAge : -1,
        ok: magOk, model: 1, err: 0, errors: 0, drops: 0, b_lsb: magOk ? [12000, -900, 3100] : null };
      for (const frame of [imu, mag]) live.ingest(decoder.decodeLine(JSON.stringify(frame)), time);
      if (time % 50 === 0) expected.set(time, live.read(time));

      const cells = template.split(",");
      for (const [name, value] of Object.entries({
        format_version: 6, time_us: 13_000_000 + time * 1000, sequence: 1 + time / 5,
        imu_sequence: imu.seq, imu_time_ms: imu.ms, imu_age_us: imu.age_ms * 1000, imu_valid: 1,
        imu_ax_mm_s2: 0, imu_ay_mm_s2: 0, imu_az_mm_s2: 9807, imu_gx_mdeg_s: 0,
        imu_gy_mdeg_s: 0, imu_gz_mdeg_s: -2000, imu_saturated_axes: 0,
        mag_sequence: mag.seq, mag_time_ms: mag.ms, mag_age_ms: mag.age_ms,
        mag_valid: mag.ok, mag_model: mag.model, mag_error: mag.err,
        mag_bx_lsb: mag.b_lsb?.[0] ?? "", mag_by_lsb: mag.b_lsb?.[1] ?? "", mag_bz_lsb: mag.b_lsb?.[2] ?? ""
      })) cells[columns.indexOf(name)] = value;
      lines.push(cells.join(","));
    }
    const csv = [...lines, ""].join("\r\n");
    let clock = 0;
    const replay = SixPackCsvReplay.create(csv, () => clock);
    assert.equal(replay.version, 6);
    const readings = new Map();
    replay.play();
    for (const [time, liveReading] of expected) {
      clock = time;
      const { snapshot } = replay.read();
      readings.set(time, snapshot);
      assert.deepEqual(snapshot.fields.heading, liveReading.fields.heading, `Rumbo a ${time} ms`);
      assert.equal(snapshot.magnetometer?.planarHeadingDeg ?? null, liveReading.magnetometer?.planarHeadingDeg ?? null);
    }
    assert.equal(readings.get(100).fields.heading.reference, "relative");
    assert.equal(readings.get(200).fields.heading.reference, "magnetic");
    assert.equal(readings.get(5100).fields.heading.reference, "gyro");
    assert.equal(readings.get(5500).fields.heading.reference, "magnetic");
    replay.seek(0);
    replay.read();
    replay.seek(5.1);
    assert.deepEqual(replay.read().snapshot, readings.get(5100));

    await h.ids["mode-csv"].click();
    h.ids["csv-file"].files = [{ name: "rumbo-v6.csv", text: async () => csv }];
    await h.ids["csv-file"].dispatch("change");
    h.ids["csv-progress"].value = .2;
    await h.ids["csv-progress"].dispatch("change");
    h.flush();
    assert.equal(h.ids["topbar-rate"].textContent, "CSV V6");
    assert.equal(h.ids["usb-mag-reading"].hidden, false);
    assert.match(h.ids["usb-hi-note"].textContent, /Calibración de banco/);
    assert.equal(h.drawn.heading.reference, "magnetic");

    const invalidMag = lines[1].split(",");
    invalidMag[columns.indexOf("mag_age_ms")] = -1;
    assert.throws(() => SixPackCsvReplay.create([header, invalidMag.join(","), ""].join("\n"), () => 0),
      /Línea 2: Validez magnética incoherente/);
  });
  return { passed: passed.length, tests: passed };
}

module.exports = { run };
if (require.main === module) run().then(result => console.log(JSON.stringify(result, null, 2)));
