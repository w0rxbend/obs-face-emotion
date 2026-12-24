#pragma once

#include <string_view>

namespace ofe {

// Custom glossy 3D vector SVGs with GPU-friendly CSS animations, bundled inline
// for zero network/font dependencies in OBS Studio CEF and standalone SVG viewers.
inline std::string_view emotion_svg(std::string_view emotion) {
    if (emotion == "Happiness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="hap-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#8A4B00" stop-opacity="0.34"/>
    <stop offset="68%" stop-color="#8A4B00" stop-opacity="0.12"/>
    <stop offset="100%" stop-color="#8A4B00" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="hap-bg" cx="42%" cy="28%" r="72%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#FFF8C4"/>
    <stop offset="34%" stop-color="#FFD854"/>
    <stop offset="72%" stop-color="#FFA324"/>
    <stop offset="93%" stop-color="#E06D00"/>
    <stop offset="100%" stop-color="#FFB94E"/>
  </radialGradient>
  <radialGradient id="hap-inner" cx="50%" cy="46%" r="54%">
    <stop offset="76%" stop-color="#B84B00" stop-opacity="0"/>
    <stop offset="94%" stop-color="#A84300" stop-opacity="0.24"/>
    <stop offset="100%" stop-color="#7A2E00" stop-opacity="0.42"/>
  </radialGradient>
  <linearGradient id="hap-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.78"/>
    <stop offset="58%" stop-color="#FFFFFF" stop-opacity="0.22"/>
    <stop offset="100%" stop-color="#FFFFFF" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="hap-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFF5BA" stop-opacity="0"/>
    <stop offset="100%" stop-color="#FFF0A6" stop-opacity="0.52"/>
  </linearGradient>
  <radialGradient id="hap-blush" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#FF5484" stop-opacity="0.68"/>
    <stop offset="55%" stop-color="#FF7D6B" stop-opacity="0.30"/>
    <stop offset="100%" stop-color="#FF8C66" stop-opacity="0"/>
  </radialGradient>
  <linearGradient id="hap-eye" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#6B3105"/>
    <stop offset="100%" stop-color="#3B1800"/>
  </linearGradient>
  <linearGradient id="hap-mouth" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#5E1614"/>
    <stop offset="65%" stop-color="#8F2224"/>
    <stop offset="100%" stop-color="#B83238"/>
  </linearGradient>
  <linearGradient id="hap-teeth" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="80%" stop-color="#F2F4F8"/>
    <stop offset="100%" stop-color="#DCE2EC"/>
  </linearGradient>
  <linearGradient id="hap-tongue" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FF8AA8"/>
    <stop offset="100%" stop-color="#E63969"/>
  </linearGradient>
  <linearGradient id="hap-star" x1="0%" y1="0%" x2="100%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="45%" stop-color="#FFE675"/>
    <stop offset="100%" stop-color="#FF9E2C"/>
  </linearGradient>
  <clipPath id="hap-mouth-clip">
    <path d="M 38 74 C 46 77.5, 82 77.5, 90 74 C 92.5 73, 94.5 75.5, 93.5 79 C 89.5 94.5, 78 103.5, 64 103.5 C 50 103.5, 38.5 94.5, 34.5 79 C 33.5 75.5, 35.5 73, 38 74 Z"/>
  </clipPath>
  <filter id="hap-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.6" flood-color="#8A3E00" flood-opacity="0.32"/>
  </filter>
</defs>
<style>
  .hap-body { transform-box: fill-box; transform-origin: center; animation: hap-bob 2.6s ease-in-out infinite; }
  .hap-shadow-el { transform-box: fill-box; transform-origin: center; animation: hap-shad 2.6s ease-in-out infinite; }
  .hap-cheek { transform-box: fill-box; transform-origin: center; animation: hap-glow 2.6s ease-in-out infinite; }
  .hap-star-a { transform-box: fill-box; transform-origin: center; animation: hap-twinkle-a 2.1s ease-in-out infinite; }
  .hap-star-b { transform-box: fill-box; transform-origin: center; animation: hap-twinkle-b 2.5s ease-in-out 0.6s infinite; }
  .hap-star-c { transform-box: fill-box; transform-origin: center; animation: hap-twinkle-a 2.3s ease-in-out 1.1s infinite; }
  .hap-star-d { transform-box: fill-box; transform-origin: center; animation: hap-twinkle-b 1.9s ease-in-out 0.3s infinite; }
  @keyframes hap-bob {
    0%, 100% { transform: translateY(0px) scale(1); }
    50% { transform: translateY(-2.8px) scale(1.018); }
  }
  @keyframes hap-shad {
    0%, 100% { transform: scale(1); opacity: 0.9; }
    50% { transform: scale(0.92); opacity: 0.65; }
  }
  @keyframes hap-glow {
    0%, 100% { transform: scale(0.96); opacity: 0.78; }
    50% { transform: scale(1.06); opacity: 1; }
  }
  @keyframes hap-twinkle-a {
    0%, 100% { transform: scale(0.68) rotate(-10deg); opacity: 0.35; }
    50% { transform: scale(1.16) rotate(12deg); opacity: 1; }
  }
  @keyframes hap-twinkle-b {
    0%, 100% { transform: scale(0.55) rotate(12deg); opacity: 0.22; }
    50% { transform: scale(1.12) rotate(-10deg); opacity: 0.96; }
  }
</style>
<ellipse class="hap-shadow-el" cx="64" cy="120" rx="34" ry="5.5" fill="url(#hap-shadow)"/>
<g class="hap-body">
  <circle cx="64" cy="66" r="51" fill="url(#hap-bg)"/>
  <circle cx="64" cy="66" r="51" fill="url(#hap-inner)"/>
  <path d="M 27 89 A 44 44 0 0 0 101 89 A 47 43 0 0 1 27 89 Z" fill="url(#hap-rim)"/>
  <ellipse cx="64" cy="34" rx="33" ry="16" fill="url(#hap-gloss)"/>
  <ellipse cx="44" cy="27" rx="11" ry="4.5" transform="rotate(-20 44 27)" fill="#FFFFFF" opacity="0.55"/>
  <ellipse class="hap-cheek" cx="31" cy="74" rx="12.5" ry="8.5" fill="url(#hap-blush)"/>
  <ellipse class="hap-cheek" cx="97" cy="74" rx="12.5" ry="8.5" fill="url(#hap-blush)"/>
  <g filter="url(#hap-drop)">
    <path d="M 33 59 C 36.5 47.5, 51.5 47.5, 55 59" fill="none" stroke="url(#hap-eye)" stroke-width="6.5" stroke-linecap="round"/>
    <path d="M 73 59 C 76.5 47.5, 91.5 47.5, 95 59" fill="none" stroke="url(#hap-eye)" stroke-width="6.5" stroke-linecap="round"/>
    <path d="M 36 55 C 39.5 49, 48.5 49, 52 55" fill="none" stroke="#FFE4A3" stroke-width="1.3" stroke-linecap="round" opacity="0.4"/>
    <path d="M 76 55 C 79.5 49, 88.5 49, 92 55" fill="none" stroke="#FFE4A3" stroke-width="1.3" stroke-linecap="round" opacity="0.4"/>
  </g>
  <g filter="url(#hap-drop)">
    <path d="M 38 74 C 46 77.5, 82 77.5, 90 74 C 92.5 73, 94.5 75.5, 93.5 79 C 89.5 94.5, 78 103.5, 64 103.5 C 50 103.5, 38.5 94.5, 34.5 79 C 33.5 75.5, 35.5 73, 38 74 Z" fill="url(#hap-mouth)"/>
    <g clip-path="url(#hap-mouth-clip)">
      <path d="M 34 73 C 46 77, 82 77, 94 73 L 94 84.5 C 80 87, 48 87, 34 84.5 Z" fill="url(#hap-teeth)"/>
      <ellipse cx="64" cy="102" rx="18" ry="11.5" fill="url(#hap-tongue)"/>
      <ellipse cx="64" cy="96.5" rx="9" ry="3" fill="#FFB8CB" opacity="0.48"/>
    </g>
    <path d="M 38 74 C 46 77.5, 82 77.5, 90 74 C 92.5 73, 94.5 75.5, 93.5 79 C 89.5 94.5, 78 103.5, 64 103.5 C 50 103.5, 38.5 94.5, 34.5 79 C 33.5 75.5, 35.5 73, 38 74 Z" fill="none" stroke="#521608" stroke-width="1.8"/>
  </g>
</g>
<g class="hap-star-a">
  <path d="M 107 12 L 109.7 20.3 L 118 23 L 109.7 25.7 L 107 34 L 104.3 25.7 L 96 23 L 104.3 20.3 Z" fill="url(#hap-star)"/>
</g>
<g class="hap-star-b">
  <path d="M 21 15 L 23.2 21.8 L 30 24 L 23.2 26.2 L 21 33 L 18.8 26.2 L 12 24 L 18.8 21.8 Z" fill="url(#hap-star)"/>
</g>
<g class="hap-star-c">
  <path d="M 116 36 L 117.5 40.5 L 122 42 L 117.5 43.5 L 116 48 L 114.5 43.5 L 110 42 L 114.5 40.5 Z" fill="#FFF3A8"/>
</g>
<g class="hap-star-d">
  <path d="M 13 40 L 14.3 43.7 L 18 45 L 14.3 46.3 L 13 50 L 11.7 46.3 L 8 45 L 11.7 43.7 Z" fill="#FFF3A8"/>
</g>
</svg>)SVG";
    }
    if (emotion == "Surprise") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="sur-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#8C2F18" stop-opacity="0.34"/>
    <stop offset="70%" stop-color="#8C2F18" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#8C2F18" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="sur-bg" cx="42%" cy="28%" r="72%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#FFF5C4"/>
    <stop offset="34%" stop-color="#FFC95C"/>
    <stop offset="72%" stop-color="#FF8354"/>
    <stop offset="93%" stop-color="#DF4738"/>
    <stop offset="100%" stop-color="#FF9C6E"/>
  </radialGradient>
  <radialGradient id="sur-inner" cx="50%" cy="46%" r="54%">
    <stop offset="76%" stop-color="#A8241C" stop-opacity="0"/>
    <stop offset="94%" stop-color="#9E1E1A" stop-opacity="0.24"/>
    <stop offset="100%" stop-color="#751212" stop-opacity="0.44"/>
  </radialGradient>
  <linearGradient id="sur-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.78"/>
    <stop offset="60%" stop-color="#FFFFFF" stop-opacity="0.20"/>
    <stop offset="100%" stop-color="#FFFFFF" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="sur-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFE4B5" stop-opacity="0"/>
    <stop offset="100%" stop-color="#FFE0A3" stop-opacity="0.48"/>
  </linearGradient>
  <radialGradient id="sur-sclera" cx="42%" cy="32%" r="65%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="78%" stop-color="#F2F6FC"/>
    <stop offset="100%" stop-color="#D5DFEE"/>
  </radialGradient>
  <radialGradient id="sur-iris" cx="38%" cy="32%" r="68%">
    <stop offset="0%" stop-color="#583075"/>
    <stop offset="52%" stop-color="#2B1540"/>
    <stop offset="100%" stop-color="#140920"/>
  </radialGradient>
  <linearGradient id="sur-brow" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#782E12"/>
    <stop offset="100%" stop-color="#471808"/>
  </linearGradient>
  <radialGradient id="sur-mouth" cx="50%" cy="35%" r="65%">
    <stop offset="0%" stop-color="#4A1024"/>
    <stop offset="65%" stop-color="#7D1E3B"/>
    <stop offset="100%" stop-color="#380B18"/>
  </radialGradient>
  <linearGradient id="sur-tongue" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FF8DA8"/>
    <stop offset="100%" stop-color="#E03A64"/>
  </linearGradient>
  <linearGradient id="sur-burst" x1="0%" y1="0%" x2="100%" y2="100%">
    <stop offset="0%" stop-color="#FFF08A"/>
    <stop offset="100%" stop-color="#FF6B52"/>
  </linearGradient>
  <radialGradient id="sur-blush" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#FF4F6E" stop-opacity="0.48"/>
    <stop offset="100%" stop-color="#FF785A" stop-opacity="0"/>
  </radialGradient>
  <clipPath id="sur-mouth-clip">
    <ellipse cx="64" cy="91" rx="11.5" ry="14.5"/>
  </clipPath>
  <filter id="sur-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.8" flood-color="#7A2410" flood-opacity="0.34"/>
  </filter>
</defs>
<style>
  .sur-body { transform-box: fill-box; transform-origin: center; animation: sur-pop 2.4s ease-in-out infinite; }
  .sur-brows { transform-box: fill-box; transform-origin: center; animation: sur-brow-lift 2.4s ease-in-out infinite; }
  .sur-pupil { transform-box: fill-box; transform-origin: center; animation: sur-dilate 2.0s ease-in-out infinite; }
  .sur-spark { transform-box: fill-box; transform-origin: center; animation: sur-glint 1.6s ease-in-out infinite; }
  .sur-mouth-g { transform-box: fill-box; transform-origin: center; animation: sur-o 2.4s ease-in-out infinite; }
  .sur-burst-a { transform-box: fill-box; transform-origin: center; animation: sur-ray 1.8s ease-in-out infinite; }
  .sur-burst-b { transform-box: fill-box; transform-origin: center; animation: sur-ray 1.8s ease-in-out 0.9s infinite; }
  @keyframes sur-pop {
    0%, 100% { transform: scale(1) translateY(0px); }
    45% { transform: scale(1.024) translateY(-1.8px); }
  }
  @keyframes sur-brow-lift {
    0%, 100% { transform: translateY(0px); }
    45% { transform: translateY(-2.4px); }
  }
  @keyframes sur-dilate {
    0%, 100% { transform: scale(0.94); }
    50% { transform: scale(1.08); }
  }
  @keyframes sur-glint {
    0%, 100% { transform: scale(0.82); opacity: 0.72; }
    50% { transform: scale(1.18); opacity: 1; }
  }
  @keyframes sur-o {
    0%, 100% { transform: scale(1); }
    45% { transform: scale(1.06, 1.09); }
  }
  @keyframes sur-ray {
    0%, 100% { transform: scale(0.84); opacity: 0.28; }
    50% { transform: scale(1.1); opacity: 1; }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#sur-shadow)"/>
<g class="sur-burst-a" stroke="url(#sur-burst)" stroke-width="3.8" stroke-linecap="round">
  <line x1="11" y1="18" x2="20" y2="26"/>
  <line x1="117" y1="18" x2="108" y2="26"/>
  <line x1="4" y1="53" x2="11" y2="55"/>
  <line x1="124" y1="53" x2="117" y2="55"/>
</g>
<g class="sur-burst-b" stroke="#FFE680" stroke-width="3.4" stroke-linecap="round">
  <line x1="34" y1="6" x2="38" y2="14"/>
  <line x1="94" y1="6" x2="90" y2="14"/>
  <line x1="8" y1="81" x2="14" y2="79"/>
  <line x1="120" y1="81" x2="114" y2="79"/>
</g>
<g class="sur-body">
  <circle cx="64" cy="66" r="47" fill="url(#sur-bg)"/>
  <circle cx="64" cy="66" r="47" fill="url(#sur-inner)"/>
  <path d="M 30 88 A 40 40 0 0 0 98 88 A 43 39 0 0 1 30 88 Z" fill="url(#sur-rim)"/>
  <ellipse cx="64" cy="36" rx="30" ry="14" fill="url(#sur-gloss)"/>
  <ellipse cx="45" cy="29" rx="9.5" ry="3.8" transform="rotate(-20 45 29)" fill="#FFFFFF" opacity="0.52"/>
  <ellipse cx="32" cy="76" rx="10" ry="6" fill="url(#sur-blush)"/>
  <ellipse cx="96" cy="76" rx="10" ry="6" fill="url(#sur-blush)"/>
  <g class="sur-brows" filter="url(#sur-drop)">
    <path d="M 33 41 C 38 32, 49 30.5, 55 36.5" fill="none" stroke="url(#sur-brow)" stroke-width="5.2" stroke-linecap="round"/>
    <path d="M 95 41 C 90 32, 79 30.5, 73 36.5" fill="none" stroke="url(#sur-brow)" stroke-width="5.2" stroke-linecap="round"/>
  </g>
  <g filter="url(#sur-drop)">
    <ellipse cx="46" cy="59" rx="12.2" ry="14.2" fill="url(#sur-sclera)" stroke="#752B14" stroke-width="1.6"/>
    <g class="sur-pupil">
      <circle cx="46.5" cy="59.5" r="7.8" fill="url(#sur-iris)"/>
      <circle cx="46.5" cy="59.5" r="4.2" fill="#0B0414"/>
      <g class="sur-spark">
        <circle cx="43" cy="55.5" r="3.1" fill="#FFFFFF"/>
        <circle cx="50" cy="63" r="1.5" fill="#D8ECFF" opacity="0.9"/>
      </g>
    </g>
    <ellipse cx="82" cy="59" rx="12.2" ry="14.2" fill="url(#sur-sclera)" stroke="#752B14" stroke-width="1.6"/>
    <g class="sur-pupil">
      <circle cx="81.5" cy="59.5" r="7.8" fill="url(#sur-iris)"/>
      <circle cx="81.5" cy="59.5" r="4.2" fill="#0B0414"/>
      <g class="sur-spark">
        <circle cx="78" cy="55.5" r="3.1" fill="#FFFFFF"/>
        <circle cx="85" cy="63" r="1.5" fill="#D8ECFF" opacity="0.9"/>
      </g>
    </g>
  </g>
  <g class="sur-mouth-g" filter="url(#sur-drop)">
    <ellipse cx="64" cy="91" rx="11.5" ry="14.5" fill="url(#sur-mouth)"/>
    <g clip-path="url(#sur-mouth-clip)">
      <ellipse cx="64" cy="103" rx="9" ry="6.5" fill="url(#sur-tongue)"/>
      <ellipse cx="64" cy="100" rx="4.5" ry="1.8" fill="#FFC2D2" opacity="0.5"/>
    </g>
    <ellipse cx="64" cy="91" rx="11.5" ry="14.5" fill="none" stroke="#5E161E" stroke-width="2"/>
  </g>
</g>
</svg>)SVG";
    }
    if (emotion == "Anger") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="ang-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#6B060D" stop-opacity="0.38"/>
    <stop offset="70%" stop-color="#6B060D" stop-opacity="0.12"/>
    <stop offset="100%" stop-color="#6B060D" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="ang-bg" cx="42%" cy="28%" r="74%" fx="36%" fy="20%">
    <stop offset="0%" stop-color="#FFD16E"/>
    <stop offset="28%" stop-color="#FF7F32"/>
    <stop offset="68%" stop-color="#E62B24"/>
    <stop offset="92%" stop-color="#960718"/>
    <stop offset="100%" stop-color="#D92929"/>
  </radialGradient>
  <radialGradient id="ang-inner" cx="50%" cy="46%" r="54%">
    <stop offset="74%" stop-color="#5E000A" stop-opacity="0"/>
    <stop offset="93%" stop-color="#5E000A" stop-opacity="0.28"/>
    <stop offset="100%" stop-color="#3D0006" stop-opacity="0.48"/>
  </radialGradient>
  <linearGradient id="ang-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFF5D6" stop-opacity="0.68"/>
    <stop offset="60%" stop-color="#FFD699" stop-opacity="0.16"/>
    <stop offset="100%" stop-color="#FFD699" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="ang-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FF9E66" stop-opacity="0"/>
    <stop offset="100%" stop-color="#FF9466" stop-opacity="0.46"/>
  </linearGradient>
  <radialGradient id="ang-eye-glow" cx="50%" cy="50%" r="55%">
    <stop offset="0%" stop-color="#FFF9D6"/>
    <stop offset="62%" stop-color="#FFD25A"/>
    <stop offset="100%" stop-color="#FF7B24"/>
  </radialGradient>
  <linearGradient id="ang-brow" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#4A0A0C"/>
    <stop offset="100%" stop-color="#220305"/>
  </linearGradient>
  <linearGradient id="ang-teeth" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="72%" stop-color="#FFF0E6"/>
    <stop offset="100%" stop-color="#E5C8BE"/>
  </linearGradient>
  <radialGradient id="ang-steam" cx="45%" cy="40%" r="60%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.95"/>
    <stop offset="65%" stop-color="#FFE3D6" stop-opacity="0.72"/>
    <stop offset="100%" stop-color="#FFB8A8" stop-opacity="0"/>
  </radialGradient>
  <clipPath id="ang-snarl-clip">
    <path d="M 38 94 C 46 82, 82 82, 90 94 C 91.5 96.5, 89.5 101, 85 100.5 C 74 98, 54 98, 43 100.5 C 38.5 101, 36.5 96.5, 38 94 Z"/>
  </clipPath>
  <filter id="ang-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.8" flood-color="#4A0308" flood-opacity="0.42"/>
  </filter>
</defs>
<style>
  .ang-body { transform-box: fill-box; transform-origin: center; animation: ang-simmer 2.2s ease-in-out infinite; }
  .ang-vein { transform-box: fill-box; transform-origin: center; animation: ang-pulse 1.1s ease-in-out infinite; }
  .ang-steam-l { transform-box: fill-box; transform-origin: center; animation: ang-puff-l 2.2s ease-out infinite; }
  .ang-steam-r { transform-box: fill-box; transform-origin: center; animation: ang-puff-r 2.2s ease-out 1.1s infinite; }
  .ang-eyes { transform-box: fill-box; transform-origin: center; animation: ang-glare 1.8s ease-in-out infinite; }
  @keyframes ang-simmer {
    0%, 55%, 100% { transform: translate(0px, 0px); }
    62% { transform: translate(-1.2px, 0.5px); }
    68% { transform: translate(1.2px, -0.5px); }
    74% { transform: translate(-1px, -0.4px); }
    80% { transform: translate(1px, 0.5px); }
    86% { transform: translate(0px, 0px); }
  }
  @keyframes ang-pulse {
    0%, 100% { transform: scale(0.86); opacity: 0.78; }
    50% { transform: scale(1.18); opacity: 1; }
  }
  @keyframes ang-puff-l {
    0% { transform: translate(4px, 8px) scale(0.45); opacity: 0; }
    28% { transform: translate(-2px, -1px) scale(0.95); opacity: 0.88; }
    100% { transform: translate(-10px, -16px) scale(1.28); opacity: 0; }
  }
  @keyframes ang-puff-r {
    0% { transform: translate(-4px, 8px) scale(0.45); opacity: 0; }
    28% { transform: translate(2px, -1px) scale(0.95); opacity: 0.88; }
    100% { transform: translate(10px, -16px) scale(1.28); opacity: 0; }
  }
  @keyframes ang-glare {
    0%, 100% { opacity: 0.92; transform: scale(1); }
    50% { opacity: 1; transform: scale(1.03); }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#ang-shadow)"/>
<g class="ang-steam-l">
  <circle cx="15" cy="37" r="6.8" fill="url(#ang-steam)"/>
  <circle cx="11" cy="28" r="5.2" fill="url(#ang-steam)"/>
  <circle cx="18" cy="21" r="4" fill="url(#ang-steam)"/>
</g>
<g class="ang-steam-r">
  <circle cx="114" cy="31" r="6" fill="url(#ang-steam)"/>
  <circle cx="117" cy="21" r="4.6" fill="url(#ang-steam)"/>
  <circle cx="110" cy="15" r="3.4" fill="url(#ang-steam)"/>
</g>
<g class="ang-body">
  <circle cx="64" cy="67" r="49" fill="url(#ang-bg)"/>
  <circle cx="64" cy="67" r="49" fill="url(#ang-inner)"/>
  <path d="M 29 90 A 42 42 0 0 0 99 90 A 45 41 0 0 1 29 90 Z" fill="url(#ang-rim)"/>
  <ellipse cx="64" cy="35" rx="30" ry="13.5" fill="url(#ang-gloss)"/>
  <g class="ang-vein" stroke="#FFF2A6" stroke-width="3.2" stroke-linecap="round" stroke-linejoin="round" fill="none" filter="url(#ang-drop)">
    <path d="M 85 28 Q 89 33 84 36"/>
    <path d="M 97 30 Q 92 34 96 38"/>
    <path d="M 82 40 Q 88 38 90 43"/>
    <path d="M 94 43 Q 93 38 98 40"/>
  </g>
  <g class="ang-eyes" filter="url(#ang-drop)">
    <path d="M 34 59 C 39 58, 52 60, 56 64 C 54.5 72.5, 42.5 73.5, 36.5 67.5 C 34 65, 33.5 61.5, 34 59 Z" fill="url(#ang-eye-glow)" stroke="#3D0508" stroke-width="2"/>
    <circle cx="47.5" cy="65" r="4.5" fill="#2A0306"/>
    <circle cx="45.8" cy="63.3" r="1.6" fill="#FFFFFF"/>
    <path d="M 94 59 C 89 58, 76 60, 72 64 C 73.5 72.5, 85.5 73.5, 91.5 67.5 C 94 65, 94.5 61.5, 94 59 Z" fill="url(#ang-eye-glow)" stroke="#3D0508" stroke-width="2"/>
    <circle cx="80.5" cy="65" r="4.5" fill="#2A0306"/>
    <circle cx="78.8" cy="63.3" r="1.6" fill="#FFFFFF"/>
  </g>
  <g filter="url(#ang-drop)">
    <path d="M 29 48 L 58 60" fill="none" stroke="url(#ang-brow)" stroke-width="7.4" stroke-linecap="round"/>
    <path d="M 99 48 L 70 60" fill="none" stroke="url(#ang-brow)" stroke-width="7.4" stroke-linecap="round"/>
    <path d="M 59 56 Q 64 59 69 56" fill="none" stroke="#6E0B10" stroke-width="2.2" stroke-linecap="round" opacity="0.75"/>
  </g>
  <g filter="url(#ang-drop)">
    <path d="M 38 94 C 46 82, 82 82, 90 94 C 91.5 96.5, 89.5 101, 85 100.5 C 74 98, 54 98, 43 100.5 C 38.5 101, 36.5 96.5, 38 94 Z" fill="#42070D"/>
    <g clip-path="url(#ang-snarl-clip)">
      <path d="M 39 94 C 47 84, 81 84, 89 94 L 88 100 C 74 97.5, 54 97.5, 40 100 Z" fill="url(#ang-teeth)"/>
      <line x1="51" y1="85" x2="51" y2="100" stroke="#A65E58" stroke-width="1.5" opacity="0.65"/>
      <line x1="64" y1="83" x2="64" y2="99" stroke="#A65E58" stroke-width="1.6" opacity="0.7"/>
      <line x1="77" y1="85" x2="77" y2="100" stroke="#A65E58" stroke-width="1.5" opacity="0.65"/>
      <path d="M 39 93 Q 64 89 89 93" fill="none" stroke="#A65E58" stroke-width="1.4" opacity="0.55"/>
    </g>
    <path d="M 38 94 C 46 82, 82 82, 90 94 C 91.5 96.5, 89.5 101, 85 100.5 C 74 98, 54 98, 43 100.5 C 38.5 101, 36.5 96.5, 38 94 Z" fill="none" stroke="#3B0408" stroke-width="2.4" stroke-linejoin="round"/>
  </g>
</g>
</svg>)SVG";
    }
    if (emotion == "Sadness") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="sad-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#283C5C" stop-opacity="0.34"/>
    <stop offset="70%" stop-color="#283C5C" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#283C5C" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="sad-bg" cx="42%" cy="28%" r="74%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#F7E4B5"/>
    <stop offset="34%" stop-color="#D9C396"/>
    <stop offset="70%" stop-color="#7B96BA"/>
    <stop offset="93%" stop-color="#455D80"/>
    <stop offset="100%" stop-color="#7292BA"/>
  </radialGradient>
  <radialGradient id="sad-inner" cx="50%" cy="46%" r="54%">
    <stop offset="75%" stop-color="#22344F" stop-opacity="0"/>
    <stop offset="94%" stop-color="#1E304A" stop-opacity="0.26"/>
    <stop offset="100%" stop-color="#132136" stop-opacity="0.45"/>
  </radialGradient>
  <linearGradient id="sad-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.72"/>
    <stop offset="58%" stop-color="#E6F2FF" stop-opacity="0.18"/>
    <stop offset="100%" stop-color="#E6F2FF" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="sad-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#B8D8FF" stop-opacity="0"/>
    <stop offset="100%" stop-color="#B5D8FF" stop-opacity="0.46"/>
  </linearGradient>
  <radialGradient id="sad-iris" cx="38%" cy="30%" r="68%">
    <stop offset="0%" stop-color="#3E4C6E"/>
    <stop offset="52%" stop-color="#1F283F"/>
    <stop offset="100%" stop-color="#0E1321"/>
  </radialGradient>
  <linearGradient id="sad-pool" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#B8EEFF" stop-opacity="0.92"/>
    <stop offset="100%" stop-color="#4BAEFF" stop-opacity="0.88"/>
  </linearGradient>
  <linearGradient id="sad-tear" x1="25%" y1="0%" x2="75%" y2="100%">
    <stop offset="0%" stop-color="#EBF9FF"/>
    <stop offset="45%" stop-color="#6BCAFF"/>
    <stop offset="100%" stop-color="#227AD4"/>
  </linearGradient>
  <linearGradient id="sad-brow" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#4D413D"/>
    <stop offset="100%" stop-color="#292633"/>
  </linearGradient>
  <filter id="sad-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.7" flood-color="#1E2C42" flood-opacity="0.34"/>
  </filter>
</defs>
<style>
  .sad-body { transform-box: fill-box; transform-origin: center; animation: sad-sigh 3.4s ease-in-out infinite; }
  .sad-glint { transform-box: fill-box; transform-origin: center; animation: sad-shimmer 2.2s ease-in-out infinite; }
  .sad-mouth { transform-box: fill-box; transform-origin: center; animation: sad-quiver 2.6s ease-in-out infinite; }
  .sad-tear-l { transform-box: fill-box; transform-origin: center; animation: sad-fall 2.6s ease-in infinite; }
  .sad-tear-r { transform-box: fill-box; transform-origin: center; animation: sad-fall 2.6s ease-in 1.3s infinite; }
  @keyframes sad-sigh {
    0%, 100% { transform: translateY(0px); }
    50% { transform: translateY(2.2px); }
  }
  @keyframes sad-shimmer {
    0%, 100% { transform: scale(0.92); opacity: 0.78; }
    50% { transform: scale(1.1); opacity: 1; }
  }
  @keyframes sad-quiver {
    0%, 60%, 100% { transform: translateY(0px) scaleX(1); }
    70% { transform: translateY(0.8px) scaleX(0.97); }
    80% { transform: translateY(-0.4px) scaleX(1.02); }
    90% { transform: translateY(0.6px) scaleX(0.98); }
  }
  @keyframes sad-fall {
    0% { transform: translateY(-4px) scale(0.5); opacity: 0; }
    18% { transform: translateY(2px) scale(1); opacity: 0.96; }
    78% { transform: translateY(28px) scale(0.94); opacity: 0.9; }
    100% { transform: translateY(38px) scale(0.75); opacity: 0; }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#sad-shadow)"/>
<g class="sad-body">
  <circle cx="64" cy="65" r="50" fill="url(#sad-bg)"/>
  <circle cx="64" cy="65" r="50" fill="url(#sad-inner)"/>
  <path d="M 28 88 A 43 43 0 0 0 100 88 A 46 42 0 0 1 28 88 Z" fill="url(#sad-rim)"/>
  <ellipse cx="64" cy="33" rx="31" ry="14.5" fill="url(#sad-gloss)"/>
  <ellipse cx="44" cy="26" rx="10" ry="4" transform="rotate(-20 44 26)" fill="#FFFFFF" opacity="0.48"/>
  <g filter="url(#sad-drop)">
    <path d="M 31 51 C 38 49.5, 48 45.5, 53 39.5" fill="none" stroke="url(#sad-brow)" stroke-width="5" stroke-linecap="round"/>
    <path d="M 97 51 C 90 49.5, 80 45.5, 75 39.5" fill="none" stroke="url(#sad-brow)" stroke-width="5" stroke-linecap="round"/>
  </g>
  <g filter="url(#sad-drop)">
    <ellipse cx="45" cy="64" rx="10.2" ry="11.6" transform="rotate(8 45 64)" fill="url(#sad-iris)"/>
    <path d="M 36.5 68.5 C 40 75, 50.5 75.5, 53.5 69.5 C 49.5 72.5, 40.5 72, 36.5 68.5 Z" fill="url(#sad-pool)"/>
    <g class="sad-glint">
      <circle cx="41.5" cy="59.5" r="3.6" fill="#FFFFFF"/>
      <circle cx="48.5" cy="66.5" r="1.8" fill="#D4F2FF" opacity="0.92"/>
    </g>
    <ellipse cx="83" cy="64" rx="10.2" ry="11.6" transform="rotate(-8 83 64)" fill="url(#sad-iris)"/>
    <path d="M 74.5 69.5 C 77.5 75.5, 88 75, 91.5 68.5 C 87.5 72, 78.5 72.5, 74.5 69.5 Z" fill="url(#sad-pool)"/>
    <g class="sad-glint">
      <circle cx="79.5" cy="59.5" r="3.6" fill="#FFFFFF"/>
      <circle cx="86.5" cy="66.5" r="1.8" fill="#D4F2FF" opacity="0.92"/>
    </g>
  </g>
  <g class="sad-mouth" filter="url(#sad-drop)">
    <path d="M 48 94 C 55 85.5, 73 85.5, 80 94" fill="none" stroke="#2D3448" stroke-width="5.2" stroke-linecap="round"/>
    <path d="M 56 97.5 Q 64 95 72 97.5" fill="none" stroke="#3A4A66" stroke-width="2" stroke-linecap="round" opacity="0.38"/>
  </g>
  <g class="sad-tear-l" filter="url(#sad-drop)">
    <path d="M 36 74 C 36 74, 42.5 83.5, 42.5 88 C 42.5 91.6, 39.6 94.5, 36 94.5 C 32.4 94.5, 29.5 91.6, 29.5 88 C 29.5 83.5, 36 74, 36 74 Z" fill="url(#sad-tear)"/>
    <ellipse cx="33.8" cy="86.5" rx="1.6" ry="3.2" transform="rotate(-14 33.8 86.5)" fill="#FFFFFF" opacity="0.82"/>
  </g>
  <g class="sad-tear-r" filter="url(#sad-drop)">
    <path d="M 92 74 C 92 74, 98.5 83.5, 98.5 88 C 98.5 91.6, 95.6 94.5, 92 94.5 C 88.4 94.5, 85.5 91.6, 85.5 88 C 85.5 83.5, 92 74, 92 74 Z" fill="url(#sad-tear)"/>
    <ellipse cx="89.8" cy="86.5" rx="1.6" ry="3.2" transform="rotate(-14 89.8 86.5)" fill="#FFFFFF" opacity="0.82"/>
  </g>
</g>
</svg>)SVG";
    }
    if (emotion == "Fear") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="fea-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#27466E" stop-opacity="0.34"/>
    <stop offset="70%" stop-color="#27466E" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#27466E" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="fea-bg" cx="44%" cy="54%" r="68%" fx="40%" fy="58%">
    <stop offset="0%" stop-color="#FFF5C4"/>
    <stop offset="46%" stop-color="#F6CE72"/>
    <stop offset="82%" stop-color="#D69A3C"/>
    <stop offset="100%" stop-color="#B87A24"/>
  </radialGradient>
  <linearGradient id="fea-ice" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#3A96E8" stop-opacity="0.96"/>
    <stop offset="32%" stop-color="#6DC0FA" stop-opacity="0.88"/>
    <stop offset="58%" stop-color="#A8DCFF" stop-opacity="0.46"/>
    <stop offset="76%" stop-color="#D4EFFF" stop-opacity="0"/>
  </linearGradient>
  <radialGradient id="fea-inner" cx="50%" cy="46%" r="54%">
    <stop offset="75%" stop-color="#1E416B" stop-opacity="0"/>
    <stop offset="94%" stop-color="#1B3A63" stop-opacity="0.25"/>
    <stop offset="100%" stop-color="#112745" stop-opacity="0.44"/>
  </radialGradient>
  <linearGradient id="fea-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.78"/>
    <stop offset="60%" stop-color="#E3F5FF" stop-opacity="0.20"/>
    <stop offset="100%" stop-color="#E3F5FF" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="fea-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFF0B8" stop-opacity="0"/>
    <stop offset="100%" stop-color="#FFEBA8" stop-opacity="0.46"/>
  </linearGradient>
  <radialGradient id="fea-sclera" cx="42%" cy="32%" r="65%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="80%" stop-color="#EEF5FC"/>
    <stop offset="100%" stop-color="#CFDCEB"/>
  </radialGradient>
  <linearGradient id="fea-mouth" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#22193B"/>
    <stop offset="65%" stop-color="#432859"/>
    <stop offset="100%" stop-color="#2B1638"/>
  </linearGradient>
  <linearGradient id="fea-sweat" x1="20%" y1="0%" x2="80%" y2="100%">
    <stop offset="0%" stop-color="#F2FCFF"/>
    <stop offset="48%" stop-color="#60C8FF"/>
    <stop offset="100%" stop-color="#1878D1"/>
  </linearGradient>
  <clipPath id="fea-orb-clip">
    <circle cx="64" cy="66" r="50"/>
  </clipPath>
  <clipPath id="fea-mouth-clip">
    <path d="M 42 92 C 47 84, 54 85, 64 86.5 C 74 85, 81 84, 86 92 C 88.5 97, 83 102.5, 76 100.5 C 70 98.5, 58 98.5, 52 100.5 C 45 102.5, 39.5 97, 42 92 Z"/>
  </clipPath>
  <filter id="fea-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.7" flood-color="#173052" flood-opacity="0.34"/>
  </filter>
</defs>
<style>
  .fea-body { transform-box: fill-box; transform-origin: center; animation: fea-shiver 2.4s ease-in-out infinite; }
  .fea-pupil { transform-box: fill-box; transform-origin: center; animation: fea-jitter 1.6s ease-in-out infinite; }
  .fea-sweat { transform-box: fill-box; transform-origin: center; animation: fea-drop-anim 2.5s ease-in infinite; }
  @keyframes fea-shiver {
    0%, 48%, 100% { transform: translate(0px, 0px); }
    54% { transform: translate(-1.4px, 0.3px); }
    60% { transform: translate(1.4px, -0.3px); }
    66% { transform: translate(-1.2px, -0.2px); }
    72% { transform: translate(1.2px, 0.3px); }
    78% { transform: translate(-0.8px, 0px); }
    84% { transform: translate(0px, 0px); }
  }
  @keyframes fea-jitter {
    0%, 100% { transform: translate(0px, 0px) scale(1); }
    35% { transform: translate(-0.7px, -0.4px) scale(0.95); }
    70% { transform: translate(0.7px, 0.4px) scale(1.04); }
  }
  @keyframes fea-drop-anim {
    0% { transform: translateY(-6px) scale(0.55); opacity: 0; }
    22% { transform: translateY(0px) scale(1); opacity: 0.98; }
    80% { transform: translateY(14px) scale(0.96); opacity: 0.92; }
    100% { transform: translateY(22px) scale(0.78); opacity: 0; }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#fea-shadow)"/>
<g class="fea-body">
  <circle cx="64" cy="66" r="50" fill="url(#fea-bg)"/>
  <g clip-path="url(#fea-orb-clip)">
    <rect x="12" y="14" width="104" height="82" fill="url(#fea-ice)"/>
  </g>
  <circle cx="64" cy="66" r="50" fill="url(#fea-inner)"/>
  <path d="M 28 89 A 43 43 0 0 0 100 89 A 46 42 0 0 1 28 89 Z" fill="url(#fea-rim)"/>
  <ellipse cx="64" cy="34" rx="31" ry="14.5" fill="url(#fea-gloss)"/>
  <ellipse cx="44" cy="27" rx="10" ry="4" transform="rotate(-20 44 27)" fill="#FFFFFF" opacity="0.54"/>
  <g filter="url(#fea-drop)">
    <path d="M 31 45 C 39 44, 48 40, 54 34" fill="none" stroke="#1F3654" stroke-width="5" stroke-linecap="round"/>
    <path d="M 97 45 C 89 44, 80 40, 74 34" fill="none" stroke="#1F3654" stroke-width="5" stroke-linecap="round"/>
  </g>
  <g filter="url(#fea-drop)">
    <ellipse cx="46" cy="61" rx="11.5" ry="13.8" fill="url(#fea-sclera)" stroke="#29486E" stroke-width="1.8"/>
    <g class="fea-pupil">
      <circle cx="46.5" cy="61.5" r="4.6" fill="#141C30"/>
      <circle cx="44.8" cy="59.6" r="1.7" fill="#FFFFFF"/>
    </g>
    <ellipse cx="82" cy="61" rx="11.5" ry="13.8" fill="url(#fea-sclera)" stroke="#29486E" stroke-width="1.8"/>
    <g class="fea-pupil">
      <circle cx="81.5" cy="61.5" r="4.6" fill="#141C30"/>
      <circle cx="79.8" cy="59.6" r="1.7" fill="#FFFFFF"/>
    </g>
  </g>
  <g filter="url(#fea-drop)">
    <path d="M 42 92 C 47 84, 54 85, 64 86.5 C 74 85, 81 84, 86 92 C 88.5 97, 83 102.5, 76 100.5 C 70 98.5, 58 98.5, 52 100.5 C 45 102.5, 39.5 97, 42 92 Z" fill="url(#fea-mouth)"/>
    <g clip-path="url(#fea-mouth-clip)">
      <path d="M 43 85 C 52 88, 76 88, 85 85 L 85 90.5 C 74 92, 54 92, 43 90.5 Z" fill="#EDF3FA" opacity="0.92"/>
    </g>
    <path d="M 42 92 C 47 84, 54 85, 64 86.5 C 74 85, 81 84, 86 92 C 88.5 97, 83 102.5, 76 100.5 C 70 98.5, 58 98.5, 52 100.5 C 45 102.5, 39.5 97, 42 92 Z" fill="none" stroke="#1E2440" stroke-width="2.1"/>
  </g>
  <g class="fea-sweat" filter="url(#fea-drop)">
    <path d="M 105 29 C 105 29, 113 41, 113 46.5 C 113 51, 109.4 54.5, 105 54.5 C 100.6 54.5, 97 51, 97 46.5 C 97 41, 105 29, 105 29 Z" fill="url(#fea-sweat)"/>
    <ellipse cx="102.3" cy="44.8" rx="1.9" ry="4" transform="rotate(-14 102.3 44.8)" fill="#FFFFFF" opacity="0.86"/>
  </g>
</g>
</svg>)SVG";
    }
    if (emotion == "Disgust") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="dis-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#0B4F24" stop-opacity="0.34"/>
    <stop offset="70%" stop-color="#0B4F24" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#0B4F24" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="dis-bg" cx="42%" cy="28%" r="74%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#ECFF8C"/>
    <stop offset="32%" stop-color="#9BE838"/>
    <stop offset="70%" stop-color="#2FC457"/>
    <stop offset="93%" stop-color="#0C783C"/>
    <stop offset="100%" stop-color="#42E37D"/>
  </radialGradient>
  <radialGradient id="dis-inner" cx="50%" cy="46%" r="54%">
    <stop offset="75%" stop-color="#074D24" stop-opacity="0"/>
    <stop offset="94%" stop-color="#064520" stop-opacity="0.26"/>
    <stop offset="100%" stop-color="#042E15" stop-opacity="0.46"/>
  </radialGradient>
  <linearGradient id="dis-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.72"/>
    <stop offset="58%" stop-color="#E5FFCC" stop-opacity="0.20"/>
    <stop offset="100%" stop-color="#E5FFCC" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="dis-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#C8FF8A" stop-opacity="0"/>
    <stop offset="100%" stop-color="#BAFF82" stop-opacity="0.48"/>
  </linearGradient>
  <radialGradient id="dis-cheek" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#D4FF4D" stop-opacity="0.62"/>
    <stop offset="100%" stop-color="#70D63A" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="dis-bubble" cx="35%" cy="32%" r="65%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.92"/>
    <stop offset="45%" stop-color="#B4FF7A" stop-opacity="0.75"/>
    <stop offset="100%" stop-color="#23B552" stop-opacity="0.55"/>
  </radialGradient>
  <linearGradient id="dis-ink" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#1E4D24"/>
    <stop offset="100%" stop-color="#0D2612"/>
  </linearGradient>
  <filter id="dis-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.7" flood-color="#073819" flood-opacity="0.34"/>
  </filter>
</defs>
<style>
  .dis-body { transform-box: fill-box; transform-origin: center; animation: dis-rock 3.0s ease-in-out infinite; }
  .dis-mouth { transform-box: fill-box; transform-origin: center; animation: dis-queasy 2.2s ease-in-out infinite; }
  .dis-bub-a { transform-box: fill-box; transform-origin: center; animation: dis-float 2.6s ease-out infinite; }
  .dis-bub-b { transform-box: fill-box; transform-origin: center; animation: dis-float 2.6s ease-out 0.9s infinite; }
  .dis-bub-c { transform-box: fill-box; transform-origin: center; animation: dis-float 2.6s ease-out 1.7s infinite; }
  @keyframes dis-rock {
    0%, 100% { transform: rotate(-1.6deg) translateY(0px); }
    50% { transform: rotate(1.6deg) translateY(-1.5px); }
  }
  @keyframes dis-queasy {
    0%, 100% { transform: scale(1, 1); }
    50% { transform: scale(1.04, 0.93); }
  }
  @keyframes dis-float {
    0% { transform: translateY(8px) scale(0.5); opacity: 0; }
    30% { transform: translateY(-2px) scale(1); opacity: 0.9; }
    100% { transform: translateY(-16px) scale(1.18); opacity: 0; }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#dis-shadow)"/>
<g class="dis-bub-a">
  <circle cx="109" cy="30" r="7" fill="url(#dis-bubble)" stroke="#E5FFBA" stroke-width="1"/>
  <circle cx="107" cy="27.8" r="2" fill="#FFFFFF" opacity="0.88"/>
</g>
<g class="dis-bub-b">
  <circle cx="19" cy="34" r="5.5" fill="url(#dis-bubble)" stroke="#E5FFBA" stroke-width="1"/>
  <circle cx="17.5" cy="32.2" r="1.5" fill="#FFFFFF" opacity="0.88"/>
</g>
<g class="dis-bub-c">
  <circle cx="116" cy="48" r="4.5" fill="url(#dis-bubble)" stroke="#E5FFBA" stroke-width="0.9"/>
  <circle cx="114.8" cy="46.6" r="1.2" fill="#FFFFFF" opacity="0.88"/>
</g>
<g class="dis-bub-b" fill="none" stroke="#B8FF78" stroke-width="2.6" stroke-linecap="round" opacity="0.72">
  <path d="M 12 52 Q 8 46 13 40"/>
  <path d="M 101 16 Q 105 11 101 7"/>
</g>
<g class="dis-body">
  <circle cx="64" cy="66" r="50" fill="url(#dis-bg)"/>
  <circle cx="64" cy="66" r="50" fill="url(#dis-inner)"/>
  <path d="M 28 89 A 43 43 0 0 0 100 89 A 46 42 0 0 1 28 89 Z" fill="url(#dis-rim)"/>
  <ellipse cx="64" cy="34" rx="31" ry="14.5" fill="url(#dis-gloss)"/>
  <ellipse cx="44" cy="27" rx="10" ry="4" transform="rotate(-20 44 27)" fill="#FFFFFF" opacity="0.48"/>
  <ellipse cx="32" cy="79" rx="12" ry="9" fill="url(#dis-cheek)"/>
  <ellipse cx="96" cy="77" rx="11" ry="8.5" fill="url(#dis-cheek)"/>
  <g filter="url(#dis-drop)" fill="none" stroke="url(#dis-ink)" stroke-linecap="round" stroke-linejoin="round">
    <path d="M 32 45 C 40 46, 48 49, 55 53" stroke-width="5.2"/>
    <path d="M 73 50 C 80 44, 88 43, 96 47" stroke-width="5.2"/>
    <path d="M 34 57 L 53 63 L 35 69" stroke-width="5.8"/>
    <path d="M 93 56 C 85 57.5, 76 60.5, 74 63.5 C 77.5 66, 86 67, 94 65.5" stroke-width="5.6"/>
    <path d="M 60 64 Q 64 61 68 64" stroke-width="2.6" opacity="0.62"/>
  </g>
  <g class="dis-mouth" filter="url(#dis-drop)" fill="none" stroke="url(#dis-ink)" stroke-linecap="round" stroke-linejoin="round">
    <path d="M 39 91 C 46 82, 53 96, 61 88 C 68 81, 76 96, 84 87 C 87 84, 89.5 85.5, 91 88.5" stroke-width="5.5"/>
    <path d="M 35 81 C 31.5 86, 31.5 94, 36 99" stroke-width="3.6" opacity="0.72"/>
    <path d="M 93 79 C 96.5 84, 96.5 92, 92 97" stroke-width="3.6" opacity="0.72"/>
  </g>
</g>
</svg>)SVG";
    }
    if (emotion == "Contempt") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="con-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#5E4622" stop-opacity="0.34"/>
    <stop offset="70%" stop-color="#5E4622" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#5E4622" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="con-bg" cx="42%" cy="28%" r="74%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#FFF5BA"/>
    <stop offset="35%" stop-color="#F6C344"/>
    <stop offset="72%" stop-color="#CE8B1C"/>
    <stop offset="93%" stop-color="#87520E"/>
    <stop offset="100%" stop-color="#C2C8D8"/>
  </radialGradient>
  <linearGradient id="con-metal" x1="12%" y1="10%" x2="88%" y2="90%">
    <stop offset="0%" stop-color="#EBF3FF" stop-opacity="0.26"/>
    <stop offset="32%" stop-color="#9CB0CC" stop-opacity="0.06"/>
    <stop offset="52%" stop-color="#FFFFFF" stop-opacity="0.28"/>
    <stop offset="74%" stop-color="#6F82A0" stop-opacity="0.14"/>
    <stop offset="100%" stop-color="#D8E4F8" stop-opacity="0.26"/>
  </linearGradient>
  <radialGradient id="con-inner" cx="50%" cy="46%" r="54%">
    <stop offset="75%" stop-color="#453318" stop-opacity="0"/>
    <stop offset="94%" stop-color="#3B2B14" stop-opacity="0.26"/>
    <stop offset="100%" stop-color="#291D0D" stop-opacity="0.46"/>
  </radialGradient>
  <linearGradient id="con-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.74"/>
    <stop offset="58%" stop-color="#EBF2FC" stop-opacity="0.20"/>
    <stop offset="100%" stop-color="#EBF2FC" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="con-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#DCE4F2" stop-opacity="0"/>
    <stop offset="100%" stop-color="#D8E2F2" stop-opacity="0.52"/>
  </linearGradient>
  <radialGradient id="con-sclera" cx="45%" cy="35%" r="65%">
    <stop offset="0%" stop-color="#FFFFFF"/>
    <stop offset="80%" stop-color="#EDF1F7"/>
    <stop offset="100%" stop-color="#CED6E3"/>
  </radialGradient>
  <linearGradient id="con-lid" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#523718"/>
    <stop offset="100%" stop-color="#2B1C0B"/>
  </linearGradient>
  <clipPath id="con-orb-clip">
    <circle cx="64" cy="66" r="50"/>
  </clipPath>
  <clipPath id="con-eye-l">
    <path d="M 33 60 L 57 60 C 56.5 68.5, 50.5 72.5, 44.5 72.5 C 38.5 72.5, 33.5 68, 33 60 Z"/>
  </clipPath>
  <clipPath id="con-eye-r">
    <path d="M 71 58 L 95 58 C 94.5 67, 88.5 71.5, 82.5 71.5 C 76.5 71.5, 71.5 67, 71 58 Z"/>
  </clipPath>
  <filter id="con-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.7" flood-color="#4A3210" flood-opacity="0.34"/>
  </filter>
</defs>
<style>
  .con-sheen { transform-box: fill-box; transform-origin: center; animation: con-gleam 3.6s ease-in-out infinite; }
  .con-brow-r { transform-box: fill-box; transform-origin: center; animation: con-arch 3.2s ease-in-out infinite; }
  .con-glance { transform-box: fill-box; transform-origin: center; animation: con-side 3.2s ease-in-out infinite; }
  .con-smirk { transform-box: fill-box; transform-origin: center; animation: con-smirk-a 3.2s ease-in-out infinite; }
  @keyframes con-gleam {
    0%, 100% { opacity: 0.72; }
    50% { opacity: 1; }
  }
  @keyframes con-arch {
    0%, 100% { transform: translateY(0px) rotate(0deg); }
    45%, 60% { transform: translateY(-2.4px) rotate(-3.2deg); }
  }
  @keyframes con-side {
    0%, 100% { transform: translateX(0px); }
    45%, 60% { transform: translateX(2.6px); }
  }
  @keyframes con-smirk-a {
    0%, 100% { transform: rotate(0deg); }
    45%, 60% { transform: rotate(-1.8deg) translateY(-0.6px); }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#con-shadow)"/>
<circle cx="64" cy="66" r="50" fill="url(#con-bg)"/>
<g clip-path="url(#con-orb-clip)">
  <rect class="con-sheen" x="12" y="14" width="104" height="104" fill="url(#con-metal)"/>
</g>
<circle cx="64" cy="66" r="50" fill="url(#con-inner)"/>
<path d="M 28 89 A 43 43 0 0 0 100 89 A 46 42 0 0 1 28 89 Z" fill="url(#con-rim)"/>
<ellipse cx="64" cy="34" rx="31" ry="14.5" fill="url(#con-gloss)"/>
<ellipse cx="44" cy="27" rx="10" ry="4" transform="rotate(-20 44 27)" fill="#FFFFFF" opacity="0.54"/>
<g filter="url(#con-drop)">
  <path d="M 32 50 C 40 48.5, 49 49, 57 51" fill="none" stroke="url(#con-lid)" stroke-width="5" stroke-linecap="round"/>
  <path class="con-brow-r" d="M 70 46 C 79 36, 89 35, 98 42" fill="none" stroke="url(#con-lid)" stroke-width="5" stroke-linecap="round"/>
</g>
<g filter="url(#con-drop)">
  <path d="M 33 60 L 57 60 C 56.5 68.5, 50.5 72.5, 44.5 72.5 C 38.5 72.5, 33.5 68, 33 60 Z" fill="url(#con-sclera)"/>
  <g clip-path="url(#con-eye-l)">
    <g class="con-glance">
      <circle cx="48.5" cy="64.5" r="5.6" fill="#2A2126"/>
      <circle cx="49.5" cy="64.5" r="2.7" fill="#120E14"/>
      <circle cx="46.8" cy="62.2" r="1.8" fill="#FFFFFF"/>
    </g>
  </g>
  <path d="M 31.5 60 L 58.5 60" fill="none" stroke="url(#con-lid)" stroke-width="4.2" stroke-linecap="round"/>
  <path d="M 71 58 L 95 58 C 94.5 67, 88.5 71.5, 82.5 71.5 C 76.5 71.5, 71.5 67, 71 58 Z" fill="url(#con-sclera)"/>
  <g clip-path="url(#con-eye-r)">
    <g class="con-glance">
      <circle cx="86.5" cy="63" r="5.6" fill="#2A2126"/>
      <circle cx="87.5" cy="63" r="2.7" fill="#120E14"/>
      <circle cx="84.8" cy="60.7" r="1.8" fill="#FFFFFF"/>
    </g>
  </g>
  <path d="M 69.5 58 L 96.5 58" fill="none" stroke="url(#con-lid)" stroke-width="4.2" stroke-linecap="round"/>
</g>
<g class="con-smirk" filter="url(#con-drop)">
  <path d="M 46 91 C 61 93, 75 89.5, 86 80.5" fill="none" stroke="url(#con-lid)" stroke-width="5.2" stroke-linecap="round"/>
  <path d="M 84 77.5 C 87.5 79, 89 82, 88 85" fill="none" stroke="url(#con-lid)" stroke-width="2.6" stroke-linecap="round" opacity="0.65"/>
</g>
</svg>)SVG";
    }
    if (emotion == "Neutral") {
        return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
  <radialGradient id="neu-shadow" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#854B00" stop-opacity="0.32"/>
    <stop offset="70%" stop-color="#854B00" stop-opacity="0.10"/>
    <stop offset="100%" stop-color="#854B00" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="neu-bg" cx="42%" cy="28%" r="74%" fx="36%" fy="22%">
    <stop offset="0%" stop-color="#FFF8CC"/>
    <stop offset="36%" stop-color="#FFD45E"/>
    <stop offset="74%" stop-color="#F5A62E"/>
    <stop offset="94%" stop-color="#CA760E"/>
    <stop offset="100%" stop-color="#F8BF5C"/>
  </radialGradient>
  <radialGradient id="neu-inner" cx="50%" cy="46%" r="54%">
    <stop offset="76%" stop-color="#9E4A00" stop-opacity="0"/>
    <stop offset="94%" stop-color="#914200" stop-opacity="0.22"/>
    <stop offset="100%" stop-color="#6B2F00" stop-opacity="0.40"/>
  </radialGradient>
  <linearGradient id="neu-gloss" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFFFFF" stop-opacity="0.76"/>
    <stop offset="58%" stop-color="#FFFFFF" stop-opacity="0.20"/>
    <stop offset="100%" stop-color="#FFFFFF" stop-opacity="0"/>
  </linearGradient>
  <linearGradient id="neu-rim" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#FFF4C2" stop-opacity="0"/>
    <stop offset="100%" stop-color="#FFF0B0" stop-opacity="0.48"/>
  </linearGradient>
  <radialGradient id="neu-blush" cx="50%" cy="50%" r="50%">
    <stop offset="0%" stop-color="#FF8C66" stop-opacity="0.32"/>
    <stop offset="100%" stop-color="#FF9E66" stop-opacity="0"/>
  </radialGradient>
  <linearGradient id="neu-eye" x1="0%" y1="0%" x2="0%" y2="100%">
    <stop offset="0%" stop-color="#5C3812"/>
    <stop offset="100%" stop-color="#2B1706"/>
  </linearGradient>
  <filter id="neu-drop" x="-20%" y="-20%" width="140%" height="140%">
    <feDropShadow dx="0" dy="2" stdDeviation="1.6" flood-color="#7A3C00" flood-opacity="0.30"/>
  </filter>
</defs>
<style>
  .neu-body { transform-box: fill-box; transform-origin: center; animation: neu-breathe 4.0s ease-in-out infinite; }
  .neu-eye { transform-box: fill-box; transform-origin: center; animation: neu-blink 4.6s ease-in-out infinite; }
  @keyframes neu-breathe {
    0%, 100% { transform: translateY(0px); }
    50% { transform: translateY(-1.6px); }
  }
  @keyframes neu-blink {
    0%, 84%, 100% { transform: scaleY(1); }
    90% { transform: scaleY(0.08); }
    96% { transform: scaleY(1); }
  }
</style>
<ellipse cx="64" cy="120" rx="34" ry="5.5" fill="url(#neu-shadow)"/>
<g class="neu-body">
  <circle cx="64" cy="66" r="50" fill="url(#neu-bg)"/>
  <circle cx="64" cy="66" r="50" fill="url(#neu-inner)"/>
  <path d="M 28 89 A 43 43 0 0 0 100 89 A 46 42 0 0 1 28 89 Z" fill="url(#neu-rim)"/>
  <ellipse cx="64" cy="34" rx="31" ry="14.5" fill="url(#neu-gloss)"/>
  <ellipse cx="44" cy="27" rx="10" ry="4" transform="rotate(-20 44 27)" fill="#FFFFFF" opacity="0.52"/>
  <ellipse cx="32" cy="76" rx="10" ry="6.5" fill="url(#neu-blush)"/>
  <ellipse cx="96" cy="76" rx="10" ry="6.5" fill="url(#neu-blush)"/>
  <g filter="url(#neu-drop)">
    <path d="M 36 45 C 41 42.5, 49 42.5, 54 45" fill="none" stroke="url(#neu-eye)" stroke-width="4.2" stroke-linecap="round" opacity="0.82"/>
    <path d="M 74 45 C 79 42.5, 87 42.5, 92 45" fill="none" stroke="url(#neu-eye)" stroke-width="4.2" stroke-linecap="round" opacity="0.82"/>
    <g class="neu-eye">
      <ellipse cx="46" cy="61" rx="6.6" ry="9" fill="url(#neu-eye)"/>
      <circle cx="43.8" cy="57.5" r="2.5" fill="#FFFFFF"/>
      <circle cx="48.2" cy="64" r="1.2" fill="#FFF3D6" opacity="0.82"/>
    </g>
    <g class="neu-eye">
      <ellipse cx="82" cy="61" rx="6.6" ry="9" fill="url(#neu-eye)"/>
      <circle cx="79.8" cy="57.5" r="2.5" fill="#FFFFFF"/>
      <circle cx="84.2" cy="64" r="1.2" fill="#FFF3D6" opacity="0.82"/>
    </g>
    <path d="M 48 89 Q 64 92.2 80 89" fill="none" stroke="url(#neu-eye)" stroke-width="5.2" stroke-linecap="round"/>
  </g>
</g>
</svg>)SVG";
    }
    // Transparent empty SVG when hidden
    return R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128"></svg>)SVG";
}

} // namespace ofe
