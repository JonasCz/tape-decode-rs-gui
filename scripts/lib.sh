# shellcheck shell=bash
# scripts/lib.sh -- helpers shared by the bash scripts (sourced, never run).
#
# Sets ROOT, OS (linux|macos|windows), ARCH (x86_64|arm64), PLATFORM (<os>-<arch>) and, on
# Linux, DEB_ARCH. Callers set SCRIPT_NAME before sourcing, for their messages.

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SCRIPT_NAME="${SCRIPT_NAME:-$(basename "${BASH_SOURCE[1]:-script}")}"

step() { printf '\n\033[36m== %s\033[0m\n' "$*"; }
warn() { printf '\033[33m%s: warning: %s\033[0m\n' "${SCRIPT_NAME}" "$*" >&2; }
die()  { echo "${SCRIPT_NAME}: $*" >&2; exit 1; }

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@" | awk '{print $1}'
    else
        shasum -a 256 "$@" | awk '{print $1}'
    fi
}

# "version" from the top-level VERSION file (JSON, one key per line).
read_version() {
    sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "${ROOT}/VERSION" | head -n 1
}

# Rust and Homebrew tools installed per user are often not on PATH in a fresh shell.
# shellcheck source=/dev/null
[[ -f "${HOME}/.cargo/env" ]] && . "${HOME}/.cargo/env"

case "$(uname -s)" in
    Linux)  OS="linux" ;;
    Darwin) OS="macos" ;;
    MINGW*|MSYS*|CYGWIN*|UCRT*|CLANG*) OS="windows" ;;
    *) die "unsupported OS '$(uname -s)'" ;;
esac
ARCH="$(uname -m)"
# MSYS2's own runtime is x86_64 even on Windows on Arm; the target is MSYSTEM_CARCH's.
[[ "${OS}" == windows && -n "${MSYSTEM_CARCH:-}" ]] && ARCH="${MSYSTEM_CARCH}"
case "${ARCH}" in
    x86_64|amd64)  ARCH="x86_64" ;;
    aarch64|arm64) ARCH="arm64" ;;
esac
PLATFORM="${OS}-${ARCH}"
# shellcheck disable=SC2034  # DEB_ARCH and FFMPEG_KIND are used by the scripts that source this
[[ "${OS}" == linux ]] && DEB_ARCH="$(dpkg --print-architecture 2>/dev/null || { [[ "${ARCH}" == x86_64 ]] && echo amd64 || echo arm64; })"
EXE=""
[[ "${OS}" == windows ]] && EXE=".exe"

# The static ffmpeg built by scripts/build-ffmpeg.sh (the CI caches this folder).
FFMPEG_PREFIX="${ROOT}/build/ffmpeg-${PLATFORM}"
FFMPEG_STAMP="${FFMPEG_PREFIX}/build-script.sha256"

# resolve_ffmpeg [EXPLICIT_PATH] [REQUIRE_BUNDLED=0|1]
# Sets FFMPEG_BIN and FFMPEG_KIND (explicit | built | system). Order: the explicit path,
# the build-ffmpeg.sh output (when its stamp matches the script), else ffmpeg on PATH
# (with a warning: it is dynamically linked and the installer then depends on its libraries).
resolve_ffmpeg() {
    local explicit="${1:-}" require="${2:-0}" built="${FFMPEG_PREFIX}/bin/ffmpeg${EXE}"
    FFMPEG_BIN=""; FFMPEG_KIND=""
    if [[ -n "${explicit}" ]]; then
        [[ -x "${explicit}" ]] || die "--ffmpeg ${explicit}: not an executable file"
        FFMPEG_BIN="${explicit}"; FFMPEG_KIND="explicit"; return 0
    fi
    if [[ -x "${built}" && -f "${FFMPEG_STAMP}" &&
          "$(tr -d '[:space:]' < "${FFMPEG_STAMP}")" == "$(sha256_of "${ROOT}/scripts/build-ffmpeg.sh")" ]]; then
        FFMPEG_BIN="${built}"; FFMPEG_KIND="built"; return 0
    fi
    [[ "${require}" -eq 0 ]] || die "no current static ffmpeg in ${FFMPEG_PREFIX} (run scripts/build-ffmpeg.sh)"
    FFMPEG_BIN="$(command -v ffmpeg 2>/dev/null || true)"
    [[ -n "${FFMPEG_BIN}" ]] || die "no ffmpeg: run scripts/build-ffmpeg.sh, or pass --ffmpeg <path>"
    warn "no static ffmpeg built (scripts/build-ffmpeg.sh); using ${FFMPEG_BIN} from PATH"
    # shellcheck disable=SC2034
    FFMPEG_KIND="system"
}

# The GPL text for the installers' licence pages: the repository's LICENSE (GPL-3.0-or-later).
license_file() {
    if [[ -f "${ROOT}/LICENSE" ]]; then echo "${ROOT}/LICENSE"
    elif [[ -f "${ROOT}/third_party/tape-decode-rs/COPYING" ]]; then echo "${ROOT}/third_party/tape-decode-rs/COPYING"
    elif [[ -f /usr/share/common-licenses/GPL-3 ]]; then echo /usr/share/common-licenses/GPL-3
    else die "no LICENSE file in the repository root (the GPL-3.0 text is needed for the installer)"; fi
}
