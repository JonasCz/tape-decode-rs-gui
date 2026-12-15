<#
.SYNOPSIS
  Installs the MSYS2 packages and the Rust toolchain scripts\build.ps1 and scripts\package-windows.ps1 need.

.DESCRIPTION
  Runs pacman -S --needed in an existing MSYS2 installation (https://www.msys2.org) for the
  toolchain of -Arch:

    x64     UCRT64 gcc, cmake, ninja, pkgconf, nasm, ccache, Qt 6 (base, multimedia, tools), FFTW,
            libsndfile, libsamplerate, x264, x265
    arm64   CLANGARM64 clang, cmake, ninja, pkgconf, ccache and the same libraries (no gcc, no nasm)

  plus make, diffutils (ffmpeg's build) and NSIS (the x86_64 package on both: NSIS makes x86
  installers anyway). Packages already installed are left alone.

  ONNX Runtime (the NN Transform 3D chroma decoder) is Microsoft's prebuilt release pinned in
  cmake\OnnxRuntime.cmake, fetched into build\onnxruntime.

  Rust (nightly) comes from rustup (installed when missing) with the GNU-ABI toolchain that
  matches the MSYS2 environment, so Cargo links like the C++ code does:
    x64     nightly-x86_64-pc-windows-gnu
    arm64   nightly-aarch64-pc-windows-gnullvm

.PARAMETER Arch     x64 or arm64 (default: this machine's).
.PARAMETER Msys2    MSYS2 root (default C:\msys64).
.PARAMETER Refresh  Sync the package databases first (pacman -Sy). For a fresh MSYS2 (CI);
                    on an existing installation update it as a whole instead (pacman -Syu).
#>
[CmdletBinding()]
param(
    [ValidateSet('x64', 'arm64')] [string]$Arch = $(if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }),
    [string]$Msys2 = 'C:\msys64',
    [switch]$Refresh
)

$ErrorActionPreference = 'Stop'

$bash = Join-Path $Msys2 'usr\bin\bash.exe'
if (-not (Test-Path $bash)) { throw "MSYS2 not found in $Msys2 (install it from https://www.msys2.org, or pass -Msys2 <root>)" }

$libs = @('qt6-base', 'qt6-multimedia', 'qt6-svg', 'qt6-tools', 'fftw', 'libsndfile', 'libsamplerate', 'x264', 'x265')
if ($Arch -eq 'arm64') {
    $prefix = 'mingw-w64-clang-aarch64'
    $envPkgs = @('clang', 'cmake', 'ninja', 'pkgconf', 'ccache')
} else {
    $prefix = 'mingw-w64-ucrt-x86_64'
    $envPkgs = @('gcc', 'cmake', 'ninja', 'pkgconf', 'nasm', 'ccache')
}
$pkgs = @('make', 'diffutils', 'mingw-w64-ucrt-x86_64-nsis') + (($envPkgs + $libs) | ForEach-Object { "$prefix-$_" })

$op = if ($Refresh) { '-Sy' } else { '-S' }
Write-Host "pacman $op --needed $($pkgs -join ' ')"
& $bash -lc "pacman $op --needed --noconfirm $($pkgs -join ' ')"
if ($LASTEXITCODE -ne 0) { throw "pacman failed with exit code $LASTEXITCODE" }

# --- Rust ----------------------------------------------------------------------------
$cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
$env:PATH = "$cargoBin;$env:PATH"
if (-not (Get-Command rustup -ErrorAction SilentlyContinue)) {
    $hostTriple = if ($Arch -eq 'arm64') { 'aarch64-pc-windows-msvc' } else { 'x86_64-pc-windows-msvc' }
    $init = Join-Path $env:TEMP 'rustup-init.exe'
    Write-Host "Installing rustup ($hostTriple)"
    $old = $ProgressPreference
    $ProgressPreference = 'SilentlyContinue'
    try { Invoke-WebRequest -Uri "https://static.rust-lang.org/rustup/dist/$hostTriple/rustup-init.exe" -OutFile $init -UseBasicParsing }
    finally { $ProgressPreference = $old }
    & $init -y --default-toolchain none --profile minimal
    if ($LASTEXITCODE -ne 0) { throw "rustup-init failed with exit code $LASTEXITCODE" }
}
$toolchain = if ($Arch -eq 'arm64') { 'nightly-aarch64-pc-windows-gnullvm' } else { 'nightly-x86_64-pc-windows-gnu' }
Write-Host "rustup toolchain install $toolchain"
& rustup toolchain install $toolchain --profile minimal
if ($LASTEXITCODE -ne 0) { throw "rustup toolchain install $toolchain failed with exit code $LASTEXITCODE" }
& rustup run $toolchain cargo --version

# --- ONNX Runtime --------------------------------------------------------------------
# Microsoft's prebuilt release for the NN Transform 3D chroma decoder, pinned in
# cmake\OnnxRuntime.cmake and fetched into build\onnxruntime (the CMake configure step does
# the same when it is missing).
$envName = if ($Arch -eq 'arm64') { 'clangarm64' } else { 'ucrt64' }
$cmakeExe = Join-Path $Msys2 "$envName\bin\cmake.exe"
$ortPlatform = if ($Arch -eq 'arm64') { 'win-arm64' } else { 'win-x64' }
$ortScript = Join-Path (Split-Path -Parent $PSScriptRoot) 'cmake\OnnxRuntime.cmake'
if (Test-Path $cmakeExe) {
    & $cmakeExe "-DTDGUI_ONNXRUNTIME_PLATFORM=$ortPlatform" -P $ortScript
    if ($LASTEXITCODE -ne 0) { Write-Warning 'could not fetch ONNX Runtime (the configure step retries)' }
}
Write-Host 'Done.'
