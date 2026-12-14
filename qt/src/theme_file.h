// A theme as a file a person can write: a folder holding theme.ini and, for art behind
// the sidebar, its pictures. The themes Leyline ships are such folders too (qt/themes,
// compiled in as originals and written from there into the themes folder of Leyline's
// data); a user's own sit in that folder beside them.
// docs/themes.md is the reference for the format.
//
//   name = Dusk
//
//   [colours]
//   window = #241f2e
//   base   = #1b1723
//   text   = #e7e0f0
//   accent = #7d5bd0
//
// A line starting with ; or # is a note. Everything a file says must be understood: an
// unknown key or section is a problem, not something to skip, so a misspelt key cannot
// pass for a setting that did nothing.
#pragma once
#include <QColor>
#include <QList>
#include <QString>
#include <QStringList>
#include <utility>

// A picture for behind the sidebar: its name in settings and its title in the picker.
// The file is <token>.png in the theme's folder.
struct BackdropChoice {
    QString token, title;
    bool operator==(const BackdropChoice &other) const { return token == other.token && title == other.title; }
};

struct ThemeFile {
    QString title;
    // These four make a theme: behind the sidebar and on buttons; the page; text on both;
    // the selected row, which carries white text.
    QColor window, base, text, accent;
    // A colour left out here is invalid, and the program mixes one from the four.
    QColor heading, link, tag, bullet;
    QColor lit;     // a highlight, and the sidebar row that owns a pane
    QColor second;  // the right pane's tab mark
    // Chrome flat colours cannot give: the name of a style sheet (qt/sheets) and the
    // values for its @ink@ names, in the file's order.
    QString sheet;
    QList<std::pair<QString, QString>> inks;
    bool orbs = false;    // bullets painted as gel orbs
    bool square = false;  // chips, pills and cards drawn with corners
    QList<BackdropChoice> backdrops;

    QString ink(const QString &name) const;  // empty when the theme has no such ink
    bool operator==(const ThemeFile &other) const;
};

// What a colour key of [colours] is called and what it colours, in the file's order.
struct ThemeColourKey {
    const char *name;
    QColor ThemeFile::*field;
    bool needed;
    const char *colours;
};
QList<ThemeColourKey> themeColourKeys();

// Whether a name can be a theme's folder, a sheet or a picture: lower-case letters,
// digits, hyphens and underscores, starting with a letter or digit. One spelling per
// name keeps two folders from being the same theme on a file system that ignores case.
bool isThemeToken(const QString &name);

// Reads a theme file. Each thing wrong with it is one entry in problems, with its line
// number where it has one; a file with any is not a usable theme.
ThemeFile parseThemeFile(const QString &text, QStringList *problems);
// Writes one. Reading the result gives the same theme back. With notes, the file opens
// with a short account of the format, for a copy someone is about to edit.
QString writeThemeFile(const ThemeFile &theme, bool notes = false);
