param(
    [string] $AndroidSdk = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { 'C:\Android\android-sdk' }),
    [string] $ApiLevel = '29'
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$toolchainRoot = Join-Path $AndroidSdk 'ndk\27.3.13750724\toolchains\llvm\prebuilt\windows-x86_64\bin'
$clang = Join-Path $toolchainRoot "aarch64-linux-android$ApiLevel-clang.cmd"

if (-not (Test-Path -LiteralPath $clang)) {
    throw "Android NDK compiler not found: $clang"
}

$outputDir = Join-Path $repoRoot 'artifacts\native'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null

$libsurvive = Join-Path $repoRoot 'third_party\libsurvive'
$libusb = Join-Path $repoRoot 'third_party\libusb'
$jniLibs = Join-Path $repoRoot 'headset\app\src\main\jniLibs\arm64-v8a'
$testSource = Join-Path $repoRoot 'tests\native\usb_lifecycle_tests.c'
$output = Join-Path $outputDir 'usb_lifecycle_radio_tests'

& $clang -O1 -g -DANDROID -DBUILD_LH1_SUPPORT -DNOZLIB -DSURVIVE_LIBUSB_NO_DIR -Werror -Wno-switch `
    "-I$($libsurvive)\src" `
    "-I$($libsurvive)\include" `
    "-I$($libsurvive)\include\libsurvive" `
    "-I$($libsurvive)\redist" `
    "-I$($libsurvive)\libs\cnmatrix\include" `
    "-I$($libsurvive)\libs\cnkalman\include" `
    "-I$($libusb)\libusb" `
    $testSource `
    "-L$jniLibs" -lsurvive '-lusb1.0' -llog -lm -ldl `
    -o $output
if ($LASTEXITCODE -ne 0) { throw 'Native USB tests did not compile.' }
