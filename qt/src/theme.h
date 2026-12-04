// Document colours derived from the application palette, so the LXQt palette
// (or the dark fallback) governs the reading surface too.
#pragma once
#include <QColor>
#include <QPalette>
#include <QString>

struct Theme {
    QColor surface, text, heading, muted, faint, rule, bullet, link, tag, mark, markText, code, refBg, highlight, edit, embed;
    QColor accent;  // the palette highlight itself, for an edge or a bar
    QColor raised;  // a row lifted from the surface (a selected palette row) without recolouring its text
    QColor warn;    // a refusal or a failed save: the status line and the title's hazard sign (asked 2026-10-27)
    // A lit nav item that takes over a reading pane (Journals, Page graph) wears gold; the
    // page-list swappers (Recent, Pinned, the graph switcher) keep the blue refBg (2026-10-28).
    QColor goldEdge, goldBg, goldText;
};

Theme themeFromPalette();

// The palette for a theme setting (dark, light, system; asked 2026-10-27) given the
// desktop's own: dark keeps a dark desktop's palette and gives a light desktop the
// built-in dark one; light the mirror image; system the desktop's untouched.
QPalette paletteForTheme(const QString &theme, const QPalette &desktop);
// Sets that palette on the application, with Fusion for a built-in one and the
// desktop's style otherwise. The desktop palette and style are the ones read at start.
void applyTheme(const QString &theme, const QPalette &desktop, const QString &desktopStyle);
