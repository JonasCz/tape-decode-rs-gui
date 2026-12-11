#!/usr/bin/env bash
# scripts/install-deps.sh
#
# Installs what scripts/build.sh, scripts/build-ffmpeg.sh and the package scripts need, on
# Debian/Ubuntu (apt, with sudo unless root) or macOS (Homebrew; the Xcode Command Line Tools
# must already be installed), plus Rust (stable, via rustup) on both, and fetches the pinned
# ONNX Runtime release into build/onnxruntime (cmake/OnnxRuntime.cmake). Installs only what is
# missing. The Windows counterpart is scripts/install-deps.ps1. See docs/building.md.
#
# Usage:
#   scripts/install-deps.sh [--tests]
#
#   --tests   also what the tests need: xvfb (Linux), a virtual X11 display for the GUI tests
#
#   TDGUI_APT_ARCHIVES=<dir>   (Linux) keep apt's downloaded .debs in <dir> instead of
#                              /var/cache/apt/archives, owned by the calling user (CI caches it)

set -euo pipefail

die() { echo "install-deps.sh: $*" >&2; exit 1; }

tests=0
for arg in "$@"; do
    case "${arg}" in
        --tests) tests=1 ;;
        -h|--help) sed -n '/^# Usage:/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) die "unknown option '${arg}' (usage: scripts/install-deps.sh [--tests])" ;;
    esac
done

install_rust() {
    # shellcheck source=/dev/null
    [[ -f "${HOME}/.cargo/env" ]] && . "${HOME}/.cargo/env"
    if ! command -v rustup >/dev/null 2>&1; then
        command -v curl >/dev/null 2>&1 || die "curl is needed to install rustup"
        curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain stable
        # shellcheck source=/dev/null
        . "${HOME}/.cargo/env"
    elif ! rustup toolchain list | grep -q '^stable'; then
        rustup toolchain install stable --profile minimal
    fi
    rustup default stable >/dev/null 2>&1 || true
    cargo --version
}

case "$(uname -s)" in
    Linux)
        command -v apt-get >/dev/null 2>&1 || die "no apt-get: install the equivalents of the Debian packages listed in this script"
        # package:check (a command, or "pc:<module>" for a pkg-config module); a tool that is
        # already on PATH from elsewhere (e.g. a newer cmake) is left alone.
        # Build: compiler, cmake, ninja, pkg-config, git, Qt 6 (Core Gui Widgets Multimedia Svg
        # Concurrent Sql), FFTW, libsndfile, libsamplerate. ffmpeg (build-ffmpeg.sh): nasm,
        # curl, xz, make and the static x264/x265 for the GPL build. Package: dpkg-dev
        # (dpkg-shlibdeps), binutils. ccache: the compiler cache CI uses (CMAKE_CXX_COMPILER_LAUNCHER).
        pkgs=(build-essential:cc build-essential:make cmake:cmake ninja-build:ninja pkg-config:pkg-config
              git:git curl:curl xz-utils:xz nasm:nasm dpkg-dev:dpkg-shlibdeps binutils:objdump
              qt6-base-dev:pc:Qt6Widgets qt6-multimedia-dev:pc:Qt6Multimedia libqt6svg6-dev:pc:Qt6Svg qt6-base-dev-tools:qmake6
              libgl1-mesa-dev:pc:gl libvulkan-dev:pc:vulkan
              libqt6sql6-sqlite:dpkg:libqt6sql6-sqlite
              libfftw3-dev:pc:fftw3 libfftw3-dev:pc:fftw3f libsndfile1-dev:pc:sndfile libsamplerate0-dev:pc:samplerate
              libx264-dev:pc:x264 libx265-dev:pc:x265 libnuma-dev:dpkg:libnuma-dev ccache:ccache)
        [[ ${tests} -eq 0 ]] || pkgs+=(xvfb:xvfb-run xauth:xauth)
        missing=()
        for entry in "${pkgs[@]}"; do
            p="${entry%%:*}"; check="${entry#*:}"
            if [[ "${check}" == pc:* ]]; then
                pkg-config --exists "${check#pc:}" 2>/dev/null && continue
            elif [[ "${check}" == dpkg:* ]]; then
                dpkg -s "${p}" >/dev/null 2>&1 && continue
            else
                command -v "${check}" >/dev/null 2>&1 && continue
            fi
            [[ " ${missing[*]:-} " == *" ${p} "* ]] || missing+=("${p}")
        done
        if [[ ${#missing[@]} -eq 0 ]]; then
            echo "All packages installed."
        else
            SUDO=""
            [[ "$(id -u)" -eq 0 ]] || SUDO="sudo"
            apt_opts=()
            if [[ -n "${TDGUI_APT_ARCHIVES:-}" ]]; then
                mkdir -p "${TDGUI_APT_ARCHIVES}/partial"
                apt_opts=(-o "Dir::Cache::Archives=${TDGUI_APT_ARCHIVES}")
            fi
            ${SUDO} apt-get update -qq
            DEBIAN_FRONTEND=noninteractive ${SUDO} apt-get install -y --no-install-recommends ${apt_opts[@]+"${apt_opts[@]}"} "${missing[@]}"
            # apt ran as root: hand the downloads (and its lock file) back so they can be cached
            [[ -z "${TDGUI_APT_ARCHIVES:-}" || -z "${SUDO}" ]] ||
                ${SUDO} chown -R "$(id -u):$(id -g)" "${TDGUI_APT_ARCHIVES}"
        fi
        ;;
    Darwin)
        command -v brew >/dev/null 2>&1 || die "Homebrew not found (https://brew.sh)"
        command -v clang >/dev/null 2>&1 || die "no compiler: xcode-select --install"
        export HOMEBREW_NO_AUTO_UPDATE="${HOMEBREW_NO_AUTO_UPDATE:-1}"
        export HOMEBREW_NO_INSTALL_CLEANUP=1
        export HOMEBREW_NO_INSTALLED_DEPENDENTS_CHECK=1
        # nasm: x86_64 ffmpeg only; x264/x265: the GPL ffmpeg build. Qt: only the modules used
        # (qtbase: Core Gui Widgets Concurrent Network Sql Test; qttools: macdeployqt), not the
        # "qt" formula, which pulls in all of Qt (WebEngine, Qt 3D, ...)
        formulae=(ccache cmake ninja nasm pkgconf qtbase qtmultimedia qtsvg qttools fftw libsndfile libsamplerate x264 x265 xz)
        for f in "${formulae[@]}"; do
            brew list --formula "${f}" >/dev/null 2>&1 || brew install --formula "${f}"
        done
        ;;
    *) die "unsupported OS '$(uname -s)' (Windows: scripts\\install-deps.ps1)" ;;
esac
install_rust

# ONNX Runtime (NN Transform 3D chroma decoder): Microsoft's prebuilt release, pinned in
# cmake/OnnxRuntime.cmake, fetched into build/onnxruntime (the CMake configure step does the
# same when it is missing; without it the build has no NN decoder).
if command -v cmake >/dev/null 2>&1; then
    cmake -P "$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/cmake/OnnxRuntime.cmake" ||
        echo "install-deps.sh: warning: could not fetch ONNX Runtime (the configure step retries)" >&2
fi
echo "Done."
