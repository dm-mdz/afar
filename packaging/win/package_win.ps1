# SPDX-License-Identifier: Apache-2.0
# Stage Windows release payload (afar-agent.exe, afar-viewer.exe, WebView2Loader.dll, top-level ui/)
# and optionally build NSIS installer with desktop shortcut unchecked by default.
[CmdletBinding()]
param(
    [string]$BuildDir = 'build\release',
    [string]$StageDir = 'dist\win-stage',
    [string]$OutInstaller = '',
    [string]$WebView2Loader = '',
    [string]$AppVersion = '0.6.4',
    [ValidateSet('0','1')][string]$HasVdd = '0'
)

$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding($false)
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$binDir = Join-Path $repoRoot (Join-Path $BuildDir 'bin')
$uiSrc = Join-Path $repoRoot 'ui'
$stageAbs = if ([IO.Path]::IsPathRooted($StageDir)) { $StageDir } else { Join-Path $repoRoot $StageDir }

$agentExe = Join-Path $binDir 'afar-agent.exe'
$viewerExe = Join-Path $binDir 'afar-viewer.exe'
if (![IO.File]::Exists($agentExe)) { throw "Missing binary: $agentExe" }
if (![IO.File]::Exists($viewerExe)) { throw "Missing binary: $viewerExe" }

$uiFiles = @('index.html', 'style.css', 'i18n.js', 'arrange.js', 'app.js', 'hud.html', 'hud_arrange.css', 'hud_arrange.js', 'shim_desktop.js')
foreach ($f in $uiFiles) {
    $src = Join-Path $uiSrc $f
    if (![IO.File]::Exists($src)) { throw "Missing shared UI asset: $src" }
}

if ([IO.Directory]::Exists($stageAbs)) { [IO.Directory]::Delete($stageAbs, $true) }
[void][IO.Directory]::CreateDirectory($stageAbs)
$uiDst = Join-Path $stageAbs 'ui'
[void][IO.Directory]::CreateDirectory($uiDst)

Copy-Item -LiteralPath $agentExe -Destination (Join-Path $stageAbs 'afar-agent.exe')
Copy-Item -LiteralPath $viewerExe -Destination (Join-Path $stageAbs 'afar-viewer.exe')
foreach ($f in $uiFiles) {
    Copy-Item -LiteralPath (Join-Path $uiSrc $f) -Destination (Join-Path $uiDst $f)
}

$resolvedWv2 = ''
if ($WebView2Loader -and [IO.File]::Exists($WebView2Loader)) {
    $resolvedWv2 = $WebView2Loader
} elseif ($env:AF_WEBVIEW2_LOADER -and [IO.File]::Exists($env:AF_WEBVIEW2_LOADER)) {
    $resolvedWv2 = $env:AF_WEBVIEW2_LOADER
} elseif ([IO.File]::Exists((Join-Path $binDir 'WebView2Loader.dll'))) {
    $resolvedWv2 = Join-Path $binDir 'WebView2Loader.dll'
} else {
    $wv2Candidates = @(
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\Markdown\runtimes\win-x64\native\WebView2Loader.dll',
        'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\Markdown\runtimes\win-x64\native\WebView2Loader.dll',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\IDE\CommonExtensions\Microsoft\Markdown\runtimes\win-x64\native\WebView2Loader.dll',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\Common7\IDE\CommonExtensions\Microsoft\Markdown\runtimes\win-x64\native\WebView2Loader.dll',
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\Web\WebView2\runtimes\win-x64\native\WebView2Loader.dll'
    )
    foreach ($cand in $wv2Candidates) {
        if ([IO.File]::Exists($cand)) {
            $resolvedWv2 = $cand
            break
        }
    }
    if (!$resolvedWv2 -and $env:USERPROFILE) {
        $nugetRoot = Join-Path $env:USERPROFILE '.nuget\packages\microsoft.web.webview2'
        if ([IO.Directory]::Exists($nugetRoot)) {
            $nugetMatch = Get-ChildItem -LiteralPath $nugetRoot -Filter 'WebView2Loader.dll' -Recurse -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -match '(\\win-x64\\native\\|\\build\\native\\x64\\)WebView2Loader\.dll$' } |
                Sort-Object FullName -Descending | Select-Object -First 1
            if ($nugetMatch) { $resolvedWv2 = $nugetMatch.FullName }
        }
    }
}
if ($resolvedWv2) {
    Copy-Item -LiteralPath $resolvedWv2 -Destination (Join-Path $stageAbs 'WebView2Loader.dll')
    Write-Host "[win-pkg] Bundled WebView2Loader.dll <- $resolvedWv2"
} else {
    Write-Warning '[win-pkg] WebView2Loader.dll not found; pass -WebView2Loader <path> or set AF_WEBVIEW2_LOADER'
}

$artifacts = @()
foreach ($file in (Get-ChildItem -LiteralPath $stageAbs -File -Recurse | Sort-Object FullName)) {
    $rel = $file.FullName.Substring($stageAbs.Length + 1).Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $artifacts += @{ path = $rel; sha256 = $hash; bytes = [int64]$file.Length }
}
$manifestObj = @{
    schemaVersion  = 1
    productVersion = $AppVersion
    target         = 'win32-x64'
    desktopShortcutDefault = $false
    artifacts      = $artifacts
}
$manifestPath = Join-Path $stageAbs 'release-manifest.json'
[IO.File]::WriteAllText($manifestPath, (ConvertTo-Json -InputObject $manifestObj -Depth 6), $utf8)
Write-Host "[win-pkg] Staged $($artifacts.Count) artifact(s) -> $stageAbs"

if ($OutInstaller) {
    $makensis = Get-Command 'makensis.exe' -ErrorAction SilentlyContinue
    if (!$makensis) { throw 'makensis.exe not found in PATH' }
    $nsi = Join-Path $repoRoot 'build-res\installer.nsi'
    $outAbs = if ([IO.Path]::IsPathRooted($OutInstaller)) { $OutInstaller } else { Join-Path $repoRoot $OutInstaller }
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($outAbs))
    & $makensis.Source "/DAPP_VERSION=$AppVersion" "/DSTAGE_DIR=$stageAbs" "/DOUT_FILE=$outAbs" "/DHAS_VDD=$HasVdd" $nsi
    if ($LASTEXITCODE -ne 0) { throw "makensis failed ($LASTEXITCODE)" }
    Write-Host "[win-pkg] Built installer -> $outAbs"
}
