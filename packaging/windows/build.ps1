# Build Leyline's Qt shell on Windows (MSVC x64) and, with -Deploy, make the portable zip.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\build.ps1 [-Deploy]
# Prerequisites and the layout the defaults assume are in README.md beside this script.
# -SignThumbprint <sha1>: Authenticode-sign the exe with a certificate from Cert:\CurrentUser\My.
# -SignMetadata <json>: sign through Azure Artifact Signing with signtool's /dlib ($SignDlib) and
#   the account/profile metadata file; credentials from az login or the AZURE_* variables.
param([switch]$Deploy,
      [string]$Source = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path,
      [string]$BuildTools = 'C:\BuildTools',
      [string]$QtRoot = 'C:\Qt',
      [string]$Hunspell = 'C:\src\hunspell',
      [string]$Dist,
      [string]$SignThumbprint, [string]$SignMetadata,
      [string]$SignDlib = 'C:\src\signing\Azure.CodeSigning.Dlib.dll',
      [string]$Timestamp = 'http://timestamp.digicert.com')
$ErrorActionPreference = 'Stop'
if (-not $Dist) { $Dist = Join-Path (Split-Path $Source -Parent) 'dist' }
# Run a GUI-subsystem exe and return its stdout as one string. PowerShell's `&` does not
# wait for a GUI executable (leyline-qt.exe is one), so a plain capture comes back empty;
# Start-Process -Wait with a redirected stdout does.
function Invoke-Gui([string]$exe, [string[]]$arguments) {
    $tmp = [System.IO.Path]::GetTempFileName()
    $p = Start-Process -FilePath $exe -ArgumentList $arguments -Wait -NoNewWindow -PassThru -RedirectStandardOutput $tmp
    $text = (Get-Content $tmp -Raw)
    Remove-Item $tmp -ErrorAction SilentlyContinue
    if ($null -eq $text) { $text = '' }
    return $text.Trim()
}
# The licence texts of every crate linked into the Windows build, one after another. MIT and
# Apache-2.0 both ask that their notice travel with a binary. cargo tree names the crates for
# this target; their sources, licence files included, are in cargo's registry.
function Write-CrateLicenses([string]$outFile) {
    $lines = cargo tree --locked --manifest-path bridge\Cargo.toml --target x86_64-pc-windows-msvc --edges normal,build --prefix none --no-dedupe -f '{p}|{l}'
    if ($LASTEXITCODE -ne 0) { throw "cargo tree failed ($LASTEXITCODE)" }
    $seen = @{}
    $text = New-Object System.Text.StringBuilder
    [void]$text.AppendLine('Rust crates linked into leyline-qt.exe: the licence each is offered under, and its licence files.')
    [void]$text.AppendLine('')
    $missing = @()
    foreach ($line in ($lines | Sort-Object -Unique)) {
        if ($line -notmatch '^(\S+) v(\S+)( \(.*\))?\|(.*)$') { continue }
        $name = $Matches[1]; $version = $Matches[2]; $local = $Matches[3]; $licence = $Matches[4]
        if ($local -match '^ \((?!proc-macro\))') { continue }   # this project's own crates; "(proc-macro)" is a registry crate
        $key = "$name $version"
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        [void]$text.AppendLine(('=' * 78))
        [void]$text.AppendLine("$name $version    $licence")
        [void]$text.AppendLine(('=' * 78))
        $dir = Get-ChildItem "$env:USERPROFILE\.cargo\registry\src" -Directory | ForEach-Object { Join-Path $_.FullName "$name-$version" } | Where-Object { Test-Path $_ } | Select-Object -First 1
        $files = @()
        if ($dir) { $files = @(Get-ChildItem $dir -File | Where-Object Name -match '^(LICEN[CS]E|COPYING|COPYRIGHT|NOTICE|UNLICENSE)' | Sort-Object Name) }
        if ($files.Count -eq 0) {
            # A crate packaged without its licence file: the text is kept in
            # zip\crate-licenses, taken from the crate's repository. A crate with neither
            # stops the build, so a new dependency cannot ship without its notice.
            $kept = if ($name -like 'ratex-*') { 'RaTeX.txt' } elseif ($name -in 'automerge', 'hexane') { 'automerge.txt' } else { "$name.txt" }
            $keptPath = Join-Path $Source "packaging\windows\zip\crate-licenses\$kept"
            if (-not (Test-Path $keptPath)) { throw "crate $key ships no licence file and packaging\windows\zip\crate-licenses\$kept does not exist; add its upstream licence text there" }
            $missing += $key
            [void]$text.AppendLine("--- from the crate's repository ($kept)")
            [void]$text.AppendLine((Get-Content $keptPath -Raw))
        }
        foreach ($file in $files) {
            [void]$text.AppendLine("--- $($file.Name)")
            [void]$text.AppendLine((Get-Content $file.FullName -Raw))
        }
    }
    [System.IO.File]::WriteAllText($outFile, $text.ToString(), (New-Object System.Text.UTF8Encoding($false)))
    Write-Host ("crate licences: " + $seen.Count + " crates, " + $missing.Count + " of them from zip\crate-licenses" + $(if ($missing) { ' (' + ($missing -join ', ') + ')' }))
}
$qt = (Get-ChildItem $QtRoot -Directory | Where-Object Name -match '^6\.' | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).FullName + '\msvc2022_64'
if (-not (Test-Path $qt)) { throw "Qt not found under $QtRoot" }
# Enter the VS developer environment (cl, link, cmake, ninja on PATH).
Import-Module (Join-Path $BuildTools 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $BuildTools -DevCmdArguments '-arch=x64 -host_arch=x64' -SkipAutomaticLocation | Out-Null
$env:Path = "$env:USERPROFILE\.cargo\bin;$qt\bin;" + $env:Path
Write-Host "qt=$qt"; cmake --version | Select-Object -First 1; cargo --version
Set-Location $Source
# $Hunspell: the static hunspell made by build-hunspell.ps1 (spell-checking). Without it the
# program builds with spell-checking off.
cmake -S qt -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt;$Hunspell" -DBUILD_TESTING=ON
# Native exit codes are not gated by $ErrorActionPreference: without these checks a failed
# build deploys the previous exe (it happened when ninja refused a manifest from the future
# after the build machine's clock fell an hour behind).
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }
cmake --build build-win --config Release -- -k 0
if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }
$built = Invoke-Gui (Resolve-Path .\build-win\leyline-qt.exe) @('--version')
$wanted = (Select-String -Path qt\CMakeLists.txt -Pattern 'project\(leyline-qt VERSION ([0-9.]+)').Matches[0].Groups[1].Value
Write-Host $built
if ($built -notmatch ("^leyline-qt " + [regex]::Escape($wanted) + " ")) { throw "built exe reports '$built', source is $wanted" }
if ($Deploy) {
    $out = Join-Path $Dist 'leyline-qt'
    Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    Copy-Item .\build-win\leyline-qt.exe $out
    if ($SignThumbprint -or $SignMetadata) {
        $signtool = (Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin" -Recurse -Filter signtool.exe |
            Where-Object FullName -match '\\x64\\' | Sort-Object FullName -Descending | Select-Object -First 1).FullName
        if (-not $signtool) { throw 'signtool.exe not found under the Windows Kits' }
        $common = @('sign', '/fd', 'SHA256', '/tr', $Timestamp, '/td', 'SHA256', '/v')
        if ($SignMetadata) {
            if ($Timestamp -eq 'http://timestamp.digicert.com') { $common[4] = 'http://timestamp.acs.microsoft.com' }
            & $signtool @common /dlib $SignDlib /dmdf $SignMetadata "$out\leyline-qt.exe"
        } else {
            & $signtool @common /sha1 $SignThumbprint "$out\leyline-qt.exe"
        }
        if ($LASTEXITCODE -ne 0) { throw "signing failed ($LASTEXITCODE)" }
        # /pa: the Authenticode policy; a self-signed test cert fails here (untrusted root), a
        # public-trust cert passes. The deploy continues either way; the status is printed.
        & $signtool verify /pa /v "$out\leyline-qt.exe" 2>&1 | Select-String -Pattern 'Issued to|timestamped|Successfully Verified|SignTool Error' | ForEach-Object { '  ' + $_.Line.Trim() }
        $sig = Get-AuthenticodeSignature "$out\leyline-qt.exe"
        Write-Host ("signature: " + $sig.Status + " by " + $sig.SignerCertificate.Subject)
    }
    # The bundled en_US dictionary (qt/dictionaries, copied into the build tree by CMake),
    # with its own licence beside it.
    Copy-Item -Recurse .\build-win\dictionaries "$out\dictionaries"
    & "$qt\bin\windeployqt.exe" --release --no-translations --no-system-d3d-compiler --no-opengl-sw "$out\leyline-qt.exe"
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed ($LASTEXITCODE)" }
    # App-local VC++ runtime (Microsoft permits redistributing these DLLs beside the exe):
    # a fresh Windows 11 has no vcruntime140.dll and the exe dies with 0xC0000135 without
    # them. vc_redist.x64.exe stays in the zip as the fallback.
    $crt = Get-ChildItem (Join-Path $BuildTools 'VC\Redist\MSVC') -Directory | Where-Object Name -match '^\d' | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    $crtDir = Get-ChildItem "$($crt.FullName)\x64" -Directory | Where-Object Name -like 'Microsoft.VC*.CRT' | Select-Object -First 1
    Copy-Item "$($crtDir.FullName)\*.dll" $out
    Write-Host ("crt from " + $crtDir.FullName + ": " + ((Get-ChildItem "$($crtDir.FullName)\*.dll").Name -join ', '))
    # What the licences ask to travel with a binary: this program's own (GPL), and those of
    # everything bundled or linked in. zip\README.txt says which file covers what.
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $readme = (Get-Content .\packaging\windows\zip\README.txt -Raw).Replace('@VERSION@', $wanted) -replace "`r?`n", "`r`n"
    [System.IO.File]::WriteAllText("$out\README.txt", $readme, $utf8)
    Copy-Item .\LICENSE "$out\LICENSE.txt"
    Copy-Item .\NOTICE.md $out
    $lic = New-Item -ItemType Directory -Force -Path "$out\licenses"
    Copy-Item .\packaging\windows\zip\LGPL-3.0.txt "$lic\Qt-LGPL-3.0.txt"
    Copy-Item .\qt\fonts\LICENSE-SourceSans3.md $lic
    Copy-Item .\qt\fonts\LICENSE-KaTeX-fonts.txt $lic
    Write-CrateLicenses "$lic\rust-crates.txt"
    if (Test-Path "$Hunspell\licenses") { Copy-Item -Recurse "$Hunspell\licenses" "$lic\hunspell" }
    elseif (Test-Path "$Hunspell\lib") { throw "hunspell is linked in but $Hunspell\licenses is missing; rerun build-hunspell.ps1" }
    $zip = Join-Path $Dist "leyline-qt-win64-$wanted.zip"
    Compress-Archive -Force -Path "$out\*" -DestinationPath $zip
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
    [System.IO.File]::WriteAllText("$zip.sha256", "$hash  leyline-qt-win64-$wanted.zip`n", $utf8)
    Get-Item $zip | Select-Object Name,@{n='MB';e={[int]($_.Length/1MB)}}
    Write-Host "sha256 $hash"
}
