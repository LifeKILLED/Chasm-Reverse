# Copies build results and runtime dependencies into the "run" folder,
# which is the working directory used by launch.json / the "Run game" task.
#
# run/
#   PanzerChasm.exe   - built executable (Debug or Release, depending on last build)
#   PanzerChasm.pdb   - debug symbols (if present)
#   SDL2.dll          - SDL2 runtime
#   shaders/          - GLSL shaders (required by the game)
#   PanzerChasm.cfg   - default settings (created once, not overwritten)

$ErrorActionPreference = "Stop"

$root      = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)   # workspace root
$buildDir  = Join-Path $root "build"
$runDir    = Join-Path $root "run"
$sdl2Dir   = "D:\SDL2-2.32.10"

if (-not (Test-Path (Join-Path $buildDir "PanzerChasm.exe"))) {
	Write-Error "build\PanzerChasm.exe not found. Run the build task first."
	exit 1
}

New-Item -ItemType Directory -Force -Path $runDir | Out-Null

Copy-Item (Join-Path $buildDir "PanzerChasm.exe") $runDir -Force
Write-Host "Copied PanzerChasm.exe"

if (Test-Path (Join-Path $buildDir "PanzerChasm.pdb")) {
	Copy-Item (Join-Path $buildDir "PanzerChasm.pdb") $runDir -Force
	Write-Host "Copied PanzerChasm.pdb"
}

Copy-Item (Join-Path $sdl2Dir "lib\x64\SDL2.dll") $runDir -Force
Write-Host "Copied SDL2.dll"

Copy-Item (Join-Path $root "shaders") $runDir -Recurse -Force
Write-Host "Copied shaders\"

$cfg = Join-Path $runDir "PanzerChasm.cfg"
if (-not (Test-Path $cfg)) {
	Copy-Item (Join-Path $root "default_PanzerChasm.cfg") $cfg
	Write-Host "Created run\PanzerChasm.cfg from default settings"
}

Write-Host "Runtime files are ready in run\"