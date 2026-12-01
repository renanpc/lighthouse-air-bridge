param(
    [ValidateSet('Debug', 'Release')]
    [string] $Configuration = 'Debug',
    [string] $JavaHome = $(if (Test-Path -LiteralPath 'C:\Program Files\Java\jdk-17') { 'C:\Program Files\Java\jdk-17' } else { $env:JAVA_HOME })
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$headsetRoot = Join-Path $repoRoot 'headset'

if ($JavaHome) {
    $javaBin = Join-Path $JavaHome 'bin'
    if (-not (Test-Path -LiteralPath (Join-Path $javaBin 'java.exe'))) {
        throw "JDK not found: $JavaHome"
    }
    $env:JAVA_HOME = $JavaHome
    $env:Path = "$javaBin;$env:Path"
}

if (-not $env:ANDROID_HOME -and (Test-Path -LiteralPath 'C:\Android\android-sdk')) {
    $env:ANDROID_HOME = 'C:\Android\android-sdk'
}

if (-not $env:ANDROID_SDK_ROOT -and $env:ANDROID_HOME) {
    $env:ANDROID_SDK_ROOT = $env:ANDROID_HOME
}

$gradlew = Join-Path $headsetRoot 'gradlew.bat'
if (Test-Path -LiteralPath $gradlew) {
    $gradleCommand = $gradlew
} else {
    $gradleCommand = 'gradle'
}

Push-Location $headsetRoot
try {
    & $gradleCommand --no-daemon ":app:assemble$Configuration"
    if ($LASTEXITCODE -ne 0) { throw 'Headset build failed.' }
} finally {
    Pop-Location
}
