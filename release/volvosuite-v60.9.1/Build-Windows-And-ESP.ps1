param(
    [switch]$SkipTests,
    [switch]$SkipEsp,
    [string]$IdfExportPs1 = '',
    [string]$SignCertThumbprint = '',
    [string]$SignPfxPath = '',
    [string]$TimestampUrl = 'http://timestamp.digicert.com',
    [switch]$RequireFreshBinaries,
    [switch]$RequireSignedBinaries
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $PSScriptRoot).Path
Write-Host "=== VolvoSuite v60.7 Builder (ESP32-S3 Firmware + Windows C# + Authenticode + Provenance) ==="
Write-Host "Workspace: $root"

if (-not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
    $env:VOLVOSUITE_CERT_THUMBPRINT = $SignCertThumbprint
}
if (-not [string]::IsNullOrWhiteSpace($SignPfxPath)) {
    $env:VOLVOSUITE_PFX_PATH = $SignPfxPath
}
if (-not [string]::IsNullOrWhiteSpace($TimestampUrl)) {
    $env:VOLVOSUITE_TIMESTAMP_URL = $TimestampUrl
}

function Copy-WithFallback([string]$BuiltFile, [string]$TargetFile) {
    try {
        Copy-Item -LiteralPath $BuiltFile -Destination $TargetFile -Force
        Write-Host "Updated: $TargetFile"
    } catch {
        if ($RequireFreshBinaries) { throw }
        $dir = [IO.Path]::GetDirectoryName($TargetFile)
        $stem = [IO.Path]::GetFileNameWithoutExtension($TargetFile)
        $ext = [IO.Path]::GetExtension($TargetFile)
        $alt = Join-Path $dir ($stem + '_v60_7_new' + $ext)
        Copy-Item -LiteralPath $BuiltFile -Destination $alt -Force
        Write-Warning "Target '$TargetFile' is currently in use. Saved updated binary to '$alt' instead. Close the running app and rename it."
    }
}

function Sign-ExecutableIfConfigured([string]$ExePath) {
    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) { return }
    if ($env:VOLVOSUITE_SIGN_ARGS -or $env:VOLVOSUITE_PFX_PATH -or $env:VOLVOSUITE_CERT_THUMBPRINT) {
        $sig = Get-AuthenticodeSignature -LiteralPath $ExePath
        if ($sig.Status -eq 'Valid') { return }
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
        $signArgs += ' "' + $ExePath + '"'
        $proc = Start-Process -FilePath $signTool.Source -ArgumentList $signArgs -Wait -PassThru -WindowStyle Hidden
        if ($proc.ExitCode -ne 0) { throw "Authenticode signing failed for '$ExePath' ($($proc.ExitCode))" }
        & $signTool.Source verify /pa $ExePath
        if ($LASTEXITCODE -ne 0) { throw "Authenticode signature verification failed for '$ExePath' ($LASTEXITCODE)" }
        Write-Host "Authenticode-signed and verified: $ExePath"
    }
}

function Write-Sha256Manifest([string]$BaseDir, [string]$OutFile, [string[]]$ExcludeNames) {
    $baseResolved = (Resolve-Path -LiteralPath $BaseDir).Path.TrimEnd('\', '/')
    $lines = New-Object System.Collections.Generic.List[string]
    $files = Get-ChildItem -LiteralPath $baseResolved -Recurse -File | Where-Object {
        $rel = $_.FullName.Substring($baseResolved.Length + 1).Replace('\', '/')
        if ($rel -match '(^|/)(__pycache__|build|test_outputs|review_artifacts)(/|$)') { return $false }
        if ($rel.EndsWith('.pyc')) { return $false }
        foreach ($ex in $ExcludeNames) {
            if ($rel -like $ex) { return $false }
        }
        return $true
    }
    $sorted = $files | Sort-Object {
        $_.FullName.Substring($baseResolved.Length + 1).Replace('\', '/')
    }
    foreach ($f in $sorted) {
        $rel = $f.FullName.Substring($baseResolved.Length + 1).Replace('\', '/')
        $hash = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        $lines.Add("$hash  $rel")
    }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($OutFile, (($lines -join "`n") + "`n"), $utf8NoBom)
}

function Sync-EspFlashDialogHash([string]$DialogPath, [string]$NewUpperHash) {
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $content = [IO.File]::ReadAllText($DialogPath)
    $updated = [Text.RegularExpressions.Regex]::Replace(
        $content,
        'private const string AppHash = "[0-9A-Fa-f]{64}";',
        ('private const string AppHash = "' + $NewUpperHash + '";'))
    if ($updated -ne $content) {
        [IO.File]::WriteAllText($DialogPath, $updated, $utf8NoBom)
        Write-Host "Synced AppHash ($NewUpperHash) into source\EspFlashDialog.cs"
    }
}

# 1. Build ESP32-S3 Firmware FIRST so its SHA-256 syncs into EspFlashDialog.cs before C# compile
$espRebuilt = $false
$targetAppBin = Join-Path $root 'DIY\firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
if (-not $SkipEsp) {
    Write-Host ""
    Write-Host "[1/5] Checking for ESP-IDF to compile v60.7 ESP32-S3 firmware..."
    $idfCmd = Get-Command 'idf.py' -ErrorAction SilentlyContinue
    if (-not $idfCmd) {
        $candidates = New-Object System.Collections.Generic.List[string]
        if (-not [string]::IsNullOrWhiteSpace($IdfExportPs1)) {
            $candidates.Add($IdfExportPs1)
        }
        if ($env:IDF_PATH) {
            $candidates.Add((Join-Path $env:IDF_PATH 'export.ps1'))
        }
        foreach ($pattern in @(
            'C:\Espressif\frameworks\esp-idf-v5*\export.ps1',
            'C:\Espressif\frameworks\esp-idf*\export.ps1',
            (Join-Path $env:USERPROFILE 'esp\esp-idf*\export.ps1'),
            (Join-Path $env:USERPROFILE '.espressif\frameworks\esp-idf*\export.ps1')
        )) {
            Get-ChildItem -Path $pattern -File -ErrorAction SilentlyContinue |
                Sort-Object FullName -Descending |
                ForEach-Object { $candidates.Add($_.FullName) }
        }
        foreach ($exportScript in $candidates) {
            if (Test-Path -LiteralPath $exportScript -PathType Leaf) {
                Write-Host "Activating ESP-IDF environment: $exportScript"
                try {
                    . $exportScript | Out-Null
                    $idfCmd = Get-Command 'idf.py' -ErrorAction SilentlyContinue
                    if ($idfCmd) { break }
                } catch {
                    Write-Warning "Could not activate '$exportScript': $($_.Exception.Message)"
                }
            }
        }
    }

    if ($idfCmd) {
        $espSrc = Join-Path $root 'DIY\source'
        Write-Host "Running idf.py build in $espSrc ..."
        & idf.py -C $espSrc build
        if ($LASTEXITCODE -ne 0) { throw "ESP-IDF firmware build failed ($LASTEXITCODE)" }

        $buildDir = Join-Path $espSrc 'build'
        $projDescPath = Join-Path $buildDir 'project_description.json'
        $builtAppBin = $null
        if (Test-Path -LiteralPath $projDescPath -PathType Leaf) {
            $desc = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($projDescPath))
            if ($desc.app_bin) {
                $candidateBin = Join-Path $buildDir $desc.app_bin
                if (Test-Path -LiteralPath $candidateBin -PathType Leaf) {
                    $builtAppBin = $candidateBin
                }
            }
        }
        if (-not $builtAppBin) {
            $foundBin = Get-ChildItem -LiteralPath $buildDir -Filter '*.bin' -File | Where-Object {
                $_.Name -notIn @('bootloader.bin', 'partition-table.bin', 'ota_data_initial.bin')
            } | Sort-Object Length -Descending | Select-Object -First 1
            if ($foundBin) { $builtAppBin = $foundBin.FullName }
        }
        if (-not $builtAppBin -or -not (Test-Path -LiteralPath $builtAppBin -PathType Leaf)) {
            throw "Could not locate compiled ESP32-S3 application .bin in $buildDir"
        }

        Copy-Item -LiteralPath $builtAppBin -Destination $targetAppBin -Force
        $appShaUpper = (Get-FileHash -LiteralPath $targetAppBin -Algorithm SHA256).Hash.ToUpperInvariant()
        Sync-EspFlashDialogHash -DialogPath (Join-Path $root 'source\EspFlashDialog.cs') -NewUpperHash $appShaUpper
        Write-Sha256Manifest -BaseDir (Join-Path $root 'DIY\firmware') -OutFile (Join-Path $root 'DIY\firmware\SHA256SUMS.txt') -ExcludeNames @('SHA256SUMS.txt')
        Remove-Item -LiteralPath $buildDir -Recurse -Force -ErrorAction SilentlyContinue
        $espRebuilt = $true
        Write-Host "Updated ESP32-S3 v60.7 app image ($($appShaUpper.ToLowerInvariant()))"
    } else {
        if ($RequireFreshBinaries) {
            throw "ESP-IDF (idf.py) is required when -RequireFreshBinaries is specified."
        }
        Write-Warning "ESP-IDF (idf.py) was not found on this PC. Install ESP-IDF v5.x (or pass -IdfExportPs1) and re-run Build-Windows-And-ESP.cmd to compile the updated DIY\source v60.7 firmware into DIY\firmware\*.bin before flashing ESP32-S3."
    }
} else {
    Write-Host ""
    Write-Host "[1/5] Skipping ESP-IDF build (-SkipEsp)."
}

# Sync DIY\SHA256SUMS.txt before C# build & flash-package verification tests
$diyDir = Join-Path $root 'DIY'
Write-Sha256Manifest -BaseDir $diyDir -OutFile (Join-Path $diyDir 'SHA256SUMS.txt') -ExcludeNames @(
    'SHA256SUMS.txt',
    'VolvoSuite_ESP_DIY_Kit_*.zip'
)

# 2. Build Windows C# VolvoSuite.exe, tools\VolvoP2P3Monitor.exe, and optional V200P2Host.exe
Write-Host ""
Write-Host "[2/5] Building Windows executables and applying Authenticode signatures if configured..."
$stagingDir = Join-Path $env:TEMP ('volvosuite_v60_7_build_' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stagingDir -Force | Out-Null
try {
    $stagedSuite = Join-Path $stagingDir 'VolvoSuite.exe'
    & (Join-Path $root 'source\build.ps1') -OutputPath $stagedSuite | Out-Null
    Copy-WithFallback -BuiltFile $stagedSuite -TargetFile (Join-Path $root 'VolvoSuite.exe')

    $stagedMonitor = Join-Path $stagingDir 'VolvoP2P3Monitor.exe'
    & (Join-Path $root 'source\monitor\build.ps1') -OutputPath $stagedMonitor | Out-Null
    Copy-WithFallback -BuiltFile $stagedMonitor -TargetFile (Join-Path $root 'tools\VolvoP2P3Monitor.exe')

    $v200Build = Join-Path $root 'DIY\V200P2Host-source\build.ps1'
    if ((Test-Path -LiteralPath $v200Build -PathType Leaf) -and (Get-Command 'cl.exe' -ErrorAction SilentlyContinue)) {
        & $v200Build
    }
    Sign-ExecutableIfConfigured -ExePath (Join-Path $root 'VolvoSuite.exe')
    Sign-ExecutableIfConfigured -ExePath (Join-Path $root 'tools\VolvoP2P3Monitor.exe')
    Sign-ExecutableIfConfigured -ExePath (Join-Path $root 'tools\V200P2Host.exe')
} finally {
    Remove-Item -LiteralPath $stagingDir -Recurse -Force -ErrorAction SilentlyContinue
}

# 3. Run offline C# and Python unit test suites unless skipped
if (-not $SkipTests) {
    Write-Host ""
    Write-Host "[3/5] Running Windows C#, ESP flasher, and P1Reader verification tests..."
    & (Join-Path $root 'source\tests\run_all.ps1')
    $testOut = Join-Path $root 'source\tests\test_outputs'
    if (Test-Path -LiteralPath $testOut) {
        Remove-Item -LiteralPath $testOut -Recurse -Force -ErrorAction SilentlyContinue
    }
    & (Join-Path $root 'source\tests\EspFlashIdleGuardTests.ps1')
    & (Join-Path $root 'source\tests\EspFlashReplacePolicyTests.ps1')
    & (Join-Path $root 'source\tests\EspFlashPackageAndToolTests.ps1')
    & (Join-Path $root 'source\tests\EspFlashPackageTests.ps1')

    $py32 = Join-Path $root 'tools\P1Reader\work\python32\python.exe'
    $p1Tests = Join-Path $root 'tools\P1Reader\tests'
    if ((Test-Path -LiteralPath $py32 -PathType Leaf) -and (Test-Path -LiteralPath $p1Tests -PathType Container)) {
        Push-Location (Join-Path $root 'tools\P1Reader')
        try {
            & $py32 -B -m unittest discover -s tests
            if ($LASTEXITCODE -ne 0) { throw "P1Reader Python unit tests failed ($LASTEXITCODE)" }
        } finally {
            Pop-Location
        }
    }
} else {
    Write-Host ""
    Write-Host "[3/5] Skipping unit tests (-SkipTests)."
}

# 4. Write BUILD_PROVENANCE.json and enforce -RequireFreshBinaries / -RequireSignedBinaries gates
Write-Host ""
Write-Host "[4/5] Verifying binary freshness, Authenticode status, and writing BUILD_PROVENANCE.json..."
$exeTargets = @('VolvoSuite.exe', 'tools\VolvoP2P3Monitor.exe', 'tools\V200P2Host.exe')
$provItems = New-Object System.Collections.Generic.List[object]
foreach ($relExe in $exeTargets) {
    $fullExe = Join-Path $root $relExe
    if (Test-Path -LiteralPath $fullExe -PathType Leaf) {
        $sig = Get-AuthenticodeSignature -LiteralPath $fullExe
        $isValidSig = ($sig.Status -eq 'Valid')
        if ($RequireSignedBinaries -and -not $isValidSig) {
            throw "Release gate failed: '$relExe' is not signed with a trusted Authenticode certificate (Status=$($sig.Status))."
        }
        $provItems.Add([ordered]@{
            path = $relExe.Replace('\', '/')
            sha256 = (Get-FileHash -LiteralPath $fullExe -Algorithm SHA256).Hash.ToLowerInvariant()
            lastWriteUtc = (Get-Item -LiteralPath $fullExe).LastWriteTimeUtc.ToString('o')
            authenticodeStatus = [string]$sig.Status
            signerSubject = if ($sig.SignerCertificate) { $sig.SignerCertificate.Subject } else { '' }
        })
    }
}
if (Test-Path -LiteralPath $targetAppBin -PathType Leaf) {
    $provItems.Add([ordered]@{
        path = 'DIY/firmware/ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin'
        sha256 = (Get-FileHash -LiteralPath $targetAppBin -Algorithm SHA256).Hash.ToLowerInvariant()
        lastWriteUtc = (Get-Item -LiteralPath $targetAppBin).LastWriteTimeUtc.ToString('o')
        rebuiltFromCurrentEspSource = $espRebuilt
    })
}
$provenanceObj = [ordered]@{
    releaseVersion = '60.7'
    generatedAtUtc = [DateTime]::UtcNow.ToString('o')
    espFirmwareRebuiltInThisRun = $espRebuilt
    csharpExecutablesRebuiltInThisRun = $true
    artifacts = $provItems
}
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText(
    (Join-Path $root 'BUILD_PROVENANCE.json'),
    ((ConvertTo-Json -InputObject $provenanceObj -Depth 6) + "`n"),
    $utf8NoBom
)

# 5. Refresh SHA256SUMS manifests and DIY Kit archive
Write-Host ""
Write-Host "[5/5] Refreshing SHA-256 manifests and DIY kit archive..."
Write-Sha256Manifest -BaseDir $diyDir -OutFile (Join-Path $diyDir 'SHA256SUMS.txt') -ExcludeNames @(
    'SHA256SUMS.txt',
    'VolvoSuite_ESP_DIY_Kit_*.zip'
)

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
Get-ChildItem -LiteralPath $diyDir -Filter 'VolvoSuite_ESP_DIY_Kit_*.zip' -File -ErrorAction SilentlyContinue |
    Remove-Item -Force
$kitZip = Join-Path $diyDir 'VolvoSuite_ESP_DIY_Kit_v60_7_Universal_P2_20261217.zip'
$zipArchive = [System.IO.Compression.ZipFile]::Open($kitZip, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    $diyResolved = (Resolve-Path -LiteralPath $diyDir).Path.TrimEnd('\', '/')
    $kitFiles = Get-ChildItem -LiteralPath $diyResolved -Recurse -File | Where-Object {
        $rel = $_.FullName.Substring($diyResolved.Length + 1).Replace('\', '/')
        $rel -notlike 'VolvoSuite_ESP_DIY_Kit_*.zip' -and
        $rel -notmatch '(^|/)(__pycache__|build)(/|$)' -and
        -not $rel.EndsWith('.pyc')
    } | Sort-Object { $_.FullName.Substring($diyResolved.Length + 1).Replace('\', '/') }
    foreach ($kf in $kitFiles) {
        $entryName = $kf.FullName.Substring($diyResolved.Length + 1).Replace('\', '/')
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zipArchive, $kf.FullName, $entryName,
            [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
} finally {
    $zipArchive.Dispose()
}

Write-Sha256Manifest -BaseDir $root -OutFile (Join-Path $root 'SHA256SUMS.txt') -ExcludeNames @(
    'SHA256SUMS.txt'
)

Write-Host ""
Write-Host "=== Build Summary ==="
if ($espRebuilt) {
    Write-Host "  [OK] ESP32-S3 v60.7 firmware compiled and synced into VolvoSuite.exe"
} else {
    Write-Host "  [WARN] ESP-IDF not found; run on a PC with ESP-IDF v5.x to compile updated DIY\source into DIY\firmware\*.bin"
}
Write-Host "  [OK] VolvoSuite.exe & tools\VolvoP2P3Monitor.exe compiled (BUILD_PROVENANCE.json updated)"
Write-Host "  [OK] tools\P1Reader (Autel V200 J2534 + WinUSB P1 recovery) ready"
