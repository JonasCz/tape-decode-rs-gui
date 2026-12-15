#!/usr/bin/env bash
# scripts/package-macos.sh
#
# Builds an unsigned (ad-hoc signed) macOS installer,
#
#   build/macos-<arch>/installer/tape-decode-gui-<version>-macos-<arch>.pkg
#
# <arch> is the Mac's own: arm64 (Apple Silicon) or x86_64 (Intel); macOS 15+. Steps:
#
#   1. scripts/build.sh (unless --skip-build) -> build/macos-<arch>/cmake/src/tape-decode-gui.app
#   2. copy it as "Tape Decode GUI.app", patch Info.plist (display name "Jonas's Tape-decode GUI", minimum OS,
#      copyright); the build already put the icon (resources/icons/tape-decode-gui.icns) in the bundle
#   3. bundle ffmpeg as Contents/MacOS/ffmpeg: the app looks for it, in this order, at
#      "<app dir>/ffmpeg" (= Contents/MacOS/ffmpeg), "<app dir>/../Resources/bin/ffmpeg", then on PATH
#   4. macdeployqt (Qt frameworks and plugins, FFTW/libsndfile/libsamplerate dylibs), then
#      check that nothing still points into Homebrew; ONNX Runtime (NN Transform 3D chroma
#      decoder) is already in Contents/Frameworks when the build has it (cmake/OnnxRuntime.cmake),
#      its licence and notices go to Contents/Resources/licenses/onnxruntime
#   5. ad-hoc codesign, inside out (every Mach-O file, the frameworks, then the bundle)
#   6. pkgbuild + productbuild with packaging/macos/distribution.xml (welcome, licence and
#      conclusion pages)
#
# The package is not notarised, so Gatekeeper asks for confirmation when it was downloaded.
# Needs the Xcode Command Line Tools (pkgbuild, productbuild, codesign, otool), Homebrew's Qt
# (macdeployqt, from qttools).
#
# Usage:
#   scripts/package-macos.sh [--skip-build] [--skip-tests] [--build-dir DIR]
#                            [--ffmpeg PATH] [--build-ffmpeg]
#
#   --skip-build               package the existing build
#   --skip-tests               passed to scripts/build.sh: don't run ctest
#   --build-dir DIR            CMake build directory (default build/macos-<arch>/cmake)
#   --ffmpeg PATH              ffmpeg binary to bundle (default: build/ffmpeg-<platform>/bin/ffmpeg
#                              from scripts/build-ffmpeg.sh, else ffmpeg on PATH)
#   --build-ffmpeg             build the static ffmpeg first (scripts/build-ffmpeg.sh, a no-op when
#                              build/ffmpeg-<platform> is current) and use only that one (CI)

set -euo pipefail
SCRIPT_NAME="package-macos.sh"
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

[[ "${OS}" == macos ]] || die "macOS only"
for tool in pkgbuild productbuild codesign ditto otool plutil install_name_tool; do
    command -v "${tool}" >/dev/null 2>&1 || die "'${tool}' not found (needs the Xcode Command Line Tools)"
done
MACDEPLOYQT="$(command -v macdeployqt 2>/dev/null || true)"
if [[ -z "${MACDEPLOYQT}" ]] && command -v brew >/dev/null 2>&1; then
    MACDEPLOYQT="$(brew --prefix qttools)/bin/macdeployqt"
fi
[[ -x "${MACDEPLOYQT}" ]] || die "macdeployqt not found (brew install qttools)"

[[ -n "${BUILD_DIR}" ]] || BUILD_DIR="${ROOT}/build/${PLATFORM}/cmake"
OUT="${ROOT}/build/${PLATFORM}/installer"
STAGE="${OUT}/stage"
RES="${ROOT}/packaging/macos"
VERSION="$(read_version)"
[[ "${VERSION}" =~ ^[0-9]+(\.[0-9]+)*$ ]] || die "VERSION '${VERSION}' is not a dotted number"
APP_NAME="Tape Decode GUI"           # the .app bundle name (kept: upgrades replace it)
DISPLAY_NAME="Jonas's Tape-decode GUI" # what Finder, the Dock and the menu bar show
APP="${STAGE}/app/${APP_NAME}.app"
PKG="${OUT}/tape-decode-gui-${VERSION}-${PLATFORM}.pkg"

# --- 1. Build -----------------------------------------------------------------------
if [[ "${SKIP_BUILD}" -eq 0 ]]; then
    step "Building (scripts/build.sh ${BUILD_ARGS[*]:-})"
    "${ROOT}/scripts/build.sh" ${BUILD_ARGS[@]+"${BUILD_ARGS[@]}"}
fi
BUILT_APP="${BUILD_DIR}/src/tape-decode-gui.app"
[[ -d "${BUILT_APP}" ]] || die "${BUILT_APP} is missing (run scripts/build.sh)"
if [[ "${BUILD_FFMPEG}" -eq 1 && -z "${FFMPEG_ARG}" ]]; then
    step "ffmpeg (scripts/build-ffmpeg.sh)"
    "${ROOT}/scripts/build-ffmpeg.sh"
fi
resolve_ffmpeg "${FFMPEG_ARG}" "${BUILD_FFMPEG}"
echo "ffmpeg: ${FFMPEG_BIN} (${FFMPEG_KIND})"
LICENSE_TXT="$(license_file)"

# --- 2. Stage the app -----------------------------------------------------------------
step "Staging ${APP_NAME}.app"
rm -rf "${OUT:?}"
mkdir -p "${STAGE}/app" "${OUT}/pkgs" "${OUT}/resources"
ditto --norsrc --noextattr "${BUILT_APP}" "${APP}"
chmod -R u+w "${APP}"   # Homebrew/CMake output can be read-only; PlistBuddy and macdeployqt write into it

PLIST="${APP}/Contents/Info.plist"
plist_set() {   # KEY TYPE VALUE: set, or add when missing
    # plutil takes the value as its own argument: PlistBuddy's command parser trips over
    # apostrophes ("Jonas's ...") however the value is quoted
    plutil -replace "$1" "-$2" "$3" "${PLIST}"
}
plist_set CFBundleDisplayName string "${DISPLAY_NAME}"
plist_set CFBundleName string "${DISPLAY_NAME}"
plist_set CFBundleShortVersionString string "${VERSION}"
plist_set CFBundleVersion string "${VERSION}"
plist_set LSMinimumSystemVersion string "15.0"
plist_set LSApplicationCategoryType string "public.app-category.video"
plist_set NSHighResolutionCapable bool YES
plist_set NSHumanReadableCopyright string "Copyright (C) Tape-decode GUI contributors. Free software under the GNU General Public License, version 3 or later."
plutil -lint "${PLIST}" >/dev/null

# --- 3. ffmpeg ------------------------------------------------------------------------
# Next to the main executable, where codesign treats it as code like the app itself.
install -m 755 "${FFMPEG_BIN}" "${APP}/Contents/MacOS/ffmpeg"
strip -x "${APP}/Contents/MacOS/ffmpeg" 2>/dev/null || true

# The Rust core (libtdgui_core*.dylib, one per CPU level on x86_64; the app loads it from
# Contents/Frameworks, src/engine/tdcoreloader.cpp)
mkdir -p "${APP}/Contents/Frameworks"
for f in "${BUILD_DIR}"/core/libtdgui_core*.dylib; do
    [[ -f "${f}" ]] || die "no libtdgui_core*.dylib in ${BUILD_DIR}/core (run scripts/build.sh)"
    install -m 755 "${f}" "${APP}/Contents/Frameworks/${f##*/}"
    strip -x "${APP}/Contents/Frameworks/${f##*/}" 2>/dev/null || true
done
# ffmpeg's libx264 / libx265 (GPL build) and any other non-system library it links are copied into
# the bundle by macdeployqt below (-executable), like the app's own dependencies.
ff_libs="$(otool -L "${APP}/Contents/MacOS/ffmpeg" | tail -n +2 | awk '{print $1}' | grep -Ev '^(/usr/lib/|/System/)' || true)"
[[ -z "${ff_libs}" ]] || echo "ffmpeg links (bundled below): ${ff_libs//$'\n'/ }"

# --- 4. macdeployqt ---------------------------------------------------------------------
step "macdeployqt"
"${MACDEPLOYQT}" "${APP}" -always-overwrite -executable="${APP}/Contents/MacOS/ffmpeg" -libpath="$(brew --prefix 2>/dev/null || echo /usr/local)/lib"
# macdeployqt copies libraries reached through @rpath (e.g. Homebrew's libbrotlicommon) but can
# leave their own install name pointing into Homebrew: give those their bundle name
while IFS= read -r f; do
    id="$(otool -D "${f}" 2>/dev/null | tail -n +2)"
    if [[ "${id}" =~ ^(/opt/homebrew|/usr/local/(opt|Cellar|lib))/ ]]; then
        install_name_tool -id "@executable_path/../Frameworks/${f##*/}" "${f}" 2>/dev/null
    fi
done < <(find "${APP}/Contents/Frameworks" -type f -name '*.dylib')
# plugins macdeployqt copies whose frameworks Homebrew's Qt does not ship where it looks
# ("Cannot resolve rpath" above): unused here (no PDF images, no on-screen keyboard) and unloadable
rm -f "${APP}/Contents/PlugIns/imageformats/libqpdf.dylib"       "${APP}/Contents/PlugIns/platforminputcontexts/libqtvirtualkeyboardplugin.dylib"
# nothing may still point into Homebrew
bad=0
while IFS= read -r f; do
    if otool -L "${f}" 2>/dev/null | tail -n +2 | grep -Eq '(/opt/homebrew|/usr/local/(opt|Cellar|lib))/'; then
        echo "still linked to Homebrew: ${f}" >&2
        otool -L "${f}" | grep -E '(/opt/homebrew|/usr/local/(opt|Cellar|lib))/' >&2
        bad=1
    fi
done < <(find "${APP}" -type f \( -perm -u+x -o -name '*.dylib' -o -name '*.so' \) -exec sh -c 'file -b "$1" | grep -q Mach-O && echo "$1"' _ {} \;)
[[ "${bad}" -eq 0 ]] || die "the bundle still depends on Homebrew libraries (see above)"
# ONNX Runtime: linked as @rpath/libonnxruntime.<version>.dylib, found in Contents/Frameworks
ort="$(otool -L "${APP}/Contents/MacOS/tape-decode-gui" | awk '{print $1}' | grep -E 'libonnxruntime[^/]*\.dylib$' || true)"
if [[ -n "${ort}" ]]; then
    [[ -f "${APP}/Contents/Frameworks/${ort##*/}" ]] || die "${ort##*/} is missing from Contents/Frameworks"
    otool -l "${APP}/Contents/MacOS/tape-decode-gui" | grep -q '@executable_path/../Frameworks' ||
        [[ "${ort}" == @executable_path/../Frameworks/* ]] || die "the program does not look in Contents/Frameworks for ${ort##*/}"
    ort_doc="${BUILD_DIR}/third-party/onnxruntime"
    [[ -f "${ort_doc}/LICENSE" ]] || die "${ort_doc}/LICENSE is missing (reconfigure the build)"
    mkdir -p "${APP}/Contents/Resources/licenses/onnxruntime"
    cp "${ort_doc}/LICENSE" "${ort_doc}/ThirdPartyNotices.txt" "${APP}/Contents/Resources/licenses/onnxruntime/"
    echo "ONNX Runtime: ${ort##*/}"
else
    echo "(built without ONNX Runtime: no NN Transform 3D chroma decoder)"
fi

# --- 5. Ad-hoc signing, inside out ---------------------------------------------------------
step "codesign (ad hoc)"
while IFS= read -r f; do
    codesign --force --sign - --timestamp=none "${f}"
done < <(find "${APP}/Contents" -type f ! -path '*.framework/*' \( -name '*.dylib' -o -name '*.so' -o -path '*/MacOS/*' \) \
            -exec sh -c 'file -b "$1" | grep -q Mach-O && echo "$1"' _ {} \;)
for fw in "${APP}/Contents/Frameworks/"*.framework; do
    [[ -d "${fw}" ]] && codesign --force --sign - --timestamp=none "${fw}"
done
codesign --force --sign - --timestamp=none "${APP}"
codesign --verify --deep --strict --verbose=2 "${APP}"

# --- 6. Package ---------------------------------------------------------------------------
step "pkgbuild + productbuild"
find "${STAGE}" -name .DS_Store -delete
xattr -cr "${STAGE}" 2>/dev/null || true
export COPYFILE_DISABLE=1
pkgbuild --root "${STAGE}/app" --component-plist "${RES}/app-component.plist" \
    --identifier io.github.jonascz.tapedecodegui.app --version "${VERSION}" \
    --install-location /Applications --ownership recommended \
    "${OUT}/pkgs/tape-decode-gui-app.pkg"
cp "${RES}/resources/"*.html "${OUT}/resources/"
cp "${LICENSE_TXT}" "${OUT}/resources/license.txt"
sed -e "s/@VERSION@/${VERSION}/g" -e "s/@HOST_ARCH@/${ARCH}/g" "${RES}/distribution.xml" > "${OUT}/distribution.xml"
productbuild --distribution "${OUT}/distribution.xml" --resources "${OUT}/resources" \
    --package-path "${OUT}/pkgs" "${PKG}"

printf '\n\033[32mDone: %s\033[0m\n' "${PKG}"
echo "Not notarised: when downloaded, macOS asks for confirmation (System Settings > Privacy & Security)."
