#pragma once

#include <string_view>

namespace ofe {

// Dedicated OBS Browser Source page for the animated fluid circle mask (/mask).
inline constexpr std::string_view kMaskPageHtml = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>OBS Fluid Circle Mask</title>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  html, body {
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: transparent !important;
  }
  body.preview {
    background:
      linear-gradient(45deg, #1d2129 25%, transparent 25%),
      linear-gradient(-45deg, #1d2129 25%, transparent 25%),
      linear-gradient(45deg, transparent 75%, #1d2129 75%),
      linear-gradient(-45deg, transparent 75%, #1d2129 75%),
      #14171d !important;
    background-size: 32px 32px !important;
    background-position: 0 0, 0 16px, 16px -16px, -16px 0 !important;
  }
  canvas {
    display: block;
    width: 100%;
    height: 100%;
  }
</style>
</head>
<body>
<canvas id="c"></canvas>
<script>
(() => {
  const params = new URLSearchParams(window.location.search);
  const baseSpeed = Math.max(0.05, Math.min(5.0, parseFloat(params.get("speed") || "1.0") || 1.0));
  const baseWobble = Math.max(0.0, Math.min(0.25, parseFloat(params.get("wobble") || "0.065") || 0.065));
  const baseRadius = Math.max(0.15, Math.min(0.49, parseFloat(params.get("radius") || "0.43") || 0.43));
  const featherPx = Math.max(0, Math.min(40, parseFloat(params.get("feather") || "0") || 0));
  const reactive = params.get("reactive") === "1";
  const preview = params.get("preview") === "1";

  if (preview) document.body.classList.add("preview");

  const canvas = document.getElementById("c");
  const ctx = canvas.getContext("2d", { alpha: true });

  // Multi-harmonic organic fluid modes (incommensurate speeds prevent repetitive loops)
  const modes = [
    { n: 2, amp: 0.44, freq: 0.72, phase: 0.3 },
    { n: 3, amp: 0.32, freq: -1.13, phase: 1.7 },
    { n: 4, amp: 0.16, freq: 1.61, phase: 3.1 },
    { n: 5, amp: 0.08, freq: -2.07, phase: 4.8 }
  ];

  let w = 0, h = 0;
  function resize() {
    const dpr = Math.min(2, window.devicePixelRatio || 1);
    w = Math.max(1, Math.floor(window.innerWidth * dpr));
    h = Math.max(1, Math.floor(window.innerHeight * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
  }
  resize();
  window.addEventListener("resize", resize);

  // Optional emotion reactivity from /api/emotion/events SSE
  let energyTarget = 0.0;
  let energy = 0.0;
  let es = null;
  let connGen = 0;
  let retryTimer = null;
  let destroyed = false;

  function disconnectSse() {
    connGen += 1;
    if (retryTimer !== null) { clearTimeout(retryTimer); retryTimer = null; }
    if (es) { es.close(); es = null; }
  }

  function connectSse() {
    if (!reactive || destroyed || document.hidden || window.location.protocol === "file:") return;
    disconnectSse();
    const myGen = connGen;
    const src = new EventSource("/api/emotion/events");
    es = src;
    src.onmessage = (ev) => {
      if (myGen !== connGen || destroyed) return;
      try {
        const st = JSON.parse(ev.data);
        energyTarget = (st && st.enabled !== false && st.visible) ? Math.min(1.0, st.confidence || 0.7) : 0.0;
      } catch {}
    };
    src.onerror = () => {
      if (myGen !== connGen || destroyed) return;
      src.close();
      if (es === src) es = null;
      retryTimer = setTimeout(() => { retryTimer = null; connectSse(); }, 2000);
    };
  }

  let rafId = null;
  let lastTs = performance.now();
  let phaseTime = 0.0;

  function draw(now) {
    const dt = Math.min(0.05, Math.max(0.0, (now - lastTs) * 0.001));
    lastTs = now;

    energy += (energyTarget - energy) * Math.min(1.0, dt * 4.0);
    const speed = baseSpeed * (1.0 + energy * 1.15);
    const wobble = baseWobble * (1.0 + energy * 0.65);
    phaseTime += dt * speed;

    ctx.clearRect(0, 0, w, h);

    const cx = w * 0.5;
    const cy = h * 0.5;
    const r0 = Math.min(w, h) * baseRadius;
    const steps = 180;

    ctx.save();
    if (featherPx > 0) {
      ctx.filter = `blur(${featherPx}px)`;
    }
    ctx.beginPath();
    for (let i = 0; i <= steps; i++) {
      const theta = (i / steps) * Math.PI * 2;
      let delta = 0.0;
      for (let m = 0; m < modes.length; m++) {
        const md = modes[m];
        delta += md.amp * Math.sin(md.n * theta + phaseTime * md.freq + md.phase);
      }
      const r = r0 * (1.0 + wobble * delta);
      const x = cx + Math.cos(theta) * r;
      const y = cy + Math.sin(theta) * r;
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.closePath();
    ctx.fillStyle = "#ffffff";
    ctx.fill();
    ctx.restore();

    if (!document.hidden && !destroyed) {
      rafId = requestAnimationFrame(draw);
    } else {
      rafId = null;
    }
  }

  function startLoop() {
    if (rafId !== null || destroyed || document.hidden) return;
    lastTs = performance.now();
    rafId = requestAnimationFrame(draw);
  }

  function stopLoop() {
    if (rafId !== null) {
      cancelAnimationFrame(rafId);
      rafId = null;
    }
  }

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      stopLoop();
      disconnectSse();
    } else {
      connectSse();
      startLoop();
    }
  });

  window.addEventListener("pagehide", () => { destroyed = true; stopLoop(); disconnectSse(); });
  window.addEventListener("beforeunload", () => { destroyed = true; stopLoop(); disconnectSse(); });

  connectSse();
  startLoop();
})();
</script>
</body>
</html>
)HTML";

} // namespace ofe
