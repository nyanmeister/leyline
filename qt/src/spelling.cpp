#include "spelling.h"
#include "engine.h"
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>
#include <QSaveFile>
#include <QLocale>
#include <QStandardPaths>
#include <QTextCharFormat>
#include <QTextStream>
#ifdef Q_OS_WIN
#define NOMINMAX
#include <QSettings>
#include <windows.h>
#endif
#ifdef LEYLINE_HUNSPELL
#include <hunspell.hxx>
#else
class Hunspell {};  // never made without the library; the unique_ptr still needs a complete type
#endif

namespace {
// The dictionary for `language` (en_US), or any dictionary of its language, from the
// user's own folder, the dictionaries/ directory beside the executable (the Windows
// zip ships en_US there), then the places distributions put them. Returns the path
// without its extension.
QString findDictionary(const QString &language) {
    QStringList dirs{QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("hunspell"),
                     QCoreApplication::applicationDirPath() + "/dictionaries",
                     "/usr/share/hunspell", "/usr/share/myspell/dicts", "/usr/local/share/hunspell"};
    for (const QString &dir : dirs)
        if (QFileInfo::exists(dir + "/" + language + ".dic") && QFileInfo::exists(dir + "/" + language + ".aff"))
            return dir + "/" + language;
    const QString prefix = language.section('_', 0, 0) + "_";
    for (const QString &dir : dirs)
        for (const QString &dic : QDir(dir).entryList({prefix + "*.dic"}, QDir::Files, QDir::Name)) {
            const QString stem = dir + "/" + dic.chopped(4);
            if (QFileInfo::exists(stem + ".aff")) return stem;
        }
    return {};
}

// Letter rows for hunspell's KEY line, read from /usr/share/X11/xkb/symbols/us (the
// variants' <AD>, <AC> and <AB> keys, letters only). QWERTY is hunspell's built-in.
struct Keyboard {
    const char *name, *rows;
};
constexpr Keyboard keyboards[] = {
    {"qwerty", "qwertyuiop|asdfghjkl|zxcvbnm"},
    {"norman", "qwdfkjurl|asetgynioh|zxcvbpm"},
    {"colemak", "qwfpgjluy|arstdhneio|zxcvbkm"},
    {"dvorak", "pyfgcrl|aoeuidhtns|qjkxbmwvz"},
    {"workman", "qdrwbjfup|ashtgyneoi|zxmcvkl"},
};
const char *keyRows(const QString &layout) {
    for (const Keyboard &k : keyboards)
        if (layout == QLatin1String(k.name)) return k.rows;
    return nullptr;
}

QString keyboardSetting = QStringLiteral("auto");
Spelling *live = nullptr;  // the instance, once made

// A path as hunspell opens it. On MSVC builds hunspell's myopen() reads UTF-8 only
// behind the \\?\ prefix (it converts to wide and uses _wfullpath); a bare path goes
// through the ANSI code page and a non-ASCII user name or folder fails to open.
QByteArray hunspellPath(const QString &path) {
#ifdef Q_OS_WIN
    return ("\\\\?\\" + QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())).toUtf8();
#else
    return path.toLocal8Bit();
#endif
}

#ifdef Q_OS_WIN
// The active Windows keyboard layout, named: the thread's input locale (KLID) looked up
// under HKLM's Keyboard Layouts key, whose "Layout Text" is e.g. "United States-Dvorak",
// "Colemak" or, for an MSKLC layout such as Norman, the name its author gave it.
QString windowsLayoutText() {
    wchar_t klid[KL_NAMELENGTH] = {};
    if (!GetKeyboardLayoutNameW(klid)) return {};
    QSettings layouts(QStringLiteral("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts\\") +
                          QString::fromWCharArray(klid),
                      QSettings::NativeFormat);
    return layouts.value(QStringLiteral("Layout Text")).toString();
}
#endif

bool wordChar(QChar c) { return c.isLetter() || c == QLatin1Char('\'') || c == QChar(0x2019); }
}  // namespace

Spelling &Spelling::instance() {
    static Spelling spelling;
    return spelling;
}

Spelling::Spelling() {
    QString language = QLocale::system().name();  // en_US
    if (language.isEmpty() || language == "C") language = "en_US";
    language_ = language;
#ifdef LEYLINE_HUNSPELL
    stem_ = findDictionary(language);
    if (stem_.isEmpty() && language != "en_US") stem_ = findDictionary("en_US");
    if (!stem_.isEmpty()) language_ = QFileInfo(stem_).fileName();
#endif
    live = this;
    load();
    QFile list(personalListPath(language_));
    if (list.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&list);
        for (QString line = in.readLine(); !line.isNull(); line = in.readLine())
            if (!line.trimmed().isEmpty()) personal_.insert(line.trimmed());
    }
}

void Spelling::load() {
    keyboard_ = resolveKeyboard(keyboardSetting, QGuiApplication::platformName());
    cache_.clear();
#ifdef LEYLINE_HUNSPELL
    if (stem_.isEmpty()) return;
    const QString affix = keyboardAffix(stem_ + ".aff", language_, keyboard_);
    hunspell_ = std::make_unique<Hunspell>(hunspellPath(affix).constData(), hunspellPath(stem_ + ".dic").constData());
    latin1_ = QString::fromLatin1(hunspell_->get_dic_encoding()).compare("UTF-8", Qt::CaseInsensitive) != 0;
#endif
}

void Spelling::setKeyboard(const QString &setting) {
    if (setting == keyboardSetting) return;  // a second window, or settings saved unchanged
    keyboardSetting = setting;
    if (live) live->load();
}

QString Spelling::resolveKeyboard(const QString &setting, const QString &platform) {
    QString layout = setting;
    if (setting == "auto") {
        layout.clear();
        if (platform == "xcb") {
            QProcess query;
            query.start("setxkbmap", {"-query"});
            if (query.waitForFinished(500) && query.exitStatus() == QProcess::NormalExit && query.exitCode() == 0) {
                for (const QString &line : QString::fromLocal8Bit(query.readAllStandardOutput()).split('\n'))
                    if (line.startsWith("variant:")) layout = line.mid(8).trimmed().section(',', 0, 0);
            } else {
                query.kill();
                query.waitForFinished(100);
            }
        }
#ifdef Q_OS_WIN
        if (platform == "windows") {
            // The layout's display name carries the family; "Dvorak for left hand" and
            // friends are different boards and stay QWERTY.
            const QString text = windowsLayoutText().toLower();
            for (const Keyboard &k : keyboards)
                if (text.contains(QLatin1String(k.name)) && !text.contains("hand")) layout = QLatin1String(k.name);
        }
#endif
    }
    return keyRows(layout) ? layout : QStringLiteral("qwerty");
}

QString Spelling::keyboardAffix(const QString &systemAffix, const QString &language, const QString &layout) {
    const char *rows = keyRows(layout);
    if (!rows || layout == "qwerty") return systemAffix;
    QFile system(systemAffix);
    if (!system.open(QIODevice::ReadOnly)) return systemAffix;
    // Bytes, not text: affix files are often ISO 8859-1, and only the KEY line changes.
    QList<QByteArray> lines = system.readAll().split('\n');
    const QByteArray key = QByteArray("KEY ") + rows;
    bool replaced = false;
    for (QByteArray &line : lines)
        if (line.startsWith("KEY") && (line.size() == 3 || line[3] == ' ' || line[3] == '\t' || line[3] == '\r')) {
            line = key;
            replaced = true;
        }
    if (!replaced) {
        if (!lines.isEmpty() && lines.last().isEmpty()) lines.last() = key;
        else lines.append(key);
        lines.append(QByteArray());
    }
    const QByteArray content = lines.join('\n');
    const QString path = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                             .filePath("leyline/hunspell/" + language + "-" + layout + ".aff");
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == content) return path;
    current.close();
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(content) != content.size() || !out.commit()) return systemAffix;
    return path;
}

Spelling::~Spelling() = default;

QString Spelling::personalListPath(const QString &language) {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
        .filePath("leyline/spelling-" + language + ".txt");
}

bool Spelling::knows(const QString &word) {
    if (!hunspell_ || word.isEmpty() || personal_.contains(word)) return true;
    if (const auto it = cache_.constFind(word); it != cache_.constEnd()) return it.value();
    bool known = true;
#ifdef LEYLINE_HUNSPELL
    const QByteArray bytes = latin1_ ? word.toLatin1() : word.toUtf8();
    known = hunspell_->spell(std::string(bytes.constData(), size_t(bytes.size())));
#endif
    cache_.insert(word, known);
    return known;
}

QStringList Spelling::suggest(const QString &word) {
    QStringList out;
#ifdef LEYLINE_HUNSPELL
    if (!hunspell_) return out;
    const QByteArray bytes = latin1_ ? word.toLatin1() : word.toUtf8();
    for (const std::string &s : hunspell_->suggest(std::string(bytes.constData(), size_t(bytes.size()))))
        out << (latin1_ ? QString::fromLatin1(s.data(), int(s.size())) : QString::fromUtf8(s.data(), int(s.size())));
#else
    Q_UNUSED(word);
#endif
    return out;
}

void Spelling::learn(const QString &word) {
    if (word.isEmpty() || personal_.contains(word)) return;
    personal_.insert(word);
    cache_.remove(word);
    const QString path = personalListPath(language_);
    QDir().mkpath(QFileInfo(path).path());
    QFile list(path);
    if (list.open(QIODevice::Append | QIODevice::Text)) list.write((word + "\n").toUtf8());
}

QList<std::pair<int, int>> Spelling::words(const QString &text) {
    QList<std::pair<int, int>> out;
    const int n = text.size();
    // A property line (key:: value) is Logseq's, not prose.
    int firstNonSpace = 0;
    while (firstNonSpace < n && text[firstNonSpace].isSpace()) ++firstNonSpace;
    int keyEnd = firstNonSpace;
    while (keyEnd < n && (text[keyEnd].isLetterOrNumber() || text[keyEnd] == '-' || text[keyEnd] == '_')) ++keyEnd;
    if (keyEnd > firstNonSpace && text.mid(keyEnd, 2) == "::") return out;
    // TeX is not prose either: the formulas the engine reads in this line, and
    // any \command, which also covers the middle lines of a formula that runs
    // over several (their letters are still looked at: a line alone does not
    // say it is inside one).
    QList<std::pair<int, int>> formulas;
    for (const auto &s : Engine::markup(text).spans)
        if (s.kind == leyline::SpanKind::Math || s.kind == leyline::SpanKind::MathBlock) formulas.push_back({int(s.start), int(s.end)});
    int i = 0;
    while (i < n) {
        const QChar c = text[i];
        if (const auto formula = std::find_if(formulas.begin(), formulas.end(), [i](const auto &f) { return f.first == i; });
            formula != formulas.end()) {
            i = formula->second;
            continue;
        }
        if (c == '\\') {
            ++i;
            while (i < n && text[i].isLetter()) ++i;
            continue;
        }
        if (text.mid(i, 2) == "[[" || text.mid(i, 2) == "((") {  // a reference, to its close
            const QString close = c == '[' ? "]]" : "))";
            const int end = text.indexOf(close, i + 2);
            i = end < 0 ? n : end + 2;
            continue;
        }
        if (c == '`') {  // code, to the closing tick
            const int end = text.indexOf('`', i + 1);
            i = end < 0 ? n : end + 1;
            continue;
        }
        if (c == '#' || c == '@') {  // a tag or a handle: to the next space
            while (i < n && !text[i].isSpace()) ++i;
            continue;
        }
        if (wordChar(c)) {
            int start = i, digits = i > 0 && text[i - 1].isDigit() ? 1 : 0, letters = 0;  // "3rd": not a word
            while (i < n && (wordChar(text[i]) || text[i].isDigit())) {
                if (text[i].isDigit()) ++digits;
                if (text[i].isLetter()) ++letters;
                ++i;
            }
            // A link's scheme: skip the whole URL.
            if (text.mid(i, 3) == "://") {
                while (i < n && !text[i].isSpace()) ++i;
                continue;
            }
            int length = i - start;
            while (length > 0 && !text[start + length - 1].isLetter()) --length;  // no trailing apostrophe
            if (digits == 0 && letters > 1) out.push_back({start, length});
            continue;
        }
        ++i;
    }
    return out;
}

QString Spelling::wordAt(const QString &text, int pos, int *start, int *length) {
    for (const auto &[s, l] : words(text))
        if (pos >= s && pos <= s + l) {
            if (start) *start = s;
            if (length) *length = l;
            return text.mid(s, l);
        }
    return {};
}

SpellHighlighter::SpellHighlighter(QTextDocument *document) : QSyntaxHighlighter(document) {}

void SpellHighlighter::highlightBlock(const QString &text) {
    Spelling &spelling = Spelling::instance();
    if (!spelling.available()) return;
    QTextCharFormat wrong;
    wrong.setUnderlineStyle(QTextCharFormat::SpellCheckUnderline);
    wrong.setUnderlineColor(QColor("#e05a5a"));
    for (const auto &[start, length] : Spelling::words(text))
        if (!spelling.knows(text.mid(start, length))) setFormat(start, length, wrong);
}
