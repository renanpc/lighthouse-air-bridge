$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$desktopProject = Join-Path $repoRoot 'src\PimaxBridge.Desktop\PimaxBridge.Desktop.csproj'
$smokeProject = Join-Path $repoRoot 'tests\PimaxBridge.Desktop.SmokeTests\PimaxBridge.Desktop.SmokeTests.csproj'

dotnet build $desktopProject --configuration Release
dotnet run --project $smokeProject --configuration Release
