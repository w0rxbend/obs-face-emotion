#pragma once

#include <string_view>

namespace ofe {

// Dedicated OBS Browser Source page for facial emotion emoji overlays (/emotion and /).
// Runs independently from /camera and can be layered directly on top of /camera using ?track=1&framed=1.
inline constexpr std::string_view kEmotionPageHtml = R"HTML(<!doctype html>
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
    font-family: system-ui, -apple-system, "Segoe UI", Roboto, "Helvetica Neue", sans-serif;
    -webkit-font-smoothing: antialiased;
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

  /* Outer anchor: handles layout and smooth face-tracked positioning without conflicting with pop/idle transforms */
  #badge {
    --emo-c1: #cbd5e1;
    --emo-c2: #94a3b8;
    --emo-aura-core: rgba(203, 213, 225, 0.34);
    --emo-aura-mid: rgba(148, 163, 184, 0.16);
    --emo-aura-edge: rgba(100, 116, 139, 0.04);
    --emo-aura-hi: rgba(241, 245, 249, 0.24);
    --emo-glow: rgba(148, 163, 184, 0.28);
    --emo-border: rgba(203, 213, 225, 0.32);
    --emo-text-accent: #e2e8f0;
    --emo-bar-1: #e2e8f0;
    --emo-bar-2: #94a3b8;

    position: relative;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    will-change: left, top;
  }
  #badge.tracked {
    position: absolute;
    left: 50%;
    top: 50%;
    transform: translate(-50%, -50%);
  }
  #badge.tracked.positioned {
    transition: left 125ms cubic-bezier(0.22, 1, 0.36, 1),
                top 125ms cubic-bezier(0.22, 1, 0.36, 1);
  }

  /* Per-emotion color themes */
  #badge.emo-Happiness {
    --emo-c1: #ffd449;
    --emo-c2: #f59e0b;
    --emo-aura-core: rgba(255, 206, 68, 0.56);
    --emo-aura-mid: rgba(245, 158, 11, 0.26);
    --emo-aura-edge: rgba(251, 191, 36, 0.06);
    --emo-aura-hi: rgba(254, 240, 138, 0.42);
    --emo-glow: rgba(251, 191, 36, 0.38);
    --emo-border: rgba(253, 224, 71, 0.50);
    --emo-text-accent: #fef08a;
    --emo-bar-1: #fde047;
    --emo-bar-2: #f59e0b;
  }
  #badge.emo-Anger {
    --emo-c1: #ff4d4f;
    --emo-c2: #dc2626;
    --emo-aura-core: rgba(239, 68, 68, 0.60);
    --emo-aura-mid: rgba(220, 38, 38, 0.28);
    --emo-aura-edge: rgba(234, 88, 12, 0.07);
    --emo-aura-hi: rgba(251, 146, 60, 0.38);
    --emo-glow: rgba(239, 68, 68, 0.42);
    --emo-border: rgba(248, 113, 113, 0.54);
    --emo-text-accent: #fecaca;
    --emo-bar-1: #fb923c;
    --emo-bar-2: #ef4444;
  }
  #badge.emo-Fear {
    --emo-c1: #38bdf8;
    --emo-c2: #06b6d4;
    --emo-aura-core: rgba(56, 189, 248, 0.54);
    --emo-aura-mid: rgba(6, 182, 212, 0.24);
    --emo-aura-edge: rgba(37, 99, 235, 0.06);
    --emo-aura-hi: rgba(125, 211, 252, 0.38);
    --emo-glow: rgba(56, 189, 248, 0.36);
    --emo-border: rgba(56, 189, 248, 0.48);
    --emo-text-accent: #bae6fd;
    --emo-bar-1: #22d3ee;
    --emo-bar-2: #3b82f6;
  }
  #badge.emo-Disgust {
    --emo-c1: #34d399;
    --emo-c2: #65a30d;
    --emo-aura-core: rgba(52, 211, 153, 0.52);
    --emo-aura-mid: rgba(34, 197, 94, 0.24);
    --emo-aura-edge: rgba(132, 204, 22, 0.06);
    --emo-aura-hi: rgba(163, 230, 53, 0.34);
    --emo-glow: rgba(52, 211, 153, 0.35);
    --emo-border: rgba(74, 222, 128, 0.48);
    --emo-text-accent: #bbf7d0;
    --emo-bar-1: #a3e635;
    --emo-bar-2: #10b981;
  }
  #badge.emo-Sadness {
    --emo-c1: #60a5fa;
    --emo-c2: #6366f1;
    --emo-aura-core: rgba(96, 165, 250, 0.48);
    --emo-aura-mid: rgba(59, 130, 246, 0.22);
    --emo-aura-edge: rgba(99, 102, 241, 0.06);
    --emo-aura-hi: rgba(147, 197, 253, 0.32);
    --emo-glow: rgba(96, 165, 250, 0.34);
    --emo-border: rgba(147, 197, 253, 0.44);
    --emo-text-accent: #dbeafe;
    --emo-bar-1: #93c5fd;
    --emo-bar-2: #6366f1;
  }
  #badge.emo-Surprise {
    --emo-c1: #f472b6;
    --emo-c2: #facc15;
    --emo-aura-core: rgba(244, 114, 182, 0.56);
    --emo-aura-mid: rgba(232, 121, 249, 0.24);
    --emo-aura-edge: rgba(250, 204, 21, 0.07);
    --emo-aura-hi: rgba(250, 204, 21, 0.44);
    --emo-glow: rgba(244, 114, 182, 0.38);
    --emo-border: rgba(244, 114, 182, 0.52);
    --emo-text-accent: #fbcfe8;
    --emo-bar-1: #f472b6;
    --emo-bar-2: #facc15;
  }
  #badge.emo-Contempt {
    --emo-c1: #a78bfa;
    --emo-c2: #fbbf24;
    --emo-aura-core: rgba(167, 139, 250, 0.52);
    --emo-aura-mid: rgba(139, 92, 246, 0.24);
    --emo-aura-edge: rgba(251, 191, 36, 0.06);
    --emo-aura-hi: rgba(251, 191, 36, 0.36);
    --emo-glow: rgba(167, 139, 250, 0.36);
    --emo-border: rgba(196, 181, 253, 0.48);
    --emo-text-accent: #ede9fe;
    --emo-bar-1: #a78bfa;
    --emo-bar-2: #fbbf24;
  }
  #badge.emo-Neutral {
    --emo-c1: #cbd5e1;
    --emo-c2: #64748b;
    --emo-aura-core: rgba(203, 213, 225, 0.36);
    --emo-aura-mid: rgba(148, 163, 184, 0.17);
    --emo-aura-edge: rgba(100, 116, 139, 0.04);
    --emo-aura-hi: rgba(241, 245, 249, 0.26);
    --emo-glow: rgba(148, 163, 184, 0.28);
    --emo-border: rgba(203, 213, 225, 0.34);
    --emo-text-accent: #e2e8f0;
    --emo-bar-1: #cbd5e1;
    --emo-bar-2: #94a3b8;
  }

  /* Entrance elastic spring pop-in & crisp fade/shrink exit */
  #badge-body {
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    opacity: 0;
    transform: translateY(24px) scale(0.38) rotate(-7deg);
    transform-origin: center center;
    transition: opacity 165ms cubic-bezier(0.4, 0, 1, 1),
                transform 190ms cubic-bezier(0.4, 0, 0.85, 0.55);
    will-change: transform, opacity;
  }
  #badge.visible #badge-body {
    opacity: 1;
    transform: translateY(0) scale(1) rotate(0deg);
    transition: opacity 210ms ease-out,
                transform 470ms cubic-bezier(0.22, 1.38, 0.36, 1);
  }

  #emoji-stage {
    position: relative;
    width: min(64vmin, 256px);
    height: min(64vmin, 256px);
    display: flex;
    align-items: center;
    justify-content: center;
  }
  #badge.tracked #emoji-stage {
    width: clamp(88px, 14vw, 178px);
    height: clamp(88px, 14vw, 178px);
  }

  /* Soft emotion-color-matched radial ambient halo behind the emoji */
  #aura {
    position: absolute;
    inset: -38%;
    border-radius: 50%;
    pointer-events: none;
    z-index: 0;
    opacity: 0;
    transform: scale(0.7);
    transition: opacity 260ms ease-out, transform 420ms cubic-bezier(0.22, 1.25, 0.36, 1);
    will-change: transform, opacity;
  }
  #badge.visible #aura {
    opacity: 1;
    transform: scale(1);
  }
  #aura::before,
  #aura::after {
    content: "";
    position: absolute;
    inset: 0;
    border-radius: 50%;
    pointer-events: none;
    will-change: transform, opacity;
  }
  #aura::before {
    background: radial-gradient(
      circle at 50% 50%,
      var(--emo-aura-core) 0%,
      var(--emo-aura-mid) 35%,
      var(--emo-aura-edge) 55%,
      rgba(0, 0, 0, 0) 71%
    );
  }
  #aura::after {
    inset: 14%;
    background: radial-gradient(
      circle at 44% 38%,
      var(--emo-aura-hi) 0%,
      rgba(0, 0, 0, 0) 64%
    );
  }

  /* Ambient halo idle pulses (only active while visible) */
  #badge.visible #aura::before {
    animation: aura-breathe 3.2s ease-in-out infinite;
  }
  #badge.visible.emo-Anger #aura::before {
    animation: aura-anger 1.05s ease-in-out infinite;
  }
  #badge.visible.emo-Surprise #aura::before {
    animation: aura-surprise 1.7s ease-in-out infinite;
  }
  #badge.visible.emo-Fear #aura::before {
    animation: aura-fear 1.3s ease-in-out infinite;
  }
  #badge.visible.emo-Happiness #aura::before {
    animation: aura-warm 2.4s ease-in-out infinite;
  }
  #badge.visible.emo-Sadness #aura::before {
    animation: aura-breathe 4.0s ease-in-out infinite;
  }

  /* Direct emotion-to-emotion switch pop-pulse layer */
  #emoji-pulse {
    position: relative;
    z-index: 1;
    width: 100%;
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: center;
    will-change: transform;
  }
  #emoji-stage.switching #emoji-pulse {
    animation: emo-switch-pop 340ms cubic-bezier(0.22, 1.36, 0.36, 1) both;
  }
  #emoji-stage.switching #aura::after {
    animation: aura-switch-flare 340ms ease-out both;
  }

  /* Emoji visual container & per-emotion idle choreography */
  #emoji-wrap {
    width: 100%;
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: center;
    filter: drop-shadow(0 12px 22px rgba(0, 0, 0, 0.42))
            drop-shadow(0 0 14px var(--emo-glow));
    will-change: transform;
  }
  #emoji-wrap svg {
    width: 100%;
    height: 100%;
    display: block;
    overflow: visible;
  }
  #badge:not(.visible) #emoji-wrap svg,
  #badge:not(.visible) #emoji-wrap svg * {
    animation-play-state: paused !important;
  }
  #emoji-wrap.unicode {
    font-size: min(52vmin, 212px);
    line-height: 1;
    font-family: "Noto Color Emoji", "Apple Color Emoji", "Segoe UI Emoji", sans-serif;
  }
  #badge.tracked #emoji-wrap.unicode {
    font-size: clamp(70px, 11.5vw, 146px);
  }

  /* Per-emotion idle motion choreography (runs only while visible) */
  #badge.visible.emo-Happiness #emoji-wrap {
    animation: idle-happiness 2.1s ease-in-out infinite;
  }
  #badge.visible.emo-Anger #emoji-wrap {
    animation: idle-anger 0.95s ease-in-out infinite;
  }
  #badge.visible.emo-Surprise #emoji-wrap {
    animation: idle-surprise 1.75s cubic-bezier(0.34, 1.45, 0.64, 1) infinite;
  }
  #badge.visible.emo-Sadness #emoji-wrap {
    animation: idle-sadness 3.4s ease-in-out infinite;
  }
  #badge.visible.emo-Fear #emoji-wrap {
    animation: idle-fear 0.62s linear infinite;
  }
  #badge.visible.emo-Disgust #emoji-wrap {
    animation: idle-disgust 2.4s ease-in-out infinite;
  }
  #badge.visible.emo-Contempt #emoji-wrap {
    animation: idle-contempt 2.9s ease-in-out infinite;
  }
  #badge.visible.emo-Neutral #emoji-wrap {
    animation: idle-neutral 3.8s ease-in-out infinite;
  }

  /* Modern glassmorphic label pill (?label=1) */
  #caption {
    position: relative;
    z-index: 2;
    margin-top: 12px;
    padding: 7px 16px 10px;
    min-width: 132px;
    border-radius: 999px;
    background: linear-gradient(180deg, rgba(20, 24, 38, 0.72), rgba(10, 13, 22, 0.84));
    backdrop-filter: blur(10px);
    -webkit-backdrop-filter: blur(10px);
    border: 1.5px solid var(--emo-border);
    box-shadow: 0 10px 26px rgba(0, 0, 0, 0.42),
                0 0 20px var(--emo-glow),
                inset 0 1px 0 rgba(255, 255, 255, 0.16);
    color: #f8fafc;
    display: none;
    overflow: hidden;
    white-space: nowrap;
    transition: border-color 260ms ease, box-shadow 260ms ease;
  }
  #caption.show {
    display: inline-flex;
    flex-direction: column;
    align-items: center;
  }
  #badge.tracked #caption {
    margin-top: 8px;
    padding: 5px 13px 8px;
    min-width: 112px;
  }
  .caption-row {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    line-height: 1.1;
  }
  .caption-dot {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--emo-c1);
    box-shadow: 0 0 9px var(--emo-c1);
    flex-shrink: 0;
    transition: background-color 260ms ease, box-shadow 260ms ease;
  }
  #badge.tracked .caption-dot {
    width: 7px;
    height: 7px;
  }
  #caption-name {
    font-size: 16px;
    font-weight: 700;
    letter-spacing: 0.025em;
    color: #ffffff;
    text-shadow: 0 1px 2px rgba(0, 0, 0, 0.45);
  }
  #caption-pct {
    font-size: 13px;
    font-weight: 600;
    font-variant-numeric: tabular-nums;
    letter-spacing: 0.02em;
    color: var(--emo-text-accent);
    opacity: 0.92;
  }
  #badge.tracked #caption-name { font-size: 14px; }
  #badge.tracked #caption-pct { font-size: 12px; }

  .caption-bar-track {
    position: absolute;
    left: 0;
    right: 0;
    bottom: 0;
    height: 3px;
    background: rgba(255, 255, 255, 0.09);
    overflow: hidden;
  }
  #caption-bar {
    width: 100%;
    height: 100%;
    transform-origin: left center;
    transform: scaleX(0);
    background: linear-gradient(90deg, var(--emo-bar-1), var(--emo-bar-2));
    box-shadow: 0 0 10px var(--emo-c1);
    transition: transform 220ms cubic-bezier(0.22, 1, 0.36, 1);
    will-change: transform;
  }

  #debug-bar {
    position: fixed;
    left: 12px;
    bottom: 12px;
    padding: 7px 12px;
    border-radius: 10px;
    background: rgba(10, 13, 22, 0.78);
    backdrop-filter: blur(8px);
    -webkit-backdrop-filter: blur(8px);
    border: 1px solid rgba(255, 255, 255, 0.14);
    color: #bbf7d0;
    font-size: 12.5px;
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    display: none;
    z-index: 20;
  }
  #debug-bar.show { display: block; }

  /* Keyframes: switch pop-pulse */
  @keyframes emo-switch-pop {
    0%   { transform: scale(0.80) translateY(6px) rotate(-5deg); }
    46%  { transform: scale(1.12) translateY(-4px) rotate(2.5deg); }
    76%  { transform: scale(0.97) translateY(1px) rotate(-0.8deg); }
    100% { transform: scale(1) translateY(0) rotate(0deg); }
  }
  @keyframes aura-switch-flare {
    0%   { opacity: 0.35; transform: scale(0.82); }
    45%  { opacity: 1;    transform: scale(1.22); }
    100% { opacity: 0.72; transform: scale(1); }
  }

  /* Keyframes: ambient halo pulses */
  @keyframes aura-breathe {
    0%, 100% { transform: scale(0.95); opacity: 0.78; }
    50%      { transform: scale(1.06); opacity: 0.96; }
  }
  @keyframes aura-warm {
    0%, 100% { transform: scale(0.95); opacity: 0.84; }
    50%      { transform: scale(1.09); opacity: 1; }
  }
  @keyframes aura-anger {
    0%, 100% { transform: scale(0.93); opacity: 0.74; }
    35%      { transform: scale(1.14); opacity: 1; }
    60%      { transform: scale(1.02); opacity: 0.86; }
  }
  @keyframes aura-surprise {
    0%, 100% { transform: scale(0.94); opacity: 0.80; }
    40%      { transform: scale(1.13); opacity: 1; }
  }
  @keyframes aura-fear {
    0%, 100% { transform: scale(0.96); opacity: 0.72; }
    25%      { transform: scale(1.04); opacity: 0.92; }
    50%      { transform: scale(0.93); opacity: 0.68; }
    75%      { transform: scale(1.06); opacity: 0.95; }
  }

  /* Keyframes: distinct per-emotion idle motion */
  @keyframes idle-happiness {
    0%, 100% { transform: translateY(0) scale(1.02, 0.98) rotate(-2deg); }
    25%      { transform: translateY(-7px) scale(0.99, 1.03) rotate(1.5deg); }
    50%      { transform: translateY(0) scale(1.02, 0.98) rotate(2.2deg); }
    75%      { transform: translateY(-6px) scale(0.99, 1.03) rotate(-1.5deg); }
  }
  @keyframes idle-anger {
    0%, 100% { transform: translate(0, 0) scale(1) rotate(0deg); }
    10%      { transform: translate(-2px, -1px) scale(1.04) rotate(-2deg); }
    20%      { transform: translate(2.2px, 1px) scale(1.05) rotate(2deg); }
    30%      { transform: translate(-1.8px, 0.5px) scale(1.045) rotate(-1.5deg); }
    40%      { transform: translate(1.6px, -0.5px) scale(1.03) rotate(1.2deg); }
    55%      { transform: translate(0, -1.5px) scale(1.035) rotate(0deg); }
  }
  @keyframes idle-surprise {
    0%, 100% { transform: translateY(0) scale(1) rotate(0deg); }
    28%      { transform: translateY(-8px) scale(1.055) rotate(2deg); }
    55%      { transform: translateY(-3px) scale(1.015) rotate(-1.4deg); }
    78%      { transform: translateY(-5px) scale(1.03) rotate(0.8deg); }
  }
  @keyframes idle-sadness {
    0%, 100% { transform: translateY(0) scale(1) rotate(0deg); }
    50%      { transform: translateY(5px) scale(0.972) rotate(-2.4deg); }
  }
  @keyframes idle-fear {
    0%, 100% { transform: translate(0, 0) scale(0.985) rotate(0deg); }
    20%      { transform: translate(-1.6px, 0.5px) scale(0.975) rotate(-0.9deg); }
    40%      { transform: translate(1.6px, -0.5px) scale(0.99) rotate(0.9deg); }
    60%      { transform: translate(-1.3px, -0.4px) scale(0.978) rotate(-0.7deg); }
    80%      { transform: translate(1.3px, 0.4px) scale(0.988) rotate(0.7deg); }
  }
  @keyframes idle-disgust {
    0%, 100% { transform: translateY(0) rotate(-2.4deg) skewX(0deg); }
    33%      { transform: translateY(2.5px) rotate(2.2deg) skewX(-1.6deg); }
    66%      { transform: translateY(-2px) rotate(-1.5deg) skewX(1.5deg); }
  }
  @keyframes idle-contempt {
    0%, 100% { transform: translate(0, 0) rotate(-1.6deg); }
    45%      { transform: translate(3px, -2px) rotate(3.2deg); }
    75%      { transform: translate(1.5px, -1px) rotate(1.8deg); }
  }
  @keyframes idle-neutral {
    0%, 100% { transform: translateY(0) scale(1); }
    50%      { transform: translateY(-3.5px) scale(1.016); }
  }
</style>
</head>
<body>
<div id="stage">
  <div id="badge" class="emo-Neutral">
    <div id="badge-body">
      <div id="emoji-stage">
        <div id="aura" aria-hidden="true"></div>
        <div id="emoji-pulse">
          <div id="emoji-wrap"></div>
        </div>
      </div>
      <div id="caption">
        <div class="caption-row">
          <span class="caption-dot" aria-hidden="true"></span>
          <span id="caption-name">Neutral</span>
          <span id="caption-pct">0%</span>
        </div>
        <div class="caption-bar-track" aria-hidden="true">
          <div id="caption-bar"></div>
        </div>
      </div>
    </div>
  </div>
</div>
<div id="debug-bar"></div>
<script>
(() => {
  const params = new URLSearchParams(window.location.search);
  const trackMode = params.get("track") === "1";
  const framedMode = params.get("framed") === "1";
  const mirrorMode = params.get("mirror") === "1";
  const showLabel = params.get("label") === "1";
  const debugMode = params.get("debug") === "1";
  const unicodeMode = params.get("style") === "unicode";

  const badge = document.getElementById("badge");
  const emojiStage = document.getElementById("emoji-stage");
  const emojiPulse = document.getElementById("emoji-pulse");
  const emojiWrap = document.getElementById("emoji-wrap");
  const caption = document.getElementById("caption");
  const captionName = document.getElementById("caption-name");
  const captionPct = document.getElementById("caption-pct");
  const captionBar = document.getElementById("caption-bar");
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
  const EMOTION_SET = new Set(EMOTIONS);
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
  const svgInflight = new Map();
  const svgFailedUntil = new Map();
  const SVG_RETRY_COOLDOWN_MS = 2000;
  let currentEmotion = "";
  let renderedEmotion = "";
  let pendingSvgEmotion = "";
  let currentEmotionClass = "emo-Neutral";
  let es = null;
  let connGen = 0;
  let retryTimer = null;
  let retryDelayMs = 500;
  let positionRafId = null;
  let destroyed = false;

  function cancelPositionRaf() {
    if (positionRafId !== null) {
      cancelAnimationFrame(positionRafId);
      positionRafId = null;
    }
  }

  emojiPulse.addEventListener("animationend", (ev) => {
    if (ev.target === emojiPulse) {
      emojiStage.classList.remove("switching");
    }
  });

  const svgParser = new DOMParser();
  const SVG_NS = "http://www.w3.org/2000/svg";
  const SAFE_SVG_TAGS = new Set([
    "svg", "defs", "radialgradient", "lineargradient", "stop",
    "clippath", "filter", "fedropshadow", "style",
    "ellipse", "circle", "path", "rect", "line", "g"
  ]);
  const FORBIDDEN_SVG_ATTRS = new Set(["href", "xlink:href", "src"]);
  const CSS_URL_RE = /url\s*\(\s*(['"]?)([^)'"]*)\1\s*\)/gi;

  function isSafeCssValue(cssText) {
    if (!cssText) return true;
    const clean = cssText.replace(/\/\*[\s\S]*?\*\//g, "");
    if (
      /\\/.test(clean) ||
      /@import\b/i.test(clean) ||
      /@font-face\b/i.test(clean) ||
      /(?:^|[^a-z0-9_-])(?:-webkit-)?image-set\s*\(/i.test(clean) ||
      /(?:^|[^a-z0-9_-])src\s*\(/i.test(clean)
    ) {
      return false;
    }
    CSS_URL_RE.lastIndex = 0;
    let m;
    while ((m = CSS_URL_RE.exec(clean)) !== null) {
      if (!m[2].trim().startsWith("#")) return false;
    }
    if (/url\s*\(/i.test(clean.replace(CSS_URL_RE, ""))) return false;
    return true;
  }

  function parseSafeSvg(txt) {
    if (!txt || typeof txt !== "string") return null;
    const doc = svgParser.parseFromString(txt.trim(), "image/svg+xml");
    const root = doc && doc.documentElement;
    if (!root || (root.localName || root.nodeName).toLowerCase() !== "svg" || root.querySelector("parsererror")) {
      return null;
    }
    const nodes = [root, ...root.querySelectorAll("*")];
    for (let i = 0; i < nodes.length; i++) {
      const el = nodes[i];
      if (el.namespaceURI !== SVG_NS) return null;
      const tag = (el.localName || el.nodeName || "").toLowerCase();
      if (!SAFE_SVG_TAGS.has(tag)) return null;
      if (tag === "style" && !isSafeCssValue(el.textContent || "")) return null;
      const attrs = el.attributes;
      for (let j = 0; j < attrs.length; j++) {
        const attrName = attrs[j].name.toLowerCase();
        const attrLocal = (attrs[j].localName || attrName).toLowerCase();
        if (
          attrName.startsWith("on") ||
          attrLocal.startsWith("on") ||
          FORBIDDEN_SVG_ATTRS.has(attrName) ||
          FORBIDDEN_SVG_ATTRS.has(attrLocal)
        ) {
          return null;
        }
        const attrVal = attrs[j].value || "";
        if (attrName === "style" || /[\\]|url\s*\(|image-set\s*\(/i.test(attrVal)) {
          if (!isSafeCssValue(attrVal)) return null;
        }
      }
    }
    return root;
  }

  function ensureSvg(name) {
    const safeName = EMOTION_SET.has(name) ? name : "Neutral";
    if (svgCache.has(safeName)) return Promise.resolve(svgCache.get(safeName));
    if (svgInflight.has(safeName)) return svgInflight.get(safeName);
    const failedUntil = svgFailedUntil.get(safeName) || 0;
    if (performance.now() < failedUntil) return Promise.resolve(null);
    const req = fetch("/emoji/" + encodeURIComponent(safeName) + ".svg", { cache: "no-cache" })
      .then((resp) => (resp.ok ? resp.text() : ""))
      .then((txt) => {
        const root = parseSafeSvg(txt);
        if (root) {
          svgFailedUntil.delete(safeName);
          svgCache.set(safeName, root);
        } else {
          svgFailedUntil.set(safeName, performance.now() + SVG_RETRY_COOLDOWN_MS);
        }
        return root;
      })
      .catch(() => {
        svgFailedUntil.set(safeName, performance.now() + SVG_RETRY_COOLDOWN_MS);
        return null;
      })
      .finally(() => {
        svgInflight.delete(safeName);
      });
    svgInflight.set(safeName, req);
    return req;
  }

  if (!unicodeMode && !document.hidden) {
    EMOTIONS.forEach((e) => { ensureSvg(e); });
  }

  function setEmotionClass(emo) {
    const cls = EMOTION_SET.has(emo) ? ("emo-" + emo) : "emo-Neutral";
    if (cls !== currentEmotionClass) {
      badge.classList.remove(currentEmotionClass);
      badge.classList.add(cls);
      currentEmotionClass = cls;
    }
  }

  function triggerSwitchPulse() {
    emojiStage.classList.remove("switching");
    void emojiStage.offsetWidth;
    emojiStage.classList.add("switching");
  }

  function renderEmotionGraphic(emo, fallbackEmoji) {
    const unicodeGlyph = EMOTION_SET.has(emo) ? UNICODE_EMOJI[emo] : "";
    const safeFallback = typeof fallbackEmoji === "string" && fallbackEmoji ? fallbackEmoji : "";
    const fallbackText = unicodeGlyph || safeFallback || "😐";
    if (unicodeMode) {
      pendingSvgEmotion = "";
      emojiWrap.classList.add("unicode");
      emojiWrap.textContent = fallbackText;
      renderedEmotion = emo;
      return;
    }
    const safeName = EMOTION_SET.has(emo) ? emo : "Neutral";
    const cached = svgCache.get(safeName);
    if (cached) {
      pendingSvgEmotion = "";
      emojiWrap.classList.remove("unicode");
      emojiWrap.replaceChildren(document.importNode(cached, true));
      renderedEmotion = emo;
    } else {
      if (!emojiWrap.classList.contains("unicode") || emojiWrap.textContent !== fallbackText) {
        emojiWrap.classList.add("unicode");
        emojiWrap.textContent = fallbackText;
      }
      renderedEmotion = "";
      if (pendingSvgEmotion === emo) return;
      pendingSvgEmotion = emo;
      ensureSvg(safeName).then((root) => {
        if (pendingSvgEmotion === emo) pendingSvgEmotion = "";
        if (!destroyed && currentEmotion === emo && renderedEmotion !== emo && root) {
          emojiWrap.classList.remove("unicode");
          emojiWrap.replaceChildren(document.importNode(root, true));
          renderedEmotion = emo;
        }
      });
    }
  }

  function applyState(st) {
    if (!st || typeof st !== "object") return;
    const rawConf = typeof st.confidence === "number" && Number.isFinite(st.confidence)
      ? Math.max(0, Math.min(1, st.confidence))
      : 0;
    const pct = Math.round(rawConf * 100);

    if (debugMode) {
      if (st.enabled === false) {
        debugBar.textContent = "Emotion module is disabled (--no-emotion). Restart without --no-emotion to enable.";
      } else if (st.calibrating) {
        debugBar.textContent = `[seq ${st.seq ?? 0}] CALIBRATING NEUTRAL BASELINE — look relaxed at screen...`;
      } else {
        const val = typeof st.valence === "number" && Number.isFinite(st.valence) ? st.valence : 0;
        const aro = typeof st.arousal === "number" && Number.isFinite(st.arousal) ? st.arousal : 0;
        const dbgEmo = typeof st.emotion === "string" && st.emotion ? st.emotion : "-";
        debugBar.textContent =
          `[seq ${st.seq ?? 0}] visible=${st.visible} ${dbgEmo} (${pct}%)` +
          (st.has_va ? ` V=${val.toFixed(2)} A=${aro.toFixed(2)}` : "");
      }
    }

    if (st.enabled === false || !st.visible) {
      cancelPositionRaf();
      badge.classList.remove("visible", "positioned");
      emojiStage.classList.remove("switching");
      return;
    }

    const wasVisible = badge.classList.contains("visible");
    const emo = typeof st.emotion === "string" && st.emotion ? st.emotion : "Neutral";
    const changed = emo !== currentEmotion;

    if (changed || renderedEmotion !== emo || (!unicodeMode && !emojiWrap.firstElementChild)) {
      currentEmotion = emo;
      setEmotionClass(emo);
      renderEmotionGraphic(emo, st.emoji);
      if (wasVisible && changed) {
        triggerSwitchPulse();
      }
    }

    if (showLabel) {
      captionName.textContent = emo;
      captionPct.textContent = `${pct}%`;
      captionBar.style.transform = `scaleX(${rawConf.toFixed(3)})`;
    }

    const trackBox = (framedMode && st.framed_box && st.framed_box.valid)
      ? st.framed_box
      : st.box;
    if (
      trackMode &&
      trackBox &&
      trackBox.valid &&
      Number.isFinite(trackBox.x) &&
      Number.isFinite(trackBox.y) &&
      Number.isFinite(trackBox.w) &&
      Number.isFinite(trackBox.h)
    ) {
      const cx = mirrorMode ? (1.0 - trackBox.x) : trackBox.x;
      const offsetX = Math.min(0.92, Math.max(0.08, cx + (trackBox.w * 0.55)));
      const offsetY = Math.min(0.88, Math.max(0.10, trackBox.y - (trackBox.h * 0.42)));
      badge.style.left = `${(offsetX * 100).toFixed(2)}%`;
      badge.style.top = `${(offsetY * 100).toFixed(2)}%`;
      if (!badge.classList.contains("positioned") && positionRafId === null) {
        positionRafId = requestAnimationFrame(() => {
          positionRafId = null;
          if (destroyed || document.hidden || !badge.classList.contains("visible")) return;
          positionRafId = requestAnimationFrame(() => {
            positionRafId = null;
            if (!destroyed && !document.hidden && badge.classList.contains("visible")) {
              badge.classList.add("positioned");
            }
          });
        });
      }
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
    const src = new EventSource("/api/emotion/events");
    es = src;

    src.onopen = () => {
      if (myGen !== connGen || destroyed || es !== src) { src.close(); return; }
      retryDelayMs = 500;
      svgFailedUntil.clear();
      if (!unicodeMode) {
        EMOTIONS.forEach((e) => {
          if (!svgCache.has(e)) ensureSvg(e);
        });
        if (currentEmotion && renderedEmotion !== currentEmotion) {
          renderEmotionGraphic(
            currentEmotion,
            EMOTION_SET.has(currentEmotion) ? UNICODE_EMOJI[currentEmotion] : ""
          );
        }
      }
    };
    src.onmessage = (ev) => {
      if (myGen !== connGen || destroyed || es !== src) return;
      try { applyState(JSON.parse(ev.data)); } catch {}
    };
    src.onerror = () => {
      if (myGen !== connGen || destroyed || es !== src) return;
      src.close();
      es = null;
      cancelPositionRaf();
      badge.classList.remove("visible", "positioned");
      emojiStage.classList.remove("switching");
      if (retryTimer !== null) {
        clearTimeout(retryTimer);
        retryTimer = null;
      }
      const delay = retryDelayMs;
      retryDelayMs = Math.min(5000, retryDelayMs * 2);
      retryTimer = setTimeout(() => {
        retryTimer = null;
        connect();
      }, delay);
    };
  }

  window.addEventListener("online", () => {
    if (destroyed || document.hidden) return;
    retryDelayMs = 500;
    if (!es) connect();
  });

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      cancelPositionRaf();
      badge.classList.remove("visible", "positioned");
      emojiStage.classList.remove("switching");
      disconnect();
    } else {
      retryDelayMs = 500;
      connect();
    }
  });

  window.addEventListener("pagehide", (ev) => {
    if (!ev || !ev.persisted) destroyed = true;
    cancelPositionRaf();
    badge.classList.remove("visible", "positioned");
    emojiStage.classList.remove("switching");
    disconnect();
  });
  window.addEventListener("pageshow", (ev) => {
    if (ev && ev.persisted && !destroyed && !document.hidden) {
      retryDelayMs = 500;
      svgFailedUntil.clear();
      if (!unicodeMode) {
        EMOTIONS.forEach((e) => {
          if (!svgCache.has(e)) ensureSvg(e);
        });
      }
      connect();
    }
  });

  if (debugMode) {
    window.addEventListener("keydown", (e) => {
      if (e.ctrlKey || e.metaKey || e.altKey) return;
      if (e.key === "c" || e.key === "C") {
        fetch("/api/calibrate", { method: "POST" }).catch(() => {});
      } else if (e.key === "0") {
        applyState({ enabled: true, visible: false, emotion: currentEmotion, confidence: 0, seq: 0 });
      } else if (e.key >= "1" && e.key <= "8") {
        const emo = EMOTIONS[Number(e.key) - 1];
        applyState({
          enabled: true,
          visible: true,
          emotion: emo,
          emoji: UNICODE_EMOJI[emo],
          confidence: 0.95,
          has_va: false,
          box: { valid: true, x: 0.5, y: 0.5, w: 0.25, h: 0.35 },
          framed_box: { valid: true, x: 0.5, y: 0.42, w: 0.28, h: 0.36 },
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
