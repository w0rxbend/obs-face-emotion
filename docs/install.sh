#!/usr/bin/env sh
# obs-smartcam one-line Linux installer
# Usage:
#   curl -fsSL https://worxbend.github.io/obs-smartcam/install.sh | sh
# Optional env vars:
#   SMARTCAM_VERSION=v0.2.0   Pin a specific release tag (default: latest)
#   INSTALL_DIR=/usr/local/bin Target installation directory
set -eu

REPO="worxbend/obs-smartcam"
BIN_NAME="obs-smartcam"
VERSION="${SMARTCAM_VERSION:-latest}"

log() {
  printf '%s\n' "==> $*"
}

err() {
  printf '%s\n' "Error: $*" >&2
  exit 1
}

need_cmd() {
  command -v "$1" >/dev/null 2>&1 || err "Required command not found: $1"
}

OS="$(uname -s)"
if [ "${OS}" != "Linux" ]; then
  err "obs-smartcam currently supports Linux (V4L2). Detected OS: ${OS}"
fi

RAW_ARCH="$(uname -m)"
case "${RAW_ARCH}" in
  x86_64|amd64)  ARCH="amd64" ;;
  aarch64|arm64) ARCH="arm64" ;;
  *) err "Unsupported CPU architecture: ${RAW_ARCH} (supported: x86_64/amd64, aarch64/arm64)" ;;
esac

need_cmd curl

if [ -n "${INSTALL_DIR:-}" ]; then
  TARGET_DIR="${INSTALL_DIR}"
elif [ "$(id -u)" -eq 0 ]; then
  TARGET_DIR="/usr/local/bin"
else
  TARGET_DIR="${HOME}/.local/bin"
fi

ASSET="obs-smartcam-linux-${ARCH}"
if [ "${VERSION}" = "latest" ]; then
  BASE_URL="https://github.com/${REPO}/releases/latest/download"
else
  case "${VERSION}" in
    v*) TAG="${VERSION}" ;;
    *)  TAG="v${VERSION}" ;;
  esac
  BASE_URL="https://github.com/${REPO}/releases/download/${TAG}"
fi

TMP_DIR="$(mktemp -d)"
cleanup() {
  rm -rf "${TMP_DIR}"
}
trap cleanup EXIT INT TERM

log "Downloading ${ASSET} (${VERSION})..."
curl -fL --progress-bar "${BASE_URL}/${ASSET}" -o "${TMP_DIR}/${ASSET}"

log "Verifying SHA-256 checksum..."
if curl -fsSL "${BASE_URL}/SHA256SUMS.txt" -o "${TMP_DIR}/SHA256SUMS.txt"; then
  EXPECTED="$(awk -v f="${ASSET}" '$2 == f || $2 == ("*" f) { print $1; exit }' "${TMP_DIR}/SHA256SUMS.txt")"
  if [ -z "${EXPECTED}" ]; then
    err "Could not find ${ASSET} entry in SHA256SUMS.txt"
  fi
  if command -v sha256sum >/dev/null 2>&1; then
    ACTUAL="$(sha256sum "${TMP_DIR}/${ASSET}" | awk '{ print $1 }')"
  elif command -v shasum >/dev/null 2>&1; then
    ACTUAL="$(shasum -a 256 "${TMP_DIR}/${ASSET}" | awk '{ print $1 }')"
  else
    err "Neither sha256sum nor shasum found to verify checksum"
  fi
  if [ "${EXPECTED}" != "${ACTUAL}" ]; then
    err "SHA-256 checksum mismatch! expected=${EXPECTED} actual=${ACTUAL}"
  fi
  log "Checksum OK (${ACTUAL})"
else
  err "Failed to download SHA256SUMS.txt from ${BASE_URL}/SHA256SUMS.txt"
fi

mkdir -p "${TARGET_DIR}"
TMP_TARGET="${TARGET_DIR}/.${BIN_NAME}.tmp.$$"
cp "${TMP_DIR}/${ASSET}" "${TMP_TARGET}"
chmod 0755 "${TMP_TARGET}"
mv -f "${TMP_TARGET}" "${TARGET_DIR}/${BIN_NAME}"

log "Installed to ${TARGET_DIR}/${BIN_NAME}"
"${TARGET_DIR}/${BIN_NAME}" --version || true

case ":${PATH}:" in
  *":${TARGET_DIR}:"*) ;;
  *)
    printf '\nNote: %s is not in your PATH. Add it with:\n' "${TARGET_DIR}"
    printf '  export PATH="%s:$PATH"\n' "${TARGET_DIR}"
    ;;
esac

printf '\nQuick Start:\n'
printf '  %s --list-devices\n' "${BIN_NAME}"
printf '  %s --device 0 --quiet\n' "${BIN_NAME}"
printf '  OBS Browser Sources: http://127.0.0.1:8787/camera?mirror=1  |  /reactions?mirror=1  |  /emotion\n'
