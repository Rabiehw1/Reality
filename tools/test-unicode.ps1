# Run in PowerShell 7 on Windows with a playable test game and a packaged build.
# All writes go to a fresh test profile. Keep the files for inspection.
param(
    [Parameter(Mandatory)][string]$Reality,
    [Parameter(Mandatory)][string]$Game
)
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $Reality).FullName
$root = Join-Path ([IO.Path]::GetTempPath()) ("José 日本 Reality " + [guid]::NewGuid())
New-Item -ItemType Directory -Path $root | Out-Null
$rom = Join-Path $root ('試合 test' + [IO.Path]::GetExtension($Game))
Copy-Item -LiteralPath $Game -Destination $rom
$cfg = Join-Path $root '設定 José'
$logs = Join-Path $root '記録 José'
$dump = Join-Path $root '画像 José'
Write-Output "Test profile in $root"
foreach ($mode in 'direct','arcadia') {
    $start = [Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute = $false
    $start.WorkingDirectory = Split-Path -Parent $exe
    $options = if ($mode -eq 'direct') {
        Write-Host 'Press F5 after gameplay starts, wait for the save to finish, then quit.'
        @('--config-dir', $cfg, '--dump', $dump, '--dump-every', '120')
    } else {
        Write-Host 'Press F7 to load the previous state. Confirm it resumes and quit.'
        @('-config_path', $cfg, '-logs_path', $logs)
    }
    foreach ($arg in ($options + @('--windowed','--no-power-on',$rom))) {
        $start.ArgumentList.Add($arg)
    }
    $process = [Diagnostics.Process]::Start($start)
    $process.WaitForExit()
    if ($process.ExitCode) { throw "Exit code $($process.ExitCode)" }
    $folder = if ($mode -eq 'direct') { $cfg } else { $logs }
    $log = Get-Content -LiteralPath (Join-Path $folder 'reality.log') -Raw -Encoding utf8
    if (!$log.Contains($rom)) { throw "Game name did not round-trip in $mode" }
    if ($mode -eq 'direct') {
        if (!$log.Contains('Saved state to:')) { throw 'Save failed' }
        if (!(Get-ChildItem -LiteralPath $dump -Filter '*.png' | Where-Object Length -gt 8)) {
            throw 'No PNG captures'
        }
    } elseif (!$log.Contains('State loaded from:')) { throw 'Reload failed' }
}
Write-Output 'Direct and launcher-style path checks passed'
