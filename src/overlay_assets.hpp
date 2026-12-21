#pragma once

#include <string_view>

namespace ofe {

// Self-contained vector SVG emojis (zero external fonts or CDN dependencies,
// guaranteed crisp full-color rendering in Linux Flatpak OBS Studio CEF).
inline std::string_view emotion_svg(std::string_view emotion) {
    if (emotion == "Happiness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#FFE866"/><stop offset="70%" stop-color="#FFC629"/><stop offset="100%" stop-color="#F29F05"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#C97A00" stroke-width="4"/>
  <ellipse cx="32" cy="70" rx="10" ry="6" fill="#FF7B7B" opacity="0.55"/>
  <ellipse cx="96" cy="70" rx="10" ry="6" fill="#FF7B7B" opacity="0.55"/>
  <path d="M34 52 Q44 38 54 52" fill="none" stroke="#3B2314" stroke-width="7" stroke-linecap="round"/>
  <path d="M74 52 Q84 38 94 52" fill="none" stroke="#3B2314" stroke-width="7" stroke-linecap="round"/>
  <path d="M32 72 Q64 114 96 72 Z" fill="#592014"/>
  <path d="M36 74 Q64 82 92 74 L90 83 Q64 90 38 83 Z" fill="#FFFFFF"/>
  <path d="M46 92 Q64 108 82 92 Q64 86 46 92 Z" fill="#FF5A79"/>
</svg>)SVG";
    }
    if (emotion == "Surprise") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#FFE866"/><stop offset="70%" stop-color="#FFC629"/><stop offset="100%" stop-color="#F29F05"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#C97A00" stroke-width="4"/>
  <path d="M30 38 Q42 26 54 36" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <path d="M74 36 Q86 26 98 38" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <ellipse cx="44" cy="54" rx="10" ry="12" fill="#FFFFFF" stroke="#3B2314" stroke-width="3"/>
  <ellipse cx="84" cy="54" rx="10" ry="12" fill="#FFFFFF" stroke="#3B2314" stroke-width="3"/>
  <circle cx="44" cy="54" r="5" fill="#22150D"/>
  <circle cx="84" cy="54" r="5" fill="#22150D"/>
  <ellipse cx="64" cy="90" rx="16" ry="20" fill="#592014" stroke="#3B2314" stroke-width="4"/>
  <ellipse cx="64" cy="99" rx="9" ry="7" fill="#FF5A79"/>
</svg>)SVG";
    }
    if (emotion == "Anger") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="40%" cy="28%" r="72%"><stop offset="0%" stop-color="#FF785A"/><stop offset="65%" stop-color="#EB3B2D"/><stop offset="100%" stop-color="#AD1717"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#7A0B0B" stroke-width="4"/>
  <path d="M28 40 L56 52" fill="none" stroke="#2B0B0B" stroke-width="8" stroke-linecap="round"/>
  <path d="M100 40 L72 52" fill="none" stroke="#2B0B0B" stroke-width="8" stroke-linecap="round"/>
  <circle cx="44" cy="60" r="8" fill="#2B0B0B"/>
  <circle cx="84" cy="60" r="8" fill="#2B0B0B"/>
  <circle cx="42" cy="57" r="2.5" fill="#FFFFFF"/>
  <circle cx="82" cy="57" r="2.5" fill="#FFFFFF"/>
  <path d="M36 96 Q64 74 92 96" fill="none" stroke="#2B0B0B" stroke-width="8" stroke-linecap="round"/>
</svg>)SVG";
    }
    if (emotion == "Sadness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#FFE680"/><stop offset="70%" stop-color="#F2B84B"/><stop offset="100%" stop-color="#C98A28"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#9E6A16" stroke-width="4"/>
  <path d="M28 48 Q40 44 52 36" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <path d="M100 48 Q88 44 76 36" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <circle cx="44" cy="58" r="8" fill="#3B2314"/>
  <circle cx="84" cy="58" r="8" fill="#3B2314"/>
  <path d="M90 68 C97 80 100 88 94 94 C88 100 80 96 82 88 C84 80 86 74 90 68 Z" fill="#46B8FF" stroke="#1E7FC2" stroke-width="2.5"/>
  <path d="M40 96 Q64 78 88 96" fill="none" stroke="#3B2314" stroke-width="7" stroke-linecap="round"/>
</svg>)SVG";
    }
    if (emotion == "Fear") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><linearGradient id="g" x1="0%" y1="0%" x2="0%" y2="100%"><stop offset="0%" stop-color="#5AA9FF"/><stop offset="48%" stop-color="#A6C8E8"/><stop offset="100%" stop-color="#FFCA47"/></linearGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#3D6B99" stroke-width="4"/>
  <ellipse cx="43" cy="54" rx="11" ry="13" fill="#FFFFFF" stroke="#22313F" stroke-width="3"/>
  <ellipse cx="85" cy="54" rx="11" ry="13" fill="#FFFFFF" stroke="#22313F" stroke-width="3"/>
  <circle cx="43" cy="54" r="4" fill="#1A2530"/>
  <circle cx="85" cy="54" r="4" fill="#1A2530"/>
  <path d="M38 98 C40 78 88 78 90 98 C76 92 52 92 38 98 Z" fill="#2A3B4C" stroke="#1A2530" stroke-width="3"/>
  <path d="M100 28 C108 42 110 52 103 56 C96 60 90 54 92 46 C94 38 97 34 100 28 Z" fill="#4FD1FF"/>
</svg>)SVG";
    }
    if (emotion == "Disgust") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#C6F065"/><stop offset="68%" stop-color="#84CC33"/><stop offset="100%" stop-color="#4B8F1E"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#346612" stroke-width="4"/>
  <path d="M30 48 L52 56 L30 64" fill="none" stroke="#233B10" stroke-width="6.5" stroke-linecap="round" stroke-linejoin="round"/>
  <path d="M98 48 L76 56 L98 64" fill="none" stroke="#233B10" stroke-width="6.5" stroke-linecap="round" stroke-linejoin="round"/>
  <path d="M38 92 Q48 80 58 90 T78 90 T92 84" fill="none" stroke="#233B10" stroke-width="7" stroke-linecap="round"/>
</svg>)SVG";
    }
    if (emotion == "Contempt") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#FFE866"/><stop offset="70%" stop-color="#FFC629"/><stop offset="100%" stop-color="#F29F05"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#C97A00" stroke-width="4"/>
  <path d="M30 44 L54 44" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <path d="M74 38 Q86 30 98 38" fill="none" stroke="#3B2314" stroke-width="6" stroke-linecap="round"/>
  <ellipse cx="44" cy="56" rx="10" ry="8" fill="#FFFFFF" stroke="#3B2314" stroke-width="3"/>
  <ellipse cx="84" cy="56" rx="10" ry="8" fill="#FFFFFF" stroke="#3B2314" stroke-width="3"/>
  <circle cx="49" cy="56" r="4.5" fill="#22150D"/>
  <circle cx="89" cy="56" r="4.5" fill="#22150D"/>
  <path d="M44 90 Q70 92 92 78" fill="none" stroke="#3B2314" stroke-width="7" stroke-linecap="round"/>
</svg>)SVG";
    }
    if (emotion == "Neutral") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <defs><radialGradient id="g" cx="38%" cy="30%" r="70%"><stop offset="0%" stop-color="#FFE866"/><stop offset="70%" stop-color="#FFC629"/><stop offset="100%" stop-color="#F29F05"/></radialGradient></defs>
  <circle cx="64" cy="64" r="58" fill="url(#g)" stroke="#C97A00" stroke-width="4"/>
  <circle cx="44" cy="54" r="8" fill="#3B2314"/>
  <circle cx="84" cy="54" r="8" fill="#3B2314"/>
  <line x1="42" y1="88" x2="86" y2="88" stroke="#3B2314" stroke-width="8" stroke-linecap="round"/>
</svg>)SVG";
    }
    // Transparent empty SVG when hidden
    return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128"></svg>)SVG";
}

inline constexpr std::string_view kOverlayHtml = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>OBS Face Emotion Overlay</title>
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
    display: flex;
    align-items: center;
    justify-content: center;
  }
  #badge {
    position: relative;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    opacity: 0;
    transform: scale(0.35) translateY(22px);
    transition: opacity 220ms ease-out, transform 320ms cubic-bezier(0.22, 1.4, 0.36, 1);
    will-change: transform, opacity, left, top;
    filter: drop-shadow(0 12px 24px rgba(0, 0, 0, 0.45));
  }
  #badge.tracked {
    position: absolute;
    transform-origin: center center;
  }
  #badge.visible {
    opacity: 1;
    transform: scale(1) translateY(0);
  }
  #emoji-wrap {
    width: min(68vmin, 260px);
    height: min(68vmin, 260px);
    animation: idle-float 2.2s ease-in-out infinite;
  }
  #badge.tracked #emoji-wrap {
    width: clamp(88px, 14vw, 180px);
    height: clamp(88px, 14vw, 180px);
  }
  #emoji-wrap svg {
    width: 100%;
    height: 100%;
    display: block;
  }
  @keyframes idle-float {
    0%, 100% { transform: translateY(0px) rotate(-2deg); }
    50%      { transform: translateY(-10px) rotate(2deg); }
  }
  #caption {
    margin-top: 8px;
    padding: 5px 14px;
    border-radius: 999px;
    background: rgba(15, 18, 26, 0.78);
    color: #fff;
    font-size: 20px;
    font-weight: 700;
    letter-spacing: 0.02em;
    border: 2px solid rgba(255, 255, 255, 0.22);
    display: none;
    white-space: nowrap;
  }
  #caption.show { display: inline-block; }
  #debug-bar {
    position: fixed;
    left: 12px;
    bottom: 12px;
    padding: 6px 10px;
    border-radius: 8px;
    background: rgba(0, 0, 0, 0.72);
    color: #b8f5c8;
    font-size: 13px;
    font-family: monospace;
    display: none;
  }
  #debug-bar.show { display: block; }
</style>
</head>
<body>
<div id="stage">
  <div id="badge">
    <div id="emoji-wrap"></div>
    <div id="caption"></div>
  </div>
</div>
<div id="debug-bar"></div>
<script>
(() => {
  const params = new URLSearchParams(window.location.search);
  const trackMode = params.get("track") === "1";
  const mirrorMode = params.get("mirror") === "1";
  const showLabel = params.get("label") === "1";
  const debugMode = params.get("debug") === "1";

  const badge = document.getElementById("badge");
  const emojiWrap = document.getElementById("emoji-wrap");
  const caption = document.getElementById("caption");
  const debugBar = document.getElementById("debug-bar");

  if (trackMode) badge.classList.add("tracked");
  if (showLabel) caption.classList.add("show");
  if (debugMode) {
    debugBar.classList.add("show");
    debugBar.textContent = "DEBUG: keys 1-8 preview emotion, 0 hide | connecting...";
  }

  const EMOTIONS = [
    "Anger", "Contempt", "Disgust", "Fear",
    "Happiness", "Neutral", "Sadness", "Surprise"
  ];
  const svgCache = new Map();
  let currentEmotion = "";
  let es = null;
  let connGen = 0;
  let retryTimer = null;
  let retryDelayMs = 500;
  let destroyed = false;

  async function ensureSvg(name) {
    if (svgCache.has(name)) return svgCache.get(name);
    try {
      const resp = await fetch("/emoji/" + encodeURIComponent(name) + ".svg", { cache: "force-cache" });
      if (!resp.ok) return "";
      const txt = await resp.text();
      svgCache.set(name, txt);
      return txt;
    } catch {
      return "";
    }
  }

  // Preload all 8 crisp vector SVGs once so transitions are 0ms
  EMOTIONS.forEach((e) => { ensureSvg(e); });

  function applyState(st) {
    if (!st || typeof st !== "object") return;
    if (debugMode) {
      debugBar.textContent =
        `[seq ${st.seq ?? 0}] visible=${st.visible} ${st.emotion || "-"} (${Math.round((st.confidence || 0) * 100)}%)` +
        (st.has_va ? ` V=${(st.valence ?? 0).toFixed(2)} A=${(st.arousal ?? 0).toFixed(2)}` : "");
    }
    if (!st.visible) {
      badge.classList.remove("visible");
      return;
    }
    const emo = st.emotion || "Neutral";
    if (emo !== currentEmotion) {
      currentEmotion = emo;
      const cached = svgCache.get(emo);
      if (cached) {
        emojiWrap.innerHTML = cached;
      } else {
        ensureSvg(emo).then((svg) => {
          if (currentEmotion === emo && svg) emojiWrap.innerHTML = svg;
        });
      }
    }
    if (showLabel) {
      caption.textContent = `${emo} ${Math.round((st.confidence || 0) * 100)}%`;
    }
    if (trackMode && st.box && st.box.valid) {
      const cx = mirrorMode ? (1.0 - st.box.x) : st.box.x;
      const offsetX = Math.min(0.92, Math.max(0.08, cx + (st.box.w * 0.55)));
      const offsetY = Math.min(0.88, Math.max(0.10, st.box.y - (st.box.h * 0.42)));
      badge.style.left = `${(offsetX * 100).toFixed(2)}%`;
      badge.style.top = `${(offsetY * 100).toFixed(2)}%`;
      badge.style.marginLeft = "-75px";
      badge.style.marginTop = "-75px";
    }
    badge.classList.add("visible");
  }

  function disconnect() {
    connGen += 1;
    if (retryTimer !== null) {
      clearTimeout(retryTimer);
      retryTimer = null;
    }
    if (es) {
      es.close();
      es = null;
    }
  }

  function connect() {
    if (destroyed || document.hidden) return;
    disconnect();
    const myGen = connGen;
    const src = new EventSource("/events");
    es = src;

    src.onopen = () => {
      if (myGen !== connGen || destroyed) { src.close(); return; }
      retryDelayMs = 500;
    };
    src.onmessage = (ev) => {
      if (myGen !== connGen || destroyed) return;
      try { applyState(JSON.parse(ev.data)); } catch {}
    };
    src.onerror = () => {
      if (myGen !== connGen || destroyed) return;
      src.close();
      if (es === src) es = null;
      const delay = retryDelayMs;
      retryDelayMs = Math.min(5000, retryDelayMs * 2);
      retryTimer = setTimeout(() => {
        retryTimer = null;
        connect();
      }, delay);
    };
  }

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      disconnect();
    } else {
      connect();
    }
  });

  window.addEventListener("pagehide", () => { destroyed = true; disconnect(); });
  window.addEventListener("beforeunload", () => { destroyed = true; disconnect(); });

  if (debugMode) {
    window.addEventListener("keydown", (e) => {
      if (e.key === "0") {
        applyState({ visible: false, emotion: currentEmotion, confidence: 0, seq: 0 });
      } else if (e.key >= "1" && e.key <= "8") {
        const emo = EMOTIONS[Number(e.key) - 1];
        applyState({
          visible: true,
          emotion: emo,
          confidence: 0.95,
          has_va: false,
          box: { valid: true, x: 0.5, y: 0.5, w: 0.25, h: 0.35 },
          seq: 0
        });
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
