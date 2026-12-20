param([string]$AssemblyPath)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms

if (-not $AssemblyPath) {
    $AssemblyPath = Join-Path $PSScriptRoot '..\monitor\VolvoP2P3Monitor.exe'
}
$assembly = [System.Reflection.Assembly]::LoadFile(
    (Resolve-Path -LiteralPath $AssemblyPath).Path)
$type = $assembly.GetType('VolvoP2P3Monitor.MonitorForm', $false)
if ($null -eq $type) { $type = $assembly.GetTypes() |
    Where-Object { $_.Name -eq 'MonitorForm' } | Select-Object -First 1 }
if ($null -eq $type) { throw 'Standalone ESP monitor form was not found.' }
$form = [Activator]::CreateInstance($type, $true)
try {
    $flags = [System.Reflection.BindingFlags]'NonPublic,Instance'
    $choiceField = $type.GetField('p2RankProfileChoice', $flags)
    $confirmedField = $type.GetField('p2RankProfileConfirmedValue', $flags)
    if ($null -eq $choiceField -or $null -eq $confirmedField)
        { throw 'P2 rank-profile controls are missing.' }
    $choice = $choiceField.GetValue($form)
    $confirmed = $confirmedField.GetValue($form)
    if ($choice.Items.Count -ne 2 -or $choice.SelectedIndex -ne 0 -or
        $choice.Items[0].ToString() -notmatch 'Standard' -or
        $choice.Items[1].ToString() -notmatch 'Robust' -or
        $confirmed.Text -notmatch 'unconfirmed')
        { throw 'P2 rank-profile selector does not default to Standard.' }
    Write-Output 'Standalone P2 rank-profile UI smoke checks passed.'
} finally { $form.Dispose() }
