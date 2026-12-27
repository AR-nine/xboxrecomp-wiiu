[CmdletBinding()]
param(
    [string]$SourceDir = "",
    [string]$ExtraSourceDir = "",
    [string]$BuildDir = "",
    [string]$DevkitPro = "C:\devkitPro",
    [switch]$SkipCompilerProbe,
    [switch]$UseDefaultMain
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
if (!$SourceDir) {
    $fixture = if ($UseDefaultMain) {'default_main_smoke'} else {'external_smoke'}
    $SourceDir = Join-Path $root "xboxrecomp-wiiu-core\tests\$fixture"
}
$source = (Resolve-Path -LiteralPath $SourceDir).Path
if (!(Test-Path -LiteralPath $source -PathType Container)) {throw "SourceDir is not a directory: $source"}
$extra = ""
if ($ExtraSourceDir) {
    $extra = (Resolve-Path -LiteralPath $ExtraSourceDir).Path
    if (!(Test-Path -LiteralPath $extra -PathType Container)) {throw "ExtraSourceDir is not a directory: $extra"}
}
$bash = Join-Path $DevkitPro 'msys2\usr\bin\bash.exe'
if (!(Test-Path -LiteralPath $bash -PathType Leaf)) {throw "Missing devkitPro bash: $bash"}
if (!$BuildDir) {$BuildDir = Join-Path $root 'build-port-generic'}
$log = Join-Path $root 'build_port.log'
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$old = @{}
$logWriter=$null
foreach($key in 'XR_PORT_ROOT','XR_PORT_SOURCE','XR_PORT_EXTRA','XR_PORT_DEVKIT','XR_PORT_BUILD','XR_SKIP_PROBE','XR_PORT_DEFAULT_MAIN'){
    $old[$key]=[Environment]::GetEnvironmentVariable($key,'Process')
}
try {
    $env:XR_PORT_ROOT=$root
    $env:XR_PORT_SOURCE=$source
    $env:XR_PORT_EXTRA=$extra
    $env:XR_PORT_DEVKIT=(Resolve-Path -LiteralPath $DevkitPro).Path
    $env:XR_PORT_BUILD=$build
    $env:XR_SKIP_PROBE=if($SkipCompilerProbe){'1'}else{'0'}
    $env:XR_PORT_DEFAULT_MAIN=if($UseDefaultMain){'ON'}else{'OFF'}
    # StreamWriter keeps the whole log UTF-8 in both Windows PowerShell and
    # PowerShell 7; Tee-Object on 5.1 otherwise appends UTF-16 to an ANSI header.
    $logWriter=[System.IO.StreamWriter]::new($log,$false,[System.Text.UTF8Encoding]::new($false))
    $logWriter.AutoFlush=$true
    $logWriter.WriteLine("Independent external C/C++ build $(Get-Date -Format o)`nSource: $source`nExtra: $extra`nBuild: $build`nXR_ENABLE_DEFAULT_XBE_MAIN=$env:XR_PORT_DEFAULT_MAIN")
    $script = @'
set -euo pipefail
root=$(cygpath -u "$XR_PORT_ROOT")
src=$(cygpath -u "$XR_PORT_SOURCE")
extra=""
if [ -n "${XR_PORT_EXTRA:-}" ]; then
    extra=$(cygpath -u "$XR_PORT_EXTRA")
fi
build=$(cygpath -u "$XR_PORT_BUILD")
export DEVKITPRO=$(cygpath -u "$XR_PORT_DEVKIT")
export DEVKITPPC="$DEVKITPRO/devkitPPC"
export PATH="$DEVKITPPC/bin:$DEVKITPRO/tools/bin:/usr/bin:$PATH"
export TMPDIR="$build" TEMP="$build" TMP="$build"
opts=()
if [ "$XR_SKIP_PROBE" = 1 ]; then
    opts+=(-DCMAKE_C_COMPILER_FORCED=TRUE -DCMAKE_CXX_COMPILER_FORCED=TRUE)
else
    opts+=(-DCMAKE_C_COMPILER_FORCED=FALSE -DCMAKE_CXX_COMPILER_FORCED=FALSE)
fi
cd "$root"
powerpc-eabi-cmake -S "$root" -B "$build" -G Ninja \
    "-DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/WiiU.cmake" \
    "-DGAME_RECOMP_DIR=$src" "-DGAME_RECOMP_EXTRA_DIR=$extra" \
    "-DXR_ENABLE_DEFAULT_XBE_MAIN=$XR_PORT_DEFAULT_MAIN" \
    "-DGAME_RECOMP_ENTRY=" "${opts[@]}"
cmake --build "$build" --target xboxrecomp_wiiu_app
'@
    # A script file avoids legacy Windows PowerShell argument quoting issues.
    $driver=Join-Path $build 'build_port_driver.sh'
    [IO.File]::WriteAllText($driver,($script -replace "`r`n","`n"),(New-Object System.Text.UTF8Encoding($false)))
    $oldPreference=$ErrorActionPreference
    $nativePreference=Get-Variable PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue
    $oldNativePreference=if($null -ne $nativePreference){$nativePreference.Value}else{$null}
    try {
        # Windows PowerShell can surface native stderr as NativeCommandError.
        # CMake warnings are not failures; bash's real status is authoritative.
        $ErrorActionPreference='Continue'
        $PSNativeCommandUseErrorActionPreference=$false
        & $bash -l ($driver -replace '\\','/') 2>&1 | ForEach-Object {
            if ($_ -is [System.Management.Automation.ErrorRecord]) {
                if ($null -ne $_.TargetObject) {$line=[string]$_.TargetObject}
                else {$line=$_.Exception.Message}
            } else {$line=[string]$_}
            $logWriter.WriteLine($line)
            Write-Output $line
        }
        $code=$LASTEXITCODE
    } finally {
        $ErrorActionPreference=$oldPreference
        if($null -ne $nativePreference){$PSNativeCommandUseErrorActionPreference=$oldNativePreference}
        else{Remove-Variable PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue}
    }
    $logWriter.WriteLine("Build exit code: $code")
    if($code -ne 0){throw "Build failed (exit $code). See $log"}
    foreach($ext in 'elf','rpx','wuhb'){
        $output=Join-Path $build "xboxrecomp_wiiu.$ext"
        if(!(Test-Path -LiteralPath $output -PathType Leaf)){throw "Missing artifact $output"}
        Get-Item -LiteralPath $output | Select-Object FullName,Length
    }
} finally {
    if($null -ne $logWriter){$logWriter.Dispose()}
    foreach($key in $old.Keys){[Environment]::SetEnvironmentVariable($key,$old[$key],'Process')}
}
