# Building Leyline on Windows

The Windows build is native: MSVC, Qt 6 and Rust on a Windows 10 or 11 machine, through
the same CMake project as Linux. `build.ps1 -Deploy` makes both portable ZIPs and
the cross-platform sidebar artwork packs.

## What the machine needs

- **Visual Studio Build Tools 2022** with the "Desktop development with C++" workload
  (it brings cl, CMake and Ninja). The scripts expect it in `C:\BuildTools`
  (`-BuildTools` says otherwise).
- **Qt 6 for MSVC 2022 x64** under `C:\Qt\<version>\msvc2022_64` (`-QtRoot`), with qtbase,
  qttools and qtsvg. With [aqtinstall](https://github.com/miurahr/aqtinstall):
  `aqt install-qt windows desktop 6.10.3 win64_msvc2022_64 --archives qtbase qttools qtsvg -O C:\Qt`
- **Rust** from rustup, stable, the `x86_64-pc-windows-msvc` toolchain.
- **Hunspell**, optional, for spell-checking. Windows has no package for it, so
  `build-hunspell.ps1` builds a static library from the upstream release tarball into
  `C:\src\hunspell` (`-Prefix`). Without it the program builds with spell-checking off.

Nothing else is installed system-wide. SQLite is compiled from the copy bundled with the
`libsqlite3-sys` crate, and the reading font and an English dictionary are in this
repository.

## Build

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\build-hunspell.ps1 -Tarball C:\src\hunspell-src.tgz   # once
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\build.ps1 -Deploy
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\windows\verify.ps1
```

`build.ps1` configures into `build-win\` in the checkout, builds, and refuses to go on
unless the built exe reports the version the source says. With `-Deploy` it rebuilds
the staging folder `..\dist\leyline-qt\` and leaves the Full deployment there.
Use `-Dist` to choose another output directory. Publish `SHA256SUMS` and the ZIPs
listed in it, all from that same run, in the output directory.

- `leyline-qt-win64-lite-<version>.zip` includes all the palettes.
- `leyline-qt-win64-full-<version>.zip` adds the `sidebar-art\` folder to those
  exact files. The executable is built and signed (if requested) once.
- `leyline-art-<theme>-<version>.zip` contains only the PNGs under
  `sidebar-art/<theme>/`. The `all` pack combines every theme. Extracting it
  beside the Lite executable gives the same files as Full. To install artwork
  for one user, extract into the themes folder as described in
  [the packaged instructions](zip/README.txt).

`verify.ps1` runs the two Qt suites offscreen and the engine and bridge tests,
checks the release hashes, asks the staged exe for `--version` and `--spelling`,
lists the packaged files and fails if the installer or shader compiler is among them. Pass the same `-Dist` as in the build.

To make just the artwork packs and their checksums on any host with CMake
3.20 or newer, run this from the checkout root with a separate output folder.

```sh
cmake -DDIST=../art-dist -P packaging/artwork.cmake
```

## What both Windows ZIPs include

- `leyline-qt.exe`, the Qt DLLs and plugins it needs (windeployqt), and the Visual C++ runtime
  DLLs beside the exe. Microsoft's runtime installer and the DirectX shader compiler
  are left out: the DLLs make the first redundant and Leyline never loads the second.
- `dictionaries\`: the bundled en_US Hunspell dictionary and its licence.
- `README.txt` (from `zip\README.txt`), `LICENSE.txt`, `NOTICE.md`.
- `licenses\`: Qt's LGPL-3.0, the font licences, Hunspell's, and `rust-crates.txt`, the
  licence files of every crate linked into the exe, gathered from cargo's registry at
  package time. A few crates are published without their licence file; their texts are
  kept in `zip\crate-licenses\`, and a crate with neither stops the build.

`leyline-qt.exe` is at the root of each ZIP.

## Signing

The exe is not signed unless asked. `-SignThumbprint` signs with a certificate from the
user's store; `-SignMetadata` signs through Azure Artifact Signing. An unsigned exe runs;
Windows shows its SmartScreen notice on the first start of a downloaded copy.

## Things that went wrong once

- A tool that prints a banner on stderr ends a script that runs under
  `$ErrorActionPreference = 'Stop'`. Do not redirect native stderr into the pipeline there.
- Native exit codes are not errors to PowerShell. Every native step is followed by a check
  of `$LASTEXITCODE`; without them a failed build packaged the previous exe.
- Windows Qt ignores `XDG_*` variables. The test suites isolate themselves in their own
  `main()`; an ad-hoc run of the exe uses the real profile.
- The exe is a GUI-subsystem program. Both scripts use `probe.ps1` to capture output
  and wait up to 30 seconds. If the Windows platform plugin hangs at exit over SSH,
  retry verification from the desktop.
