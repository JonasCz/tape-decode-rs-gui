#!/usr/bin/env bash
# scripts/build.sh
#
# Configures and builds tape-decode-gui (Qt 6 app + the Rust core via Corrosion) with CMake and
# Ninja, and runs the ctest suite, on Linux and macOS. The Windows counterpart is
# scripts/build.ps1 (it runs this script inside MSYS2's bash for ffmpeg only; the build itself
# is native PowerShell + CMake). Output goes to build/<os>-<arch>/cmake; the packaging scripts
# (package-*.sh|ps1) look there by default.
#
# On Linux without a display, the tests run under xvfb-run (a virtual X11 display).
#
# Usage:
#   scripts/build.sh [--config Release|Debug] [--skip-tests] [--clean] [--build-dir DIR]
#                    [--rust-cpu CPU] [-- <extra cmake configure args>]
#
#   --config Release|Debug  build type (default Release)
#   --skip-tests            don't run ctest
#   --clean                 delete the build directory first
#   --build-dir DIR         default build/<os>-<arch>/cmake
#   --rust-cpu CPU          -DTDGUI_RUST_TARGET_CPU=CPU (default: x86-64-v3 on x86_64, empty on
#                           arm64; "native" for local-only builds)

set -euo pipefail
SCRIPT_NAME="build.sh"
# shellcheck source=lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

usage() { sed -n '/^# Usage:/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

CONFIG="Release"
SKIP_TESTS=0
CLEAN=0
BUILD_DIR=""
RUST_CPU=""
EXTRA=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --config)
            [[ $# -ge 2 ]] || die "--config needs Release or Debug"
            CONFIG="$2"; shift 2 ;;
        --config=*)   CONFIG="${1#--config=}"; shift ;;
        --skip-tests) SKIP_TESTS=1; shift ;;
        --clean)      CLEAN=1; shift ;;
        --build-dir)
            [[ $# -ge 2 ]] || die "--build-dir needs a directory"
            BUILD_DIR="$2"; shift 2 ;;
        --rust-cpu)
            [[ $# -ge 2 ]] || die "--rust-cpu needs a value"
            RUST_CPU="$2"; shift 2 ;;
        -h|--help)    usage; exit 0 ;;
        --)           shift; EXTRA=("$@"); break ;;
        *) usage >&2; die "unknown option '$1'" ;;
    esac
done
case "${CONFIG}" in
    Release|Debug) ;;
    *) die "--config must be Release or Debug, not '${CONFIG}'" ;;
esac
[[ "${OS}" != windows ]] || die "on Windows use scripts\\build.ps1"
[[ -n "${BUILD_DIR}" ]] || BUILD_DIR="${ROOT}/build/${PLATFORM}/cmake"

for tool in cmake ninja cargo; do
    command -v "${tool}" >/dev/null 2>&1 || die "'${tool}' not found (scripts/install-deps.sh; docs/building.md)"
done
[[ -f "${ROOT}/third_party/tape-decode-rs/Cargo.toml" && -d "${ROOT}/third_party/tbc-tools/src" ]] ||
    die "the submodules are missing: git submodule update --init --recursive --depth 1"

if [[ "${CLEAN}" -eq 1 && -d "${BUILD_DIR}" ]]; then
    step "Cleaning ${BUILD_DIR}"
    rm -rf "${BUILD_DIR:?}"
fi

CMAKE_ARGS=(-G Ninja -S "${ROOT}" -B "${BUILD_DIR}" "-DCMAKE_BUILD_TYPE=${CONFIG}")
# tape-decode's baseline is x86-64-v3 on x86_64 (plan section 10); arm64 builds leave it empty.
if [[ -n "${RUST_CPU}" ]]; then
    CMAKE_ARGS+=("-DTDGUI_RUST_TARGET_CPU=${RUST_CPU}")
elif [[ "${ARCH}" == x86_64 ]]; then
    CMAKE_ARGS+=("-DTDGUI_RUST_TARGET_CPU=x86-64-v3")
else
    CMAKE_ARGS+=("-DTDGUI_RUST_TARGET_CPU=")
fi
if [[ "${OS}" == macos ]] && command -v brew >/dev/null 2>&1; then
    # Homebrew's Qt, FFTW etc. are outside the default search path. Not $(brew --prefix qtbase):
    # Qt6Config.cmake looks for components next to itself, and the split Qt formulae
    # (qtmultimedia, qtsvg) are only together in the linked $(brew --prefix)/lib/cmake.
    CMAKE_ARGS+=("-DCMAKE_PREFIX_PATH=$(brew --prefix)")
fi

step "Configuring (${CONFIG}, ${PLATFORM}) in ${BUILD_DIR}"
cmake "${CMAKE_ARGS[@]}" ${EXTRA[@]+"${EXTRA[@]}"}
step "Building"
cmake --build "${BUILD_DIR}"

if [[ "${SKIP_TESTS}" -eq 0 ]]; then
    step "Running tests"
    if [[ "${OS}" == linux && -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
        command -v xvfb-run >/dev/null 2>&1 || die "no display and no xvfb-run (apt install xvfb), or use --skip-tests"
        xvfb-run -a ctest --test-dir "${BUILD_DIR}" --output-on-failure
    else
        ctest --test-dir "${BUILD_DIR}" --output-on-failure
    fi
fi

printf '\n\033[32mDone: %s\033[0m\n' "${BUILD_DIR}"
