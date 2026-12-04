#!/usr/bin/env bash
# scripts/make-icons.sh
#
# Renders packaging/icons/tape-decode-gui.svg to the formats the installers need, with
# rsvg-convert (librsvg) or, failing that, ImageMagick (magick / convert).
#
# Usage:
#   scripts/make-icons.sh png SIZE OUT.png       one PNG
#   scripts/make-icons.sh iconset OUT.iconset    macOS iconset folder (iconutil -c icns)
#   scripts/make-icons.sh ico OUT.ico            Windows icon (16..256, needs ImageMagick)
#
# Exits 3 (and writes nothing) when no renderer is installed, so callers can skip the icon.

set -euo pipefail
SCRIPT_NAME="make-icons.sh"
# shellcheck source=lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

SVG="${ROOT}/packaging/icons/tape-decode-gui.svg"
IM="$(command -v magick 2>/dev/null || command -v convert 2>/dev/null || true)"
RSVG="$(command -v rsvg-convert 2>/dev/null || true)"
[[ -n "${RSVG}" || -n "${IM}" ]] || { echo "make-icons.sh: no rsvg-convert or ImageMagick" >&2; exit 3; }

render() {   # SIZE OUT
    if [[ -n "${RSVG}" ]]; then
        "${RSVG}" -w "$1" -h "$1" -o "$2" "${SVG}"
    else
        "${IM}" -background none -density 768 "${SVG}" -resize "${1}x${1}" "$2"
    fi
}

case "${1:-}" in
    png)
        [[ $# -eq 3 ]] || die "usage: make-icons.sh png SIZE OUT.png"
        render "$2" "$3" ;;
    iconset)
        [[ $# -eq 2 ]] || die "usage: make-icons.sh iconset OUT.iconset"
        mkdir -p "$2"
        for s in 16 32 128 256 512; do
            render "${s}" "$2/icon_${s}x${s}.png"
            render "$((s * 2))" "$2/icon_${s}x${s}@2x.png"
        done ;;
    ico)
        [[ $# -eq 2 ]] || die "usage: make-icons.sh ico OUT.ico"
        [[ -n "${IM}" ]] || { echo "make-icons.sh: ImageMagick is needed for .ico" >&2; exit 3; }
        tmp="$(mktemp -d)"
        trap 'rm -rf "${tmp:?}"' EXIT
        files=()
        for s in 16 24 32 48 64 128 256; do
            render "${s}" "${tmp}/${s}.png"; files+=("${tmp}/${s}.png")
        done
        "${IM}" "${files[@]}" "$2" ;;
    *) die "usage: make-icons.sh png|iconset|ico ..." ;;
esac
