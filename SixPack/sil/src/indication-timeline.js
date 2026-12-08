"use strict";

window.SixPackIndicationTimeline = (() => {
  const USB_DELAY_MS = 125;
  const USB_MAX_SPAN_MS = 125;
  const USB_GPS_DELAY_MS = 200;
  const USB_GPS_MAX_SPAN_MS = 250;
  const CSV_MAX_SPAN_MS = 100;
  const LIVE_HISTORY_MS = 1000;
  const LIVE_HISTORY_POINTS = 128;
  const fieldKeys = {
    groundSpeed: "groundSpeed", pitch: "pitch", roll: "roll", heading: "heading",
    turnRate: "turn", verticalSpeed: "vsi", slip: "slip"
  };

  function create(source) {
    const live = source === "usb";
    const channels = new Map();

    function append(key, timeMs, sampleMs, value) {
      if (!channels.has(key)) channels.set(key, { times: [], sampleTimes: [], values: [], lastBreak: -Infinity });
      const channel = channels.get(key);
      const { times, sampleTimes, values } = channel;
      times.push(timeMs);
      sampleTimes.push(sampleMs);
      values.push(value);
      if (value === null) channel.lastBreak = timeMs;
      if (live) {
        while (times.length > LIVE_HISTORY_POINTS || (times.length > 1 && times[1] < timeMs - LIVE_HISTORY_MS)) {
          times.shift();
          sampleTimes.shift();
          values.shift();
        }
      }
    }

    function interpolate(key, nowMs, fallback) {
      const channel = channels.get(key);
      if (!channel) return fallback;
      const { times, sampleTimes, values, lastBreak } = channel;
      const gps = key === "groundSpeed";
      const timeMs = live ? Math.max(lastBreak, nowMs - (gps ? USB_GPS_DELAY_MS : USB_DELAY_MS)) : nowMs;
      const maxSpan = live ? (gps ? USB_GPS_MAX_SPAN_MS : USB_MAX_SPAN_MS) : CSV_MAX_SPAN_MS;

      let left = -1, right = times.length;
      while (left + 1 < right) {
        const middle = Math.floor((left + right) / 2);
        if (times[middle] <= timeMs + 1e-7) left = middle;
        else right = middle;
      }
      const previous = values[left];
      const next = values[right];
      if (previous == null) return live ? (next ?? fallback) : fallback;
      if (next == null) return previous;
      const span = times[right] - times[left];
      const sampleSpan = (sampleTimes[right] - sampleTimes[left]) >>> 0;
      if (span > maxSpan || sampleSpan > maxSpan) {
        // Después de un corte largo, el primer dato de la recuperación vuelve a ser visible.
        return live && nowMs - times[left] > maxSpan ? next : previous;
      }

      const fraction = Math.max(0, (timeMs - times[left]) / span);
      if (key === "roll" || key === "heading") {
        const delta = ((next - previous + 540) % 360) - 180;
        const value = previous + delta * fraction;
        return key === "roll" ? ((value + 540) % 360) - 180 : (value + 360) % 360;
      }
      return previous + (next - previous) * fraction;
    }

    function project(snapshot, altitudeMode, nowMs) {
      const fields = { ...snapshot.fields };
      for (const [field, current] of Object.entries(fields)) {
        if (!current.valid) continue;
        const key = field === "altitude" ? (altitudeMode === "rel" ? "rel" : "asl") : fieldKeys[field];
        const value = interpolate(key, nowMs, current.value);
        if (value !== current.value) fields[field] = { ...current, value };
      }
      return { ...snapshot, fields };
    }

    return { append, project, reset: () => channels.clear() };
  }

  return { create };
})();
