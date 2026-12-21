# obs-face-emotion

Portable, headless Linux `amd64` C++20 application that captures your webcam via V4L2, runs **RetinaFace_mobile320** face detection + **EmotiEffLib** emotion recognition (`enet_b0_8_best_vgaf` default / `mbf_va_mtl` optional) on **Vulkan GPU** (via static **ncnn**, with automatic CPU fallback), and renders animated vector emotion emojis in **OBS Studio** whenever a configured probability threshold is crossed.

## Download & Run (Any Linux `amd64`, glibc >= 2.35)

Grab the latest portable bundle from **[GitHub Releases](https://github.com/w0rxbend/obs-face-emotion/releases/latest)** — it includes the stripped binary, bundled `libturbojpeg`/`libgomp`, and all models ready to run with zero installation:

```bash
curl -fLO https://github.com/w0rxbend/obs-face-emotion/releases/latest/download/obs-face-emotion-linux-amd64.tar.gz
tar -xzf obs-face-emotion-linux-amd64.tar.gz
cd obs-face-emotion-linux-amd64

# 1. List available cameras
./obs-face-emotion --list-devices

# 2. Interactive camera picker (prompts to choose a camera)
./obs-face-emotion --threshold 0.65

# 3. Headless start with a defined camera (+ neutral face calibration for high-mounted webcams)
./obs-face-emotion --device 0 --threshold 0.65 --calibrate --quiet
./obs-face-emotion --device /dev/video1 --threshold 0.65 --calibrate --emotions Happiness,Surprise,Anger --hold-ms 1500
```

## OBS Studio Setup (15 seconds)

`obs-face-emotion` embeds a lightweight local **HTTP + Server-Sent Events (SSE)** overlay server on `http://127.0.0.1:8787/` with crisp inline vector SVG emojis (works seamlessly across native OBS and **OBS Studio Flatpak**, with no plugins, no WebSocket passwords, and no Linux emoji-font issues):

1. Start `./obs-face-emotion`.
2. In **OBS Studio**, go to **Sources → `+` → Browser**.
3. Set **URL**:
   - `http://127.0.0.1:8787/` — fixed centered emoji badge (recommended size: `400×400`)
   - `http://127.0.0.1:8787/?label=1` — include emotion label & confidence `%`
   - `http://127.0.0.1:8787/?track=1&mirror=1` — float emoji beside your detected face (set size to match your canvas, e.g. `1280×720`)
   - `http://127.0.0.1:8787/?debug=1&label=1` — right-click source → *Interact* and press keys `1`–`8` to preview emojis (`0` to hide)
4. Make an expression above `--threshold` and the emoji pops up in OBS.

*(Alternative file-based mode: pass `--out-svg /tmp/emotion.svg` and point an OBS **Image Source** at that file.)*

## CLI Options

| Flag | Default | Description |
|---|---|---|
| `-l, --list-devices` | — | List available V4L2 video capture devices and exit |
| `-d, --device <idx\|/dev/...>` | interactive | Camera index (`0`) or path (`/dev/video1`) |
| `-m, --model <name>` | `enet_b0_8_best_vgaf` | `enet_b0_8_best_vgaf` (best accuracy) or `mbf_va_mtl` (fastest + Valence/Arousal) |
| `-t, --threshold <0..1>` | `0.65` | Confidence threshold to show emoji |
| `--hysteresis <0..1>` | `0.10` | Release threshold offset to prevent flicker |
| `--hold-ms <ms>` | `1500` | Minimum visible duration once triggered |
| `--smooth <0..0.95>` | `0.45` | EMA smoothing factor |
| `--emotions <csv>` | non-Neutral | Trigger subset (`Anger,Contempt,Disgust,Fear,Happiness,Neutral,Sadness,Surprise,all`) |
| `--include-neutral` | off | Also trigger on `Neutral` |
| `--calibrate` | off | Record resting neutral face at startup (`2.5s`) and subtract baseline logit bias (fixes high-camera Anger bias) |
| `--calibrate-ms <ms>` | `2500` | Duration of neutral calibration window (implies `--calibrate`) |
| `--neutral-bias <f>` | `2.5` | Neutral logit prior after calibration (higher = calmer at rest) |
| `--host` / `-p, --port` | `127.0.0.1` / `8787` | OBS Browser Source HTTP/SSE bind address (`POST /api/calibrate` recalibrates live) |
| `--out-svg <path>` | — | Optional atomic SVG file output for OBS Image Source |
| `--cpu` / `--threads <n>` | Vulkan GPU | Force CPU inference (Vulkan auto-falls back to CPU if unavailable) |
| `--image <file.jpg>` | — | Run once on a JPEG image for offline verification |
| `-q, --quiet` | off | Suppress terminal status line |

## Build From Source (Linux `amd64`)

```bash
# Ubuntu / Debian deps:
# sudo apt-get install build-essential cmake ninja-build pkg-config libturbojpeg0-dev

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Build portable tarball into dist/obs-face-emotion-linux-amd64.tar.gz
./scripts/package.sh
```

## Credits

- Face detection model: [RetinaFace](https://github.com/biubug6/Pytorch_Retinaface) via [airockchip/rknn_model_zoo](https://github.com/airockchip/rknn_model_zoo)
- Facial emotion recognition models: [EmotiEffLib](https://github.com/sb-ai-lab/EmotiEffLib) (`enet_b0_8_best_vgaf`, `mbf_va_mtl`)
- Emoji graphics: Native Unicode emojis (`😄 😠 😲 😢 😨 🤢 😒 😐`) by default, with optional [Twemoji](https://github.com/jdecked/twemoji) SVG fallback (`?style=svg`, CC-BY 4.0)
- Inference runtime: [Tencent/ncnn](https://github.com/Tencent/ncnn) (Vulkan + x86 SIMD)
