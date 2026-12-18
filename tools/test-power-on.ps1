# SPDX-License-Identifier: GPL-2.0-or-later
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Reality,
    [Parameter(Mandatory)][string]$Game,
    [switch]$ExpectPictureDuringIntro
)
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $Reality).FullName
$rom = (Get-Item -LiteralPath $Game).FullName
$bin = Split-Path -Parent $exe
$movie = (Get-Item -LiteralPath (Join-Path $bin 'data\branding\power-on.mp4')).FullName
if (!(Test-Path -LiteralPath (Join-Path $bin 'data\arcadia-startup-v1'))) { throw 'Missing capability marker' }
$root = Join-Path ([IO.Path]::GetTempPath()) ("Reality-PowerOn-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $root | Out-Null
Write-Output "Test logs in $root"
$broken = Join-Path $root 'broken.mp4'
[IO.File]::WriteAllText($broken, 'invalid')
# Keep the disposable save for a second start. Cartridge initialization
# on a blank save can exceed the duration of Power On.
foreach ($mode in 'cold','delegated','legacy','damaged','headless') {
    $folder = Join-Path $root $mode
    New-Item -ItemType Directory -Path $folder | Out-Null
    if ($mode -eq 'delegated') {
        $saves = Join-Path $root 'cold/saves'
        if (Test-Path -LiteralPath $saves) { Copy-Item -LiteralPath $saves -Destination $folder -Recurse }
    }
    [IO.File]::WriteAllLines((Join-Path $folder 'mupen64plus.cfg'),@('[Audio-Reality]','Mute = True'))
    $options = @('-config_path',$folder,'-logs_path',$folder,'--windowed','--frames','360')
    if ($mode -eq 'headless') { $options += '--headless' }
    if ($mode -ne 'legacy') {
        $file = if ($mode -eq 'damaged') { $broken } else { $movie }
        $options += @('--arcadia-startup-v1',$file,'0')
    }
    $options += $rom
    $arguments = ($options | ForEach-Object { '"' + $_ + '"' }) -join ' '
    # Suppress only the console. Windows throttles an entirely hidden game
    # window, which makes a real-time overlap test unreliable.
    $start = [Diagnostics.ProcessStartInfo]::new($exe, $arguments)
    $start.WorkingDirectory = $bin
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $proc = [Diagnostics.Process]::Start($start)
    if (!$proc.WaitForExit(60000)) {
        [void]$proc.CloseMainWindow()
        throw "$mode timed out"
    }
    if ($proc.ExitCode -ne 0) { throw "$mode exited with $($proc.ExitCode)" }
    $log = Get-Content -LiteralPath (Join-Path $folder 'reality.log') -Raw
    $events = [regex]::Matches($log, 'Power On ([a-z-]+) tick=\d+ window=(\d+)')
    $sequence = ($events | ForEach-Object { $_.Groups[1].Value }) -join ' '
    if ($mode -in 'delegated','cold') {
        $ids = @($events | ForEach-Object { $_.Groups[2].Value } | Select-Object -Unique)
        if ($ids.Count -ne 1 -or $ids[0] -eq '0') { throw 'Unexpected window change' }
        if ($sequence -notmatch '^film-start boot-start (frame-ready |sound-ready )?film-ended audio-closed controls-released game-ready game-frame$') {
            throw "Unexpected order $sequence"
        }
        if ($mode -eq 'delegated' -and $ExpectPictureDuringIntro -and $sequence -notmatch 'boot-start frame-ready film-ended') {
            throw "No picture ready during playback $sequence"
        }
    } elseif ($mode -eq 'damaged') {
        if ($sequence -notmatch 'unavailable game-ready game-frame') { throw "Movie fallback failed $sequence" }
    } elseif ($events.Count) {
        throw "$mode unexpectedly played Power On"
    }
    Write-Output "$mode passed"
}
