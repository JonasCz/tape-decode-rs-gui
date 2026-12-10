# scripts/deploy-build-windows.ps1
#
# Makes the build-tree program (build\<platform>\cmake\src\tape-decode-gui.exe) runnable by
# double-click: Qt's plugins (windeployqt) and every MSYS2 runtime DLL it needs (FFTW, libsndfile,
# ...) are copied next to it, as package-windows.ps1 does for the installer. build.ps1 calls it.
#
# Usage: scripts\deploy-build-windows.ps1 -BuildDir <cmake build dir> -EnvBin <msys2 env bin dir> [-Config Release]
param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][string]$EnvBin,
    [string]$Config = 'Release'
)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $BuildDir 'src'
$exe = Join-Path $dir 'tape-decode-gui.exe'
if (-not (Test-Path $exe)) { throw "$exe not found" }

$deployqt = @('windeployqt6.exe', 'windeployqt.exe') | ForEach-Object { Join-Path $EnvBin $_ } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $deployqt) { throw "windeployqt not found in $EnvBin (pacman -S qt6-tools)" }
$env:PATH = "$EnvBin;$env:PATH"
$mode = if ($Config -eq 'Debug') { '--debug' } else { '--release' }
& $deployqt $mode --no-translations --dir $dir $exe | Out-Null
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE" }
# The tests run this program with QT_QPA_PLATFORM=offscreen (tests\app\CMakeLists.txt); windeployqt
# deploys only qwindows, and without the plugin Qt stops at a modal "no Qt platform plugin" dialog.
$offscreen = Join-Path $EnvBin '..\share\qt6\plugins\platforms\qoffscreen.dll'
if (Test-Path $offscreen) { Copy-Item $offscreen (Join-Path $dir 'platforms') }

$objdump = @('objdump.exe', 'llvm-objdump.exe') | ForEach-Object { Join-Path $EnvBin $_ } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $objdump) { throw "objdump.exe not found in $EnvBin" }
$have = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
Get-ChildItem $dir -Recurse -Filter *.dll | ForEach-Object { [void]$have.Add($_.Name) }
$queue = New-Object 'System.Collections.Generic.Queue[string]'
Get-ChildItem $dir -Recurse -File | Where-Object { $_.Extension -in '.exe', '.dll' } |
    ForEach-Object { $queue.Enqueue($_.FullName) }
$copied = 0
while ($queue.Count -gt 0) {
    $f = $queue.Dequeue()
    foreach ($line in (& $objdump -p $f 2>$null)) {
        if ($line -notmatch 'DLL Name:\s*(\S+)') { continue }
        $name = $Matches[1]
        if ($have.Contains($name)) { continue }
        $src = Join-Path $EnvBin $name
        if (Test-Path $src) {
            Copy-Item $src $dir
            [void]$have.Add($name)
            $queue.Enqueue((Join-Path $dir $name))
            $copied++
        }
    }
}
Write-Host "deployed Qt plugins and $copied MSYS2 runtime DLLs next to $exe"
