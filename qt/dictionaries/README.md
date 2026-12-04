# Bundled dictionary

`en_US.aff` / `en_US.dic`: the SCOWL-derived American English Hunspell dictionary
(https://wordlist.aspell.net, version 2026.02.25, as packaged by Arch Linux's
`hunspell-en_us`). Terms in `LICENSE-en_US.txt` (SCOWL's permissive licence; the affix
file is under Geoff Kuenning's BSD licence).

Why it is here: Windows has no dictionary directory, so the Windows zip ships this one
in `dictionaries/` beside `leyline-qt.exe` (`spelling.cpp` looks there after the user's
own `<data>/hunspell`). Linux builds keep using the distribution's dictionaries; this
copy is only a fallback there.
