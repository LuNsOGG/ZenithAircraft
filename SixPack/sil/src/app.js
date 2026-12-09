"use strict";

(() => {
  const form = document.getElementById("flight-form");
  const status = document.getElementById("system-status");
  const scenarioStatus = document.getElementById("scenario-status");
  const scenarioButtons = [...document.querySelectorAll("[data-scenario]")];
  const signalButtons = [...document.querySelectorAll("[data-signal]")];
  const systemButtons = [...document.querySelectorAll("[data-system]")];
  const dynamicProfile = document.getElementById("dynamic-profile");
  const dynamicStart = document.getElementById("dynamic-start");
  const dynamicPause = document.getElementById("dynamic-pause");
  const dynamicRestart = document.getElementById("dynamic-restart");
  const dynamicProgress = document.getElementById("dynamic-progress");
  const dynamicStatus = document.getElementById("dynamic-status");
  const dynamicTime = document.getElementById("dynamic-time");
  const dynamicSpeed = document.getElementById("dynamic-speed");
  const sourceLabel = document.getElementById("source-label");
  const topbarSource = document.getElementById("topbar-source");
  const topbarRate = document.getElementById("topbar-rate");
  const presentationToggle = document.getElementById("presentation-toggle");
  const presentationPause = document.getElementById("presentation-pause");
  const fullscreenButton = document.getElementById("fullscreen-button");
  const speedCard = document.getElementById("speed-card");
  const speedCode = document.getElementById("speed-code");
  const speedTitle = document.getElementById("speed-title");
  const verificationRows = document.getElementById("verification-rows");
  const verificationStatus = document.getElementById("verification-status");
  const logBody = document.getElementById("log-rows");
  const logEmpty = document.getElementById("log-empty");
  const logMessage = document.getElementById("log-message");
  const storageKey = "sixpack-sil-tests-v1";
  const COURSE_MIN_SPEED_MPS = 1;
  const keys = Object.keys(window.SixPackState.limits);
  const fieldMeta = {
    airspeed: ["Velocidad indicada", "kt"], pitch: ["Cabeceo", "°"], roll: ["Alabeo", "°"],
    altitude: ["Altitud", "ft"], heading: ["Rumbo", "°"], turnRate: ["Velocidad de viraje", "°/s"],
    verticalSpeed: ["Velocidad vertical", "ft/min"], slip: ["Deslizamiento", ""]
  };
  const signalLoss = Object.fromEntries(keys.map(key => [key, false]));
  const systemLoss = { pitot: false, static: false };
  const scenarios = {
    level: { label: "Vuelo nivelado", values: { airspeed: 100, altitude: 3500, verticalSpeed: 0, pitch: 0, roll: 0, heading: 90, turnRate: 0, slip: 0 } },
    climb: { label: "Ascenso", values: { airspeed: 85, altitude: 3500, verticalSpeed: 800, pitch: 8, roll: 0, heading: 90, turnRate: 0, slip: 0 } },
    turn: { label: "Viraje", values: { airspeed: 100, altitude: 3500, verticalSpeed: 0, pitch: 0, roll: 20, heading: 135, turnRate: 3, slip: 0 } },
    descent: { label: "Descenso", values: { airspeed: 105, altitude: 3500, verticalSpeed: -700, pitch: -5, roll: 0, heading: 90, turnRate: 0, slip: 0 } }
  };
  const canvases = {
    asi: document.getElementById("gauge-asi"),
    ai: document.getElementById("gauge-ai"),
    alt: document.getElementById("gauge-alt"),
    tc: document.getElementById("gauge-tc"),
    hi: document.getElementById("gauge-hi"),
    vsi: document.getElementById("gauge-vsi")
  };
  const reducedMotion = window.matchMedia?.("(prefers-reduced-motion: reduce)");
  let selectedScenario = null;
  let targetSnapshot = null;
  let targetSignature = "";
  let shownFields = null;
  const shownValues = {};
  let framePending = null;
  let snapNextFrame = false;
  let previousFrameTime = 0;
  let tests = [];
  let storageAvailable = true;
  const playback = window.SixPackPlayback.create(window.SixPackDynamics.profiles[dynamicProfile.value].duration, () => window.performance.now());
  const dynamic = { ...playback.read(), name: dynamicProfile.value, notice: "Listo para iniciar" };
  let presentation = false;
  let presentationScroll = 0;
  const usbUi = Object.fromEntries(Object.entries({
    silButton: "mode-sil", usbButton: "mode-usb", controls: "usb-controls", charts: "usb-charts",
    connect: "usb-connect", disconnect: "usb-disconnect", connection: "usb-connection",
    sensors: "sensor-controls", altitude: "usb-altitude-mode", barometer: "usb-bmp-status", imu: "usb-imu-status",
    heading: "usb-hi-note"
  }).map(([key, id]) => [key, document.getElementById(id)]));
  const csvUi = Object.fromEntries(Object.entries({
    button: "mode-csv", controls: "csv-controls", file: "csv-file", status: "csv-status",
    play: "csv-play", restart: "csv-restart", progress: "csv-progress", time: "csv-time",
    quality: "csv-quality", coverage: "csv-coverage", dropped: "csv-dropped", missed: "csv-missed",
    bmpOverruns: "csv-bmp-overruns", bmiErrors: "csv-bmi-errors", gap: "csv-gap"
  }).map(([key, id]) => [key, document.getElementById(id)]));
  const gpsUi = Object.fromEntries(Object.entries({
    panel: "usb-gps", status: "usb-gps-fix", latitude: "gps-latitude", longitude: "gps-longitude",
    altitude: "gps-altitude", speed: "gps-speed", utc: "gps-utc", satellites: "gps-satellites", hdop: "gps-hdop",
    course: "gps-course", needle: "gps-needle", courseNote: "gps-course-note", diagnostics: "gps-diagnostics",
    magnetometer: "usb-mag-reading", magneticHeading: "usb-mag-heading"
  }).map(([key, id]) => [key, document.getElementById(id)]));
  const silSections = ["sil-controls", "sil-verification", "sil-log"].map(id => document.getElementById(id));
  const usbNotes = [document.getElementById("usb-asi-note"), usbUi.heading];
  const headingNotes = {
    relative: "Guiñada relativa · Buscando referencia magnética",
    magnetic: "Rumbo magnético fusionado · Preliminar",
    gyro: "Por giro · Referencia magnética sin actualizar"
  };
  const usbTimeline = window.SixPackIndicationTimeline.create("usb");
  const usbTelemetry = window.SixPackUsbTelemetry.createTelemetry("usb", usbTimeline.append);
  const emptyCsvTelemetry = window.SixPackUsbTelemetry.createTelemetry("csv");
  const usbCharts = window.SixPackUsbCharts.create();
  const usbAvailable = window.SixPackUsbSerial.isUsbSerialAvailable();
  let usbDecoder = window.SixPackUsbTelemetry.createDecoder();
  let mode = "sil";
  let usbState = "disconnected";
  let csvPlayback = null;
  let csvLoading = false;
  let csvSeeking = false;
  let csvAnimating = false;
  const usbSerial = new window.SixPackUsbSerial.UsbSerialSource({ onLine: receiveUsbLine, onDisconnect: loseUsbConnection });

  // Esta función es el único punto de entrada de datos para el tablero.
  function acceptSnapshot(snapshot) {
    const signature = Object.entries(snapshot.fields)
      .map(([key, field]) => `${key}:${field.valid}:${field.value}:${field.retained}:${field.reference}:${field.calibrated}:${field.reason || field.error}`)
      .concat(snapshot.source).join("|");
    targetSnapshot = snapshot;
    if (signature === targetSignature) return;
    targetSignature = signature;
    if (snapshot.source === "usb" || snapshot.source === "csv") {
      requestFrame();
      return;
    }
    let inputErrors = 0;
    let missingSignals = 0;
    for (const [key, field] of Object.entries(snapshot.fields)) {
      const input = form.elements.namedItem(key);
      const message = input.parentElement.querySelector(".field-error");
      input.setAttribute("aria-invalid", String(!field.valid && field.reason !== "signal"));
      message.textContent = field.error;
      if (field.reason === "signal") missingSignals += 1;
      else if (!field.valid) inputErrors += 1;
    }
    const notices = [];
    if (missingSignals) notices.push(`${missingSignals} SIN SEÑAL`);
    if (inputErrors) notices.push(`${inputErrors} ENTRADA${inputErrors === 1 ? "" : "S"} INVÁLIDA${inputErrors === 1 ? "" : "S"}`);
    status.textContent = notices.length ? notices.join(" · ") : "DATOS VÁLIDOS";
    status.classList.toggle("status-error", notices.length > 0);
    requestFrame();
  }

  function updateFromManual() {
    if (mode !== "sil") return;
    const source = dynamic.state === "idle" ? "manual" : "dynamic";
    acceptSnapshot(window.SixPackState.readManual(form, effectiveLoss(), source));
  }

  function effectiveLoss() {
    return window.SixPackState.resolveSignalLoss(signalLoss, systemLoss);
  }

  function requestFrame() {
    if (framePending !== null) return;
    framePending = window.requestAnimationFrame(drawFrame);
  }

  function renderNow(snap = false) {
    if (framePending !== null) window.cancelAnimationFrame(framePending);
    framePending = null;
    snapNextFrame = snap;
    drawFrame(window.performance.now());
  }

  function drawFrame(time) {
    framePending = null;
    if (!targetSnapshot) return;
    const elapsed = previousFrameTime ? Math.min(Math.max(time - previousFrameTime, 0), 100) : 16;
    previousFrameTime = time;
    const responseTime = dynamic.state === "playing" ? 90 : 220;
    const fraction = snapNextFrame || mode !== "sil" || reducedMotion?.matches || dynamic.state === "paused"
      ? 1 : 1 - Math.exp(-elapsed / responseTime);
    snapNextFrame = false;
    let moving = false;
    const display = {};
    for (const [key, target] of Object.entries(targetSnapshot.fields)) {
      if (!target.valid) {
        display[key] = target;
        continue;
      }
      const current = Number.isFinite(shownValues[key]) ? shownValues[key] : target.value;
      const next = window.SixPackState.approach(current, target.value, key, fraction);
      if (next.moving) moving = true;
      shownValues[key] = next.value;
      display[key] = { ...target, value: shownValues[key] };
    }
    shownFields = display;
    window.SixPackInstruments.renderAll(canvases, display, targetSnapshot.source);
    if (moving) requestFrame();
    else previousFrameTime = 0;
  }

  function updateScenarioButtons() {
    for (const button of scenarioButtons) {
      button.setAttribute("aria-pressed", String(button.dataset.scenario === selectedScenario));
    }
    scenarioStatus.textContent = selectedScenario
      ? `Escenario: ${scenarios[selectedScenario].label}`
      : dynamic.state !== "idle" ? `Secuencia: ${window.SixPackDynamics.profiles[dynamic.name].label}` : "Edición manual";
  }

  function updateSignalButtons() {
    const resolved = effectiveLoss();
    const fromSystems = window.SixPackState.resolveSignalLoss({}, systemLoss);
    for (const button of signalButtons) {
      const key = button.dataset.signal;
      const lost = resolved[key];
      button.setAttribute("aria-pressed", String(lost));
      button.disabled = fromSystems[key];
      button.textContent = fromSystems[key] ? "Sistema" : lost ? "Sin señal" : "Señal OK";
      button.setAttribute("aria-label", fromSystems[key] ? `Señal de ${fieldMeta[key][0]} afectada por una falla de sistema`
        : `${lost ? "Restablecer" : "Cortar"} señal de ${fieldMeta[key][0]}`);
      form.elements.namedItem(key).disabled = lost;
    }
    for (const button of systemButtons) {
      const name = button.dataset.system;
      button.setAttribute("aria-pressed", String(systemLoss[name]));
      button.textContent = `${window.SixPackState.faultSystems[name].label}: ${systemLoss[name] ? "FALLA" : "OK"}`;
    }
  }

  function restoreSignals() {
    for (const key of keys) signalLoss[key] = false;
    for (const name of Object.keys(systemLoss)) systemLoss[name] = false;
    updateSignalButtons();
    updateFromManual();
  }

  function updateDynamicUi() {
    const profile = window.SixPackDynamics.profiles[dynamicProfile.value];
    dynamicProgress.max = profile.duration;
    dynamicProgress.value = dynamic.elapsed;
    const stateText = {
      idle: dynamic.notice,
      playing: "En curso",
      paused: "En pausa",
      finished: "Finalizada"
    }[dynamic.state];
    dynamicTime.textContent = `${dynamic.elapsed.toFixed(1)} / ${profile.duration} s`;
    dynamicProgress.setAttribute("aria-valuetext", `${dynamic.elapsed.toFixed(1)} de ${profile.duration} segundos`);
    if (dynamicStatus.textContent !== stateText) dynamicStatus.textContent = stateText;
    dynamicStart.textContent = dynamic.state === "paused" ? "Continuar" : dynamic.state === "finished" ? "Iniciar de nuevo" : "Iniciar";
    dynamicStart.disabled = dynamic.state === "playing";
    dynamicPause.disabled = dynamic.state !== "playing";
    sourceLabel.textContent = mode === "usb" ? "FUENTE: USB CDC" : mode === "csv" ? "FUENTE: REGISTRO SD"
      : dynamic.state === "idle" ? "FUENTE: MANUAL" : "FUENTE: SECUENCIA DINÁMICA";
    topbarSource.textContent = mode === "usb" ? "USB EN VIVO" : mode === "csv" ? "REGISTRO SD"
      : dynamic.state === "idle" ? "ENTRADA MANUAL" : "SECUENCIA DINÁMICA";
    const csvRate = csvPlayback ? `CSV V${csvPlayback.version}` : "CSV";
    topbarRate.textContent = mode === "usb" ? "CDC · 20/10 Hz NOMINALES" : mode === "csv" ? csvRate : "MUESTREO 10 Hz";
    presentationPause.hidden = !presentation || mode !== "sil" || !["playing", "paused"].includes(dynamic.state);
    presentationPause.textContent = dynamic.state === "playing" ? "Pausar" : "Continuar";
    updateScenarioButtons();
  }

  function updateText(element, text) {
    if (element.textContent !== text) element.textContent = text;
  }

  function setUsbState(state, message) {
    usbState = state;
    const busy = state === "connecting" || state === "disconnecting";
    usbUi.connect.disabled = !usbAvailable || busy || state === "connected";
    usbUi.disconnect.disabled = state !== "connected";
    usbUi.silButton.disabled = busy;
    csvUi.button.disabled = busy;
    updateText(usbUi.connection, message);
  }

  const bearingText = tenths => tenths == null ? "—" : `${((tenths % 3600) / 10).toFixed(1)}°`;

  function renderGps(gps, magnetometer) {
    const fix = gps?.fix;
    const hasPosition = fix?.latitudeDeg != null;
    const fixed = (value, digits, unit = "") => value == null ? "—" : `${value.toFixed(digits)}${unit}`;
    const absent = mode === "csv" ? "Sin publicación GPS vigente" : "Sin trama GPS reciente";
    const missingNavigation = mode === "csv" || !gps ? absent : "UART · sin navegación reciente";
    updateText(gpsUi.status, gps?.protocol ? `${gps.protocol} · ${hasPosition ? "Posición válida" : "Sin posición"}`
      : missingNavigation);
    gpsUi.status.classList.toggle("has-fix", hasPosition);
    updateText(gpsUi.latitude, fixed(fix?.latitudeDeg, 7, "°"));
    updateText(gpsUi.longitude, fixed(fix?.longitudeDeg, 7, "°"));
    updateText(gpsUi.altitude, fixed(fix?.altitudeMslM, 2, " m"));
    updateText(gpsUi.speed, fixed(fix?.speedMps, 2, " m/s"));
    updateText(gpsUi.utc, fix?.utcMs == null ? "—" : new Date(fix.utcMs).toISOString().slice(11, 23));
    updateText(gpsUi.satellites, fix?.satellites == null ? "—" : String(fix.satellites));
    updateText(gpsUi.hdop, fixed(fix?.hdop, 2));

    const speed = fix?.speedMps;
    const course = speed >= COURSE_MIN_SPEED_MPS ? fix.courseDeg : null;
    gpsUi.needle.hidden = course == null;
    if (course != null) gpsUi.needle.setAttribute("style", `transform: rotate(${course}deg)`);
    updateText(gpsUi.course, bearingText(course == null ? null : Math.round(course * 10)));
    updateText(gpsUi.courseNote, course != null ? "Norte verdadero" : speed != null && speed < COURSE_MIN_SPEED_MPS
      ? `Velocidad inferior a ${COURSE_MIN_SPEED_MPS} m/s` : "Curso sin determinar");
    gpsUi.magnetometer.hidden = mode !== "usb" && csvPlayback?.version !== 6;
    const heading = magnetometer?.planarHeadingDeg;
    updateText(gpsUi.magneticHeading, bearingText(heading == null ? null : Math.round(heading * 10)));

    const link = gps?.diagnostics;
    gpsUi.diagnostics.hidden = !link;
    if (link) {
      updateText(gpsUi.diagnostics, `${link.baud} bit/s · RX ${link.receivedBytes} B · UART ${link.uartErrors} errores / ${link.lostBytes} descartados · Tramas erróneas ${link.badPackets} · Descartes USB ${link.usbDrops}`);
    }
  }

  function renderSensors(snapshot) {
    acceptSnapshot(snapshot);
    const { bmp388, bmi160, attitude, fields } = snapshot;
    const missing = mode === "csv" ? "Sin muestra vigente" : "Sin trama reciente";
    const barometerStatus = bmp388
      ? `Estándar ${bmp388.asl_ok ? "válida" : "sin dato"} · Relativa ${bmp388.rel_ok ? "válida" : "sin dato"}` : missing;
    const imuStatus = bmi160?.ok
      ? bmi160.sat ? "Saturación de ejes" : attitude?.gyroOnly ? "Actitud por giro" : attitude ? "Actitud disponible" : "Estimando actitud"
      : bmi160 ? "Muestra inválida" : missing;
    updateText(usbUi.barometer, fields.altitude.retained || fields.verticalSpeed.retained ? "Última lectura retenida" : barometerStatus);
    updateText(usbUi.imu, fields.pitch.retained || fields.turnRate.retained || fields.slip.retained ? "Última lectura retenida" : imuStatus);
    const heading = fields.heading;
    const referenceNote = heading.reference === "magnetic" && heading.calibrated
      ? "Rumbo magnético fusionado · Calibración de banco" : headingNotes[heading.reference ?? "relative"];
    const headingNote = mode === "csv" && csvPlayback?.version !== 6 ? "Guiñada relativa · Con deriva"
      : heading.retained ? "Último rumbo retenido"
      : heading.valid ? referenceNote : "Esperando rumbo del BMI160";
    updateText(usbUi.heading, headingNote);
    if (!presentation) renderGps(snapshot.gps, snapshot.magnetometer);
  }

  function refreshUsb() {
    if (mode !== "usb") return;
    const now = window.performance.now();
    const altitudeMode = usbUi.altitude.value;
    const raw = usbTelemetry.read(now, altitudeMode);
    const snapshot = usbTimeline.project(raw, altitudeMode, now);
    renderSensors(snapshot);
    const ready = snapshot.fields.altitude.valid && snapshot.fields.pitch.valid;
    const retained = Object.values(snapshot.fields).some(field => field.retained);
    const dataStatus = usbState === "connected" ? (retained ? "LECTURAS RETENIDAS"
      : ready ? "TELEMETRÍA EN VIVO" : "TELEMETRÍA INCOMPLETA") : {
      disconnected: "USB SIN CONEXIÓN", connecting: "CONECTANDO USB", disconnecting: "CERRANDO USB"
    }[usbState];
    updateText(status, dataStatus);
    status.classList.toggle("status-error", retained || !ready);
    if (!presentation) usbCharts.render(raw, now);
  }

  function refreshCsv() {
    if (mode !== "csv") return;
    const reading = csvPlayback?.read(usbUi.altitude.value);
    renderSensors(reading?.snapshot ?? emptyCsvTelemetry.read(0, usbUi.altitude.value));
    const state = reading?.state;
    csvAnimating = state === "playing";
    const playable = Boolean(reading?.duration) && !csvLoading;
    csvUi.play.disabled = csvUi.restart.disabled = csvUi.progress.disabled = !playable;
    updateText(csvUi.play, state === "playing" ? "Pausar" : "Reproducir");
    csvUi.progress.max = String(reading?.duration ?? 0);
    if (!csvSeeking) csvUi.progress.value = String(reading?.elapsed ?? 0);
    updateText(csvUi.time, reading ? `${reading.elapsed.toFixed(2)} / ${reading.duration.toFixed(2)} s` : "—");
    const stateLabel = { idle: "CSV LISTO", playing: "REPRODUCIENDO CSV", paused: "CSV EN PAUSA", finished: "FIN DEL REGISTRO" };
    updateText(status, csvLoading ? "LEYENDO CSV" : state ? stateLabel[state] : "SELECCIONA UN CSV");
    status.classList.toggle("status-error", !reading && !csvLoading);
    const gap = reading?.gap;
    csvUi.gap.hidden = !gap;
    if (gap) {
      const seconds = (gap.durationMs / 1000).toLocaleString("es-MX", { maximumFractionDigits: 3 });
      updateText(csvUi.gap, `Hueco de ${seconds} s entre filas · ${gap.slots.toLocaleString("es-MX")} intervalos sin fila`);
    }
  }

  async function loadCsv() {
    const file = csvUi.file.files?.[0];
    if (!file || csvLoading) return;
    csvPlayback?.pause();
    csvSeeking = false;
    csvLoading = true;
    csvUi.file.disabled = true;
    csvUi.quality.hidden = true;
    updateText(csvUi.status, `Leyendo ${file.name}…`);
    refreshCsv();
    try {
      csvPlayback = await window.SixPackCsvReplay.createAsync(await file.text(), () => window.performance.now(),
        () => new Promise(resolve => window.setTimeout(resolve, 0)));
      const tail = csvPlayback.incompleteTail ? " · última fila incompleta omitida" : "";
      updateText(csvUi.status, `${file.name} · ${csvPlayback.rowCount.toLocaleString("es-MX")} filas${tail}`);
      const { quality, rowCount } = csvPlayback;
      const coverage = (rowCount / quality.slots).toLocaleString("es-MX", { style: "percent", maximumFractionDigits: 1 });
      updateText(csvUi.coverage, `${coverage} de los intervalos tienen fila en este CSV.`);
      for (const key of ["dropped", "missed", "bmpOverruns", "bmiErrors"]) {
        updateText(csvUi[key], quality[key].toLocaleString("es-MX"));
      }
      csvUi.quality.hidden = false;
    } catch (error) {
      csvPlayback = null;
      updateText(csvUi.status, error.message);
    } finally {
      csvLoading = false;
      csvUi.file.disabled = false;
      csvUi.file.value = "";
      updateDynamicUi();
      refreshCsv();
    }
  }

  function receiveUsbLine(line) {
    if (mode !== "usb" || !["connecting", "connected"].includes(usbState)) return;
    const frame = usbDecoder.decodeLine(line);
    if (!frame) return;
    const now = window.performance.now();
    usbTelemetry.ingest(frame, now);
    usbCharts.record(frame.kind, usbTelemetry.read(now, usbUi.altitude.value), now);
  }

  function loseUsbConnection() {
    resetUsbReadings();
    setUsbState("disconnected", "Se perdió la conexión. Vuelve a conectar la placa.");
    refreshUsb();
  }

  function resetUsbReadings() {
    usbTelemetry.reset();
    usbTimeline.reset();
  }

  async function connectUsb() {
    if (mode !== "usb" || !usbAvailable || usbState !== "disconnected") return;
    resetUsbReadings();
    usbCharts.reset();
    usbDecoder = window.SixPackUsbTelemetry.createDecoder();
    setUsbState("connecting", "Selecciona el puerto de la STM32.");
    refreshUsb();
    try {
      await usbSerial.connect();
      if (usbState === "connecting") setUsbState("connected", "Puerto CDC conectado");
    } catch (error) {
      resetUsbReadings();
      const message = error.name === "NotFoundError" ? "Selección de puerto cancelada."
        : `No se pudo abrir el puerto. Si está ocupado, cierra el otro monitor. ${error.message}`;
      setUsbState("disconnected", message);
    }
    refreshUsb();
  }

  async function disconnectUsb() {
    if (usbState !== "connected") return;
    setUsbState("disconnecting", "Cerrando el puerto CDC…");
    resetUsbReadings();
    refreshUsb();
    try {
      await usbSerial.disconnect();
      setUsbState("disconnected", "Sin conexión");
    } catch (error) {
      setUsbState("disconnected", `El puerto terminó con un error. ${error.message}`);
    }
    refreshUsb();
  }

  function setMode(nextMode) {
    if (mode === nextMode) return;
    if (nextMode !== "sil") pauseDynamic();
    if (mode === "csv") {
      csvPlayback?.pause();
      csvSeeking = false;
    }
    mode = nextMode;
    const useSensors = mode !== "sil";
    usbUi.silButton.setAttribute("aria-pressed", String(!useSensors));
    usbUi.usbButton.setAttribute("aria-pressed", String(mode === "usb"));
    csvUi.button.setAttribute("aria-pressed", String(mode === "csv"));
    usbUi.controls.hidden = usbUi.charts.hidden = mode !== "usb";
    csvUi.controls.hidden = mode !== "csv";
    usbUi.sensors.hidden = gpsUi.panel.hidden = !useSensors;
    updateText(speedCode, useSensors ? "GS" : "ASI");
    updateText(speedTitle, useSensors ? "VELOCIDAD SOBRE EL SUELO" : "VELOCIDAD AÉREA");
    speedCard.setAttribute("aria-label", useSensors ? "Velocidad sobre el suelo" : "Indicador de velocidad aérea");
    for (const section of silSections) section.hidden = useSensors;
    for (const note of usbNotes) note.hidden = !useSensors;
    updateDynamicUi();
    if (mode === "usb") refreshUsb();
    else if (mode === "csv") refreshCsv();
    else updateFromManual();
    renderNow(true);
  }

  function stopDynamic(notice = "Listo para iniciar") {
    Object.assign(dynamic, playback.reset(window.SixPackDynamics.profiles[dynamicProfile.value].duration));
    dynamic.name = dynamicProfile.value;
    dynamic.notice = notice;
    updateDynamicUi();
  }

  function applyDynamicSample(time) {
    const values = window.SixPackDynamics.sample(dynamic.name, time);
    for (const key of keys) {
      const value = key === "heading"
        ? Math.round(values[key]) % 360
        : Number(values[key].toFixed(2));
      form.elements.namedItem(key).value = String(value);
    }
    updateFromManual();
  }

  function startDynamic(restart = false) {
    const resume = dynamic.state === "paused" && !restart;
    if (dynamic.state === "playing" && !restart) return;
    dynamic.name = dynamicProfile.value;
    if (!resume) {
      playback.reset(window.SixPackDynamics.profiles[dynamic.name].duration);
      restoreSignals();
    }
    selectedScenario = null;
    Object.assign(dynamic, playback.play());
    applyDynamicSample(dynamic.elapsed);
    updateDynamicUi();
  }

  function tickDynamic() {
    if (dynamic.state !== "playing") return;
    Object.assign(dynamic, playback.read());
    applyDynamicSample(dynamic.elapsed);
    updateDynamicUi();
  }

  function pauseDynamic() {
    if (dynamic.state !== "playing") return;
    Object.assign(dynamic, playback.pause());
    applyDynamicSample(dynamic.elapsed);
    renderNow(true);
    updateDynamicUi();
  }

  function seekDynamic() {
    dynamic.name = dynamicProfile.value;
    selectedScenario = null;
    Object.assign(dynamic, playback.seek(Number(dynamicProgress.value)));
    applyDynamicSample(dynamic.elapsed);
    renderNow(true);
    updateDynamicUi();
  }

  function changePlaybackSpeed() {
    Object.assign(dynamic, playback.setRate(Number(dynamicSpeed.value)));
    if (dynamic.state !== "idle") applyDynamicSample(dynamic.elapsed);
    updateDynamicUi();
  }

  function applyScenario(name) {
    const scenario = scenarios[name];
    if (!scenario) return;
    stopDynamic("Detenida al elegir un escenario fijo");
    for (const [key, value] of Object.entries(scenario.values)) {
      form.elements.namedItem(key).value = value;
    }
    restoreSignals();
    selectedScenario = name;
    updateSignalButtons();
    updateScenarioButtons();
    updateFromManual();
  }

  function addLogRow(entry) {
    const row = document.createElement("tr");
    const inputText = keys.map(key => `${fieldMeta[key][0]}: ${entry.inputs[key]}`).join(" · ");
    const shownText = Object.entries(entry.readouts).map(([key, value]) => `${key.toUpperCase()}: ${value}`).join(" · ");
    const comparison = entry.verification
      ? `${entry.verification.passed ? "PASÓ" : "NO PASÓ"} · Esperado: ${entry.verification.expected} · Obtenido: ${entry.verification.observed}` : "—";
    for (const content of [new Date(entry.at).toLocaleString("es-MX"), entry.condition, inputText, shownText, entry.status, comparison]) {
      const cell = document.createElement("td");
      cell.textContent = content;
      row.appendChild(cell);
    }
    logBody.appendChild(row);
    logEmpty.hidden = true;
  }

  function loadTests() {
    try {
      const stored = window.localStorage.getItem(storageKey);
      if (stored) {
        const parsed = JSON.parse(stored);
        if (!Array.isArray(parsed) || !parsed.every(item => item && Number.isFinite(Date.parse(item.at))
          && typeof item.condition === "string" && typeof item.status === "string"
          && keys.every(key => typeof item.inputs?.[key] === "string")
          && ["asi", "ai", "alt", "tc", "hi", "vsi"].every(key => typeof item.readouts?.[key] === "string"))) {
          throw new Error("Registro anterior no reconocido");
        }
        tests = parsed;
        for (const entry of tests) addLogRow(entry);
      }
    } catch {
      storageAvailable = false;
      logMessage.textContent = "No se pudo leer el almacenamiento local. Las pruebas nuevas podrán exportarse, pero no permanecerán al recargar.";
    }
  }

  function recordTest() {
    if (dynamic.state === "playing") tickDynamic();
    updateFromManual();
    renderNow();
    if (!targetSnapshot || !shownFields) return;
    const loss = effectiveLoss();
    const inputs = {};
    for (const key of keys) {
      const raw = form.elements.namedItem(key).value;
      const unit = fieldMeta[key][1];
      const entered = raw === "" ? "(vacío)" : `${raw}${unit ? ` ${unit}` : ""}`;
      inputs[key] = loss[key] ? `${entered} (sin señal)` : entered;
    }
    const entry = {
      at: new Date().toISOString(),
      condition: dynamic.state !== "idle"
        ? `Secuencia: ${window.SixPackDynamics.profiles[dynamic.name].label} (${dynamic.elapsed.toFixed(1)} s)`
        : selectedScenario ? scenarios[selectedScenario].label : "Edición manual",
      inputs,
      readouts: window.SixPackInstruments.formatReadouts(shownFields),
      status: status.textContent,
      faults: [
        ...Object.keys(systemLoss).filter(name => systemLoss[name]).map(name => window.SixPackState.faultSystems[name].label),
        ...keys.filter(key => signalLoss[key]).map(key => fieldMeta[key][0])
      ],
      playback: dynamic.state === "idle" ? null : { seconds: dynamic.elapsed, rate: dynamic.rate }
    };
    appendTests([entry]);
  }

  function appendTests(entries) {
    tests.push(...entries);
    for (const entry of entries) addLogRow(entry);
    if (storageAvailable) {
      try {
        window.localStorage.setItem(storageKey, JSON.stringify(tests));
      } catch {
        storageAvailable = false;
      }
    }
    logMessage.textContent = storageAvailable
      ? `${entries.length} registro(s) guardados en este navegador. Puedes exportar la tabla a CSV.`
      : "Los registros nuevos están sólo en esta sesión. Exporta el CSV antes de cerrar la página.";
  }

  function runVerification() {
    const results = window.SixPackVerification.run();
    const at = new Date().toISOString();
    const entries = results.map(result => {
      const row = document.createElement("tr");
      for (const content of [result.name, result.expected, result.observed, result.passed ? "PASÓ" : "NO PASÓ"]) {
        const cell = document.createElement("td");
        cell.textContent = content;
        row.appendChild(cell);
      }
      row.lastElementChild.className = result.passed ? "check-pass" : "check-fail";
      verificationRows.appendChild(row);
      const inputs = Object.fromEntries(keys.map(key => [key,
        `${result.values[key]} ${fieldMeta[key][1]}${result.loss?.[key] ? " (sin señal)" : ""}`.trim()
      ]));
      return { at, condition: `Comprobación: ${result.name}`, inputs,
        readouts: window.SixPackInstruments.formatReadouts(result.snapshot.fields),
        status: result.passed ? "PASÓ" : "NO PASÓ",
        verification: { expected: result.expected, observed: result.observed, passed: result.passed } };
    });
    appendTests(entries);
    verificationStatus.textContent = `${results.filter(result => result.passed).length} de ${results.length} comprobaciones pasaron. Resultados añadidos al registro.`;
  }

  function exportCsv() {
    if (!tests.length) {
      logMessage.textContent = "Registra al menos una prueba antes de exportar.";
      return;
    }
    const columns = ["Fecha y hora", "Condición", ...keys.map(key => `Entrada ${fieldMeta[key][0]}`), "ASI", "AI", "ALT", "TC", "HI", "VSI", "Estado", "Esperado", "Obtenido", "Resultado", "Fallas activas", "Tiempo simulado (s)", "Reproducción"];
    const quote = value => {
      let cell = String(value ?? "");
      if (/^[=+\-@\t\r]/.test(cell)) cell = `'${cell}`;
      return `"${cell.replaceAll('"', '""')}"`;
    };
    const lines = [columns.map(quote).join(",")];
    for (const entry of tests) {
      const values = [entry.at, entry.condition, ...keys.map(key => entry.inputs[key]),
        ...["asi", "ai", "alt", "tc", "hi", "vsi"].map(key => entry.readouts[key]), entry.status,
        entry.verification?.expected, entry.verification?.observed,
        entry.verification ? (entry.verification.passed ? "PASÓ" : "NO PASÓ") : "",
        Array.isArray(entry.faults) ? entry.faults.join("; ") : "", entry.playback?.seconds, entry.playback?.rate];
      lines.push(values.map(quote).join(","));
    }
    const blob = new Blob(["\uFEFF", lines.join("\r\n")], { type: "text/csv;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = `sixpack-pruebas-${new Date().toISOString().slice(0, 10)}.csv`;
    document.body.appendChild(link);
    link.click();
    link.remove();
    window.setTimeout(() => URL.revokeObjectURL(url), 1000);
    logMessage.textContent = `${tests.length} prueba${tests.length === 1 ? "" : "s"} exportada${tests.length === 1 ? "" : "s"} a CSV.`;
  }

  let ownsFullscreen = false;
  function setPresentation(enabled) {
    if (enabled === presentation) return;
    if (enabled) presentationScroll = window.scrollY;
    presentation = enabled;
    document.body.classList.toggle("presentation", enabled);
    presentationToggle.setAttribute("aria-pressed", String(enabled));
    presentationToggle.textContent = enabled ? "Volver a controles" : "Presentación";
    fullscreenButton.hidden = !enabled || typeof document.documentElement.requestFullscreen !== "function";
    if (!enabled && ownsFullscreen && document.fullscreenElement) {
      ownsFullscreen = false;
      document.exitFullscreen().catch(() => {});
    }
    window.scrollTo({ top: enabled ? 0 : presentationScroll, behavior: "auto" });
    presentationToggle.focus({ preventScroll: true });
    updateDynamicUi();
    requestFrame();
  }

  fullscreenButton.addEventListener("click", async () => {
    try {
      if (document.fullscreenElement) {
        await document.exitFullscreen();
      } else {
        ownsFullscreen = true;
        await document.documentElement.requestFullscreen();
        if (!presentation && document.fullscreenElement) await document.exitFullscreen();
      }
    } catch {
      ownsFullscreen = false;
      fullscreenButton.textContent = "Usa F11 para pantalla completa";
    }
  });
  document.addEventListener("fullscreenchange", () => {
    fullscreenButton.textContent = document.fullscreenElement ? "Salir de pantalla completa" : "Pantalla completa";
    if (!document.fullscreenElement && ownsFullscreen) {
      ownsFullscreen = false;
      setPresentation(false);
    }
    requestFrame();
  });
  document.addEventListener("keydown", event => {
    if (event.key === "Escape" && presentation) setPresentation(false);
  });
  document.addEventListener("visibilitychange", () => {
    if (document.hidden && dynamic.state === "playing") pauseDynamic();
    if (document.hidden && mode === "csv") csvPlayback?.pause();
  });
  presentationToggle.addEventListener("click", () => setPresentation(!presentation));
  presentationPause.addEventListener("click", () => dynamic.state === "playing" ? pauseDynamic() : startDynamic());

  usbUi.usbButton.addEventListener("click", () => setMode("usb"));
  usbUi.silButton.addEventListener("click", async () => {
    await disconnectUsb();
    setMode("sil");
  });
  csvUi.button.addEventListener("click", async () => {
    await disconnectUsb();
    setMode("csv");
  });
  usbUi.connect.addEventListener("click", connectUsb);
  usbUi.disconnect.addEventListener("click", disconnectUsb);
  usbUi.altitude.addEventListener("change", () => {
    refreshUsb();
    refreshCsv();
  });
  csvUi.file.addEventListener("change", loadCsv);
  csvUi.play.addEventListener("click", () => {
    if (!csvPlayback) return;
    if (csvPlayback.read(usbUi.altitude.value).state === "playing") csvPlayback.pause();
    else csvPlayback.play();
    refreshCsv();
  });
  csvUi.restart.addEventListener("click", () => {
    csvPlayback?.seek(0);
    refreshCsv();
  });
  csvUi.progress.addEventListener("input", () => { csvSeeking = true; });
  csvUi.progress.addEventListener("change", () => {
    csvSeeking = false;
    csvPlayback?.seek(Number(csvUi.progress.value));
    refreshCsv();
  });

  for (const button of scenarioButtons) button.addEventListener("click", () => applyScenario(button.dataset.scenario));
  dynamicProfile.addEventListener("change", () => stopDynamic("Listo para iniciar"));
  dynamicProgress.addEventListener("input", seekDynamic);
  dynamicSpeed.addEventListener("change", changePlaybackSpeed);
  dynamicStart.addEventListener("click", () => startDynamic());
  dynamicPause.addEventListener("click", pauseDynamic);
  dynamicRestart.addEventListener("click", () => startDynamic(true));
  for (const button of systemButtons) button.addEventListener("click", () => {
    const name = button.dataset.system;
    systemLoss[name] = !systemLoss[name];
    updateSignalButtons();
    updateFromManual();
    renderNow();
  });
  document.getElementById("restore-signals").addEventListener("click", restoreSignals);
  for (const button of signalButtons) button.addEventListener("click", () => {
    const key = button.dataset.signal;
    if (window.SixPackState.resolveSignalLoss({}, systemLoss)[key]) return;
    signalLoss[key] = !signalLoss[key];
    selectedScenario = null;
    updateSignalButtons();
    updateScenarioButtons();
    updateFromManual();
  });
  form.addEventListener("input", () => {
    if (dynamic.state !== "idle") stopDynamic("Detenida por edición manual");
    selectedScenario = null;
    updateScenarioButtons();
    updateFromManual();
  });
  form.addEventListener("submit", event => event.preventDefault());
  form.addEventListener("reset", () => {
    stopDynamic("Detenida al restablecer los valores");
    for (const key of keys) signalLoss[key] = false;
    for (const name of Object.keys(systemLoss)) systemLoss[name] = false;
    selectedScenario = null;
    updateSignalButtons();
    updateScenarioButtons();
    window.requestAnimationFrame(updateFromManual);
  });
  document.getElementById("record-button").addEventListener("click", recordTest);
  document.getElementById("export-button").addEventListener("click", exportCsv);
  document.getElementById("verify-button").addEventListener("click", runVerification);
  window.addEventListener("resize", requestFrame);
  updateSignalButtons();
  updateDynamicUi();
  setUsbState("disconnected", usbAvailable ? "Sin conexión" : "Abre el panel en Chrome o Edge de escritorio desde localhost para usar USB.");
  loadTests();
  updateFromManual();
  window.setInterval(() => {
    if (mode === "usb") refreshUsb();
    else if (mode === "csv") refreshCsv();
    else if (dynamic.state === "playing") tickDynamic();
    else updateFromManual();
  }, 100);
  window.setInterval(() => {
    const altitudeMode = usbUi.altitude.value;
    if (mode === "usb" && usbState === "connected") {
      const now = window.performance.now();
      acceptSnapshot(usbTimeline.project(usbTelemetry.read(now, altitudeMode), altitudeMode, now));
    } else if (mode === "csv" && csvAnimating) {
      acceptSnapshot(csvPlayback.read(altitudeMode).snapshot);
    }
  }, 1000 / 30);
})();
