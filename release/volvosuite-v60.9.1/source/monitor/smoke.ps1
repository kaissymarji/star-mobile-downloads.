param([string]$ScreenshotPath, [string]$P2DiagnosticScreenshotPath,
      [string]$AutoScreenshotPath, [string]$P3ScreenshotPath,
      [string]$P1ScreenshotPath,
      [string]$RetestScreenshotPath)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Web.Extensions

$assemblyPath = Join-Path $PSScriptRoot 'VolvoP2P3Monitor.exe'
if (-not (Test-Path -LiteralPath $assemblyPath)) { throw 'Build VolvoP2P3Monitor.exe first.' }
$assembly = [System.Reflection.Assembly]::LoadFile($assemblyPath)
$formType = $assembly.GetType('VolvoP3Monitor.MonitorForm', $true)
$form = [Activator]::CreateInstance($formType, $true)
$flags = [System.Reflection.BindingFlags]'NonPublic,Instance'
$json = New-Object System.Web.Script.Serialization.JavaScriptSerializer
# A never-opened serial object exercises button state without touching any COM port.
$fakePort = New-Object System.IO.Ports.SerialPort('COM999')
$formType.GetField('port', $flags).SetValue($form, $fakePort)
$form.Show()
$form.Refresh()

function Invoke-Monitor($name, $data) {
    $method = $formType.GetMethod($name, $flags)
    if ($null -eq $method) { throw "Missing method $name" }
    $record = $json.Deserialize($data, [System.Collections.Generic.Dictionary[string,object]])
    if ($name -eq 'ApplyStatus' -and $record['platform'] -eq 'p2') {
        # Current firmware echoes an offered profile while idle and the saved
        # checkpoint mode/order on every status. Keep the older status cases
        # below focused on their original UI assertions.
        if (-not $record.ContainsKey('connMode')) {
            $record['connMode'] = $formType.GetField(
                'p2ConnectionMode', $flags).GetValue($form)
        }
        if (-not $record.ContainsKey('profileSchema')) {
            $record['profileSchema'] = 8
            $record['rankProfile'] = 'standard'
            $record['profileId'] = 'P2-COMBINED-S4'
            $record['profileFingerprint'] = 12345
        }
        if ($record['profileSchema'] -eq 8 -and
            -not $record.ContainsKey('freshProfileSchema')) {
            $record['freshProfileSchema'] = 8
            $record['freshProfileId'] = 'P2-COMBINED-S4'
            $record['freshProfileFingerprint'] = 54321
        }
        if ($record.ContainsKey('checkpoint') -and $record['checkpoint']) {
            if (-not $record.ContainsKey('checkpointConnMode')) {
                $record['checkpointConnMode'] = $record['connMode']
            }
            if (-not $record.ContainsKey('checkpointShuffle')) {
                $record['checkpointShuffle'] = @(3,1,5,0,2,4)
                $record['checkpointShuffleSource'] = 'default'
            }
        }
    }
    $method.Invoke($form, @($record)) | Out-Null
}
function Field($name) {
    $field = $formType.GetField($name, $flags)
    if ($null -eq $field) { throw "Missing field $name" }
    return $field.GetValue($form)
}
function Check($condition, $message) {
    if (-not $condition) { throw $message }
}

try {
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"state":"ready","armed":false,"storageReady":true,"part":34567891,"cemType":"CEM-P2","identified":true,"canReady":true,"search":"blocked","error":""}'
    Check (-not (Field 'pinShortcutButton').Visible) 'P3 PIN shortcut remained visible in P2 mode.'
    Check ((Field 'p2PartValue').Text -eq '34567891') 'P2 part number was reformatted or lost.'
    Check ((Field 'p2IntroValue').Text -match 'variant label; Custom order changes PIN search') 'P2 variant label was confused with the active byte order.'
    Check ((Field 'p2ShuffleChoice').Items[1] -match 'changes search order') 'Custom P2 selector does not explain its effect.'
    Check ((Field 'p2IntroValue').Text -match 'L/H variant not reported') 'Neutral P2 identification was misrepresented as detected L/H.'
    Check ((Field 'p2StateValue').Text -match 'Verified') 'P2 identity was not shown.'
    Check ((Field 'p2BusValue').Text -match 'Search blocked') 'P2 search guard is missing.'
    Check (-not (Field 'p2StartButton').Enabled) 'Blocked firmware enabled P2 Start.'
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"state":"ready","storageReady":true,"part":34567891,"cemType":"CEM-P2","identified":true,"canReady":true,"search":"blocked","p2Shuffle":[3,1,5,0,2,4],"shuffleSource":"default","byteOrder":"3,1,5,0,2,4","error":""}'
    Check ((Field 'p2ShuffleConfirmedValue').Text -match 'ESP default: 3,1,5,0,2,4') 'Confirmed ESP P2 byte order was not rendered.'
    (Field 'p2ShuffleChoice').SelectedIndex = 1
    Check ((Field 'p2ShuffleInput').Enabled) 'Manual P2 byte-order input is unavailable while idle.'
    Check ((Field 'p2ShuffleConfirmedValue').Text -match 'ESP default') 'Pending UI selection replaced the confirmed firmware byte order.'
    (Field 'p2ShuffleChoice').SelectedIndex = 0
    if ($P2DiagnosticScreenshotPath) {
        $form.Show()
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($P2DiagnosticScreenshotPath)
        }
        finally { $bitmap.Dispose() }
    }

    Invoke-Monitor 'ApplyP2Result' '{"proto":1,"op":"p2timing","platform":"p2","identified":true,"part":34567891,"attempted":16,"paired":16,"captured":16,"valid":16,"minNs":80000,"medianNs":85000,"maxNs":90000,"busErrors":0,"search":"blocked","error":""}'
    Check ((Field 'p2TimingValue').Text -match '16/16') 'P2 timing counts were not shown.'
    Check ((Field 'p2TimingValue').Text -match '85.0') 'P2 timing units were not converted to microseconds.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"bench","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":12345,"checkpointConnMode":"bench","checkpointResumable":true,"checkpointShuffle":[3,1,5,0,2,4],"checkpointShuffleSource":"default","autoResumeRequiresConfirmation":true,"state":"resume_required","armed":false,"storageReady":true,"part":34567891,"identified":true,"canReady":false,"search":"idle","checkpoint":true,"hasPin":false,"moduleLabel":"CEMH-000005462510","phase":1,"position":2,"round":3,"attempts":2500,"bruteIndex":0,"bruteTotal":0,"rate":0,"elapsedSec":0,"error":""}'
    Check ((Field 'p2ModuleInput').TextLength -eq 0) 'Saved P2 label was copied into the fresh-start field.'
    Check ((Field 'p2ResumeButton').Enabled) 'P2 Resume is unavailable at a saved checkpoint.'
    Check ((Field 'p2RankProfileConfirmedValue').Text -match 'LEGACY STANDARD') 'Legacy P2 ranking policy is not labelled.'
    Check ((Field 'p2SearchResultValue').Text -match 'same-CEM confirmation.*Resume') 'Automatic resume confirmation notice is missing.'
    Check ((Field 'p2SearchResultValue').Text -match 'earlier B2 ranking policy') 'Legacy depth-three ranking policy was misrepresented as revised.'
    Check ((Field 'p2SearchResultValue').Text -match 'Update ESP firmware before Start or Start fresh') 'Missing legacy fresh-start firmware guidance.'
    Check (-not (Field 'p2FreshButton').Enabled) 'Old schema-seven firmware enabled Start fresh before FRAM could be protected.'
    Check (-not (Field 'p2StartButton').Enabled) 'P2 Start could overwrite a checkpoint.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"bench","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":12345,"freshProfileSchema":8,"freshProfileId":"P2-COMBINED-S4","freshProfileFingerprint":54321,"checkpointConnMode":"bench","checkpointResumable":true,"state":"resume_required","storageReady":true,"part":34567891,"identified":true,"search":"idle","checkpoint":true,"hasPin":false,"moduleLabel":"CEMH-000005462510","phase":1,"error":""}'
    Check ((Field 'p2ResumeButton').Enabled) 'New firmware lost legacy checkpoint Resume.'
    Check ((Field 'p2FreshButton').Enabled) 'New firmware cannot start fresh after archiving a legacy checkpoint.'
    Check ((Field 'p2SearchResultValue').Text -notmatch 'Update ESP firmware') 'Fresh schema-eight capability was ignored.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"bench","profileSchema":8,"rankProfile":"standard","profileId":"P2-COMBINED-S4","profileFingerprint":54321,"checkpointResumable":false,"state":"ready","storageReady":true,"part":34567891,"identified":true,"canReady":true,"search":"idle","checkpoint":false,"hasPin":false,"phase":0,"attempts":0,"error":""}'
    Check ((Field 'p2RankProfileConfirmedValue').Text -match 'ESP profile: STANDARD' -and
        (Field 'p2RankProfileConfirmedValue').Text -notmatch 'LEGACY') 'Fresh P2 profile did not confirm schema eight.'
    Check ((Field 'p2StartButton').Enabled) 'A newly identified P2 CEM with a blank label cannot start fresh.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"bench","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":12345,"checkpointConnMode":"bench","checkpointResumable":true,"state":"searching","armed":false,"storageReady":true,"part":34567891,"identified":true,"canReady":true,"search":"running","checkpoint":true,"hasPin":false,"moduleLabel":"CEMH-000005462510","phase":2,"position":3,"round":7,"attempts":125000,"bruteIndex":500,"bruteTotal":1000,"rate":120,"elapsedSec":3600,"totalElapsedSec":3600,"elapsedKnown":true,"error":""}'
    Check ((Field 'p2SearchStopButton').Enabled) 'Running P2 search cannot be stopped.'
    Check (-not (Field 'p2ResumeButton').Enabled) 'Running P2 search allowed Resume.'
    Check ((Field 'p2SearchProgress').Value -eq 5000) 'P2 brute progress was calculated incorrectly.'
    Check ((Field 'p2SearchRateValue').Text -match 'Total Elapsed: 1h 00m 00s') 'P2 total elapsed time was not shown.'
    Check ((Field 'p2SearchRateValue').Text -match 'ETA to PIN: .*midpoint.*max') 'P2 midpoint/max ETA was not shown.'
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"obd2","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":67890,"checkpointConnMode":"obd2","checkpointResumable":true,"state":"searching","storageReady":true,"part":34567891,"identified":true,"canReady":true,"search":"running","checkpoint":true,"moduleLabel":"CEMH-000005462510","phase":2,"brutePacing":"turbo","p2Pacing":"turbo","pacingRequested":"auto","pacingControl":"auto","attempts":125000,"bruteIndex":500,"bruteTotal":1000,"rate":120,"totalElapsedSec":3600,"elapsedKnown":true,"error":""}'
    Check ((Field 'p2ConnectionChoice').SelectedIndex -eq 1) 'P2 OBD2 mode selection did not follow ESP status.'
    Check ((Field 'p2PacingBadgeValue').Text -match '^AUTO.*TURBO$') 'P2 active pacing badge is wrong.'
    Check ((Field 'p2PacingApplyButton').Enabled) 'P2 live pacing selector is unavailable during search.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"obd2","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":67890,"checkpointConnMode":"obd2","checkpointResumable":true,"checkpointShuffle":[3,1,5,0,2,4],"checkpointShuffleSource":"default","state":"error","storageReady":true,"part":34567891,"identified":false,"canReady":false,"search":"idle","checkpoint":true,"hasPin":false,"moduleLabel":"CEMH-000005462510","phase":2,"position":3,"round":7,"attempts":125000,"savedAttempts":124900,"bruteIndex":500,"bruteTotal":1000,"rate":0,"elapsedSec":3600,"result":"transport_error","error":"transport_error"}'
    Check ((Field 'p2ResumeButton').Enabled) 'P2 Resume is disabled after a recoverable transport error.'
    Check ((Field 'p2SearchRateValue').Text -match '124,900') 'Durable savedAttempts count was not shown.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"obd2","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":67890,"freshProfileSchema":8,"freshProfileId":"P2-COMBINED-S4","freshProfileFingerprint":54321,"checkpointConnMode":"obd2","checkpointResumable":false,"state":"complete","storageReady":true,"part":34567891,"identified":true,"canReady":false,"search":"idle","checkpoint":true,"hasPin":false,"moduleLabel":"CEMH-000005462510","phase":4,"position":3,"round":7,"attempts":125500,"bruteIndex":1000,"bruteTotal":1000,"rate":0,"elapsedSec":3900,"error":""}'
    Check ((Field 'p2FreshButton').Enabled) 'Completed nonverified checkpoint cannot be restarted.'
    Check (-not (Field 'p2ResumeButton').Enabled) 'Completed checkpoint incorrectly allows Resume.'
    Check ((Field 'p2SearchResultValue').Text -match 'Selected ranked prefixes' -and
        (Field 'p2SearchResultValue').Text -match 'without a verified PIN') 'Completed search result was misrepresented.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p2status","platform":"p2","platformSelected":true,"connMode":"obd2","profileSchema":7,"rankProfile":"standard","profileId":"P2-COMBINED-S3","profileFingerprint":67890,"freshProfileSchema":8,"freshProfileId":"P2-COMBINED-S4","freshProfileFingerprint":54321,"checkpointConnMode":"obd2","checkpointResumable":false,"state":"found","armed":false,"storageReady":true,"part":34567891,"identified":true,"canReady":false,"search":"verified","checkpoint":true,"hasPin":true,"moduleLabel":"CEMH-000005462510","phase":4,"position":3,"round":7,"attempts":125500,"savedAttempts":125500,"bruteIndex":1000,"bruteTotal":1000,"rate":0,"elapsedSec":3900,"totalElapsedSec":3900,"elapsedKnown":true,"pacingRequested":"auto","pacingControl":"auto","p2Pacing":"turbo","error":""}'
    Check ((Field 'p2SearchRateValue').Text -match 'PIN FOUND in 1h 05m 00s') 'P2 found elapsed time did not freeze.'
    Check ((Field 'p2RevealButton').Enabled) 'Firmware-reported P2 result has no reveal control.'
    Check ((Field 'p2FreshButton').Enabled) 'Verified checkpoint cannot enter the archive-before-reset workflow.'
    Check ((Field 'p2SearchResultValue').Text -match 'Saved verified PIN from a completed search' -and
        (Field 'p2SearchResultValue').Text -match 'connected CEM has not been rechecked' -and
        (Field 'p2SearchResultValue').Text -notmatch '^PIN verified on the connected CEM') 'P2 saved result was mislabeled as live validated.'

    if ($ScreenshotPath) {
        $tabs = (Field 'p2Group').Controls | Where-Object { $_ -is [System.Windows.Forms.TabControl] } | Select-Object -First 1
        $tabs.SelectedIndex = 1
        $form.Show()
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($ScreenshotPath)
        }
        finally { $bitmap.Dispose() }
    }

    $buildCommand = $formType.GetMethod('BuildCommand', [System.Reflection.BindingFlags]'NonPublic,Static')
    $resumeJson = $buildCommand.Invoke($null, @('p2resume', $null, 'CEMH-000005462510', $true))
    Check ($resumeJson.Length -lt 64) 'P2 resume JSON exceeds firmware command buffer.'
    $resumeRecord = $json.Deserialize($resumeJson, [System.Collections.Generic.Dictionary[string,object]])
    Check ($resumeRecord['op'] -eq 'p2resume' -and $resumeRecord['module'] -eq 'CEMH-000005462510' -and $resumeRecord['confirm'] -eq $true) 'P2 resume command fields are wrong.'

    $replyCheck = $formType.GetMethod('StatusReplyComplete', [System.Reflection.BindingFlags]'NonPublic,Static')
    $validAuto = $json.Deserialize('{"platform":"auto","state":"waiting_wake","auto":{"state":"waiting_wake","armed":false}}', [System.Collections.Generic.Dictionary[string,object]])
    $invalidAuto = $json.Deserialize('{"platform":"auto","state":"waiting_wake"}', [System.Collections.Generic.Dictionary[string,object]])
    $validP3 = $json.Deserialize('{"platform":"p3","state":"stopped","storageReady":true,"next":100}', [System.Collections.Generic.Dictionary[string,object]])
    Check ($replyCheck.Invoke($null, @($validAuto))) 'Complete AUTO status was rejected by serial parser.'
    Check (-not $replyCheck.Invoke($null, @($invalidAuto))) 'Incomplete AUTO status was accepted by serial parser.'
    Check ($replyCheck.Invoke($null, @($validP3))) 'Existing P3 status was rejected by serial parser.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":false,"vin":"","state":"stopped","next":822671,"inFlight":-1,"hasPin":false,"armed":false,"storageReady":true,"mode":"fast","modeRequested":"fast","i2cHz":400000,"error":""}'
    Check ((Field 'countValue').Text -match '822,671') 'Saved P3 progress was not shown.'
    Check ((Field 'modeValue').Text -match 'Fast') 'P3 Fast mode was not shown.'
    Check (-not (Field 'turboModeButton').Visible) 'Turbo appeared without firmware capability.'
    Check ((Field 'selectP3Button').Enabled) 'First-boot P3 selection was disabled.'
    Check (-not (Field 'armButton').Enabled) 'P3 Arm was enabled before platform selection.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"","state":"stopped","next":822671,"inFlight":-1,"hasPin":false,"armed":false,"storageReady":true,"mode":"fast","modeRequested":"fast","i2cHz":400000,"error":""}'
    Check ((Field 'armButton').Enabled) 'P3 Arm was not enabled after platform selection.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"stopped","next":97518,"durableNext":97504,"inFlight":-1,"hasPin":false,"armed":true,"storageReady":true,"mode":"fast","modeRequested":"fast","turboCapable":true,"checkpointWindow":16,"replayMax":16,"replayCount":0,"i2cHz":400000,"error":""}'
    Check ((Field 'turboModeButton').Visible) 'Firmware-supported Turbo mode was hidden.'
    Check ((Field 'turboModeButton').Enabled) 'Turbo button was not available while stopped.'
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"searching","next":97520,"durableNext":97504,"inFlight":-1,"hasPin":false,"armed":true,"storageReady":true,"mode":"turbo","modeRequested":"turbo","turboCapable":true,"checkpointWindow":16,"replayMax":16,"replayCount":2,"p3Rate":1200,"totalElapsedSec":4567,"elapsedKnown":true,"batchFrames":2,"i2cHz":400000,"error":""}'
    Check ((Field 'rateValue').Text -match '1,200/s') 'Firmware measured P3 rate was not shown.'
    Check ((Field 'rateValue').Text -match '1h 16m 07s') 'P3 total elapsed time was not shown.'
    Check ((Field 'etaValue').Text -match '.*/.*') 'P3 midpoint/max ETA was not shown.'
    Check ((Field 'rateValue').Text -match 'N=2') 'P3 CAN batch size was not shown.'
    Check ((Field 'noteValue').Text -match '97,504.*97,520.*16') 'Turbo durable/live checkpoint window was not shown.'
    Check (-not (Field 'turboModeButton').Enabled) 'Turbo mode could be changed during search.'
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"searching","next":97520,"hasPin":false,"armed":true,"storageReady":true,"mode":"fast","modeRequested":"fast","p3PacingRequested":"auto","p3Rate":1200,"totalElapsedSec":4567,"elapsedKnown":true,"error":""}'
    Check ((Field 'p3PacingChoice').SelectedIndex -eq 0) 'P3 Auto/Lookahead selection did not follow ESP status.'
    Check ((Field 'p3PacingApplyButton').Enabled) 'P3 live pacing selector is unavailable during search.'
    Check (-not (Field 'pinValue').Bounds.IntersectsWith((Field 'revealButton').Bounds)) 'Saved PIN label overlaps Reveal button.'
    if ($P3ScreenshotPath) {
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($P3ScreenshotPath)
        }
        finally { $bitmap.Dispose() }
    }
    $largeP3Status = '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"searching","next":97520,"durableNext":97504,"inFlight":-1,"hasPin":false,"armed":true,"storageReady":true,"mode":"turbo","modeRequested":"turbo","turboCapable":true,"checkpointWindow":16,"replayMax":16,"replayCount":2,"p3Rate":1200,"batchFrames":2,"p3VerifySavedCapable":true,"p3TxFailed":0,"p3RxMissed":0,"p3RxOverrun":0,"padding":"' + ('x' * 300) + '"}'
    Check ($largeP3Status.Length -ge 700 -and $largeP3Status.Length -le 900) 'P3 status regression sample is not about 700 bytes.'
    Invoke-Monitor 'ApplyStatus' $largeP3Status
    Check ((Field 'rateValue').Text -match '1,200/s') '700-byte P3 status was not parsed.'
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"in_flight","next":97520,"durableNext":97504,"mainNext":97520,"inFlight":97520,"hasPin":true,"armed":true,"storageReady":true,"p3VerifySavedCapable":true,"p3RetestCapable":true,"retestActive":false,"mode":"fast","modeRequested":"fast","turboCapable":true,"checkpointWindow":1,"replayMax":1,"error":""}'
    Check ((Field 'verifySavedButton').Enabled) 'Saved PIN verification was not available for a saved credential.'
    Check ((Field 'revealButton').Enabled) 'Saved PIN Show was blocked by legacy InFlight state.'
    Check ((Field 'pinShortcutButton').Enabled) 'Top Saved PIN shortcut was not enabled with a saved credential.'
    Check ((Field 'retestButton').Enabled) 'Same-CEM retest is unavailable for a saved PIN.'
    Check (-not (Field 'restoreRetestButton').Visible) 'Restore appeared before retest started.'
    Check (-not (Field 'resumeButton').Enabled) 'P3 Resume could overwrite a saved credential.'
    Check (-not (Field 'turboModeButton').Enabled) 'P3 mode change could overwrite a saved credential.'
    $verifyCommandBuilder = $formType.GetMethod('BuildCommand', [System.Reflection.BindingFlags]'NonPublic,Static')
    $verifyJson = $verifyCommandBuilder.Invoke($null, @('p3verify_saved', $null, $null, $false))
    Check ($verifyJson -eq '{"op":"p3verify_saved"}') 'Saved PIN verification command is malformed.'
    $retestJson = $verifyCommandBuilder.Invoke($null, @('p3retest', $null, $null, $false))
    Check ($retestJson -eq '{"op":"p3retest","confirm":"same_vin"}') 'Retest confirmation is missing.'
    Check ($retestJson.Length -lt 64) 'Retest command exceeds ESP input buffer.'
    $indexBuilder = $formType.GetMethod('BuildIndexCommand', [System.Reflection.BindingFlags]'NonPublic,Static')
    Check ($indexBuilder.Invoke($null, @('pin', 0)) -eq '{"op":"pin","i":0}') 'Offline PIN index command is wrong.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"searching","next":100,"durableNext":96,"mainNext":97520,"inFlight":-1,"hasPin":true,"armed":true,"storageReady":true,"p3RetestCapable":true,"retestActive":true,"mode":"turbo","modeRequested":"turbo","turboCapable":true,"checkpointWindow":16,"replayMax":16,"error":""}'
    Check (-not (Field 'retestButton').Enabled) 'Retest could start twice.'
    Check ((Field 'restoreRetestButton').Enabled) 'Return to saved result is missing.'
    Check ((Field 'countValue').Text -match 'Retest 100') 'Retest progress is not distinct.'
    Check ((Field 'noteValue').Text -match '97,520') 'Original checkpoint is not visible during retest.'
    if ($RetestScreenshotPath) {
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($RetestScreenshotPath)
        }
        finally { $bitmap.Dispose() }
    }
    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"P3TESTVIN00000001","state":"stopped","next":100,"durableNext":96,"mainNext":97520,"inFlight":-1,"hasPin":true,"armed":true,"storageReady":true,"p3RetestCapable":true,"retestActive":true,"mode":"turbo","modeRequested":"turbo","turboCapable":true,"checkpointWindow":16,"replayMax":16,"error":""}'
    Check ((Field 'resumeButton').Enabled) 'Paused retest cannot resume with saved PIN present.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"ready","search":"idle","storageReady":true,"p1SearchCapable":false,"p1MemoryReadCapable":false,"part":23456789,"identified":true,"checkpoint":false,"pacingRequested":"auto","pacingActive":"safe","phase":0,"position":0,"round":0,"attempts":0,"totalElapsedSec":0,"elapsedKnown":true}'
    Check ((Field 'p1Group').Visible) 'P1 diagnostic panel was not shown.'
    Check ((Field 'p1StartButton').Enabled) 'Fresh P1 Identify/Start stayed disabled before capability confirmation.'
    Check ((Field 'p1NoticeValue').Text -match 'does not support native P1 search') 'P1 diagnostic limit was not shown.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"ready","search":"idle","storageReady":true,"p1SearchCapable":true,"p1MemoryReadCapable":false,"part":34567890,"identified":true,"checkpoint":false,"pacingRequested":"auto","pacingActive":"safe","phase":1,"position":0,"round":0,"attempts":0,"rankRemainingProbes":8000,"totalElapsedSec":0,"elapsedKnown":true}'
    Check ((Field 'p1Group').Visible) 'P1 native panel was not shown.'
    Check (-not (Field 'p2Group').Visible) 'P2 panel remained visible in P1 mode.'
    Check ((Field 'p1PartValue').Text -eq '34567890') 'P1 live part was not shown.'
    Check ((Field 'p1ModuleInput').Text -match '^P1-[0-9A-Z]{14}$') 'P1 auto module label was not a fresh 17-character token.'
    Check ((Field 'p1StartButton').Enabled) 'Fresh P1 start was not available.'
    Check ((Field 'p1EepromButton').Enabled) 'P1 memory read entry was hidden before known PIN unlock.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"searching","search":"running","storageReady":true,"p1SearchCapable":true,"part":34567890,"identified":true,"checkpoint":true,"moduleLabel":"P1-0034567890-001","pacingRequested":"auto","pacingActive":"turbo","phase":1,"position":2,"round":3,"lockedMask":3,"activeMask":4,"signalLockPct":71,"liveHex":"123456780000","attempts":2000,"rankRemainingProbes":4000,"rate":500,"totalElapsedSec":60,"elapsedKnown":true}'
    Check ((Field 'p1ProgressValue').Text -match 'Rank step 3/3') 'P1 three-byte rank order was not shown.'
    Check ((Field 'p1TimingValue').Text -match '0h 01m 00s') 'P1 elapsed was not shown.'
    Check ((Field 'p1TimingValue').Text -match 'Rank') 'P1 rank estimate was not honest.'
    Check ((Field 'p1PacingValue').Text -match '^AUTO.*TURBO$') 'P1 active pacing badge was missing.'
    Check ((Field 'p1StopButton').Enabled) 'P1 search cannot be stopped.'
    if ($P1ScreenshotPath) {
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($P1ScreenshotPath)
        }
        finally { $bitmap.Dispose() }
    }

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"searching","search":"running","storageReady":true,"p1SearchCapable":true,"part":34567890,"identified":true,"checkpoint":true,"moduleLabel":"P1-0034567890-001","pacingRequested":"fast","pacingActive":"fast","phase":3,"position":4,"round":0,"lockedMask":15,"activeMask":48,"liveHex":"123456780000","attempts":5000,"bruteIndex":2000,"bruteTotal":10000,"rate":800,"totalElapsedSec":90,"elapsedKnown":true}'
    Check ((Field 'p1ProgressValue').Text -match 'Sweep 3 remaining bytes') 'P1 three-byte suffix sweep was not shown.'
    Check ((Field 'p1Progress').Value -eq 2000) 'P1 sweep progress was wrong.'
    Check ((Field 'p1TimingValue').Text -match 'midpoint.*max') 'P1 sweep ETA was missing.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"found","search":"verified","storageReady":true,"p1SearchCapable":true,"p1MemoryReadCapable":true,"part":34567890,"identified":true,"checkpoint":true,"moduleLabel":"P1-0034567890-001","phase":4,"position":4,"attempts":8000,"bruteIndex":5000,"bruteTotal":10000,"rate":0,"totalElapsedSec":123,"elapsedKnown":true}'
    Check ((Field 'p1TimingValue').Text -match 'PIN FOUND in 0h 02m 03s') 'P1 found time did not freeze.'
    Check ((Field 'p1EepromButton').Enabled) 'Verified P1 memory read unavailable.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"p1status","platform":"p1","platformSelected":true,"state":"ready","search":"idle","storageReady":true,"p1SearchCapable":true,"p1DepthCapable":true,"depthSessionId":123,"part":34567890,"identified":true,"moduleLabel":"P1-0034567890-001","pacingRequested":"safe","pacingActive":"safe"}'
    Invoke-Monitor 'ApplyP1DepthStatus' '{"proto":1,"op":"p1depthstatus","platform":"p1","searchState":"prefix_exhausted","sessionId":123,"moduleId":"P1-0034567890-001","profileId":"P1-DEPTH-S2","profileFingerprint":777,"part":34567890,"branchMode":false,"shuffle":[2,4,5,0,3,1],"shuffleConfirmed":true,"prefixDepthRequested":"3","prefixDepthActive":3,"rankPosition":2,"rankCompletedCells":400,"canReleased":true,"canReady":false,"rmtReady":false,"programmingMode":false}'
    Check (-not (Field 'p1BranchButton').Enabled) 'Incomplete rank evidence enabled P1 branch planning.'
    Invoke-Monitor 'ApplyP1DepthStatus' '{"proto":1,"op":"p1depthstatus","platform":"p1","searchProfile":"depth","searchState":"prefix_exhausted","sessionId":123,"moduleId":"P1-0034567890-001","profileId":"P1-DEPTH-S2","profileFingerprint":777,"part":34567890,"branchMode":false,"shuffle":[2,4,5,0,3,1],"shuffleConfirmed":true,"prefixDepthRequested":"3","prefixDepthActive":3,"rankPosition":2,"rankCompletedCells":400,"rankTop3":[[15,16,17],[54,55,56],[1,2,3]],"rankTopCount":[2,1,2],"rankConfident":[true,true,true],"canReleased":true,"canReady":false,"rmtReady":false,"programmingMode":false,"releaseFault":false,"exitTxFault":false}'
    Check ((Field 'p1BranchButton').Enabled) 'Released P1 rank prefix did not expose the next-prefix action.'
    Check ((Field 'p1NoticeValue').Text -match 'Next ranked prefix') 'P1 ranked-alternative guidance was not shown.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"auto","platformMode":"AUTO","platformSelected":true,"state":"idle"}'
    Check ((Field 'autoGroup').Visible) 'AUTO page was not shown.'
    Check (-not (Field 'autoArmButton').Enabled) 'Malformed AUTO status enabled Arm.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"auto","platformMode":"AUTO","platformSelected":true,"state":"waiting_wake","auto":{"mode":"AUTO","state":"waiting_wake","reason":"no_verified_response","detectedPlatform":null,"identity":{"kind":"none","confidence":"none","display":"","bindingVerified":false},"profile":{"searchValidated":false},"checkpoint":{"state":"none","resumeAllowed":false},"armed":false,"autoStartAllowed":false}}'
    Check ((Field 'autoGroup').Visible) 'AUTO page was not shown for valid status.'
    Check (-not (Field 'p2Group').Visible) 'P2 page remained visible in AUTO.'
    Check (-not (Field 'p3CemGroup').Visible) 'P3 page remained visible in AUTO.'
    Check ((Field 'autoArmButton').Enabled) 'Read-only AUTO Arm was unavailable.'
    Check (-not (Field 'autoDisarmButton').Enabled) 'AUTO Disarm enabled while idle.'
    Check ((Field 'autoDetectedValue').Text -match 'No platform') 'Unknown platform was misrepresented.'
    Check ((Field 'autoIdentityValue').Text -match 'physical CEM unverified') 'Unverified identity warning missing.'
    Check ((Field 'autoProfileValue').Text -match 'unverified') 'Unvalidated search profile warning missing.'
    Check ((Field 'autoCheckpointValue').Text -match 'resume blocked') 'Unsafe resume was shown as allowed.'
    Check ((Field 'autoNoteValue').Text -match 'search remains blocked') 'AUTO search limitation missing.'

    $title = (Field 'contentCanvas').Controls | Where-Object { $_.Text -eq 'Volvo P1/P2/P3 CEM Monitor' } | Select-Object -First 1
    $subtitle = (Field 'contentCanvas').Controls | Where-Object { $_.Text -eq 'Offline P1/P2/P3 progress and AUTO detection' } | Select-Object -First 1
    Check ($null -ne $title -and -not $title.Bounds.IntersectsWith((Field 'selectAutoButton').Bounds)) 'AUTO button overlaps heading.'
    Check ($null -ne $subtitle -and -not $subtitle.Bounds.IntersectsWith((Field 'selectAutoButton').Bounds)) 'AUTO button overlaps subtitle.'

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"auto","platformMode":"AUTO","platformSelected":true,"state":"wait_identity","auto":{"mode":"AUTO","state":"wait_identity","reason":"cem_marker_unverified","detectedPlatform":"P3","identity":{"kind":"vin","confidence":"vin_only","display":"****1234","bindingVerified":false},"profile":{"searchValidated":false},"checkpoint":{"state":"unverified","resumeAllowed":false},"armed":true,"autoStartAllowed":false}}'
    Check ((Field 'autoDetectedValue').Text -eq 'P3') 'Detected P3 platform was not shown.'
    Check ((Field 'autoIdentityValue').Text -match '\*\*\*\*1234') 'Masked identity was not shown.'
    Check (-not (Field 'autoArmButton').Enabled) 'AUTO Arm stayed enabled after arming.'
    Check ((Field 'autoDisarmButton').Enabled) 'AUTO Disarm unavailable after arming.'
    Check (-not (Field 'selectP2Button').Enabled) 'Platform switch enabled during AUTO detection.'

    if ($AutoScreenshotPath) {
        $form.Show()
        $form.Refresh()
        $bitmap = New-Object System.Drawing.Bitmap($form.Width, $form.Height)
        try {
            $bounds = New-Object System.Drawing.Rectangle(0, 0, $form.Width, $form.Height)
            $form.DrawToBitmap($bitmap, $bounds)
            $bitmap.Save($AutoScreenshotPath)
        }
        finally { $bitmap.Dispose(); $form.Hide() }
    }

    Invoke-Monitor 'ApplyStatus' '{"proto":1,"op":"status","platform":"p3","platformSelected":true,"vin":"","state":"stopped","next":822671,"inFlight":-1,"hasPin":false,"armed":false,"storageReady":true,"mode":"fast","modeRequested":"fast","i2cHz":400000,"error":""}'
    Check ((Field 'selectAutoButton').Enabled) 'AUTO mode selection did not recover after manual P3.'
    Write-Output 'Offline P1/P2/P3/AUTO UI smoke checks passed.'
}
finally {
    $form.Hide()
    $form.Dispose()
    $fakePort.Dispose()
}
