Leyline @VERSION@ for Windows (64-bit)


Leyline is an outliner for Logseq graphs. It opens a folder of Markdown notes
and edits the files in place; Logseq can still open the same folder.

To run it
---------
Unzip everything into a folder of its own and start leyline-qt.exe. There is
no installer. Keep the files together: the program needs the DLLs and folders
beside it.

The program is not code-signed, so the first start of a downloaded copy shows
"Windows protected your PC". Choose More info, then Run anyway.

Needs Windows 10 version 1809 or newer, 64-bit, not S mode.

To update or switch editions, close Leyline and unzip into a fresh folder.
This keeps an older copy of the bundled artwork from carrying over into Lite.

Sidebar artwork
---------------
Full and Lite have the same program and palettes. Full also includes the
sidebar-art folder beside leyline-qt.exe. Both editions use your own themes
and any artwork you have installed.

Choose a theme's artwork pack or the pack with all pictures at
https://github.com/nyanmeister/leyline/releases/tag/v@VERSION@

1. In Options > Theme, click Open themes folder.
2. Open the downloaded ZIP. Drag its sidebar-art folder into the themes
   folder. Merge folders if asked. The packs contain only pictures.
3. Click Reload themes. Pick a picture or choose None.

For example, Noir's picture goes at
%LOCALAPPDATA%\leyline\themes\sidebar-art\noir\nebula.png.

Where it keeps things
---------------------
Your notes stay where you put them. Settings are in %APPDATA%\leyline and the
recovery database in %LOCALAPPDATA%\leyline. Deleting the program folder and
those two removes Leyline completely.

If a folder refuses to save, Leyline says so. Windows' Controlled folder
access blocks unknown programs from Documents; either allow leyline-qt.exe
there or keep the graph in another folder.

Source and licence
------------------
Leyline is free software under the GNU General Public License, version 3 or
later: see LICENSE.txt. This build was made from the source at
https://github.com/nyanmeister/leyline, tag v@VERSION@, with the scripts in
packaging/windows there.

NOTICE.md says who wrote the program and what it includes. The licences of
everything bundled in this folder are under licenses\: Qt (LGPL-3.0; the Qt
DLLs here are unmodified and may be replaced with your own build of the same
Qt version), the Rust crates linked into the program, Hunspell, the fonts and
the dictionary. The msvcp140*.dll, vcruntime140*.dll, concrt140.dll,
vccorlib140.dll files and vc_redist.x64.exe are Microsoft's Visual C++
runtime, redistributed as Microsoft permits. dxcompiler.dll and dxil.dll are
Microsoft's DirectX Shader Compiler as shipped with Qt.
