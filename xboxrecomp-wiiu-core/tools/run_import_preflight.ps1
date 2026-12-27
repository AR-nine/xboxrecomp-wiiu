[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CemuDir,
    [Parameter(Mandatory)][string]$ProbeRpx,
    [Parameter(Mandatory)][string]$XbePath,
    [Parameter(Mandatory)][string]$OutputLog,
    [string]$AuditCsv
)
$ErrorActionPreference='Stop'
$dst=(Resolve-Path -LiteralPath $CemuDir).Path
$exe=(Resolve-Path -LiteralPath (Join-Path $dst 'Cemu.exe')).Path
$probe=(Resolve-Path -LiteralPath $ProbeRpx).Path
$src=(Resolve-Path -LiteralPath $XbePath).Path
$sd=(Resolve-Path -LiteralPath (Join-Path $dst 'portable\sdcard')).Path
$inputFile=Join-Path $sd 'xr-preflight-input.xbe'
$report=Join-Path $sd 'xr-import-preflight.txt'
if(Test-Path -LiteralPath $inputFile){throw 'An input already exists in the isolated SD directory'}
if(Test-Path -LiteralPath $report){Remove-Item -LiteralPath $report}
$p=$null
try {
    Copy-Item -LiteralPath $src -Destination $inputFile
    $p=Start-Process -FilePath $exe -ArgumentList '-g',('"'+$probe+'"') -WorkingDirectory $dst -WindowStyle Hidden -PassThru
    for($i=0;$i -lt 40;$i++){
        Start-Sleep -Milliseconds 500
        if((Test-Path -LiteralPath $report) -and (Select-String -LiteralPath $report -Pattern '^guest_thread=not_started' -Quiet)){break}
    }
    if(!(Test-Path -LiteralPath $report)){throw 'No diagnostic report'}
    $lines=Get-Content -LiteralPath $report
    if(!($lines -match '^guest_thread=not_started')){throw 'Incomplete report'}
    Copy-Item -LiteralPath $report -Destination $OutputLog
    $lines | Select-Object -First 4
    if($AuditCsv){
        $actual=@($lines | ForEach-Object {if($_ -match '^missing_import=(\d+)'){[int]$Matches[1]}} | Sort-Object -Unique)
        $expected=@(Import-Csv -LiteralPath $AuditCsv | Where-Object Status -eq missing | ForEach-Object {[int]$_.Ordinal} | Sort-Object -Unique)
        $diff=@($expected | Where-Object {$_ -notin $actual}) + @($actual | Where-Object {$_ -notin $expected})
        "missing_runtime=$($actual.Count) missing_audit=$($expected.Count) difference=$($diff.Count)"
        if($diff.Count){$diff;throw 'Runtime and offline audit disagree'}
    }
} finally {
    if($p){$q=Get-Process -Id $p.Id -ErrorAction SilentlyContinue;if($q -and $q.Path -eq $exe){Stop-Process -Id $p.Id}}
    if(Test-Path -LiteralPath $inputFile){Remove-Item -LiteralPath $inputFile}
}
