param([string]$OutputPath)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'The .NET Framework x86 compiler is missing.' }
$source = Join-Path $PSScriptRoot 'VolvoSuite.cs'
$vehicleCatalog = Join-Path $PSScriptRoot 'VehicleCatalog.cs'
$serviceCenter = Join-Path $PSScriptRoot 'CemServiceCenterDialog.cs'
$access = Join-Path $PSScriptRoot 'SuiteAccess.cs'
$flashDialog = Join-Path $PSScriptRoot 'EspFlashDialog.cs'
$flashScript = Join-Path $PSScriptRoot 'EspFlash.ps1'
if (-not (Test-Path -LiteralPath $flashScript -PathType Leaf)) {
    throw 'The ESP flasher script is missing from the build source.'
}
$flashScriptResource = '/resource:' + $flashScript + ',VolvoSuite.EspFlash.ps1'
$firmwareDiy = Join-Path $PSScriptRoot 'DIY'
if (-not (Test-Path -LiteralPath (Join-Path $firmwareDiy 'SHA256SUMS.txt') -PathType Leaf)) {
    $firmwareDiy = Join-Path $PSScriptRoot '..\DIY'
}
$firmwareDiy = [IO.Path]::GetFullPath($firmwareDiy)
$firmwareFiles = @(
    @{ Path = 'SHA256SUMS.txt'; Resource = 'VolvoSuite.Firmware.Manifest.txt'; Hash = @('3E130FCFE061C470377326D0B6D9509FBA29ED47A6D0073896605B6D7192CE91', '2835BF7F15FDE20B206844D330ADC128A175E08BF435B4B81AFE3614FB45D8BB') },
    @{ Path = 'firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'; Resource = 'VolvoSuite.Firmware.App.bin'; Hash = '1C8ACBF3DA521E7B85C8A07E49C33ED2605CEF83A996E07AB2AD4B138BBBFF23' },
    @{ Path = 'firmware\bootloader.bin'; Resource = 'VolvoSuite.Firmware.Bootloader.bin'; Hash = 'A68A437186741DF6C069CC74A5DD14B3D180DCBF2A5FEA9F6E81186DA01FA1EF' },
    @{ Path = 'firmware\partition-table.bin'; Resource = 'VolvoSuite.Firmware.PartitionTable.bin'; Hash = '7F00B6C042A89B15B0CAC534F82ED988CAF29278FF5700B0C511EB1B5BB7C820' }
)
$firmwareResources = @()
foreach ($file in $firmwareFiles) {
    $path = Join-Path $firmwareDiy $file.Path
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw ('The verified ESP firmware resource is missing: ' + $path)
    }
    if (@($file.Hash) -notcontains (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash) {
        throw ('The verified ESP firmware resource hash changed: ' + $path)
    }
    $firmwareResources += ('/resource:' + $path + ',' + $file.Resource)
}
$monitorDialog = Join-Path $PSScriptRoot 'EspMonitorDialog.cs'
$v200Dialog = Join-Path $PSScriptRoot 'V200P2Dialog.cs'
$tumbler = Join-Path $PSScriptRoot 'PinTumblerControl.cs'
$timing = Join-Path $PSScriptRoot 'SearchTiming.cs'
$p1Dump = Join-Path $PSScriptRoot 'P1UsbDumpReceiver.cs'
$memoryReadUi = Join-Path $PSScriptRoot 'MemoryReadUi.cs'
$history = Join-Path $PSScriptRoot 'ModuleHistory.cs'
$sessionPaths = Join-Path $PSScriptRoot 'ModuleSessionPaths.cs'
$p2Archive = Join-Path $PSScriptRoot 'P2CheckpointArchive.cs'
$p2ByteOrder = Join-Path $PSScriptRoot 'P2ByteOrder.cs'
$p1Archive = Join-Path $PSScriptRoot 'P1CheckpointArchive.cs'
$p1BranchPlan = Join-Path $PSScriptRoot 'P1BranchPlan.cs'
$p1BranchProtocol = Join-Path $PSScriptRoot 'P1BranchProtocol.cs'
$confirmation = Join-Path $PSScriptRoot 'FirmwareConfirmation.cs'
$depthConfirmation = Join-Path $PSScriptRoot 'P1DepthConfirmation.cs'
$reconnectWatch = Join-Path $PSScriptRoot 'P1ReconnectWatch.cs'
$rankArchiver = Join-Path $PSScriptRoot 'P1DepthRankArchiver.cs'
$output = if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    Join-Path $PSScriptRoot 'VolvoSuite.exe'
} else {
    [IO.Path]::GetFullPath($OutputPath)
}
& $compiler /nologo /warn:4 /warnaserror+ /optimize+ /target:winexe /platform:x86 /main:VolvoSuiteProgram "/out:$output" $flashScriptResource @firmwareResources /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll /r:System.Security.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll $source $vehicleCatalog $serviceCenter $access $flashDialog $monitorDialog $v200Dialog $tumbler $timing $p1Dump $memoryReadUi $history $sessionPaths $p2Archive $p2ByteOrder $p1Archive $p1BranchPlan $p1BranchProtocol $confirmation $depthConfirmation $reconnectWatch $rankArchiver
if ($LASTEXITCODE -ne 0) { throw "Volvo Suite build failed: $LASTEXITCODE" }
if ($env:VOLVOSUITE_SIGN_ARGS -or $env:VOLVOSUITE_PFX_PATH -or $env:VOLVOSUITE_CERT_THUMBPRINT) {
    $signTool = Get-Command 'signtool.exe' -ErrorAction Stop
    $tsUrl = if ($env:VOLVOSUITE_TIMESTAMP_URL) { $env:VOLVOSUITE_TIMESTAMP_URL } else { 'http://timestamp.digicert.com' }
    $signArgs = 'sign /fd SHA256 /td SHA256 /tr "' + $tsUrl + '"'
    if ($env:VOLVOSUITE_CERT_THUMBPRINT) {
        $signArgs += ' /sha1 "' + $env:VOLVOSUITE_CERT_THUMBPRINT + '"'
    } elseif ($env:VOLVOSUITE_PFX_PATH) {
        $pfx = (Resolve-Path -LiteralPath $env:VOLVOSUITE_PFX_PATH -ErrorAction Stop).Path
        $signArgs += ' /f "' + $pfx + '"'
    }
    if ($env:VOLVOSUITE_SIGN_ARGS) { $signArgs += ' ' + $env:VOLVOSUITE_SIGN_ARGS }
    $signArgs += ' "' + $output + '"'
    $signed = Start-Process -FilePath $signTool.Source -ArgumentList $signArgs -Wait -PassThru -WindowStyle Hidden
    if ($signed.ExitCode -ne 0) { throw "Authenticode signing failed: $($signed.ExitCode)" }
    & $signTool.Source verify /pa $output
    if ($LASTEXITCODE -ne 0) { throw "Authenticode signature verification failed: $LASTEXITCODE" }
}
Write-Output $output
