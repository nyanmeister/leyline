# Verify a Windows build of Leyline: the two Qt suites under ctest (offscreen, fonts from
# C:\Windows\Fonts), the engine tests, and the --version and --spelling answers of the
# packaged exe. Run after build.ps1 -Deploy.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\verify.ps1
param([string]$Source = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path,
      [string]$BuildTools = 'C:\BuildTools',
      [string]$QtRoot = 'C:\Qt',
      [string]$Dist)
$ErrorActionPreference = 'Continue'
if (-not $Dist) { $Dist = Join-Path (Split-Path $Source -Parent) 'dist' }
# Run a GUI-subsystem exe and return its stdout as one string. PowerShell's `&` does not
# wait for a GUI executable (leyline-qt.exe is one), so a plain capture comes back empty;
# Start-Process with a redirected stdout does.
function Invoke-Gui([string]$exe, [string[]]$arguments) {
    $tmp = [System.IO.Path]::GetTempFileName()
    $p = Start-Process -FilePath $exe -ArgumentList $arguments -NoNewWindow -PassThru -RedirectStandardOutput $tmp
    # A Qt app that returns from main() under the windows platform hangs at exit when run
    # over SSH (session 0); on the desktop it exits cleanly. Bound the wait.
    $null = Wait-Process -Id $p.Id -Timeout 30 -ErrorAction SilentlyContinue
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Write-Host "  (killed after 30 s: hung at exit, a session-0 artifact)" }
    $text = (Get-Content $tmp -Raw)
    Remove-Item $tmp -ErrorAction SilentlyContinue
    if ($null -eq $text) { $text = '' }
    return $text.Trim()
}
Import-Module (Join-Path $BuildTools 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $BuildTools -DevCmdArguments '-arch=x64 -host_arch=x64' -SkipAutomaticLocation | Out-Null
$qt = (Get-ChildItem $QtRoot -Directory | Where-Object Name -match '^6\.' | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).FullName + '\msvc2022_64'
$env:Path = "$env:USERPROFILE\.cargo\bin;$qt\bin;" + $env:Path
$env:QT_QPA_FONTDIR = 'C:\Windows\Fonts'
Set-Location $Source
Write-Host '== ctest (navigation, editing)'
ctest --test-dir build-win --output-on-failure 2>&1 | Select-String -Pattern 'Totals|tests passed|tests failed|FAIL!|SKIP|Not Run|\*\*\*' | ForEach-Object { $_.Line }
Write-Host '== cargo test (engine + bridge)'
cargo test --release 2>&1 | Select-String -Pattern '^test result|^error|FAILED|panicked|Running' | ForEach-Object { $_.Line }
Write-Host '== packaged exe'
$out = Join-Path $Dist 'leyline-qt'
Invoke-Gui "$out\leyline-qt.exe" @('--version')
Write-Host '-- --spelling, windows platform'
$env:QT_QPA_PLATFORM = 'windows'
Invoke-Gui "$out\leyline-qt.exe" @('--spelling')
Write-Host '-- --spelling, offscreen platform (build-tree exe: the zip ships no offscreen plugin)'
$env:QT_QPA_PLATFORM = 'offscreen'
Invoke-Gui (Resolve-Path .\build-win\leyline-qt.exe) @('--spelling')
Write-Host '-- packaged files'
Get-ChildItem $out -Recurse -File | ForEach-Object { "{0,10} {1}" -f $_.Length, $_.FullName.Substring($out.Length + 1) }
