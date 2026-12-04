// TeX math in a rendered block: each formula is one inline object of the
// row's document, typeset by the bridge (RaTeX, in em) and painted here with
// the KaTeX fonts the bridge embeds, in the colour of the text around it.
#pragma once
#include <QColor>
#include <QFont>
#include <QImage>
#include <QPointF>
#include <QString>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>

class QPainter;

namespace texmath {

// Why `tex` cannot be typeset; empty when it can.
QString problem(const QString &tex, bool display);

// Inserts the formula at the cursor as one character of the document, sized
// to `text`'s font and standing on its baseline. `display` chooses TeX's
// display style; where the formula goes on the page is the caller's business.
// The TeX must typeset (see problem).
void insert(QTextCursor &cursor, const QString &tex, bool display, const QTextCharFormat &text);

// A formula's size in pixels: width, and height above and below the baseline.
// Not valid for what is not a formula, or cannot be typeset.
struct Box {
    qreal width = 0, ascent = 0, descent = 0;
    bool valid = false;
};
// The formula laid out in `document` at `position`, as it is drawn there.
Box boxAt(const QTextDocument &document, int position);
// Whether `format` is a formula's, and if so its TeX and style.
bool formulaOf(const QTextFormat &format, QString *tex, bool *display);

// A formula outside any document (the editor's preview, the clipboard).
// The pixels per em at which math sits level with text in `text`:
qreal emBeside(const QFont &text);
Box extent(const QString &tex, bool display, qreal em);
// Drawn with its baseline starting at `baseline`; `text` is the font for the
// rare glyph KaTeX's fonts lack.
void paint(QPainter &painter, const QPointF &baseline, const QString &tex, bool display, qreal em,
           const QColor &ink, const QFont &text);
// A picture of it for pasting elsewhere; null when it cannot be typeset.
QImage image(const QString &tex, bool display, const QFont &text);

}  // namespace texmath
