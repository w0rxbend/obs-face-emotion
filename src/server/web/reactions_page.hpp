#pragma once

#include <string_view>

namespace ofe {

// Dedicated OBS Browser Source page for Apple-style Hand Gesture Reactions (/reactions).
// Transparent 60 FPS HTML5 Canvas particle/vector VFX engine; idles at 0% CPU when no effect is playing.
inline constexpr std::string_view kReactionsPageHtml = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>OBS Gesture Reactions</title>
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
  canvas {
    display: block;
    width: 100%;
    height: 100%;
  }
  #debug-hud {
    position: fixed;
    left: 12px;
    bottom: 12px;
    padding: 8px 12px;
    border-radius: 10px;
    background: rgba(10, 12, 18, 0.78);
    color: #dbeafe;
    font-size: 12px;
    font-family: monospace;
    line-height: 1.5;
    white-space: pre-line;
    display: none;
    border: 1px solid rgba(255, 255, 255, 0.16);
    min-width: 300px;
  }
  #debug-hud.show { display: block; }
  #hold-bar-wrap {
    margin-top: 6px;
    width: 100%;
    height: 6px;
    border-radius: 999px;
    background: rgba(255, 255, 255, 0.14);
    overflow: hidden;
  }
  #hold-bar {
    width: 0%;
    height: 100%;
    background: linear-gradient(90deg, #38bdf8, #4ade80);
    transition: width 60ms linear;
  }
</style>
</head>
<body>
<canvas id="fx"></canvas>
<div id="debug-hud">
  <div id="debug-txt">Connecting to /api/reactions/events ...</div>
  <div id="hold-bar-wrap"><div id="hold-bar"></div></div>
</div>
<script>
(() => {
  const params = new URLSearchParams(window.location.search);
  const debugMode = params.get("debug") === "1";
  const mirrorMode = params.get("mirror") === "1";

  const canvas = document.getElementById("fx");
  const ctx = canvas.getContext("2d", { alpha: true });
  const debugHud = document.getElementById("debug-hud");
  const debugTxt = document.getElementById("debug-txt");
  const holdBar = document.getElementById("hold-bar");

  if (debugMode) debugHud.classList.add("show");

  let W = 1280, H = 720, DPR = 1;
  function resize() {
    DPR = Math.min(2, window.devicePixelRatio || 1);
    W = Math.max(1, window.innerWidth);
    H = Math.max(1, window.innerHeight);
    canvas.width = Math.max(1, Math.floor(W * DPR));
    canvas.height = Math.max(1, Math.floor(H * DPR));
    ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
  }
  resize();
  window.addEventListener("resize", resize);

  const TAU = Math.PI * 2;
  const rand = (a, b) => a + Math.random() * (b - a);
  const clamp = (v, lo, hi) => (typeof v !== "number" || Number.isNaN(v) ? lo : v < lo ? lo : v > hi ? hi : v);
  const lerp = (a, b, t) => a + (b - a) * t;
  const smoothstep = (e0, e1, x) => {
    const t = clamp((x - e0) / (e1 - e0), 0, 1);
    return t * t * (3 - 2 * t);
  };

  function hexToRgb(hex) {
    const n = parseInt(hex.slice(1), 16);
    return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
  }

  // Bounded offscreen sprite cache for zero-shadowBlur optical bloom & glints (60 FPS in CEF)
  const glowCache = new Map();
  function getGlowSprite(hex) {
    let spr = glowCache.get(hex);
    if (spr) return spr;
    if (glowCache.size > 48) glowCache.clear();
    const s = 64;
    const c = document.createElement("canvas");
    c.width = s;
    c.height = s;
    const g = c.getContext("2d");
    const [r, gr, b] = hexToRgb(hex);
    const grad = g.createRadialGradient(s * 0.5, s * 0.5, 0, s * 0.5, s * 0.5, s * 0.5);
    grad.addColorStop(0.0, `rgba(255,255,255,0.95)`);
    grad.addColorStop(0.18, `rgba(${r},${gr},${b},0.78)`);
    grad.addColorStop(0.48, `rgba(${r},${gr},${b},0.26)`);
    grad.addColorStop(1.0, `rgba(${r},${gr},${b},0)`);
    g.fillStyle = grad;
    g.fillRect(0, 0, s, s);
    glowCache.set(hex, c);
    return c;
  }

  const softHaloCache = new Map();
  function getSoftHalo(hex) {
    let spr = softHaloCache.get(hex);
    if (spr) return spr;
    if (softHaloCache.size > 32) softHaloCache.clear();
    const s = 64;
    const c = document.createElement("canvas");
    c.width = s;
    c.height = s;
    const g = c.getContext("2d");
    const [r, gr, b] = hexToRgb(hex);
    const grad = g.createRadialGradient(s * 0.5, s * 0.5, 0, s * 0.5, s * 0.5, s * 0.5);
    grad.addColorStop(0.0, `rgba(${r},${gr},${b},0.55)`);
    grad.addColorStop(0.45, `rgba(${r},${gr},${b},0.20)`);
    grad.addColorStop(1.0, `rgba(${r},${gr},${b},0)`);
    g.fillStyle = grad;
    g.fillRect(0, 0, s, s);
    softHaloCache.set(hex, c);
    return c;
  }

  // Crisp 4-point star glint sprite
  const starSprite = (() => {
    const s = 64, h = 32;
    const c = document.createElement("canvas");
    c.width = s;
    c.height = s;
    const g = c.getContext("2d");
    const rad = g.createRadialGradient(h, h, 0, h, h, h * 0.65);
    rad.addColorStop(0, "rgba(255,255,255,0.95)");
    rad.addColorStop(0.35, "rgba(255,255,255,0.28)");
    rad.addColorStop(1, "rgba(255,255,255,0)");
    g.fillStyle = rad;
    g.fillRect(0, 0, s, s);
    g.fillStyle = "#ffffff";
    g.beginPath();
    g.moveTo(h, 2);
    g.quadraticCurveTo(h + 2.2, h - 2.2, s - 2, h);
    g.quadraticCurveTo(h + 2.2, h + 2.2, h, s - 2);
    g.quadraticCurveTo(h - 2.2, h + 2.2, 2, h);
    g.quadraticCurveTo(h - 2.2, h - 2.2, h, 2);
    g.closePath();
    g.fill();
    return c;
  })();

  function drawGlow(c, hex, x, y, radius, alpha) {
    if (alpha <= 0.005 || radius <= 0.5) return;
    const prevAlpha = c.globalAlpha;
    c.globalAlpha = alpha;
    c.drawImage(getGlowSprite(hex), x - radius, y - radius, radius * 2, radius * 2);
    c.globalAlpha = prevAlpha;
  }

  function drawSoftHalo(c, hex, x, y, radius, alpha) {
    if (alpha <= 0.005 || radius <= 0.5) return;
    const prevAlpha = c.globalAlpha;
    c.globalAlpha = alpha;
    c.drawImage(getSoftHalo(hex), x - radius, y - radius, radius * 2, radius * 2);
    c.globalAlpha = prevAlpha;
  }

  function drawStarGlint(c, x, y, radius, alpha, rot) {
    if (alpha <= 0.01 || radius <= 0.5) return;
    c.save();
    c.translate(x, y);
    if (rot) c.rotate(rot);
    c.globalAlpha = alpha;
    c.drawImage(starSprite, -radius, -radius, radius * 2, radius * 2);
    c.restore();
  }

  function roundedRectPath(c, x, y, w, h, r) {
    const rr = Math.min(r, Math.abs(w) * 0.5, Math.abs(h) * 0.5);
    c.beginPath();
    c.moveTo(x + rr, y);
    c.lineTo(x + w - rr, y);
    c.quadraticCurveTo(x + w, y, x + w, y + rr);
    c.lineTo(x + w, y + h - rr);
    c.quadraticCurveTo(x + w, y + h, x + w - rr, y + h);
    c.lineTo(x + rr, y + h);
    c.quadraticCurveTo(x, y + h, x, y + h - rr);
    c.lineTo(x, y + rr);
    c.quadraticCurveTo(x, y, x + rr, y);
    c.closePath();
  }

  const effects = [];
  const MAX_ACTIVE_EFFECTS = 10;
  function pushEffect(fx) {
    if (effects.length >= MAX_ACTIVE_EFFECTS) effects.shift();
    effects.push(fx);
  }

  // =========================================================================
  // 1. HEARTS (Two-Hand Heart) — 3-layer parallax glossy 3D hearts + sparkles
  // =========================================================================
  function drawHeartPath(c, s) {
    // Centered plump Apple-style heart around (0, 0), half-width ~s, height ~1.88*s
    c.beginPath();
    c.moveTo(0, -s * 0.30);
    c.bezierCurveTo(-s * 0.06, -s * 0.92, -s * 1.04, -s * 0.96, -s * 1.02, -s * 0.16);
    c.bezierCurveTo(-s * 1.00, s * 0.42, -s * 0.36, s * 0.78, 0, s * 1.04);
    c.bezierCurveTo(s * 0.36, s * 0.78, s * 1.00, s * 0.42, s * 1.02, -s * 0.16);
    c.bezierCurveTo(s * 1.04, -s * 0.96, s * 0.06, -s * 0.92, 0, -s * 0.30);
    c.closePath();
  }

  function spawnHearts() {
    const palettes = [
      { hi: "#ff9ebb", mid: "#ff2d55", deep: "#8f0b32", rim: "#ff85a1", glow: "#ff2d55" },
      { hi: "#ffb3d1", mid: "#ff3773", deep: "#9b0f47", rim: "#ff99c2", glow: "#ff3377" },
      { hi: "#ff9aa2", mid: "#f42b4e", deep: "#7f0922", rim: "#ff758f", glow: "#ff2952" },
      { hi: "#ffc2e2", mid: "#ec388c", deep: "#83104c", rim: "#ff94cc", glow: "#ff47a3" },
      { hi: "#ffa6b8", mid: "#e11d48", deep: "#760726", rim: "#fb7185", glow: "#f43f5e" }
    ];

    const hearts = [];
    const layerDefs = [
      // Layer 0: Background soft smaller bokeh hearts
      { layer: 0, count: 16, size: [11, 20], vy: [78, 130], sway: [14, 34], delay: [0, 1.05], life: 3.6 },
      // Layer 1: Midground glowing 3D hearts
      { layer: 1, count: 18, size: [21, 34], vy: [155, 235], sway: [22, 48], delay: [0, 0.95], life: 3.3 },
      // Layer 2: Foreground large crisp glossy hero hearts
      { layer: 2, count: 10, size: [38, 56], vy: [235, 345], sway: [28, 62], delay: [0.05, 0.9], life: 3.1 }
    ];

    for (const def of layerDefs) {
      for (let i = 0; i < def.count; i++) {
        const pal = palettes[(i + def.layer * 2) % palettes.length];
        hearts.push({
          layer: def.layer,
          x: rand(W * 0.08, W * 0.92),
          y: H + rand(40, H * 0.42) + def.layer * 30,
          vy: rand(def.vy[0], def.vy[1]),
          size: rand(def.size[0], def.size[1]),
          swayAmp: rand(def.sway[0], def.sway[1]),
          swayFreq: rand(1.2, 2.5),
          phase: rand(0, TAU),
          rotBase: rand(-0.22, 0.22),
          delay: rand(def.delay[0], def.delay[1]),
          life: def.life + rand(-0.25, 0.35),
          pal,
          sparkTimer: rand(0, 0.14)
        });
      }
    }

    const sparkles = [];
    const sparkleColors = ["#fff1f5", "#ffd6e7", "#ffe4a3", "#ff85b3"];

    pushEffect({
      age: 0,
      dur: 4.7,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.75, 0, 1);

        // Update trailing micro-sparkles
        for (let i = sparkles.length - 1; i >= 0; i--) {
          const sp = sparkles[i];
          sp.age += dt;
          if (sp.age >= sp.life) {
            sparkles.splice(i, 1);
            continue;
          }
          sp.x += sp.vx * dt;
          sp.y += sp.vy * dt;
          sp.vx *= Math.pow(0.45, dt);
          sp.vy *= Math.pow(0.55, dt);
        }

        // Draw hearts back-to-front by layer
        for (const h of hearts) {
          const t = this.age - h.delay;
          if (t < 0 || t > h.life) continue;
          const u = t / h.life;
          const y = h.y - h.vy * t;
          if (y < -h.size * 2.5) continue;
          const swayVal = Math.sin(t * h.swayFreq + h.phase);
          const swayVel = Math.cos(t * h.swayFreq + h.phase) * h.swayAmp * h.swayFreq;
          const x = h.x + swayVal * h.swayAmp;

          const fadeIn = smoothstep(0, 0.10, u);
          const fadeOut = 1 - Math.pow(smoothstep(0.62, 1.0, u), 1.45);
          const alpha = fadeIn * fadeOut * envEnd;
          if (alpha <= 0.01) continue;

          // Emit delicate drifting micro-sparkles from mid & foreground hearts
          if (h.layer >= 1 && y < H + 20 && y > -20 && sparkles.length < 180) {
            h.sparkTimer -= dt;
            if (h.sparkTimer <= 0) {
              h.sparkTimer = h.layer === 2 ? rand(0.06, 0.13) : rand(0.11, 0.22);
              sparkles.push({
                x: x + rand(-h.size * 0.55, h.size * 0.55),
                y: y + rand(h.size * 0.25, h.size * 0.95),
                vx: rand(-26, 26) - swayVel * 0.12,
                vy: rand(12, 55),
                age: 0,
                life: rand(0.55, 1.05),
                size: h.layer === 2 ? rand(4.5, 9.5) : rand(3.0, 6.5),
                color: sparkleColors[Math.floor(Math.random() * sparkleColors.length)],
                phase: rand(0, TAU),
                rot: rand(0, TAU)
              });
            }
          }

          const pop = u < 0.12 ? lerp(0.45, 1.0, smoothstep(0, 0.12, u)) : 1.0;
          const pulse = 1 + 0.055 * Math.sin(t * 4.2 + h.phase);
          const scale = pop * pulse;
          const tilt = h.rotBase + clamp(swayVel * 0.0016, -0.24, 0.24);
          const s = h.size;

          if (h.layer === 0) {
            // Soft bokeh background heart
            ctx.save();
            ctx.globalCompositeOperation = "lighter";
            drawSoftHalo(ctx, h.pal.glow, x, y, s * 2.3 * scale, alpha * 0.42);
            ctx.restore();

            ctx.save();
            ctx.translate(x, y);
            ctx.rotate(tilt);
            ctx.scale(scale, scale);
            ctx.globalAlpha = alpha * 0.50;
            const bgGrad = ctx.createRadialGradient(-s * 0.15, -s * 0.2, s * 0.1, 0, s * 0.1, s * 1.25);
            bgGrad.addColorStop(0, h.pal.hi);
            bgGrad.addColorStop(0.55, h.pal.mid);
            bgGrad.addColorStop(1, "rgba(255,45,85,0)");
            ctx.fillStyle = bgGrad;
            drawHeartPath(ctx, s * 1.06);
            ctx.fill();
            ctx.restore();
            continue;
          }

          // Warm magenta/crimson optical glow behind mid & foreground hearts
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          drawSoftHalo(ctx, h.pal.glow, x, y + s * 0.05, s * (h.layer === 2 ? 2.25 : 2.05) * scale, alpha * (h.layer === 2 ? 0.58 : 0.48));
          ctx.restore();

          // Glossy 3D heart body
          ctx.save();
          ctx.translate(x, y);
          ctx.rotate(tilt);
          const wobbleX = 1 + 0.04 * Math.sin(t * 3.1 + h.phase);
          ctx.scale(scale * wobbleX, scale);
          ctx.globalAlpha = alpha * (h.layer === 2 ? 0.98 : 0.92);

          // Rich 3D radial gradient
          const bodyGrad = ctx.createRadialGradient(-s * 0.34, -s * 0.36, s * 0.08, s * 0.05, s * 0.08, s * 1.32);
          bodyGrad.addColorStop(0.0, "#ffd4e2");
          bodyGrad.addColorStop(0.18, h.pal.hi);
          bodyGrad.addColorStop(0.52, h.pal.mid);
          bodyGrad.addColorStop(0.88, h.pal.deep);
          bodyGrad.addColorStop(1.0, "#59041d");
          ctx.fillStyle = bodyGrad;
          drawHeartPath(ctx, s);
          ctx.fill();

          // Clip inside heart for subsurface bounce light + inner glass specular highlight
          ctx.save();
          drawHeartPath(ctx, s);
          ctx.clip();

          // Warm bottom-right rim bounce light
          const rimGrad = ctx.createRadialGradient(s * 0.42, s * 0.56, s * 0.05, s * 0.30, s * 0.44, s * 0.92);
          rimGrad.addColorStop(0, "rgba(255, 195, 220, 0.52)");
          rimGrad.addColorStop(0.55, "rgba(255, 95, 145, 0.14)");
          rimGrad.addColorStop(1, "rgba(255, 95, 145, 0)");
          ctx.fillStyle = rimGrad;
          ctx.fillRect(-s * 1.2, -s * 1.2, s * 2.4, s * 2.4);

          // Primary curved specular glass highlight on upper-left lobe
          const specGrad = ctx.createLinearGradient(-s * 0.85, -s * 0.82, -s * 0.12, -s * 0.05);
          specGrad.addColorStop(0, "rgba(255, 255, 255, 0.86)");
          specGrad.addColorStop(0.55, "rgba(255, 255, 255, 0.22)");
          specGrad.addColorStop(1, "rgba(255, 255, 255, 0)");
          ctx.fillStyle = specGrad;
          ctx.beginPath();
          ctx.moveTo(-s * 0.78, -s * 0.18);
          ctx.bezierCurveTo(-s * 0.86, -s * 0.64, -s * 0.40, -s * 0.82, -s * 0.18, -s * 0.56);
          ctx.bezierCurveTo(-s * 0.40, -s * 0.62, -s * 0.66, -s * 0.44, -s * 0.66, -s * 0.14);
          ctx.closePath();
          ctx.fill();

          // Secondary subtle glass highlight on upper-right lobe
          ctx.fillStyle = "rgba(255, 255, 255, 0.34)";
          ctx.beginPath();
          ctx.ellipse(s * 0.44, -s * 0.48, s * 0.16, s * 0.08, 0.52, 0, TAU);
          ctx.fill();

          ctx.restore();

          // Delicate crisp rim outline for foreground glossy polish
          if (h.layer === 2) {
            ctx.lineWidth = Math.max(1.2, s * 0.032);
            ctx.strokeStyle = "rgba(255, 220, 235, 0.42)";
            drawHeartPath(ctx, s);
            ctx.stroke();
          }

          ctx.restore();
        }

        // Render drifting micro-sparkles in additive pass
        if (sparkles.length > 0) {
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          for (const sp of sparkles) {
            const su = sp.age / sp.life;
            const twinkle = 0.55 + 0.45 * Math.sin(sp.age * 18 + sp.phase);
            const sa = smoothstep(0, 0.16, su) * (1 - smoothstep(0.45, 1.0, su)) * twinkle * envEnd;
            if (sa <= 0.01) continue;
            drawGlow(ctx, sp.color, sp.x, sp.y, sp.size * 1.15, sa * 0.65);
            drawStarGlint(ctx, sp.x, sp.y, sp.size * (0.75 + 0.35 * twinkle), sa * 0.95, sp.rot + sp.age * 1.6);
          }
          ctx.restore();
        }
      }
    });
  }

  // =========================================================================
  // 2. BALLOONS (1x Peace) — 3D glossy balloons, squash-stretch, physics ribbons
  // =========================================================================
  function drawBalloonPath(c, rx, ry) {
    // Classic pear-teardrop latex balloon centered at (0,0), top at -ry, neck at +ry
    c.beginPath();
    c.moveTo(0, -ry);
    c.bezierCurveTo(rx * 0.72, -ry, rx * 1.04, -ry * 0.46, rx * 0.98, ry * 0.08);
    c.bezierCurveTo(rx * 0.92, ry * 0.58, rx * 0.36, ry * 0.88, rx * 0.11, ry * 1.0);
    c.lineTo(-rx * 0.11, ry * 1.0);
    c.bezierCurveTo(-rx * 0.36, ry * 0.88, -rx * 0.92, ry * 0.58, -rx * 0.98, ry * 0.08);
    c.bezierCurveTo(-rx * 1.04, -ry * 0.46, -rx * 0.72, -ry, 0, -ry);
    c.closePath();
  }

  function spawnBalloons() {
    // Curated modern vibrant palette: coral rose, sky cyan, golden amber, mint emerald, electric violet, peach
    const palette = [
      { hi: "#ffb3c1", mid: "#ff4d6d", deep: "#9d0d38", rim: "#ffccd5", glow: "#ff4d6d" }, // coral rose
      { hi: "#a8ecff", mid: "#0ea5e9", deep: "#075985", rim: "#e0f2fe", glow: "#38bdf8" }, // sky cyan
      { hi: "#fef08a", mid: "#f59e0b", deep: "#9a3412", rim: "#fef9c3", glow: "#fbbf24" }, // golden amber
      { hi: "#a7f3d0", mid: "#10b981", deep: "#065f46", rim: "#d1fae5", glow: "#34d399" }, // mint emerald
      { hi: "#e9d5ff", mid: "#8b5cf6", deep: "#4c1d95", rim: "#f3e8ff", glow: "#a78bfa" }, // electric violet
      { hi: "#fed7aa", mid: "#fb7c3c", deep: "#9a2c12", rim: "#ffedd5", glow: "#fb923c" }  // peach
    ];

    const items = [];
    const total = 24;
    for (let i = 0; i < total; i++) {
      const depth = i < 7 ? rand(0.52, 0.72) : i < 16 ? rand(0.76, 0.96) : rand(1.0, 1.22);
      const pal = palette[i % palette.length];
      const rx = rand(28, 38) * depth;
      const ry = rx * rand(1.22, 1.32);
      const segCount = 8;
      const segLen = (11 + 4 * depth);
      const pts = [];
      for (let k = 0; k < segCount; k++) pts.push({ x: 0, y: 0, px: 0, py: 0 });
      items.push({
        depth,
        x: rand(W * 0.06, W * 0.94),
        y: H + ry + rand(40, H * 0.58),
        vy: rand(165, 240) * (0.62 + 0.45 * depth),
        rx,
        ry,
        swayAmp: rand(18, 44) * depth,
        swayFreq: rand(1.05, 2.05),
        breathFreq: rand(2.6, 3.8),
        phase: rand(0, TAU),
        pal,
        delay: rand(0, 1.0),
        segLen,
        pts,
        prevDt: 0,
        ribbonInit: false
      });
    }
    // Sort back-to-front by depth for true parallax occlusion
    items.sort((a, b) => a.depth - b.depth);

    pushEffect({
      age: 0,
      dur: 5.2,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.85, 0, 1);

        for (const b of items) {
          const t = this.age - b.delay;
          if (t < 0) continue;

          const y = b.y - b.vy * t;
          if (y < -b.ry * 2.6 - 140) continue;
          const sway = Math.sin(t * b.swayFreq + b.phase);
          const swayVel = Math.cos(t * b.swayFreq + b.phase) * b.swayAmp * b.swayFreq;
          const x = b.x + sway * b.swayAmp;

          const alpha = smoothstep(0, 0.30, t) * envEnd * (b.depth < 0.72 ? 0.82 : 0.98);
          if (alpha <= 0.01) continue;

          // Gentle squash-and-stretch breathing + velocity tilt
          const breath = Math.sin(t * b.breathFreq + b.phase);
          const sx = 1 + 0.032 * breath;
          const sy = 1 / sx;
          const tilt = clamp(swayVel * 0.0022, -0.22, 0.22);

          // Knot anchor in world space
          const knotLocalY = (b.ry + 6) * sy;
          const knotX = x - Math.sin(tilt) * knotLocalY;
          const knotY = y + Math.cos(tilt) * knotLocalY;

          // Initialize or integrate multi-segment physics-swaying ribbon (Verlet chain)
          const pts = b.pts;
          if (!b.ribbonInit) {
            for (let k = 0; k < pts.length; k++) {
              pts[k].x = knotX;
              pts[k].y = knotY + k * b.segLen;
              pts[k].px = pts[k].x;
              pts[k].py = pts[k].y;
            }
            b.prevDt = dt;
            b.ribbonInit = true;
          } else if (dt > 0) {
            pts[0].x = knotX;
            pts[0].y = knotY;
            const velScale = Math.pow(0.91, dt * 60) * (b.prevDt > 0 ? Math.min(2.5, dt / b.prevDt) : 1.0);
            b.prevDt = dt;
            const dt2 = dt * dt;
            for (let k = 1; k < pts.length; k++) {
              const p = pts[k];
              const vx = (p.x - p.px) * velScale;
              const vy = (p.y - p.py) * velScale;
              p.px = p.x;
              p.py = p.y;
              const wind = Math.sin(t * 4.4 + b.phase + k * 0.65) * 420 * b.depth;
              p.x += vx + wind * dt2;
              p.y += vy + 980 * dt2;
            }
            // Distance constraint relaxation (3 iterations for silky smooth ribbon)
            for (let it = 0; it < 3; it++) {
              pts[0].x = knotX;
              pts[0].y = knotY;
              for (let k = 1; k < pts.length; k++) {
                const a = pts[k - 1], c = pts[k];
                const dx = c.x - a.x, dy = c.y - a.y;
                const d = Math.hypot(dx, dy) || 0.0001;
                const diff = (d - b.segLen) / d;
                if (k === 1) {
                  c.x -= dx * diff;
                  c.y -= dy * diff;
                } else {
                  a.x += dx * diff * 0.35;
                  a.y += dy * diff * 0.35;
                  c.x -= dx * diff * 0.65;
                  c.y -= dy * diff * 0.65;
                }
              }
            }
          }

          // Render satin ribbon (soft shadow stroke + bright silk highlight)
          ctx.save();
          ctx.globalAlpha = alpha * 0.85;
          ctx.lineCap = "round";
          ctx.lineJoin = "round";
          ctx.beginPath();
          ctx.moveTo(pts[0].x, pts[0].y);
          for (let k = 1; k < pts.length - 1; k++) {
            const mx = (pts[k].x + pts[k + 1].x) * 0.5;
            const my = (pts[k].y + pts[k + 1].y) * 0.5;
            ctx.quadraticCurveTo(pts[k].x, pts[k].y, mx, my);
          }
          const last = pts[pts.length - 1];
          ctx.lineTo(last.x, last.y);

          ctx.lineWidth = 2.6 * b.depth;
          ctx.strokeStyle = "rgba(15, 23, 42, 0.28)";
          ctx.stroke();

          ctx.lineWidth = 1.5 * b.depth;
          ctx.strokeStyle = "rgba(255, 255, 255, 0.82)";
          ctx.stroke();
          ctx.restore();

          // Render balloon body
          ctx.save();
          ctx.translate(x, y);
          ctx.rotate(tilt);
          ctx.scale(sx, sy);
          ctx.globalAlpha = alpha;

          // Subtle ambient color halo on foreground balloons
          if (b.depth >= 0.9) {
            ctx.save();
            ctx.globalCompositeOperation = "lighter";
            drawSoftHalo(ctx, b.pal.glow, 0, -b.ry * 0.1, b.ry * 1.45, alpha * 0.20);
            ctx.restore();
          }

          // Tied latex knot
          ctx.fillStyle = b.pal.deep;
          ctx.beginPath();
          ctx.moveTo(-b.rx * 0.11, b.ry * 0.97);
          ctx.lineTo(b.rx * 0.11, b.ry * 0.97);
          ctx.lineTo(b.rx * 0.19, b.ry * 1.13);
          ctx.quadraticCurveTo(0, b.ry * 1.18, -b.rx * 0.19, b.ry * 1.13);
          ctx.closePath();
          ctx.fill();

          // Knot collar highlight
          ctx.strokeStyle = "rgba(255,255,255,0.45)";
          ctx.lineWidth = Math.max(1, 1.3 * b.depth);
          ctx.beginPath();
          ctx.moveTo(-b.rx * 0.12, b.ry * 1.01);
          ctx.lineTo(b.rx * 0.12, b.ry * 1.01);
          ctx.stroke();

          // 3D radial latex shading
          const grad = ctx.createRadialGradient(
            -b.rx * 0.34, -b.ry * 0.36, b.rx * 0.06,
            b.rx * 0.08, b.ry * 0.06, b.ry * 1.24
          );
          grad.addColorStop(0.0, "#ffffff");
          grad.addColorStop(0.14, b.pal.hi);
          grad.addColorStop(0.50, b.pal.mid);
          grad.addColorStop(0.88, b.pal.deep);
          grad.addColorStop(1.0, "#1e1b2e");
          ctx.fillStyle = grad;
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.fill();

          // Clip inside balloon for bounce rim light & dual specular highlights
          ctx.save();
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.clip();

          // Soft bottom-right rim bounce light (translucent latex glow)
          const bounce = ctx.createRadialGradient(
            b.rx * 0.45, b.ry * 0.62, b.rx * 0.05,
            b.rx * 0.34, b.ry * 0.50, b.ry * 0.85
          );
          bounce.addColorStop(0.0, b.pal.rim);
          bounce.addColorStop(0.42, "rgba(255,255,255,0.18)");
          bounce.addColorStop(1.0, "rgba(255,255,255,0)");
          ctx.globalAlpha = alpha * 0.52;
          ctx.fillStyle = bounce;
          ctx.fillRect(-b.rx * 1.2, -b.ry * 1.2, b.rx * 2.4, b.ry * 2.4);

          // Primary curved softbox specular highlight (upper-left)
          ctx.globalAlpha = alpha;
          const sp1 = ctx.createLinearGradient(-b.rx * 0.72, -b.ry * 0.74, -b.rx * 0.18, -b.ry * 0.06);
          sp1.addColorStop(0, "rgba(255,255,255,0.88)");
          sp1.addColorStop(0.65, "rgba(255,255,255,0.22)");
          sp1.addColorStop(1, "rgba(255,255,255,0)");
          ctx.fillStyle = sp1;
          ctx.beginPath();
          ctx.moveTo(-b.rx * 0.62, -b.ry * 0.08);
          ctx.bezierCurveTo(-b.rx * 0.78, -b.ry * 0.54, -b.rx * 0.46, -b.ry * 0.82, -b.rx * 0.18, -b.ry * 0.74);
          ctx.bezierCurveTo(-b.rx * 0.38, -b.ry * 0.66, -b.rx * 0.56, -b.ry * 0.40, -b.rx * 0.46, -b.ry * 0.06);
          ctx.closePath();
          ctx.fill();

          // Secondary sharp specular dot below primary highlight
          ctx.fillStyle = "rgba(255,255,255,0.72)";
          ctx.beginPath();
          ctx.ellipse(-b.rx * 0.50, b.ry * 0.10, b.rx * 0.065, b.ry * 0.095, -0.22, 0, TAU);
          ctx.fill();

          // Subtle opposite top-right studio edge reflection
          ctx.fillStyle = "rgba(255,255,255,0.24)";
          ctx.beginPath();
          ctx.ellipse(b.rx * 0.56, -b.ry * 0.48, b.rx * 0.08, b.ry * 0.19, -0.45, 0, TAU);
          ctx.fill();

          ctx.restore();

          // Crisp subtle rim contour
          ctx.lineWidth = Math.max(0.8, 1.0 * b.depth);
          ctx.strokeStyle = "rgba(255,255,255,0.24)";
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.stroke();

          ctx.restore();
        }
      }
    });
  }

  // =========================================================================
  // 3. CONFETTI (2x Peace) — Dual corner cannons + top shower, foil & streamers
  // =========================================================================
  function spawnConfetti() {
    const palette = [
      { front: "#ff2e63", back: "#ff85a1" },
      { front: "#ffd166", back: "#fff3b0" },
      { front: "#06d6a0", back: "#9ef0d8" },
      { front: "#38bdf8", back: "#bae6fd" },
      { front: "#a855f7", back: "#e9d5ff" },
      { front: "#ff7b54", back: "#ffd0b5" },
      { front: "#f8fafc", back: "#cbd5e1" },
      { front: "#facc15", back: "#fef08a" }
    ];

    const pieces = [];
    const addPiece = (kind, x, y, vx, vy, delay) => {
      const col = palette[Math.floor(Math.random() * palette.length)];
      pieces.push({
        kind, // 0 = metallic foil rect, 1 = curly ribbon streamer, 2 = sparkling diamond/star
        x, y, vx, vy, delay,
        w: kind === 0 ? rand(9, 17) : kind === 1 ? rand(18, 30) : rand(5, 9.5),
        h: kind === 0 ? rand(5.5, 10.5) : kind === 1 ? rand(3.0, 4.8) : rand(5, 9.5),
        rot: rand(0, TAU),
        vrot: rand(-7.5, 7.5),
        pitch: rand(0, TAU),
        vpitch: rand(6.5, 15.5),
        roll: rand(0, TAU),
        vroll: rand(3.5, 8.5),
        flutterAmp: rand(35, 95),
        flutterFreq: rand(2.4, 5.2),
        phase: rand(0, TAU),
        dragX: kind === 1 ? 0.24 : 0.30,
        dragY: kind === 1 ? 0.36 : 0.44,
        grav: kind === 2 ? rand(250, 380) : rand(380, 540),
        col
      });
    };

    // Dual bottom-corner high-velocity cannons (left & right)
    for (let i = 0; i < 136; i++) {
      const fromLeft = i % 2 === 0;
      const angle = fromLeft ? rand(-1.30, -0.44) : rand(-2.70, -1.84);
      const speed = rand(680, 1340) * Math.max(0.85, H / 720);
      const kind = i % 9 === 0 ? 1 : i % 7 === 0 ? 2 : 0;
      addPiece(
        kind,
        fromLeft ? rand(-10, W * 0.06) : rand(W * 0.94, W + 10),
        H + rand(-10, 26),
        Math.cos(angle) * speed,
        Math.sin(angle) * speed,
        rand(0, 0.14)
      );
    }

    // Top celebratory shower burst
    for (let i = 0; i < 74; i++) {
      const kind = i % 5 === 0 ? 1 : i % 4 === 0 ? 2 : 0;
      addPiece(
        kind,
        rand(W * 0.05, W * 0.95),
        rand(-60, -12),
        rand(-140, 140),
        rand(120, 380),
        rand(0.14, 0.65)
      );
    }

    pushEffect({
      age: 0,
      dur: 4.6,
      render(dt) {
        this.age += dt;
        const fadeOut = clamp((this.dur - this.age) / 0.85, 0, 1);

        // Brief warm celebratory cannon muzzle flash at both bottom corners
        if (this.age < 0.26) {
          const fu = 1 - this.age / 0.26;
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          drawGlow(ctx, "#ffd166", W * 0.02, H * 0.98, 120 * fu + 30, fu * 0.55);
          drawGlow(ctx, "#ff2e63", W * 0.98, H * 0.98, 120 * fu + 30, fu * 0.55);
          ctx.restore();
        }

        const glints = [];

        for (const p of pieces) {
          const t = this.age - p.delay;
          if (t < 0) continue;

          // Realistic nonlinear air drag + gravity + sinusoidal paper flutter
          const dragFactorX = Math.pow(p.dragX, dt);
          const dragFactorY = Math.pow(p.dragY, dt);
          p.vx *= dragFactorX;
          p.vy = p.vy * dragFactorY + p.grav * dt;

          const flutter = Math.sin(t * p.flutterFreq + p.phase) * p.flutterAmp;
          p.x += (p.vx + flutter) * dt;
          p.y += p.vy * dt;
          p.rot += p.vrot * dt;
          p.pitch += p.vpitch * dt;
          p.roll += p.vroll * dt;

          if (p.y > H + 60 || p.x < -80 || p.x > W + 80) continue;

          const alpha = smoothstep(0, 0.08, t) * fadeOut;
          if (alpha <= 0.01) continue;

          const cosP = Math.cos(p.pitch);
          const absCosP = Math.abs(cosP);
          // Specular metallic catch when face flips straight toward viewer
          const specFlash = smoothstep(0.84, 0.995, absCosP);

          if (p.kind === 0) {
            // 3D-tumbling metallic foil rectangle
            const scaleY = Math.max(0.14, absCosP) * (cosP >= 0 ? 1 : -1);
            const skewX = Math.sin(p.roll) * 0.28;
            ctx.save();
            ctx.translate(p.x, p.y);
            ctx.rotate(p.rot);
            ctx.transform(1, 0, skewX, scaleY, 0, 0);
            ctx.globalAlpha = alpha;
            ctx.fillStyle = cosP >= 0 ? p.col.front : p.col.back;
            ctx.fillRect(-p.w * 0.5, -p.h * 0.5, p.w, p.h);

            // Metallic specular glint band across face-on foil
            if (specFlash > 0.05) {
              ctx.globalAlpha = alpha * specFlash * 0.88;
              ctx.fillStyle = "#ffffff";
              ctx.fillRect(-p.w * 0.5, -p.h * 0.5, p.w, p.h);
            }
            ctx.restore();

            if (specFlash > 0.72) {
              glints.push({ x: p.x, y: p.y, r: p.w * 0.9, a: alpha * specFlash * 0.85, rot: p.rot });
            }
          } else if (p.kind === 1) {
            // Curly metallic ribbon streamer
            ctx.save();
            ctx.translate(p.x, p.y);
            ctx.rotate(p.rot);
            ctx.globalAlpha = alpha * 0.95;
            ctx.strokeStyle = cosP >= 0 ? p.col.front : p.col.back;
            ctx.lineWidth = p.h;
            ctx.lineCap = "round";
            const L = p.w;
            const amp = 4.2 + 2.8 * Math.sin(p.pitch);
            ctx.beginPath();
            ctx.moveTo(-L * 0.5, 0);
            ctx.bezierCurveTo(-L * 0.22, -amp, -L * 0.05, amp, L * 0.18, -amp * 0.8);
            ctx.quadraticCurveTo(L * 0.38, amp * 0.9, L * 0.5, 0);
            ctx.stroke();

            if (specFlash > 0.2) {
              ctx.globalAlpha = alpha * specFlash * 0.65;
              ctx.strokeStyle = "#ffffff";
              ctx.lineWidth = p.h * 0.45;
              ctx.stroke();
            }
            ctx.restore();
          } else {
            // Sparkling diamond / star confetti glint
            const twinkle = 0.55 + 0.45 * Math.sin(t * 14 + p.phase);
            ctx.save();
            ctx.translate(p.x, p.y);
            ctx.rotate(p.rot);
            ctx.scale(Math.max(0.25, absCosP), 1);
            ctx.globalAlpha = alpha;
            ctx.fillStyle = specFlash > 0.45 ? "#ffffff" : p.col.front;
            const r = p.w * 0.68;
            ctx.beginPath();
            ctx.moveTo(0, -r);
            ctx.lineTo(r * 0.72, 0);
            ctx.lineTo(0, r);
            ctx.lineTo(-r * 0.72, 0);
            ctx.closePath();
            ctx.fill();
            ctx.restore();

            if (twinkle > 0.68) {
              glints.push({ x: p.x, y: p.y, r: p.w * 1.65, a: alpha * twinkle, rot: p.rot });
            }
          }
        }

        // Additive specular star glints pass
        if (glints.length > 0) {
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          for (const g of glints) {
            drawStarGlint(ctx, g.x, g.y, g.r, g.a, g.rot);
          }
          ctx.restore();
        }
      }
    });
  }

  // =========================================================================
  // 4. FIREWORKS (2x Thumbs Up) — Rising rockets, chrysanthemum & willow, crackle
  // =========================================================================
  function spawnFireworks() {
    const chrysPalettes = [
      { primary: ["#ffdd57", "#ff6b6b", "#ff9f1c"], inner: "#ffffff", ring: "#ffd166" },
      { primary: ["#38bdf8", "#a855f7", "#f472b6"], inner: "#e0f2fe", ring: "#c084fc" },
      { primary: ["#4ade80", "#facc15", "#2dd4bf"], inner: "#fef9c3", ring: "#6ee7b7" },
      { primary: ["#fb7185", "#fb923c", "#f43f5e"], inner: "#ffe4e6", ring: "#fda4af" }
    ];
    const willowPalette = { primary: ["#fef08a", "#fcd34d", "#f59e0b"], inner: "#fffbeb", ring: "#fde68a" };

    const shells = [];
    const shellPlan = [
      { delay: 0.00, flight: 0.58, type: "chrys", tx: rand(0.24, 0.38), ty: rand(0.20, 0.36) },
      { delay: 0.28, flight: 0.62, type: "willow", tx: rand(0.60, 0.78), ty: rand(0.18, 0.34) },
      { delay: 0.62, flight: 0.60, type: "chrys", tx: rand(0.42, 0.58), ty: rand(0.16, 0.30) },
      { delay: 0.98, flight: 0.62, type: "chrys", tx: rand(0.16, 0.30), ty: rand(0.26, 0.44) },
      { delay: 1.24, flight: 0.64, type: "willow", tx: rand(0.70, 0.85), ty: rand(0.24, 0.42) },
      { delay: 1.56, flight: 0.60, type: "chrys", tx: rand(0.44, 0.58), ty: rand(0.22, 0.38) }
    ];

    for (let idx = 0; idx < shellPlan.length; idx++) {
      const plan = shellPlan[idx];
      const tx = plan.tx * W;
      const ty = plan.ty * H;
      const sx = clamp(tx + rand(-W * 0.10, W * 0.10), W * 0.12, W * 0.88);
      const sy = H + 14;
      const isWillow = plan.type === "willow";
      const pal = isWillow ? willowPalette : chrysPalettes[idx % chrysPalettes.length];

      // Build 3D spherical burst sparks
      const sparks = [];
      const count = isWillow ? 64 : 74;
      const scaleH = Math.max(0.85, H / 720);
      for (let i = 0; i < count; i++) {
        // Golden-angle sphere distribution projected to 2D for real volumetric depth
        const phi = Math.acos(1 - 2 * ((i + 0.5) / count));
        const theta = i * 2.39996323 + rand(-0.12, 0.12);
        const dirX = Math.sin(phi) * Math.cos(theta);
        const dirY = Math.cos(phi);
        const depthZ = Math.sin(phi) * Math.sin(theta);
        const speedBase = isWillow ? rand(175, 290) : rand(215, 365);
        const spd = speedBase * (0.78 + 0.26 * (depthZ + 1) * 0.5) * scaleH;
        const hasCrackle = !isWillow ? (i % 3 === 0) : (i % 4 === 0);
        sparks.push({
          x: tx, y: ty,
          vx: dirX * spd,
          vy: dirY * spd,
          trail: [{ x: tx, y: ty }],
          maxTrail: isWillow ? 11 : 8,
          color: pal.primary[i % pal.primary.length],
          size: isWillow ? rand(2.0, 3.3) : rand(2.2, 3.8),
          drag: isWillow ? 0.34 : 0.20,
          grav: isWillow ? 255 : 155,
          life: isWillow ? rand(1.95, 2.55) : rand(1.45, 1.95),
          hasCrackle,
          crackleDone: false,
          crackleAt: isWillow ? rand(1.15, 1.65) : rand(0.75, 1.15)
        });
      }

      // Inner contrasting ring for chrysanthemum depth
      if (!isWillow) {
        for (let i = 0; i < 22; i++) {
          const a = (i / 22) * TAU + rand(-0.08, 0.08);
          const spd = rand(105, 165) * scaleH;
          sparks.push({
            x: tx, y: ty,
            vx: Math.cos(a) * spd,
            vy: Math.sin(a) * spd,
            trail: [{ x: tx, y: ty }],
            maxTrail: 6,
            color: pal.inner,
            size: rand(1.8, 2.8),
            drag: 0.18,
            grav: 130,
            life: rand(0.95, 1.30),
            hasCrackle: false,
            crackleDone: true,
            crackleAt: 9
          });
        }
      }

      shells.push({
        sx, sy, tx, ty,
        delay: plan.delay,
        flight: plan.flight,
        isWillow,
        pal,
        rocketTrail: [],
        embers: [],
        emberTimer: 0,
        sparks,
        crackles: []
      });
    }

    pushEffect({
      age: 0,
      dur: 5.0,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.7, 0, 1);

        ctx.save();
        ctx.globalCompositeOperation = "lighter";

        for (const sh of shells) {
          const t = this.age - sh.delay;
          if (t < 0) continue;

          // Update rocket launch embers
          for (let i = sh.embers.length - 1; i >= 0; i--) {
            const em = sh.embers[i];
            em.age += dt;
            if (em.age >= em.life) {
              sh.embers.splice(i, 1);
              continue;
            }
            em.x += em.vx * dt;
            em.y += em.vy * dt;
            em.vy += 220 * dt;
            const ea = (1 - em.age / em.life) * envEnd;
            drawGlow(ctx, em.color, em.x, em.y, em.r * 2.2, ea * 0.7);
          }

          // Phase 1: Rising glowing rocket with glittering ember tail
          if (t < sh.flight) {
            const u = t / sh.flight;
            const easeY = 1 - Math.pow(1 - u, 2.15);
            const rx = lerp(sh.sx, sh.tx, u) + Math.sin(u * Math.PI) * (sh.tx - sh.sx) * 0.08;
            const ry = lerp(sh.sy, sh.ty, easeY);

            if (dt > 0) {
              sh.rocketTrail.push({ x: rx, y: ry });
              if (sh.rocketTrail.length > 10) sh.rocketTrail.shift();

              sh.emberTimer -= dt;
              if (sh.emberTimer <= 0) {
                sh.emberTimer = 0.022;
                sh.embers.push({
                  x: rx + rand(-3, 3),
                  y: ry + rand(-2, 4),
                  vx: rand(-34, 34),
                  vy: rand(20, 90),
                  age: 0,
                  life: rand(0.28, 0.55),
                  r: rand(1.6, 3.2),
                  color: Math.random() < 0.5 ? "#fde68a" : "#fb923c"
                });
              }
            }

            // Tapered rocket streak
            const tr = sh.rocketTrail;
            for (let k = 1; k < tr.length; k++) {
              const frac = k / tr.length;
              ctx.strokeStyle = "#fde68a";
              ctx.globalAlpha = frac * 0.85 * envEnd;
              ctx.lineWidth = 1.2 + frac * 3.0;
              ctx.lineCap = "round";
              ctx.beginPath();
              ctx.moveTo(tr[k - 1].x, tr[k - 1].y);
              ctx.lineTo(tr[k].x, tr[k].y);
              ctx.stroke();
            }

            drawGlow(ctx, "#fef08a", rx, ry, 18, 0.95 * envEnd);
            drawStarGlint(ctx, rx, ry, 12, 0.9 * envEnd, t * 5);
            continue;
          }

          // Phase 2+: Detonation
          const td = t - sh.flight;
          if (td > 2.8) continue;

          // Detonation flash + expanding shockwave flash ring
          if (td < 0.36) {
            const fu = td / 0.36;
            const flashAlpha = Math.pow(1 - fu, 2.2) * envEnd;
            drawGlow(ctx, sh.pal.ring, sh.tx, sh.ty, lerp(28, 125, Math.sqrt(fu)), flashAlpha * 0.92);

            // Crisp shockwave ring
            const ringR = lerp(12, sh.isWillow ? 135 : 155, 1 - Math.pow(1 - fu, 2.4));
            ctx.strokeStyle = sh.pal.ring;
            ctx.globalAlpha = Math.pow(1 - fu, 1.6) * 0.72 * envEnd;
            ctx.lineWidth = lerp(4.2, 0.6, fu);
            ctx.beginPath();
            ctx.arc(sh.tx, sh.ty, ringR, 0, TAU);
            ctx.stroke();
          }

          // Silky multi-point motion-blurred spark trails
          for (const sp of sh.sparks) {
            if (td > sp.life) continue;
            if (dt > 0) {
              sp.vx *= Math.pow(sp.drag, dt);
              sp.vy = sp.vy * Math.pow(sp.drag + 0.08, dt) + sp.grav * dt;
              sp.x += sp.vx * dt;
              sp.y += sp.vy * dt;
              sp.trail.push({ x: sp.x, y: sp.y });
              if (sp.trail.length > sp.maxTrail) sp.trail.shift();
            }

            // Spawn secondary glittering crackle stars near tip deceleration
            if (sp.hasCrackle && !sp.crackleDone && td >= sp.crackleAt) {
              sp.crackleDone = true;
              const subN = 2;
              for (let c = 0; c < subN; c++) {
                const ca = rand(0, TAU);
                const cspd = rand(22, 68);
                sh.crackles.push({
                  x: sp.x, y: sp.y,
                  vx: Math.cos(ca) * cspd,
                  vy: Math.sin(ca) * cspd,
                  age: 0,
                  life: rand(0.32, 0.58),
                  phase: rand(0, TAU),
                  size: rand(5.5, 11.5),
                  color: sh.isWillow ? "#fef08a" : sp.color
                });
              }
            }

            const su = td / sp.life;
            const sparkAlpha = (1 - Math.pow(su, sh.isWillow ? 1.35 : 1.55)) * envEnd;
            if (sparkAlpha <= 0.01) continue;

            const tr = sp.trail;
            ctx.lineCap = "round";
            for (let k = 1; k < tr.length; k++) {
              const frac = k / tr.length;
              ctx.strokeStyle = su < 0.14 ? "#ffffff" : sp.color;
              ctx.globalAlpha = sparkAlpha * frac * (sh.isWillow ? 0.85 : 0.92);
              ctx.lineWidth = sp.size * (0.30 + 0.70 * frac);
              ctx.beginPath();
              ctx.moveTo(tr[k - 1].x, tr[k - 1].y);
              ctx.lineTo(tr[k].x, tr[k].y);
              ctx.stroke();
            }

            // Luminous spark head
            const headGlow = sp.size * (su < 0.25 ? 4.2 : 2.8);
            drawGlow(ctx, sp.color, sp.x, sp.y, headGlow, sparkAlpha * 0.78);
          }

          // Secondary glittering crackle stars
          for (let i = sh.crackles.length - 1; i >= 0; i--) {
            const cr = sh.crackles[i];
            cr.age += dt;
            if (cr.age >= cr.life) {
              sh.crackles.splice(i, 1);
              continue;
            }
            cr.x += cr.vx * dt;
            cr.y += cr.vy * dt;
            cr.vx *= Math.pow(0.25, dt);
            cr.vy = cr.vy * Math.pow(0.25, dt) + 85 * dt;
            const cu = cr.age / cr.life;
            const strobe = Math.sin(cr.age * 46 + cr.phase) > -0.15 ? 1.0 : 0.22;
            const ca = (1 - cu) * strobe * envEnd;
            drawGlow(ctx, cr.color, cr.x, cr.y, cr.size * 1.0, ca * 0.75);
            drawStarGlint(ctx, cr.x, cr.y, cr.size * (1 - cu * 0.35), ca, cr.phase + cr.age * 4);
          }
        }

        ctx.restore();
      }
    });
  }

  // =========================================================================
  // 5. RAIN (2x Thumbs Down) — Volumetric storm clouds, sheet & branching lightning, 3-layer rain
  // =========================================================================
  function buildLightningBolt(startX, startY, endY) {
    const segs = [];
    function subdivide(x0, y0, x1, y1, disp, depth, width, alpha) {
      if (depth === 0) {
        segs.push({ x0, y0, x1, y1, width, alpha });
        return;
      }
      const mx = (x0 + x1) * 0.5 + rand(-disp, disp);
      const my = (y0 + y1) * 0.5 + rand(-disp * 0.22, disp * 0.22);
      subdivide(x0, y0, mx, my, disp * 0.56, depth - 1, width, alpha);
      subdivide(mx, my, x1, y1, disp * 0.56, depth - 1, width, alpha);

      // Fork crisp branches along upper/mid main trunk
      if (depth >= 2 && width >= 2.2 && Math.random() < 0.58) {
        const dir = Math.random() < 0.5 ? -1 : 1;
        const bx = mx + dir * rand(55, 145) * (depth / 4);
        const by = my + rand(65, 165) * (depth / 4);
        subdivide(mx, my, bx, by, disp * 0.45, Math.max(1, depth - 2), width * 0.52, alpha * 0.72);
      }
    }
    const endX = startX + rand(-W * 0.10, W * 0.10);
    subdivide(startX, startY, endX, endY, Math.min(95, W * 0.08), 4, 3.4, 1.0);
    return { originX: startX, originY: startY, segs };
  }

  function boltFlicker(dtFromStart) {
    if (!Number.isFinite(dtFromStart) || dtFromStart < 0 || dtFromStart >= 0.34) return 0;
    // Realistic lightning multi-pulse restrike envelope
    if (dtFromStart < 0.045) return smoothstep(0, 0.02, dtFromStart);
    if (dtFromStart < 0.095) return lerp(1.0, 0.22, (dtFromStart - 0.045) / 0.05);
    if (dtFromStart < 0.145) return lerp(0.22, 0.96, (dtFromStart - 0.095) / 0.05);
    return Math.pow(Math.max(0, 1 - (dtFromStart - 0.145) / 0.195), 2.2) * 0.96;
  }

  function spawnRain() {
    // 3-layer parallax slanted rain streaks
    const drops = [];
    const rainLayers = [
      { layer: 0, count: 105, len: [16, 28], spd: [560, 740], lw: 1.0, alpha: [0.16, 0.30] },
      { layer: 1, count: 85, len: [28, 46], spd: [840, 1120], lw: 1.5, alpha: [0.30, 0.54] },
      { layer: 2, count: 55, len: [48, 80], spd: [1260, 1680], lw: 2.3, alpha: [0.54, 0.86] }
    ];
    for (const def of rainLayers) {
      for (let i = 0; i < def.count; i++) {
        drops.push({
          layer: def.layer,
          x: rand(-W * 0.1, W * 1.22),
          y: rand(-H, H),
          len: rand(def.len[0], def.len[1]),
          spd: rand(def.spd[0], def.spd[1]),
          lw: def.lw,
          alpha: rand(def.alpha[0], def.alpha[1])
        });
      }
    }

    // Bottom splash mist ripples for foreground drops
    const splashes = [];

    // Layered volumetric storm cloud puffs along top edge (back, mid, front)
    const clouds = [];
    for (let layer = 0; layer < 3; layer++) {
      const count = layer === 0 ? 11 : layer === 1 ? 13 : 10;
      for (let i = 0; i < count; i++) {
        const baseX = ((i + rand(-0.25, 0.25)) / Math.max(1, count - 1)) * (W + 180) - 90;
        clouds.push({
          layer,
          x: baseX,
          y: layer === 0 ? rand(22, 68) : layer === 1 ? rand(10, 56) : rand(-6, 42),
          rx: rand(95, 175) * (1 - layer * 0.08),
          ry: rand(46, 86) * (1 - layer * 0.08),
          vx: (layer === 0 ? 10 : layer === 1 ? 18 : 26) * (i % 2 === 0 ? 1 : -0.7),
          phase: rand(0, TAU)
        });
      }
    }

    // 2 crisp branching procedural lightning bolts
    const bolts = [
      { start: 0.92, bolt: buildLightningBolt(rand(W * 0.20, W * 0.44), 52, rand(H * 0.62, H * 0.80)) },
      { start: 2.38, bolt: buildLightningBolt(rand(W * 0.56, W * 0.80), 48, rand(H * 0.64, H * 0.82)) }
    ];

    // Internal cloud-to-cloud sheet lightning flashes
    const sheetFlashes = [
      { start: 0.52, dur: 0.28, x: rand(W * 0.18, W * 0.42), y: 46, r: rand(160, 240) },
      { start: 0.92, dur: 0.34, x: bolts[0].bolt.originX, y: 52, r: rand(220, 300) },
      { start: 1.72, dur: 0.26, x: rand(W * 0.45, W * 0.72), y: 42, r: rand(180, 260) },
      { start: 2.38, dur: 0.34, x: bolts[1].bolt.originX, y: 48, r: rand(220, 310) },
      { start: 3.18, dur: 0.24, x: rand(W * 0.25, W * 0.55), y: 44, r: rand(170, 240) }
    ];

    const slant = 0.21;

    pushEffect({
      age: 0,
      dur: 4.6,
      render(dt) {
        this.age += dt;
        const env = smoothstep(0, 0.48, this.age) * clamp((this.dur - this.age) / 0.78, 0, 1);
        if (env <= 0.005) return;

        // Compute total lightning illumination for subtle scene/rain bounce
        let lightningGlow = 0;
        for (const b of bolts) {
          const fl = boltFlicker(this.age - b.start);
          if (Number.isFinite(fl) && fl > lightningGlow) lightningGlow = fl;
        }

        if (lightningGlow > 0.02) {
          ctx.fillStyle = `rgba(195, 222, 255, ${lightningGlow * 0.14 * env})`;
          ctx.fillRect(0, 0, W, H);
        }

        // Subtle misty atmospheric veil along bottom edge
        const mistH = H * 0.24;
        const mistGrad = ctx.createLinearGradient(0, H, 0, H - mistH);
        mistGrad.addColorStop(0, `rgba(148, 197, 255, ${(0.16 + lightningGlow * 0.08) * env})`);
        mistGrad.addColorStop(0.55, `rgba(100, 145, 200, ${0.06 * env})`);
        mistGrad.addColorStop(1, "rgba(100, 145, 200, 0)");
        ctx.fillStyle = mistGrad;
        ctx.fillRect(0, H - mistH, W, mistH);

        // 3-layer parallax slanted rain streaks
        ctx.save();
        ctx.lineCap = "round";
        for (const d of drops) {
          d.y += d.spd * dt;
          d.x -= d.spd * slant * dt;
          if (d.y > H + 30) {
            if (d.layer === 2 && splashes.length < 36 && Math.random() < 0.45) {
              splashes.push({
                x: clamp(d.x, 20, W - 20),
                y: H - rand(6, 26),
                age: 0,
                life: rand(0.18, 0.30),
                r: rand(7, 15)
              });
            }
            d.y = rand(-110, -14);
            d.x = rand(-40, W + H * slant + 60);
          }

          const x2 = d.x - d.len * slant;
          const y2 = d.y + d.len;
          const boost = 1 + lightningGlow * (d.layer === 2 ? 0.45 : 0.22);
          ctx.globalAlpha = clamp(d.alpha * env * boost, 0, 1);
          ctx.lineWidth = d.lw;

          if (d.layer === 2) {
            const rg = ctx.createLinearGradient(d.x, d.y, x2, y2);
            rg.addColorStop(0, "rgba(147, 197, 253, 0)");
            rg.addColorStop(0.55, "rgba(191, 219, 254, 0.75)");
            rg.addColorStop(1, "rgba(255, 255, 255, 0.98)");
            ctx.strokeStyle = rg;
          } else if (d.layer === 1) {
            ctx.strokeStyle = "#93c5fd";
          } else {
            ctx.strokeStyle = "#94a3b8";
          }

          ctx.beginPath();
          ctx.moveTo(d.x, d.y);
          ctx.lineTo(x2, y2);
          ctx.stroke();
        }
        ctx.restore();

        // Bottom mist splash ripples
        if (splashes.length > 0) {
          ctx.save();
          ctx.strokeStyle = "#dbeafe";
          ctx.lineWidth = 1.2;
          for (let i = splashes.length - 1; i >= 0; i--) {
            const sp = splashes[i];
            sp.age += dt;
            if (sp.age >= sp.life) {
              splashes.splice(i, 1);
              continue;
            }
            const u = sp.age / sp.life;
            ctx.globalAlpha = (1 - u) * 0.42 * env;
            ctx.beginPath();
            ctx.ellipse(sp.x, sp.y, sp.r * (0.3 + u * 0.9), sp.r * 0.28 * (0.3 + u * 0.9), 0, 0, TAU);
            ctx.stroke();
          }
          ctx.restore();
        }

        // Branching procedural lightning bolts (rendered behind front cloud bank)
        for (const item of bolts) {
          const fl = boltFlicker(this.age - item.start);
          if (!Number.isFinite(fl) || fl <= 0.02) continue;
          const b = item.bolt;

          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          ctx.lineCap = "round";
          ctx.lineJoin = "round";

          // Pass 1: Wide atmospheric electric violet-blue glow
          for (const s of b.segs) {
            ctx.strokeStyle = "rgba(96, 165, 250, 0.45)";
            ctx.globalAlpha = fl * s.alpha * 0.65 * env;
            ctx.lineWidth = s.width * 5.2;
            ctx.beginPath();
            ctx.moveTo(s.x0, s.y0);
            ctx.lineTo(s.x1, s.y1);
            ctx.stroke();
          }
          // Pass 2: Bright cyan-white inner aura
          for (const s of b.segs) {
            ctx.strokeStyle = "#bae6fd";
            ctx.globalAlpha = fl * s.alpha * 0.85 * env;
            ctx.lineWidth = s.width * 2.1;
            ctx.beginPath();
            ctx.moveTo(s.x0, s.y0);
            ctx.lineTo(s.x1, s.y1);
            ctx.stroke();
          }
          // Pass 3: Razor-sharp hot white bolt core
          for (const s of b.segs) {
            ctx.strokeStyle = "#ffffff";
            ctx.globalAlpha = fl * s.alpha * env;
            ctx.lineWidth = Math.max(0.9, s.width * 0.85);
            ctx.beginPath();
            ctx.moveTo(s.x0, s.y0);
            ctx.lineTo(s.x1, s.y1);
            ctx.stroke();
          }
          ctx.restore();
        }

        // Volumetric storm clouds rolling across top edge + internal cloud-to-cloud sheet lightning
        const drawCloudLayer = (layerIdx) => {
          ctx.save();
          for (const c of clouds) {
            if (c.layer !== layerIdx) continue;
            c.x += c.vx * dt;
            const bobY = c.y + Math.sin(this.age * 0.9 + c.phase) * 4;

            ctx.save();
            ctx.translate(c.x, bobY);
            ctx.scale(1, c.ry / c.rx);
            const g = ctx.createRadialGradient(0, -c.rx * 0.14, c.rx * 0.12, 0, 0, c.rx);
            if (layerIdx === 0) {
              g.addColorStop(0.0, `rgba(51, 65, 85, ${0.86 * env})`);
              g.addColorStop(0.60, `rgba(30, 41, 59, ${0.72 * env})`);
              g.addColorStop(1.0, "rgba(15, 23, 42, 0)");
            } else if (layerIdx === 1) {
              g.addColorStop(0.0, `rgba(71, 85, 105, ${0.82 * env})`);
              g.addColorStop(0.58, `rgba(30, 41, 59, ${0.64 * env})`);
              g.addColorStop(1.0, "rgba(15, 23, 42, 0)");
            } else {
              g.addColorStop(0.0, `rgba(100, 116, 139, ${0.72 * env})`);
              g.addColorStop(0.55, `rgba(51, 65, 85, ${0.50 * env})`);
              g.addColorStop(1.0, "rgba(15, 23, 42, 0)");
            }
            ctx.fillStyle = g;
            ctx.beginPath();
            ctx.arc(0, 0, c.rx, 0, TAU);
            ctx.fill();
            ctx.restore();
          }
          ctx.restore();
        };

        drawCloudLayer(0);

        // Internal cloud-to-cloud sheet lightning nestled between back and front cloud banks
        ctx.save();
        ctx.globalCompositeOperation = "lighter";
        for (const sf of sheetFlashes) {
          const fl = boltFlicker((this.age - sf.start) * (0.34 / sf.dur));
          if (!Number.isFinite(fl) || fl <= 0.02) continue;
          const sg = ctx.createRadialGradient(sf.x, sf.y, 0, sf.x, sf.y, sf.r);
          sg.addColorStop(0.0, `rgba(224, 242, 254, ${0.85 * fl * env})`);
          sg.addColorStop(0.40, `rgba(129, 140, 248, ${0.42 * fl * env})`);
          sg.addColorStop(1.0, "rgba(56, 189, 248, 0)");
          ctx.fillStyle = sg;
          ctx.beginPath();
          ctx.ellipse(sf.x, sf.y, sf.r * 1.35, sf.r * 0.55, 0, 0, TAU);
          ctx.fill();
        }
        ctx.restore();

        drawCloudLayer(1);
        drawCloudLayer(2);
      }
    });
  }

  // =========================================================================
  // 6. LASERS (2x Rock-On) — Volumetric concert cones, lens flares & illuminated dust
  // =========================================================================
  function spawnLasers() {
    const palette = ["#00f5d4", "#ff00d4", "#9d4edd", "#ffd60a", "#38bdf8", "#ff2a85"];

    // 4 synchronized emitter hubs: top-left, top-right, mid-left, mid-right
    const emitters = [
      { nx: 0, ny: 0, baseAngles: [0.36, 0.56, 0.78, 1.00], dir: 1, color: "#00f5d4" },
      { nx: 1, ny: 0, baseAngles: [Math.PI - 0.36, Math.PI - 0.56, Math.PI - 0.78, Math.PI - 1.00], dir: -1, color: "#ff00d4" },
      { nx: 0, ny: 0.44, baseAngles: [-0.30, -0.06, 0.18, 0.42], dir: 1, color: "#9d4edd" },
      { nx: 1, ny: 0.44, baseAngles: [Math.PI + 0.30, Math.PI + 0.06, Math.PI - 0.18, Math.PI - 0.42], dir: -1, color: "#ffd60a" }
    ];

    const beams = [];
    emitters.forEach((em, eIdx) => {
      em.baseAngles.forEach((ba, bIdx) => {
        const col = palette[(eIdx * 2 + bIdx) % palette.length];
        beams.push({
          eIdx,
          nx: em.nx,
          ny: em.ny,
          ox: em.nx * W,
          oy: em.ny * H,
          baseAngle: ba,
          sweepAmp: 0.24 + (bIdx % 2) * 0.14,
          sweepFreq: 1.85 + (eIdx % 2) * 0.35,
          harmAmp: 0.07,
          harmFreq: 3.7,
          phase: bIdx * 0.52 + eIdx * 0.78,
          dir: em.dir,
          coneSpread: rand(0.036, 0.056),
          coreW: rand(2.2, 3.4),
          color: col,
          rgb: hexToRgb(col),
          // Live frame-computed ray state for dust illumination
          dx: 1, dy: 0, intensity: 0
        });
      });
    });

    // Floating atmospheric bokeh dust motes illuminated dynamically in beam paths
    const motes = [];
    for (let i = 0; i < 78; i++) {
      motes.push({
        x: rand(W * 0.04, W * 0.96),
        y: rand(H * 0.04, H * 0.96),
        vx: rand(-14, 14),
        vy: rand(-22, -6),
        r: rand(2.2, 7.2),
        phase: rand(0, TAU)
      });
    }

    pushEffect({
      age: 0,
      dur: 4.2,
      render(dt) {
        this.age += dt;
        const env = smoothstep(0, 0.26, this.age) * clamp((this.dur - this.age) / 0.62, 0, 1);
        if (env <= 0.005) return;

        const diag = Math.hypot(W, H) * 1.18;
        const beat = 0.80 + 0.20 * Math.pow(0.5 + 0.5 * Math.sin(this.age * 10.5), 2);

        ctx.save();
        ctx.globalCompositeOperation = "lighter";

        // Update & draw volumetric concert laser beams
        for (const b of beams) {
          b.ox = b.nx * W;
          b.oy = b.ny * H;
          const ang =
            b.baseAngle +
            b.dir * (
              Math.sin(this.age * b.sweepFreq + b.phase) * b.sweepAmp +
              Math.sin(this.age * b.harmFreq + b.phase * 1.7) * b.harmAmp
            );
          const dx = Math.cos(ang);
          const dy = Math.sin(ang);
          b.dx = dx;
          b.dy = dy;
          const nx = -dy;
          const ny = dx;

          const shimmer = 0.76 + 0.24 * Math.sin(this.age * 18 + b.phase * 3);
          const intensity = env * beat * shimmer;
          b.intensity = intensity;

          const ex = b.ox + dx * diag;
          const ey = b.oy + dy * diag;
          const [r, g, bl] = b.rgb;

          // 1. Wide translucent volumetric atmospheric light cone
          const nearHalf = 4;
          const farHalf = diag * b.coneSpread;
          const coneGrad = ctx.createLinearGradient(b.ox, b.oy, ex, ey);
          coneGrad.addColorStop(0.0, `rgba(${r},${g},${bl},${0.34 * intensity})`);
          coneGrad.addColorStop(0.32, `rgba(${r},${g},${bl},${0.16 * intensity})`);
          coneGrad.addColorStop(0.75, `rgba(${r},${g},${bl},${0.05 * intensity})`);
          coneGrad.addColorStop(1.0, `rgba(${r},${g},${bl},0)`);

          ctx.fillStyle = coneGrad;
          ctx.beginPath();
          ctx.moveTo(b.ox + nx * nearHalf, b.oy + ny * nearHalf);
          ctx.lineTo(ex + nx * farHalf, ey + ny * farHalf);
          ctx.lineTo(ex - nx * farHalf, ey - ny * farHalf);
          ctx.lineTo(b.ox - nx * nearHalf, b.oy - ny * nearHalf);
          ctx.closePath();
          ctx.fill();

          // 2. Focused inner neon sheath
          const sheathFar = diag * b.coneSpread * 0.22;
          const sheathGrad = ctx.createLinearGradient(b.ox, b.oy, ex, ey);
          sheathGrad.addColorStop(0.0, `rgba(${r},${g},${bl},${0.78 * intensity})`);
          sheathGrad.addColorStop(0.45, `rgba(${r},${g},${bl},${0.42 * intensity})`);
          sheathGrad.addColorStop(1.0, `rgba(${r},${g},${bl},0)`);

          ctx.fillStyle = sheathGrad;
          ctx.beginPath();
          ctx.moveTo(b.ox + nx * 2.5, b.oy + ny * 2.5);
          ctx.lineTo(ex + nx * sheathFar, ey + ny * sheathFar);
          ctx.lineTo(ex - nx * sheathFar, ey - ny * sheathFar);
          ctx.lineTo(b.ox - nx * 2.5, b.oy - ny * 2.5);
          ctx.closePath();
          ctx.fill();

          // 3. Razor-sharp hot-white glowing core
          const coreGrad = ctx.createLinearGradient(b.ox, b.oy, ex, ey);
          coreGrad.addColorStop(0.0, `rgba(255,255,255,${0.98 * intensity})`);
          coreGrad.addColorStop(0.55, `rgba(255,255,255,${0.72 * intensity})`);
          coreGrad.addColorStop(1.0, "rgba(255,255,255,0)");

          ctx.strokeStyle = coreGrad;
          ctx.lineWidth = b.coreW;
          ctx.beginPath();
          ctx.moveTo(b.ox, b.oy);
          ctx.lineTo(ex, ey);
          ctx.stroke();
        }

        // Bright starburst lens flares at emitter edges
        for (let i = 0; i < emitters.length; i++) {
          const em = emitters[i];
          const flarePulse = (0.82 + 0.18 * Math.sin(this.age * 14 + i * 1.5)) * env;
          const fx = em.nx === 0 ? 4 : em.nx * W - 4;
          const fy = em.ny === 0 ? 4 : em.ny * H;

          drawGlow(ctx, em.color, fx, fy, 92 * flarePulse, 0.85 * flarePulse);
          drawStarGlint(ctx, fx, fy, 64 * flarePulse, 0.95 * flarePulse, this.age * 0.7 + i);

          // Anamorphic horizontal concert lens streak
          const streakW = 135 * flarePulse;
          const ag = ctx.createLinearGradient(fx - streakW, fy, fx + streakW, fy);
          ag.addColorStop(0, "rgba(255,255,255,0)");
          ag.addColorStop(0.5, `rgba(255,255,255,${0.72 * flarePulse})`);
          ag.addColorStop(1, "rgba(255,255,255,0)");
          ctx.fillStyle = ag;
          ctx.fillRect(fx - streakW, fy - 2.2, streakW * 2, 4.4);
        }

        // Shimmering floating bokeh dust motes illuminated in the beam paths
        for (const m of motes) {
          m.x += m.vx * dt;
          m.y += m.vy * dt;
          if (m.y < -15) { m.y = H + 15; m.x = rand(W * 0.04, W * 0.96); }
          if (m.x < -15) m.x = W + 15;
          if (m.x > W + 15) m.x = -15;

          // Compute peak illumination from any laser cone sweeping over this mote
          let bestLit = 0;
          let bestColor = "#ffffff";
          for (const b of beams) {
            const rx = m.x - b.ox;
            const ry = m.y - b.oy;
            const proj = rx * b.dx + ry * b.dy;
            if (proj < 24 || proj > diag) continue;
            const perp = Math.abs(rx * (-b.dy) + ry * b.dx);
            const coneHalf = 10 + proj * b.coneSpread * 1.15;
            if (perp < coneHalf) {
              const lit = Math.pow(1 - perp / coneHalf, 1.5) * b.intensity;
              if (lit > bestLit) {
                bestLit = lit;
                bestColor = b.color;
              }
            }
          }

          if (bestLit > 0.05) {
            const twinkle = 0.65 + 0.35 * Math.sin(this.age * 11 + m.phase);
            const a = clamp(bestLit * twinkle, 0, 1);
            drawGlow(ctx, bestColor, m.x, m.y, m.r * 2.5, a * 0.85);
            if (bestLit > 0.42) {
              drawStarGlint(ctx, m.x, m.y, m.r * 2.1, a * 0.9, m.phase + this.age * 2);
            }
          }
        }

        ctx.restore();
      }
    });
  }

  // =========================================================================
  // 7 & 8. THUMBS UP & THUMBS DOWN — Apple glassmorphic 3D badge + custom vector icon
  // =========================================================================
  function drawVectorThumbIcon(c, radius, isDown) {
    // Pure Canvas Bezier + 3D gradient hand icon (zero emoji fonts), physically top-lit for both up & down
    const s = radius / 100;
    const fy = isDown ? -1 : 1;
    const yOf = (y) => y * fy * s;
    const xOf = (x) => x * s;

    c.save();
    // Center icon visually inside the glass sphere
    c.translate(2.5 * s, (isDown ? -8.5 : 8.5) * s);

    // Subtle soft drop shadow beneath icon inside the glass sphere
    c.save();
    c.translate(0, 4.5 * s);
    c.globalAlpha *= 0.32;
    c.fillStyle = "#090d1a";
    buildHandPath(c, xOf, yOf);
    c.fill();
    buildCuffPath(c, xOf, yOf, isDown, s);
    c.fill();
    c.restore();

    // --- Sleek wrist cuff ---
    const cuffTopY = isDown ? -36 * s : -12 * s;
    const cuffGrad = c.createLinearGradient(-52 * s, cuffTopY, -28 * s, cuffTopY + 48 * s);
    if (isDown) {
      cuffGrad.addColorStop(0, "#ffe4e6");
      cuffGrad.addColorStop(0.35, "#f43f5e");
      cuffGrad.addColorStop(1, "#881337");
    } else {
      cuffGrad.addColorStop(0, "#e0f2fe");
      cuffGrad.addColorStop(0.35, "#0284c7");
      cuffGrad.addColorStop(1, "#0c4a6e");
    }
    c.fillStyle = cuffGrad;
    buildCuffPath(c, xOf, yOf, isDown, s);
    c.fill();

    // Cuff specular highlight + crisp edge + button dot
    c.strokeStyle = "rgba(255,255,255,0.58)";
    c.lineWidth = Math.max(1.2, 2.2 * s);
    c.stroke();

    c.fillStyle = "rgba(255,255,255,0.88)";
    c.beginPath();
    c.arc(xOf(-41), yOf(24), 3.4 * s, 0, TAU);
    c.fill();

    // --- 3D Sculpted Golden Hand + Thumb ---
    // Keep light source consistently top-left regardless of up/down orientation
    const handGrad = c.createLinearGradient(-24 * s, -54 * s, 44 * s, 46 * s);
    handGrad.addColorStop(0.0, "#fff8db");
    handGrad.addColorStop(0.24, "#fde047");
    handGrad.addColorStop(0.62, "#f59e0b");
    handGrad.addColorStop(1.0, "#b45309");

    c.fillStyle = handGrad;
    buildHandPath(c, xOf, yOf);
    c.fill();

    // Clip to hand for 3D specular highlights & warm rim bounce
    c.save();
    buildHandPath(c, xOf, yOf);
    c.clip();

    // Upper specular dome sheen (top-left of raised thumb or top of palm)
    const sheenGrad = c.createRadialGradient(-8 * s, -34 * s, 2 * s, -4 * s, -22 * s, 44 * s);
    sheenGrad.addColorStop(0, "rgba(255, 255, 255, 0.72)");
    sheenGrad.addColorStop(0.55, "rgba(255, 255, 255, 0.14)");
    sheenGrad.addColorStop(1, "rgba(255, 255, 255, 0)");
    c.fillStyle = sheenGrad;
    c.fillRect(-60 * s, -65 * s, 120 * s, 130 * s);

    // Subtle specular highlight along thumb ridge
    c.fillStyle = "rgba(255,255,255,0.48)";
    c.beginPath();
    c.ellipse(xOf(2), yOf(-34), 4.5 * s, 12.5 * s, (isDown ? -0.18 : 0.18), 0, TAU);
    c.fill();

    // Soft knuckle gloss on curled fingers
    for (const ky of [-8, 4, 16, 28]) {
      c.fillStyle = "rgba(255,255,255,0.28)";
      c.beginPath();
      c.ellipse(xOf(31), yOf(ky), 8.0 * s, 2.8 * s, 0, 0, TAU);
      c.fill();
    }

    // Warm inner finger crease lines for unmistakable crisp finger separation
    c.lineCap = "round";
    for (const cy of [-2, 10, 22]) {
      c.strokeStyle = "rgba(146, 64, 14, 0.58)";
      c.lineWidth = Math.max(1.2, 2.4 * s);
      c.beginPath();
      c.moveTo(xOf(21), yOf(cy));
      c.lineTo(xOf(37), yOf(cy));
      c.stroke();
    }

    // Subtle thumb-base palm crease
    c.strokeStyle = "rgba(146, 64, 14, 0.42)";
    c.lineWidth = Math.max(1.0, 2.0 * s);
    c.beginPath();
    c.moveTo(xOf(10), yOf(-14));
    c.quadraticCurveTo(xOf(2), yOf(-10), xOf(1), yOf(-1));
    c.stroke();

    c.restore();

    // Crisp luminous rim around hand silhouette
    c.strokeStyle = "rgba(255, 251, 235, 0.68)";
    c.lineWidth = Math.max(1.2, 2.1 * s);
    buildHandPath(c, xOf, yOf);
    c.stroke();

    c.restore();
  }

  function buildCuffPath(c, xOf, yOf, isDown, s) {
    const topY = isDown ? yOf(36) : yOf(-12);
    roundedRectPath(c, xOf(-52), topY, 22 * s, 48 * s, 6.5 * s);
  }

  function buildHandPath(c, xOf, yOf) {
    c.beginPath();
    c.moveTo(xOf(-24), yOf(-8));
    // Back of thumb rising smoothly into rounded fingertip
    c.bezierCurveTo(xOf(-14), yOf(-12), xOf(-8), yOf(-28), xOf(-5), yOf(-46));
    c.bezierCurveTo(xOf(-3), yOf(-55), xOf(11), yOf(-56), xOf(13), yOf(-44));
    // Inner thumb descending into top of index finger
    c.bezierCurveTo(xOf(15), yOf(-34), xOf(12), yOf(-22), xOf(10), yOf(-14));
    c.lineTo(xOf(34), yOf(-14));
    // 4 stacked curled fingers stepping naturally from index to pinky
    c.bezierCurveTo(xOf(46), yOf(-14), xOf(48), yOf(-2), xOf(36), yOf(-2));
    c.bezierCurveTo(xOf(47), yOf(-2), xOf(47), yOf(10), xOf(35), yOf(10));
    c.bezierCurveTo(xOf(44), yOf(10), xOf(44), yOf(22), xOf(32), yOf(22));
    c.bezierCurveTo(xOf(39), yOf(22), xOf(39), yOf(34), xOf(26), yOf(34));
    // Bottom of palm back to wrist
    c.lineTo(xOf(-14), yOf(34));
    c.bezierCurveTo(xOf(-22), yOf(34), xOf(-24), yOf(30), xOf(-24), yOf(24));
    c.closePath();
  }

  function spawnThumbBadge(isDown, anchor) {
    const validAnchor = anchor && Number.isFinite(anchor.x) && Number.isFinite(anchor.y);
    const ax = validAnchor ? (mirrorMode ? (1.0 - anchor.x) : anchor.x) : 0.78;
    const ay = validAnchor ? anchor.y : 0.32;
    const bx = clamp(ax * W, W * 0.16, W * 0.84);
    const by = clamp(ay * H - 55, H * 0.22, H * 0.72);

    const theme = isDown
      ? {
          glow: "#fb7185",
          ring: "#fda4af",
          glassTop: "rgba(255, 228, 232, 0.90)",
          glassMid: "rgba(225, 29, 72, 0.76)",
          glassDeep: "rgba(76, 5, 25, 0.86)",
          caustic: "rgba(253, 164, 175, 0.65)",
          sparkle: ["#ffe4e6", "#fda4af", "#fde68a", "#ffffff"]
        }
      : {
          glow: "#38bdf8",
          ring: "#7dd3fc",
          glassTop: "rgba(224, 247, 255, 0.92)",
          glassMid: "rgba(14, 165, 233, 0.76)",
          glassDeep: "rgba(12, 34, 72, 0.86)",
          caustic: "rgba(125, 211, 252, 0.68)",
          sparkle: ["#e0f2fe", "#7dd3fc", "#fef08a", "#ffffff"]
        };

    // Orbiting micro-sparkles around the 3D glass sphere
    const orbiters = [];
    for (let i = 0; i < 16; i++) {
      orbiters.push({
        angle: (i / 16) * TAU + rand(-0.18, 0.18),
        speed: rand(1.15, 2.25) * (i % 2 === 0 ? 1 : -1),
        orbitRX: rand(1.18, 1.56),
        orbitRY: rand(0.42, 0.95),
        tilt: rand(-0.65, 0.65),
        size: rand(4.5, 10.5),
        phase: rand(0, TAU),
        color: theme.sparkle[i % theme.sparkle.length]
      });
    }

    pushEffect({
      age: 0,
      dur: 3.0,
      render(dt) {
        this.age += dt;
        const t = this.age;
        const r = Math.min(W, H) * 0.112;
        if (r <= 0.5) return;

        // Damped spring pop-in
        let scale = 1.0;
        let popRot = 0;
        if (t < 0.42) {
          const u = t / 0.42;
          scale = 1 - Math.exp(-7.5 * u) * Math.cos(u * Math.PI * 2.45);
          popRot = (isDown ? 0.22 : -0.22) * Math.exp(-6.5 * u) * Math.cos(u * Math.PI * 2.0);
        }
        const alpha = smoothstep(0, 0.14, t) * clamp((this.dur - t) / 0.50, 0, 1);
        if (alpha <= 0.005) return;

        const floatY = by - t * 22 + Math.sin(t * 3.4) * 5.5;
        const breath = 1 + 0.022 * Math.sin(t * 3.4);

        // 1. Expanding shockwave ripple rings on pop-in
        ctx.save();
        ctx.globalCompositeOperation = "lighter";
        for (let k = 0; k < 2; k++) {
          const rt = t - k * 0.11;
          if (rt > 0 && rt < 0.72) {
            const ru = rt / 0.72;
            const rr = r * lerp(0.85, 2.35 + k * 0.28, 1 - Math.pow(1 - ru, 2.5));
            const ra = Math.pow(1 - ru, 1.8) * 0.75 * alpha;
            ctx.strokeStyle = theme.ring;
            ctx.globalAlpha = ra;
            ctx.lineWidth = lerp(4.5, 0.8, ru);
            ctx.beginPath();
            ctx.arc(bx, floatY, rr, 0, TAU);
            ctx.stroke();
          }
        }
        // Soft luminous ambient bloom behind sphere
        drawSoftHalo(ctx, theme.glow, bx, floatY, r * 2.15 * scale, alpha * 0.62);
        ctx.restore();

        // Helper to draw back/front half of orbiting 3D micro-sparkles
        const drawOrbiters = (frontPass) => {
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          const burst = smoothstep(0, 0.28, t);
          for (const o of orbiters) {
            const a = o.angle + t * o.speed;
            const z = Math.sin(a);
            if (frontPass ? z < 0 : z >= 0) continue;
            const lx = Math.cos(a) * r * o.orbitRX * burst;
            const ly = Math.sin(a) * r * o.orbitRY * burst;
            const cosT = Math.cos(o.tilt), sinT = Math.sin(o.tilt);
            const sx = bx + lx * cosT - ly * sinT;
            const sy = floatY + lx * sinT + ly * cosT;
            const depthScale = 0.72 + 0.38 * ((z + 1) * 0.5);
            const tw = 0.55 + 0.45 * Math.sin(t * 11 + o.phase);
            const oa = alpha * tw * (frontPass ? 0.96 : 0.48);
            drawGlow(ctx, o.color, sx, sy, o.size * 1.15 * depthScale, oa * 0.65);
            drawStarGlint(ctx, sx, sy, o.size * 1.15 * depthScale, oa, t * 2.5 + o.phase);
          }
          ctx.restore();
        };

        // Back-orbiting sparkles
        drawOrbiters(false);

        // 2. Frosted Apple-style Glassmorphic 3D Sphere
        ctx.save();
        ctx.translate(bx, floatY);
        ctx.rotate(popRot);
        ctx.scale(scale * breath, scale * breath);
        ctx.globalAlpha = alpha;

        // Grounding soft drop shadow (fast radial gradient)
        const shGrad = ctx.createRadialGradient(0, r * 0.16, r * 0.35, 0, r * 0.16, r * 1.24);
        shGrad.addColorStop(0, "rgba(2, 6, 23, 0.48)");
        shGrad.addColorStop(0.7, "rgba(2, 6, 23, 0.16)");
        shGrad.addColorStop(1, "rgba(2, 6, 23, 0)");
        ctx.fillStyle = shGrad;
        ctx.beginPath();
        ctx.arc(0, r * 0.16, r * 1.24, 0, TAU);
        ctx.fill();

        // Main frosted glass sphere gradient
        const g = ctx.createRadialGradient(-r * 0.32, -r * 0.38, r * 0.08, 0, r * 0.05, r * 1.16);
        g.addColorStop(0.0, theme.glassTop);
        g.addColorStop(0.46, theme.glassMid);
        g.addColorStop(0.88, theme.glassDeep);
        g.addColorStop(1.0, "rgba(10, 15, 32, 0.92)");
        ctx.fillStyle = g;
        ctx.beginPath();
        ctx.arc(0, 0, r, 0, TAU);
        ctx.fill();

        // Clip interior of glass sphere for caustics & specular reflections
        ctx.save();
        ctx.beginPath();
        ctx.arc(0, 0, r, 0, TAU);
        ctx.clip();

        // Bottom refracted caustic crescent (visionOS / crystal glass depth)
        const caust = ctx.createRadialGradient(r * 0.18, r * 0.78, r * 0.05, r * 0.10, r * 0.62, r * 0.85);
        caust.addColorStop(0.0, theme.caustic);
        caust.addColorStop(0.50, "rgba(255,255,255,0.12)");
        caust.addColorStop(1.0, "rgba(255,255,255,0)");
        ctx.fillStyle = caust;
        ctx.fillRect(-r, -r, r * 2, r * 2);

        // Top-left frosted specular glass dome reflection
        const dome = ctx.createLinearGradient(-r * 0.72, -r * 0.95, 0, -r * 0.05);
        dome.addColorStop(0.0, "rgba(255, 255, 255, 0.72)");
        dome.addColorStop(0.55, "rgba(255, 255, 255, 0.16)");
        dome.addColorStop(1.0, "rgba(255, 255, 255, 0)");
        ctx.fillStyle = dome;
        ctx.beginPath();
        ctx.ellipse(-r * 0.18, -r * 0.56, r * 0.68, r * 0.36, -0.26, 0, TAU);
        ctx.fill();

        // Subtle frosted inner ring highlight
        ctx.strokeStyle = "rgba(255, 255, 255, 0.24)";
        ctx.lineWidth = Math.max(1.2, r * 0.024);
        ctx.beginPath();
        ctx.arc(0, 0, r * 0.91, 0, TAU);
        ctx.stroke();

        ctx.restore();

        // 3. Custom crisp vector-drawn Thumbs-Up / Thumbs-Down icon
        drawVectorThumbIcon(ctx, r * 0.88, isDown);

        // 4. Crisp outer specular rim light (directional glass bezel)
        const rimGrad = ctx.createLinearGradient(-r * 0.75, -r * 0.75, r * 0.75, r * 0.75);
        rimGrad.addColorStop(0.0, "rgba(255, 255, 255, 0.92)");
        rimGrad.addColorStop(0.35, "rgba(255, 255, 255, 0.36)");
        rimGrad.addColorStop(0.70, "rgba(255, 255, 255, 0.18)");
        rimGrad.addColorStop(1.0, theme.ring);
        ctx.strokeStyle = rimGrad;
        ctx.lineWidth = Math.max(2.0, r * 0.044);
        ctx.beginPath();
        ctx.arc(0, 0, Math.max(0, r - ctx.lineWidth * 0.35), 0, TAU);
        ctx.stroke();

        ctx.restore();

        // Front-orbiting sparkles
        drawOrbiters(true);
      }
    });
  }

  function triggerEffect(kind, anchor) {
    if (kind === "hearts") spawnHearts();
    else if (kind === "balloons") spawnBalloons();
    else if (kind === "confetti") spawnConfetti();
    else if (kind === "fireworks") spawnFireworks();
    else if (kind === "rain") spawnRain();
    else if (kind === "lasers") spawnLasers();
    else if (kind === "thumbs_up") spawnThumbBadge(false, anchor);
    else if (kind === "thumbs_down") spawnThumbBadge(true, anchor);
    startLoop();
  }

  let rafId = null;
  let lastTs = performance.now();
  let destroyed = false;

  function draw(now) {
    rafId = null;
    const dt = Math.min(0.05, Math.max(0.0, (now - lastTs) * 0.001));
    lastTs = now;
    ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
    ctx.clearRect(0, 0, W, H);

    for (let i = effects.length - 1; i >= 0; i--) {
      effects[i].render(dt);
      if (effects[i].age >= effects[i].dur) {
        effects.splice(i, 1);
      }
    }

    if (effects.length > 0 && !document.hidden && !destroyed) {
      rafId = requestAnimationFrame(draw);
    } else {
      rafId = null;
      if (effects.length === 0) ctx.clearRect(0, 0, W, H);
    }
  }

  function startLoop() {
    if (rafId !== null || destroyed || document.hidden || effects.length === 0) return;
    lastTs = performance.now();
    rafId = requestAnimationFrame(draw);
  }

  function stopLoop() {
    if (rafId !== null) {
      cancelAnimationFrame(rafId);
      rafId = null;
    }
  }

  let lastTriggerId = -1;
  let es = null;
  let connGen = 0;
  let retryTimer = null;
  let retryDelayMs = 500;

  function applyState(st) {
    if (!st || typeof st !== "object") return;
    if (debugMode) {
      if (st.enabled === false) {
        debugTxt.textContent = "Reactions module disabled (--no-reactions).";
        holdBar.style.width = "0%";
      } else {
        const posesTxt = Array.isArray(st.poses) && st.poses.length ? ` [${st.poses.join(", ")}]` : "";
        debugTxt.textContent =
          `REACTIONS | hands=${st.hands ?? 0}${posesTxt} | candidate=${st.candidate || "none"} | last=${st.reaction || "none"}\n` +
          `keys 1-8 preview: 1👍 2👎 3🎈 4🎉 5🎆 6🌧️ 7❤️ 8🤘`;
        const progress = Number.isFinite(st.progress) ? clamp(st.progress, 0, 1) : 0;
        holdBar.style.width = `${Math.round(progress * 100)}%`;
      }
    }
    if (st.enabled === false) return;
    if (typeof st.trigger_id !== "number" || !Number.isFinite(st.trigger_id)) return;
    const tid = st.trigger_id;
    if (lastTriggerId === -1 || tid < lastTriggerId) {
      lastTriggerId = tid;
      if (st.active && st.reaction && st.reaction !== "none") {
        triggerEffect(st.reaction, st.anchor);
      }
      return;
    }
    if (tid > lastTriggerId) {
      lastTriggerId = tid;
      if (st.active && st.reaction && st.reaction !== "none") {
        triggerEffect(st.reaction, st.anchor);
      }
    }
  }

  function disconnect() {
    connGen += 1;
    if (retryTimer !== null) { clearTimeout(retryTimer); retryTimer = null; }
    if (es) { es.close(); es = null; }
  }

  function connect() {
    if (destroyed || document.hidden) return;
    disconnect();
    const myGen = connGen;
    const src = new EventSource("/api/reactions/events");
    es = src;
    src.onopen = () => {
      if (myGen !== connGen || destroyed || es !== src) { src.close(); return; }
      retryDelayMs = 500;
    };
    src.onmessage = (ev) => {
      if (myGen !== connGen || destroyed || es !== src) return;
      try { applyState(JSON.parse(ev.data)); } catch {}
    };
    src.onerror = () => {
      if (myGen !== connGen || destroyed || es !== src) return;
      src.close();
      es = null;
      if (retryTimer !== null) { clearTimeout(retryTimer); retryTimer = null; }
      const delay = retryDelayMs;
      retryDelayMs = Math.min(5000, retryDelayMs * 2);
      retryTimer = setTimeout(() => { retryTimer = null; connect(); }, delay);
    };
  }

  window.addEventListener("online", () => {
    if (destroyed || document.hidden) return;
    retryDelayMs = 500;
    if (!es) connect();
  });

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      stopLoop();
      effects.length = 0;
      ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
      ctx.clearRect(0, 0, W, H);
      disconnect();
    } else {
      retryDelayMs = 500;
      resize();
      connect();
      startLoop();
    }
  });

  window.addEventListener("pagehide", (ev) => {
    if (!ev || !ev.persisted) destroyed = true;
    stopLoop();
    if (ev && ev.persisted) {
      effects.length = 0;
      ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
      ctx.clearRect(0, 0, W, H);
    }
    disconnect();
  });
  window.addEventListener("pageshow", (ev) => {
    if (ev && ev.persisted && !destroyed && !document.hidden) {
      retryDelayMs = 500;
      resize();
      connect();
      startLoop();
    }
  });

  if (debugMode) {
    const PREVIEW = ["thumbs_up", "thumbs_down", "balloons", "confetti", "fireworks", "rain", "hearts", "lasers"];
    window.addEventListener("keydown", (e) => {
      if (e.ctrlKey || e.metaKey || e.altKey) return;
      if (e.key >= "1" && e.key <= "8") {
        triggerEffect(PREVIEW[Number(e.key) - 1], { x: 0.5, y: 0.5 });
      }
    });
  }

  connect();
})();
</script>
</body>
</html>
)HTML";

} // namespace ofe
