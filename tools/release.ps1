# Builds the firmware and the signed APK for the version in VERSION and publishes them as a
# GitHub release, which is where the app looks for updates (for itself and for the device).
#
# Usage: bump VERSION, commit and push, then run  .\tools\release.ps1
#        .\tools\release.ps1 -NoPublish   builds and checks everything into dist\ without releasing
# Needs: PlatformIO, the Android toolchain in %USERPROFILE%\Android, gh logged in,
#        android\release.keystore + android\keystore.properties.

param([switch]$NoPublish)

# Not "Stop": compilers write warnings to stderr, which Windows PowerShell would then treat as a
# failure. Every step is checked by its exit code instead.
$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content "$root\VERSION" -Raw).Trim()
$dist = "$root\dist"
New-Item -ItemType Directory -Force $dist | Out-Null

Push-Location "$root\firmware"
# The "release" environment leaves wifi_config.h out: the file published here is public.
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e release
if ($LASTEXITCODE -ne 0) { throw "Firmware build failed" }
Pop-Location
Copy-Item "$root\firmware\.pio\build\release\firmware.bin" "$dist\firmware.bin" -Force

# Belt and braces: refuse to publish if any value from wifi_config.h is inside the image.
$secrets = "$root\firmware\src\wifi_config.h"
if (Test-Path $secrets) {
    $image = [System.Text.Encoding]::GetEncoding(28591).GetString([System.IO.File]::ReadAllBytes("$dist\firmware.bin"))
    foreach ($match in [regex]::Matches((Get-Content $secrets -Raw), '(?m)^\s*#define\s+(\w+)\s+"([^"]{6,})"')) {
        if ($image.Contains($match.Groups[2].Value)) { throw "firmware.bin contains $($match.Groups[1].Value) from wifi_config.h" }
    }
}

$env:JAVA_HOME = "$env:USERPROFILE\Android\jdk-17"
Push-Location "$root\android"
& .\gradlew.bat assembleRelease --console=plain
if ($LASTEXITCODE -ne 0) { throw "App build failed" }
Pop-Location
Copy-Item "$root\android\app\build\outputs\apk\release\app-release.apk" "$dist\pc-monitor.apk" -Force

# The device checks the firmware against this hash; the app reads it from the release.
$sha = (Get-FileHash "$dist\firmware.bin" -Algorithm SHA256).Hash.ToLower()
$notes = "PC Monitor $version`n`nfirmware-sha256: $sha"
if ($NoPublish) { Write-Host "Built v$version into $dist (not published)"; exit 0 }
gh release create "v$version" "$dist\pc-monitor.apk" "$dist\firmware.bin" --title "v$version" --notes $notes
if ($LASTEXITCODE -ne 0) { throw "gh release failed" }
Write-Host "Released v$version"
