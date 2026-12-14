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
$Dist = (Resolve-Path -LiteralPath $Dist -ErrorAction Stop).Path
. "$PSScriptRoot\probe.ps1"
Import-Module (Join-Path $BuildTools 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $BuildTools -DevCmdArguments '-arch=x64 -host_arch=x64' -SkipAutomaticLocation | Out-Null
$qt = (Get-ChildItem $QtRoot -Directory | Where-Object Name -match '^6\.' | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).FullName + '\msvc2022_64'
$env:Path = "$env:USERPROFILE\.cargo\bin;$qt\bin;" + $env:Path
$env:QT_QPA_FONTDIR = 'C:\Windows\Fonts'
Set-Location $Source
Write-Host '== ctest (navigation, editing)'
ctest --test-dir build-win --no-tests=error -V 2>&1 | Select-String -Pattern 'Totals|tests passed|tests failed|FAIL!|SKIP|Not Run|\*\*\*' | ForEach-Object { $_.Line }
if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)" }
Write-Host '== cargo test (engine + bridge)'
cargo test --locked --release --workspace 2>&1 | Select-String -Pattern '^test result|^error|FAILED|panicked|Running' | ForEach-Object { $_.Line }
if ($LASTEXITCODE -ne 0) { throw "Cargo tests failed ($LASTEXITCODE)" }
Write-Host '== release checksums'
$ErrorActionPreference = 'Stop'
$wanted = (Select-String -Path qt\CMakeLists.txt -Pattern 'project\(leyline-qt VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$archives = foreach ($line in (Get-Content -LiteralPath "$Dist\SHA256SUMS")) {
    if ($line -notmatch '^([0-9a-f]{64})  (leyline-[a-z0-9._-]+\.zip)$') { throw "Invalid checksum entry: $line" }
    $sha = $Matches[1]
    $name = $Matches[2]
    if ((Get-FileHash -LiteralPath "$Dist\$name" -Algorithm SHA256).Hash -ne $sha) { throw "SHA-256 mismatch for $name" }
    Write-Host "OK  $name"
    $name
}
$expected = @('qt-win64-full', 'qt-win64-lite', 'art-all')
foreach ($theme in (Get-ChildItem .\qt\themes -Directory)) {
    if (Test-Path "$($theme.FullName)\*.png") { $expected += "art-$($theme.Name)" }
}
foreach ($name in $expected) {
    if ($archives -notcontains "leyline-$name-$wanted.zip") { throw "Missing $name archive for $wanted" }
}
Write-Host '== packaged exe'
$out = Join-Path $Dist 'leyline-qt'
$version = Invoke-LeylineProbe "$out\leyline-qt.exe" '--version'
Write-Host $version
if (-not $version.StartsWith("leyline-qt $wanted ")) { throw "Expected leyline-qt $wanted" }
Write-Host '-- --spelling, windows platform'
$env:QT_QPA_PLATFORM = 'windows'
Invoke-LeylineProbe "$out\leyline-qt.exe" '--spelling'
Write-Host '-- --spelling, offscreen platform (build-tree exe: the zip ships no offscreen plugin)'
$env:QT_QPA_PLATFORM = 'offscreen'
Invoke-LeylineProbe (Resolve-Path .\build-win\leyline-qt.exe) '--spelling'
Write-Host '-- packaged files'
Get-ChildItem $out -Recurse -File | ForEach-Object { "{0,10} {1}" -f $_.Length, $_.FullName.Substring($out.Length + 1) }
# Dead weight build.ps1 tells windeployqt to leave out. A changed option would bring it
# back without any other sign than the size of the download.
foreach ($name in 'vc_redist.x64.exe', 'dxcompiler.dll', 'dxil.dll', 'opengl32sw.dll', 'D3Dcompiler_47.dll') {
    if (Test-Path -LiteralPath (Join-Path $out $name)) { throw "$name is in the package" }
}
