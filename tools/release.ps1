# Builds the firmware and the signed APK for the version in VERSION and publishes them as a
# GitHub release, which is where the app looks for updates (for itself and for the device).
#
# Usage: bump VERSION, commit and push, then run  .\tools\release.ps1
# Needs: PlatformIO, the Android toolchain in %USERPROFILE%\Android, gh logged in,
#        android\release.keystore + android\keystore.properties.

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content "$root\VERSION" -Raw).Trim()
$dist = "$root\dist"
New-Item -ItemType Directory -Force $dist | Out-Null

Push-Location "$root\firmware"
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run
if ($LASTEXITCODE -ne 0) { throw "Firmware build failed" }
Pop-Location
Copy-Item "$root\firmware\.pio\build\esp32dev\firmware.bin" "$dist\firmware.bin" -Force

$env:JAVA_HOME = "$env:USERPROFILE\Android\jdk-17"
Push-Location "$root\android"
& .\gradlew.bat assembleRelease --console=plain
if ($LASTEXITCODE -ne 0) { throw "App build failed" }
Pop-Location
Copy-Item "$root\android\app\build\outputs\apk\release\app-release.apk" "$dist\pc-monitor.apk" -Force

# The device checks the firmware against this hash; the app reads it from the release.
$sha = (Get-FileHash "$dist\firmware.bin" -Algorithm SHA256).Hash.ToLower()
$notes = "PC Monitor $version`n`nfirmware-sha256: $sha"
gh release create "v$version" "$dist\pc-monitor.apk" "$dist\firmware.bin" --title "v$version" --notes $notes
if ($LASTEXITCODE -ne 0) { throw "gh release failed" }
Write-Host "Released v$version"
