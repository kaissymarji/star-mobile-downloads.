param([string]$AssemblyPath)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Web.Extensions

$defaultAssembly = Join-Path $PSScriptRoot '..\VolvoSuite_Commercial_Candidate.exe'
if (-not $AssemblyPath) { $AssemblyPath = $defaultAssembly }
$assembly = [System.Reflection.Assembly]::LoadFile(
    (Resolve-Path -LiteralPath $AssemblyPath).Path)
$type = $assembly.GetType('EspMonitorDialog', $true)
$flags = [System.Reflection.BindingFlags]'NonPublic,Instance'
$staticFlags = [System.Reflection.BindingFlags]'NonPublic,Static'
$ctor = $type.GetConstructor($flags, $null,
    [Type[]]@([string], [Action]), $null)
if ($null -eq $ctor) { throw 'P1 monitor constructor was not found.' }
$form = $ctor.Invoke(@('P1', $null))
$fakePort = [System.IO.Ports.SerialPort]::new('COM999')

function Field($name) {
    $field = $type.GetField($name, $flags)
    if ($null -eq $field) { throw "Missing field $name" }
    return $field
}

function Check($condition, $message) {
    if (-not $condition) { throw $message }
}

try {
    $form.Show()
    (Field 'port').SetValue($form, $fakePort)
    (Field 'activePlatform').SetValue($form, 'p1')
    $type.GetMethod('UpdateButtons', $flags).Invoke($form, @()) | Out-Null

    Check ((Field 'start').GetValue($form).Enabled) 'Fresh P1 Start is disabled before Identify.'
    Check ((Field 'stop').GetValue($form).Enabled) 'P1 Stop / exit is disabled.'
    Check ((Field 'knownPin').GetValue($form).Enabled) 'Known PIN unlock is disabled.'
    Check ((Field 'readEeprom').GetValue($form).Enabled) 'EEPROM action is hidden.'
    Check ((Field 'readFlash').GetValue($form).Enabled) 'Flash action is hidden.'
    Check (-not (Field 'reset').GetValue($form).Enabled) 'P2 reset is enabled in P1 mode.'
    Check ($null -ne $type.GetField('p1Resume', $flags)) 'P1 Resume control is missing.'
    Check (-not (Field 'p1Resume').GetValue($form).Enabled) 'Resume enabled without a bound checkpoint.'
    Check ($null -eq $type.GetField('p1TimingCheck', $flags)) 'Manual P1 timing audit is present.'

    $orderChoice = (Field 'p1ShuffleChoice').GetValue($form)
    Check ($orderChoice.SelectedIndex -eq 0) 'P1 byte order is not Auto by default.'
    $parse = $type.GetMethod('ParseP1Shuffle', $staticFlags)
    $order = $parse.Invoke($null, @('2,4,5,0,3,1'))
    Check (($order -join ',') -eq '2,4,5,0,3,1') 'Valid custom P1 order was rejected.'
    $invalid = $false
    try { $parse.Invoke($null, @('2,4,5,0,3,3')) | Out-Null }
    catch { $invalid = $true }
    Check $invalid 'Duplicate P1 byte index was accepted.'

    $serializer = New-Object System.Web.Script.Serialization.JavaScriptSerializer
    $status = $serializer.Deserialize(
        '{"op":"p1status","platform":"p1","part":23456789,"state":"identified","search":"idle","checkpoint":false,"p1SearchCapable":true,"p1MemoryReadCapable":false,"storageReady":false,"pacingRequested":"auto","pacingActive":"safe","p1Shuffle":[2,4,5,0,3,1],"shuffleSource":"table"}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($status)) | Out-Null
    Check ((Field 'start').GetValue($form).Enabled) 'P1 Start incorrectly depends on FRAM.'
    Check ((Field 'p1ShuffleStatus').GetValue($form).Text.Contains('2,4,5,0,3,1')) 'Active P1 order is not shown.'
    $status['connMode'] = 'obd2'
    $status['identified'] = $true
    $status['identityConfidence'] = 'fingerprint'
    $status['identitySource'] = 'unverified_50_96'
    $status['identityRepeatConfirmed'] = $true
    $status['identityFingerprint'] = 'ID1000005524163'
    $status['serialCandidate'] = '000005524163'
    $status['error'] = ''
    $type.GetMethod('Display', $flags).Invoke($form, @($status)) | Out-Null
    $observed = (Field 'summary').GetValue($form).Text
    Check ($observed.Contains('apparent ID1 ID1000005524163') -and
        $observed.Contains('unverified 50 96; not a serial')) `
        'OBD2 P1 Identify did not show its unverified observed ID1.'
    $status['identityRepeatConfirmed'] = $false
    $type.GetMethod('Display', $flags).Invoke($form, @($status)) | Out-Null
    Check (-not (Field 'summary').GetValue($form).Text.Contains('apparent ID1')) `
        'A single OBD2 P1 observation was shown as a confirmed ID1.'
    $resume = $serializer.Deserialize(
        '{"op":"p1status","platform":"p1","part":23456789,"identified":true,"state":"stopped","search":"idle","checkpoint":true,"checkpointResumable":true,"storageReady":true,"sessionId":12345,"checkpointSessionId":12345,"profileId":"P1-S3-ACK80","checkpointProfileId":"P1-S3-ACK80","profileFingerprint":987,"checkpointProfileFingerprint":987,"checkpointPart":23456789,"checkpointModule":"SHOP-CEM-A","p1Shuffle":[2,4,5,0,3,1],"checkpointShuffle":[2,4,5,0,3,1],"pacingRequested":"auto","pacingActive":"safe"}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($resume)) | Out-Null
    Check ((Field 'p1Resume').GetValue($form).Enabled) 'Bound same-module P1 checkpoint cannot resume.'
    $resume['checkpointModule'] = 'P1-456789ABCDEF12'
    $type.GetMethod('Display', $flags).Invoke($form, @($resume)) | Out-Null
    Check (-not (Field 'p1Resume').GetValue($form).Enabled) 'Automatic session token incorrectly enables Resume.'
    $resume['checkpointModule'] = 'SHOP-CEM-A'
    $resume['identified'] = $false
    $type.GetMethod('Display', $flags).Invoke($form, @($resume)) | Out-Null
    Check (-not (Field 'p1Resume').GetValue($form).Enabled) 'Resume enabled without fresh Identify.'
    Check (-not (Field 'reveal').GetValue($form).Enabled) 'PIN reveal enabled without verified PIN.'
    $found = $serializer.Deserialize(
        '{"op":"p1status","platform":"p1","part":23456789,"state":"found","search":"verified","hasPin":true,"phase":4,"lockedMask":7,"activeMask":0,"liveHex":"000000000000","p1SearchCapable":true,"p1MemoryReadCapable":true,"pacingRequested":"auto","pacingActive":"safe"}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($found)) | Out-Null
    Check (((Field 'summary').GetValue($form).Text) -match 'press the ESP button') 'Found guidance is missing.'
    Check ((Field 'reveal').GetValue($form).Enabled) 'Reveal action is disabled after verified PIN.'
    $tiles = (Field 'tumbler').GetValue($form)
    $tilesLiveHex = $tiles.GetType().GetField('liveHex', $flags).GetValue($tiles)
    Check ($tilesLiveHex -eq '') 'Masked found-state bytes were shown as a verified PIN.'
    $exhausted = $serializer.Deserialize(
        '{"op":"p1status","platform":"p1","part":23456789,"state":"idle","search":"idle","result":"exhausted","hasPin":false,"phase":5,"attempts":1044100,"bruteIndex":1000000,"bruteTotal":1000000,"totalElapsedSec":2023,"elapsedKnown":true,"lockedMask":7,"liveHex":"000000000000","p1SearchCapable":false,"p1MemoryReadCapable":false,"pacingRequested":"auto","pacingActive":"safe"}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($exhausted)) | Out-Null
    $message = (Field 'summary').GetValue($form).Text
    Check ($message.Contains('Search exhausted') -and $message.Contains('no verified PIN')) 'Exhausted result is not explicit.'
    Check (-not $message.Contains('firmware')) 'Exhausted run was mislabeled as unsupported firmware.'
    Check ((Field 'start').GetValue($form).Enabled) 'Fresh P1 restart is disabled after exhaustion.'
    Check (-not (Field 'reveal').GetValue($form).Enabled) 'PIN reveal is enabled without a verified result.'
    $readout = $tiles.GetType().GetField('timing', $flags).GetValue($tiles)
    Check ($readout.EtaAt(0).Contains('Exhausted') -and
        $readout.EtaAt(0).Contains('no verified PIN')) 'Exhausted ETA is incorrect.'
    Check ($readout.ElapsedAt(0) -eq '0h 33m 43s') 'Exhausted elapsed time was not preserved.'
    Check ($tiles.GetType().GetField('liveHex', $flags).GetValue($tiles) -eq '') 'Exhausted masked bytes appeared as a PIN.'
    $stopped = $serializer.Deserialize(
        '{"op":"p1status","platform":"p1","part":7654321,"identified":false,"state":"idle","search":"idle","result":"stopped","hasPin":false,"phase":3,"p1SearchCapable":false,"pacingRequested":"auto","pacingActive":"safe"}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($stopped)) | Out-Null
    $message = (Field 'summary').GetValue($form).Text
    Check ($message.Contains('ready to re-identify')) 'Clean Stop was mislabeled as unsupported P1 firmware.'
    Check (-not $message.Contains('unavailable in the connected ESP firmware')) 'Clean Stop showed a false firmware limitation.'
    Write-Output 'Integrated P1 production UI smoke checks passed.'
}
finally {
    $form.Hide()
    $form.Dispose()
    $fakePort.Dispose()
}
