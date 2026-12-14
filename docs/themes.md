# Themes

A theme is a folder: a small text file, `theme.ini`, and any pictures it shows behind
the sidebar. Every theme but Dark, Light and Follow the desktop is such a folder in
your themes folder, the ones Leyline brings and your own alike. Any of them can be
edited there, and none needs a rebuild:

| | |
|---|---|
| Linux | `~/.local/share/leyline/themes/` |
| Windows | `%LOCALAPPDATA%\leyline\themes\` |

The folder's name is the theme's name in settings: lower-case letters, digits and
hyphens. To share a custom theme, zip its folder. **Copy this theme**
makes a self-contained folder with the pictures currently available.

## Installing sidebar art

Full and Lite have the same 19 themes, including the same styles and colours.
Full includes the pictures beside the executable. Lite reads pictures you add
or already have. Neither edition needs a connection to use them.

1. Download one theme's ZIP or the complete set from the [gallery](gallery.md).
2. In **Options → Theme**, click **Open themes folder**. Open the ZIP and
   drag its `sidebar-art` folder into the folder Leyline opened. Merge folders
   when asked. Replacing a file replaces that downloaded picture.
3. Choose **Reload themes**, then select the theme and a picture. Choose
   **None** to turn the picture off. Turn off **Animate** for a still.

For example, the Noir pack contains `sidebar-art/noir/nebula.png`. The packs
contain only PNGs, so extracting one leaves your colours and settings alone.
To remove a pack, remove its folder inside `sidebar-art` and reload.

For each picture, Leyline takes the first usable file in this order.

1. A picture next to the theme's `theme.ini`, including pictures saved by older
   releases. Move one of these aside to see a newer copy from a pack.
2. A picture in `sidebar-art/<theme>/` inside your themes folder.
3. A picture in `sidebar-art/<theme>/` beside the executable (Full).

Missing pictures are skipped. An unreadable file gets a note on the Theme tab.
A saved choice returns when its file does. Until then the first available
picture is used, or no picture if the theme has none. **None** stays off.

To share just a new picture, put it in `sidebar-art/<theme>/` and zip the
`sidebar-art` folder. Use a lower-case name like `pine-trees.png`. Pack files
without an entry in `[art]` appear after the listed pictures, in filename
order, with titles like “Pine trees”. The name `none` is reserved.

## Making one

1. Options, Theme tab, pick the theme nearest to what you want and press **Copy this
   theme**. Leyline writes a copy into your themes folder, switches to it, and says
   where it is. **Open themes folder** takes you there.
2. Edit the copy's `theme.ini` in a text editor. The file opens with notes on what
   each key does.
3. Press **Reload themes**. The window is redrawn with the file as it now stands.

To make a theme from nothing, four colours are enough:

```ini
name = Dusk

[colours]
window = #241f2e
base   = #1b1723
text   = #e7e0f0
accent = #7d5bd0
```

## The themes Leyline brings

Leyline writes each of its themes into the themes folder when it starts and finds
the theme's folder missing. From then on the folder is the theme: edit its
`theme.ini` or swap its pictures, press **Reload themes**, and the change is in.

- **To get the original back**, delete the theme's folder and press Reload themes.
- **To keep the original and have a variant**, use Copy this theme instead and edit
  the copy.
- **A newer Leyline brings a theme up to date** when you have not changed it. One
  you have changed is left as you made it. If the newer Leyline's version of it
  differs from the one you started from, the Theme tab says so: rename your folder
  to keep yours beside the new one, or delete it to take the new one.
- **What counts as changed** is the folder's `theme.ini`. Updating the definition
  leaves every picture and other file in place.
- **When a theme retires**, Leyline leaves its folder on disk for older versions.
  An untouched copy disappears from the picker. An edited copy stays as a theme
  of your own. If you had Candlelight selected, its replacement is Scriptorium
  with Cinder, or with None if you had turned the picture off. Lite can use
  Cinder directly from an untouched Candlelight folder when no pack supplies it.
- `.shipped` in the themes folder is Leyline's record of what it wrote, which is
  how it tells the two cases apart. Without it, a theme that differs from
  Leyline's counts as changed.

Dark, Light and Follow the desktop are not folders. They follow the desktop's
palette and live in `theme.cpp`.

## The file

`key = value`, one to a line, under `[sections]`. A line starting with `;` or `#` is
a note. Colours are written `#rrggbb`. Everything in the file has to be understood:
a misspelt key or section is reported, and the theme is not offered until it is
fixed.

Above the sections:

| Key | |
|---|---|
| `name` | the title under the theme's picture; the folder's name when left out |

`[colours]` (`[colors]` is read too):

| Key | What it colours | |
|---|---|---|
| `window` | the sidebar, dialogs, buttons | needed |
| `base` | the page | needed |
| `text` | text, on both | needed |
| `accent` | the selected row and selected text; white text sits on it | needed |
| `heading`, `link`, `tag`, `bullet` | those four things on the page | mixed when left out |
| `lit` | highlighted text, and the sidebar row that owns a pane | gold when left out |
| `second` | the tab mark of the right-hand pane | |

Every other colour (muted text, rules, chips, the block being edited) is mixed from
these in `themeOf` (`qt/src/theme.cpp`).

`[chrome]`, for a look flat colours cannot give:

| Key | |
|---|---|
| `sheet` | the look of buttons, tabs, fields and scroll bars: `gloss` (glass and gel buttons, as Aero), `soft` (softer gels and an orange line on the open tab, as Luna) or `bevel` (grey bevelled edges, as Classic) |
| `orbs` | `yes` paints bullets as glass orbs |
| `square` | `yes` draws chips, pills and cards with corners |

`[inks]` gives the sheet its colours, and a theme that names a sheet must give every
one of them; Leyline lists any that are missing. The easy way to have them all is to
copy a theme that uses the sheet. An ink is a colour and nothing else: `#rrggbb`, or
`rgba(r, g, b, a)` for a see-through one. An ink named `back0` is the top of the
gradient behind the sidebar, and the theme's picture in the picker uses it.

`[art]` lists pictures for behind the sidebar:

```ini
[art]
forest = Forest
```

offers `forest.png` from the theme's folder as "Forest", beside None, on the Theme
tab. The first available one is shown until another is picked. See "Art behind the
sidebar" below for what makes a picture work there.

## What Leyline says about a theme

Under the buttons on the Theme tab:

- **Theme and artwork problems** lists each fault with its line, for example
  `dusk-2: line 7: accent = purple is not a colour; write it as #rrggbb`.
- **Hard to read in this theme** lists, for a theme of your own that is in use, the
  pairs whose contrast is low, with the ratio measured: `text on the sidebar #cad0db
  on #3b4252 is 6.52, floor 7`. The floors are 7 for body text, 4.5 for other text
  and 3 for white on the selection. This is advice; the theme still works.

## Art behind the sidebar

A picture is a PNG, still or animated ("A picture that moves", below). It is drawn at the sidebar's top left, fitted to the sidebar's
width, so its height follows from its shape. Most shipped pictures are 500 pixels
wide, twice the sidebar's usual 250 units. Computer Terminal is 400 pixels wide.
Nebula, Cinder and Veil use the sidebar's native 250 pixels. A picture may be at
most 8 megapixels.

- **It should end in transparency** at the bottom, and may be transparent anywhere:
  the theme's own ground shows through and takes over below it.
- **What the sidebar leaves visible.** The nav rows fill the top 270 units with their
  labels on the left; the page list covers the middle with the wash, which lets about a
  third of the picture through unless changed; the buttons at the bottom are opaque.
  So the subject belongs at the top right and the left 45% stays calm and low in
  contrast. A picture may run the full height: under the list it reads as texture,
  and between the buttons only slivers of it show.
- **Bubbles breaks that rule on purpose.** It fills the whole width with detail and
  leans on the wash and the outline for its text (asked 2026-12-13: enough had been
  done for readability to make a stride towards style). Do not thin it out to match
  the others.
- **Glass and bubbles must not carry a window-shaped glint.** Image models paint a
  four-pane window reflection on glossy spheres by default, and in this program's
  Aero themes that reads as the Windows logo. The first Bubbles had one and was
  replaced for it. Ban it in the prompt, and look at every large bubble before a
  picture goes in.

A painted picture is cut to shape like this, which scales it and fades its last
300 rows. A 2:3 picture (1024 x 1536) comes out 750 rows tall, which is the top 375
units of the sidebar; a 1:3 one (724 x 2172, the tallest the image model used here
will paint) comes out 1500 rows, 750 units. Aurora and Horizon are the first kind,
Bubbles the second. `-size` is the picture's height after scaling, less the 300:

```sh
magick painted.png -resize 500x \
    \( -size 500x1200 xc:white -size 500x300 gradient:white-black -append \) \
    -alpha off -compose CopyOpacity -composite bubbles.png
oxipng -o 4 --strip safe bubbles.png
```

A drawn one keeps its SVG beside the PNG and is rendered with `rsvg-convert -z 2`.

**Readable text on art** follows the rule a full-art card uses. Behind text goes a
wash of the page's colour (`look/textWash`, 65% unless changed; the lists take it
as their background, and it lies over the left of the nav rows, fading out before
the right edge). Around text goes a one-pixel outline in that same colour. The wash
alone lets a word sink where the art matches its ink; the outline alone loses text
on busy art. Both are on whenever a picture is, and off otherwise. A lit or
hovered sidebar row, and the selected row of a list, is 45% solid over art, so the
picture shows through it; this is what lets a picture run the whole height of the
sidebar.

A theme that names no sheet (`[chrome]`) draws plain opaque buttons, which would
block the picture. So while such a theme shows a picture, its sidebar buttons (the
page controls and the actions along the foot) are given a translucent face with a
hairline edge, the way the gel sheets' glass buttons let the picture through,
without the rest of that look. A theme that names a sheet styles its own buttons
and is left as it is.

The picture setting (`look/backdrop`) is one name for all themes. Under a theme that
has no picture of that name, its first one is shown.

`LEYLINE_SIDEBAR_ART=/path/to/picture.png` replaces the picture of whatever theme is
in use if the theme offers art and the setting is not None. It lets you compare
several candidates in screenshots.

## A picture that moves

A picture may be an animated PNG (APNG). It keeps its `.png` name and is listed
under `[art]` like any other. Scriptorium's candles, Tidewater's Soundings,
Phosphor's Computer Terminal, Night Sky's Starfield, Dusk's Sunset and Amber's
Plotter are shipped examples. To redraw Plotter with its orbiting satellite,
run `qt/lab/plotter.sh /tmp/plotter.png` from the repository root with a fresh
output path. Field Station is Amber's still alternative.

**Nebula** in Noir, **Cinder** in Scriptorium and **Veil** in Dusk each loop
in nine seconds. Scriptorium starts with Niche and Dusk with Sunset. Pick a
different picture under Options → Theme. Choose None for a plain sidebar.

To redraw the three clouds, run `qt/lab/nebula.sh /tmp/leyline-nebula` with a
new output directory. The builder needs g++ with OpenMP and ffmpeg. It samples
each pixel four times and writes full-colour PNGs. The upper 270 rows update
at 20 frames per second. The list below updates every third frame and the
transparent fade stays still. This lets the PNG store only changes over the
opaque part of the picture. The editor uses its usual PNG player.

To make animated **Bubbles** for Aero and Aero Dark, run
`qt/lab/bubbles.sh /tmp/leyline-bubbles` with a new output directory.
The builder needs Rust, ImageMagick 7, pngquant and ffmpeg. It draws each
frame in Rust, then selects one palette per theme from four phases of the
loop. Each animated PNG runs for 12 seconds at 25 frames per second.
Back up the two original `bubbles.png` files outside the themes folder.
Copy `day.png` into Aero and `night.png` into Aero Dark, naming each copy
`bubbles.png`. Press **Reload themes** and choose **Bubbles**. If you already
have a separate **Bubbles in Motion** entry, you can use its PNG instead
and remove the extra `bubbles-motion` line from `[art]`. As with any local edit,
those folders retain your changes when an update brings a different original.

For a moving picture, **Options → Theme** offers two playback controls.
Turn off **Animate** to show the PNG's still. With animation on, Leyline
holds the current frame when you switch to another app unless you check
**Keep animating when unfocused** (`look/artUnfocused`, off by default).
That choice applies to all themes. Hiding the sidebar or minimizing the
window always pauses playback. Adjusting **Text wash** preserves the frame.

- **Any tool that writes APNG will do**, for example
  `ffmpeg -framerate 10 -i f%03d.png -plays 0 -f apng picture.png`.
- **What it costs is the part that moves, times how often.** For each frame Leyline
  decodes that frame's rectangle and repaints the sidebar under it, labels and all.
  Scriptorium's candle is a 36 x 70 flame, at times with 190 pixels of light around
  it, eleven times a second, about 1% of one core while playing and
  nothing while paused. Keep the moving part small. A picture that changes all
  over costs many times that.
- **The cheapest shape** lays every frame after the first over the still and takes
  it away again when its time is up (the format calls this blend "over", dispose
  "previous"). A frame then holds only what differs, see-through light included, and
  a play ends on the still with nothing to put back. ffmpeg picks each frame's
  rectangle and what becomes of it by itself, but it cannot know that a frame is
  light laid over the still, so it stores those pixels whole. `leyline-apngtool
  join` builds the file from a still and a list of patches, and `qt/lab/flame.sh`
  is the script that bent the painted flames into Scriptorium's frames. ffmpeg's
  decoder plays the three shipped files as Leyline does, to within one level of
  255 where light is blended.
- **Computer Terminal is the costly shape, shipped knowing it.** Its falling
  characters change the whole 400 x 1152 picture 12.5 times a second: 7% of one
  core while playing, nothing while paused, 4 MB of file.
  `qt/lab/digital-rain/make-art.sh` draws it.
- **A frame is shown for at least 30 milliseconds**, whatever the file asks.
- **An animation that cannot be played as written shows as its still**, and the
  Theme tab says why under its buttons: `The sidebar picture does not move: frame 3
  lies outside the picture.`
- `leyline-apngtool info picture.png` lists the frames, where each goes and what it
  costs; `bench` times it; `frames` writes one play out as pictures.

**Why APNG, and not WebP or GIF.** The same 36 frames in each format, in the running
program on one desktop (2026-12-13; CPU is a share of one core while the window has
the focus, over thirty seconds):

| | File | CPU |
|---|---|---|
| The still | | 0.0% |
| APNG, frames over the still (as shipped) | 910 KB | 0.9% to 1.3% |
| APNG as ffmpeg writes it | 1389 KB | 1.6% |
| WebP, lossless, through Qt's reader | 918 KB | 8.1% |
| WebP, lossy at 90, through Qt's reader | 59 KB | 6.5% |

Decoding is cheap in all of them (0.2 to 0.7 ms a frame). The difference is that an
APNG frame says which rectangle it changes, and Qt's readers for WebP and GIF hand
over a whole picture without saying what changed, so the whole sidebar is repainted
every frame. Reading WebP ourselves would need its library on every platform; an APNG
frame is PNG data that Qt already decodes (`qt/src/apng.cpp` rebuilds each frame as
a small PNG file). An APNG is also still a PNG, so the size check, the theme picker
and a copy of the theme treat it as they treat any picture. What is given up is
size: lossy WebP is a fifteenth of the file.

## Shipping a theme with Leyline

1. Make it as a folder of your own, as above, until it looks right.
2. Move the folder to `qt/themes/<name>/`. The build embeds `theme.ini` and
   copies PNGs to `sidebar-art/<name>/` beside the executable. A folder's name is what `look/theme` in
   `leyline.ini` holds; never rename one that has shipped.
3. Add the name to `shipped[]` in `qt/src/theme.cpp`, which is the picker's order. A
   folder left out of it fails `everyShippedThemeFolderIsInThePickerAndSound`.
4. Run the contrast test. A shipped theme has to meet the floors; fix the file, not
   the test. For someone else's palette (Nord, Gruvbox), use only the palette's own
   colours, choose which one sits where to meet the floors, and credit the palette in
   `NOTICE.md`. Generated art is credited there too.
5. Update the theme counts and list positions written in the tests. Run the suite:
   each failure names one, and there are eight, in `optionsAndAdvancedSitSideBySideAndSplitTheRows`,
   `everyShippedThemeFolderIsInThePickerAndSound` and the three tests of a user's own
   themes. Add a theme with a sheet to the list in
   `aSheetThemeFillsItsSheetBuildsAWindowAndLeavesNothingBehind`.

To change a theme that already ships, edit it in your own themes folder until it
looks right, then copy its `theme.ini` and pictures over `qt/themes/<name>/`. The
next launch compares the definition with its record in `.shipped`. Check the
result in a fresh profile so that local art does not mask a missing file.
Run `cmake -DDIST=/path/to/output -P packaging/artwork.cmake` from the repository
root to make just the packs and their SHA-256 manifest in a separate directory.

## A new sheet

The sheets are `qt/sheets/*.qss`: Qt style sheets with `@ink@` names where a theme's
colours go. A new `.qss` there is a new value for `sheet`.

- Every `@ink@` in a sheet needs a value in every theme that names it. Leyline
  refuses a theme with one missing, because Qt drops a rule that still holds an
  unfilled name without a word.
- The gel sheets paint the New Page button bright green on every theme, so the page
  drawn on it takes the darker of the theme's text and ground (`Theme::newPageInk`).
- A style sheet styles each widget as it is constructed. Code that runs from an
  event filter must not assume the window is complete.
- A theme's own folder cannot bring a sheet. A sheet styles widgets by their names
  in the code, which change between versions, and a broken one can hide controls;
  inks are held to colours for the same reason (`isInkValue` in `theme_file.cpp`).

## Seeing a theme without touching your own settings

```sh
prof=$(mktemp -d); mkdir -p "$prof/config/leyline" "$prof/data/leyline/themes"
cp -r my-theme "$prof/data/leyline/themes/"        # only for a theme that is not shipped
printf '[look]\ntheme=%s\n' my-theme > "$prof/config/leyline/leyline.ini"
env XDG_CONFIG_HOME="$prof/config" XDG_DATA_HOME="$prof/data" XDG_CACHE_HOME="$prof/cache" \
    XDG_STATE_HOME="$prof/state" QT_QPA_PLATFORM=offscreen \
    build/leyline-qt --source /path/to/a/copy/of/a/graph --page pages/Some.md \
    --size 1000x700 --screenshot my-theme.png
```

The profile's first start writes Leyline's themes into its `data/leyline/themes`.
Use a copy of a graph, and a window at least 900 wide (a narrower one hides the
sidebar). If every theme's screenshot comes out the same size in bytes, the settings
file was not read: its name is `leyline.ini`. A theme that is not found, or has a
fault, starts as Dark. A screenshot shows a moving picture as its still, so two shots
of one thing are the same file.

## The code and its tests

`qt/src/theme_file.*` reads and writes the file. `qt/src/theme.*` writes Leyline's
own themes into the themes folder and keeps them up to date (`placeShipped`), finds
the folders, and turns a theme into a palette, the document's colours and a style sheet.
`qt/src/backdrop.*` paints the picture and keeps text readable on it.
`qt/src/apng.*` reads an animated PNG and plays it.

The tests are in `qt/tests/navigation.cpp`; run one by name with
`QT_QPA_PLATFORM=offscreen build/leyline-qt-tests <name>`.

| Test | What it holds |
|---|---|
| `aThemeFileIsReadKeyByKeyAndSaysWhatIsWrongWithIt` | every key, and each fault's message with its line |
| `aThemeFileSurvivesBeingWrittenAndReadBack` | 500 generated themes a run, written and read back; prints its seed, replayed with `LEYLINE_THEME_SEED` |
| `everyShippedThemeFolderIsInThePickerAndSound` | the folders compiled in are the picker's list, and none has a fault |
| `optionalArtCanBeAddedCopiedAndRemovedWithoutTouchingAPalette` | optional and broken pictures, pack discovery and independent copies |
| `packsOverrideFullAndRemovingThemRevealsTheOriginal` | local, downloaded and bundled art in order |
| `eachShippedThemeIsWrittenIntoTheThemesFolderAsItsOriginal` | a new profile gets all sixteen definitions, without any PNGs, and independent digest checks |
| `editingAShippedThemesFolderChangesThatThemeInItsPlace` | an edited shipped theme is that theme, in its place in the picker |
| `deletingAShippedThemesFolderGivesTheOriginalBack` | a deleted folder comes back as the original |
| `anUntouchedOlderCopyOfAShippedThemeIsBroughtUpToDate` | an update replaces an untouched copy, keeps all pictures and other files |
| `anEditedCopyOfAShippedThemeIsLeftAloneAndTheNewerOneNoted` | an update leaves an edited copy alone and says so on the Theme tab, every time |
| `withNoRecordAChangedShippedThemeIsLeftAloneAndRecordedAsCurrent` | a themes folder without `.shipped` |
| `aBrokenEditOfAShippedThemeIsReportedAndNotOfferedUntilFixed` | a fault in a shipped theme's folder is reported like any other |
| `aThemeInTheUsersFolderIsOfferedAppliedAndReportedWhenWrong` | a theme of the user's with a picture of another width; seven kinds of unusable folder |
| `copyingAThemeMakesAFolderThatReadsBackAsTheSameTheme` | Copy this theme, for a theme with a sheet and pictures and for Dark |
| `theThemeTabCopiesReloadsAndReportsTheUsersThemes` | the three buttons, the notes under them, and thirty themes in a dialog no taller than before |
| `retiringCandlelightKeepsThePictureAndRecognisesCustomCopies` | an untouched old theme, its replacement picture, None and a user's own edits |
| `everyThemeKeepsItsTextReadable` | the contrast floors, for every theme, and the program's own report of them |
| `aSheetThemeFillsItsSheetBuildsAWindowAndLeavesNothingBehind` | no `@ink@` left unfilled; a window can be built under the sheet; the sheet is gone after |
| `aBackdropPaintsTheSidebarWashesTheListsAndOutlinesTheText` | the shipped pictures and their sizes; the wash's strength; outline on and off |
| `anAnimatedPngIsReadFrameByFrameAndPlayedAsItsFormatSays` | four frames worked by hand, each fault's message, a damaged frame |
| `anAnimationComposesAsAPlainReadingOfTheFormatAndNamesEveryPixelItChanges` | 300 generated animations a run, three plays each, against the format read plainly; prints its seed, replayed with `LEYLINE_APNG_SEED` |
| `anAnimationFromAnotherEncoderPlaysAsTheFramesItWasMadeFrom` | a file written by ffmpeg, against the frames it was given |
| `aMovingPictureMovesWhileItIsShownAndRepaintsOnlyWhatMoves` | frame preservation, partial repaints, hiding and minimizing, saved animation controls, the note for a faulty picture |
| `theScriptoriumCandlesAreSmallAndRestOnTheirStill` | the three shipped animations keep the cheap shape |
| `theNewPageIconIsDarkWhereverItsButtonIsBrightGreen` | the icon's ink against the green button |
| `optionsAndAdvancedSitSideBySideAndSplitTheRows` | one picture per theme (its count is written in the test), and the dialog still fits a laptop screen |

## Credit

Someone else's palette, and any generated art, is named in `NOTICE.md`.
