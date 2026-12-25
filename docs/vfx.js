// Standalone 60 FPS Canvas VFX engine adapted directly from obs-smartcam's /reactions overlay.
// Supports all 8 Apple-style hand gesture reactions with zero external dependencies and 0% idle CPU.
window.createSmartcamVfx = function createSmartcamVfx(canvas) {
  const ctx = canvas.getContext("2d", { alpha: true });

  let W = 960;
  let H = 540;
  let DPR = 1;
  let paused = false;
  let destroyed = false;

  function resize() {
    if (destroyed) return;
    const rect = canvas.getBoundingClientRect();
    const nextW = Math.round(rect.width || canvas.clientWidth || 0);
    const nextH = Math.round(rect.height || canvas.clientHeight || 0);
    if (nextW <= 0 || nextH <= 0) return;
    const nextDpr = Math.min(2, window.devicePixelRatio || 1);
    const targetW = Math.max(1, Math.floor(nextW * nextDpr));
    const targetH = Math.max(1, Math.floor(nextH * nextDpr));
    if (W === nextW && H === nextH && DPR === nextDpr && canvas.width === targetW && canvas.height === targetH) {
      return;
    }
    W = nextW;
    H = nextH;
    DPR = nextDpr;
    canvas.width = targetW;
    canvas.height = targetH;
    ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
  }
  resize();

  let ro = null;
  if (typeof ResizeObserver !== "undefined") {
    ro = new ResizeObserver(resize);
    ro.observe(canvas);
  }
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
    grad.addColorStop(0.0, "rgba(255,255,255,0.95)");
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
  const MAX_ACTIVE_EFFECTS = 6;
  function pushEffect(fx) {
    if (effects.length >= MAX_ACTIVE_EFFECTS) effects.shift();
    effects.push(fx);
  }

  function drawHeartPath(c, s) {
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
      { hi: "#ff9ebb", mid: "#ff2d55", deep: "#8f0b32", glow: "#ff2d55" },
      { hi: "#ffb3d1", mid: "#ff3773", deep: "#9b0f47", glow: "#ff3377" },
      { hi: "#ff9aa2", mid: "#f42b4e", deep: "#7f0922", glow: "#ff2952" },
      { hi: "#ffc2e2", mid: "#ec388c", deep: "#83104c", glow: "#ff47a3" },
      { hi: "#ffa6b8", mid: "#e11d48", deep: "#760726", glow: "#f43f5e" }
    ];
    const scaleF = clamp(H / 640, 0.68, 1.15);
    const hearts = [];
    const layerDefs = [
      { layer: 0, count: 14, size: [10, 18], vy: [75, 125], sway: [14, 30], delay: [0, 0.9], life: 3.4 },
      { layer: 1, count: 16, size: [19, 30], vy: [145, 220], sway: [20, 44], delay: [0, 0.85], life: 3.1 },
      { layer: 2, count: 9, size: [34, 48], vy: [220, 320], sway: [24, 54], delay: [0.05, 0.8], life: 2.9 }
    ];

    for (const def of layerDefs) {
      for (let i = 0; i < def.count; i++) {
        const pal = palettes[(i + def.layer * 2) % palettes.length];
        hearts.push({
          layer: def.layer,
          x: rand(W * 0.08, W * 0.92),
          y: H + rand(30, H * 0.4) + def.layer * 24,
          vy: rand(def.vy[0], def.vy[1]) * scaleF,
          size: rand(def.size[0], def.size[1]) * scaleF,
          swayAmp: rand(def.sway[0], def.sway[1]),
          swayFreq: rand(1.2, 2.5),
          phase: rand(0, TAU),
          rotBase: rand(-0.22, 0.22),
          delay: rand(def.delay[0], def.delay[1]),
          life: def.life + rand(-0.2, 0.3),
          pal,
          sparkTimer: rand(0, 0.14)
        });
      }
    }

    const sparkles = [];
    const sparkleColors = ["#fff1f5", "#ffd6e7", "#ffe4a3", "#ff85b3"];

    pushEffect({
      age: 0,
      dur: 4.4,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.7, 0, 1);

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

        for (const h of hearts) {
          const t = this.age - h.delay;
          if (t < 0 || t > h.life) continue;
          const u = t / h.life;
          const y = h.y - h.vy * t;
          if (y < -h.size * 2.5) continue;
          const swayVal = Math.sin(t * h.swayFreq + h.phase);
          const swayVel = Math.cos(t * h.swayFreq + h.phase) * h.swayAmp * h.swayFreq;
          const x = h.x + swayVal * h.swayAmp;

          const alpha = smoothstep(0, 0.10, u) * (1 - Math.pow(smoothstep(0.62, 1.0, u), 1.45)) * envEnd;
          if (alpha <= 0.01) continue;

          if (h.layer >= 1 && y < H + 20 && y > -20 && sparkles.length < 140) {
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
                size: h.layer === 2 ? rand(4.5, 9) : rand(3, 6),
                color: sparkleColors[Math.floor(Math.random() * sparkleColors.length)],
                phase: rand(0, TAU),
                rot: rand(0, TAU)
              });
            }
          }

          const pop = u < 0.12 ? lerp(0.45, 1.0, smoothstep(0, 0.12, u)) : 1.0;
          const scale = pop * (1 + 0.055 * Math.sin(t * 4.2 + h.phase));
          const tilt = h.rotBase + clamp(swayVel * 0.0016, -0.24, 0.24);
          const s = h.size;

          if (h.layer === 0) {
            ctx.save();
            ctx.globalCompositeOperation = "lighter";
            drawSoftHalo(ctx, h.pal.glow, x, y, s * 2.2 * scale, alpha * 0.42);
            ctx.restore();

            ctx.save();
            ctx.translate(x, y);
            ctx.rotate(tilt);
            ctx.scale(scale, scale);
            ctx.globalAlpha = alpha * 0.5;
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

          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          drawSoftHalo(ctx, h.pal.glow, x, y + s * 0.05, s * 2.15 * scale, alpha * 0.52);
          ctx.restore();

          ctx.save();
          ctx.translate(x, y);
          ctx.rotate(tilt);
          ctx.scale(scale * (1 + 0.04 * Math.sin(t * 3.1 + h.phase)), scale);
          ctx.globalAlpha = alpha * (h.layer === 2 ? 0.98 : 0.92);

          const bodyGrad = ctx.createRadialGradient(-s * 0.34, -s * 0.36, s * 0.08, s * 0.05, s * 0.08, s * 1.32);
          bodyGrad.addColorStop(0.0, "#ffd4e2");
          bodyGrad.addColorStop(0.18, h.pal.hi);
          bodyGrad.addColorStop(0.52, h.pal.mid);
          bodyGrad.addColorStop(0.88, h.pal.deep);
          bodyGrad.addColorStop(1.0, "#59041d");
          ctx.fillStyle = bodyGrad;
          drawHeartPath(ctx, s);
          ctx.fill();

          ctx.save();
          drawHeartPath(ctx, s);
          ctx.clip();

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

          ctx.fillStyle = "rgba(255, 255, 255, 0.34)";
          ctx.beginPath();
          ctx.ellipse(s * 0.44, -s * 0.48, s * 0.16, s * 0.08, 0.52, 0, TAU);
          ctx.fill();
          ctx.restore();

          if (h.layer === 2) {
            ctx.lineWidth = Math.max(1.2, s * 0.032);
            ctx.strokeStyle = "rgba(255, 220, 235, 0.42)";
            drawHeartPath(ctx, s);
            ctx.stroke();
          }
          ctx.restore();
        }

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

  function drawBalloonPath(c, rx, ry) {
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
    const palette = [
      { hi: "#ffb3c1", mid: "#ff4d6d", deep: "#9d0d38", rim: "#ffccd5", glow: "#ff4d6d" },
      { hi: "#a8ecff", mid: "#0ea5e9", deep: "#075985", rim: "#e0f2fe", glow: "#38bdf8" },
      { hi: "#fef08a", mid: "#f59e0b", deep: "#9a3412", rim: "#fef9c3", glow: "#fbbf24" },
      { hi: "#a7f3d0", mid: "#10b981", deep: "#065f46", rim: "#d1fae5", glow: "#34d399" },
      { hi: "#e9d5ff", mid: "#8b5cf6", deep: "#4c1d95", rim: "#f3e8ff", glow: "#a78bfa" },
      { hi: "#fed7aa", mid: "#fb7c3c", deep: "#9a2c12", rim: "#ffedd5", glow: "#fb923c" }
    ];
    const scaleF = clamp(H / 640, 0.65, 1.15);
    const items = [];
    for (let i = 0; i < 20; i++) {
      const depth = i < 6 ? rand(0.55, 0.72) : i < 13 ? rand(0.76, 0.96) : rand(1.0, 1.18);
      const pal = palette[i % palette.length];
      const rx = rand(24, 33) * depth * scaleF;
      const ry = rx * rand(1.22, 1.32);
      const segLen = (9 + 3.5 * depth) * scaleF;
      const pts = [];
      for (let k = 0; k < 8; k++) pts.push({ x: 0, y: 0, px: 0, py: 0 });
      items.push({
        depth,
        x: rand(W * 0.08, W * 0.92),
        y: H + ry + rand(30, H * 0.52),
        vy: rand(155, 225) * (0.62 + 0.45 * depth) * scaleF,
        rx,
        ry,
        swayAmp: rand(16, 40) * depth,
        swayFreq: rand(1.05, 2.05),
        breathFreq: rand(2.6, 3.8),
        phase: rand(0, TAU),
        pal,
        delay: rand(0, 0.95),
        segLen,
        pts,
        prevDt: 0,
        ribbonInit: false
      });
    }
    items.sort((a, b) => a.depth - b.depth);

    pushEffect({
      age: 0,
      dur: 4.9,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.85, 0, 1);

        for (const b of items) {
          const t = this.age - b.delay;
          if (t < 0) continue;
          const y = b.y - b.vy * t;
          if (y < -b.ry * 2.6 - 120) continue;
          const sway = Math.sin(t * b.swayFreq + b.phase);
          const swayVel = Math.cos(t * b.swayFreq + b.phase) * b.swayAmp * b.swayFreq;
          const x = b.x + sway * b.swayAmp;
          const alpha = smoothstep(0, 0.30, t) * envEnd * (b.depth < 0.72 ? 0.82 : 0.98);
          if (alpha <= 0.01) continue;

          const sx = 1 + 0.032 * Math.sin(t * b.breathFreq + b.phase);
          const sy = 1 / sx;
          const tilt = clamp(swayVel * 0.0022, -0.22, 0.22);

          const knotLocalY = (b.ry + 5) * sy;
          const knotX = x - Math.sin(tilt) * knotLocalY;
          const knotY = y + Math.cos(tilt) * knotLocalY;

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
              const wind = Math.sin(t * 4.4 + b.phase + k * 0.65) * 400 * b.depth;
              p.x += vx + wind * dt2;
              p.y += vy + 940 * dt2;
            }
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

          ctx.save();
          ctx.globalAlpha = alpha * 0.85;
          ctx.lineCap = "round";
          ctx.lineJoin = "round";
          ctx.beginPath();
          ctx.moveTo(pts[0].x, pts[0].y);
          for (let k = 1; k < pts.length - 1; k++) {
            ctx.quadraticCurveTo(pts[k].x, pts[k].y, (pts[k].x + pts[k + 1].x) * 0.5, (pts[k].y + pts[k + 1].y) * 0.5);
          }
          ctx.lineTo(pts[pts.length - 1].x, pts[pts.length - 1].y);
          ctx.lineWidth = 2.4 * b.depth;
          ctx.strokeStyle = "rgba(15, 23, 42, 0.28)";
          ctx.stroke();
          ctx.lineWidth = 1.4 * b.depth;
          ctx.strokeStyle = "rgba(255, 255, 255, 0.82)";
          ctx.stroke();
          ctx.restore();

          ctx.save();
          ctx.translate(x, y);
          ctx.rotate(tilt);
          ctx.scale(sx, sy);
          ctx.globalAlpha = alpha;

          if (b.depth >= 0.9) {
            ctx.save();
            ctx.globalCompositeOperation = "lighter";
            drawSoftHalo(ctx, b.pal.glow, 0, -b.ry * 0.1, b.ry * 1.45, alpha * 0.20);
            ctx.restore();
          }

          ctx.fillStyle = b.pal.deep;
          ctx.beginPath();
          ctx.moveTo(-b.rx * 0.11, b.ry * 0.97);
          ctx.lineTo(b.rx * 0.11, b.ry * 0.97);
          ctx.lineTo(b.rx * 0.19, b.ry * 1.13);
          ctx.quadraticCurveTo(0, b.ry * 1.18, -b.rx * 0.19, b.ry * 1.13);
          ctx.closePath();
          ctx.fill();

          const grad = ctx.createRadialGradient(-b.rx * 0.34, -b.ry * 0.36, b.rx * 0.06, b.rx * 0.08, b.ry * 0.06, b.ry * 1.24);
          grad.addColorStop(0.0, "#ffffff");
          grad.addColorStop(0.14, b.pal.hi);
          grad.addColorStop(0.50, b.pal.mid);
          grad.addColorStop(0.88, b.pal.deep);
          grad.addColorStop(1.0, "#1e1b2e");
          ctx.fillStyle = grad;
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.fill();

          ctx.save();
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.clip();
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

          ctx.fillStyle = "rgba(255,255,255,0.72)";
          ctx.beginPath();
          ctx.ellipse(-b.rx * 0.50, b.ry * 0.10, b.rx * 0.065, b.ry * 0.095, -0.22, 0, TAU);
          ctx.fill();
          ctx.restore();

          ctx.lineWidth = Math.max(0.8, 1.0 * b.depth);
          ctx.strokeStyle = "rgba(255,255,255,0.24)";
          drawBalloonPath(ctx, b.rx, b.ry);
          ctx.stroke();
          ctx.restore();
        }
      }
    });
  }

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
        kind, x, y, vx, vy, delay,
        w: kind === 0 ? rand(8, 15) : kind === 1 ? rand(16, 26) : rand(4.5, 8.5),
        h: kind === 0 ? rand(5, 9.5) : kind === 1 ? rand(2.6, 4.2) : rand(4.5, 8.5),
        rot: rand(0, TAU),
        vrot: rand(-7.5, 7.5),
        pitch: rand(0, TAU),
        vpitch: rand(6.5, 15.5),
        roll: rand(0, TAU),
        vroll: rand(3.5, 8.5),
        flutterAmp: rand(32, 86),
        flutterFreq: rand(2.4, 5.2),
        phase: rand(0, TAU),
        dragX: kind === 1 ? 0.24 : 0.30,
        dragY: kind === 1 ? 0.36 : 0.44,
        grav: kind === 2 ? rand(240, 360) : rand(360, 500),
        col
      });
    };

    const scaleH = Math.max(0.75, H / 640);
    for (let i = 0; i < 120; i++) {
      const fromLeft = i % 2 === 0;
      const angle = fromLeft ? rand(-1.30, -0.44) : rand(-2.70, -1.84);
      const speed = rand(640, 1220) * scaleH;
      const kind = i % 9 === 0 ? 1 : i % 7 === 0 ? 2 : 0;
      addPiece(
        kind,
        fromLeft ? rand(-8, W * 0.06) : rand(W * 0.94, W + 8),
        H + rand(-10, 22),
        Math.cos(angle) * speed,
        Math.sin(angle) * speed,
        rand(0, 0.14)
      );
    }
    for (let i = 0; i < 66; i++) {
      const kind = i % 5 === 0 ? 1 : i % 4 === 0 ? 2 : 0;
      addPiece(kind, rand(W * 0.05, W * 0.95), rand(-50, -10), rand(-130, 130), rand(110, 340), rand(0.14, 0.65));
    }

    pushEffect({
      age: 0,
      dur: 4.4,
      render(dt) {
        this.age += dt;
        const fadeOut = clamp((this.dur - this.age) / 0.85, 0, 1);

        if (this.age < 0.26) {
          const fu = 1 - this.age / 0.26;
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          drawGlow(ctx, "#ffd166", W * 0.02, H * 0.98, 100 * fu + 26, fu * 0.55);
          drawGlow(ctx, "#ff2e63", W * 0.98, H * 0.98, 100 * fu + 26, fu * 0.55);
          ctx.restore();
        }

        const glints = [];
        for (const p of pieces) {
          const t = this.age - p.delay;
          if (t < 0) continue;
          p.vx *= Math.pow(p.dragX, dt);
          p.vy = p.vy * Math.pow(p.dragY, dt) + p.grav * dt;
          p.x += (p.vx + Math.sin(t * p.flutterFreq + p.phase) * p.flutterAmp) * dt;
          p.y += p.vy * dt;
          p.rot += p.vrot * dt;
          p.pitch += p.vpitch * dt;
          p.roll += p.vroll * dt;
          if (p.y > H + 60 || p.x < -80 || p.x > W + 80) continue;

          const alpha = smoothstep(0, 0.08, t) * fadeOut;
          if (alpha <= 0.01) continue;
          const cosP = Math.cos(p.pitch);
          const absCosP = Math.abs(cosP);
          const specFlash = smoothstep(0.84, 0.995, absCosP);

          if (p.kind === 0) {
            ctx.save();
            ctx.translate(p.x, p.y);
            ctx.rotate(p.rot);
            ctx.transform(1, 0, Math.sin(p.roll) * 0.28, Math.max(0.14, absCosP) * (cosP >= 0 ? 1 : -1), 0, 0);
            ctx.globalAlpha = alpha;
            ctx.fillStyle = cosP >= 0 ? p.col.front : p.col.back;
            ctx.fillRect(-p.w * 0.5, -p.h * 0.5, p.w, p.h);
            if (specFlash > 0.05) {
              ctx.globalAlpha = alpha * specFlash * 0.88;
              ctx.fillStyle = "#ffffff";
              ctx.fillRect(-p.w * 0.5, -p.h * 0.5, p.w, p.h);
            }
            ctx.restore();
            if (specFlash > 0.72) glints.push({ x: p.x, y: p.y, r: p.w * 0.9, a: alpha * specFlash * 0.85, rot: p.rot });
          } else if (p.kind === 1) {
            ctx.save();
            ctx.translate(p.x, p.y);
            ctx.rotate(p.rot);
            ctx.globalAlpha = alpha * 0.95;
            ctx.strokeStyle = cosP >= 0 ? p.col.front : p.col.back;
            ctx.lineWidth = p.h;
            ctx.lineCap = "round";
            const L = p.w;
            const amp = 4 + 2.6 * Math.sin(p.pitch);
            ctx.beginPath();
            ctx.moveTo(-L * 0.5, 0);
            ctx.bezierCurveTo(-L * 0.22, -amp, -L * 0.05, amp, L * 0.18, -amp * 0.8);
            ctx.quadraticCurveTo(L * 0.38, amp * 0.9, L * 0.5, 0);
            ctx.stroke();
            ctx.restore();
          } else {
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
            if (twinkle > 0.68) glints.push({ x: p.x, y: p.y, r: p.w * 1.65, a: alpha * twinkle, rot: p.rot });
          }
        }

        if (glints.length > 0) {
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          for (const g of glints) drawStarGlint(ctx, g.x, g.y, g.r, g.a, g.rot);
          ctx.restore();
        }
      }
    });
  }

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
      { delay: 0.00, flight: 0.55, type: "chrys", tx: rand(0.24, 0.38), ty: rand(0.20, 0.36) },
      { delay: 0.26, flight: 0.58, type: "willow", tx: rand(0.60, 0.78), ty: rand(0.18, 0.34) },
      { delay: 0.58, flight: 0.58, type: "chrys", tx: rand(0.42, 0.58), ty: rand(0.16, 0.30) },
      { delay: 0.94, flight: 0.60, type: "chrys", tx: rand(0.16, 0.30), ty: rand(0.26, 0.44) },
      { delay: 1.22, flight: 0.60, type: "willow", tx: rand(0.70, 0.85), ty: rand(0.24, 0.42) }
    ];
    const scaleH = Math.max(0.72, H / 640);

    for (let idx = 0; idx < shellPlan.length; idx++) {
      const plan = shellPlan[idx];
      const tx = plan.tx * W;
      const ty = plan.ty * H;
      const sx = clamp(tx + rand(-W * 0.1, W * 0.1), W * 0.12, W * 0.88);
      const sy = H + 12;
      const isWillow = plan.type === "willow";
      const pal = isWillow ? willowPalette : chrysPalettes[idx % chrysPalettes.length];
      const sparks = [];
      const count = isWillow ? 58 : 66;
      for (let i = 0; i < count; i++) {
        const phi = Math.acos(1 - 2 * ((i + 0.5) / count));
        const theta = i * 2.39996323 + rand(-0.12, 0.12);
        const speedBase = isWillow ? rand(165, 270) : rand(200, 340);
        const spd = speedBase * (0.78 + 0.26 * (Math.sin(phi) * Math.sin(theta) + 1) * 0.5) * scaleH;
        sparks.push({
          x: tx, y: ty,
          vx: Math.sin(phi) * Math.cos(theta) * spd,
          vy: Math.cos(phi) * spd,
          trail: [{ x: tx, y: ty }],
          maxTrail: isWillow ? 10 : 7,
          color: pal.primary[i % pal.primary.length],
          size: isWillow ? rand(1.9, 3.1) : rand(2.1, 3.5),
          drag: isWillow ? 0.34 : 0.20,
          grav: isWillow ? 245 : 150,
          life: isWillow ? rand(1.85, 2.4) : rand(1.4, 1.85),
          hasCrackle: !isWillow ? (i % 3 === 0) : (i % 4 === 0),
          crackleDone: false,
          crackleAt: isWillow ? rand(1.1, 1.55) : rand(0.72, 1.1)
        });
      }
      shells.push({ sx, sy, tx, ty, delay: plan.delay, flight: plan.flight, isWillow, pal, rocketTrail: [], embers: [], emberTimer: 0, sparks, crackles: [] });
    }

    pushEffect({
      age: 0,
      dur: 4.7,
      render(dt) {
        this.age += dt;
        const envEnd = clamp((this.dur - this.age) / 0.7, 0, 1);
        ctx.save();
        ctx.globalCompositeOperation = "lighter";

        for (const sh of shells) {
          const t = this.age - sh.delay;
          if (t < 0) continue;

          for (let i = sh.embers.length - 1; i >= 0; i--) {
            const em = sh.embers[i];
            em.age += dt;
            if (em.age >= em.life) { sh.embers.splice(i, 1); continue; }
            em.x += em.vx * dt;
            em.y += em.vy * dt;
            em.vy += 220 * dt;
            drawGlow(ctx, em.color, em.x, em.y, em.r * 2.1, (1 - em.age / em.life) * envEnd * 0.7);
          }

          if (t < sh.flight) {
            const u = t / sh.flight;
            const rx = lerp(sh.sx, sh.tx, u) + Math.sin(u * Math.PI) * (sh.tx - sh.sx) * 0.08;
            const ry = lerp(sh.sy, sh.ty, 1 - Math.pow(1 - u, 2.15));
            if (dt > 0) {
              sh.rocketTrail.push({ x: rx, y: ry });
              if (sh.rocketTrail.length > 9) sh.rocketTrail.shift();
              sh.emberTimer -= dt;
              if (sh.emberTimer <= 0) {
                sh.emberTimer = 0.025;
                sh.embers.push({ x: rx + rand(-3, 3), y: ry + rand(-2, 4), vx: rand(-30, 30), vy: rand(20, 80), age: 0, life: rand(0.25, 0.5), r: rand(1.5, 3), color: Math.random() < 0.5 ? "#fde68a" : "#fb923c" });
              }
            }
            const tr = sh.rocketTrail;
            for (let k = 1; k < tr.length; k++) {
              const frac = k / tr.length;
              ctx.strokeStyle = "#fde68a";
              ctx.globalAlpha = frac * 0.85 * envEnd;
              ctx.lineWidth = 1.2 + frac * 2.8;
              ctx.lineCap = "round";
              ctx.beginPath();
              ctx.moveTo(tr[k - 1].x, tr[k - 1].y);
              ctx.lineTo(tr[k].x, tr[k].y);
              ctx.stroke();
            }
            drawGlow(ctx, "#fef08a", rx, ry, 16, 0.95 * envEnd);
            drawStarGlint(ctx, rx, ry, 11, 0.9 * envEnd, t * 5);
            continue;
          }

          const td = t - sh.flight;
          if (td > 2.6) continue;
          if (td < 0.36) {
            const fu = td / 0.36;
            drawGlow(ctx, sh.pal.ring, sh.tx, sh.ty, lerp(24, 110, Math.sqrt(fu)), Math.pow(1 - fu, 2.2) * envEnd * 0.9);
            const ringR = lerp(12, 130 * scaleH, 1 - Math.pow(1 - fu, 2.4));
            ctx.strokeStyle = sh.pal.ring;
            ctx.globalAlpha = Math.pow(1 - fu, 1.6) * 0.72 * envEnd;
            ctx.lineWidth = lerp(4, 0.6, fu);
            ctx.beginPath();
            ctx.arc(sh.tx, sh.ty, ringR, 0, TAU);
            ctx.stroke();
          }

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
            if (sp.hasCrackle && !sp.crackleDone && td >= sp.crackleAt) {
              sp.crackleDone = true;
              for (let c = 0; c < 2; c++) {
                const ca = rand(0, TAU), cspd = rand(20, 62);
                sh.crackles.push({ x: sp.x, y: sp.y, vx: Math.cos(ca) * cspd, vy: Math.sin(ca) * cspd, age: 0, life: rand(0.3, 0.55), phase: rand(0, TAU), size: rand(5, 10), color: sh.isWillow ? "#fef08a" : sp.color });
              }
            }
            const su = td / sp.life;
            const sparkAlpha = (1 - Math.pow(su, 1.45)) * envEnd;
            if (sparkAlpha <= 0.01) continue;
            const tr = sp.trail;
            ctx.lineCap = "round";
            for (let k = 1; k < tr.length; k++) {
              const frac = k / tr.length;
              ctx.strokeStyle = su < 0.14 ? "#ffffff" : sp.color;
              ctx.globalAlpha = sparkAlpha * frac * 0.9;
              ctx.lineWidth = sp.size * (0.3 + 0.7 * frac);
              ctx.beginPath();
              ctx.moveTo(tr[k - 1].x, tr[k - 1].y);
              ctx.lineTo(tr[k].x, tr[k].y);
              ctx.stroke();
            }
            drawGlow(ctx, sp.color, sp.x, sp.y, sp.size * (su < 0.25 ? 4 : 2.6), sparkAlpha * 0.78);
          }

          for (let i = sh.crackles.length - 1; i >= 0; i--) {
            const cr = sh.crackles[i];
            cr.age += dt;
            if (cr.age >= cr.life) { sh.crackles.splice(i, 1); continue; }
            cr.x += cr.vx * dt;
            cr.y += cr.vy * dt;
            cr.vx *= Math.pow(0.25, dt);
            cr.vy = cr.vy * Math.pow(0.25, dt) + 80 * dt;
            const cu = cr.age / cr.life;
            const strobe = Math.sin(cr.age * 46 + cr.phase) > -0.15 ? 1.0 : 0.22;
            const ca = (1 - cu) * strobe * envEnd;
            drawGlow(ctx, cr.color, cr.x, cr.y, cr.size, ca * 0.75);
            drawStarGlint(ctx, cr.x, cr.y, cr.size * (1 - cu * 0.35), ca, cr.phase + cr.age * 4);
          }
        }
        ctx.restore();
      }
    });
  }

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
      if (depth >= 2 && width >= 2.2 && Math.random() < 0.58) {
        const dir = Math.random() < 0.5 ? -1 : 1;
        subdivide(mx, my, mx + dir * rand(45, 120) * (depth / 4), my + rand(55, 140) * (depth / 4), disp * 0.45, Math.max(1, depth - 2), width * 0.52, alpha * 0.72);
      }
    }
    subdivide(startX, startY, startX + rand(-W * 0.1, W * 0.1), endY, Math.min(82, W * 0.08), 4, 3.2, 1.0);
    return { originX: startX, originY: startY, segs };
  }

  function boltFlicker(dtFromStart) {
    if (!Number.isFinite(dtFromStart) || dtFromStart < 0 || dtFromStart >= 0.34) return 0;
    if (dtFromStart < 0.045) return smoothstep(0, 0.02, dtFromStart);
    if (dtFromStart < 0.095) return lerp(1.0, 0.22, (dtFromStart - 0.045) / 0.05);
    if (dtFromStart < 0.145) return lerp(0.22, 0.96, (dtFromStart - 0.095) / 0.05);
    return Math.pow(Math.max(0, 1 - (dtFromStart - 0.145) / 0.195), 2.2) * 0.96;
  }

  function spawnRain() {
    const drops = [];
    const rainLayers = [
      { layer: 0, count: 90, len: [14, 24], spd: [520, 700], lw: 1.0, alpha: [0.16, 0.30] },
      { layer: 1, count: 72, len: [24, 42], spd: [800, 1080], lw: 1.5, alpha: [0.30, 0.54] },
      { layer: 2, count: 48, len: [42, 72], spd: [1180, 1580], lw: 2.2, alpha: [0.54, 0.86] }
    ];
    for (const def of rainLayers) {
      for (let i = 0; i < def.count; i++) {
        drops.push({ layer: def.layer, x: rand(-W * 0.1, W * 1.22), y: rand(-H, H), len: rand(def.len[0], def.len[1]), spd: rand(def.spd[0], def.spd[1]), lw: def.lw, alpha: rand(def.alpha[0], def.alpha[1]) });
      }
    }
    const splashes = [];
    const clouds = [];
    for (let layer = 0; layer < 3; layer++) {
      const count = layer === 1 ? 11 : 9;
      for (let i = 0; i < count; i++) {
        clouds.push({
          layer,
          x: ((i + rand(-0.25, 0.25)) / Math.max(1, count - 1)) * (W + 140) - 70,
          y: layer === 0 ? rand(18, 56) : layer === 1 ? rand(8, 44) : rand(-6, 32),
          rx: rand(80, 145) * (1 - layer * 0.08),
          ry: rand(38, 72) * (1 - layer * 0.08),
          vx: (layer === 0 ? 10 : layer === 1 ? 18 : 26) * (i % 2 === 0 ? 1 : -0.7),
          phase: rand(0, TAU)
        });
      }
    }
    const bolts = [
      { start: 0.85, bolt: buildLightningBolt(rand(W * 0.20, W * 0.44), 46, rand(H * 0.62, H * 0.80)) },
      { start: 2.25, bolt: buildLightningBolt(rand(W * 0.56, W * 0.80), 42, rand(H * 0.64, H * 0.82)) }
    ];
    const sheetFlashes = [
      { start: 0.48, dur: 0.28, x: rand(W * 0.18, W * 0.42), y: 42, r: rand(140, 210) },
      { start: 0.85, dur: 0.34, x: bolts[0].bolt.originX, y: 46, r: rand(190, 260) },
      { start: 1.65, dur: 0.26, x: rand(W * 0.45, W * 0.72), y: 38, r: rand(150, 220) },
      { start: 2.25, dur: 0.34, x: bolts[1].bolt.originX, y: 42, r: rand(190, 270) }
    ];
    const slant = 0.21;

    pushEffect({
      age: 0,
      dur: 4.4,
      render(dt) {
        this.age += dt;
        const env = smoothstep(0, 0.45, this.age) * clamp((this.dur - this.age) / 0.75, 0, 1);
        if (env <= 0.005) return;

        let lightningGlow = 0;
        for (const b of bolts) {
          const fl = boltFlicker(this.age - b.start);
          if (Number.isFinite(fl) && fl > lightningGlow) lightningGlow = fl;
        }
        if (lightningGlow > 0.02) {
          ctx.fillStyle = `rgba(195, 222, 255, ${lightningGlow * 0.14 * env})`;
          ctx.fillRect(0, 0, W, H);
        }

        ctx.save();
        ctx.lineCap = "round";
        for (const d of drops) {
          d.y += d.spd * dt;
          d.x -= d.spd * slant * dt;
          if (d.y > H + 30) {
            if (d.layer === 2 && splashes.length < 30 && Math.random() < 0.45) {
              splashes.push({ x: clamp(d.x, 20, W - 20), y: H - rand(6, 22), age: 0, life: rand(0.18, 0.3), r: rand(6, 13) });
            }
            d.y = rand(-100, -14);
            d.x = rand(-40, W + H * slant + 60);
          }
          const x2 = d.x - d.len * slant;
          const y2 = d.y + d.len;
          ctx.globalAlpha = clamp(d.alpha * env * (1 + lightningGlow * 0.35), 0, 1);
          ctx.lineWidth = d.lw;
          ctx.strokeStyle = d.layer === 2 ? "#e0f2fe" : d.layer === 1 ? "#93c5fd" : "#94a3b8";
          ctx.beginPath();
          ctx.moveTo(d.x, d.y);
          ctx.lineTo(x2, y2);
          ctx.stroke();
        }
        ctx.restore();

        if (splashes.length > 0) {
          ctx.save();
          ctx.strokeStyle = "#dbeafe";
          ctx.lineWidth = 1.2;
          for (let i = splashes.length - 1; i >= 0; i--) {
            const sp = splashes[i];
            sp.age += dt;
            if (sp.age >= sp.life) { splashes.splice(i, 1); continue; }
            const u = sp.age / sp.life;
            ctx.globalAlpha = (1 - u) * 0.42 * env;
            ctx.beginPath();
            ctx.ellipse(sp.x, sp.y, sp.r * (0.3 + u * 0.9), sp.r * 0.28 * (0.3 + u * 0.9), 0, 0, TAU);
            ctx.stroke();
          }
          ctx.restore();
        }

        for (const item of bolts) {
          const fl = boltFlicker(this.age - item.start);
          if (!Number.isFinite(fl) || fl <= 0.02) continue;
          const b = item.bolt;
          ctx.save();
          ctx.globalCompositeOperation = "lighter";
          ctx.lineCap = "round";
          ctx.lineJoin = "round";
          for (const [col, mult, aMult] of [["rgba(96, 165, 250, 0.45)", 5.0, 0.65], ["#bae6fd", 2.0, 0.85], ["#ffffff", 0.85, 1.0]]) {
            for (const s of b.segs) {
              ctx.strokeStyle = col;
              ctx.globalAlpha = fl * s.alpha * aMult * env;
              ctx.lineWidth = Math.max(0.9, s.width * mult);
              ctx.beginPath();
              ctx.moveTo(s.x0, s.y0);
              ctx.lineTo(s.x1, s.y1);
              ctx.stroke();
            }
          }
          ctx.restore();
        }

        const drawCloudLayer = (layerIdx) => {
          ctx.save();
          for (const c of clouds) {
            if (c.layer !== layerIdx) continue;
            c.x += c.vx * dt;
            ctx.save();
            ctx.translate(c.x, c.y + Math.sin(this.age * 0.9 + c.phase) * 3.5);
            ctx.scale(1, c.ry / c.rx);
            const g = ctx.createRadialGradient(0, -c.rx * 0.14, c.rx * 0.12, 0, 0, c.rx);
            const a0 = layerIdx === 0 ? 0.86 : layerIdx === 1 ? 0.8 : 0.7;
            const rgb = layerIdx === 0 ? "51,65,85" : layerIdx === 1 ? "71,85,105" : "100,116,139";
            g.addColorStop(0.0, `rgba(${rgb}, ${a0 * env})`);
            g.addColorStop(0.58, `rgba(30, 41, 59, ${0.62 * env})`);
            g.addColorStop(1.0, "rgba(15, 23, 42, 0)");
            ctx.fillStyle = g;
            ctx.beginPath();
            ctx.arc(0, 0, c.rx, 0, TAU);
            ctx.fill();
            ctx.restore();
          }
          ctx.restore();
        };

        drawCloudLayer(0);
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

  function spawnLasers() {
    const palette = ["#00f5d4", "#ff00d4", "#9d4edd", "#ffd60a", "#38bdf8", "#ff2a85"];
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
          nx: em.nx, ny: em.ny,
          ox: em.nx * W, oy: em.ny * H, baseAngle: ba,
          sweepAmp: 0.24 + (bIdx % 2) * 0.14,
          sweepFreq: 1.85 + (eIdx % 2) * 0.35,
          harmAmp: 0.07, harmFreq: 3.7,
          phase: bIdx * 0.52 + eIdx * 0.78,
          dir: em.dir,
          coneSpread: rand(0.036, 0.056),
          coreW: rand(2.0, 3.2),
          color: col,
          rgb: hexToRgb(col),
          dx: 1, dy: 0, intensity: 0
        });
      });
    });
    const motes = [];
    for (let i = 0; i < 64; i++) {
      motes.push({ x: rand(W * 0.04, W * 0.96), y: rand(H * 0.04, H * 0.96), vx: rand(-14, 14), vy: rand(-22, -6), r: rand(2, 6.5), phase: rand(0, TAU) });
    }

    pushEffect({
      age: 0,
      dur: 4.1,
      render(dt) {
        this.age += dt;
        const env = smoothstep(0, 0.25, this.age) * clamp((this.dur - this.age) / 0.6, 0, 1);
        if (env <= 0.005) return;
        const diag = Math.hypot(W, H) * 1.18;
        const beat = 0.8 + 0.2 * Math.pow(0.5 + 0.5 * Math.sin(this.age * 10.5), 2);

        ctx.save();
        ctx.globalCompositeOperation = "lighter";

        for (const b of beams) {
          b.ox = b.nx * W;
          b.oy = b.ny * H;
          const ang = b.baseAngle + b.dir * (Math.sin(this.age * b.sweepFreq + b.phase) * b.sweepAmp + Math.sin(this.age * b.harmFreq + b.phase * 1.7) * b.harmAmp);
          const dx = Math.cos(ang), dy = Math.sin(ang);
          b.dx = dx; b.dy = dy;
          const nx = -dy, ny = dx;
          const intensity = env * beat * (0.76 + 0.24 * Math.sin(this.age * 18 + b.phase * 3));
          b.intensity = intensity;
          const ex = b.ox + dx * diag, ey = b.oy + dy * diag;
          const [r, g, bl] = b.rgb;

          const farHalf = diag * b.coneSpread;
          const coneGrad = ctx.createLinearGradient(b.ox, b.oy, ex, ey);
          coneGrad.addColorStop(0.0, `rgba(${r},${g},${bl},${0.34 * intensity})`);
          coneGrad.addColorStop(0.32, `rgba(${r},${g},${bl},${0.16 * intensity})`);
          coneGrad.addColorStop(1.0, `rgba(${r},${g},${bl},0)`);
          ctx.fillStyle = coneGrad;
          ctx.beginPath();
          ctx.moveTo(b.ox + nx * 4, b.oy + ny * 4);
          ctx.lineTo(ex + nx * farHalf, ey + ny * farHalf);
          ctx.lineTo(ex - nx * farHalf, ey - ny * farHalf);
          ctx.lineTo(b.ox - nx * 4, b.oy - ny * 4);
          ctx.closePath();
          ctx.fill();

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

        for (let i = 0; i < emitters.length; i++) {
          const em = emitters[i];
          const flarePulse = (0.82 + 0.18 * Math.sin(this.age * 14 + i * 1.5)) * env;
          const fx = em.nx === 0 ? 4 : em.nx * W - 4;
          const fy = em.ny === 0 ? 4 : em.ny * H;
          drawGlow(ctx, em.color, fx, fy, 78 * flarePulse, 0.85 * flarePulse);
          drawStarGlint(ctx, fx, fy, 54 * flarePulse, 0.95 * flarePulse, this.age * 0.7 + i);
        }

        for (const m of motes) {
          m.x += m.vx * dt;
          m.y += m.vy * dt;
          if (m.y < -15) { m.y = H + 15; m.x = rand(W * 0.04, W * 0.96); }
          if (m.x < -15) m.x = W + 15;
          if (m.x > W + 15) m.x = -15;
          let bestLit = 0, bestColor = "#ffffff";
          for (const b of beams) {
            const rx = m.x - b.ox, ry = m.y - b.oy;
            const proj = rx * b.dx + ry * b.dy;
            if (proj < 24 || proj > diag) continue;
            const perp = Math.abs(rx * (-b.dy) + ry * b.dx);
            const coneHalf = 10 + proj * b.coneSpread * 1.15;
            if (perp < coneHalf) {
              const lit = Math.pow(1 - perp / coneHalf, 1.5) * b.intensity;
              if (lit > bestLit) { bestLit = lit; bestColor = b.color; }
            }
          }
          if (bestLit > 0.05) {
            const a = clamp(bestLit * (0.65 + 0.35 * Math.sin(this.age * 11 + m.phase)), 0, 1);
            drawGlow(ctx, bestColor, m.x, m.y, m.r * 2.4, a * 0.85);
            if (bestLit > 0.42) drawStarGlint(ctx, m.x, m.y, m.r * 2.0, a * 0.9, m.phase + this.age * 2);
          }
        }
        ctx.restore();
      }
    });
  }

  function buildCuffPath(c, xOf, yOf, isDown, s) {
    const topY = isDown ? yOf(36) : yOf(-12);
    roundedRectPath(c, xOf(-52), topY, 22 * s, 48 * s, 6.5 * s);
  }

  function buildHandPath(c, xOf, yOf) {
    c.beginPath();
    c.moveTo(xOf(-24), yOf(-8));
    c.bezierCurveTo(xOf(-14), yOf(-12), xOf(-8), yOf(-28), xOf(-5), yOf(-46));
    c.bezierCurveTo(xOf(-3), yOf(-55), xOf(11), yOf(-56), xOf(13), yOf(-44));
    c.bezierCurveTo(xOf(15), yOf(-34), xOf(12), yOf(-22), xOf(10), yOf(-14));
    c.lineTo(xOf(34), yOf(-14));
    c.bezierCurveTo(xOf(46), yOf(-14), xOf(48), yOf(-2), xOf(36), yOf(-2));
    c.bezierCurveTo(xOf(47), yOf(-2), xOf(47), yOf(10), xOf(35), yOf(10));
    c.bezierCurveTo(xOf(44), yOf(10), xOf(44), yOf(22), xOf(32), yOf(22));
    c.bezierCurveTo(xOf(39), yOf(22), xOf(39), yOf(34), xOf(26), yOf(34));
    c.lineTo(xOf(-14), yOf(34));
    c.bezierCurveTo(xOf(-22), yOf(34), xOf(-24), yOf(30), xOf(-24), yOf(24));
    c.closePath();
  }

  function drawVectorThumbIcon(c, radius, isDown) {
    const s = radius / 100;
    const fy = isDown ? -1 : 1;
    const yOf = (y) => y * fy * s;
    const xOf = (x) => x * s;

    c.save();
    c.translate(2.5 * s, (isDown ? -8.5 : 8.5) * s);

    c.save();
    c.translate(0, 4.5 * s);
    c.globalAlpha *= 0.32;
    c.fillStyle = "#090d1a";
    buildHandPath(c, xOf, yOf);
    c.fill();
    buildCuffPath(c, xOf, yOf, isDown, s);
    c.fill();
    c.restore();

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
    c.strokeStyle = "rgba(255,255,255,0.58)";
    c.lineWidth = Math.max(1.2, 2.2 * s);
    c.stroke();

    c.fillStyle = "rgba(255,255,255,0.88)";
    c.beginPath();
    c.arc(xOf(-41), yOf(24), 3.4 * s, 0, TAU);
    c.fill();

    const handGrad = c.createLinearGradient(-24 * s, -54 * s, 44 * s, 46 * s);
    handGrad.addColorStop(0.0, "#fff8db");
    handGrad.addColorStop(0.24, "#fde047");
    handGrad.addColorStop(0.62, "#f59e0b");
    handGrad.addColorStop(1.0, "#b45309");
    c.fillStyle = handGrad;
    buildHandPath(c, xOf, yOf);
    c.fill();

    c.save();
    buildHandPath(c, xOf, yOf);
    c.clip();
    const sheenGrad = c.createRadialGradient(-8 * s, -34 * s, 2 * s, -4 * s, -22 * s, 44 * s);
    sheenGrad.addColorStop(0, "rgba(255, 255, 255, 0.72)");
    sheenGrad.addColorStop(0.55, "rgba(255, 255, 255, 0.14)");
    sheenGrad.addColorStop(1, "rgba(255, 255, 255, 0)");
    c.fillStyle = sheenGrad;
    c.fillRect(-60 * s, -65 * s, 120 * s, 130 * s);

    c.lineCap = "round";
    for (const cy of [-2, 10, 22]) {
      c.strokeStyle = "rgba(146, 64, 14, 0.58)";
      c.lineWidth = Math.max(1.2, 2.4 * s);
      c.beginPath();
      c.moveTo(xOf(21), yOf(cy));
      c.lineTo(xOf(37), yOf(cy));
      c.stroke();
    }
    c.restore();

    c.strokeStyle = "rgba(255, 251, 235, 0.68)";
    c.lineWidth = Math.max(1.2, 2.1 * s);
    buildHandPath(c, xOf, yOf);
    c.stroke();
    c.restore();
  }

  function spawnThumbBadge(isDown, anchor) {
    const bx = clamp((anchor ? anchor.x : 0.5) * W, W * 0.2, W * 0.8);
    const by = clamp((anchor ? anchor.y : 0.52) * H, H * 0.26, H * 0.72);
    const theme = isDown
      ? { glow: "#fb7185", ring: "#fda4af", glassTop: "rgba(255, 228, 232, 0.90)", glassMid: "rgba(225, 29, 72, 0.76)", glassDeep: "rgba(76, 5, 25, 0.86)", caustic: "rgba(253, 164, 175, 0.65)", sparkle: ["#ffe4e6", "#fda4af", "#fde68a", "#ffffff"] }
      : { glow: "#38bdf8", ring: "#7dd3fc", glassTop: "rgba(224, 247, 255, 0.92)", glassMid: "rgba(14, 165, 233, 0.76)", glassDeep: "rgba(12, 34, 72, 0.86)", caustic: "rgba(125, 211, 252, 0.68)", sparkle: ["#e0f2fe", "#7dd3fc", "#fef08a", "#ffffff"] };

    const orbiters = [];
    for (let i = 0; i < 14; i++) {
      orbiters.push({ angle: (i / 14) * TAU + rand(-0.18, 0.18), speed: rand(1.15, 2.25) * (i % 2 === 0 ? 1 : -1), orbitRX: rand(1.18, 1.56), orbitRY: rand(0.42, 0.95), tilt: rand(-0.65, 0.65), size: rand(4.5, 9.5), phase: rand(0, TAU), color: theme.sparkle[i % theme.sparkle.length] });
    }

    pushEffect({
      age: 0,
      dur: 2.8,
      render(dt) {
        this.age += dt;
        const t = this.age;
        const r = Math.min(W, H) * 0.14;
        if (r <= 0.5) return;
        let scale = 1.0, popRot = 0;
        if (t < 0.42) {
          const u = t / 0.42;
          scale = 1 - Math.exp(-7.5 * u) * Math.cos(u * Math.PI * 2.45);
          popRot = (isDown ? 0.22 : -0.22) * Math.exp(-6.5 * u) * Math.cos(u * Math.PI * 2.0);
        }
        const alpha = smoothstep(0, 0.14, t) * clamp((this.dur - t) / 0.5, 0, 1);
        if (alpha <= 0.005) return;
        const floatY = by - t * 18 + Math.sin(t * 3.4) * 5;
        const breath = 1 + 0.022 * Math.sin(t * 3.4);

        ctx.save();
        ctx.globalCompositeOperation = "lighter";
        for (let k = 0; k < 2; k++) {
          const rt = t - k * 0.11;
          if (rt > 0 && rt < 0.72) {
            const ru = rt / 0.72;
            const rr = r * lerp(0.85, 2.35 + k * 0.28, 1 - Math.pow(1 - ru, 2.5));
            ctx.strokeStyle = theme.ring;
            ctx.globalAlpha = Math.pow(1 - ru, 1.8) * 0.75 * alpha;
            ctx.lineWidth = lerp(4.2, 0.8, ru);
            ctx.beginPath();
            ctx.arc(bx, floatY, rr, 0, TAU);
            ctx.stroke();
          }
        }
        drawSoftHalo(ctx, theme.glow, bx, floatY, r * 2.15 * scale, alpha * 0.62);
        ctx.restore();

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
            const sx = bx + lx * Math.cos(o.tilt) - ly * Math.sin(o.tilt);
            const sy = floatY + lx * Math.sin(o.tilt) + ly * Math.cos(o.tilt);
            const depthScale = 0.72 + 0.38 * ((z + 1) * 0.5);
            const oa = alpha * (0.55 + 0.45 * Math.sin(t * 11 + o.phase)) * (frontPass ? 0.96 : 0.48);
            drawGlow(ctx, o.color, sx, sy, o.size * 1.1 * depthScale, oa * 0.65);
            drawStarGlint(ctx, sx, sy, o.size * 1.1 * depthScale, oa, t * 2.5 + o.phase);
          }
          ctx.restore();
        };

        drawOrbiters(false);

        ctx.save();
        ctx.translate(bx, floatY);
        ctx.rotate(popRot);
        ctx.scale(scale * breath, scale * breath);
        ctx.globalAlpha = alpha;

        const g = ctx.createRadialGradient(-r * 0.32, -r * 0.38, r * 0.08, 0, r * 0.05, r * 1.16);
        g.addColorStop(0.0, theme.glassTop);
        g.addColorStop(0.46, theme.glassMid);
        g.addColorStop(0.88, theme.glassDeep);
        g.addColorStop(1.0, "rgba(10, 15, 32, 0.92)");
        ctx.fillStyle = g;
        ctx.beginPath();
        ctx.arc(0, 0, r, 0, TAU);
        ctx.fill();

        ctx.save();
        ctx.beginPath();
        ctx.arc(0, 0, r, 0, TAU);
        ctx.clip();
        const caust = ctx.createRadialGradient(r * 0.18, r * 0.78, r * 0.05, r * 0.10, r * 0.62, r * 0.85);
        caust.addColorStop(0.0, theme.caustic);
        caust.addColorStop(0.5, "rgba(255,255,255,0.12)");
        caust.addColorStop(1.0, "rgba(255,255,255,0)");
        ctx.fillStyle = caust;
        ctx.fillRect(-r, -r, r * 2, r * 2);

        const dome = ctx.createLinearGradient(-r * 0.72, -r * 0.95, 0, -r * 0.05);
        dome.addColorStop(0.0, "rgba(255, 255, 255, 0.72)");
        dome.addColorStop(0.55, "rgba(255, 255, 255, 0.16)");
        dome.addColorStop(1.0, "rgba(255, 255, 255, 0)");
        ctx.fillStyle = dome;
        ctx.beginPath();
        ctx.ellipse(-r * 0.18, -r * 0.56, r * 0.68, r * 0.36, -0.26, 0, TAU);
        ctx.fill();
        ctx.restore();

        drawVectorThumbIcon(ctx, r * 0.88, isDown);

        const rimGrad = ctx.createLinearGradient(-r * 0.75, -r * 0.75, r * 0.75, r * 0.75);
        rimGrad.addColorStop(0.0, "rgba(255, 255, 255, 0.92)");
        rimGrad.addColorStop(0.35, "rgba(255, 255, 255, 0.36)");
        rimGrad.addColorStop(1.0, theme.ring);
        ctx.strokeStyle = rimGrad;
        ctx.lineWidth = Math.max(2.0, r * 0.044);
        ctx.beginPath();
        ctx.arc(0, 0, Math.max(0, r - ctx.lineWidth * 0.35), 0, TAU);
        ctx.stroke();
        ctx.restore();

        drawOrbiters(true);
      }
    });
  }

  let rafId = null;
  let lastTs = performance.now();

  function draw(now) {
    rafId = null;
    const dt = Math.min(0.05, Math.max(0, (now - lastTs) * 0.001));
    lastTs = now;
    ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
    ctx.clearRect(0, 0, W, H);
    for (let i = effects.length - 1; i >= 0; i--) {
      effects[i].render(dt);
      if (effects[i].age >= effects[i].dur) effects.splice(i, 1);
    }
    if (effects.length > 0 && !document.hidden && !destroyed && !paused) {
      rafId = requestAnimationFrame(draw);
    } else {
      rafId = null;
      if (effects.length === 0) ctx.clearRect(0, 0, W, H);
    }
  }

  function startLoop() {
    if (rafId !== null || destroyed || document.hidden || paused || effects.length === 0) return;
    lastTs = performance.now();
    rafId = requestAnimationFrame(draw);
  }

  function stopLoop() {
    if (rafId !== null) {
      cancelAnimationFrame(rafId);
      rafId = null;
    }
  }

  function onVis() {
    if (document.hidden) {
      effects.length = 0;
      stopLoop();
      ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
      ctx.clearRect(0, 0, W, H);
    } else if (!paused) {
      startLoop();
    }
  }
  document.addEventListener("visibilitychange", onVis);

  return {
    resize,
    pause() {
      paused = true;
      stopLoop();
    },
    resume() {
      if (destroyed) return;
      paused = false;
      resize();
      startLoop();
    },
    trigger(kind, anchor) {
      if (destroyed || paused || document.hidden) return;
      resize();
      if (kind === "hearts") spawnHearts();
      else if (kind === "balloons") spawnBalloons();
      else if (kind === "confetti") spawnConfetti();
      else if (kind === "fireworks") spawnFireworks();
      else if (kind === "rain") spawnRain();
      else if (kind === "lasers") spawnLasers();
      else if (kind === "thumbs_up") spawnThumbBadge(false, anchor || { x: rand(0.35, 0.65), y: 0.52 });
      else if (kind === "thumbs_down") spawnThumbBadge(true, anchor || { x: rand(0.35, 0.65), y: 0.52 });
      startLoop();
    },
    clear() {
      effects.length = 0;
      stopLoop();
      ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
      ctx.clearRect(0, 0, W, H);
    },
    destroy() {
      destroyed = true;
      effects.length = 0;
      glowCache.clear();
      softHaloCache.clear();
      stopLoop();
      if (ro) ro.disconnect();
      window.removeEventListener("resize", resize);
      document.removeEventListener("visibilitychange", onVis);
    }
  };
};
