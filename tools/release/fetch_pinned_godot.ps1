# Download the pinned patched Godot 4.7.2 Windows GUI runtime (EAWR fork build, third_party/godot/README.md) for the
# player and debug archives. The zip is checked against its SHA-512 pin (the fork release's SHA512-SUMS.txt);
# tools/release/package_release.py then checks the extracted exe's own SHA-256 and `--version`. Writes only the
# GUI exe (never the console companion) to <Out>\ and prints its path.
# -Console also fetches the console companion (pinned the same way) beside it: the rig/preview/perf engine folder
# (engine guard, tools/engine_pins.json): fetch_pinned_godot.ps1 -Console -Out out\godot-eawr
# On the PC that starts the rig runs a new pin goes into a folder of its own, never over an older engine, because
# branches with the older pin still need that one: -Out <folder of the patched engines>\rig-engine-<commit, 9 digits>.
# tools/rig/RigCommon.ps1 (Get-RigLocalEngineDir) finds it there by the label of the pin.
param([string]$Out = "out/godot-runtime", [switch]$Console)

$ErrorActionPreference = "Stop"
$release = "https://github.com/Thom-Ernst/godot/releases/download/eawr-4.7.2-b664db561"
$name = "Godot_v4.7.2-stable_win64.exe"      # the exe inside the zip, and the name the player folder keeps
$asset = "Godot_v4.7.2-stable-eawr-b664db561_win64.exe.zip"
$sha512 = "0efd0db65eff0a57540133d625979380ae42d7b965cacdf580005e31d55a3ccba4c83cfac4ff2d6688019676f41c09ec94d62456bd0dcafccc01b0ab3678adbd"

New-Item -ItemType Directory -Force -Path $Out | Out-Null
function Get-PinnedAsset([string]$asset, [string]$sha512, [string]$name) {
    $zip = Join-Path $Out $asset
    if (-not (Test-Path -LiteralPath $zip)) { Invoke-WebRequest "$release/$asset" -OutFile $zip }
    $actual = (Get-FileHash -LiteralPath $zip -Algorithm SHA512).Hash.ToLowerInvariant()
    if ($actual -ne $sha512) { throw "SHA-512 mismatch for ${asset}: $actual" }
    $extract = Join-Path $Out "extract"
    Remove-Item -LiteralPath $extract -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force
    $exe = Join-Path $Out $name
    Copy-Item -LiteralPath (Join-Path $extract $name) -Destination $exe -Force
    Remove-Item -LiteralPath $extract -Recurse -Force
    (Resolve-Path -LiteralPath $exe).Path
}
$gui = Get-PinnedAsset $asset $sha512 $name
if ($Console) {
    $null = Get-PinnedAsset "Godot_v4.7.2-stable-eawr-b664db561_win64_console.exe.zip" "a0747d8b92f86cf9ab95b238b26899b2913b50170fc1b49957d488dbe6965b771c86e9d06179f8c0e157a80499b9f41c4a0b821529aaf471e663b090d025faf2" "Godot_v4.7.2-stable_win64_console.exe"
}
$gui
