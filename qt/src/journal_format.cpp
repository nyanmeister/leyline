#include "journal_format.h"
#include <QFile>
#include <QLocale>
#include <functional>

namespace {
const QLocale english = QLocale::c();

QString ordinal(int day) {
    const int tens = day % 100, ones = day % 10;
    const char *suffix = (tens >= 11 && tens <= 13) ? "th"
                         : ones == 1                ? "st"
                         : ones == 2                ? "nd"
                         : ones == 3                ? "rd"
                                                    : "th";
    return QString::number(day) + suffix;
}

// One pattern element: a run of the same letter (with "do" as its own token),
// quoted or plain literal text.
struct Token {
    QChar letter;   // '\0' for a literal
    int count = 0;
    bool ordinal = false;
    QString literal;
};

std::vector<Token> tokens(const QString &pattern) {
    std::vector<Token> out;
    for (int i = 0; i < pattern.size();) {
        const QChar c = pattern[i];
        if (c == '\'') {
            // 'quoted literal', with '' standing for one quote
            Token t;
            ++i;
            while (i < pattern.size()) {
                if (pattern[i] == '\'') {
                    if (i + 1 < pattern.size() && pattern[i + 1] == '\'') {
                        t.literal += '\'';
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                t.literal += pattern[i++];
            }
            if (t.literal.isEmpty())
                t.literal = "'";
            out.push_back(t);
        } else if (c.isLetter() && c.unicode() < 128) {
            Token t;
            t.letter = c;
            while (i < pattern.size() && pattern[i] == c) {
                ++t.count;
                ++i;
            }
            if (c == 'd' && t.count == 1 && i < pattern.size() && pattern[i] == 'o') {
                t.ordinal = true;
                ++i;
            }
            out.push_back(t);
        } else {
            Token t;
            t.literal = c;
            ++i;
            out.push_back(t);
        }
    }
    return out;
}

QString twoDigits(int value) { return QString("%1").arg(value, 2, 10, QLatin1Char('0')); }

// Match one of `names` (1-based index) at the start of `text`, case-insensitively.
int takeName(const QString &text, int &at, int count, const std::function<QString(int)> &name) {
    for (int i = 1; i <= count; ++i) {
        const QString n = name(i);
        if (text.mid(at, n.size()).compare(n, Qt::CaseInsensitive) == 0) {
            at += n.size();
            return i;
        }
    }
    return 0;
}

int takeDigits(const QString &text, int &at, int min, int max) {
    int end = at;
    while (end < text.size() && end - at < max && text[end].isDigit())
        ++end;
    if (end - at < min)
        return -1;
    const int value = text.mid(at, end - at).toInt();
    at = end;
    return value;
}
}  // namespace

QString JournalFormat::format(const QDate &date, const QString &pattern) {
    QString out;
    for (const Token &t : tokens(pattern)) {
        if (t.letter.isNull()) {
            out += t.literal;
            continue;
        }
        switch (t.letter.toLatin1()) {
        case 'y':
            out += t.count == 2 ? twoDigits(date.year() % 100) : QString::number(date.year());
            break;
        case 'M':
            out += t.count >= 4   ? english.monthName(date.month(), QLocale::LongFormat)
                   : t.count == 3 ? english.monthName(date.month(), QLocale::ShortFormat)
                   : t.count == 2 ? twoDigits(date.month())
                                  : QString::number(date.month());
            break;
        case 'd':
            out += t.ordinal     ? ordinal(date.day())
                   : t.count >= 2 ? twoDigits(date.day())
                                  : QString::number(date.day());
            break;
        case 'E':
            out += english.dayName(date.dayOfWeek(),
                                   t.count >= 4 ? QLocale::LongFormat : QLocale::ShortFormat);
            break;
        default:
            // A letter this formatter does not know stays literal, as the pattern shows it.
            out += QString(t.count, t.letter);
        }
    }
    return out;
}

QDate JournalFormat::parse(const QString &text, const QString &pattern) {
    int year = -1, month = -1, day = -1, at = 0;
    for (const Token &t : tokens(pattern)) {
        if (t.letter.isNull()) {
            if (text.mid(at, t.literal.size()) != t.literal)
                return {};
            at += t.literal.size();
            continue;
        }
        switch (t.letter.toLatin1()) {
        case 'y':
            year = t.count == 2 ? takeDigits(text, at, 2, 2) : takeDigits(text, at, 4, 4);
            if (year < 0)
                return {};
            if (t.count == 2)
                year += 2000;
            break;
        case 'M':
            if (t.count >= 3)
                month = takeName(text, at, 12, [&](int m) {
                    return english.monthName(m, t.count >= 4 ? QLocale::LongFormat : QLocale::ShortFormat);
                });
            else
                month = takeDigits(text, at, t.count, 2);
            if (month <= 0)
                return {};
            break;
        case 'd':
            day = takeDigits(text, at, t.count, 2);
            if (day <= 0)
                return {};
            if (t.ordinal) {
                if (text.mid(at, 2).compare(ordinal(day).right(2), Qt::CaseInsensitive) != 0)
                    return {};
                at += 2;
            }
            break;
        case 'E':
            if (takeName(text, at, 7, [&](int d) {
                    return english.dayName(d, t.count >= 4 ? QLocale::LongFormat : QLocale::ShortFormat);
                }) == 0)
                return {};
            break;
        default:
            if (text.mid(at, t.count) != QString(t.count, t.letter))
                return {};
            at += t.count;
        }
    }
    if (at != text.size() || year < 0 || month < 0 || day < 0)
        return {};
    return QDate(year, month, day);
}

QString JournalFormat::ednString(const QString &edn, const QString &key) {
    int i = 0;
    auto skipSpace = [&] {
        while (i < edn.size() && (edn[i].isSpace() || edn[i] == ',')) ++i;
    };
    while (i < edn.size()) {
        const QChar c = edn[i];
        if (c == ';') {
            while (i < edn.size() && edn[i] != '\n') ++i;
        } else if (c == '"') {
            // a string that is not the value we want: skip it whole
            for (++i; i < edn.size() && edn[i] != '"'; ++i)
                if (edn[i] == '\\') ++i;
            ++i;
        } else if (c == ':' && edn.mid(i, key.size()) == key &&
                   (i + key.size() == edn.size() || edn[i + key.size()].isSpace() ||
                    QString("]})\"").contains(edn[i + key.size()]))) {
            i += key.size();
            skipSpace();
            if (i >= edn.size() || edn[i] != '"')
                return {};
            QString value;
            for (++i; i < edn.size() && edn[i] != '"'; ++i) {
                if (edn[i] == '\\' && i + 1 < edn.size()) {
                    ++i;
                    value += edn[i] == 'n' ? QChar('\n') : edn[i] == 't' ? QChar('\t') : edn[i];
                } else {
                    value += edn[i];
                }
            }
            return value;
        } else {
            ++i;
        }
    }
    return {};
}

JournalFormat JournalFormat::read(const QString &graphRoot) {
    JournalFormat result;
    QFile file(graphRoot + "/logseq/config.edn");
    if (!file.open(QIODevice::ReadOnly))
        return result;
    const QString edn = QString::fromUtf8(file.readAll());
    const QString title = ednString(edn, ":journal/page-title-format");
    const QString name = ednString(edn, ":journal/file-name-format");
    if (!title.isEmpty())
        result.title = title;
    if (!name.isEmpty())
        result.fileName = name;
    return result;
}

QString JournalFormat::titleFor(const QString &stem) const {
    const QDate date = parse(stem, fileName);
    return date.isValid() ? format(date, title) : stem;
}
