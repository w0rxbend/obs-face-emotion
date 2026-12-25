#!/usr/bin/env bash
# Syntax-check the JavaScript of the overlay pages embedded in src/server/web/*_page.hpp.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "${TMP_DIR}"' EXIT

for page in src/server/web/*_page.hpp; do
    if ! grep -q '<script' "${page}"; then
        echo "ok ${page} (no script)"
        continue
    fi
    js="${TMP_DIR}/$(basename -- "${page}" .hpp).js"
    # Drop the raw-string seams that split long pages, then keep only <script> bodies. Line numbers
    # are preserved so errors point at the right line of the header.
    awk '
        /<\/script>/ { inside = 0 }
        { print (inside && $0 !~ /^(R"HTML\(|\)HTML")/) ? $0 : "" }
        /<script[^>]*>/ { inside = 1 }
    ' "${page}" > "${js}"
    if ! grep -q '[^[:space:]]' "${js}"; then
        echo "ERROR: no script found in ${page}" >&2
        exit 1
    fi
    node --check "${js}"
    echo "ok ${page}"
done
