param(
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release')]
    [string] $Configuration = 'RelWithDebInfo',
    [string] $LoaderPath
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$source = Join-Path $repoRoot 'src\OpenXrLayer'
$build = Join-Path $repoRoot 'artifacts\openxr\build'
$package = Join-Path $repoRoot 'artifacts\openxr\package'
$implicitPackage = Join-Path $package 'implicit'

& cmake -S $source -B $build -A x64
if ($LASTEXITCODE -ne 0) { throw 'OpenXR layer configure failed.' }
& cmake --build $build --config $Configuration
if ($LASTEXITCODE -ne 0) { throw 'OpenXR layer build failed.' }
& ctest --test-dir $build -C $Configuration --output-on-failure
if ($LASTEXITCODE -ne 0) { throw 'OpenXR layer tests failed.' }

New-Item -ItemType Directory -Path $package -Force | Out-Null
New-Item -ItemType Directory -Path $implicitPackage -Force | Out-Null
Remove-Item -LiteralPath (Join-Path $package 'XR_APILAYER_PIMAX_lighthouse_bridge_implicit.json') `
    -ErrorAction SilentlyContinue
Copy-Item -LiteralPath (Join-Path $build "$Configuration\PimaxLighthouseOpenXRLayer.dll") -Destination $package
Copy-Item -LiteralPath (Join-Path $source 'XR_APILAYER_PIMAX_lighthouse_bridge.json') -Destination $package
Copy-Item -LiteralPath (Join-Path $source 'XR_APILAYER_PIMAX_lighthouse_bridge_implicit.json') -Destination $implicitPackage
Get-FileHash -LiteralPath (Join-Path $package 'PimaxLighthouseOpenXRLayer.dll') -Algorithm SHA256

if ($LoaderPath) {
    $smoke = Join-Path $build "$Configuration\openxr_loader_smoke.exe"
    & $smoke $LoaderPath $package
    if ($LASTEXITCODE -ne 0) { throw 'OpenXR loader smoke test failed.' }
}
