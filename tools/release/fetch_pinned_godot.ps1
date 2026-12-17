# Download the pinned patched Godot 4.7.2 Windows GUI runtime (EAWR fork build, third_party/godot/README.md) for the
# player and debug archives. The zip is checked against its SHA-512 pin (the fork release's SHA512-SUMS.txt);
# tools/release/package_release.py then checks the extracted exe's own SHA-256 and `--version`. Writes only the
# GUI exe (never the console companion) to <Out>\ and prints its path.
# -Console also fetches the console companion (pinned the same way) beside it: the rig/preview/perf engine folder
# (engine guard, tools/engine_pins.json): fetch_pinned_godot.ps1 -Console -Out out\godot-eawr
param([string]$Out = "out/godot-runtime", [switch]$Console)

$ErrorActionPreference = "Stop"
$release = "https://github.com/Thom-Ernst/godot/releases/download/eawr-4.7.2-25ce7fc62"
$name = "Godot_v4.7.2-stable_win64.exe"      # the exe inside the zip, and the name the player folder keeps
$asset = "Godot_v4.7.2-stable-eawr-25ce7fc62_win64.exe.zip"
$sha512 = "475aa5c4629f6605b2a480e1dd36957b4ae8b2fd91b190194372ccbc56a707a65844fd6dbb42e9ce11647c69c8d1ef95bbfe9d880c7626d41cc537cd5ddaac0f"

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
    $null = Get-PinnedAsset "Godot_v4.7.2-stable-eawr-25ce7fc62_win64_console.exe.zip" "023022b31e6fd287f377d735a993c3f6be07b9324ceaad9ac31d932b6e6edeb3a9e7753fc3ca3c64240e906cbccb2ee7cd0f407027a54a90f4bb9fee003423f0" "Godot_v4.7.2-stable_win64_console.exe"
}
$gui
