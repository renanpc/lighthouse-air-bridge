param(
    [string] $AndroidSdk = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { 'C:\Android\android-sdk' }),
    [string] $ApiLevel = '29'
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$clang = Join-Path $AndroidSdk "ndk\27.3.13750724\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android$ApiLevel-clang.cmd"
if (-not (Test-Path -LiteralPath $clang)) { throw "Android NDK compiler not found: $clang" }
$outputDir = Join-Path $repoRoot 'artifacts\native'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
& $clang -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers `
    (Join-Path $repoRoot 'tests\native\tracking_tests.c') -llog -ldl -lm `
    -o (Join-Path $outputDir 'tracking_tests')
if ($LASTEXITCODE -ne 0) { throw 'Native tracking tests did not compile.' }
$libsurvive = Join-Path $repoRoot 'third_party\libsurvive'
& $clang -O1 -g -DANDROID -Wall -Wextra -Werror -Wno-unused-parameter `
    "-I$libsurvive\include" "-I$libsurvive\include\libsurvive" "-I$libsurvive\src" `
    "-I$libsurvive\redist" "-I$libsurvive\libs\cnmatrix\include" "-I$libsurvive\libs\cnkalman\include" `
    (Join-Path $repoRoot 'tests\native\controller_identity_tests.c') -lm `
    -o (Join-Path $outputDir 'controller_identity_tests')
if ($LASTEXITCODE -ne 0) { throw 'Controller identity tests did not compile.' }
