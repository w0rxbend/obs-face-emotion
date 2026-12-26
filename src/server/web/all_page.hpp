#pragma once

#include <string_view>

namespace ofe {

// Preview of the camera with the emotion and reaction overlays on top (/all), for a normal browser tab.
inline constexpr std::string_view kAllPageHtml = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>obs-smartcam</title>
<style>
  html, body { margin: 0; height: 100%; overflow: hidden; background: #111; }
  main { position: absolute; inset: 0; margin: auto; aspect-ratio: 16 / 9; width: min(100vw, 177.78vh); }
  iframe { position: absolute; inset: 0; width: 100%; height: 100%; border: 0; pointer-events: none; }
</style>
</head>
<body>
<main>
  <iframe title="Camera" src="/camera?mirror=1"></iframe>
  <iframe title="Emotion" src="/emotion?track=1&amp;framed=1&amp;mirror=1"></iframe>
  <iframe title="Reactions" src="/reactions?framed=1&amp;mirror=1"></iframe>
</main>
</body>
</html>
)HTML";

} // namespace ofe
