#!/usr/bin/env bash
# scripts/package-linux.sh
#
# Builds the Debian package
#
#   build/linux-<arch>/installer/tape-decode-gui_<version>_<debarch>.deb
#
# Runs scripts/build.sh first (unless --skip-build), then stages:
#
#   /usr/lib/tape-decode-gui/tape-decode-gui   the program
#   /usr/lib/tape-decode-gui/libtdgui_core_{v3,v2}.so  the Rust core per CPU level (runtime-selected)
#   /usr/lib/tape-decode-gui/ffmpeg            the bundled ffmpeg (found as "<app dir>/ffmpeg")
#   /usr/lib/tape-decode-gui/libonnxruntime.so.1  ONNX Runtime (NN Transform 3D chroma decoder),
#                                              when the build has it; the program's RUNPATH is
#                                              $ORIGIN (cmake/OnnxRuntime.cmake)
#   /usr/bin/tape-decode-gui                   relative symlink to the above (the app resolves
#                                              its own real path, so it finds ffmpeg)
#   /usr/share/applications/tape-decode-gui.desktop, /usr/share/mime/packages/...xml (.tdproj)
#   /usr/share/icons/hicolor/{scalable,<n>x<n>}/apps/tape-decode-gui.{svg,png}
#   /usr/share/doc/tape-decode-gui/{copyright,changelog.gz}
#
# and runs dpkg-deb --build --root-owner-group. Needs dpkg-deb, dpkg-shlibdeps (dpkg-dev),
# objdump and strip (binutils).
#
# Depends: computed by dpkg-shlibdeps from the program and ffmpeg (so Qt 6 and the other
# libraries come from the distribution), the minimum glibc taken from the GLIBC_ symbol
# versions of the binaries, plus the Qt SQLite driver and platform plugins (loaded at run time).
# Build on the oldest distribution to support (CI: ubuntu-22.04), as the glibc minimum follows
# from where it is built.
#
# ffmpeg: --ffmpeg PATH, else build/ffmpeg-<platform>/bin/ffmpeg from scripts/build-ffmpeg.sh,
# else ffmpeg from PATH (dynamically linked: its library packages are added to Depends; meant
# for quick local tests). --build-ffmpeg builds the static one first and refuses that last fallback (CI).
#
# Usage:
#   scripts/package-linux.sh [--skip-build] [--skip-tests] [--build-dir DIR]
#                            [--ffmpeg PATH] [--build-ffmpeg]
#
#   --skip-build               package the existing build (default build/linux-<arch>/cmake)
#   --skip-tests               passed to scripts/build.sh: don't run ctest
#   --build-dir DIR            CMake build directory (also passed to build.sh)
#   --ffmpeg PATH              ffmpeg binary to bundle
#   --build-ffmpeg             build the static ffmpeg first (scripts/build-ffmpeg.sh, a no-op when
#                              build/ffmpeg-<platform> is current) and use only that one (CI)

set -euo pipefail
SCRIPT_NAME="package-linux.sh"
# shellcheck source=lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

usage() { sed -n '/^# Usage:/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

SKIP_BUILD=0
BUILD_ARGS=()
BUILD_DIR=""
FFMPEG_ARG=""
BUILD_FFMPEG=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-build) SKIP_BUILD=1; shift ;;
        --skip-tests) BUILD_ARGS+=(--skip-tests); shift ;;
        --build-dir)  [[ $# -ge 2 ]] || die "--build-dir needs a directory"; BUILD_DIR="$2"; BUILD_ARGS+=(--build-dir "$2"); shift 2 ;;
        --ffmpeg)     [[ $# -ge 2 ]] || die "--ffmpeg needs a path"; FFMPEG_ARG="$2"; shift 2 ;;
        --build-ffmpeg) BUILD_FFMPEG=1; shift ;;
        -h|--help)    usage; exit 0 ;;
        *) usage >&2; die "unknown option '$1'" ;;
    esac
done

[[ "${OS}" == linux ]] || die "this builds the Debian package; run it on Debian/Ubuntu"
for tool in dpkg-deb dpkg-shlibdeps objdump strip gzip; do
    command -v "${tool}" >/dev/null 2>&1 || die "'${tool}' not found (apt install dpkg-dev binutils)"
done

[[ -n "${BUILD_DIR}" ]] || BUILD_DIR="${ROOT}/build/${PLATFORM}/cmake"
OUT="${ROOT}/build/${PLATFORM}/installer"
VERSION="$(read_version)"
[[ "${VERSION}" =~ ^[0-9][0-9A-Za-z.+~-]*$ ]] || die "VERSION '${VERSION}' is not a valid Debian version"
PKG="tape-decode-gui"
DEB="${OUT}/${PKG}_${VERSION}_${DEB_ARCH}.deb"
HOMEPAGE="https://github.com/JonasCz/tape-decode-rs-gui"

# --- 1. Build ---------------------------------------------------------------------
if [[ "${SKIP_BUILD}" -eq 0 ]]; then
    step "Building (scripts/build.sh ${BUILD_ARGS[*]:-})"
    "${ROOT}/scripts/build.sh" ${BUILD_ARGS[@]+"${BUILD_ARGS[@]}"}
fi
APP_BIN="${BUILD_DIR}/src/tape-decode-gui"
[[ -x "${APP_BIN}" ]] || die "${APP_BIN} is missing (run scripts/build.sh)"
if [[ "${BUILD_FFMPEG}" -eq 1 && -z "${FFMPEG_ARG}" ]]; then
    step "ffmpeg (scripts/build-ffmpeg.sh)"
    "${ROOT}/scripts/build-ffmpeg.sh"
fi
resolve_ffmpeg "${FFMPEG_ARG}" "${BUILD_FFMPEG}"
echo "ffmpeg: ${FFMPEG_BIN} (${FFMPEG_KIND})"
# libx264-NNN / libx265-NNN are soname-versioned packages that differ between Debian and Ubuntu
# releases: a package that depends on them installs only on the release it was built on.
SHARED_X26X="$(objdump -p "${FFMPEG_BIN}" | awk '$1 == "NEEDED" && $2 ~ /^lib(x264|x265)\.so/ {print $2}' | tr '\n' ' ')"
if [[ -n "${SHARED_X26X}" ]]; then
    [[ "${FFMPEG_KIND}" != built ]] || die "the built ffmpeg links ${SHARED_X26X}dynamically (scripts/build-ffmpeg.sh --clean)"
    warn "${FFMPEG_BIN} links ${SHARED_X26X}dynamically: the package will install only on this distribution release"
fi

# --- 2. Stage the package tree ----------------------------------------------------
step "Staging ${PKG} ${VERSION} (${DEB_ARCH})"
STAGE="$(mktemp -d)"
trap 'rm -rf "${STAGE:?}"' EXIT
chmod 755 "${STAGE}"
LIBDIR="${STAGE}/usr/lib/${PKG}"
DOCDIR="${STAGE}/usr/share/doc/${PKG}"
install -d -m 755 "${LIBDIR}" "${STAGE}/usr/bin" "${DOCDIR}" "${STAGE}/DEBIAN" \
    "${STAGE}/usr/share/applications" "${STAGE}/usr/share/mime/packages" \
    "${STAGE}/usr/share/icons/hicolor/scalable/apps"

install -m 755 "${APP_BIN}" "${LIBDIR}/${PKG}"
install -m 755 "${FFMPEG_BIN}" "${LIBDIR}/ffmpeg"
# The Rust core, one library per CPU level (x86_64: v3 + v2; the program loads the fastest one the
# CPU can run, src/engine/tdcoreloader.cpp), next to the program.
CORE_LIBS=("${BUILD_DIR}"/core/libtdgui_core*.so)
[[ -f "${CORE_LIBS[0]}" ]] || die "no libtdgui_core*.so in ${BUILD_DIR}/core (run scripts/build.sh)"
if [[ "${ARCH}" == x86_64 ]]; then
    [[ ${#CORE_LIBS[@]} -eq 2 ]] || die "expected libtdgui_core_v2.so and _v3.so in ${BUILD_DIR}/core, found: ${CORE_LIBS[*]}"
fi
for f in "${CORE_LIBS[@]}"; do install -m 644 "${f}" "${LIBDIR}/${f##*/}"; done
strip --strip-unneeded "${LIBDIR}/${PKG}" "${LIBDIR}/ffmpeg" "${LIBDIR}"/libtdgui_core*.so
ln -s "../lib/${PKG}/${PKG}" "${STAGE}/usr/bin/${PKG}"

# ONNX Runtime: the build put it next to the program under its SONAME (cmake/OnnxRuntime.cmake)
ORT_SONAME="$(objdump -p "${APP_BIN}" | awk '$1 == "NEEDED" && $2 ~ /^libonnxruntime\.so/ {print $2}')"
ORT_LIB=""
if [[ -n "${ORT_SONAME}" ]]; then
    [[ -f "${BUILD_DIR}/src/${ORT_SONAME}" ]] || die "${ORT_SONAME} is missing next to ${APP_BIN} (rebuild)"
    objdump -p "${APP_BIN}" | grep -Eq 'R(UN)?PATH[[:space:]]+(.*:)?\$ORIGIN(:|$)' ||
        die "${APP_BIN} needs ${ORT_SONAME} but its run path is not \$ORIGIN (cmake/OnnxRuntime.cmake)"
    ORT_LIB="${LIBDIR}/${ORT_SONAME}"
    install -m 644 "${BUILD_DIR}/src/${ORT_SONAME}" "${ORT_LIB}"
    echo "ONNX Runtime: ${ORT_SONAME} ($(cat "${BUILD_DIR}/third-party/onnxruntime/VERSION_NUMBER" 2>/dev/null || echo '?'))"
else
    echo "(built without ONNX Runtime: no NN Transform 3D chroma decoder)"
fi

install -m 644 "${ROOT}/packaging/linux/tape-decode-gui.desktop" "${STAGE}/usr/share/applications/${PKG}.desktop"
install -m 644 "${ROOT}/packaging/linux/tape-decode-gui-mime.xml" "${STAGE}/usr/share/mime/packages/${PKG}.xml"
# the icons are generated and committed (resources/icons/make_icons.py)
install -m 644 "${ROOT}/resources/icons/tape-decode-gui.svg" "${STAGE}/usr/share/icons/hicolor/scalable/apps/${PKG}.svg"
for s in 16 24 32 48 64 128 256 512; do
    d="${STAGE}/usr/share/icons/hicolor/${s}x${s}/apps"
    install -d -m 755 "$(dirname "${d}")" "${d}"
    install -m 644 "${ROOT}/resources/icons/png/${s}.png" "${d}/${PKG}.png"
done

# --- Dependencies -----------------------------------------------------------------
# dpkg-shlibdeps wants a debian/control in the current directory; give it a throw-away one.
SHL="$(mktemp -d)"
mkdir -p "${SHL}/debian"
printf 'Source: %s\n\nPackage: %s\nArchitecture: any\n' "${PKG}" "${PKG}" > "${SHL}/debian/control"
SHL_BINS=(-e"${LIBDIR}/${PKG}" -e"${LIBDIR}/ffmpeg")
for f in "${CORE_LIBS[@]}"; do SHL_BINS+=(-e"${LIBDIR}/${f##*/}"); done
# the bundled ONNX Runtime: its own dependencies count; the library itself is private (found
# with -l, and no package provides dependency information for it)
[[ -z "${ORT_LIB}" ]] || SHL_BINS+=(-l"${LIBDIR}" --ignore-missing-info -e"${ORT_LIB}")
SHLIBS="$(cd "${SHL}" && dpkg-shlibdeps -O "${SHL_BINS[@]}" | sed -n 's/^shlibs:Depends=//p')"
rm -rf "${SHL:?}"
[[ -n "${SHLIBS}" ]] || die "dpkg-shlibdeps found no dependencies for ${PKG}"
# glibc: the highest versioned symbol the binaries import (dpkg-shlibdeps usually agrees).
GLIBC="$(objdump -T "${LIBDIR}/${PKG}" "${LIBDIR}/ffmpeg" "${LIBDIR}"/libtdgui_core*.so ${ORT_LIB:+"${ORT_LIB}"} | grep -o 'GLIBC_[0-9][0-9.]*' | sed 's/^GLIBC_//' \
    | sort -uV | tail -n1 || true)"
[[ -n "${GLIBC}" ]] || GLIBC="2.31"
SHL_GLIBC="$(grep -o 'libc6 (>= [^)]*)' <<<"${SHLIBS}" | head -n1 | sed 's/libc6 (>= \(.*\))/\1/' || true)"
MIN_GLIBC="$(printf '%s\n%s\n' "${GLIBC}" "${SHL_GLIBC:-0}" | sort -V | tail -n1)"
# keep the other entries; replace/add the libc6 one
DEPENDS="$(sed -E 's/(^|, )libc6 \([^)]*\)//; s/^, //' <<<"${SHLIBS}")"
DEPENDS="libc6 (>= ${MIN_GLIBC}), ${DEPENDS}"
# Loaded at run time, not linked: the SQLite driver of Qt Sql, the platform plugins and the
# SVG icon engine (window icon); the QtMultimedia backends ship in libqt6multimedia6.
DEPENDS="${DEPENDS}, libqt6sql6-sqlite, qt6-qpa-plugins, libqt6svg6"
echo "Depends: ${DEPENDS}"

# --- copyright (DEP-5), changelog --------------------------------------------------
FFMPEG_DESC="$(cat "${FFMPEG_PREFIX}/config.txt" 2>/dev/null || echo "taken from the build host's ffmpeg package")"
cat > "${DOCDIR}/copyright" <<COPYRIGHT
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: Jonas's Tape-decode GUI
Source: ${HOMEPAGE}
Comment: tape-decode-gui links the Rust tape-decode library (GPL-3.0-or-later) and parts of
 tbc-tools (GPL-3.0-or-later). The bundled ffmpeg (${FFMPEG_DESC}) is
 shipped as a separate program, /usr/lib/${PKG}/ffmpeg; its source is at
 https://ffmpeg.org/releases/.

Files: *
Copyright: 2026 Tape Decode GUI contributors
License: GPL-3+

License: GPL-3+
 This program is free software: you can redistribute it and/or modify it under
 the terms of the GNU General Public License as published by the Free Software
 Foundation, either version 3 of the License, or (at your option) any later
 version.
 .
 On Debian systems, the full text of the GNU General Public License version 3
 can be found in /usr/share/common-licenses/GPL-3.
COPYRIGHT
if [[ -n "${ORT_LIB}" ]]; then
    ORT_DOC="${BUILD_DIR}/third-party/onnxruntime"
    [[ -f "${ORT_DOC}/LICENSE" ]] || die "${ORT_DOC}/LICENSE is missing (reconfigure the build)"
    cat >> "${DOCDIR}/copyright" <<COPYRIGHT

Files: usr/lib/${PKG}/${ORT_SONAME}
Copyright: Microsoft Corporation
Comment: ONNX Runtime $(cat "${ORT_DOC}/VERSION_NUMBER" 2>/dev/null), Microsoft's prebuilt release
 (https://github.com/microsoft/onnxruntime). The notices of the third-party components
 it contains are in /usr/share/doc/${PKG}/onnxruntime-ThirdPartyNotices.txt.gz.
License: Expat
$(sed 's/^[[:space:]]*$/./; s/^/ /' "${ORT_DOC}/LICENSE")
COPYRIGHT
    gzip -9n < "${ORT_DOC}/ThirdPartyNotices.txt" > "${DOCDIR}/onnxruntime-ThirdPartyNotices.txt.gz"
    chmod 644 "${DOCDIR}/onnxruntime-ThirdPartyNotices.txt.gz"
fi
chmod 644 "${DOCDIR}/copyright"
NOTES="$(sed -n 's/.*"notes"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "${ROOT}/VERSION" | head -n1)"
printf '%s (%s) unstable; urgency=medium\n\n  * %s\n\n -- Tape Decode GUI contributors <tape-decode-gui@users.noreply.github.com>  %s\n' \
    "${PKG}" "${VERSION}" "${NOTES:-Release.}" "$(date -R)" | gzip -9n > "${DOCDIR}/changelog.gz"
chmod 644 "${DOCDIR}/changelog.gz"

# --- control ------------------------------------------------------------------------
INSTALLED_KB="$(du -sk --exclude=DEBIAN "${STAGE}" | cut -f1)"
cat > "${STAGE}/DEBIAN/control" <<CONTROL
Package: ${PKG}
Version: ${VERSION}
Section: video
Priority: optional
Architecture: ${DEB_ARCH}
Maintainer: Tape Decode GUI contributors <tape-decode-gui@users.noreply.github.com>
Installed-Size: ${INSTALLED_KB}
Depends: ${DEPENDS}
Recommends: qt6-wayland
Homepage: ${HOMEPAGE}
Description: GUI for decoding analog tape RF captures
 Jonas's Tape-decode GUI opens RF captures of analog tapes (for example VHS, made with
 MISRC or similar capture hardware), decodes them with tape-decode, previews the
 result with a seekable video view, scopes and sidecar audio, and exports
 video and audio through the bundled ffmpeg.
CONTROL
chmod 644 "${STAGE}/DEBIAN/control"

# --- 3. Build ---------------------------------------------------------------------------
step "Building ${DEB##*/}"
mkdir -p "${OUT}"
find "${OUT}" -maxdepth 1 -name "${PKG}_*.deb" -delete
dpkg-deb --build --root-owner-group "${STAGE}" "${DEB}"

dpkg-deb -I "${DEB}" | sed -n '/^ Package:/,/^ Depends:/p'
printf '\n\033[32mDone: %s\033[0m\n' "${DEB}"
