param(
    [ValidateSet('Passthrough', 'Offset', 'Bridge')]
    [string] $Mode = 'Passthrough',
    [ValidateRange(-100, 100)]
    [int] $OffsetYCentimetres = 25,
    [ValidateRange(10, 180)]
    [int] $DurationSeconds = 30,
    [ValidateRange(15, 300)]
    [int] $WaitForHomeSeconds = 60,
    [ValidateRange(15, 300)]
    [int] $WaitForOpenXrSeconds = 120,
    [ValidateRange(15, 300)]
    [int] $WaitForTrackingSeconds = 120,
    [switch] $RestartExistingHome,
    [switch] $RestartPimaxRuntime,
    [switch] $WaitForOperator,
    [switch] $LaunchHome
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$layerDirectory = Join-Path $repoRoot 'artifacts\openxr\package'
$layerDll = Join-Path $layerDirectory 'PimaxLighthouseOpenXRLayer.dll'
$explicitManifest = Join-Path $layerDirectory 'XR_APILAYER_PIMAX_lighthouse_bridge.json'
$implicitManifest = Join-Path $layerDirectory 'implicit\XR_APILAYER_PIMAX_lighthouse_bridge_implicit.json'
$homePath = 'C:\Program Files\Pimax\PVRHome\PimaxHome.exe'
$pimaxRuntimePath = 'C:\Program Files\Pimax\Runtime\PiPlayService.exe'
$layerName = 'XR_APILAYER_PIMAX_lighthouse_bridge'
$registryKey = 'HKCU:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit'
$controlName = 'Local\PimaxLighthouseOpenXRControl.v1'
$controlSize = 64L

foreach ($required in @($layerDll, $explicitManifest, $implicitManifest)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required test file is missing: $required"
    }
}

if ($RestartPimaxRuntime -and (-not $RestartExistingHome -or $LaunchHome)) {
    throw '-RestartPimaxRuntime requires -RestartExistingHome and cannot be combined with -LaunchHome.'
}

$existing = Get-Process -Name 'PimaxHome', 'PimaxHome-Win64-Shipping' -ErrorAction SilentlyContinue
if ($existing -and -not $RestartExistingHome) {
    throw 'Pimax Home is already running. Disconnect Airlink before starting this bounded test.'
}
$existingIds = @($existing | ForEach-Object Id)
$existingRuntime = @(Get-Process -Name 'PiPlayService', 'pi_server', 'pi_overlay' -ErrorAction SilentlyContinue)
$existingRuntimeIds = @($existingRuntime | ForEach-Object Id)

$modeValue = switch ($Mode) { 'Offset' { 1 }; 'Bridge' { 2 }; default { 0 } }
$controlMapping = $null
$controlView = $null
$shipping = $null
$registered = $false
$hadPreviousValue = $false
$previousValue = $null
$homeLauncher = $null
$runtimeLauncher = $null
$restoreHomeAfterTest = [bool]$existing -and -not $RestartPimaxRuntime
$restoreRuntimeAfterTest = $RestartPimaxRuntime -and $existingRuntime.Count -gt 0
$layerLogDirectory = Join-Path $repoRoot 'test-artifacts\openxr-live'
$layerLogPath = Join-Path $layerLogDirectory 'pimax-openxr-layer.log'
$childEnvironment = @{
    'XR_API_LAYER_PATH' = if ($RestartPimaxRuntime) { $layerDirectory } else { $null }
    'XR_ENABLE_API_LAYERS' = if ($RestartPimaxRuntime) { $layerName } else { $null }
    'PIMAX_LIGHTHOUSE_OPENXR_LOG_PATH' = $layerLogPath
    'PIMAX_LIGHTHOUSE_OPENXR_TEST_OFFSET_Y_CM' = if (-not $WaitForOperator -and $Mode -eq 'Offset') {
        $OffsetYCentimetres.ToString([Globalization.CultureInfo]::InvariantCulture)
    } else { $null }
    'PIMAX_LIGHTHOUSE_OPENXR_USE_BRIDGE' = if (-not $WaitForOperator -and $Mode -eq 'Bridge') { '1' } else { $null }
}
$previousProcessEnvironment = @{}

function Get-NewShippingProcesses {
    @(Get-Process -Name 'PimaxHome-Win64-Shipping' -ErrorAction SilentlyContinue |
        Where-Object { $_.Id -notin $existingIds })
}

function Get-LayerProcesses {
    $matches = @()
    foreach ($process in Get-NewShippingProcesses) {
        try {
            if ($process.Modules | Where-Object {
                    $_.FileName -and
                    [IO.Path]::GetFullPath($_.FileName) -eq [IO.Path]::GetFullPath($layerDll)
                }) {
                $matches += $process
            }
        }
        catch { }
    }
    @($matches)
}

function Get-NewRuntimeProcesses {
    @(Get-Process -Name 'PiPlayService', 'pi_server', 'pi_overlay' -ErrorAction SilentlyContinue |
        Where-Object { $_.Id -notin $existingRuntimeIds })
}

function Start-TestProcess([string] $FilePath) {
    New-Item -ItemType Directory -Path $layerLogDirectory -Force | Out-Null
    Remove-Item -LiteralPath $layerLogPath -ErrorAction SilentlyContinue
    foreach ($name in $childEnvironment.Keys) {
        $previousProcessEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $childEnvironment[$name], 'Process')
    }
    try {
        return Start-Process -FilePath $FilePath -WorkingDirectory (Split-Path -Parent $FilePath) -PassThru
    }
    finally {
        foreach ($name in $childEnvironment.Keys) {
            [Environment]::SetEnvironmentVariable($name, $previousProcessEnvironment[$name], 'Process')
        }
    }
}

function Write-Control([int] $ActiveMode) {
    $sequence = $controlView.ReadUInt32(8)
    if (($sequence -band 1) -ne 0) { $sequence++ }
    $controlView.Write(8, [uint32]($sequence + 1))
    [Threading.Thread]::MemoryBarrier()
    $controlView.Write(0, [uint32]0x504C4843)
    $controlView.Write(4, [uint16]1)
    $controlView.Write(6, [uint16]64)
    $controlView.Write(12, [uint32]$ActiveMode)
    $controlView.Write(16, [int32]$OffsetYCentimetres)
    $controlView.Write(20, [uint32]0)
    $expiry = [Diagnostics.Stopwatch]::GetTimestamp() +
        [Diagnostics.Stopwatch]::Frequency * (
            $WaitForHomeSeconds + $WaitForOpenXrSeconds +
            $WaitForTrackingSeconds + $DurationSeconds + 15)
    $controlView.Write(24, [int64]$expiry)
    $controlView.Write(32, [int64][Diagnostics.Stopwatch]::Frequency)
    [Threading.Thread]::MemoryBarrier()
    $controlView.Write(8, [uint32]($sequence + 2))
}

try {
    $controlMapping = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateOrOpen(
        $controlName, $controlSize, [IO.MemoryMappedFiles.MemoryMappedFileAccess]::ReadWrite)
    $controlView = $controlMapping.CreateViewAccessor(
        0, $controlSize, [IO.MemoryMappedFiles.MemoryMappedFileAccess]::ReadWrite)
    Write-Control $(if ($WaitForOperator) { 0 } else { $modeValue })

    if (-not $RestartPimaxRuntime) {
        New-Item -ItemType Directory -Path $registryKey -Force | Out-Null
        $registryValues = Get-ItemProperty -LiteralPath $registryKey
        $previousProperty = $registryValues.PSObject.Properties[$implicitManifest]
        if ($previousProperty) {
            $previousValue = $previousProperty.Value
            $hadPreviousValue = $true
        }
        else {
            $hadPreviousValue = $false
        }
        New-ItemProperty -LiteralPath $registryKey -Name $implicitManifest -PropertyType DWord -Value 0 -Force | Out-Null
        $registered = $true
        Write-Host "READY: temporary per-user OpenXR layer registered for mode $Mode."
    }
    else {
        Write-Host "READY: explicit OpenXR layer prepared for a temporary Pimax runtime in mode $Mode."
    }
    if ($existing -and $RestartExistingHome) {
        Write-Host 'Restarting the existing Pimax Home process so it loads the temporary layer.'
        foreach ($process in $existing) {
            Stop-Process -Id $process.Id -ErrorAction SilentlyContinue
        }
    }
    if ($RestartPimaxRuntime) {
        Write-Host 'Restarting the Pimax runtime under the temporary explicit-layer environment.'
        $runtimeStopDeadline = [DateTimeOffset]::Now.AddSeconds(10)
        do {
            $runtimeProcesses = @(Get-Process -Name 'PiPlayService', 'pi_server', 'pi_overlay' -ErrorAction SilentlyContinue)
            foreach ($process in $runtimeProcesses | Sort-Object Id -Descending) {
                Stop-Process -Id $process.Id -ErrorAction SilentlyContinue
            }
            if ($runtimeProcesses.Count -gt 0) { Start-Sleep -Milliseconds 250 }
        } while ($runtimeProcesses.Count -gt 0 -and [DateTimeOffset]::Now -lt $runtimeStopDeadline)
        if (Get-Process -Name 'PiPlayService', 'pi_server', 'pi_overlay' -ErrorAction SilentlyContinue) {
            throw 'The existing Pimax runtime did not stop before the bounded deadline.'
        }
        $runtimeLauncher = Start-TestProcess $pimaxRuntimePath
        Write-Host "Connect Pimax Airlink in EVO; waiting up to $WaitForHomeSeconds seconds."
    }
    elseif ($LaunchHome) {
        Write-Host 'Launching Pimax Home under the temporary layer.'
        $homeLauncher = Start-TestProcess $homePath
    }
    else {
        Write-Host "Connect Pimax Airlink now; waiting up to $WaitForHomeSeconds seconds for Pimax Home."
    }
    $deadline = [DateTimeOffset]::Now.AddSeconds($WaitForHomeSeconds)
    while ([DateTimeOffset]::Now -lt $deadline) {
        $shipping = Get-NewShippingProcesses |
            Sort-Object StartTime | Select-Object -First 1
        if ($shipping) { break }
        Start-Sleep -Milliseconds 250
    }
    if (-not $shipping) {
        throw 'Pimax Home did not start before the bounded wait expired.'
    }

    $loaded = $null
    Write-Host "Waiting up to $WaitForOpenXrSeconds seconds for Pimax Home to initialize OpenXR."
    $moduleDeadline = [DateTimeOffset]::Now.AddSeconds($WaitForOpenXrSeconds)
    while ([DateTimeOffset]::Now -lt $moduleDeadline) {
        $layerProcesses = Get-LayerProcesses
        if ($layerProcesses.Count -gt 0) {
            $shipping = $layerProcesses | Sort-Object StartTime | Select-Object -First 1
            $loaded = $true
            break
        }
        Start-Sleep -Milliseconds 250
    }
    if (-not $loaded) {
        throw 'Pimax Home started, but the Lighthouse OpenXR layer was not loaded.'
    }

    Write-Host "PASS: layer loaded in Pimax Home PID $($shipping.Id)."
    if ($WaitForOperator -and $Mode -ne 'Passthrough') {
        Write-Host 'OPERATOR GATE: confirm the streamed Home scene is visible and animated, then press Enter.'
        [void](Read-Host)
        Write-Control $modeValue
        Write-Host "ACTIVE: $Mode mode enabled after operator confirmation."
    }
    if ($Mode -ne 'Passthrough') {
        $statusOffset = if ($Mode -eq 'Offset') { 56 } else { 60 }
        Write-Host "Waiting up to $WaitForTrackingSeconds seconds for active controller pose calls."
        $trackingDeadline = [DateTimeOffset]::Now.AddSeconds($WaitForTrackingSeconds)
        while ([DateTimeOffset]::Now -lt $trackingDeadline -and $controlView.ReadUInt32($statusOffset) -eq 0) {
            $layerProcesses = Get-LayerProcesses
            if ($layerProcesses.Count -gt 0) {
                $shipping = $layerProcesses | Sort-Object StartTime | Select-Object -First 1
            }
            Start-Sleep -Milliseconds 250
        }
        if ($controlView.ReadUInt32($statusOffset) -eq 0) {
            throw "No active controller pose calls reached $Mode mode before the bounded wait expired."
        }
        Write-Host "PASS: $Mode mode reached an active controller pose."
    }
    Write-Host "Visual test window: $DurationSeconds seconds."
    Start-Sleep -Seconds $DurationSeconds
    Write-Host ("Layer status: pid={0}, spaces={1}, left={2}, right={3}, offset={4}, bridge={5}" -f `
        $controlView.ReadUInt32(40), $controlView.ReadUInt32(44), $controlView.ReadUInt32(48), `
        $controlView.ReadUInt32(52), $controlView.ReadUInt32(56), $controlView.ReadUInt32(60))
}
finally {
    if ($controlView) {
        try { Write-Control 0 } catch { }
    }
    if ($registered) {
        if ($hadPreviousValue) {
            New-ItemProperty -LiteralPath $registryKey -Name $implicitManifest -PropertyType DWord `
                -Value $previousValue -Force | Out-Null
        }
        else {
            Remove-ItemProperty -LiteralPath $registryKey -Name $implicitManifest -ErrorAction SilentlyContinue
        }
    }
    foreach ($process in Get-NewShippingProcesses) {
        Stop-Process -Id $process.Id -ErrorAction SilentlyContinue
    }
    if ($homeLauncher -and -not $homeLauncher.HasExited) {
        Stop-Process -Id $homeLauncher.Id -ErrorAction SilentlyContinue
    }
    if ($RestartPimaxRuntime) {
        foreach ($process in Get-Process -Name 'PiPlayService', 'pi_server', 'pi_overlay' -ErrorAction SilentlyContinue) {
            Stop-Process -Id $process.Id -ErrorAction SilentlyContinue
        }
    }
    if ($controlView) { $controlView.Dispose() }
    if ($controlMapping) { $controlMapping.Dispose() }
    if ($restoreHomeAfterTest) {
        Start-Process -FilePath $homePath -WorkingDirectory (Split-Path -Parent $homePath) | Out-Null
        Write-Host 'Restored Pimax Home without the test layer.'
    }
    if ($restoreRuntimeAfterTest) {
        Start-Process -FilePath $pimaxRuntimePath -WorkingDirectory (Split-Path -Parent $pimaxRuntimePath) | Out-Null
        Write-Host 'Restored the Pimax runtime without the test layer.'
    }
}
