<#
.SYNOPSIS
  Optional local developer test-signing helper for AfarVDD driver package.

.DESCRIPTION
  Non-invasive helper script that ONLY runs when explicitly invoked by the user in an
  elevated Administrator PowerShell session. It:
    1. Reuses or creates a local code-signing test certificate (CN=Afar Local Dev Driver)
       in Cert:\LocalMachine\My.
    2. Exports the public certificate (.cer) for inspection/distribution on test machines
       and (unless -SkipTrustStore is passed) imports it into LocalMachine\Root and
       LocalMachine\TrustedPublisher.
    3. Signs staged AfarVDD.{dll,cat} artifacts with signtool.exe
       using SHA-256 digests.
    4. Leaves Windows boot configuration untouched unless -EnableTestSigning is explicitly
       passed (bcdedit /set testsigning on).

.EXAMPLE
  # Sign built driver packages without touching bcdedit:
  .\driver\win\sign_dev_drivers.ps1

.EXAMPLE
  # Sign built driver packages and explicitly opt in to Windows test-signing mode:
  .\driver\win\sign_dev_drivers.ps1 -EnableTestSigning
#>
[CmdletBinding()]
param(
    [string]$VddDir = '',
    [string]$CertSubject = 'CN=Afar Local Dev Driver',
    [string]$CertOutPath = '',
    [string]$SignToolPath = '',
    [string]$TimestampUrl = '',
    [switch]$SkipTrustStore,
    [switch]$EnableTestSigning
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-FileCaseInsensitive([string]$Dir, [string]$FileName) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return $null }
    $target = $FileName.ToLowerInvariant()
    foreach ($item in Get-ChildItem -LiteralPath $Dir -File -ErrorAction SilentlyContinue) {
        if ($item.Name.ToLowerInvariant() -eq $target) {
            return $item.FullName
        }
    }
    return $null
}

function Resolve-SignTool([string]$ExplicitPath) {
    if ($ExplicitPath) {
        if (-not (Test-Path -LiteralPath $ExplicitPath -PathType Leaf)) {
            throw "signtool.exe not found at -SignToolPath: $ExplicitPath"
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $searchRoots = @()
    if ($env:AFAR_WDK_ROOT) {
        $searchRoots += (Join-Path $env:AFAR_WDK_ROOT 'bin')
    }
    $searchRoots += 'C:\Program Files (x86)\Windows Kits\10\bin'
    $searchRoots += 'C:\Program Files\Windows Kits\10\bin'

    foreach ($root in $searchRoots) {
        if (-not (Test-Path -LiteralPath $root -PathType Container)) { continue }
        $versions = Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
            Sort-Object { [version]$_.Name } -Descending
        foreach ($ver in $versions) {
            foreach ($arch in @('x64', 'x86')) {
                $cand = Join-Path $ver.FullName "$arch\signtool.exe"
                if (Test-Path -LiteralPath $cand -PathType Leaf) {
                    return $cand
                }
            }
        }
        $direct = Join-Path $root 'x64\signtool.exe'
        if (Test-Path -LiteralPath $direct -PathType Leaf) {
            return $direct
        }
    }

    $cmd = Get-Command 'signtool.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source) {
        return $cmd.Source
    }
    throw 'signtool.exe not found. Install Windows 10/11 SDK or pass -SignToolPath.'
}

function Get-OrCreateDevCert([string]$Subject) {
    $now = Get-Date
    $existing = Get-ChildItem -Path 'Cert:\LocalMachine\My' -ErrorAction Stop |
        Where-Object {
            $_.Subject -eq $Subject -and
            $_.HasPrivateKey -and
            $_.NotAfter -gt $now.AddDays(7) -and
            ($_.EnhancedKeyUsageList | Where-Object { $_.ObjectId -eq '1.3.6.1.5.5.7.3.3' })
        } |
        Sort-Object NotAfter -Descending |
        Select-Object -First 1

    if ($existing) {
        Write-Host "[sign_dev_drivers] Reusing existing local dev certificate: $($existing.Subject) (Thumbprint=$($existing.Thumbprint), Expires=$($existing.NotAfter.ToString('yyyy-MM-dd')))"
        return $existing
    }

    Write-Host "[sign_dev_drivers] Creating new local dev code-signing certificate: $Subject"
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $Subject `
        -FriendlyName 'Afar Local Dev Driver Signing' `
        -CertStoreLocation 'Cert:\LocalMachine\My' `
        -KeyAlgorithm RSA `
        -KeyLength 2048 `
        -HashAlgorithm SHA256 `
        -KeyExportPolicy NonExportable `
        -NotAfter $now.AddYears(3)
    Write-Host "[sign_dev_drivers] Created certificate: Thumbprint=$($cert.Thumbprint)"
    return $cert
}

function Ensure-TrustedCert([string]$CerPath, [string]$Thumbprint) {
    foreach ($storeName in @('Root', 'TrustedPublisher')) {
        $storePath = "Cert:\LocalMachine\$storeName"
        $already = Get-ChildItem -Path $storePath -ErrorAction Stop |
            Where-Object { $_.Thumbprint -eq $Thumbprint } |
            Select-Object -First 1
        if ($already) {
            Write-Host "[sign_dev_drivers] Certificate already trusted in $storePath"
        } else {
            Import-Certificate -FilePath $CerPath -CertStoreLocation $storePath | Out-Null
            Write-Host "[sign_dev_drivers] Imported certificate into $storePath"
        }
    }
}

function Invoke-SignFile([string]$SignTool, [string]$Thumbprint, [string]$FilePath, [string]$TsUrl) {
    $signArgs = @(
        'sign',
        '/v',
        '/fd', 'SHA256',
        '/s', 'My',
        '/sm',
        '/sha1', $Thumbprint
    )
    if ($TsUrl) {
        $signArgs += @('/tr', $TsUrl, '/td', 'SHA256')
    }
    $signArgs += $FilePath

    Write-Host "[sign_dev_drivers] Signing: $FilePath"
    & $SignTool @signArgs
    if ($LASTEXITCODE -ne 0) {
        throw "signtool sign failed for $FilePath (exit $LASTEXITCODE)"
    }
}

if (-not (Test-IsAdministrator)) {
    throw 'Administrator privileges are required. Re-run this script from an elevated Administrator PowerShell prompt.'
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $scriptDir '..\..')).Path
if (-not $VddDir) {
    $VddDir = Join-Path $repoRoot 'build\vdd-pkg'
}
if (-not $CertOutPath) {
    $CertOutPath = Join-Path $repoRoot 'build\dev-certs\AfarLocalDevDriver.cer'
}

$signTool = Resolve-SignTool $SignToolPath
Write-Host "[sign_dev_drivers] Using signtool: $signTool"

$targets = New-Object System.Collections.Generic.List[string]

$vddDll = Find-FileCaseInsensitive $VddDir 'AfarVDD.dll'
$vddCat = Find-FileCaseInsensitive $VddDir 'AfarVDD.cat'
if ($vddDll -or $vddCat) {
    if (-not ($vddDll -and $vddCat)) {
        throw "Incomplete AfarVDD package in $VddDir (expected both AfarVDD.dll and AfarVDD.cat)"
    }
    $targets.Add($vddDll)
    $targets.Add($vddCat)
} else {
    Write-Host "[sign_dev_drivers] Note: AfarVDD package not found in $VddDir (skipping)"
}

if ($targets.Count -eq 0) {
    throw "No driver package found to sign. Build AfarVDD ($VddDir) first."
}

$cert = Get-OrCreateDevCert $CertSubject

$certOutDir = Split-Path -Parent $CertOutPath
if ($certOutDir) {
    New-Item -ItemType Directory -Force -Path $certOutDir | Out-Null
}
Export-Certificate -Cert $cert -FilePath $CertOutPath -Type CERT -Force | Out-Null
Write-Host "[sign_dev_drivers] Exported public certificate: $CertOutPath"

if (-not $SkipTrustStore) {
    Ensure-TrustedCert $CertOutPath $cert.Thumbprint
} else {
    Write-Host '[sign_dev_drivers] Skipped LocalMachine\Root & TrustedPublisher import (-SkipTrustStore).'
}

foreach ($file in $targets) {
    Invoke-SignFile $signTool $cert.Thumbprint $file $TimestampUrl
}

if (-not $SkipTrustStore) {
    foreach ($file in $targets) {
        & $signTool verify /pa /v $file | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "signtool verify /pa failed for $file (exit $LASTEXITCODE)"
        }
        Write-Host "[sign_dev_drivers] Verified signature: $file"
    }
}

if ($EnableTestSigning) {
    $bcdedit = Join-Path $env:SystemRoot 'System32\bcdedit.exe'
    Write-Host '[sign_dev_drivers] Enabling Windows test-signing mode (-EnableTestSigning specified)...'
    & $bcdedit /set testsigning on
    if ($LASTEXITCODE -ne 0) {
        throw "bcdedit /set testsigning on failed (exit $LASTEXITCODE). Secure Boot may need to be disabled in UEFI."
    }
    Write-Host '[sign_dev_drivers] Test-signing enabled. A REBOOT is required before Windows loads test-signed drivers.'
    Write-Host '[sign_dev_drivers] To revert later: bcdedit /set testsigning off'
} else {
    Write-Host '[sign_dev_drivers] Boot config untouched (bcdedit was NOT modified).'
    Write-Host '[sign_dev_drivers] On a local test machine without EV/WHQL signing, enable test mode manually if needed:'
    Write-Host '  bcdedit /set testsigning on   (reboot required; revert via: bcdedit /set testsigning off)'
}

Write-Host "[sign_dev_drivers] PASS ($($targets.Count) files signed)."
