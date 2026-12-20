param([string]$AssemblyPath)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Web.Extensions

if (-not $AssemblyPath) {
    $AssemblyPath = Join-Path $PSScriptRoot '..\VolvoSuite_Commercial_Candidate.exe'
}
$assembly = [System.Reflection.Assembly]::LoadFile(
    (Resolve-Path -LiteralPath $AssemblyPath).Path)
$type = $assembly.GetType('EspMonitorDialog', $true)
$flags = [System.Reflection.BindingFlags]'NonPublic,Instance'
$ctor = $type.GetConstructor($flags, $null,
    [Type[]]@([string], [Action]), $null)
if ($null -eq $ctor) { throw 'ESP monitor constructor was not found.' }
$form = $ctor.Invoke(@('P2', $null))
$serializer = New-Object System.Web.Script.Serialization.JavaScriptSerializer

try {
    $form.Show()
    $row = $serializer.Deserialize(
        '{"proto":1,"op":"p2identify","platform":"p2","connMode":"obd2","part":23456789,"identified":true,"search":"idle","state":"ready","cemType":"CEM-P2","identityConfidence":"fingerprint","identitySource":"unverified_50_96","identityRepeatConfirmed":true,"identityFingerprint":"ID1000005524163","serialCandidate":"000005524163","error":""}',
        [System.Collections.Generic.Dictionary[string,object]])
    $type.GetMethod('Display', $flags).Invoke($form, @($row)) | Out-Null
    $summary = $type.GetField('summary', $flags).GetValue($form).Text
    if (-not ($summary.Contains('apparent ID1 ID1000005524163') -and
        $summary.Contains('unverified 50 96; not a serial'))) {
        throw 'OBD2 P2 Identify did not show its unverified observed ID1.'
    }
    $row['identityRepeatConfirmed'] = $false
    $type.GetMethod('Display', $flags).Invoke($form, @($row)) | Out-Null
    $summary = $type.GetField('summary', $flags).GetValue($form).Text
    if ($summary.Contains('apparent ID1')) {
        throw 'A single OBD2 P2 observation was shown as a confirmed ID1.'
    }
    Write-Output 'Integrated P2 observed ID1 UI smoke checks passed.'
}
finally {
    $form.Hide()
    $form.Dispose()
}
