# Windows regression for the TV pause protocol. Run with PowerShell 7 and an isolated game.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Reality,
    [Parameter(Mandatory)][string]$Game,
    [switch]$Fullscreen,
    [string]$Opening,
    [string]$PauseSender
)
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $Reality).FullName
$rom = (Get-Item -LiteralPath $Game).FullName
$folder = Join-Path ([IO.Path]::GetTempPath()) ('Reality-tv-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $folder | Out-Null
Write-Host "Isolated TV test profile in $folder"
$config = Join-Path $folder 'reality.cfg'
$log = Join-Path $folder 'reality.log'
$saved = if ($Fullscreen) { 'False' } else { 'True' }
$mode = if ($Fullscreen) { '--fullscreen' } else { '--windowed' }
"[Video-Reality]`nFullscreen = $saved`nUpscale = 1`n[Audio-Reality]`nVolume = 0" | Set-Content -LiteralPath $config -Encoding utf8NoBOM

if (!('RealityTvWindow' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class RealityTvWindow {
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd, int msg, int key, int bits);
    [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint key, uint mode);
    delegate bool Visit(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(Visit callback, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern int GetClassName(IntPtr hwnd, System.Text.StringBuilder name, int size);
    public static IntPtr Find(uint pid) {
        var result=IntPtr.Zero;
        EnumWindows((h,_) => {
            uint owner;
            GetWindowThreadProcessId(h,out owner);
            if(owner==pid) {
                var name=new System.Text.StringBuilder(128);
                GetClassName(h,name,128);
                if(name.ToString()=="SDL_app") { result=h; return false; }
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }
    [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr hwnd, int index);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out Rect bounds);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int l,t,r,b; }
    public static bool Borderless(IntPtr hwnd) {
        Rect r;
        return (GetWindowLong(hwnd, -16) & 0x00C00000) == 0 && GetWindowRect(hwnd, out r)
            && r.l == 0 && r.t == 0 && r.r == GetSystemMetrics(0) && r.b == GetSystemMetrics(1);
    }
}
'@
}
function Send-RealityKey([int]$key) {
    if ($child.HasExited) { throw 'Game closed before navigation completed' }
    $bits = 1 + ([int][RealityTvWindow]::MapVirtualKey($key, 0) -shl 16)
    if ($key -ge 33 -and $key -le 40) { $bits = $bits -bor 0x01000000 }
    if (![RealityTvWindow]::PostMessage($window, 256, $key, $bits)) { throw 'Key down failed' }
    Start-Sleep -Milliseconds 75
    if (![RealityTvWindow]::PostMessage($window, 257, $key, ($bits - 1073741824))) { throw 'Key up failed' }
    Start-Sleep -Milliseconds 130
}
function Wait-RealityLog([string]$pattern, [int]$count=1) {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.Elapsed.TotalSeconds -lt 14) {
        if (Test-Path -LiteralPath $log) {
            $text = Get-Content -LiteralPath $log -Raw
            if ($text -and [regex]::Matches($text, $pattern).Count -ge $count) { return }
        }
        if ($child.HasExited) { throw "Reality exited $($child.ExitCode) before $pattern" }
        Start-Sleep -Milliseconds 90
    }
    throw "Timed out waiting for $pattern"
}
function Request-RealityPause {
    if ($PauseSender) {
        & $PauseSender $child.Id
        if ($LASTEXITCODE) { throw 'Arcadia did not deliver pause' }
    } else {
        $ev = [Threading.EventWaitHandle]::OpenExisting("Local\Arcadia.GameMenu.Pause.v1.$($child.Id)")
        try { if (!$ev.Set()) { throw 'Cannot signal TV disconnect' } } finally { $ev.Dispose() }
    }
}

$start = [Diagnostics.ProcessStartInfo]::new($exe)
$start.UseShellExecute = $false
$start.WindowStyle = 'Hidden'
$start.WorkingDirectory = Split-Path -Parent $exe
$start.Environment['SDL_AUDIODRIVER']='dummy'
foreach ($arg in @('-config_path',$folder,'-logs_path',$folder,$mode)) { $start.ArgumentList.Add($arg) }
if ($Opening) {
    foreach ($arg in @('--arcadia-startup-v1',(Get-Item -LiteralPath $Opening).FullName,'0')) { $start.ArgumentList.Add($arg) }
}
$start.ArgumentList.Add($rom)
$child = [Diagnostics.Process]::Start($start)
try {
    Wait-RealityLog 'ParaLLEl-RDP ready'
    if (!$Opening) { Start-Sleep -Seconds 3 }
    elseif ((Get-Content -LiteralPath $log -Raw) -match 'Power On game-ready') {
        throw 'Opening ended before the disconnect could be requested'
    }
    Request-RealityPause
    Wait-RealityLog 'game menu opened at VI'
    Start-Sleep -Milliseconds 500
    $child.Refresh()
    $window = [RealityTvWindow]::Find($child.Id)
    if ($window -eq [IntPtr]::Zero) { throw 'Missing Reality window' }
    if ([RealityTvWindow]::Borderless($window) -ne [bool]$Fullscreen) { throw "Wrong display mode for $mode" }
    Request-RealityPause
    Wait-RealityLog 'TV disconnected with game menu already open'
    Start-Sleep -Milliseconds 700
    # Change volume in Settings. This writes the profile and must not commit the launch override.
    foreach ($key in 40,40,40,13,34,34,39,27) { Send-RealityKey $key }
    Send-RealityKey 27
    Wait-RealityLog 'game menu closed at VI'
    Start-Sleep -Seconds 2
    Request-RealityPause
    Wait-RealityLog 'game menu opened at VI' 2
    Start-Sleep -Milliseconds 350
    foreach ($key in 40,40,40,40,13) { Send-RealityKey $key }
    if (!$child.WaitForExit(10000) -or $child.ExitCode) { throw 'Return to library failed' }
    $text = Get-Content -LiteralPath $log -Raw
    $frames = [regex]::Matches($text,'game menu (?:opened|closed) at VI (\d+)')
    if ($frames.Count -ne 4) { throw 'Unexpected number of menu transitions' }
    $vi = @($frames | ForEach-Object { [int]$_.Groups[1].Value })
    if ($vi[0] -ne $vi[1] -or $vi[2] -ne $vi[3] -or $vi[2] -le $vi[1]) { throw "Unexpected game progress at $vi" }
    $profile = Get-Content -LiteralPath $config -Raw
    if ($profile -notmatch "(?m)^Fullscreen = $saved\r?$" -or $profile -notmatch '(?m)^Volume = 5\r?$') {
        throw 'Volume did not persist independently of the launch override'
    }
    if ($Opening -and $text -notmatch '(?s)Power On frame-ready.*Power On game-ready.*TV disconnected, opening game menu') { throw 'Power On lost the pause request' }
    Write-Host "Passed $mode. Game VI counts $vi. Profile retained Fullscreen = $saved."
} finally {
    if (!$child.HasExited) {
        $hwnd = [RealityTvWindow]::Find($child.Id)
        if ($hwnd -ne [IntPtr]::Zero) { [void][RealityTvWindow]::PostMessage($hwnd,16,0,0) }
        [void]$child.WaitForExit(5000)
    }
    $child.Dispose()
}
