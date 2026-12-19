#!/usr/bin/env bash
# scripts/build-ffmpeg.sh
#
# Downloads, verifies and builds the static ffmpeg command-line tool that is bundled in the
# installers (tape-decode-gui runs it as a subprocess: raw video and PCM audio on pipes in,
# the encoded file out). Only what the export profiles need is enabled; no network, no
# autodetected external libraries.
#
# Works on MSYS2 UCRT64 / CLANGARM64 (Windows), Linux and macOS.
#
# Licence: GPL by default when the static x264 and x265 libraries are found through
# pkg-config (libx264 / libx265 are what the H.264 / H.265 export profiles use; the app
# itself is GPL-3.0-or-later, so a GPL ffmpeg is fine); otherwise an LGPL-only build without
# them. Force one or the other with --gpl / --lgpl. Windows and macOS also get the OS's own
# H.264 / HEVC encoders (Media Foundation, VideoToolbox), which are LGPL-safe.
#
# Components (see CONFIGURE_ARGS):
#   video encoders  ffv1, prores_ks, v210, rawvideo, utvideo, ffvhuff, huffyuv, dnxhd, mjpeg
#                   (+ libx264, libx265 in the GPL build)
#   audio encoders  flac, alac, aac, pcm_* (s16/s24/s32/f32/f64, le and be, u8)
#   muxers          matroska, mov, mp4, avi, nut, wav, flac, rawvideo, yuv4mpegpipe, pcm_*
#   demuxers        yuv4mpegpipe (the app's video pipe), rawvideo, wav, flac, matroska, mov,
#                   avi, nut, pcm_*
#   protocols       file, pipe;  filters: all that need no external library
#
# Usage:
#   scripts/build-ffmpeg.sh [--clean] [--gpl | --lgpl] [--jobs N]
#
# Output: build/ffmpeg-<os>-<arch>/bin/ffmpeg[.exe] (the install prefix, which CI caches), with
# the tarball and sources in build/ffmpeg-src/. build-script.sha256 in the prefix records the
# hash of this script: the package scripts use the build only when it matches.

set -euo pipefail
SCRIPT_NAME="build-ffmpeg.sh"
# shellcheck source=lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

usage() { sed -n '/^# Usage:/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

SELF="${ROOT}/scripts/build-ffmpeg.sh"

# --- Pinned release ---------------------------------------------------------------
FFMPEG_VERSION="9.1"
FFMPEG_TARBALL="ffmpeg-${FFMPEG_VERSION}.tar.xz"
FFMPEG_URL="https://ffmpeg.org/releases/${FFMPEG_TARBALL}"
FFMPEG_SHA256="1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433"

CLEAN=0
LICENSE_MODE="auto"
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean) CLEAN=1; shift ;;
        --gpl)   LICENSE_MODE="gpl"; shift ;;
        --lgpl)  LICENSE_MODE="lgpl"; shift ;;
        --jobs)  [[ $# -ge 2 ]] || die "--jobs needs a number"; JOBS="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; die "unknown option '$1'" ;;
    esac
done

SRC_DIR="${ROOT}/build/ffmpeg-src"
TARBALL_PATH="${SRC_DIR}/${FFMPEG_TARBALL}"
PREFIX_DIR="${FFMPEG_PREFIX}"
BUILD_DIR="${ROOT}/build/ffmpeg-${PLATFORM}-work"

if [[ "${CLEAN}" -eq 1 ]]; then
    echo "Removing ${BUILD_DIR} and ${PREFIX_DIR}"
    rm -rf "${BUILD_DIR:?}" "${PREFIX_DIR:?}"
fi
# Up to date: nothing to do (the CI cache restores the prefix).
if [[ -x "${PREFIX_DIR}/bin/ffmpeg${EXE}" && -f "${FFMPEG_STAMP}" &&
      "$(tr -d '[:space:]' < "${FFMPEG_STAMP}")" == "$(sha256_of "${SELF}")" ]]; then
    echo "ffmpeg is up to date: ${PREFIX_DIR}/bin/ffmpeg${EXE} ($(cat "${PREFIX_DIR}/config.txt" 2>/dev/null || true))"
    exit 0
fi

# FFmpeg's configure refuses a source path with whitespace in it; build through a symlink then.
WORK_ROOT="${ROOT}"
if [[ "${ROOT}" == *[[:space:]]* ]]; then
    LINK_DIR="${TMPDIR:-/tmp}/tdgui-ffmpeg-$(printf '%s' "${ROOT}" | cksum | awk '{print $1}')"
    mkdir -p "${LINK_DIR}"
    ln -sfn "${ROOT}" "${LINK_DIR}/repo"
    WORK_ROOT="${LINK_DIR}/repo"
    [[ "${WORK_ROOT}" != *[[:space:]]* ]] || die "${ROOT} contains whitespace and so does ${WORK_ROOT}"
fi
W_PREFIX="${WORK_ROOT}/build/ffmpeg-${PLATFORM}"
W_BUILD="${WORK_ROOT}/build/ffmpeg-${PLATFORM}-work"
W_SRC="${WORK_ROOT}/build/ffmpeg-src/ffmpeg-${FFMPEG_VERSION}"

# --- Fetch + verify ----------------------------------------------------------------
mkdir -p "${SRC_DIR}"
download_tarball() {
    echo "Downloading ${FFMPEG_URL}"
    rm -f "${TARBALL_PATH}.part"
    curl -fL --retry 3 -o "${TARBALL_PATH}.part" "${FFMPEG_URL}"
    mv "${TARBALL_PATH}.part" "${TARBALL_PATH}"
}
fresh=0
if [[ ! -f "${TARBALL_PATH}" ]]; then download_tarball; fresh=1; fi
echo "Verifying sha256"
got="$(sha256_of "${TARBALL_PATH}")"
if [[ "${got}" != "${FFMPEG_SHA256}" && "${fresh}" -eq 0 ]]; then
    warn "cached ${TARBALL_PATH} fails its sha256; downloading it again"
    rm -f "${TARBALL_PATH}"; download_tarball
    got="$(sha256_of "${TARBALL_PATH}")"
fi
if [[ "${got}" != "${FFMPEG_SHA256}" ]]; then
    rm -f "${TARBALL_PATH}"
    die "sha256 mismatch for ${TARBALL_PATH} (expected ${FFMPEG_SHA256}, got ${got})"
fi
EXTRACT_DIR="${SRC_DIR}/ffmpeg-${FFMPEG_VERSION}"
if [[ ! -d "${EXTRACT_DIR}" ]]; then
    echo "Extracting ${FFMPEG_TARBALL}"
    tmp="${SRC_DIR}/.extract-$$"
    rm -rf "${tmp:?}"; mkdir -p "${tmp}"
    if ! tar -C "${tmp}" -xf "${TARBALL_PATH}" || [[ ! -d "${tmp}/ffmpeg-${FFMPEG_VERSION}" ]]; then
        rm -rf "${tmp:?}"; die "extracting ${TARBALL_PATH} failed"
    fi
    mv "${tmp}/ffmpeg-${FFMPEG_VERSION}" "${EXTRACT_DIR}"
    rm -rf "${tmp:?}"
fi

# --- Configure ---------------------------------------------------------------------
THREAD_FLAG="--enable-pthreads"
[[ "${OS}" == windows ]] && THREAD_FLAG="--enable-w32threads"

CONFIGURE_ARGS=(
    --prefix="${W_PREFIX}"
    --enable-static --disable-shared --enable-pic
    --disable-everything --disable-autodetect --disable-network
    --disable-doc --disable-debug
    --disable-programs --enable-ffmpeg
    --disable-avdevice
    "${THREAD_FLAG}"

    --enable-encoder=ffv1 --enable-encoder=prores_ks --enable-encoder=v210 --enable-encoder=rawvideo
    --enable-encoder=utvideo --enable-encoder=ffvhuff --enable-encoder=huffyuv --enable-encoder=dnxhd
    --enable-encoder=mjpeg --enable-encoder=wrapped_avframe
    --enable-encoder=flac --enable-encoder=alac --enable-encoder=aac
    --enable-encoder=pcm_u8 --enable-encoder=pcm_s16le --enable-encoder=pcm_s16be
    --enable-encoder=pcm_s24le --enable-encoder=pcm_s24be --enable-encoder=pcm_s32le
    --enable-encoder=pcm_f32le --enable-encoder=pcm_f64le

    --enable-decoder=rawvideo --enable-decoder=ffv1 --enable-decoder=prores --enable-decoder=v210
    --enable-decoder=utvideo --enable-decoder=ffvhuff --enable-decoder=huffyuv --enable-decoder=dnxhd
    --enable-decoder=mjpeg --enable-decoder=wrapped_avframe
    --enable-decoder=flac --enable-decoder=alac --enable-decoder=aac
    --enable-decoder=pcm_u8 --enable-decoder=pcm_s8 --enable-decoder=pcm_s16le --enable-decoder=pcm_s16be
    --enable-decoder=pcm_s24le --enable-decoder=pcm_s24be --enable-decoder=pcm_s32le --enable-decoder=pcm_s32be
    --enable-decoder=pcm_f32le --enable-decoder=pcm_f64le

    --enable-muxer=matroska --enable-muxer=mov --enable-muxer=mp4 --enable-muxer=avi --enable-muxer=nut
    --enable-muxer=wav --enable-muxer=flac --enable-muxer=rawvideo --enable-muxer=yuv4mpegpipe
    --enable-muxer=null
    --enable-muxer=pcm_s16le --enable-muxer=pcm_s24le --enable-muxer=pcm_s32le --enable-muxer=pcm_f32le

    --enable-demuxer=yuv4mpegpipe --enable-demuxer=rawvideo --enable-demuxer=wav --enable-demuxer=flac
    --enable-demuxer=matroska --enable-demuxer=mov --enable-demuxer=avi --enable-demuxer=nut
    --enable-demuxer=pcm_s16le --enable-demuxer=pcm_s24le --enable-demuxer=pcm_s32le --enable-demuxer=pcm_f32le

    --enable-parser=flac --enable-parser=aac --enable-parser=mjpeg
    --enable-bsf=aac_adtstoasc --enable-bsf=extract_extradata
    --enable-protocol=file --enable-protocol=pipe

    --enable-filters
)

# GPL (libx264 / libx265, static, from pkg-config) or LGPL-only.
have_x26x=0
pkg-config --exists x264 x265 2>/dev/null && have_x26x=1
case "${LICENSE_MODE}" in
    gpl)  [[ "${have_x26x}" -eq 1 ]] || die "--gpl: x264 and x265 not found by pkg-config (install their development packages)"
          GPL=1 ;;
    lgpl) GPL=0 ;;
    auto) GPL="${have_x26x}" ;;
    *) die "internal: license mode '${LICENSE_MODE}'" ;;
esac
GPL_ARGS=(--enable-gpl --enable-libx264 --enable-libx265 --enable-encoder=libx264 --enable-encoder=libx265
          --pkg-config-flags=--static)
# Linux: Debian/Ubuntu install libx264.so next to libx264.a and the linker prefers the shared one,
# which would tie the .deb to the build host's soname packages (libx264-163, libx265-199 on
# Ubuntu 22.04; other releases ship other sonames, so the package cannot be installed there).
# A directory holding only the static archives, searched first, makes -lx264/-lx265/-lnuma
# resolve to them.
# macOS: Homebrew ships libx265.<n>.dylib next to libx265.a; linking the dylib ties the cached ffmpeg
# to the Homebrew version it was built against (a later x265 bump broke the bundle), so link the
# archives there too.
LINUX_STATIC_LIBS=(x264 x265 numa)
if [[ ( "${OS}" == linux || "${OS}" == macos ) && "${LICENSE_MODE}" != lgpl && "${have_x26x}" -eq 1 ]]; then
    W_STATIC="${WORK_ROOT}/build/ffmpeg-${PLATFORM}-staticlibs"
    rm -rf "${W_STATIC:?}"; mkdir -p "${W_STATIC}"
    for lib in "${LINUX_STATIC_LIBS[@]}"; do
        if [[ "${OS}" == macos ]]; then
            [[ "${lib}" == numa ]] && continue
            a="$(pkg-config --variable=libdir "${lib}")/lib${lib}.a"
        else
            a="$(${CC:-cc} -print-file-name="lib${lib}.a")"
        fi
        if [[ "${a}" == /* && -f "${a}" ]]; then
            ln -s "${a}" "${W_STATIC}/lib${lib}.a"
        elif [[ "${lib}" != numa ]]; then
            # libnuma1 has a stable package name, so a shared libnuma is acceptable
            die "lib${lib}.a not found (install lib${lib}-dev); it must be linked statically"
        fi
    done
    GPL_ARGS+=(--extra-ldflags="-L${W_STATIC}")
fi

# Per-platform additions: the target and the OS's own H.264 / HEVC encoders (LGPL-safe wrappers).
case "${OS}" in
    windows)
        CONFIGURE_ARGS+=(--target-os=mingw32)
        [[ "${ARCH}" == arm64 ]] && CONFIGURE_ARGS+=(--arch=aarch64)
        command -v gcc >/dev/null 2>&1 || CONFIGURE_ARGS+=(--cc=clang)
        # Media Foundation; FFmpeg 8.1's mfenc.c uses D3D11 types unconditionally, hence d3d11va
        # (only the device context, no hardware decoding).
        CONFIGURE_ARGS+=(--enable-mediafoundation --enable-d3d11va --enable-encoder=h264_mf --enable-encoder=hevc_mf)
        ;;
    macos)
        CONFIGURE_ARGS+=(--enable-videotoolbox --enable-encoder=h264_videotoolbox --enable-encoder=hevc_videotoolbox)
        ;;
esac

# x86 assembly needs nasm; degrade (slower) rather than fail without it.
if [[ "${ARCH}" == x86_64 ]] && ! command -v nasm >/dev/null 2>&1; then
    echo "nasm not found: building without x86 assembly (slower)."
    CONFIGURE_ARGS+=(--disable-x86asm)
fi

# configure_ffmpeg: runs configure with the common arguments (plus GPL_ARGS when GPL=1) in a fresh
# build directory. Returns configure's status.
configure_ffmpeg() {
    local args=("${CONFIGURE_ARGS[@]}")
    LICENSE_NAME="LGPL (no libx264/libx265)"
    if [[ "${GPL}" -eq 1 ]]; then
        args+=("${GPL_ARGS[@]}")
        LICENSE_NAME="GPL (libx264, libx265)"
    fi
    rm -rf "${BUILD_DIR:?}"
    mkdir -p "${BUILD_DIR}"
    cd "${W_BUILD}"
    echo "Configuring FFmpeg ${FFMPEG_VERSION} for ${PLATFORM}: ${LICENSE_NAME}"
    echo "${W_SRC}/configure ${args[*]}"
    "${W_SRC}/configure" "${args[@]}" 2>&1 | tee configure.log
    return "${PIPESTATUS[0]}"
}
if ! configure_ffmpeg; then
    if [[ "${GPL}" -eq 1 && "${LICENSE_MODE}" == auto ]]; then
        warn "configure with libx264/libx265 failed (see ${W_BUILD}/ffbuild/config.log); building the LGPL-only ffmpeg"
        GPL=0
        configure_ffmpeg || die "configure failed"
    else
        die "configure failed (see ${W_BUILD}/ffbuild/config.log)"
    fi
fi

# --- Build + install -----------------------------------------------------------------
make -j"${JOBS}"
make install

BIN="${PREFIX_DIR}/bin/ffmpeg${EXE}"
[[ -x "${BIN}" ]] || die "${BIN} was not built"
if [[ "${OS}" == linux ]] && command -v objdump >/dev/null 2>&1; then
    shared_x26x="$(objdump -p "${BIN}" | awk '$1 == "NEEDED" && $2 ~ /^lib(x264|x265)\.so/ {print $2}')"
    [[ -z "${shared_x26x}" ]] || die "${BIN} links ${shared_x26x//$'\n'/ } dynamically; it must be static"
fi
echo "${LICENSE_NAME}, FFmpeg ${FFMPEG_VERSION}" > "${PREFIX_DIR}/config.txt"
sha256_of "${SELF}" > "${FFMPEG_STAMP}"

echo
echo "=== ${BIN} ==="
"${BIN}" -hide_banner -version | head -n 2
"${BIN}" -hide_banner -encoders 2>/dev/null | grep -E ' (ffv1|prores_ks|rawvideo|flac|pcm_s16le|libx264|libx265)( |$)' || true
