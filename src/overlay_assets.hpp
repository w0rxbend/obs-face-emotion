#pragma once

#include <string_view>

namespace ofe {

// Authentic Twemoji vector SVGs (CC-BY 4.0, https://github.com/jdecked/twemoji)
// bundled inline for zero network/font dependencies in OBS Studio CEF.
inline std::string_view emotion_svg(std::string_view emotion) {
    if (emotion == "Happiness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><path fill="#664500" d="M28.457 17.797c-.06-.135-1.499-3.297-4.457-3.297-2.957 0-4.397 3.162-4.457 3.297-.092.207-.032.449.145.591.175.142.426.147.61.014.012-.009 1.262-.902 3.702-.902 2.426 0 3.674.881 3.702.901.088.066.194.099.298.099.11 0 .221-.037.312-.109.177-.142.238-.386.145-.594zm-12 0c-.06-.135-1.499-3.297-4.457-3.297-2.957 0-4.397 3.162-4.457 3.297-.092.207-.032.449.144.591.176.142.427.147.61.014.013-.009 1.262-.902 3.703-.902 2.426 0 3.674.881 3.702.901.088.066.194.099.298.099.11 0 .221-.037.312-.109.178-.142.237-.386.145-.594zM18 22c-3.623 0-6.027-.422-9-1-.679-.131-2 0-2 2 0 4 4.595 9 11 9 6.404 0 11-5 11-9 0-2-1.321-2.132-2-2-2.973.578-5.377 1-9 1z"/><path fill="#FFF" d="M9 23s3 1 9 1 9-1 9-1-2 4-9 4-9-4-9-4z"/></svg>)SVG";
    }
    if (emotion == "Surprise") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><ellipse fill="#664500" cx="18" cy="27" rx="5" ry="6"/><path fill="#664500" d="M5.999 11c-.208 0-.419-.065-.599-.2-.442-.331-.531-.958-.2-1.4C8.462 5.05 12.816 5 13 5c.552 0 1 .448 1 1 0 .551-.445.998-.996 1-.155.002-3.568.086-6.204 3.6-.196.262-.497.4-.801.4zm24.002 0c-.305 0-.604-.138-.801-.4-2.64-3.521-6.061-3.598-6.206-3.6-.55-.006-.994-.456-.991-1.005C22.006 5.444 22.45 5 23 5c.184 0 4.537.05 7.8 4.4.332.442.242 1.069-.2 1.4-.18.135-.39.2-.599.2z"/><path fill="#F5F8FA" d="M18 23c-1.657 0-3 1.79-3 4h6c0-2.21-1.343-4-3-4z"/><ellipse fill="#664500" cx="12" cy="14.5" rx="2.5" ry="3.5"/><ellipse fill="#664500" cx="24" cy="14.5" rx="2.5" ry="3.5"/></svg>)SVG";
    }
    if (emotion == "Anger") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><path fill="#664500" d="M25.485 29.879C25.44 29.7 24.317 25.5 18 25.5c-6.318 0-7.44 4.2-7.485 4.379-.055.217.043.442.237.554.195.109.439.079.6-.077.019-.019 1.954-1.856 6.648-1.856s6.63 1.837 6.648 1.855c.096.095.224.145.352.145.084 0 .169-.021.246-.064.196-.112.294-.339.239-.557zm-9.778-12.586C12.452 14.038 7.221 14 7 14c-.552 0-.999.447-.999.998-.001.552.446 1 .998 1.002.029 0 1.925.022 3.983.737-.593.64-.982 1.634-.982 2.763 0 1.934 1.119 3.5 2.5 3.5s2.5-1.566 2.5-3.5c0-.174-.019-.34-.037-.507.013 0 .025.007.037.007.256 0 .512-.098.707-.293.391-.391.391-1.023 0-1.414zM29 14c-.221 0-5.451.038-8.707 3.293-.391.391-.391 1.023 0 1.414.195.195.451.293.707.293.013 0 .024-.007.036-.007-.016.167-.036.333-.036.507 0 1.934 1.119 3.5 2.5 3.5s2.5-1.566 2.5-3.5c0-1.129-.389-2.123-.982-2.763 2.058-.715 3.954-.737 3.984-.737.551-.002.998-.45.997-1.002-.001-.551-.447-.998-.999-.998z"/></svg>)SVG";
    }
    if (emotion == "Sadness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><ellipse fill="#664500" cx="11.5" cy="17" rx="2.5" ry="3.5"/><ellipse fill="#664500" cx="24.5" cy="17" rx="2.5" ry="3.5"/><path fill="#664500" d="M5.999 13.5c-.208 0-.419-.065-.599-.2-.442-.331-.531-.958-.2-1.4 3.262-4.35 7.616-4.4 7.8-4.4.552 0 1 .448 1 1 0 .551-.445.998-.996 1-.155.002-3.568.086-6.204 3.6-.196.262-.497.4-.801.4zm24.002 0c-.305 0-.604-.138-.801-.4-2.641-3.521-6.061-3.599-6.206-3.6-.55-.006-.994-.456-.991-1.005.003-.551.447-.995.997-.995.184 0 4.537.05 7.8 4.4.332.442.242 1.069-.2 1.4-.18.135-.39.2-.599.2zm-6.516 14.879C23.474 28.335 22.34 24 18 24s-5.474 4.335-5.485 4.379c-.053.213.044.431.232.544.188.112.433.086.596-.06C13.352 28.855 14.356 28 18 28c3.59 0 4.617.83 4.656.863.095.09.219.137.344.137.084 0 .169-.021.246-.064.196-.112.294-.339.239-.557z"/><path fill="#5DADEC" d="M16 31c0 2.762-2.238 5-5 5s-5-2.238-5-5 4-10 5-10 5 7.238 5 10z"/></svg>)SVG";
    }
    if (emotion == "Fear") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><path fill="#BDDDF4" d="M18 11c8.749 0 16.033 4.509 17.656 10.484.222-1.128.344-2.292.344-3.484 0-9.94-8.059-18-18-18C8.06 0 0 8.06 0 18c0 1.192.123 2.356.344 3.484C1.967 15.509 9.252 11 18 11z"/><ellipse fill="#664500" cx="11.5" cy="16.5" rx="2.5" ry="3.5"/><ellipse fill="#664500" cx="24.5" cy="16.5" rx="2.5" ry="3.5"/><path fill="#664500" d="M5.999 12c-.208 0-.419-.065-.599-.2-.442-.331-.531-.958-.2-1.4C8.462 6.05 12.816 6 13 6c.552 0 1 .448 1 1 0 .551-.445.998-.996 1-.155.002-3.568.086-6.204 3.6-.196.262-.497.4-.801.4zm24.002 0c-.305 0-.604-.138-.801-.4-2.64-3.521-6.061-3.598-6.206-3.6-.55-.006-.994-.456-.991-1.005C22.006 6.444 22.45 6 23 6c.184 0 4.537.05 7.8 4.4.332.442.242 1.069-.2 1.4-.18.135-.39.2-.599.2zm-6.516 15.879C23.474 27.835 22.34 23.5 18 23.5s-5.474 4.335-5.485 4.379c-.053.213.043.431.231.544.187.112.433.086.596-.06.011-.008 1.015-.863 4.658-.863 3.589 0 4.617.83 4.656.863.095.09.219.137.344.137.084 0 .169-.021.246-.064.196-.112.294-.339.239-.557z"/></svg>)SVG";
    }
    if (emotion == "Disgust") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#77B255" d="M35.99 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18 0-9.94 8.06-18 18-18s18 8.06 18 18"/><path fill="#292F33" d="M15.364 26.122l-1.515-2.295c1.154-.762 2.606-1.182 4.089-1.182 1.49 0 2.895.402 4.062 1.162l-1.502 2.305c-1.425-.928-3.721-.924-5.134.01zm12.664-13.086c-.244-.3-6.771-1.502-6.826-1.502-.118 0-.251.089-.275.205-.218 1.027-.052 2.071.466 2.941.521.876 1.337 1.47 2.296 1.673.232.049.471.074.707.074 1.746 0 3.296-1.336 3.686-3.177.014-.075-.006-.156-.054-.214zm-13.272-1.502c-.056 0-6.583 1.202-6.827 1.502-.048.059-.068.14-.052.213.389 1.84 1.939 3.176 3.686 3.176.236 0 .474-.025.707-.074 1.972-.417 3.211-2.486 2.762-4.613-.024-.115-.157-.204-.276-.204z"/><path fill="#3E721D" d="M11.647 29.647c-.444 0-.857-.28-1.005-.724-.185-.555.115-1.155.669-1.339.095-.033 2.453-.877 2.453-3.231s-2.358-3.198-2.458-3.232c-.55-.191-.846-.791-.659-1.342.187-.552.78-.852 1.334-.665.159.053 3.9 1.344 3.9 5.239s-3.741 5.187-3.9 5.239c-.11.037-.223.055-.334.055zm12.705 0c-.111 0-.223-.018-.334-.055-.159-.053-3.9-1.344-3.9-5.239s3.741-5.187 3.9-5.239c.559-.187 1.154.115 1.339.669.185.553-.113 1.151-.664 1.338-.1.034-2.458.878-2.458 3.232s2.358 3.198 2.458 3.232c.551.191.847.791.66 1.342-.15.442-.561.72-1.001.72z"/></svg>)SVG";
    }
    if (emotion == "Contempt") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><path fill="#664500" d="M25.485 27.879C25.44 27.7 24.317 23.5 18 23.5c-6.318 0-7.44 4.2-7.485 4.379-.055.217.043.442.237.554.195.111.439.078.6-.077.019-.019 1.954-1.856 6.648-1.856s6.63 1.837 6.648 1.855c.096.095.224.145.352.145.084 0 .169-.021.246-.064.196-.112.294-.339.239-.557zM29.001 14c-.305 0-.604-.138-.801-.4-2.432-3.244-6.514-.846-6.686-.743-.475.285-1.089.13-1.372-.343-.284-.474-.131-1.088.343-1.372 1.998-1.199 6.514-2.477 9.314 1.257.332.442.242 1.069-.2 1.4-.179.136-.389.201-.598.201zM6.999 14c-.208 0-.419-.065-.599-.2-.442-.331-.531-.958-.2-1.4 2.801-3.734 7.317-2.456 9.314-1.257.474.284.627.898.343 1.372-.284.473-.896.628-1.37.344-.179-.106-4.274-2.475-6.688.742-.195.261-.496.399-.8.399zM29 16c0-.552-.447-1-1-1h-7c-.553 0-1 .448-1 1s.447 1 1 1h5.092c.207.581.756 1 1.408 1 .828 0 1.5-.671 1.5-1.5 0-.11-.014-.217-.036-.321.012-.06.036-.116.036-.179zm-13 0c0-.552-.448-1-1-1H8c-.552 0-1 .448-1 1s.448 1 1 1h5.092c.207.581.756 1 1.408 1 .828 0 1.5-.671 1.5-1.5 0-.11-.014-.217-.036-.321.011-.06.036-.116.036-.179z"/></svg>)SVG";
    }
    if (emotion == "Neutral") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"><path fill="#FFCC4D" d="M36 18c0 9.941-8.059 18-18 18-9.94 0-18-8.059-18-18C0 8.06 8.06 0 18 0c9.941 0 18 8.06 18 18"/><ellipse fill="#664500" cx="11.5" cy="16.5" rx="2.5" ry="3.5"/><ellipse fill="#664500" cx="24.5" cy="16.5" rx="2.5" ry="3.5"/><path fill="#664500" d="M25 26H11c-.552 0-1-.447-1-1s.448-1 1-1h14c.553 0 1 .447 1 1s-.447 1-1 1z"/></svg>)SVG";
    }
    // Transparent empty SVG when hidden
    return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 36 36"></svg>)SVG";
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
    display: flex;
    align-items: center;
    justify-content: center;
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
  #emoji-wrap.unicode {
    font-size: min(56vmin, 220px);
    line-height: 1;
    font-family: "Noto Color Emoji", "Apple Color Emoji", "Segoe UI Emoji", sans-serif;
  }
  #badge.tracked #emoji-wrap.unicode {
    font-size: clamp(72px, 12vw, 150px);
  }
  #caption {
    margin-top: 10px;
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
  const svgMode = params.get("style") === "svg";
  const unicodeMode = !svgMode;

  const badge = document.getElementById("badge");
  const emojiWrap = document.getElementById("emoji-wrap");
  const caption = document.getElementById("caption");
  const debugBar = document.getElementById("debug-bar");

  if (trackMode) badge.classList.add("tracked");
  if (showLabel) caption.classList.add("show");
  if (unicodeMode) emojiWrap.classList.add("unicode");
  if (debugMode) {
    debugBar.classList.add("show");
    debugBar.textContent = "DEBUG: keys 1-8 preview, 0 hide, c calibrate | connecting...";
  }

  const EMOTIONS = [
    "Anger", "Contempt", "Disgust", "Fear",
    "Happiness", "Neutral", "Sadness", "Surprise"
  ];
  const UNICODE_EMOJI = {
    Anger: "😠",
    Contempt: "😒",
    Disgust: "🤢",
    Fear: "😨",
    Happiness: "😄",
    Neutral: "😐",
    Sadness: "😢",
    Surprise: "😲"
  };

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
      const resp = await fetch("/emoji/" + encodeURIComponent(name) + ".svg?v=twemoji", { cache: "no-cache" });
      if (!resp.ok) return "";
      const txt = await resp.text();
      svgCache.set(name, txt);
      return txt;
    } catch {
      return "";
    }
  }

  if (!unicodeMode) {
    EMOTIONS.forEach((e) => { ensureSvg(e); });
  }

  function applyState(st) {
    if (!st || typeof st !== "object") return;
    if (debugMode) {
      if (st.calibrating) {
        debugBar.textContent = `[seq ${st.seq ?? 0}] CALIBRATING NEUTRAL BASELINE — look relaxed at screen...`;
      } else {
        debugBar.textContent =
          `[seq ${st.seq ?? 0}] visible=${st.visible} ${st.emotion || "-"} (${Math.round((st.confidence || 0) * 100)}%)` +
          (st.has_va ? ` V=${(st.valence ?? 0).toFixed(2)} A=${(st.arousal ?? 0).toFixed(2)}` : "");
      }
    }
    if (!st.visible) {
      badge.classList.remove("visible");
      return;
    }
    const emo = st.emotion || "Neutral";
    if (emo !== currentEmotion) {
      currentEmotion = emo;
      if (unicodeMode) {
        emojiWrap.textContent = UNICODE_EMOJI[emo] || st.emoji || "😐";
      } else {
        const cached = svgCache.get(emo);
        if (cached) {
          emojiWrap.innerHTML = cached;
        } else {
          ensureSvg(emo).then((svg) => {
            if (currentEmotion === emo && svg) emojiWrap.innerHTML = svg;
          });
        }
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
      if (e.key === "c" || e.key === "C") {
        fetch("/api/calibrate", { method: "POST" }).catch(() => {});
      } else if (e.key === "0") {
        applyState({ visible: false, emotion: currentEmotion, confidence: 0, seq: 0 });
      } else if (e.key >= "1" && e.key <= "8") {
        const emo = EMOTIONS[Number(e.key) - 1];
        applyState({
          visible: true,
          emotion: emo,
          emoji: UNICODE_EMOJI[emo],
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
