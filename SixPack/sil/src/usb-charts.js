"use strict";

window.SixPackUsbCharts = (() => {
  const historyMs = 30_000;
  const gapMs = 500;
  const maxPoints = 1200;
  const colors = ["#80d8ce", "#f3be79", "#b7b3fc"];

  function create() {
    const charts = {};
    for (const [name, labels, minSpan, separateScales] of [
      ["altitude", ["Relativa", "Estándar"], 2, true],
      ["vsi", ["VSI"], 100, false],
      ["accel", ["X", "Y", "Z"], 10, false],
      ["gyro", ["X", "Y", "Z"], 10, false],
      ["gps-speed", ["GS"], 2, false],
      ["gps-altitude", ["GNSS"], 2, false]
    ]) {
      const canvas = document.getElementById(`usb-${name}-chart`);
      const output = document.getElementById(`usb-${name}-values`);
      charts[name] = { canvas, output, labels, minSpan, separateScales, points: [], legend: [] };
    }

    function record(kind, snapshot, now) {
      if (kind === "bmp388") {
        recordPoint(charts.altitude, now, altitudeValues(snapshot.bmp388));
        recordPoint(charts.vsi, now, [verticalSpeed(snapshot)]);
      } else if (kind === "bmi160") {
        recordPoint(charts.accel, now, imuValues(snapshot.bmi160, "a_mm_s2", 0));
        recordPoint(charts.gyro, now, imuValues(snapshot.bmi160, "g_mdps", 3));
      } else if (kind === "gps") {
        recordPoint(charts["gps-speed"], now, [snapshot.gps?.fix?.speedMps]);
        recordPoint(charts["gps-altitude"], now, [snapshot.gps?.fix?.altitudeMslM]);
      }
    }

    function render(snapshot, now) {
      const values = {
        altitude: altitudeValues(snapshot.bmp388),
        vsi: [verticalSpeed(snapshot)],
        accel: imuValues(snapshot.bmi160, "a_mm_s2", 0),
        gyro: imuValues(snapshot.bmi160, "g_mdps", 3),
        "gps-speed": [snapshot.gps?.fix?.speedMps],
        "gps-altitude": [snapshot.gps?.fix?.altitudeMslM]
      };
      for (const [name, chart] of Object.entries(charts)) {
        updateLegend(chart, values[name]);
        drawChart(chart, now);
      }
    }

    function reset() {
      for (const chart of Object.values(charts)) chart.points.length = 0;
    }

    return { record, render, reset };
  }

  function altitudeValues(frame) {
    return [frame?.rel_ok ? frame.rel : null, frame?.asl_ok ? frame.asl : null];
  }

  function verticalSpeed(snapshot) {
    return snapshot.fields.verticalSpeed.valid ? snapshot.fields.verticalSpeed.value : null;
  }

  function imuValues(frame, key, bitOffset) {
    return [0, 1, 2].map(axis => frame?.ok && !(frame.sat & (1 << (bitOffset + axis)))
      ? frame[key][axis] / 1000 : null);
  }

  function recordPoint(chart, now, values) {
    chart.points.push({ now, values });
    if (chart.points.length > maxPoints) chart.points.shift();
  }

  function updateLegend(chart, values) {
    if (!chart.legend.length) {
      chart.output.textContent = "";
      chart.legend = chart.labels.map((_, i) => {
        const item = document.createElement("span");
        item.setAttribute("style", `color: ${colors[i]}`);
        chart.output.appendChild(item);
        return item;
      });
    }
    chart.legend.forEach((item, i) => {
      const text = `${chart.labels[i]} ${Number.isFinite(values[i]) ? values[i].toFixed(1) : "—"}`;
      if (item.textContent !== text) item.textContent = text;
    });
  }

  function drawChart(chart, now) {
    const { canvas, points, minSpan, separateScales, labels } = chart;
    const start = now - historyMs;
    while (points.length && points[0].now < start) points.shift();
    const { width, height } = canvas.getBoundingClientRect();
    if (width < 130 || height < 50) return;
    const ratio = window.devicePixelRatio || 1;
    const pixelsWide = Math.round(width * ratio);
    const pixelsHigh = Math.round(height * ratio);
    if (canvas.width !== pixelsWide) canvas.width = pixelsWide;
    if (canvas.height !== pixelsHigh) canvas.height = pixelsHigh;
    const ctx = canvas.getContext("2d");
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    ctx.clearRect(0, 0, width, height);
    const plot = { left: 48, right: width - (separateScales ? 48 : 13), top: 11, bottom: height - 20 };
    const scales = Array.from({ length: separateScales ? labels.length : 1 }, () => ({ min: Infinity, max: -Infinity }));
    for (const { values } of points) {
      values.forEach((value, i) => {
        if (!Number.isFinite(value)) return;
        const scale = scales[separateScales ? i : 0];
        scale.min = Math.min(scale.min, value);
        scale.max = Math.max(scale.max, value);
      });
    }
    for (const scale of scales) {
      if (!Number.isFinite(scale.min)) continue;
      const middle = (scale.min + scale.max) / 2;
      const halfSpan = Math.max(minSpan / 2, (scale.max - scale.min) * .55);
      scale.min = middle - halfSpan;
      scale.max = middle + halfSpan;
    }

    ctx.lineWidth = 1;
    ctx.font = "10px Segoe UI, sans-serif";
    ctx.textBaseline = "middle";
    for (const fraction of [0, .5, 1]) {
      const y = plot.bottom - fraction * (plot.bottom - plot.top);
      segment(ctx, plot.left, y, plot.right, y);
      scales.forEach(({ min, max }, index) => {
        if (!Number.isFinite(min)) return;
        ctx.fillStyle = separateScales ? colors[index] : "#bbc6c5";
        ctx.textAlign = index === 0 ? "right" : "left";
        ctx.fillText((min + fraction * (max - min)).toFixed(1), index === 0 ? plot.left - 5 : plot.right + 5, y);
      });
    }
    ctx.fillStyle = "#bbc6c5";
    ctx.textAlign = "center";
    for (const seconds of [30, 20, 10, 0]) {
      const x = plot.right - seconds / 30 * (plot.right - plot.left);
      segment(ctx, x, plot.top, x, plot.bottom);
      ctx.fillText(`${seconds ? "−" : ""}${seconds} s`, x, height - 7);
    }
    labels.forEach((_, index) => {
      const { min, max } = scales[separateScales ? index : 0];
      if (!Number.isFinite(min)) return;
      ctx.strokeStyle = colors[index];
      ctx.fillStyle = colors[index];
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      let previousTime = -Infinity;
      let lastPoint = null;
      for (const { now: sampleTime, values } of points) {
        const value = values[index];
        if (!Number.isFinite(value)) {
          previousTime = -Infinity;
          lastPoint = null;
          continue;
        }
        const x = plot.left + (sampleTime - start) / historyMs * (plot.right - plot.left);
        const y = plot.bottom - (value - min) / (max - min) * (plot.bottom - plot.top);
        if (sampleTime - previousTime > gapMs) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
        previousTime = sampleTime;
        lastPoint = { x, y };
      }
      ctx.stroke();
      if (lastPoint) ctx.fillRect(lastPoint.x - 1.5, lastPoint.y - 1.5, 3, 3);
    });
  }

  function segment(ctx, x1, y1, x2, y2) {
    ctx.strokeStyle = "#404b4f";
    ctx.beginPath();
    ctx.moveTo(x1, y1);
    ctx.lineTo(x2, y2);
    ctx.stroke();
  }

  return { create };
})();
