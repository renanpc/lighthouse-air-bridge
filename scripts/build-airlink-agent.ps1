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

$source = Join-Path $repoRoot 'headset\airlink-agent\airlink_bridge_agent.c'
$output = Join-Path $repoRoot 'headset\airlink-agent\libpimax_lighthouse_airlink_agent.so'

& $clang -shared -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers $source -llog -ldl -lm -o $output
