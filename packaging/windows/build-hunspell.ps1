# Build Hunspell as a static MSVC library for the Windows build of Leyline.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\build-hunspell.ps1 -Tarball C:\src\hunspell-src.tgz
# -Tarball: the upstream release tarball (hunspell-<version>/ inside), from
#   https://github.com/hunspell/hunspell/releases.
# Installs to -Prefix (lib\hunspell-1.7.lib, include\hunspell\, lib\cmake\hunspell\, licenses\),
# which build.ps1 adds to CMAKE_PREFIX_PATH so find_package(hunspell CONFIG) works.
param([string]$Tarball = 'C:\src\hunspell-src.tgz',
      [string]$Prefix = 'C:\src\hunspell',
      [string]$BuildTools = 'C:\BuildTools')
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $BuildTools 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $BuildTools -DevCmdArguments '-arch=x64 -host_arch=x64' -SkipAutomaticLocation | Out-Null
$work = "$Prefix-build"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force -Path $work | Out-Null
tar -xzf $Tarball -C $work
$srcDir = (Get-ChildItem $work -Directory | Where-Object Name -like 'hunspell-*' | Select-Object -First 1).FullName
Write-Host "source: $srcDir"
cmake -S $srcDir -B "$work\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF "-DCMAKE_INSTALL_PREFIX=$Prefix"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }
cmake --build "$work\build"
if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }
if (Test-Path $Prefix) { Remove-Item -Recurse -Force $Prefix }
cmake --install "$work\build"
if ($LASTEXITCODE -ne 0) { throw "cmake install failed ($LASTEXITCODE)" }
# The library is linked into leyline-qt.exe, so its licence texts go into the zip.
New-Item -ItemType Directory -Force -Path "$Prefix\licenses" | Out-Null
Get-ChildItem $srcDir -File | Where-Object Name -match '^(COPYING|license)' | Copy-Item -Destination "$Prefix\licenses"
Get-ChildItem -Recurse $Prefix | Select-Object -ExpandProperty FullName
