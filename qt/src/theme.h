// Document colours. A theme read from a folder (theme_file.h) carries its own; without
// one they are derived from the application palette, so the desktop's palette (or the
// dark fallback) governs the reading surface too.
#pragma once
#include "theme_file.h"
#include <QColor>
#include <QList>
#include <QPalette>
#include <QString>
#include <QStringList>

struct Theme {
    QColor surface, text, heading, muted, faint, rule, bullet, link, tag, mark, markText, code, refBg, highlight, edit, embed;
    QColor accent;  // the palette highlight itself, for an edge or a bar
    QColor raised;  // a row lifted from the surface (a selected palette row) without recolouring its text
    QColor warn;    // a refusal or a failed save: the status line and the title's hazard sign (asked 2026-10-27)
    // A lit nav item that takes over a reading pane (Journals, Page graph) wears gold; the
    // page-list swappers (Recent, Pinned, the graph switcher) keep the blue refBg (2026-10-28).
    QColor goldEdge, goldBg, goldText;
    QColor paneA, paneB;  // the tab bar's marks for the tab in the left pane and the one in the right
    QString scheme;       // the theme's folder name; empty for dark, light and the desktop's own
    // The page drawn on the New Page button. The gel schemes make that button bright
    // green whatever the theme, so there the ink is the darker of text and ground
    // (asked 2026-12-12: a pale page on Aero Dark's green was hard to see).
    QColor newPageInk;
    bool glossy = false;  // bullets are orbs lit from above (the gel schemes)
    bool square = false;  // chips, pills and cards have corners (the bevelled schemes)
    bool hasSheet = false;  // the theme names a style sheet (gloss/soft/bevel), which
                            // styles its own buttons; a sheetless theme over art gets
                            // translucent sidebar buttons so the picture shows through.
};

// The colours of the theme applied last (applyTheme), or of the palette alone when
// none was.
Theme themeFromPalette();

// Whether a settings token names a theme: dark, light, system, or a theme in a folder,
// shipped or the user's own.
bool isTheme(const QString &token);

// The user's themes folder: one folder per theme, named as settings name the theme.
// The shipped themes are here too, written from the originals compiled in whenever
// their folder is missing, and are edited here like the user's own.
QString userThemesFolder();
// Reads the folders again, writing back any shipped theme whose folder is gone. The
// theme in use is not applied again; applyTheme does that.
void reloadThemes();
// What kept a folder from being a theme, one entry per fault, each led by the folder's name.
QStringList themeProblems();
// Shipped themes the user has changed and this Leyline has a newer original of, each
// entry led by the folder's name and saying how to get the new one.
QStringList themeUpdates();
// What a theme folder's theme.ini and PNGs digest to. A shipped theme's folder that
// digests as its original does has not been edited.
QString themeFolderDigest(const QString &dir);
// Writes a theme into the user's folder as a copy to edit (its file with notes on the
// format, and its pictures) and returns the new folder; empty, with the reason, when it
// could not. Dark, light and system give the built-in palette's four colours.
QString copyTheme(const QString &theme, QString *error);
// A theme's pictures for behind the sidebar (backdrop.h), in its file's order, and the
// folder they are in; none for most themes.
QList<BackdropChoice> themeBackdrops(const QString &theme, QString *folder = nullptr);

// A theme as the picker offers it: its settings token, its name, and its look for a
// swatch. Dark, light and system show the built-in palettes, since on a desktop that
// already agrees they are the desktop's own; system's look is the dark one.
struct ThemeChoice {
    QString token, title;
    Theme look;
    QColor window, windowTop;  // behind the sidebar; the top differs where that is a gradient
    bool own = false;          // made by the user, not one Leyline ships
};
QList<ThemeChoice> themeChoices();

// WCAG 2 contrast between two colours, 1 to 21.
double contrastRatio(const QColor &a, const QColor &b);
// The pairs of a theme that are hard to read, each with the ratio measured and the
// floor it missed: 7 for body text, 4.5 for other text, 3 for white on the selection.
// Every shipped theme has none as shipped; for an edited one, or a user's own, it is advice.
QStringList themeReadability(const ThemeChoice &choice);

// The palette for a theme setting given the desktop's own. A scheme brings its
// palette whatever the desktop; dark keeps a dark desktop's palette and gives a
// light desktop the built-in dark one; light the mirror image; system the
// desktop's untouched (asked 2026-10-27).
QPalette paletteForTheme(const QString &theme, const QPalette &desktop);
// Sets that palette on the application, with Fusion for a built-in one and the
// desktop's style otherwise. The desktop palette and style are the ones read at start.
void applyTheme(const QString &theme, const QPalette &desktop, const QString &desktopStyle);
