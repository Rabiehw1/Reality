# PowerShell 7, Windows. Pass a packaged Reality and a ROM that reaches gameplay.
# Only sends key messages to this process. No existing saves or profiles are used.
param(
    [Parameter(Mandatory)][string]$Reality,
    [Parameter(Mandatory)][string]$Game
)
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $Reality).FullName
$rom = (Get-Item -LiteralPath $Game).FullName
$folder = Join-Path ([IO.Path]::GetTempPath()) ("Reality-menu-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $folder | Out-Null
Write-Host "Menu test profile in $folder"
$config = Join-Path $folder 'reality.cfg'
@'
[Video-Reality]
Fullscreen = False
DownscaleSteps = 0
[Audio-Reality]
Volume = 80
[ZZ-MenuTest]
UnknownOption = 7
'@ | Set-Content $config -Encoding utf8NoBOM

if (!('RealityMenuKeys' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class RealityMenuKeys {
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd, int msg, int key, int bits);
    [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint key, uint mode);
}
'@
}
function Send-MenuKey([int]$key) {
    if ($process.HasExited) { throw "Reality exited during navigation ($($process.ExitCode))" }
    $bits = 1 + ([int][RealityMenuKeys]::MapVirtualKey($key, 0) -shl 16)
    if ($key -ge 33 -and $key -le 40) { $bits = $bits -bor 0x01000000 }
    if (![RealityMenuKeys]::PostMessage($window, 256, $key, $bits)) { throw 'Key down failed' }
    Start-Sleep -Milliseconds 65
    if (![RealityMenuKeys]::PostMessage($window, 257, $key, ($bits - 1073741824))) { throw 'Key up failed' }
    Start-Sleep -Milliseconds 95
}

foreach ($pass in 1,2) {
    $start = [Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute = $false
    $start.WorkingDirectory = Split-Path -Parent $exe
    foreach ($arg in @('-config_path',$folder,'-logs_path',$folder,'--windowed',$rom)) {
        $start.ArgumentList.Add($arg)
    }
    $process = [Diagnostics.Process]::Start($start)
    try {
        Start-Sleep -Seconds 10
        $process.Refresh()
        $window = $process.MainWindowHandle
        if (!$window) { throw 'Reality did not open a game window' }
        # Escape, three Down presses, Enter. Skip disabled Change disc,
        # cancel a restart with the default selection, visit saves, then Video.
        foreach ($key in 27,40,40,40,13,40,13,13,40,13,27,34) { Send-MenuKey $key }
        # Downscale steps is the fifth row. Exercise bounds and restore on pass two.
        foreach ($key in 40,40,40,40) { Send-MenuKey $key }
        $adjust = if ($pass -eq 1) { 39 } else { 37 }
        1..4 | ForEach-Object { Send-MenuKey $adjust }
        Send-MenuKey 34
        Send-MenuKey $adjust
        Send-MenuKey 34
        1..5 | ForEach-Object { Send-MenuKey 40 }
        Send-MenuKey $adjust
        Send-MenuKey 34
        # The synthetic plugin section sorts after all built-in groups.
        1..24 | ForEach-Object { Send-MenuKey 40 }
        Send-MenuKey $adjust
        Send-MenuKey 27
        Send-MenuKey 40
        Send-MenuKey 13
        if (!$process.WaitForExit(10000) -or $process.ExitCode) { throw 'Return to library failed' }
    } finally {
        if (!$process.HasExited) { [void]$process.CloseMainWindow() }
    }
    $log = Get-Content (Join-Path $folder 'reality.log') -Raw
    if ($log -notmatch 'menu settings mapped: (\d+)/(\d+)' -or
        $Matches[1] -ne $Matches[2] -or [int]$Matches[1] -lt 100) { throw 'Incomplete native menu' }
    $count = $Matches[1]
    $cfg = Get-Content $config -Raw
    $expected = if ($pass -eq 1) { @('DownscaleSteps = 3','Volume = 85','UnknownOption = 8','A = "b"') }
                else { @('DownscaleSteps = 0','Volume = 80','UnknownOption = 7','A = "a"') }
    foreach ($line in $expected) {
        $pattern = '(?m)^' + [regex]::Escape($line) + '\r?$'
        if ($line.StartsWith('A =')) {
            $pattern = '(?ms)^\[Input-Reality-Port1\][^\[]*?^' + [regex]::Escape($line) + '\r?$'
        }
        if ($cfg -cnotmatch $pattern) { throw "Expected $line on pass $pass" }
    }
    Write-Host "Pass $pass verified $count registry entries and settings round-trip"
}
