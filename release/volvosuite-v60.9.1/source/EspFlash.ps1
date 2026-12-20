param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^COM[0-9]+$')]
    [string]$Port,
    [Parameter(Mandatory = $true)]
    [ValidateSet('AppOnly', 'FullFactory', 'ReplaceOtherFirmware')]
    [string]$Mode,
    [string]$PythonExe = '',
    [string]$FirmwareRoot = '',
    [switch]$BlankBoardConfirmed,
    [switch]$IsolatedNonVolvoConfirmed,
    [switch]$VerifyPackageOnly,
    [switch]$PrepareToolOnly
)

$ErrorActionPreference = 'Stop'
function Resolve-FirmwareDirectory([string]$Root) {
    $candidates = @()
    if ($Root) {
        if (-not (Test-Path -LiteralPath $Root -PathType Container)) {
            throw "Firmware root does not exist: $Root"
        }
        $candidates += (Join-Path $Root 'DIY')
        $candidates += $Root
    } else {
        $candidates += (Join-Path $PSScriptRoot 'DIY')
        $candidates += (Join-Path $PSScriptRoot '..\DIY')
        $candidates += $PSScriptRoot
    }
    foreach ($candidate in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $candidate 'firmware') -PathType Container) -and
            (Test-Path -LiteralPath (Join-Path $candidate 'SHA256SUMS.txt') -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw 'The firmware folder or its SHA256SUMS.txt is missing.'
}
$diy = Resolve-FirmwareDirectory $FirmwareRoot
$manifest = Join-Path $diy 'SHA256SUMS.txt'
$app = Join-Path $diy 'firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
$boot = Join-Path $diy 'firmware\bootloader.bin'
$partition = Join-Path $diy 'firmware\partition-table.bin'

function Expected-Hash([string]$Relative) {
    if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
        throw "Missing DIY SHA256SUMS.txt"
    }
    foreach ($line in [IO.File]::ReadAllLines($manifest)) {
        if ($line -match '^([A-Fa-f0-9]{64})\s+(.+)$' -and
            $Matches[2].Replace('\','/') -ceq $Relative) {
            return $Matches[1].ToUpperInvariant()
        }
    }
    throw "Missing SHA-256 manifest entry: $Relative"
}

function Assert-Hash([string]$File, [string]$Expected) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { throw "Missing file: $File" }
    $actual = Get-FileSha256 $File
    if ($actual -cne $Expected) { throw "SHA-256 mismatch for $File`: $actual" }
}

function Get-FileSha256([string]$File) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $input = [IO.File]::OpenRead($File)
        try {
            return [BitConverter]::ToString($sha.ComputeHash($input)).Replace('-', '')
        } finally {
            $input.Dispose()
        }
    } finally {
        $sha.Dispose()
    }
}

function New-PythonCandidate([string]$Executable, [string[]]$Prefix = @()) {
    if (-not $Executable) { return $null }
    $resolved = @(Get-Command -Name $Executable -CommandType Application -ErrorAction SilentlyContinue) |
        Select-Object -First 1
    if (-not $resolved) { return $null }
    return [pscustomobject]@{ Exe = $resolved.Source; Prefix = $Prefix }
}

function Test-PythonCommand($Candidate, [string[]]$Arguments) {
    if (-not $Candidate) { return $false }
    try {
        $previous = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $prefix = @($Candidate.Prefix)
        $output = & $Candidate.Exe @prefix @Arguments 2>&1 | Out-String
        $ok = $LASTEXITCODE -eq 0
        $ErrorActionPreference = $previous
        return $ok
    } catch {
        $ErrorActionPreference = $previous
        return $false
    }
}

function Resolve-EsptoolPython {
    $flashHome = Join-Path ([IO.Path]::Combine($env:LOCALAPPDATA,
        'VolvoSuite', 'flash-python')) 'esptool-5.7.0'
    $venvPython = Join-Path $flashHome 'Scripts\python.exe'
    $candidates = @()
    if ($PythonExe) {
        $explicit = New-PythonCandidate $PythonExe
        if (-not $explicit) { throw "Selected Python was not found: $PythonExe" }
        $candidates += $explicit
    }
    $candidates += (New-PythonCandidate $venvPython)
    if ($env:VOLVOSUITE_FLASH_PYTHON) {
        $candidates += (New-PythonCandidate $env:VOLVOSUITE_FLASH_PYTHON)
    }
    if ($env:IDF_PYTHON_ENV_PATH) {
        $candidates += (New-PythonCandidate (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'))
    }
    $candidates += (New-PythonCandidate 'py' @('-3.13'))
    $candidates += (New-PythonCandidate 'py' @('-3'))
    $candidates += (New-PythonCandidate 'python')
    $candidates += (New-PythonCandidate 'py')
    foreach ($candidate in $candidates) {
        if (Test-PythonCommand -Candidate $candidate -Arguments @('-m', 'esptool', 'version')) {
            return $candidate
        }
    }

    # The flasher owns this environment; it never installs into the user's
    # default Python or the P1 reader runtime. Prepare it before opening COM.
    $base = $null
    foreach ($candidate in $candidates) {
        if (Test-PythonCommand -Candidate $candidate -Arguments @('-c', 'import sys; assert sys.version_info >= (3, 10)')) {
            $base = $candidate
            break
        }
    }
    if (-not $base) {
        throw 'Python 3.10 or newer is required for ESP flashing. Install Python 3.13, then retry.'
    }
    if (-not (Test-Path -LiteralPath $venvPython -PathType Leaf)) {
        Write-Host 'Preparing a private ESP flashing Python environment...'
        $prefix = @($base.Prefix)
        & $base.Exe @prefix -m venv $flashHome | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Could not create the private ESP flashing Python environment.' }
    }
    Write-Host 'Installing esptool 5.7.0 into the private ESP flashing environment...'
    & $venvPython -m pip install --disable-pip-version-check --no-input --retries 1 --timeout 15 'esptool==5.7.0' | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw 'Could not install esptool 5.7.0. Check the internet connection or provide -PythonExe with esptool installed.'
    }
    $prepared = New-PythonCandidate $venvPython
    if (-not (Test-PythonCommand -Candidate $prepared -Arguments @('-m', 'esptool', 'version'))) {
        throw 'The private esptool installation did not pass its version check.'
    }
    return $prepared
}

function Invoke-Esptool([string[]]$ToolArgs) {
    $prefix = @($script:FlasherPython.Prefix)
    & $script:FlasherPython.Exe @prefix -m esptool --chip esp32s3 --port $Port --baud 115200 @ToolArgs
    if ($LASTEXITCODE -ne 0) { throw "esptool failed with exit code $LASTEXITCODE" }
}

function Get-ByteHash([byte[]]$Bytes) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-', '')
    } finally {
        $sha.Dispose()
    }
}

function Assert-ReplaceOtherFirmwareBackup([byte[]]$Flash,
                                           [string]$ExpectedPartitionHash) {
    if (-not $Flash -or $Flash.Length -ne 0x200000) {
        throw 'Replacement requires a complete 2 MB pre-flash backup.'
    }
    $part = New-Object byte[] 0xC00
    [Array]::Copy($Flash, 0x8000, $part, 0, $part.Length)
    if ((Get-ByteHash $part) -cne $ExpectedPartitionHash) {
        throw 'Existing partition table differs from the package; app-only replacement refused.'
    }
    if ($Flash[0x10000] -ne 0xE9 -or
        [BitConverter]::ToUInt32($Flash, 0x10020) -ne 2882360370) {
        throw 'No readable ESP-IDF app descriptor at 0x10000; replacement refused.'
    }
    $rawName = [Text.Encoding]::ASCII.GetString($Flash, 0x10050, 32)
    $end = $rawName.IndexOf([char]0)
    if ($end -lt 1) { throw 'Installed app project name is invalid.' }
    $project = $rawName.Substring(0, $end)
    if ($project -notmatch '^[\x20-\x7E]{1,31}$') {
        throw 'Installed app project name is not printable ASCII.'
    }
    if ($project -match '^(cem_|volvo)') {
        throw 'An unresponsive Volvo/CEM app is installed; replacement mode is refused. Use AppOnly after a live idle check.'
    }
    return $project
}

function Test-IdleP1DepthInitFault($Reply, [string]$Operation) {
    # A failed fresh checkpoint initialization can leave a sticky error in
    # status even after Stop has released TWAI and RMT. Permit an app-only
    # repair flash only when both status replies prove the worker and all
    # transports are idle. Any missing field fails closed.
    $initFaults = @(
        'p1_depth_worker_create_failed',
        'p1_depth_checkpoint_begin_failed',
        'p1_depth_checkpoint_record_invalid',
        'p1_depth_beam_clear_failed',
        'p1_depth_tree_clear_failed',
        'p1_depth_journal_begin_failed'
    )
    return $Operation -in @('status', 'p1status') -and
        $Reply.platform -ceq 'p1' -and
        $Reply.error -cin $initFaults -and
        $Reply.state -ceq 'error' -and
        $Reply.search -ceq 'idle' -and
        $Reply.depthSearchState -ceq 'error' -and
        $Reply.canReady -is [bool] -and $Reply.canReady -eq $false -and
        $Reply.rmtReady -is [bool] -and $Reply.rmtReady -eq $false -and
        $Reply.programmingMode -is [bool] -and
        $Reply.programmingMode -eq $false -and
        $Reply.PSObject.Properties.Name -ccontains 'dumpKind' -and
        $Reply.PSObject.Properties.Name -ccontains 'dumpTotal' -and
        -not $Reply.dumpKind -and [int]$Reply.dumpTotal -eq 0
}

function Read-EspReply([System.IO.Ports.SerialPort]$Serial, [string]$Operation) {
    $Serial.WriteLine('{"op":"' + $Operation + '"}')
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.ElapsedMilliseconds -lt 4000) {
        try { $line = $Serial.ReadLine() }
        catch [TimeoutException] { continue }
        if (-not $line.TrimStart().StartsWith('{')) { continue }
        try { $reply = ConvertFrom-Json -InputObject $line -ErrorAction Stop }
        catch { continue }
        if ($reply.op -eq $Operation) {
            # Older P1 firmware reports a saved depth checkpoint as a status
            # error even while idle. Preserve it and check all live idle and
            # transport fields below. A terminal fresh-init fault is allowed
            # only with explicit idle and released-transport evidence.
            $checkpointNotice = $Operation -in @('status','p1status') -and
                $reply.platform -eq 'p1' -and
                $reply.error -eq 'p1_depth_checkpoint_present'
            if ($reply.error -and -not $checkpointNotice -and
                -not (Test-IdleP1DepthInitFault $reply $Operation)) {
                throw "ESP $Operation returned: $($reply.error)"
            }
            return $reply
        }
    }
    throw [TimeoutException]::new("No $Operation response from $Port")
}

function Assert-NotRunning($Reply) {
    if ($Reply.search -eq 'running' -or $Reply.state -eq 'running' -or
        $Reply.state -eq 'searching' -or $Reply.state -eq 'stopping' -or
        $Reply.searchState -in @('starting','ranking','sweeping','stopping','running') -or
        $Reply.depthSearchState -in @('starting','ranking','sweeping','stopping') -or
        $Reply.dumpKind -or $Reply.running -eq $true -or
        $Reply.canReady -eq $true -or $Reply.rmtReady -eq $true -or
        $Reply.programmingMode -eq $true) {
        throw 'An ESP search or read is still running/stopping. Flash refused.'
    }
}

function Assert-EspIdle {
    $serial = [System.IO.Ports.SerialPort]::new($Port, 115200,
        [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
    $serial.DtrEnable = $false
    $serial.RtsEnable = $false
    $serial.NewLine = "`n"
    $serial.Encoding = [Text.Encoding]::ASCII
    $serial.ReadTimeout = 400
    $serial.WriteTimeout = 1500
    try {
        $serial.Open() # Busy/held port is always a hard stop.
        $serial.DiscardInBuffer()
        try { $status = Read-EspReply $serial 'status' }
        catch [TimeoutException] {
            if ($Mode -eq 'ReplaceOtherFirmware') {
                # A single status request can be lost while native USB CDC
                # starts. A second no-reply check is required before the
                # on-flash app descriptor is examined below.
                try { $status = Read-EspReply $serial 'status' }
                catch [TimeoutException] {
                    Write-Output 'No Volvo status after two probes; inspecting existing flash before replacement.'
                    return
                }
            } elseif ($Mode -eq 'FullFactory' -and $BlankBoardConfirmed -and
                $Port -ne 'COM14') {
                Write-Output 'No Volvo app replied; proceeding only as a confirmed blank board.'
                return
            } else {
                throw 'ESP status is unresponsive. Flash refused; COM14 requires a live idle status.'
            }
        }
        Assert-NotRunning $status
        if ($Mode -eq 'ReplaceOtherFirmware') {
            throw 'A Volvo status reply was received. Use AppOnly with the normal live idle guard.'
        }
        if ($Mode -eq 'FullFactory') {
            throw 'An installed Volvo app responded. Full factory flash is for a blank board only; use App Only.'
        }
        if ($status.platform -eq 'p2') {
            $p2 = Read-EspReply $serial 'p2status'
            Assert-NotRunning $p2
            if ($p2.autoResume -eq $true) {
                throw 'P2 auto-resume is armed. Stop and disarm before flashing.'
            }
        } elseif ($status.platform -eq 'p1') {
            $p1 = Read-EspReply $serial 'p1status'
            Assert-NotRunning $p1
            if ($p1.dumpKind -or [int]$p1.dumpTotal -gt 0) {
                throw 'A P1 memory read is active. Stop safely before flashing.'
            }
        } elseif ($status.platform -eq 'p3') {
            if ($status.armed -eq $true) {
                throw 'P3 auto-resume is armed. Stop and disarm before flashing.'
            }
            $e2 = Read-EspReply $serial 'e2status'
            Assert-NotRunning $e2
        } else {
            throw 'ESP platform is unknown. Flash guard cannot verify idle state.'
        }
        Write-Output "Live ESP idle guard passed on $Port."
    } finally {
        $serial.Dispose()
    }
}

$appHash = Expected-Hash 'firmware/ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
$bootHash = Expected-Hash 'firmware/bootloader.bin'
$partitionHash = Expected-Hash 'firmware/partition-table.bin'
Assert-Hash $app $appHash
Assert-Hash $boot $bootHash
Assert-Hash $partition $partitionHash
$appLength = (Get-Item -LiteralPath $app).Length
if ($appLength -lt 1 -or $appLength -gt 1048576) { throw 'Invalid app image size' }
if ((Get-Item -LiteralPath $partition).Length -ne 3072) { throw 'Invalid partition-table image size' }
if ((Get-Item -LiteralPath $boot).Length -gt 32768) { throw 'Invalid bootloader image size' }
Write-Output "Verified packaged firmware SHA-256: $appHash"
if ($VerifyPackageOnly) {
    Write-Output 'SUCCESS: packaged firmware hashes and lengths verified.'
    exit 0
}
$script:FlasherPython = Resolve-EsptoolPython
Write-Output "ESP flashing tool ready: $($script:FlasherPython.Exe)"
if ($PrepareToolOnly) {
    Write-Output 'SUCCESS: firmware package and esptool verified without opening a COM port.'
    exit 0
}
if ($Mode -eq 'ReplaceOtherFirmware' -and -not $IsolatedNonVolvoConfirmed) {
    throw 'Replacement requires -IsolatedNonVolvoConfirmed: CEM power off, CANH/CANL disconnected, and this is not a Volvo firmware session.'
}
Assert-EspIdle

$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$backupDir = Join-Path ([IO.Path]::Combine($env:LOCALAPPDATA, 'VolvoSuite', 'flash-backups')) $stamp
New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
Write-Output "Private readback/backup directory: $backupDir"

if ($Mode -eq 'AppOnly') {
    $partBefore = Join-Path $backupDir 'partition_before.bin'
    $appA = Join-Path $backupDir 'app_before_a.bin'
    $appB = Join-Path $backupDir 'app_before_b.bin'
    $nvs = Join-Path $backupDir 'nvs_before.bin'
    Write-Output 'Reading existing partition table...'
    Invoke-Esptool -ToolArgs @('read_flash', '0x8000', '0xC00', $partBefore)
    Assert-Hash $partBefore $partitionHash
    Write-Output 'Backing up existing app twice...'
    Invoke-Esptool -ToolArgs @('read_flash', '0x10000', '0x100000', $appA)
    Invoke-Esptool -ToolArgs @('read_flash', '0x10000', '0x100000', $appB)
    if ((Get-Item -LiteralPath $appA).Length -ne 1048576 -or
        (Get-Item -LiteralPath $appB).Length -ne 1048576) {
        throw 'App backup length mismatch'
    }
    $oldHash = Get-FileSha256 $appA
    Assert-Hash $appB $oldHash
    Write-Output 'Backing up NVS without changing it...'
    Invoke-Esptool -ToolArgs @('read_flash', '0x9000', '0x6000', $nvs)
    if ((Get-Item -LiteralPath $nvs).Length -ne 24576) {
        throw 'NVS backup length mismatch'
    }
    Write-Output "Existing app backup SHA-256: $oldHash"
    Write-Output 'Writing app only at 0x10000...'
    Invoke-Esptool -ToolArgs @('--after', 'hard_reset', 'write_flash', '0x10000', $app)
} elseif ($Mode -eq 'ReplaceOtherFirmware') {
    # A third-party app cannot answer Volvo idle status. This separate path
    # never erases NVS, never falls through to FullFactory, and refuses an
    # unresponsive Volvo app or a different partition layout.
    $identity = (Invoke-Esptool -ToolArgs @('flash-id')) -join "`n"
    if ($identity -notmatch 'Chip type:\s*ESP32-S3|Chip is ESP32-S3') {
        throw 'Replacement requires an identified ESP32-S3 chip.'
    }
    $security = (Invoke-Esptool -ToolArgs @('get-security-info')) -join "`n"
    if ($security -notmatch '(?im)^\s*Secure Boot:\s*Disabled\s*$' -or
        $security -notmatch '(?im)^\s*Flash Encryption:\s*Disabled\s*$') {
        throw 'Secure boot or flash encryption is enabled or could not be verified; replacement refused.'
    }
    $fullBefore = Join-Path $backupDir 'full_2MB_before.bin'
    Write-Output 'Backing up the existing first 2 MB of flash before replacement...'
    Invoke-Esptool -ToolArgs @('read-flash', '0x0', '0x200000', $fullBefore)
    if ((Get-Item -LiteralPath $fullBefore).Length -ne 2097152) {
        throw 'Incomplete pre-flash backup; replacement refused.'
    }
    $oldProject = Assert-ReplaceOtherFirmwareBackup ([IO.File]::ReadAllBytes($fullBefore)) $partitionHash
    $backupHash = Get-FileSha256 $fullBefore
    Write-Output "Backed up existing app '$oldProject' and NVS: $fullBefore"
    Write-Output "Full backup SHA-256: $backupHash"
    Write-Output 'Writing replacement app only at 0x10000...'
    Invoke-Esptool -ToolArgs @('--after', 'hard-reset', 'write-flash', '0x10000', $app)
} else {
    Write-Output 'Writing bootloader, partition table, and app to factory board...'
    Invoke-Esptool -ToolArgs @('--after', 'hard_reset', 'write_flash', '--flash_mode', 'dio',
        '--flash_freq', '80m', '--flash_size', '2MB', '0x0', $boot,
        '0x8000', $partition, '0x10000', $app)
}

Write-Output 'Reading the flashed images back...'
$appAfter = Join-Path $backupDir 'app_after.bin'
Invoke-Esptool -ToolArgs @('read_flash', '0x10000', ('0x{0:X}' -f $appLength), $appAfter)
if ((Get-Item -LiteralPath $appAfter).Length -ne $appLength) { throw 'App readback length mismatch' }
Assert-Hash $appAfter $appHash
if ($Mode -eq 'FullFactory') {
    $bootAfter = Join-Path $backupDir 'bootloader_after.bin'
    $partAfter = Join-Path $backupDir 'partition_after.bin'
    Invoke-Esptool -ToolArgs @('read_flash', '0x0', ('0x{0:X}' -f (Get-Item -LiteralPath $boot).Length), $bootAfter)
    Invoke-Esptool -ToolArgs @('read_flash', '0x8000', '0xC00', $partAfter)
    Assert-Hash $bootAfter $bootHash
    Assert-Hash $partAfter $partitionHash
}
Write-Output "SUCCESS: $Mode firmware readback SHA-256 verified."
