[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install','Uninstall')][string]$Mode,
    [Parameter(Mandatory)][string]$InstallDir,
    [string]$Payload,
    [ValidateSet('0','1')][string]$DesktopShortcut = '0',
    [ValidateSet('0','1')][string]$InstallService = '0',
    [ValidateSet('0','1')][string]$InstallVdd = '0',
    [string]$AppVersion = '0.6.5'
)

$ErrorActionPreference = 'Stop'
$script:code = 21
$script:txn = $null
$utf8 = New-Object System.Text.UTF8Encoding($false)
$appKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\com.afar.host'
$app = 'afar-agent.exe'
$viewer = 'afar-viewer.exe'
$uninstaller = 'Uninstall Afar.exe'
$own = '.afar-install.json'
$svcName = 'AfarService'
$vddRelInf = 'driver\AfarVDD\AfarVDD.inf'
$reg = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser', 'Registry32')
$local = [Environment]::GetFolderPath('LocalApplicationData')
$work = Join-Path $local 'AfarInstaller'
$journal = Join-Path $work 'transaction.json'

function Below([string]$child, [string]$parent) {
    return $child.StartsWith($parent.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)
}

function CheckedPath([string]$value) {
    if ($value -notmatch '^[A-Za-z]:\\' -or $value.Substring(2).Contains(':')) {
        throw 'Expected an absolute local path'
    }
    $path = [IO.Path]::GetFullPath($value).TrimEnd('\')
    $drive = [IO.Path]::GetPathRoot($value)
    if ($path -eq $drive.TrimEnd('\')) { throw 'Drive root is forbidden' }
    $cursor = $drive
    foreach ($part in $path.Substring($drive.Length).Split('\')) {
        if ($part -match '[. ]$|^(?i:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)') {
            throw 'Invalid Windows path component'
        }
        $cursor = Join-Path $cursor $part
        $entry = Get-Item -LiteralPath $cursor -Force -ErrorAction SilentlyContinue
        if ($entry -and ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'Reparse points are forbidden'
        }
        if ($entry -and $cursor -ne $path -and !$entry.PSIsContainer) { throw 'Expected a directory ancestor' }
    }
    return $path
}

function Under([string]$root, [string]$relative) {
    $path = CheckedPath (Join-Path $root $relative)
    if (!(Below $path $root)) { throw 'Path escapes its root' }
    return $path
}

function CheckInstallRoot([string]$root) {
    foreach ($item in @($env:WINDIR, $env:ProgramFiles, [Environment]::GetFolderPath('ApplicationData'),
        (Join-Path $local 'Afar'), $work)) {
        if ($item -and ($root -eq $item -or (Below $root $item) -or (Below $item $root))) {
            throw 'Install root overlaps protected user or system data'
        }
    }
}

function Parent([string]$file) {
    [void][IO.Directory]::CreateDirectory((CheckedPath ([IO.Path]::GetDirectoryName($file))))
}

function JsonWrite([string]$file, $value) {
    $temp = CheckedPath "$file.new"
    [IO.File]::WriteAllText($temp, (ConvertTo-Json -InputObject $value -Depth 12 -Compress), $utf8)
    if ([IO.File]::Exists($file)) { [IO.File]::Replace($temp, $file, [NullString]::Value) }
    else { [IO.File]::Move($temp, $file) }
}

function Save { JsonWrite $journal $script:txn }

function IsAdministrator {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($id)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function RegState($base, [string]$key, [string]$name) {
    $row = @{ keyExists = $false; exists = $false; kind = ''; value = $null }
    $entry = $base.OpenSubKey($key, $false)
    if (!$entry) { return $row }
    try {
        $row.keyExists = $true
        if ($entry.GetValueNames() -contains $name) {
            $row.exists = $true
            $row.kind = $entry.GetValueKind($name).ToString()
            $row.value = $entry.GetValue($name, $null, 'DoNotExpandEnvironmentNames')
        }
        return $row
    } finally { $entry.Dispose() }
}

function EqualValue($a, $b) {
    if ([bool]$a.exists -ne [bool]$b.exists) { return $false }
    return (!$a.exists -or ($a.kind -eq $b.kind -and $a.value -ceq $b.value))
}

function RegApply([string]$key, [string]$name, $value) {
    if ($value.exists) {
        $entry = $reg.CreateSubKey($key)
        try { $entry.SetValue($name, $value.value, [Microsoft.Win32.RegistryValueKind]$value.kind) }
        finally { $entry.Dispose() }
        return
    }
    $entry = $reg.OpenSubKey($key, $true)
    if (!$entry) { return }
    try {
        $entry.DeleteValue($name, $false)
        $empty = $entry.ValueCount -eq 0 -and $entry.SubKeyCount -eq 0
    } finally { $entry.Dispose() }
    if ($empty -and !$value.keyExists) { $reg.DeleteSubKey($key, $false) }
}

function RegChange([string]$key, [string]$name, $before, $after) {
    $script:code = 24
    if (!(EqualValue (RegState $reg $key $name) $before)) { throw 'Registry changed since preflight' }
    $script:txn.registry += @{ key = $key; name = $name; before = $before; after = $after }
    Save
    RegApply $key $name $after
    if (!(EqualValue (RegState $reg $key $name) $after)) { throw 'Registry readback mismatch' }
}

function HashFile([string]$file) {
    if (![IO.File]::Exists($file)) { return '' }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($file)
    try {
        return ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '').ToUpperInvariant()
    } finally {
        $stream.Dispose()
        $sha.Dispose()
    }
}

function FileChange([string]$dest, [string]$source) {
    [void](CheckedPath $dest)
    if ([IO.Directory]::Exists($dest)) { throw 'File target is a directory' }
    $before = HashFile $dest
    $after = if ($source) { HashFile (CheckedPath $source) } else { '' }
    if ($source -and !$after) { throw 'Transaction source is missing' }
    if ($before -eq $after) { return }
    $backupName = 'backup-' + @($script:txn.files).Count
    if ($before) { [IO.File]::Copy($dest, (Under $work $backupName), $true) }
    $script:txn.files += @{ path = $dest; backup = $backupName; before = $before; after = $after }
    Save
    if (!$source) { [IO.File]::Delete($dest); return }
    Parent $dest
    $temp = CheckedPath "$dest.afar-$($script:txn.id).tmp"
    [IO.File]::Copy($source, $temp)
    if ((HashFile $temp) -ne $after) { throw 'Staged file digest changed' }
    if ($before) { [IO.File]::Replace($temp, $dest, [NullString]::Value) }
    else { [IO.File]::Move($temp, $dest) }
}

function GetAfarService {
    return Get-Service -Name $svcName -ErrorAction SilentlyContinue
}

function FindInstalledVddOemInf {
    try {
        $pnp = Join-Path $env:SystemRoot 'System32\pnputil.exe'
        if (![IO.File]::Exists($pnp)) { return '' }
        $raw = & $pnp /enum-drivers 2>$null
        if (!$raw) { return '' }
        $published = ''
        foreach ($line in $raw) {
            if ($line -match '(oem\d+\.inf)') {
                $published = $Matches[1]
            } elseif ($published -and $line -match '(?i)afarvdd\.inf') {
                return $published
            }
        }
    } catch {}
    return ''
}

function RunElevatedAction([hashtable]$spec) {
    $script:code = 26
    $specPath = Under $work 'elevated-spec.json'
    $outPath = Under $work 'elevated-result.json'
    $helperPath = Under $work 'elevated-helper.ps1'
    if ([IO.File]::Exists($outPath)) { [IO.File]::Delete($outPath) }
    JsonWrite $specPath $spec

    $helperBody = @'
param([string]$SpecPath, [string]$OutPath)
$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding($false)
$spec = Get-Content -LiteralPath $SpecPath -Raw -Encoding UTF8 | ConvertFrom-Json
$res = @{
    ok = $false
    serviceInstalled = $false
    vddInstalled = $false
    vddOemInf = ''
    message = ''
}

function WriteRes {
    [IO.File]::WriteAllText($OutPath, (ConvertTo-Json -InputObject $res -Depth 6 -Compress), $utf8)
}

function ExecChecked([string]$exe, [string[]]$argList) {
    $out = & $exe @argList 2>&1 | Out-String
    $ec = $LASTEXITCODE
    return @{ code = $ec; out = $out.Trim() }
}

function FindVddInf {
    $pnp = Join-Path $env:SystemRoot 'System32\pnputil.exe'
    if (![IO.File]::Exists($pnp)) { return '' }
    $raw = & $pnp /enum-drivers 2>$null
    $pub = ''
    foreach ($line in $raw) {
        if ($line -match '(oem\d+\.inf)') { $pub = $Matches[1] }
        elseif ($pub -and $line -match '(?i)afarvdd\.inf') { return $pub }
    }
    return ''
}

function FindVddDeviceInstances {
    $out = @()
    try {
        $devs = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
            $_.InstanceId -like 'ROOT\DISPLAY\*' -and
            (($_.HardwareID -contains 'Root\AfarVDD') -or ($_.FriendlyName -like 'Afar Virtual Display*'))
        }
        foreach ($d in $devs) {
            if ($d.InstanceId) { $out += [string]$d.InstanceId }
        }
    } catch {}
    return $out
}

function RemoveVddDeviceNodes {
    $pnp = Join-Path $env:SystemRoot 'System32\pnputil.exe'
    if (![IO.File]::Exists($pnp)) { return }
    foreach ($inst in (FindVddDeviceInstances)) {
        [void](ExecChecked $pnp @('/remove-device', $inst, '/subtree'))
    }
}

function EnsureSetupApiType {
    if (!('AfarDriverSetupApi' -as [type])) {
        $csCode = @(
            'using System;'
            'using System.Runtime.InteropServices;'
            'public static class AfarDriverSetupApi {'
            '    private const uint SPDRP_HARDWAREID = 0x00000001;'
            '    private const uint DIF_REGISTERDEVICE = 0x00000019;'
            '    private const uint DICD_GENERATE_ID = 0x00000001;'
            '    private const uint INSTALLFLAG_FORCE = 0x00000001;'
            '    [StructLayout(LayoutKind.Sequential)]'
            '    private struct SP_DEVINFO_DATA { public uint cbSize; public Guid ClassGuid; public uint DevInst; public IntPtr Reserved; }'
            '    [DllImport("setupapi.dll", SetLastError = true)]'
            '    private static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid classGuid, IntPtr hwndParent);'
            '    [DllImport("setupapi.dll", SetLastError = true)]'
            '    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);'
            '    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]'
            '    private static extern bool SetupDiCreateDeviceInfoW(IntPtr deviceInfoSet, string deviceName, ref Guid classGuid, string deviceDescription, IntPtr hwndParent, uint creationFlags, ref SP_DEVINFO_DATA deviceInfoData);'
            '    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]'
            '    private static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr deviceInfoSet, ref SP_DEVINFO_DATA deviceInfoData, uint property, byte[] propertyBuffer, uint propertyBufferSize);'
            '    [DllImport("setupapi.dll", SetLastError = true)]'
            '    private static extern bool SetupDiCallClassInstaller(uint installFunction, IntPtr deviceInfoSet, ref SP_DEVINFO_DATA deviceInfoData);'
            '    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]'
            '    private static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwndParent, string hardwareId, string fullInfPath, uint installFlags, out bool rebootRequired);'
            '    public static void InstallRootDevice(string classGuidStr, string deviceName, string deviceDescription, string hardwareId, string infPath, string driverLabel) {'
            '        Guid cls = new Guid(classGuidStr);'
            '        IntPtr devSet = SetupDiCreateDeviceInfoList(ref cls, IntPtr.Zero);'
            '        if (devSet == IntPtr.Zero || devSet == new IntPtr(-1)) { throw new InvalidOperationException("SetupDiCreateDeviceInfoList failed: " + Marshal.GetLastWin32Error()); }'
            '        try {'
            '            SP_DEVINFO_DATA data = new SP_DEVINFO_DATA();'
            '            data.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));'
            '            if (!SetupDiCreateDeviceInfoW(devSet, deviceName, ref cls, deviceDescription, IntPtr.Zero, DICD_GENERATE_ID, ref data)) { throw new InvalidOperationException("SetupDiCreateDeviceInfoW failed: " + Marshal.GetLastWin32Error()); }'
            '            byte[] hwBytes = System.Text.Encoding.Unicode.GetBytes(hardwareId + "\0\0");'
            '            if (!SetupDiSetDeviceRegistryPropertyW(devSet, ref data, SPDRP_HARDWAREID, hwBytes, (uint)hwBytes.Length)) { throw new InvalidOperationException("SetupDiSetDeviceRegistryPropertyW failed: " + Marshal.GetLastWin32Error()); }'
            '            if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devSet, ref data)) { throw new InvalidOperationException("SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed: " + Marshal.GetLastWin32Error()); }'
            '            bool reboot = false;'
            '            if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hardwareId, infPath, INSTALLFLAG_FORCE, out reboot)) {'
            '                int err = Marshal.GetLastWin32Error();'
            '                throw new InvalidOperationException("UpdateDriverForPlugAndPlayDevicesW failed (" + err + "); " + driverLabel + " requires an EV/WHQL signature or an environment with test-signing/trusted publisher enabled");'
            '            }'
            '        } finally { SetupDiDestroyDeviceInfoList(devSet); }'
            '    }'
            '}'
        ) -join "`n"
        Add-Type -TypeDefinition $csCode
    }
}

function EnsureVddDeviceNode([string]$infPath) {
    if ((FindVddDeviceInstances).Count -gt 0) { return }
    EnsureSetupApiType
    [AfarDriverSetupApi]::InstallRootDevice('4d36e968-e325-11ce-bfc1-08002be10318', 'DISPLAY', 'Afar Virtual Display Adapter', 'Root\AfarVDD', $infPath, 'AfarVDD')
}

function RollbackElevatedInstall {
    $pnpLocal = Join-Path $env:SystemRoot 'System32\pnputil.exe'
    if ($res.vddInstalled -or $res.vddOemInf) {
        RemoveVddDeviceNodes
        if ($res.vddOemInf) {
            [void](ExecChecked $pnpLocal @('/delete-driver', $res.vddOemInf, '/uninstall', '/force'))
            $res.vddOemInf = ''
        }
        $res.vddInstalled = $false
    }
    if ($res.serviceInstalled) {
        [void](ExecChecked $spec.appFile @('service', 'stop'))
        [void](ExecChecked $spec.appFile @('service', 'uninstall'))
        $res.serviceInstalled = $false
    }
}

try {
    $pnp = Join-Path $env:SystemRoot 'System32\pnputil.exe'
    $sc = Join-Path $env:SystemRoot 'System32\sc.exe'
    if ($spec.action -eq 'StopService') {
        if ($spec.appFile -and [IO.File]::Exists($spec.appFile)) {
            [void](ExecChecked $spec.appFile @('service', 'stop'))
        } else {
            [void](ExecChecked $sc @('stop', $spec.svcName))
        }
        $deadline = [DateTime]::UtcNow.AddSeconds(10)
        while ([DateTime]::UtcNow -lt $deadline) {
            $svc = Get-Service -Name $spec.svcName -ErrorAction SilentlyContinue
            if (!$svc -or $svc.Status -eq 'Stopped') { break }
            Start-Sleep -Milliseconds 250
        }
        $res.ok = $true
    } elseif ($spec.action -eq 'Install') {
        if ($spec.doService) {
            $existingSvc = Get-Service -Name $spec.svcName -ErrorAction SilentlyContinue
            if ($existingSvc) {
                [void](ExecChecked $spec.appFile @('service', 'stop'))
                [void](ExecChecked $sc @('stop', $spec.svcName))
                [void](ExecChecked $spec.appFile @('service', 'uninstall'))
                [void](ExecChecked $sc @('delete', $spec.svcName))
                Start-Sleep -Milliseconds 500
            }
            $r1 = ExecChecked $spec.appFile @('service', 'install')
            if ($r1.code -ne 0) { throw "service install failed ($($r1.code)): $($r1.out)" }
            $r2 = ExecChecked $spec.appFile @('service', 'start')
            if ($r2.code -ne 0) {
                [void](ExecChecked $spec.appFile @('service', 'uninstall'))
                throw "service start failed ($($r2.code)): $($r2.out)"
            }
            $res.serviceInstalled = $true
        }
        if ($spec.doVdd -and $spec.vddInf -and [IO.File]::Exists($spec.vddInf)) {
            $r3 = ExecChecked $pnp @('/add-driver', $spec.vddInf, '/install')
            # pnputil returns 0 (success), 3010 (reboot required), or 259 (staged, awaiting root device node)
            if ($r3.code -notin @(0, 259, 3010)) {
                RollbackElevatedInstall
                throw "AfarVDD pnputil install failed ($($r3.code), verify test-signing or EV/WHQL driver signature): $($r3.out)"
            }
            if ($r3.out -match '(oem\d+\.inf)') {
                $res.vddOemInf = $Matches[1]
            } else {
                $res.vddOemInf = FindVddInf
            }
            try {
                EnsureVddDeviceNode $spec.vddInf
            } catch {
                RemoveVddDeviceNodes
                RollbackElevatedInstall
                throw
            }
            $res.vddInstalled = $true
        }
        $res.ok = $true
    } elseif ($spec.action -eq 'Uninstall') {
        if ($spec.doService) {
            if ($spec.appFile -and [IO.File]::Exists($spec.appFile)) {
                [void](ExecChecked $spec.appFile @('service', 'stop'))
                $ru = ExecChecked $spec.appFile @('service', 'uninstall')
                if ($ru.code -ne 0) { [void](ExecChecked $sc @('delete', $spec.svcName)) }
            } else {
                [void](ExecChecked $sc @('stop', $spec.svcName))
                [void](ExecChecked $sc @('delete', $spec.svcName))
            }
        }
        if ($spec.doVdd) {
            RemoveVddDeviceNodes
            $oem = $spec.vddOemInf
            if (!$oem) { $oem = FindVddInf }
            if ($oem) {
                [void](ExecChecked $pnp @('/delete-driver', $oem, '/uninstall', '/force'))
            }
        }
        $res.ok = $true
    } else {
        throw "Unknown elevated action: $($spec.action)"
    }
} catch {
    $res.ok = $false
    $res.message = $_.Exception.Message
    if ($spec.action -eq 'Install') {
        try { RollbackElevatedInstall } catch {}
    }
}
WriteRes
if ($res.ok) { exit 0 } else { exit 1 }
'@
    [IO.File]::WriteAllText($helperPath, $helperBody, $utf8)
    $psExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if ([Environment]::Is64BitOperatingSystem -and ![Environment]::Is64BitProcess) {
        $sysnativePs = Join-Path $env:SystemRoot 'Sysnative\WindowsPowerShell\v1.0\powershell.exe'
        if ([IO.File]::Exists($sysnativePs)) { $psExe = $sysnativePs }
    }
    $argStr = "-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$helperPath`" -SpecPath `"$specPath`" -OutPath `"$outPath`""

    try {
        if (IsAdministrator) {
            $proc = Start-Process -FilePath $psExe -ArgumentList $argStr -WindowStyle Hidden -Wait -PassThru
        } else {
            $proc = Start-Process -FilePath $psExe -ArgumentList $argStr -Verb RunAs -WindowStyle Hidden -Wait -PassThru
        }
    } catch {
        throw "Administrator elevation was cancelled or failed: $($_.Exception.Message)"
    }

    if (![IO.File]::Exists($outPath)) {
        throw "Elevated helper exited without result (exit $($proc.ExitCode))"
    }
    $resultObj = Get-Content -LiteralPath $outPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if (!$resultObj.ok) {
        throw "Elevated $($spec.action) failed: $($resultObj.message)"
    }
    return $resultObj
}

function CheckIdle([string]$root, [bool]$forceStop) {
    $appPath = Under $root $app
    $svc = GetAfarService
    if ($svc -and $svc.Status -ne 'Stopped') {
        $svcReg = Get-ItemProperty -Path "HKLM:\SYSTEM\CurrentControlSet\Services\$svcName" -ErrorAction SilentlyContinue
        if ($svcReg -and $svcReg.ImagePath -and $svcReg.ImagePath.IndexOf($root, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            Write-Host "Stopping running $svcName before file operation..."
            [void](RunElevatedAction @{ action = 'StopService'; appFile = $appPath; svcName = $svcName })
        }
    }

    $viewerPath = Under $root $viewer
    $viewerProcs = @()
    foreach ($row in (Get-CimInstance Win32_Process -Filter "Name='$viewer'")) {
        if (!$row.ExecutablePath -or $row.ExecutablePath -ne $viewerPath) { continue }
        $proc = Get-Process -Id $row.ProcessId -ErrorAction SilentlyContinue
        if ($proc -and $proc.Path -eq $viewerPath) { $viewerProcs += $proc }
    }
    if ($viewerProcs.Count -gt 0 -and [IO.File]::Exists($viewerPath)) {
        try {
            $qProc = Start-Process -FilePath $viewerPath -ArgumentList 'quit' -WindowStyle Hidden -PassThru -ErrorAction SilentlyContinue
            if ($qProc) { [void]$qProc.WaitForExit(1500) }
        } catch {}
    }
    foreach ($proc in $viewerProcs) {
        if ($proc.HasExited) { continue }
        if (!$proc.WaitForExit(1500)) {
            if ($forceStop) {
                try {
                    $proc.Kill()
                    [void]$proc.WaitForExit(3000)
                } catch {}
            } else {
                throw 'Installation in use; close Afar Viewer and retry'
            }
        }
    }

    $owned = @($appPath)
    foreach ($row in (Get-CimInstance Win32_Process -Filter "Name='$app'")) {
        if (!$row.ExecutablePath -or $row.ExecutablePath -notin $owned) { continue }
        $proc = Get-Process -Id $row.ProcessId -ErrorAction SilentlyContinue
        if (!$proc -or $proc.Path -notin $owned) { continue }
        if ($proc.MainWindowHandle) { [void]$proc.CloseMainWindow() }
        if (!$proc.WaitForExit(3000)) {
            if ($forceStop) {
                $proc.Kill()
                [void]$proc.WaitForExit(3000)
            } else {
                throw 'Installation in use; close Afar and retry'
            }
        }
    }
}

function LinkChange([string]$file, [string]$target, [bool]$enable, [int]$slot) {
    [void](CheckedPath $file)
    $wsh = New-Object -ComObject WScript.Shell
    if ([IO.File]::Exists($file) -and $wsh.CreateShortcut($file).TargetPath -ne $target) {
        Write-Host 'Skipped foreign shortcut'
        return
    }
    if (!$enable) { FileChange $file ''; return }
    $scratch = Under $work "link-$slot.lnk"
    $link = $wsh.CreateShortcut($scratch)
    $link.TargetPath = $target
    $link.WorkingDirectory = [IO.Path]::GetDirectoryName($target)
    $link.IconLocation = "$target,0"
    $link.Save()
    FileChange $file $scratch
}

function Rollback {
    $rows = @($script:txn.registry)
    for ($i = $rows.Count - 1; $i -ge 0; $i--) {
        $row = $rows[$i]
        if ($row.key -ne $appKey) { throw 'Invalid journal registry key' }
        if (EqualValue (RegState $reg $row.key $row.name) $row.after) {
            RegApply $row.key $row.name $row.before
            if (!(EqualValue (RegState $reg $row.key $row.name) $row.before)) { throw 'Rollback readback mismatch' }
        }
    }
    $rows = @($script:txn.files)
    for ($i = $rows.Count - 1; $i -ge 0; $i--) {
        $row = $rows[$i]
        $file = CheckedPath $row.path
        if (!(Below $file $script:txn.root) -and $file -notin $links) { throw 'Invalid journal file path' }
        $pending = CheckedPath "$file.afar-$($script:txn.id).tmp"
        if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) }
        if ((HashFile $file) -ne $row.after) { continue }
        if ($row.before) {
            $backup = Under $work $row.backup
            if ((HashFile $backup) -ne $row.before) { throw 'Backup integrity check failed' }
            Parent $file
            $restore = CheckedPath "$file.afar-$($script:txn.id).tmp"
            [IO.File]::Copy($backup, $restore)
            if ([IO.File]::Exists($file)) { [IO.File]::Replace($restore, $file, [NullString]::Value) }
            else { [IO.File]::Move($restore, $file) }
        } elseif ([IO.File]::Exists($file)) { [IO.File]::Delete($file) }
    }
    try {
        $rolledRel = @()
        foreach ($row in $rows) {
            $f = CheckedPath $row.path
            if (Below $f $script:txn.root) { $rolledRel += $f.Substring($script:txn.root.Length + 1) }
        }
        if ($rolledRel.Count) { RemoveEmptyFolders $script:txn.root $rolledRel }
    } catch {}
}

function CleanupJournal {
    foreach ($file in Get-ChildItem -LiteralPath $work -File -Force) {
        if ($file.Name -match '^(backup-\d+|link-\d+\.lnk|owner\.json(\.new)?|elevated-spec\.json(\.new)?|elevated-result\.json|elevated-helper\.ps1|transaction\.json\.new)$') {
            [IO.File]::Delete((CheckedPath $file.FullName))
        }
    }
    if ([IO.File]::Exists($journal)) { [IO.File]::Delete($journal) }
}

function Recover {
    if (![IO.File]::Exists($journal)) { return }
    $script:code = 25
    $script:txn = Get-Content -LiteralPath (CheckedPath $journal) -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($script:txn.id -notmatch '^[0-9a-f]{32}$') { throw 'Invalid transaction ID' }
    $script:txn.root = CheckedPath $script:txn.root
    CheckInstallRoot $script:txn.root
    if (!$script:txn.committed) {
        CheckIdle $script:txn.root $false
        Rollback
    }
    CleanupJournal
    $script:txn = $null
}

function BeginTransaction([string]$root) {
    $script:txn = @{ id = [Guid]::NewGuid().ToString('N'); root = $root; committed = $false; files = @(); registry = @() }
    Save
}

function ReadOwner([string]$root) {
    $file = Under $root $own
    if (![IO.File]::Exists($file)) { return $null }
    $record = Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($record.schemaVersion -ne 1 -or $record.root -ne $root) {
        throw 'Invalid install ownership record'
    }
    return $record
}

function RemoveEmptyFolders([string]$root, $files) {
    foreach ($relative in $files) {
        $dir = [IO.Path]::GetDirectoryName((Under $root $relative))
        while (Below $dir $root) {
            if ([IO.Directory]::Exists($dir) -and ![IO.Directory]::GetFileSystemEntries($dir).Count) {
                [IO.Directory]::Delete($dir)
            }
            $dir = [IO.Path]::GetDirectoryName($dir)
        }
    }
    if ([IO.Directory]::Exists($root) -and ![IO.Directory]::GetFileSystemEntries($root).Count) {
        [IO.Directory]::Delete($root)
    }
}

function AddPayload([string]$root, $previous) {
    $script:code = 22
    $src = CheckedPath $Payload
    if ($root -eq $src -or (Below $root $src) -or (Below $src $root)) { throw 'Unsafe payload root' }
    $manifest = Under $src 'release-manifest.json'
    $inventory = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($inventory.productVersion -ne $AppVersion -or $inventory.target -ne 'win32-x64' -or
        !$inventory.artifacts.Count) { throw 'Payload identity mismatch' }
    foreach ($row in $inventory.artifacts) {
        $relWin = $row.path.Replace('/', '\')
        if ((HashFile (Under $src $relWin)) -ne $row.sha256.ToUpperInvariant()) {
            throw "Payload digest mismatch: $($row.path)"
        }
    }
    $files = @(Get-ChildItem -LiteralPath $src -File -Recurse -Force | ForEach-Object {
        (CheckedPath $_.FullName).Substring($src.Length + 1)
    })
    if ($files -notcontains $app -or $files -notcontains $uninstaller -or $files -contains $own) {
        throw 'Unexpected installer payload'
    }
    if ($previous) {
        foreach ($relative in $files) {
            if ($relative -notin $previous.files -and [IO.File]::Exists((Under $root $relative))) {
                throw "An unowned file conflicts with the new payload: $relative"
            }
        }
    }
    BeginTransaction $root
    foreach ($relative in $files) { FileChange (Under $root $relative) (Under $src $relative) }
    return $files
}

function Install([string]$root) {
    $location = RegState $reg $appKey 'InstallLocation'
    if ($location.exists -and ($location.kind -ne 'String' -or (CheckedPath $location.value) -ne $root)) {
        throw 'Another installation owns the uninstall registration'
    }
    $previous = ReadOwner $root
    if (!$previous -and !$location.exists -and [IO.Directory]::Exists($root) -and
        @(Get-ChildItem -LiteralPath $root -File -Recurse -Force -ErrorAction SilentlyContinue).Count) {
        throw 'Install root is neither owned nor empty'
    }

    $files = @(AddPayload $root $previous)
    $appFile = Under $root $app
    $uninstallFile = Under $root $uninstaller

    $values = [ordered]@{
        DisplayName          = 'Afar'
        DisplayVersion       = $AppVersion
        Publisher            = 'Afar Contributors'
        InstallLocation      = $root
        DisplayIcon          = '"' + $appFile + '",0'
        UninstallString      = '"' + $uninstallFile + '"'
        QuietUninstallString = '"' + $uninstallFile + '" /S'
    }
    foreach ($name in $values.Keys) {
        $after = @{ exists = $true; kind = 'String'; value = $values[$name] }
        RegChange $appKey $name (RegState $reg $appKey $name) $after
    }

    $script:code = 22
    LinkChange $links[0] $appFile ($DesktopShortcut -eq '1') 0
    LinkChange $links[1] $appFile $true 1
    LinkChange $links[2] $uninstallFile $true 2

    $stale = @()
    if ($previous) {
        $stale = @($previous.files | Where-Object { $_ -notin $files })
        foreach ($relative in $stale) { FileChange (Under $root $relative) '' }
    }

    $wantSvc = ($InstallService -eq '1')
    $vddInf = Under $root $vddRelInf
    $hasVddPayload = [IO.File]::Exists($vddInf)
    $wantVdd = ($InstallVdd -eq '1') -and $hasVddPayload
    if (($InstallVdd -eq '1') -and !$hasVddPayload) {
        Write-Host 'AfarVDD driver payload is not bundled in this build; skipping virtual display driver installation.'
    }

    $svcInstalled = [bool]($previous -and $previous.serviceInstalled)
    $vddInstalled = [bool]($previous -and $previous.vddInstalled)
    $vddOemInf = if ($previous -and $previous.vddOemInf) { [string]$previous.vddOemInf } else { '' }

    if ($wantSvc -or $wantVdd) {
        $elevRes = RunElevatedAction @{
            action    = 'Install'
            appFile   = $appFile
            svcName   = $svcName
            vddInf    = $vddInf
            doService = $wantSvc
            doVdd     = $wantVdd
        }
        if ($elevRes.serviceInstalled) { $svcInstalled = $true }
        if ($elevRes.vddInstalled) {
            $vddInstalled = $true
            if ($elevRes.vddOemInf) { $vddOemInf = [string]$elevRes.vddOemInf }
        }
    }

    $ownerFile = Under $work 'owner.json'
    JsonWrite $ownerFile @{
        schemaVersion    = 1
        root             = $root
        productVersion   = $AppVersion
        serviceInstalled = $svcInstalled
        vddInstalled     = $vddInstalled
        vddOemInf        = $vddOemInf
        files            = $files
        uninstallValues  = $values
    }
    FileChange (Under $root $own) $ownerFile
    return $stale
}

function Uninstall([string]$root) {
    $record = ReadOwner $root
    if (!$record) { throw 'Install ownership record is missing' }
    $appFile = Under $root $app

    $hasSvc = [bool](GetAfarService) -or [bool]$record.serviceInstalled
    $vddOemInf = if ($record.vddOemInf) { [string]$record.vddOemInf } else { FindInstalledVddOemInf }
    $hasVdd = [bool]$record.vddInstalled -or [bool]$vddOemInf

    if ($hasSvc -or $hasVdd) {
        [void](RunElevatedAction @{
            action    = 'Uninstall'
            appFile   = $appFile
            svcName   = $svcName
            vddOemInf = $vddOemInf
            doService = $hasSvc
            doVdd     = $hasVdd
        })
    }

    # Ensure any remaining user-mode afar-agent.exe under this root is terminated before file removal
    CheckIdle $root $true

    BeginTransaction $root
    $absent = @{ exists = $false; keyExists = $false }
    $location = RegState $reg $appKey 'InstallLocation'
    if ($location.kind -eq 'String' -and $location.value -eq $root) {
        foreach ($property in $record.uninstallValues.PSObject.Properties) {
            $state = RegState $reg $appKey $property.Name
            if ($state.kind -eq 'String' -and $state.value -ceq $property.Value) {
                RegChange $appKey $property.Name $state $absent
            }
        }
    }

    $script:code = 22
    LinkChange $links[0] $appFile $false 0
    LinkChange $links[1] $appFile $false 1
    LinkChange $links[2] (Under $root $uninstaller) $false 2
    foreach ($relative in $record.files) { FileChange (Under $root $relative) '' }
    FileChange (Under $root $own) ''
    return $record.files
}

$mutex = $null
$held = $false
$result = 0
try {
    $root = CheckedPath $InstallDir
    CheckInstallRoot $root
    $menu = Join-Path ([Environment]::GetFolderPath('Programs')) 'Afar'
    $links = @(
        (Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'Afar.lnk'),
        (Join-Path $menu 'Afar.lnk'),
        (Join-Path $menu 'Uninstall Afar.lnk')
    )
    $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $mutex = New-Object System.Threading.Mutex($false, "Global\AfarInstaller-$sid")
    try { $held = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held = $true }
    if (!$held) { throw 'Another Afar installer operation is active' }
    [void][IO.Directory]::CreateDirectory((CheckedPath $work))
    [void](CheckedPath $journal)
    Recover
    $script:code = 21
    CheckIdle $root ($Mode -eq 'Uninstall')
    if ($Mode -eq 'Install') { $discarded = @(Install $root) }
    else { $discarded = @(Uninstall $root) }
    $script:txn.committed = $true
    Save
    $script:code = 25
    CleanupJournal
    $script:txn = $null
    try {
        RemoveEmptyFolders $root $discarded
        if ([IO.Directory]::Exists($menu) -and ![IO.Directory]::GetFileSystemEntries((CheckedPath $menu)).Count) {
            [IO.Directory]::Delete($menu)
        }
    } catch { Write-Host 'Committed. An empty directory could not be removed.' }
    Write-Host "Afar $Mode committed."
} catch {
    $result = $script:code
    Write-Host "Afar transaction failed ($result): $($_.Exception.Message)"
    if ($script:txn -and $result -ne 25) {
        try {
            $script:txn.committed = $false
            Rollback
            CleanupJournal
        } catch {
            $result = 25
            Write-Host 'Rollback incomplete. The journal is retained.'
        }
    }
} finally {
    if ($held) { $mutex.ReleaseMutex() }
    if ($mutex) { $mutex.Dispose() }
    $reg.Dispose()
}
exit $result
