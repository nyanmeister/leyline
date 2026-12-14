#include "theme.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMap>
#include <QPalette>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>

static QColor mix(const QColor &a, const QColor &b, double t) {
    return QColor::fromRgbF(a.redF() * (1 - t) + b.redF() * t, a.greenF() * (1 - t) + b.greenF() * t,
                            a.blueF() * (1 - t) + b.blueF() * t);
}

double contrastRatio(const QColor &a, const QColor &b) {
    auto luminance = [](const QColor &c) {
        auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
    };
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

// A scheme is a theme read from a folder (theme_file.h): the four colours every widget
// draws with and the inks a palette has no role for. Everything else is mixed from
// these, as it is for a desktop palette.
struct Scheme : ThemeFile {
    QString token;  // the folder's name, which is what settings hold
    QMap<QString, QString> pictures;  // available token to resolved PNG path
    bool own = false;  // made by the user, not one Leyline ships
};

// The themes Leyline ships, in the order the picker shows them. Each is a folder of
// qt/themes. The copy compiled in under :/themes is the original; the one in use is
// the folder of the same name in the user's themes folder, written from the original
// (placeShipped) so that it can be edited where it lies. The user's own follow, by name.
static const char *const shipped[] = {"night-sky", "atlas", "scriptorium", "tidewater", "dusk", "aero", "aero-dark", "luna", "noir",
                                      "classic", "classic-night", "phosphor", "amber", "ink", "nord", "gruvbox"};

// A style sheet by name, with @ink@ names where a theme's colours go (qt/sheets);
// empty when there is none of that name.
static QString sheetTemplate(const QString &name) {
    QFile file(QString(":/sheets/%1.qss").arg(name));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

static QString sheetOf(const Scheme &scheme) {
    QString sheet = sheetTemplate(scheme.sheet);
    for (const auto &[name, value] : scheme.inks) sheet.replace(QLatin1Char('@') + name + QLatin1Char('@'), value);
    return sheet;
}

// A pack adds files without editing a theme. Its known names keep their order
// and captions from [art]. Additional pictures can travel without an INI.
static void resolvePictures(Scheme *scheme, bool retiredCandlelight, QStringList *problems) {
    const QString subdir = "sidebar-art/" + scheme->token;
    const QDir themes(userThemesFolder());
    const QDir local(themes.filePath(scheme->token)), pack(themes.filePath(subdir));
    const QDir bundled(QDir(QCoreApplication::applicationDirPath()).filePath(subdir));
    QList<BackdropChoice> candidates;
    candidates.swap(scheme->backdrops);
    QSet<QString> listed;
    for (const auto &choice : candidates) listed.insert(choice.token);
    for (const QString &file : pack.entryList({"*.png"}, QDir::Files | QDir::CaseSensitive, QDir::Name)) {
        const QString token = file.chopped(4);
        if (!isThemeToken(token) || token == "none" || listed.contains(token)) continue;
        QString title = token;
        title.replace('-', ' ').replace('_', ' ');
        title[0] = title.at(0).toUpper();
        candidates.append({token, title});
    }

    for (const auto &choice : candidates) {
        const QString name = choice.token + ".png";
        // A picture the user has put beside theme.ini wins over a download,
        // which wins over Full. Lite simply lacks the last directory.
        QList<QDir> roots{local, pack, bundled};
        // A direct upgrade from Candlelight to Lite already has Cinder
        // in the retired folder. Never borrow from an edited theme.
        if (retiredCandlelight && scheme->token == "scriptorium" && choice.token == "cinder")
            roots.append(QDir(themes.filePath("candlelight")));
        for (const QDir &root : std::as_const(roots)) {
            const QString path = root.filePath(name);
            if (!QFileInfo(path).isFile()) continue;
            QImageReader picture(path, "png");
            picture.setAutoDetectImageFormat(false);
            const QSize size = picture.size();
            if (!picture.canRead() || !size.isValid())
                *problems << scheme->token + ": cannot read " + QDir::toNativeSeparators(path);
            else if (qint64(size.width()) * size.height() > 8'000'000)
                *problems << scheme->token + ": " + name + " is larger than 8 megapixels";
            else {
                scheme->pictures.insert(choice.token, path);
                scheme->backdrops.append(choice);
                break;
            }
        }
    }
}

// A missing sheet ink invalidates the theme. A missing or invalid picture
// affects only that choice, so a palette can always be used on its own.
static bool readTheme(const QString &dir, const QString &token, Scheme *scheme, QStringList *problems) {
    QStringList found;
    QFile file(QDir(dir).filePath("theme.ini"));
    if (!file.open(QIODevice::ReadOnly)) {
        found << "there is no theme.ini in the folder";
    } else if (file.size() > 256 * 1024) {
        found << "theme.ini is larger than 256 KB";
    } else {
        static_cast<ThemeFile &>(*scheme) = parseThemeFile(QString::fromUtf8(file.readAll()), &found);
        if (const QString sheet = sheetTemplate(scheme->sheet); !scheme->sheet.isEmpty() && sheet.isEmpty()) {
            found << QString("%1 is not a sheet; they are gloss, soft and bevel").arg(scheme->sheet);
        } else if (scheme->sheet.isEmpty() && !scheme->inks.isEmpty()) {
            found << "[inks] colours a sheet, and [chrome] names none";
        } else {
            QStringList missing;
            static const QRegularExpression ink("@([A-Za-z][A-Za-z0-9]*)@");
            for (auto it = ink.globalMatch(sheet); it.hasNext();)
                if (const QString name = it.next().captured(1); scheme->ink(name).isEmpty() && !missing.contains(name)) missing << name;
            if (!missing.isEmpty()) found << QString("the %1 sheet also needs these in [inks]: %2").arg(scheme->sheet, missing.join(", "));
        }
    }
    for (const QString &problem : found) problems->append(token + ": " + problem);
    scheme->token = token;
    if (scheme->title.isEmpty()) scheme->title = token;
    return found.isEmpty();
}

// A shipped definition is just theme.ini. For compatibility with records
// covering a whole folder, use the same sorted list of name/hash pairs.
static QString themeDigest(const QString &dir, const QStringList &files) {
    QByteArray lines;
    for (const QString &name : files) {
        QFile file(QDir(dir).filePath(name));
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) return {};
        lines += name.toUtf8() + ' ' + hash.result().toHex() + '\n';
    }
    return QString::fromLatin1(QCryptographicHash::hash(lines, QCryptographicHash::Sha256).toHex());
}

QString themeFolderDigest(const QString &dir) {
    QStringList names = QDir(dir).entryList({"theme.ini", "*.png"}, QDir::Files);
    names.sort();
    return themeDigest(dir, names);
}

QString userThemesFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("leyline/themes");
}

static bool isPaletteTheme(const QString &token) { return token == "dark" || token == "light" || token == "system"; }

struct Themes {
    QList<Scheme> schemes;
    QStringList problems;
    QStringList updates;
};

static bool copyDefinition(const QString &from, const QString &to) {
    QFile in(QDir(from).filePath("theme.ini"));
    QSaveFile out(QDir(to).filePath("theme.ini"));
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly)) return false;
    const QByteArray bytes = in.readAll();
    return out.write(bytes) == bytes.size() && out.commit();
}

// Leyline's record in the themes folder: for each shipped theme, the digest of the
// original its folder was last matched against, as `token = digest` lines. A folder
// that still digests to its entry is as Leyline wrote it.
static QMap<QString, QString> readPlaced(const QString &path) {
    QMap<QString, QString> placed;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) return placed;
    for (const QString &line : QString::fromUtf8(file.readAll()).split('\n'))
        if (const int at = line.indexOf('='); at > 0 && !line.startsWith(';')) placed.insert(line.left(at).trimmed(), line.mid(at + 1).trimmed());
    return placed;
}

static void writePlaced(const QString &path, const QMap<QString, QString> &placed) {
    QByteArray text = "; Leyline's record of the themes it wrote into this folder. It tells a theme you have\n"
                      "; changed, which an update leaves alone, from one you have not, which it brings up\n"
                      "; to date. Without this file every theme here that differs from Leyline's counts as changed.\n";
    for (auto it = placed.cbegin(); it != placed.cend(); ++it) text += it.key().toUtf8() + " = " + it.value().toUtf8() + '\n';
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(text) == text.size()) file.commit();
}

// Sees that each shipped theme has its folder in the user's themes folder, which is
// where it is read from and where it can be edited (asked 2026-12-13: the themes
// other than dark, light and the desktop's should be easier to modify).
//   - No folder: written from the original. So deleting a theme's folder and reloading
//     gives the original back.
//   - A folder as Leyline wrote it, and this Leyline's original differs: brought up to
//     date, leaving alone whatever else is in the folder.
//   - A folder that has been changed: left alone, with a note once the original has
//     moved on, since otherwise an update's new picture would never be seen.
// A theme whose folder cannot be written is read from the original instead.
static QMap<QString, QString> placeShipped(Themes *themes) {
    const QDir folder(userThemesFolder());
    const QString record = folder.filePath(".shipped");
    QMap<QString, QString> placed = readPlaced(record);
    const QMap<QString, QString> before = placed;
    bool writable = folder.mkpath(".");
    for (const char *name : shipped) {
        const QString token = name, original = QString(":/themes/") + token, path = folder.filePath(token);
        const QString digest = themeDigest(original, {"theme.ini"}), was = placed.value(token);
        if (!QFileInfo(path).isDir()) {
            if (!writable) continue;
            if (QFileInfo::exists(path)) {
                themes->problems << token + ": something that is not a folder has this theme's name; move it away";
                continue;
            }
            QTemporaryDir staging(folder.filePath("." + token + "-XXXXXX"));  // whole or not at all
            if (staging.isValid() && copyDefinition(original, staging.path()) && QDir().rename(staging.path(), path)) {
                placed[token] = digest;
            } else if (!QFileInfo(path).isDir()) {  // not another Leyline writing it at the same moment
                themes->problems << QString("Could not write Leyline's themes into %1; they are shown as shipped").arg(QDir::toNativeSeparators(folder.path()));
                writable = false;
            }
        } else if (was != digest) {
            const QString now = themeDigest(path, {"theme.ini"});
            if (now == digest || was.isEmpty()) {
                placed[token] = digest;  // already the original, or changed since nobody knows when
            } else if (now == was || themeFolderDigest(path) == was) {
                // Older records include PNGs. Leave them in place for Lite,
                // local overrides and older versions sharing this profile.
                if (copyDefinition(original, path)) {
                    placed[token] = digest;
                } else {
                    themes->problems << token + ": could not bring the theme's folder up to date";
                }
            } else {
                themes->updates << token + ": this Leyline brings a newer version of this theme, and yours has been changed. Rename the folder to keep yours "
                                           "beside the new one, or delete it to take the new one; then Reload themes.";
            }
        }
    }
    if (placed != before) writePlaced(record, placed);
    return placed;
}

static Themes readThemes() {
    Themes themes;
    const auto placed = placeShipped(&themes);
    const QDir folder(userThemesFolder());
    auto isShipped = [](const QString &name) { return std::any_of(std::begin(shipped), std::end(shipped), [&](const char *token) { return name == QLatin1String(token); }); };
    for (const char *token : shipped) {
        Scheme scheme;
        const QString placed = folder.filePath(token);
        if (readTheme(QFileInfo(placed).isDir() ? placed : QString(":/themes/") + token, token, &scheme, &themes.problems)) themes.schemes << scheme;
    }
    const int theirs = themes.schemes.size();
    bool retiredCandlelight = false;
    for (const QString &name : folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (isShipped(name) || name.startsWith('.')) continue;  // read above; a folder being written
        if (name == "sidebar-art" && !folder.exists(name + "/theme.ini")) continue;
        // An unchanged folder from a retired theme belongs to the old release.
        // Leave it for rollback. Edits and unrecorded folders are the user's.
        const QString original = placed.value(name);
        if (!original.isEmpty() && themeFolderDigest(folder.filePath(name)) == original) {
            if (name == "candlelight") retiredCandlelight = true;
            continue;
        }
        const bool taken = isPaletteTheme(name);
        Scheme scheme;
        scheme.own = true;
        if (!isThemeToken(name)) themes.problems << name + ": name a theme's folder in lower-case letters, digits and hyphens";
        else if (taken) themes.problems << name + ": Leyline has a theme of this name; rename the folder";
        else if (readTheme(folder.filePath(name), name, &scheme, &themes.problems)) themes.schemes << scheme;
    }
    for (Scheme &scheme : themes.schemes) resolvePictures(&scheme, retiredCandlelight, &themes.problems);
    std::stable_sort(themes.schemes.begin() + theirs, themes.schemes.end(),
                     [](const Scheme &a, const Scheme &b) { return a.title.compare(b.title, Qt::CaseInsensitive) < 0; });
    return themes;
}

// Read on first use and again by reloadThemes(). Nothing keeps a Scheme pointer across
// a reload: the theme in use is remembered by its token.
static Themes &themes() {
    static Themes all = readThemes();
    return all;
}
static QString active;

void reloadThemes() { themes() = readThemes(); }
QStringList themeProblems() { return themes().problems; }
QStringList themeUpdates() { return themes().updates; }

static const Scheme *schemeNamed(const QString &token) {
    for (const Scheme &s : themes().schemes)
        if (token == s.token) return &s;
    return nullptr;
}

bool isTheme(const QString &token) { return isPaletteTheme(token) || schemeNamed(token); }

QList<BackdropChoice> themeBackdrops(const QString &theme) {
    const Scheme *scheme = schemeNamed(theme);
    return scheme ? scheme->backdrops : QList<BackdropChoice>();
}

QString themePicture(const QString &theme, const QString &token) {
    const Scheme *scheme = schemeNamed(theme);
    return scheme ? scheme->pictures.value(token) : QString();
}

static Theme themeOf(const QPalette &p, const Scheme *scheme) {
    const QColor surface = p.color(QPalette::Base);
    const QColor text = p.color(QPalette::Text);
    const QColor accent = p.color(QPalette::Highlight);
    const QColor window = p.color(QPalette::Window);
    // Mixes tuned on a dark surface read fainter or vanish on paper, so the ones that
    // carry text have a second recipe there.
    const bool dark = surface.lightness() < 128;
    // Gold marks a highlight and a lit pane-opener (mockup D, 2026-10-28); a scheme
    // may light them with its own colour.
    auto given = [scheme](QColor ThemeFile::*colour) { return scheme && (scheme->*colour).isValid(); };
    const QColor lit = given(&ThemeFile::lit) ? scheme->lit : QColor("#d9a400");
    Theme t;
    t.surface = surface;
    t.text = mix(text, surface, 0.08);
    t.heading = given(&ThemeFile::heading) ? scheme->heading : text;
    // Muted text sits on the page and on the sidebar (the status line): the faintest
    // mix that still reads on both, so no palette can make it vanish.
    double fade = 0.45;
    auto reads = [&](double k) { const QColor m = mix(text, surface, k); return contrastRatio(m, surface) >= 4.6 && contrastRatio(m, window) >= 4.6; };
    while (fade > 0 && !reads(fade)) fade -= 0.01;
    t.muted = mix(text, surface, std::max(fade, 0.0));
    t.faint = mix(text, surface, 0.72);
    t.rule = mix(text, surface, 0.85);
    t.bullet = given(&ThemeFile::bullet) ? scheme->bullet : mix(text, surface, 0.6);
    t.link = given(&ThemeFile::link) ? scheme->link : dark ? mix(accent, Qt::white, 0.35) : mix(accent, text, 0.3);
    t.tag = given(&ThemeFile::tag) ? scheme->tag : mix(accent, text, 0.55);
    t.mark = mix(lit, surface, 0.72);
    t.markText = !dark ? mix(lit, text, 0.85) : given(&ThemeFile::lit) ? mix(lit, text, 0.5) : mix(QColor("#ffe08a"), text, 0.3);
    t.code = mix(text, surface, 0.9);
    t.refBg = mix(accent, surface, dark ? 0.82 : 0.88);
    t.highlight = mix(accent, surface, 0.7);
    t.edit = mix(accent, surface, 0.9);  // the block being edited, behind its editor
    t.embed = mix(text, surface, 0.95);  // the card an embedded block or page sits in
    t.accent = accent;
    t.warn = mix(QColor(dark ? "#f0a020" : "#8a4a00"), text, 0.1);  // amber; on paper a darker one
    t.raised = mix(text, surface, 0.86);  // mockup B (2026-10-21): a lifted row, text colours untouched
    // A slim edge bar, a faint warm tint behind the row, and gold text.
    t.goldEdge = lit;
    t.goldBg = mix(lit, surface, 0.86);      // subtler than the blue fill: the bar carries it
    t.goldText = dark ? mix(lit, Qt::white, 0.3) : mix(lit, text, 0.5);
    t.paneA = given(&ThemeFile::link) ? scheme->link : QColor("#75b4ee");
    t.paneB = given(&ThemeFile::second) ? scheme->second : QColor("#91cbb4");
    if (scheme) t.scheme = scheme->token;
    t.newPageInk = scheme && scheme->orbs && surface.lightness() < text.lightness() ? surface : t.text;
    t.glossy = scheme && scheme->orbs;
    t.square = scheme && scheme->square;
    t.hasSheet = scheme && !scheme->sheet.isEmpty();
    return t;
}

Theme themeFromPalette() { return themeOf(qApp->palette(), schemeNamed(active)); }

struct Colours { QColor window, text, base, alternate, button, highlight, highlighted, placeholder, disabled; };

static QPalette paletteOf(const Colours &c) {
    QPalette p;
    p.setColor(QPalette::Window, c.window);
    p.setColor(QPalette::WindowText, c.text);
    p.setColor(QPalette::Base, c.base);
    p.setColor(QPalette::AlternateBase, c.alternate);
    p.setColor(QPalette::Text, c.text);
    p.setColor(QPalette::Button, c.button);
    p.setColor(QPalette::ButtonText, c.text);
    p.setColor(QPalette::Highlight, c.highlight);
    p.setColor(QPalette::HighlightedText, c.highlighted);
    p.setColor(QPalette::PlaceholderText, c.placeholder);
    p.setColor(QPalette::ToolTipBase, c.base);
    p.setColor(QPalette::ToolTipText, c.text);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, c.disabled);
    return p;
}

static QPalette builtIn(bool dark) {
    // Light: near-white surfaces, near-black text, a blue that reads on both.
    return paletteOf(dark ? Colours{"#2b2b2b", "#e6e6e6", "#1e1e1e", "#262626", "#2b2b2b", "#3c8ce6", "#ffffff", "#8a8a8a", "#7a7a7a"}
                          : Colours{"#efefef", "#1d1d1d", "#ffffff", "#f5f5f5", "#e6e6e6", "#2f72c4", "#ffffff", "#7a7a7a", "#9a9a9a"});
}

static QPalette paletteOf(const Scheme &s) {
    return paletteOf({s.window, s.text, s.base, mix(s.base, s.window, 0.5), s.window, s.accent, QColor("#ffffff"),
                      mix(s.text, s.base, 0.5), mix(s.text, s.window, 0.55)});
}

QList<ThemeChoice> themeChoices() {
    QList<ThemeChoice> choices;
    auto add = [&](const QString &token, const QString &title, const QPalette &palette, const Scheme *scheme) {
        const QColor window = palette.color(QPalette::Window);
        // A sheet that paints a gradient behind the sidebar names its top colour back0.
        const QColor top = scheme ? QColor(scheme->ink("back0")) : QColor();
        choices.append({token, title, themeOf(palette, scheme), window, top.isValid() ? top : window, scheme && scheme->own});
    };
    add("dark", "Dark", builtIn(true), nullptr);
    add("light", "Light", builtIn(false), nullptr);
    add("system", "Follow the desktop", builtIn(true), nullptr);
    for (const Scheme &s : themes().schemes) add(s.token, s.title, paletteOf(s), &s);
    return choices;
}

QPalette paletteForTheme(const QString &theme, const QPalette &desktop) {
    if (const Scheme *scheme = schemeNamed(theme)) return paletteOf(*scheme);
    const bool desktopDark = desktop.color(QPalette::Window).lightness() < 128;
    if (theme == "system") return desktop;
    if (theme == "light") return desktopDark ? builtIn(false) : desktop;
    return desktopDark ? desktop : builtIn(true);  // dark, and anything unknown
}

void applyTheme(const QString &theme, const QPalette &desktop, const QString &desktopStyle) {
    const QPalette palette = paletteForTheme(theme, desktop);
    const bool own = palette != desktop;
    const QString style = own ? QStringLiteral("Fusion") : desktopStyle;
    if (qApp->style()->name().compare(style, Qt::CaseInsensitive) != 0)
        if (QStyle *s = QStyleFactory::create(style)) qApp->setStyle(s);
    const Scheme *scheme = schemeNamed(theme);
    active = scheme ? theme : QString();
    qApp->setStyleSheet(scheme && !scheme->sheet.isEmpty() ? sheetOf(*scheme) : QString());
    qApp->setPalette(palette);
}

QStringList themeReadability(const ThemeChoice &choice) {
    const Theme &t = choice.look;
    const struct { const char *what; QColor ink, ground; double floor; } pairs[] = {
        {"text on the page", t.text, t.surface, 7},
        {"text on the sidebar", t.text, choice.window, 7},
        {"heading", t.heading, t.surface, 4.5},
        {"link", t.link, t.surface, 4.5},
        {"tag", t.tag, t.surface, 4.5},
        {"muted", t.muted, t.surface, 4.5},
        {"muted on the sidebar", t.muted, choice.window, 4.5},
        {"warning", t.warn, t.surface, 4.5},
        {"warning on the sidebar", t.warn, choice.window, 4.5},
        {"highlighted text", t.markText, t.mark, 4.5},
        {"lit row", t.goldText, t.goldBg, 4.5},
        {"link on a chip", t.link, t.refBg, 4.5},
        {"selected row", Qt::white, t.accent, 3},
    };
    QStringList low;
    for (const auto &pair : pairs)
        if (const double ratio = contrastRatio(pair.ink, pair.ground); ratio < pair.floor)
            low << QString("%1 %2 on %3 is %4, floor %5").arg(pair.what, pair.ink.name(), pair.ground.name()).arg(ratio, 0, 'f', 2).arg(pair.floor);
    return low;
}

QString copyTheme(const QString &theme, QString *error) {
    ThemeFile file;
    QString name = theme;
    if (const Scheme *scheme = schemeNamed(theme)) {
        file = *scheme;
    } else {  // dark, light and the desktop's own: the built-in palette's four colours
        const bool light = theme == "light";
        const QPalette palette = builtIn(!light);
        file.title = light ? "Light" : "Dark";
        name = light ? "light" : "dark";
        file.window = palette.color(QPalette::Window);
        file.base = palette.color(QPalette::Base);
        file.text = palette.color(QPalette::Text);
        file.accent = palette.color(QPalette::Highlight);
    }
    file.title += " copy";
    QDir folder(userThemesFolder());
    QString token = name.left(48) + "-copy";
    for (int n = 2; folder.exists(token); ++n) token = QString("%1-copy-%2").arg(name.left(48)).arg(n);
    const QDir to(folder.filePath(token));
    auto fail = [&](const QString &what) {
        *error = what;
        QDir(to).removeRecursively();  // only ever the folder made just below
        return QString();
    };
    if (to.exists() || !folder.mkpath(token)) {
        *error = QString("Could not make the folder %1").arg(to.path());
        return {};
    }
    QSaveFile out(to.filePath("theme.ini"));
    const QByteArray text = writeThemeFile(file, true).toUtf8();
    if (!out.open(QIODevice::WriteOnly) || out.write(text) != text.size() || !out.commit()) return fail(QString("Could not write %1").arg(out.fileName()));
    for (const BackdropChoice &backdrop : file.backdrops) {
        const QString picture = backdrop.token + ".png";
        if (!QFile::copy(themePicture(theme, backdrop.token), to.filePath(picture))) return fail(QString("Could not copy %1").arg(picture));
        // The source may be read-only. A copy is meant for editing.
        QFile::setPermissions(to.filePath(picture), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
    }
    return to.path();
}
