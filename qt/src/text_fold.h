// Diacritic- and case-folding for matching (asked 2026-10-21: "cafe" must
// find café, "brulee" brûlée). The result has the same length as the input,
// character for character, so match offsets in the folded text index the
// original: each character is decomposed (NFD) and only its base kept. The
// FTS index folds the same way on its own (unicode61 remove_diacritics).
#pragma once
#include <QChar>
#include <QString>

// Advanced option "Ignore accents" (asked 2026-10-22): off, folding only lowercases.
inline bool &foldAccentsSwitch() { static bool on = true; return on; }
inline void setFoldAccents(bool on) { foldAccentsSwitch() = on; }
inline QString foldText(const QString &text) {
    if (!foldAccentsSwitch()) return text.toLower();
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c.isHighSurrogate() || c.isLowSurrogate() || c.unicode() < 0x80) {
            out += c.toLower();
            continue;
        }
        const QString base = QString(c).normalized(QString::NormalizationForm_D);
        out += base.isEmpty() ? c.toLower() : base.at(0).toLower();
    }
    return out;
}
