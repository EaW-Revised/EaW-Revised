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
$release = "https://github.com/Thom-Ernst/godot/releases/download/eawr-4.7.2-b6a872469"
$name = "Godot_v4.7.2-stable_win64.exe"      # the exe inside the zip, and the name the player folder keeps
$asset = "Godot_v4.7.2-stable-eawr-b6a872469_win64.exe.zip"
$sha512 = "1f14afc0feb42cd9e623647281113113e550ea4ce274c8a221eb209a2285dacbf8e92b6650d4d4ecfaa124a324ac33abf746c39b49fad386a80fb552a75b173f"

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
    $null = Get-PinnedAsset "Godot_v4.7.2-stable-eawr-b6a872469_win64_console.exe.zip" "7e4c761a1d2f1c9d66d8c230c0caa7f3b0010681178a7bacf82ee6ab8a88fca3fd4453ba4090572da30d4e0fe4e0f2ea2a7981cc931628611d0a8899c8a2d59f" "Godot_v4.7.2-stable_win64_console.exe"
}
$gui
