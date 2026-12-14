#include "theme_file.h"
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

QList<ThemeColourKey> themeColourKeys() {
    return {{"window", &ThemeFile::window, true, "the sidebar, dialogs and buttons"},
            {"base", &ThemeFile::base, true, "the page"},
            {"text", &ThemeFile::text, true, "text, on the page and the sidebar"},
            {"accent", &ThemeFile::accent, true, "the selected row and selected text; white text sits on it"},
            {"heading", &ThemeFile::heading, false, "headings"},
            {"link", &ThemeFile::link, false, "links"},
            {"tag", &ThemeFile::tag, false, "tags"},
            {"bullet", &ThemeFile::bullet, false, "bullets"},
            {"lit", &ThemeFile::lit, false, "highlighted text, and the lit row of the sidebar"},
            {"second", &ThemeFile::second, false, "the mark on the right-hand pane's tab"}};
}

QString ThemeFile::ink(const QString &name) const {
    for (const auto &[key, value] : inks)
        if (key == name) return value;
    return {};
}

bool ThemeFile::operator==(const ThemeFile &other) const {
    for (const ThemeColourKey &key : themeColourKeys())
        if (this->*key.field != other.*key.field) return false;
    return title == other.title && sheet == other.sheet && inks == other.inks && orbs == other.orbs && square == other.square &&
           backdrops == other.backdrops;
}

bool isThemeToken(const QString &name) {
    static const QRegularExpression token("^[a-z0-9][a-z0-9_-]{0,63}$");
    return token.match(name).hasMatch();
}

namespace {
// A colour is #rrggbb (or #rgb). Names and alpha are left out so that a file says
// exactly what is painted.
bool readColour(const QString &value, QColor *colour) {
    static const QRegularExpression hex("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$");
    if (!hex.match(value).hasMatch()) return false;
    *colour = QColor(value);
    return true;
}

bool readSwitch(const QString &value, bool *on) {
    const QString v = value.toLower();
    if (v != "yes" && v != "no" && v != "true" && v != "false") return false;
    *on = v == "yes" || v == "true";
    return true;
}

// An ink's value is pasted into a style sheet, so it may only be what a colour is
// written with: #hex, a name, rgba(r, g, b, a). Without braces, semicolons, colons or
// quotes it cannot close the rule it sits in and start one of its own, which is what
// keeps a theme from someone else to colours.
bool isInkValue(const QString &value) {
    static const QRegularExpression safe("^[#A-Za-z0-9(),.% -]{1,64}$");
    return safe.match(value).hasMatch();
}

bool isInkName(const QString &name) {
    static const QRegularExpression word("^[A-Za-z][A-Za-z0-9]{0,31}$");
    return word.match(name).hasMatch();
}
}  // namespace

ThemeFile parseThemeFile(const QString &text, QStringList *problems) {
    ThemeFile theme;
    QString section;      // empty above the first [section]
    bool skipping = false;  // inside a section that is not one of ours, already reported
    QSet<QString> seen;
    const QStringList lines = text.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i);
        if (i == 0 && line.startsWith(QChar(0xfeff))) line.remove(0, 1);  // a byte order mark
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(';') || line.startsWith('#')) continue;
        auto problem = [&](const QString &what) { problems->append(QString("line %1: %2").arg(i + 1).arg(what)); };
        if (line.startsWith('[')) {
            section = line.endsWith(']') ? line.mid(1, line.size() - 2).trimmed() : QString();
            if (section == "colors") section = "colours";
            skipping = section != "colours" && section != "chrome" && section != "inks" && section != "art";
            if (skipping) problem(QString("%1 is not a section; the sections are [colours], [chrome], [inks] and [art]").arg(line.left(40)));
            continue;
        }
        if (skipping) continue;
        const int equals = line.indexOf('=');
        const QString key = line.left(qMax(equals, 0)).trimmed(), value = line.mid(equals + 1).trimmed();
        if (equals < 0 || key.isEmpty() || value.isEmpty()) {
            problem(QString("\"%1\" is not written as key = value").arg(line.left(40)));
            continue;
        }
        if (seen.contains(section + '/' + key)) {
            problem(QString("%1 is set twice").arg(key));
            continue;
        }
        seen.insert(section + '/' + key);
        if (section.isEmpty()) {
            if (key == "name") theme.title = value;
            else problem(QString("%1 is not a key here; above the sections there is only name").arg(key));
        } else if (section == "colours") {
            bool known = false;
            for (const ThemeColourKey &colour : themeColourKeys()) {
                if (key != QLatin1String(colour.name)) continue;
                known = true;
                if (!readColour(value, &(theme.*colour.field))) problem(QString("%1 = %2 is not a colour; write it as #rrggbb").arg(key, value.left(40)));
            }
            if (!known) problem(QString("%1 is not a colour of a theme").arg(key));
        } else if (section == "chrome") {
            if (key == "sheet") {
                if (isThemeToken(value)) theme.sheet = value;
                else problem(QString("sheet = %1 is not the name of a sheet").arg(value.left(40)));
            } else if (key == "orbs" || key == "square") {
                if (!readSwitch(value, key == "orbs" ? &theme.orbs : &theme.square)) problem(QString("%1 is yes or no").arg(key));
            } else {
                problem(QString("%1 is not a key of [chrome]; they are sheet, orbs and square").arg(key));
            }
        } else if (section == "inks") {
            if (!isInkName(key)) problem(QString("%1 is not an ink's name").arg(key.left(40)));
            else if (!isInkValue(value)) problem(QString("%1 = %2 is not a colour; write #rrggbb or rgba(r, g, b, a)").arg(key, value.left(40)));
            else theme.inks.append({key, value});
        } else {  // art
            if (key == "none") problem("none means no picture; give this one another name");
            else if (!isThemeToken(key)) problem(QString("%1 cannot name a picture; use lower-case letters, digits and hyphens").arg(key.left(40)));
            else theme.backdrops.append({key, value});
        }
    }
    for (const ThemeColourKey &colour : themeColourKeys())
        if (colour.needed && !seen.contains(QString("colours/") + colour.name))
            problems->append(QString("[colours] has no %1 (%2)").arg(colour.name, colour.colours));
    return theme;
}

QString writeThemeFile(const ThemeFile &theme, bool notes) {
    QString out;
    QTextStream s(&out);
    const QList<ThemeColourKey> keys = themeColourKeys();
    if (notes) {
        s << "; A Leyline theme. Change it, then press Reload themes on the Theme tab of Options.\n"
             "; A line that starts with ; is a note. Colours are written #rrggbb.\n;\n"
             "; [colours]  A colour that is left out is mixed from the first four.\n";
        for (const ThemeColourKey &key : keys) s << ";   " << QString(key.name).leftJustified(8) << key.colours << "\n";
        s << "; [chrome]   sheet is the look of buttons, tabs and scroll bars: gloss, soft or bevel.\n"
             ";            A sheet takes its colours from [inks], and needs every one of them.\n"
             ";            orbs = yes paints bullets as glass orbs. square = yes gives chips corners.\n"
             "; [art]      Pictures for behind the sidebar. \"forest = Forest\" offers forest.png from\n"
             ";            this folder as Forest. 500 pixels wide suits it, fading out at the bottom.\n\n";
    }
    if (!theme.title.isEmpty()) s << "name = " << theme.title << "\n\n";
    s << "[colours]\n";
    for (const ThemeColourKey &key : keys)
        if ((theme.*key.field).isValid()) s << QString(key.name).leftJustified(7) << " = " << (theme.*key.field).name() << "\n";
    if (!theme.sheet.isEmpty() || theme.orbs || theme.square) {
        s << "\n[chrome]\n";
        if (!theme.sheet.isEmpty()) s << "sheet  = " << theme.sheet << "\n";
        if (theme.orbs) s << "orbs   = yes\n";
        if (theme.square) s << "square = yes\n";
    }
    if (!theme.inks.isEmpty()) {
        s << "\n[inks]\n";
        for (const auto &[name, value] : theme.inks) s << name.leftJustified(9) << " = " << value << "\n";
    }
    if (!theme.backdrops.isEmpty()) {
        s << "\n[art]\n";
        for (const BackdropChoice &backdrop : theme.backdrops) s << backdrop.token << " = " << backdrop.title << "\n";
    }
    return out;
}
