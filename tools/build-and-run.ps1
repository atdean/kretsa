# Build the disc image in WSL, then boot it in Mednafen. This is what CLion's
# "Kretsa (Mednafen)" run configuration runs; it also works from any PowerShell:
#   powershell -ExecutionPolicy Bypass -File tools\build-and-run.ps1
param(
    [string]$Preset = 'saturn-debug',
    [string]$Distro = 'Ubuntu',
    [switch]$BuildOnly
)
$root = Split-Path $PSScriptRoot -Parent

Write-Host "Building Kretsa ($Preset)..."
$build = "test -f ~/.yaul.env && . ~/.yaul.env; cmake --preset $Preset > /tmp/kretsa-configure.log || { cat /tmp/kretsa-configure.log; exit 1; }; cmake --build --preset $Preset"
wsl.exe -d $Distro --cd $root -- bash -c $build
if ($LASTEXITCODE -ne 0) {
    Write-Host "Build failed (exit code $LASTEXITCODE); not starting Mednafen."
    exit $LASTEXITCODE
}
if ($BuildOnly) { exit 0 }

Write-Host 'Starting Mednafen. Close its window to finish the run.'
wsl.exe -d $Distro --cd $root -- bash tools/run-mednafen.sh "cmake-build-$Preset/kretsa.cue"
exit $LASTEXITCODE
