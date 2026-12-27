[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$AnalysisJson,
    [string]$OutputCsv
)
$ErrorActionPreference = 'Stop'
$manifest = Join-Path $PSScriptRoot '..\include\xr_import_ordinals.inc'
$implemented = @{}
Get-Content -LiteralPath $manifest | ForEach-Object {
    if ($_ -match '^XR_IMPORT\((\d+),(\d+),([A-Za-z0-9_]+)\)\s*$') {
        $ordinal = [int]$Matches[1]
        if ($implemented.ContainsKey($ordinal)) { throw "Duplicate ordinal $ordinal" }
        $implemented[$ordinal] = @{ argc = [int]$Matches[2]; name = $Matches[3] }
    }
}
$analysis = Get-Content -LiteralPath $AnalysisJson -Raw | ConvertFrom-Json
if ($null -eq $analysis.kernel_imports) { throw 'No kernel_imports in analysis JSON' }
# Standard Xbox kernel DATA exports, not callable IAT thunks. Defaults are
# resolved only if backed by the default virtual kernel data profile.
$dataOrdinals = @(16,40,41,42,71,88,89,120,156,164,259,322,323,324,325,326,353,354,355,356,357)
$dataManifest = Join-Path $PSScriptRoot '..\include\xr_data_exports.inc'
$dataModes = @{}
Get-Content -LiteralPath $dataManifest | ForEach-Object {
    if ($_ -match '^XR_DATA_EXPORT\((\d+),([A-Za-z0-9_]+),[^,]+,\d+,([A-Z]+)\)\s*$') {
        $id = [int]$Matches[1]
        if ($implemented.ContainsKey($id) -or $dataModes.ContainsKey($id)) {throw "Duplicate function/data ordinal $id"}
        $dataModes[$id] = $Matches[3]
    }
}
$rows = @($analysis.kernel_imports | Sort-Object ordinal | ForEach-Object {
    $id = [int]$_.ordinal
    if ($id -lt 1 -or $id -gt 4095) { throw "Invalid ordinal $id" }
    $registered = $implemented.ContainsKey($id)
    $dataRegistered = $dataModes[$id] -eq 'DEFAULT'
    [pscustomobject]@{
        Ordinal = $id
        Name = [string]$_.name
        Kind = if ($id -in $dataOrdinals -or $dataModes.ContainsKey($id)) {'data'} else {'function'}
        Status = if ($registered -or $dataRegistered) {'registered_subset'} else {'missing'}
        DataMode = if ($dataModes.ContainsKey($id)) {$dataModes[$id]} else {$null}
        Args = if ($registered) {$implemented[$id].argc} else {$null}
    }
})
$distinct = @($rows | Sort-Object Ordinal -Unique)
$yes = @($distinct | Where-Object Status -eq 'registered_subset')
$missing = @($distinct | Where-Object Status -eq 'missing')
"Imports=$($rows.Count) unique=$($distinct.Count) registered_subset=$($yes.Count) missing=$($missing.Count) manifest_total=$($implemented.Count) data_default=$(@($dataModes.Values | Where-Object {$_ -eq 'DEFAULT'}).Count)"
"Missing data=$(@($missing | Where-Object Kind -eq 'data').Count) missing functions=$(@($missing | Where-Object Kind -eq 'function').Count)"
if ($OutputCsv) {$rows | Export-Csv -LiteralPath $OutputCsv -NoTypeInformation -Encoding UTF8}
else {$rows | Format-Table -AutoSize}
