[CmdletBinding()]
param(
    [string]$WdkRoot = 'C:\Program Files (x86)\Windows Kits\10',
    [string]$SdkVersion = '10.0.26100.0',
    [string]$OutDir = '',
    [string]$DriverVersion = '0.6.4.0'
)

$ErrorActionPreference = 'Stop'

if ((-not $PSBoundParameters.ContainsKey('WdkRoot')) -and $env:AFAR_WDK_ROOT) {
    $WdkRoot = $env:AFAR_WDK_ROOT
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = (Resolve-Path (Join-Path $scriptDir '..\..\..')).Path
if (-not $OutDir) {
    $OutDir = Join-Path $repoRoot 'build\vdd-pkg'
}
$objDir = Join-Path $repoRoot 'build\vdd-obj'

# Locate Visual Studio 2022 vcvars64.bat
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vsRoot = $null
if (Test-Path $vswhere) {
    $vsRoot = (& $vswhere -latest -products * -property installationPath).Trim()
}
if (-not $vsRoot) {
    foreach ($cand in @(
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\2022\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise'
    )) {
        if (Test-Path $cand) { $vsRoot = $cand; break }
    }
}
if (-not $vsRoot) {
    throw 'Visual Studio 2022 Build Tools not found'
}
$vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat not found at $vcvars"
}

# Verify WDK paths
$wdfInc = Join-Path $WdkRoot 'Include\wdf\umdf\2.31'
$iddInc = Join-Path $WdkRoot "Include\$SdkVersion\um\iddcx\1.9"
$wdkUmInc = Join-Path $WdkRoot "Include\$SdkVersion\um"
$wdkSharedInc = Join-Path $WdkRoot "Include\$SdkVersion\shared"
$wdfLib = Join-Path $WdkRoot 'Lib\wdf\umdf\x64\2.31\WdfDriverStubUm.lib'
$iddLib = Join-Path $WdkRoot "Lib\$SdkVersion\um\x64\iddcx\1.9\iddcxstub.lib"
$stampinf = Join-Path $WdkRoot "bin\$SdkVersion\x64\stampinf.exe"
$inf2cat = Join-Path $WdkRoot "bin\$SdkVersion\x86\Inf2Cat.exe"

foreach ($req in @($wdfInc, $iddInc, $wdfLib, $iddLib, $stampinf, $inf2cat)) {
    if (-not (Test-Path $req)) {
        throw "Required WDK asset missing: $req"
    }
}

New-Item -ItemType Directory -Force -Path $objDir | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# Clean previous staged files
Get-ChildItem -Path $OutDir -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force

$srcCore = Join-Path $scriptDir 'AfarVDD_core.c'
$srcIdd = Join-Path $scriptDir 'AfarVDD_iddcx.cpp'
$srcInf = Join-Path $scriptDir 'AfarVDD.inf'
$objCore = Join-Path $objDir 'AfarVDD_core.obj'
$objIdd = Join-Path $objDir 'AfarVDD_iddcx.obj'
$dllFile = Join-Path $OutDir 'AfarVDD.dll'
$stagedInf = Join-Path $OutDir 'AfarVDD.inf'

Write-Host "[build_vdd] Compiling AfarVDD_core.c (C11 /TC /DCOBJMACROS) + AfarVDD_iddcx.cpp (thin WDK glue, no /EHsc)..."
$buildBat = Join-Path $objDir 'build_vdd_step.cmd'
$batLines = @(
    '@echo off'
    "call `"$vcvars`" >nul"
    'if errorlevel 1 exit /b 1'
    ("cl.exe /nologo /c /TC /std:c11 /MT /O2 /W4 /wd4324 /WX /DCOBJMACROS " +
        "/DUNICODE /D_UNICODE /D_AMD64_ " +
        "/I`"$scriptDir`" /I`"$wdkUmInc`" /I`"$wdkSharedInc`" " +
        "/Fo`"$objCore`" /Fd`"$objDir\AfarVDD_core.vc.pdb`" `"$srcCore`"")
    'if errorlevel 1 exit /b 1'
    ("cl.exe /nologo /c /TP /std:c++17 /MT /O2 /W4 /wd4324 /WX " +
        "/DUNICODE /D_UNICODE /D_AMD64_ /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=31 " +
        "/DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=9 " +
        "/I`"$scriptDir`" /I`"$wdfInc`" /I`"$iddInc`" /I`"$wdkUmInc`" /I`"$wdkSharedInc`" " +
        "/Fo`"$objIdd`" /Fd`"$objDir\AfarVDD_iddcx.vc.pdb`" `"$srcIdd`"")
    'if errorlevel 1 exit /b 1'
    ("link.exe /nologo /DLL /MACHINE:X64 /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF " +
        "/DEBUG:NONE /IMPLIB:`"$objDir\AfarVDD.lib`" /OUT:`"$dllFile`" `"$objCore`" `"$objIdd`" `"$wdfLib`" `"$iddLib`" " +
        "ntdll.lib d3d11.lib dxgi.lib dxguid.lib ole32.lib user32.lib advapi32.lib kernel32.lib")
    'if errorlevel 1 exit /b 1'
)
[IO.File]::WriteAllLines($buildBat, $batLines, (New-Object System.Text.UTF8Encoding($false)))

& cmd.exe /d /s /c "`"$buildBat`""
if ($LASTEXITCODE -ne 0) {
    throw "AfarVDD.dll compile/link failed (exit $LASTEXITCODE)"
}

Write-Host "[build_vdd] Stamping AfarVDD.inf -> $stagedInf..."
Copy-Item -LiteralPath $srcInf -Destination $stagedInf -Force
& $stampinf -f $stagedInf -a amd64 -k 1.9 -u 2.31.0 -d * -v $DriverVersion
if ($LASTEXITCODE -ne 0) {
    throw "stampinf.exe failed (exit $LASTEXITCODE)"
}

Write-Host "[build_vdd] Generating catalog AfarVDD.cat via Inf2Cat..."
& $inf2cat /driver:"$OutDir" /os:10_x64
if ($LASTEXITCODE -ne 0) {
    throw "Inf2Cat.exe failed (exit $LASTEXITCODE)"
}

$catFile = Join-Path $OutDir 'AfarVDD.cat'
$rawCat = Get-ChildItem -Path $OutDir -Filter 'afarvdd.cat' -ErrorAction SilentlyContinue | Select-Object -First 1
if ($rawCat -and ($rawCat.Name -cne 'AfarVDD.cat')) {
    $tmpCat = Join-Path $OutDir 'AfarVDD.cat.tmp'
    Move-Item -LiteralPath $rawCat.FullName -Destination $tmpCat -Force
    Move-Item -LiteralPath $tmpCat -Destination $catFile -Force
}
foreach ($artifact in @($dllFile, $stagedInf, $catFile)) {
    if (-not (Test-Path $artifact)) {
        throw "Expected output artifact missing: $artifact"
    }
    $fi = Get-Item -LiteralPath $artifact
    Write-Host ("[build_vdd] OK: {0} ({1} bytes)" -f $fi.Name, $fi.Length)
}
Write-Host "[build_vdd] PASS -> $OutDir"
