// Logseq's journal date formats, read from the graph's logseq/config.edn:
//   :journal/page-title-format   how a journal page is titled  (Logseq default "MMM do, yyyy")
//   :journal/file-name-format    how its file is named         (Logseq default "yyyy_MM_dd")
// Patterns use cljs-time letters (y M d E, plus Logseq's "do" ordinal day) with
// English names, as Logseq renders them; Qt's own letters differ (ddd is a weekday).
#pragma once
#include <QDate>
#include <QString>

struct JournalFormat {
    QString title = "MMM do, yyyy";
    QString fileName = "yyyy_MM_dd";

    // Defaults when the file or a key is missing. Comments (;) are skipped, so the
    // commented-out examples Logseq ships in config.edn do not count.
    static JournalFormat read(const QString &graphRoot);
    // The string value after `key` in EDN text, or an empty string when absent.
    static QString ednString(const QString &edn, const QString &key);
    static QString format(const QDate &date, const QString &pattern);
    // Invalid QDate when the text does not match the pattern exactly.
    static QDate parse(const QString &text, const QString &pattern);

    QString fileStem(const QDate &date) const { return format(date, fileName); }
    // 2026_10_04 -> "Oct 4th, 2026"; a stem that is not a date stays as it is.
    QString titleFor(const QString &fileStem) const;
};
