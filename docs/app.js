(() => {
  // ---------------------------------------------------------------------------
  // 1. Copy-to-Clipboard Helpers
  // ---------------------------------------------------------------------------
  async function copyText(text, btn) {
    try {
      await navigator.clipboard.writeText(text);
    } catch {
      const ta = document.createElement("textarea");
      ta.value = text;
      ta.style.position = "fixed";
      ta.style.opacity = "0";
      document.body.appendChild(ta);
      ta.select();
      document.execCommand("copy");
      document.body.removeChild(ta);
    }
    if (!btn) return;
    const prev = btn.dataset.prevText || btn.textContent;
    btn.dataset.prevText = prev;
    btn.classList.add("copied");
    btn.textContent = "Copied!";
    clearTimeout(btn._copyTimer);
    btn._copyTimer = setTimeout(() => {
      btn.classList.remove("copied");
      btn.textContent = prev;
    }, 1600);
  }

  document.querySelectorAll("[data-copy-target]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const el = document.getElementById(btn.dataset.copyTarget);
      if (el) copyText(el.textContent.replace(/^\$\s*/, "").trim(), btn);
    });
  });

  // ---------------------------------------------------------------------------
  // 2. Playground Tabs
  // ---------------------------------------------------------------------------
  const tabBtns = document.querySelectorAll(".tab-btn");
  const tabPanels = document.querySelectorAll(".tab-panel");
  let gimbalActive = false;

  function activateTab(tabId) {
    tabBtns.forEach((b) => {
      const on = b.dataset.tab === tabId;
      b.classList.toggle("active", on);
      b.setAttribute("aria-selected", on ? "true" : "false");
    });
    tabPanels.forEach((p) => {
      p.classList.toggle("active", p.id === `panel-${tabId}`);
    });
    if (tabId === "reactions" && vfxEngine) {
      requestAnimationFrame(() => vfxEngine.resize());
    }
    gimbalActive = tabId === "gimbal";
    if (gimbalActive) startGimbalLoop();
  }

  tabBtns.forEach((b) => b.addEventListener("click", () => activateTab(b.dataset.tab)));

  // ---------------------------------------------------------------------------
  // 3. Reactions Live VFX Playground
  // ---------------------------------------------------------------------------
  const vfxCanvas = document.getElementById("vfx-canvas");
  const vfxStatus = document.getElementById("vfx-status");
  const vfxPrompt = document.getElementById("vfx-prompt");
  const vfxEngine = vfxCanvas && window.createSmartcamVfx ? window.createSmartcamVfx(vfxCanvas) : null;

  const REACTION_META = {
    hearts: "Two-Hand Heart (🫶) · 3-layer parallax 3D hearts & sparkles",
    balloons: "1× Peace Sign (✌️) · 3D shaded balloons & Verlet physics ribbons",
    confetti: "2× Peace Signs (✌️✌️) · Dual corner cannons & metallic foil",
    fireworks: "2× Thumbs Up (👍👍) · Chrysanthemum & golden willow bursts",
    rain: "2× Thumbs Down (👎👎) · Volumetric storm clouds & branching bolts",
    lasers: "2× Rock-On (🤘🤘) · 4-rig volumetric concert laser beams",
    thumbs_up: "1× Thumbs Up (👍) · Apple frosted glass 3D vector bubble",
    thumbs_down: "1× Thumbs Down (👎) · Frosted crimson 3D vector bubble"
  };

  function fireReaction(kind) {
    if (!vfxEngine) return;
    vfxEngine.trigger(kind);
    if (vfxPrompt) vfxPrompt.classList.add("faded");
    if (vfxStatus) vfxStatus.textContent = REACTION_META[kind] || kind;
  }

  document.querySelectorAll("[data-vfx]").forEach((btn) => {
    btn.addEventListener("click", () => fireReaction(btn.dataset.vfx));
  });

  // ---------------------------------------------------------------------------
  // 4. Custom 3D Animated SVG Emotion Gallery
  // ---------------------------------------------------------------------------
  const EMOTIONS = [
    { name: "Happiness", aura: "radial-gradient(circle, #ffd854, #ff6b8b)", conf: "94%" },
    { name: "Surprise", aura: "radial-gradient(circle, #ffc95c, #ff6b52)", conf: "91%" },
    { name: "Anger", aura: "radial-gradient(circle, #ff7f32, #e62b24)", conf: "88%" },
    { name: "Sadness", aura: "radial-gradient(circle, #6bcaff, #455d80)", conf: "89%" },
    { name: "Fear", aura: "radial-gradient(circle, #6dc0fa, #432859)", conf: "86%" },
    { name: "Disgust", aura: "radial-gradient(circle, #9be838, #0c783c)", conf: "84%" },
    { name: "Contempt", aura: "radial-gradient(circle, #f6c344, #6f82a0)", conf: "82%" },
    { name: "Neutral", aura: "radial-gradient(circle, #ffd45e, #ca760e)", conf: "96%" }
  ];

  const emotionHeroImg = document.getElementById("emotion-hero-img");
  const emotionAura = document.getElementById("emotion-aura");
  const emotionNameEl = document.getElementById("emotion-name");
  const emotionConfEl = document.getElementById("emotion-conf");
  const emotionPill = document.getElementById("emotion-pill");
  const toggleLabelBtn = document.getElementById("toggle-label");
  const toggleAuraBtn = document.getElementById("toggle-aura");
  const emotionCards = document.querySelectorAll(".emotion-card");

  function selectEmotion(name) {
    const item = EMOTIONS.find((e) => e.name === name) || EMOTIONS[0];
    if (emotionHeroImg) {
      emotionHeroImg.src = `./assets/emojis/${item.name}.svg`;
      emotionHeroImg.alt = `${item.name} custom animated 3D SVG emoji`;
      emotionHeroImg.classList.remove("pop");
      void emotionHeroImg.offsetWidth;
      emotionHeroImg.classList.add("pop");
    }
    if (emotionAura) emotionAura.style.background = item.aura;
    if (emotionNameEl) emotionNameEl.textContent = item.name;
    if (emotionConfEl) emotionConfEl.textContent = item.conf;
    emotionCards.forEach((c) => c.classList.toggle("active", c.dataset.emotion === item.name));
  }

  emotionCards.forEach((c) => c.addEventListener("click", () => selectEmotion(c.dataset.emotion)));

  if (toggleLabelBtn && emotionPill) {
    toggleLabelBtn.addEventListener("click", () => {
      const on = toggleLabelBtn.classList.toggle("on");
      emotionPill.style.opacity = on ? "1" : "0";
    });
  }
  if (toggleAuraBtn && emotionAura) {
    toggleAuraBtn.addEventListener("click", () => {
      const on = toggleAuraBtn.classList.toggle("on");
      emotionAura.style.opacity = on ? "0.42" : "0";
    });
  }
  selectEmotion("Happiness");

  // ---------------------------------------------------------------------------
  // 5. Interactive Gimbal Auto-Framing Simulator (Real Critically-Damped Spring)
  // ---------------------------------------------------------------------------
  const sensorCanvas = document.getElementById("gimbal-sensor");
  const outputCanvas = document.getElementById("gimbal-output");
  const gimbalStats = document.getElementById("gimbal-stats");
  const faceDistSlider = document.getElementById("gimbal-size");
  const shapeBtns = document.querySelectorAll("[data-gimbal-shape]");
  const recenterBtn = document.getElementById("gimbal-recenter");

  let gimbalShape = "rect";
  let gimbalRaf = null;
  let gimbalLast = performance.now();

  const sim = {
    // Simulated face in normalized sensor coords [0..1]
    faceX: 0.52,
    faceY: 0.45,
    faceH: 0.24,
    pointerInside: false,
    // Gimbal spring state (crop center cx, cy and zoom z)
    cx: 0.5,
    cy: 0.46,
    zoom: 1.45,
    vx: 0,
    vy: 0,
    vz: 0,
    deadzoneUnlocked: false
  };

  function stepCriticallyDamped(x, v, target, tau, dt) {
    const omega = 2.0 / Math.max(0.05, tau);
    const e = x - target;
    const exp = Math.exp(-omega * dt);
    const newX = target + (e + (v + omega * e) * dt) * exp;
    const newV = (v - omega * (v + omega * e) * dt) * exp;
    return [newX, newV];
  }

  function clampVal(v, lo, hi) {
    return v < lo ? lo : v > hi ? hi : v;
  }

  if (faceDistSlider) {
    faceDistSlider.addEventListener("input", () => {
      sim.faceH = parseFloat(faceDistSlider.value);
    });
  }

  shapeBtns.forEach((btn) => {
    btn.addEventListener("click", () => {
      gimbalShape = btn.dataset.gimbalShape;
      shapeBtns.forEach((b) => b.classList.toggle("on", b === btn));
    });
  });

  if (recenterBtn) {
    recenterBtn.addEventListener("click", () => {
      sim.faceX = 0.5;
      sim.faceY = 0.46;
      sim.deadzoneUnlocked = true;
    });
  }

  if (sensorCanvas) {
    const updateFromEvent = (e) => {
      const r = sensorCanvas.getBoundingClientRect();
      const nx = clampVal((e.clientX - r.left) / r.width, 0.14, 0.86);
      const ny = clampVal((e.clientY - r.top) / r.height, 0.18, 0.82);
      sim.faceX = nx;
      sim.faceY = ny;
      sim.pointerInside = true;
    };
    sensorCanvas.addEventListener("pointermove", updateFromEvent);
    sensorCanvas.addEventListener("pointerdown", updateFromEvent);
    sensorCanvas.addEventListener("pointerleave", () => { sim.pointerInside = false; });
  }

  function drawStylizedPerson(c, x, y, h, showLandmarks) {
    const r = h * 0.52;
    // Shoulders
    c.fillStyle = "rgba(51, 65, 85, 0.92)";
    c.beginPath();
    c.ellipse(x, y + r * 1.9, r * 1.65, r * 1.15, 0, Math.PI, Math.PI * 2);
    c.fill();

    // Soft rim glow behind head
    const glow = c.createRadialGradient(x, y, r * 0.2, x, y, r * 1.8);
    glow.addColorStop(0, "rgba(56, 189, 248, 0.28)");
    glow.addColorStop(1, "rgba(56, 189, 248, 0)");
    c.fillStyle = glow;
    c.beginPath();
    c.arc(x, y, r * 1.8, 0, Math.PI * 2);
    c.fill();

    // Head oval
    const faceGrad = c.createRadialGradient(x - r * 0.25, y - r * 0.28, r * 0.1, x, y, r * 1.15);
    faceGrad.addColorStop(0, "#fde68a");
    faceGrad.addColorStop(0.55, "#f59e0b");
    faceGrad.addColorStop(1, "#b45309");
    c.fillStyle = faceGrad;
    c.beginPath();
    c.ellipse(x, y, r * 0.82, r, 0, 0, Math.PI * 2);
    c.fill();

    // Eyes & smile
    c.fillStyle = "#1e293b";
    c.beginPath();
    c.arc(x - r * 0.28, y - r * 0.12, Math.max(2, r * 0.09), 0, Math.PI * 2);
    c.arc(x + r * 0.28, y - r * 0.12, Math.max(2, r * 0.09), 0, Math.PI * 2);
    c.fill();
    c.strokeStyle = "#1e293b";
    c.lineWidth = Math.max(1.8, r * 0.075);
    c.lineCap = "round";
    c.beginPath();
    c.arc(x, y + r * 0.12, r * 0.28, 0.2, Math.PI - 0.2);
    c.stroke();

    if (showLandmarks) {
      // SCRFD 5-point landmarks
      const pts = [
        [x - r * 0.28, y - r * 0.12],
        [x + r * 0.28, y - r * 0.12],
        [x, y + r * 0.06],
        [x - r * 0.22, y + r * 0.34],
        [x + r * 0.22, y + r * 0.34]
      ];
      c.fillStyle = "#4ade80";
      for (const [px, py] of pts) {
        c.beginPath();
        c.arc(px, py, 3.0, 0, Math.PI * 2);
        c.fill();
      }
      c.strokeStyle = "rgba(74, 222, 128, 0.65)";
      c.lineWidth = 1.4;
      c.strokeRect(x - r * 0.9, y - r * 1.05, r * 1.8, r * 2.1);
    }
  }

  function renderGimbal(now) {
    const dt = Math.min(0.05, Math.max(0.001, (now - gimbalLast) * 0.001));
    gimbalLast = now;

    if (!sim.pointerInside) {
      // Gentle natural presenter sway when user isn't steering manually
      const t = now * 0.00075;
      sim.faceX = 0.5 + Math.sin(t) * 0.22;
      sim.faceY = 0.46 + Math.sin(t * 1.7) * 0.08;
    }

    const desiredZoom = clampVal(0.34 / sim.faceH, 1.0, 2.4);
    const aspectOut = gimbalShape === "rect" ? (16 / 9) : 1.0;
    const sensorAspect = 16 / 9;

    // Compute normalized crop size
    let baseW = 1.0;
    let baseH = 1.0;
    if (aspectOut < sensorAspect) {
      baseW = aspectOut / sensorAspect;
    } else {
      baseH = sensorAspect / aspectOut;
    }

    const targetCropH = baseH / desiredZoom;
    const desiredCx = sim.faceX;
    const desiredCy = sim.faceY + (0.5 - 0.42) * targetCropH;

    // Soft deadzone check matching AutoFramer behavior
    const dx = desiredCx - sim.cx;
    const dy = desiredCy - sim.cy;
    const dist = Math.hypot(dx, dy);
    const dz = 0.045 * (baseW / sim.zoom);
    let targetCx = sim.cx;
    let targetCy = sim.cy;
    if (sim.deadzoneUnlocked || dist > dz) {
      const pull = sim.deadzoneUnlocked ? 1.0 : (dist - dz) / dist;
      targetCx = sim.cx + dx * pull;
      targetCy = sim.cy + dy * pull;
      if (dist < 0.008) sim.deadzoneUnlocked = false;
    }

    [sim.cx, sim.vx] = stepCriticallyDamped(sim.cx, sim.vx, targetCx, 0.45, dt);
    [sim.cy, sim.vy] = stepCriticallyDamped(sim.cy, sim.vy, targetCy, 0.45, dt);
    [sim.zoom, sim.vz] = stepCriticallyDamped(sim.zoom, sim.vz, desiredZoom, 0.45 * 2.2, dt);

    const cropW = baseW / sim.zoom;
    const cropH = baseH / sim.zoom;
    const cx = clampVal(sim.cx, cropW * 0.5, 1 - cropW * 0.5);
    const cy = clampVal(sim.cy, cropH * 0.5, 1 - cropH * 0.5);
    const x0 = cx - cropW * 0.5;
    const y0 = cy - cropH * 0.5;

    if (sensorCanvas) {
      const sctx = sensorCanvas.getContext("2d");
      const sw = sensorCanvas.width;
      const sh = sensorCanvas.height;
      sctx.clearRect(0, 0, sw, sh);

      // Studio sensor background
      const bg = sctx.createLinearGradient(0, 0, sw, sh);
      bg.addColorStop(0, "#0b1326");
      bg.addColorStop(1, "#0f172a");
      sctx.fillStyle = bg;
      sctx.fillRect(0, 0, sw, sh);

      // Subtle sensor grid
      sctx.strokeStyle = "rgba(148, 163, 184, 0.08)";
      sctx.lineWidth = 1;
      for (let i = 1; i < 6; i++) {
        sctx.beginPath();
        sctx.moveTo((sw / 6) * i, 0);
        sctx.lineTo((sw / 6) * i, sh);
        sctx.stroke();
      }
      for (let j = 1; j < 4; j++) {
        sctx.beginPath();
        sctx.moveTo(0, (sh / 4) * j);
        sctx.lineTo(sw, (sh / 4) * j);
        sctx.stroke();
      }

      // Stylized face + 5 SCRFD landmarks
      drawStylizedPerson(sctx, sim.faceX * sw, sim.faceY * sh, sim.faceH * sh, true);

      // Dim region outside crop
      sctx.save();
      sctx.fillStyle = "rgba(2, 6, 23, 0.56)";
      sctx.beginPath();
      sctx.rect(0, 0, sw, sh);
      sctx.rect(x0 * sw, y0 * sh, cropW * sw, cropH * sh);
      sctx.fill("evenodd");
      sctx.restore();

      // Gimbal crop box
      sctx.strokeStyle = "#38bdf8";
      sctx.lineWidth = 2.4;
      sctx.strokeRect(x0 * sw, y0 * sh, cropW * sw, cropH * sh);

      // Deadzone ring
      sctx.strokeStyle = "rgba(251, 191, 36, 0.55)";
      sctx.setLineDash([4, 4]);
      sctx.lineWidth = 1.2;
      sctx.beginPath();
      sctx.arc(cx * sw, cy * sh, dz * sw, 0, Math.PI * 2);
      sctx.stroke();
      sctx.setLineDash([]);

      // Sensor label
      sctx.fillStyle = "rgba(15, 23, 42, 0.8)";
      sctx.fillRect(10, 10, 224, 24);
      sctx.fillStyle = "#e2e8f0";
      sctx.font = "600 11px ui-monospace, monospace";
      sctx.fillText("V4L2 SENSOR (Move cursor)", 18, 26);
    }

    if (outputCanvas) {
      const octx = outputCanvas.getContext("2d");
      const ow = outputCanvas.width;
      const oh = outputCanvas.height;
      octx.clearRect(0, 0, ow, oh);

      // Draw cropped & framed OBS output preview
      octx.save();
      if (gimbalShape === "circle") {
        octx.beginPath();
        octx.arc(ow * 0.5, oh * 0.5, Math.min(ow, oh) * 0.45, 0, Math.PI * 2);
        octx.clip();
      } else if (gimbalShape === "fluid") {
        const t = now * 0.0018;
        const rad = Math.min(ow, oh) * 0.43;
        octx.beginPath();
        for (let i = 0; i <= 72; i++) {
          const a = (i / 72) * Math.PI * 2;
          const r = rad * (1 + 0.055 * Math.sin(3 * a + t * 1.4) + 0.032 * Math.cos(5 * a - t * 1.9));
          const px = ow * 0.5 + Math.cos(a) * r;
          const py = oh * 0.5 + Math.sin(a) * r;
          if (i === 0) octx.moveTo(px, py);
          else octx.lineTo(px, py);
        }
        octx.closePath();
        octx.clip();
      }

      const bg = octx.createLinearGradient(0, 0, ow, oh);
      bg.addColorStop(0, "#101b36");
      bg.addColorStop(1, "#0b1120");
      octx.fillStyle = bg;
      octx.fillRect(0, 0, ow, oh);

      // Map face from sensor coords into cropped output viewport
      const relX = (sim.faceX - x0) / cropW;
      const relY = (sim.faceY - y0) / cropH;
      const relH = sim.faceH / cropH;
      drawStylizedPerson(octx, relX * ow, relY * oh, relH * oh, false);
      octx.restore();

      if (gimbalShape === "circle") {
        octx.strokeStyle = "rgba(56, 189, 248, 0.6)";
        octx.lineWidth = 2.5;
        octx.beginPath();
        octx.arc(ow * 0.5, oh * 0.5, Math.min(ow, oh) * 0.45, 0, Math.PI * 2);
        octx.stroke();
      }
    }

    if (gimbalStats) {
      gimbalStats.innerHTML =
        `<div>Zoom: <strong>${sim.zoom.toFixed(2)}×</strong></div>` +
        `<div>Crop: <strong>${Math.round(cropW * 1280)}×${Math.round(cropH * 720)}</strong></div>` +
        `<div>Anchor: <strong>(${cx.toFixed(2)}, ${cy.toFixed(2)})</strong></div>` +
        `<div>Spring: <strong>Crit. Damped</strong></div>`;
    }

    if (gimbalActive && !document.hidden) {
      gimbalRaf = requestAnimationFrame(renderGimbal);
    } else {
      gimbalRaf = null;
    }
  }

  function startGimbalLoop() {
    if (gimbalRaf !== null || !gimbalActive || document.hidden) return;
    gimbalLast = performance.now();
    gimbalRaf = requestAnimationFrame(renderGimbal);
  }

  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && gimbalActive) startGimbalLoop();
  });

  // ---------------------------------------------------------------------------
  // 6. Interactive OBS Browser Source URL Builder
  // ---------------------------------------------------------------------------
  const routeOpts = document.querySelectorAll(".route-opt");
  const builderControls = document.getElementById("builder-controls");
  const builderUrlEl = document.getElementById("builder-url");
  const builderSizeEl = document.getElementById("builder-size");
  const builderModeEl = document.getElementById("builder-mode");
  const builderTipEl = document.getElementById("builder-tip");

  const ROUTE_CONFIG = {
    "/camera": {
      size: "1280 × 720 (or 600 × 600)",
      mode: "MJPEG + Framing SSE",
      tip: "Tip: Right-click in OBS → Interact, then press R to recenter or M to flip mirror.",
      options: [
        { key: "mirror", label: "mirror=1 (selfie flip)", type: "bool", def: true },
        { key: "shape", label: "shape", type: "select", choices: ["", "circle", "rounded", "fluid"], def: "" },
        { key: "fit", label: "fit", type: "select", choices: ["", "cover", "contain"], def: "" },
        { key: "debug", label: "debug=1 (minimap HUD)", type: "bool", def: false }
      ]
    },
    "/reactions": {
      size: "1280 × 720 (match canvas)",
      mode: "60 FPS Canvas VFX SSE",
      tip: "Tip: Add ?debug=1 and press keys 1–8 in OBS Interact mode to preview all 8 VFX.",
      options: [
        { key: "mirror", label: "mirror=1 (match mirrored cam)", type: "bool", def: true },
        { key: "debug", label: "debug=1 (hold bar + poses)", type: "bool", def: false }
      ]
    },
    "/emotion": {
      size: "1280 × 720 (tracked) or 400 × 400",
      mode: "Animated 3D SVG SSE",
      tip: "Tip: Enable track=1 & framed=1 to float emojis right beside your face over /camera.",
      options: [
        { key: "track", label: "track=1 (follow face)", type: "bool", def: true },
        { key: "framed", label: "framed=1 (align with /camera)", type: "bool", def: true },
        { key: "mirror", label: "mirror=1 (selfie flip)", type: "bool", def: true },
        { key: "label", label: "label=1 (glass pill)", type: "bool", def: false },
        { key: "style", label: "style", type: "select", choices: ["", "unicode"], def: "" },
        { key: "debug", label: "debug=1 (preview 1–8, C cal)", type: "bool", def: false }
      ]
    },
    "/mask": {
      size: "600 × 600",
      mode: "Fluid Organic Mask",
      tip: "Tip: Enable reactive=1 to subtly pulse wobble speed & intensity with live emotions.",
      options: [
        { key: "reactive", label: "reactive=1 (emotion-reactive)", type: "bool", def: true },
        { key: "preview", label: "preview=1 (visible outline)", type: "bool", def: false }
      ]
    }
  };

  let currentRoute = "/camera";
  let currentVals = {};

  function updateBuilderUrl() {
    const cfg = ROUTE_CONFIG[currentRoute];
    const params = new URLSearchParams();
    cfg.options.forEach((opt) => {
      const val = currentVals[opt.key];
      if (opt.type === "bool" && val) params.set(opt.key, "1");
      if (opt.type === "select" && val) params.set(opt.key, val);
    });
    const qs = params.toString();
    const url = `http://127.0.0.1:8787${currentRoute}${qs ? "?" + qs : ""}`;
    if (builderUrlEl) builderUrlEl.textContent = url;
    if (builderSizeEl) builderSizeEl.textContent = cfg.size;
    if (builderModeEl) builderModeEl.textContent = cfg.mode;
    if (builderTipEl) builderTipEl.textContent = cfg.tip;
  }

  function renderBuilderRoute(route) {
    currentRoute = route;
    const cfg = ROUTE_CONFIG[route];
    currentVals = {};
    cfg.options.forEach((opt) => { currentVals[opt.key] = opt.def; });

    routeOpts.forEach((btn) => btn.classList.toggle("active", btn.dataset.route === route));

    if (builderControls) {
      builderControls.innerHTML = "";
      cfg.options.forEach((opt) => {
        if (opt.type === "bool") {
          const lbl = document.createElement("label");
          lbl.className = "opt-check";
          const cb = document.createElement("input");
          cb.type = "checkbox";
          cb.checked = !!opt.def;
          cb.addEventListener("change", () => {
            currentVals[opt.key] = cb.checked;
            updateBuilderUrl();
          });
          lbl.appendChild(cb);
          lbl.appendChild(document.createTextNode(opt.label));
          builderControls.appendChild(lbl);
        } else if (opt.type === "select") {
          const wrap = document.createElement("label");
          wrap.className = "opt-check";
          wrap.textContent = `${opt.key}: `;
          const sel = document.createElement("select");
          sel.className = "opt-select";
          opt.choices.forEach((ch) => {
            const o = document.createElement("option");
            o.value = ch;
            o.textContent = ch || "default";
            sel.appendChild(o);
          });
          sel.value = opt.def;
          sel.addEventListener("change", () => {
            currentVals[opt.key] = sel.value;
            updateBuilderUrl();
          });
          wrap.appendChild(sel);
          builderControls.appendChild(wrap);
        }
      });
    }
    updateBuilderUrl();
  }

  routeOpts.forEach((btn) => btn.addEventListener("click", () => renderBuilderRoute(btn.dataset.route)));
  renderBuilderRoute("/camera");

  // ---------------------------------------------------------------------------
  // 7. Modular CLI Preset Switcher
  // ---------------------------------------------------------------------------
  const CLI_PRESETS = {
    full: {
      cmd: "./obs-smartcam --device 0 --quiet",
      note: "Runs all modules simultaneously: gimbal auto-framing (/camera), 8 Apple gesture reactions (/reactions), animated 3D emotions (/emotion), and fluid mask (/mask)."
    },
    camera: {
      cmd: "./obs-smartcam --device 0 --no-emotion --no-reactions",
      note: "Ultra-light auto-framing webcam only — skips loading both MediaPipe hand models and the emotion classifier."
    },
    reactions: {
      cmd: "./obs-smartcam --device 0 --no-emotion",
      note: "Gimbal auto-framing plus Apple-style hand gesture reactions without emotion recognition."
    },
    square: {
      cmd: "./obs-smartcam --device 0 --frame-aspect 1:1 --frame-size 720x720",
      note: "Perfect 1:1 square auto-framed camera feed for circular or fluid-masked OBS layouts (/camera?shape=circle)."
    },
    emotion: {
      cmd: "./obs-smartcam --device 0 --no-camera --no-reactions --calibrate --emotions Happiness,Surprise,Anger",
      note: "Emotion overlay only with startup neutral-face calibration (skips MJPEG encoding & hand models)."
    }
  };

  const presetTabs = document.querySelectorAll(".preset-tab");
  const presetCmd = document.getElementById("cli-preset-code");
  const presetNote = document.getElementById("cli-preset-note");

  function selectPreset(id) {
    const p = CLI_PRESETS[id] || CLI_PRESETS.full;
    presetTabs.forEach((t) => t.classList.toggle("active", t.dataset.preset === id));
    if (presetCmd) presetCmd.textContent = p.cmd;
    if (presetNote) presetNote.textContent = p.note;
  }

  presetTabs.forEach((t) => t.addEventListener("click", () => selectPreset(t.dataset.preset)));
  selectPreset("full");
})();
