# Performance

What each feature costs, how to measure it yourself, and what to turn off first.

## What to turn off first

If the GPU is busy (for example with a game):

1. **`--remove-background`**: about 20 points of GPU load with Robust Video Matting. The built-in PP-HumanSeg model needs only a little less.
2. **Face detection**: the largest part of the default load, because it runs on every frame. `--face-model scrfd_2.5g_kps` lowers the defaults from 29% to 22% GPU, but is less accurate. Auto-framing and emotions both use face detection, so it is skipped only with `--no-auto-frame` **and** `--no-emotion`.
3. **`--no-emotion`** saves about 7 points of GPU load, **`--no-reactions`** about 3.
4. **`--fps 15`**: lowers the defaults from 29% to 20% GPU. Emotions and gestures already run at most 15 times per second, so it saves only about a third.

If the CPU is busy: turn off `--enhance` first (1080p pictures cost more to decode and scale), then background removal. Sharpening itself is cheap.

- An open `/video` or `/camera` costs about 5 points of CPU. A second one costs almost nothing extra. The models keep running when nobody watches.
- Without a GPU (`--cpu`), use only what you need. All features together reached 9 FPS in `/video` and used about 8 CPU cores.

## Results

Ryzen 7 5700X (8 cores, 16 threads), Radeon RX 580 (Mesa RADV), Arch Linux, 30 FPS input, one `/video` viewer, output 1280×720. Mean of 2 runs of 12 seconds.

- **CPU** is the share of **one** core: 100% is one full core of 16 threads.
- **GPU** is the time this program keeps the GPU busy. A faster card shows lower numbers.
- *base* is the camera picture as it is, with all models off. The rows below it add one feature to *base*.

| Scenario | Flags added | CPU | GPU | GPU ms per frame | Memory MiB | Video memory MiB |
|---|---|---|---|---|---|---|
| base, nobody watching | as base | 6% | 0% | 0.0 | 6 | 0 |
| **base** | `--no-auto-frame --no-emotion --no-reactions` | 11% | 0% | 0.0 | 11 | 0 |
| auto-framing | `--auto-frame` | 16% | 20% | 6.6 | 54 | 82 |
| emotions | `--emotion` | 17% | 26% | 8.6 | 64 | 90 |
| gesture reactions | `--reactions` | 12% | 6% | 2.1 | 48 | 42 |
| 1080p capture only | `--width 1920 --height 1080 --frame-size 1280x720` | 23% | 0% | 0.0 | 27 | 0 |
| sharper picture | `--enhance` | 25% | 3% | 0.8 | 81 | 17 |
| background, PP-HumanSeg | `--remove-background` | 15% | 18% | 6.1 | 49 | 34 |
| background | `--remove-background` | 19% | 22% | 7.2 | 59 | 83 |
| background, blurred | `--background blur` | 23% | 22% | 7.2 | 60 | 83 |
| **defaults** (framing, emotions, reactions) | none | 17% | 29% | 9.5 | 58 | 115 |
| defaults, nobody watching | none | 12% | 29% | 9.5 | 54 | 115 |
| defaults + sharper | `--enhance` | 32% | 31% | 10.3 | 91 | 147 |
| defaults + background | `--remove-background` | 26% | 48% | 15.9 | 91 | 195 |
| **everything** | `--enhance --remove-background` | 41% | 50% | 16.8 | 111 | 219 |
| everything, 2 viewers | `--enhance --remove-background` | 41% | 50% | 16.7 | 110 | 219 |
| everything without a GPU | `--enhance --remove-background --cpu` | 794% | 0% | 0.0 | 501 | 0 |

*Memory* does not include the models inside the program file. `/video` stayed at 30 FPS in every row except the last. "Background" uses Robust Video Matting unless the row says PP-HumanSeg.

Drawing reactions into the virtual camera (`--virtual-cam-reactions`) costs extra CPU only while one plays: 2.2 ms per 1280×720 frame for fireworks, 1.6 ms for the meteor shower, 0.7 ms or less for the others. The emotion face takes less than 0.1 ms.

## Measure it yourself

You need Python, `ffmpeg` and a build in `build/`. No camera is used: the script makes a short clip from `models/test.jpg` and plays it through the whole app with `--replay`.

```bash
./scripts/bench.py --out result.json                        # everything, twice: 10 to 25 minutes
./scripts/bench.py --out result.json --only base,emotion    # only some scenarios
./scripts/bench.py --out result.json --only defaults --extra "--fps 15"   # more flags for the app
./scripts/bench.py --out result.json --compare              # same faces, emotions and hands with and without --remove-background?
```

It prints a table with more columns than the one above, and writes all values to the JSON file.

- CPU and GPU time stay useful while other programs run, but CPU numbers rise on a busy machine. Treat differences below about 15% as noise.
- Frame rates and delays need a quiet machine. Runs with much other load are marked as noisy.
- GPU numbers need a driver that reports usage per program (tested with amdgpu only).
- Without the optional Robust Video Matting model, its scenarios are skipped.
- The clip shows one face and no clear hand gesture. With hands in view, a second hand model runs too, so real use costs more than *reactions* shows.
- The virtual camera output itself is not measured, only its drawing.
