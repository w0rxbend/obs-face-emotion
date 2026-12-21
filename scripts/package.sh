#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
DIST_DIR="${ROOT_DIR}/dist"
PKG_NAME="obs-face-emotion-linux-amd64"
STAGE_DIR="${DIST_DIR}/${PKG_NAME}"
ARCHIVE="${DIST_DIR}/${PKG_NAME}.tar.gz"

cd "${ROOT_DIR}"

VERSION_ARG=()
if [[ -n "${OFE_VERSION:-}" ]]; then
    VERSION_ARG=("-DOFE_VERSION=${OFE_VERSION}")
fi

cmake -S . -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE=Release "${VERSION_ARG[@]}"
cmake --build "${BUILD_DIR}" -j"$(nproc)"
ctest --test-dir "${BUILD_DIR}" --output-on-failure

rm -rf "${STAGE_DIR}" "${ARCHIVE}" "${ARCHIVE}.sha256"
mkdir -p "${STAGE_DIR}/lib" "${STAGE_DIR}/models"

cp "${BUILD_DIR}/obs-face-emotion" "${STAGE_DIR}/obs-face-emotion"
strip --strip-unneeded "${STAGE_DIR}/obs-face-emotion"
chmod +x "${STAGE_DIR}/obs-face-emotion"

# Bundle non-base runtime shared libraries resolved via $ORIGIN/lib RPATH.
for soname in libturbojpeg.so.0 libgomp.so.1; do
    lib_path="$(ldd "${BUILD_DIR}/obs-face-emotion" | awk -v lib="${soname}" '$1 == lib { print $3; exit }')"
    if [[ -n "${lib_path}" && -f "${lib_path}" ]]; then
        cp -L "${lib_path}" "${STAGE_DIR}/lib/${soname}"
        strip --strip-unneeded "${STAGE_DIR}/lib/${soname}" 2>/dev/null || true
    fi
done

# Pack face detector + best real-world emotion model (EfficientNet-B0 VGAF) + fast MobileFaceNet V/A model.
cp "${ROOT_DIR}/models/RetinaFace_mobile320.ncnn.param" "${STAGE_DIR}/models/"
cp "${ROOT_DIR}/models/RetinaFace_mobile320.ncnn.bin"   "${STAGE_DIR}/models/"
cp "${ROOT_DIR}/models/enet_b0_8_best_vgaf.ncnn.param"  "${STAGE_DIR}/models/"
cp "${ROOT_DIR}/models/enet_b0_8_best_vgaf.ncnn.bin"    "${STAGE_DIR}/models/"
if [[ -f "${ROOT_DIR}/models/mbf_va_mtl.ncnn.param" && -f "${ROOT_DIR}/models/mbf_va_mtl.ncnn.bin" ]]; then
    cp "${ROOT_DIR}/models/mbf_va_mtl.ncnn.param" "${STAGE_DIR}/models/"
    cp "${ROOT_DIR}/models/mbf_va_mtl.ncnn.bin"   "${STAGE_DIR}/models/"
fi

cat > "${STAGE_DIR}/README.txt" <<'EOF'
obs-face-emotion (Linux amd64 portable headless bundle)
=======================================================
Packed models:
  - Face detector : RetinaFace_mobile320 (ncnn Vulkan GPU / CPU fallback)
  - Emotion model : enet_b0_8_best_vgaf  (EfficientNet-B0, 8 emotions)

Quick Start:
  1) List available cameras:
       ./obs-face-emotion --list-devices

  2) Start interactively (lists cameras and prompts to select one):
       ./obs-face-emotion --threshold 0.65

  3) Start headlessly with a defined camera (by index or /dev/video* path):
       ./obs-face-emotion --device 0 --threshold 0.65 --quiet
       ./obs-face-emotion --device /dev/video1 --threshold 0.65 --emotions Happiness,Surprise,Anger

  4) Add in OBS Studio:
       Sources -> '+' -> Browser
       URL   : http://127.0.0.1:8787/
               (options: ?label=1 | ?track=1&mirror=1 | ?debug=1&label=1)
       Size  : 400x400 (fixed badge) or 1280x720 (face-tracked)

  Optional OBS Image Source mode:
       ./obs-face-emotion --device 0 --threshold 0.65 --out-svg /tmp/emotion.svg

  Force CPU-only (no Vulkan GPU):
       ./obs-face-emotion --device 0 --cpu --threads 8
EOF

tar -C "${DIST_DIR}" -czf "${ARCHIVE}" "${PKG_NAME}"
(cd "${DIST_DIR}" && sha256sum "${PKG_NAME}.tar.gz" > "${PKG_NAME}.tar.gz.sha256")

rm -rf "${STAGE_DIR}"
echo "Built portable archive:"
ls -lh "${ARCHIVE}" "${ARCHIVE}.sha256"
cat "${ARCHIVE}.sha256"
