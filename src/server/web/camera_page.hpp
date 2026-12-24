#pragma once

#include <string_view>

namespace ofe {

// Dedicated OBS Browser Source page for face-tracking & auto-framed camera output (/camera, /frame).
// Completely decoupled from emotion recognition; uses /video MJPEG and /api/framing/events SSE (debug only).
inline constexpr std::string_view kCameraPageHtml = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>OBS Auto-Framed Camera</title>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  html, body {
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: transparent !important;
    font-family: system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
    user-select: none;
  }
  #stage {
    position: relative;
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: transparent;
  }
  #stage.shape-circle {
    clip-path: circle(min(50vw, 50vh) at 50% 50%);
  }
  #cam {
    width: 100%;
    height: 100%;
    display: block;
    object-fit: cover;
    object-position: center center;
    background: transparent;
  }
  #cam.contain {
    object-fit: contain;
  }
  #cam.mirror {
    transform: scaleX(-1);
  }
  #debug-hud {
    position: fixed;
    left: 12px;
    top: 12px;
    padding: 6px 10px;
    border-radius: 8px;
    background: rgba(10, 12, 18, 0.78);
    color: #b8f5c8;
    font-size: 12px;
    font-family: monospace;
    line-height: 1.45;
    white-space: pre-line;
    display: none;
    pointer-events: none;
    border: 1px solid rgba(255, 255, 255, 0.14);
  }
  #debug-hud.show { display: block; }
  #minimap {
    position: fixed;
    right: 12px;
    bottom: 12px;
    width: 176px;
    height: 99px;
    border-radius: 6px;
    background: rgba(10, 12, 18, 0.78);
    border: 1px solid rgba(255, 255, 255, 0.24);
    display: none;
    pointer-events: none;
  }
  #minimap.show { display: block; }
</style>
</head>
<body>
<div id="stage">
  <img id="cam" alt="OBS Auto-Framed Camera" />
</div>
<div id="debug-hud"></div>
<canvas id="minimap" width="176" height="99"></canvas>
<script>
(() => {
  const params = new URLSearchParams(window.location.search);
  let mirrorMode = params.get("mirror") === "1";
  const containMode = params.get("fit") === "contain";
  const shape = (params.get("shape") || "").toLowerCase();
  const radiusParam = params.get("radius");
  const debugMode = params.get("debug") === "1";
  const fluidSpeed = Math.max(0.05, Math.min(5.0, parseFloat(params.get("speed") || "1.0") || 1.0));
  const fluidWobble = Math.max(0.0, Math.min(0.20, parseFloat(params.get("wobble") || "0.055") || 0.055));
  const fluidRadius = Math.max(0.20, Math.min(0.49, parseFloat(params.get("blobRadius") || "0.45") || 0.45));

  const stage = document.getElementById("stage");
  const cam = document.getElementById("cam");
  const debugHud = document.getElementById("debug-hud");
  const minimap = document.getElementById("minimap");
  const miniCtx = minimap.getContext("2d");

  if (containMode) cam.classList.add("contain");
  if (mirrorMode) cam.classList.add("mirror");
  if (shape === "circle") {
    stage.classList.add("shape-circle");
  } else if (shape === "rounded") {
    const px = Math.max(0, parseFloat(radiusParam || "24") || 24);
    stage.style.borderRadius = px + "px";
  } else if (radiusParam) {
    const px = Math.max(0, parseFloat(radiusParam) || 0);
    if (px > 0) stage.style.borderRadius = px + "px";
  }

  if (debugMode) {
    debugHud.classList.add("show");
    minimap.classList.add("show");
    debugHud.textContent = "Connecting to /video ...";
  }

  let destroyed = false;
  let streamTimer = null;
  let streamDelayMs = 500;
  let streamActive = false;

  function stopStream() {
    if (streamTimer !== null) {
      clearTimeout(streamTimer);
      streamTimer = null;
    }
    streamActive = false;
    cam.removeAttribute("src");
  }

  function startStream() {
    if (destroyed || document.hidden || streamActive) return;
    if (streamTimer !== null) {
      clearTimeout(streamTimer);
      streamTimer = null;
    }
    streamActive = true;
    cam.src = "/video?t=" + Date.now();
  }

  cam.addEventListener("load", () => {
    streamDelayMs = 500;
  });

  cam.addEventListener("error", () => {
    if (destroyed || document.hidden) return;
    streamActive = false;
    const delay = streamDelayMs;
    streamDelayMs = Math.min(3000, streamDelayMs * 2);
    if (streamTimer === null) {
      streamTimer = setTimeout(() => {
        streamTimer = null;
        startStream();
      }, delay);
    }
  });

  // Optional organic fluid clip-path (?shape=fluid)
  let fluidRaf = null;
  let fluidLastTs = performance.now();
  let fluidPhase = 0.0;
  const fluidModes = [
    { n: 2, amp: 0.44, freq: 0.72, phase: 0.3 },
    { n: 3, amp: 0.32, freq: -1.13, phase: 1.7 },
    { n: 4, amp: 0.16, freq: 1.61, phase: 3.1 },
    { n: 5, amp: 0.08, freq: -2.07, phase: 4.8 }
  ];

  function drawFluidClip(now) {
    const dt = Math.min(0.05, Math.max(0.0, (now - fluidLastTs) * 0.001));
    fluidLastTs = now;
    fluidPhase += dt * fluidSpeed;

    const sw = Math.max(1, stage.clientWidth);
    const sh = Math.max(1, stage.clientHeight);
    const r0 = Math.min(sw, sh) * fluidRadius;
    const rxPct = (r0 / sw) * 100.0;
    const ryPct = (r0 / sh) * 100.0;
    const steps = 96;
    const pts = new Array(steps);
    for (let i = 0; i < steps; i++) {
      const theta = (i / steps) * Math.PI * 2;
      let delta = 0.0;
      for (let m = 0; m < fluidModes.length; m++) {
        const md = fluidModes[m];
        delta += md.amp * Math.sin(md.n * theta + fluidPhase * md.freq + md.phase);
      }
      const scale = 1.0 + fluidWobble * delta;
      const x = 50.0 + Math.cos(theta) * rxPct * scale;
      const y = 50.0 + Math.sin(theta) * ryPct * scale;
      pts[i] = `${x.toFixed(2)}% ${y.toFixed(2)}%`;
    }
    stage.style.clipPath = `polygon(${pts.join(",")})`;

    if (!document.hidden && !destroyed) {
      fluidRaf = requestAnimationFrame(drawFluidClip);
    } else {
      fluidRaf = null;
    }
  }

  function startFluid() {
    if (shape !== "fluid" || fluidRaf !== null || destroyed || document.hidden) return;
    fluidLastTs = performance.now();
    fluidRaf = requestAnimationFrame(drawFluidClip);
  }
  function stopFluid() {
    if (fluidRaf !== null) {
      cancelAnimationFrame(fluidRaf);
      fluidRaf = null;
    }
  }

  // Dedicated framing SSE channel (connected only when ?debug=1 is requested)
  let es = null;
  let connGen = 0;
  let sseRetryTimer = null;
  let sseDelayMs = 500;

  function renderMinimap(st) {
    const mw = minimap.width;
    const mh = minimap.height;
    miniCtx.clearRect(0, 0, mw, mh);

    miniCtx.strokeStyle = "rgba(255,255,255,0.14)";
    miniCtx.lineWidth = 1;
    miniCtx.strokeRect(0.5, 0.5, mw - 1, mh - 1);

    if (st.face && st.face.valid) {
      const fx = mirrorMode ? (1.0 - st.face.x) : st.face.x;
      const bx = (fx - st.face.w * 0.5) * mw;
      const by = (st.face.y - st.face.h * 0.5) * mh;
      miniCtx.strokeStyle = "#38bdf8";
      miniCtx.lineWidth = 1.5;
      miniCtx.strokeRect(bx, by, st.face.w * mw, st.face.h * mh);
    }

    if (st.crop) {
      const cx = mirrorMode ? (1.0 - (st.crop.x + st.crop.w)) : st.crop.x;
      const rx = cx * mw;
      const ry = st.crop.y * mh;
      const rw = st.crop.w * mw;
      const rh = st.crop.h * mh;
      miniCtx.strokeStyle = st.tracking ? "#4ade80" : (st.holding ? "#facc15" : "#94a3b8");
      miniCtx.lineWidth = 2;
      miniCtx.strokeRect(rx + 1, ry + 1, Math.max(2, rw - 2), Math.max(2, rh - 2));
    }
  }

  function applyFraming(st) {
    if (!st || typeof st !== "object" || !debugMode) return;
    if (st.camera_enabled === false) {
      debugHud.textContent = "Camera streaming is disabled (--no-camera).";
      return;
    }
    const modeTxt = !st.auto_frame ? "UNCROPPED" : (st.tracking ? "TRACKING" : (st.holding ? "HOLD" : "WIDE"));
    const zoomTxt = (st.zoom || 1.0).toFixed(2) + "x";
    const resTxt = (cam.naturalWidth && cam.naturalHeight) ? `${cam.naturalWidth}x${cam.naturalHeight}` : "...";
    debugHud.textContent =
      `FRAME: ${modeTxt} | zoom=${zoomTxt} | out=${resTxt} | mirror=${mirrorMode ? "on" : "off"}\n` +
      `keys: r recenter framing, m toggle mirror`;
    renderMinimap(st);
  }

  function disconnectSse() {
    connGen += 1;
    if (sseRetryTimer !== null) {
      clearTimeout(sseRetryTimer);
      sseRetryTimer = null;
    }
    if (es) {
      es.close();
      es = null;
    }
  }

  function connectSse() {
    if (!debugMode || destroyed || document.hidden) return;
    disconnectSse();
    const myGen = connGen;
    const src = new EventSource("/api/framing/events");
    es = src;
    src.onopen = () => {
      if (myGen !== connGen || destroyed) { src.close(); return; }
      sseDelayMs = 500;
    };
    src.onmessage = (ev) => {
      if (myGen !== connGen || destroyed) return;
      try { applyFraming(JSON.parse(ev.data)); } catch {}
    };
    src.onerror = () => {
      if (myGen !== connGen || destroyed) return;
      src.close();
      if (es === src) es = null;
      const delay = sseDelayMs;
      sseDelayMs = Math.min(5000, sseDelayMs * 2);
      sseRetryTimer = setTimeout(() => { sseRetryTimer = null; connectSse(); }, delay);
    };
  }

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      stopStream();
      stopFluid();
      disconnectSse();
    } else {
      startStream();
      startFluid();
      connectSse();
    }
  });

  window.addEventListener("pagehide", () => { destroyed = true; stopStream(); stopFluid(); disconnectSse(); });
  window.addEventListener("beforeunload", () => { destroyed = true; stopStream(); stopFluid(); disconnectSse(); });

  window.addEventListener("keydown", (e) => {
    if (e.key === "r" || e.key === "R") {
      fetch("/api/framing/reset", { method: "POST" }).catch(() => {});
    } else if (e.key === "m" || e.key === "M") {
      mirrorMode = !mirrorMode;
      cam.classList.toggle("mirror", mirrorMode);
    }
  });

  startStream();
  startFluid();
  connectSse();
})();
</script>
</body>
</html>
)HTML";

} // namespace ofe
