param([string] $AndroidSdk = 'C:\Android\android-sdk')
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$clang = Join-Path $AndroidSdk 'ndk\27.3.13750724\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android29-clang.cmd'
$outputDir = Join-Path $repoRoot 'artifacts\native'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
& $clang -shared -fPIC -O2 -Wall -Wextra -Werror `
    (Join-Path $repoRoot 'headset\airlink-agent\airlink_upload_probe.c') -llog -ldl `
    -o (Join-Path $outputDir 'libpimax_airlink_upload_probe.so')
if ($LASTEXITCODE -ne 0) { throw 'Upload probe build failed.' }
& $clang -O1 -g -Wall -Wextra -Werror `
    (Join-Path $repoRoot 'tests\native\upload_probe_tests.c') -llog -ldl `
    -o (Join-Path $outputDir 'upload_probe_tests')
if ($LASTEXITCODE -ne 0) { throw 'Upload probe test build failed.' }
