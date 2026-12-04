#include "tex_math.h"
#include "engine.h"
#include <QAbstractTextDocumentLayout>
#include <QCache>
#include <QCoreApplication>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QRawFont>
#include <QTextBlock>
#include <QTextObjectInterface>
#include <algorithm>
#include <cmath>
#include <memory>

namespace {

constexpr int objectType = QTextFormat::UserObject + 1;
constexpr int texProperty = QTextFormat::UserProperty + 20;
constexpr int displayProperty = QTextFormat::UserProperty + 21;
constexpr int emProperty = QTextFormat::UserProperty + 22;

using Layout = std::shared_ptr<const leyline::MathLayout>;

// Typesetting takes tens of microseconds, but a row's document asks for its
// formula at every layout and every paint.
Layout layoutOf(const QString &tex, bool display) {
    static QCache<QString, Layout> cache(20000);  // cost: drawing items, about 100 bytes each
    const QString key = (display ? u'D' : u'T') + tex;
    if (const Layout *hit = cache.object(key)) return *hit;
    const QByteArray utf8 = tex.toUtf8();
    auto made = std::make_shared<const leyline::MathLayout>(
        leyline::math_layout(rust::Str(utf8.constData(), size_t(utf8.size())), display));
    cache.insert(key, new Layout(made), int(made->items.size()) + 1);
    return made;
}

// A KaTeX font at a pixel size; invalid for a name the bridge has no file for.
// Raw fonts, not application fonts: these must not turn up in the font chooser.
// Sizes are few until a formula is shrunk to its column, when every width of
// the window is another size: hence a bounded cache.
QRawFont katexFont(const QString &name, qreal pixelSize) {
    static QHash<QString, QByteArray> files;
    static QCache<QString, QRawFont> sized(96);
    const QString key = name + u'@' + QString::number(std::lround(pixelSize * 16));
    if (const QRawFont *hit = sized.object(key)) return *hit;
    if (!files.contains(name)) {
        const QByteArray utf8 = name.toUtf8();
        const auto bytes = leyline::math_font(rust::Str(utf8.constData(), size_t(utf8.size())));
        // The bridge's bytes live as long as the program does.
        files.insert(name, QByteArray::fromRawData(reinterpret_cast<const char *>(bytes.data()), qsizetype(bytes.size())));
    }
    const QByteArray &file = files[name];
    const QRawFont font = file.isEmpty() ? QRawFont() : QRawFont(file, pixelSize);
    sized.insert(key, new QRawFont(font));
    return font;
}

// A formula wider than its document is drawn smaller rather than cut off at
// the column's edge.
qreal emIn(const QTextDocument *document, const leyline::MathLayout &m, const QTextFormat &format) {
    const qreal em = format.doubleProperty(emProperty);
    const qreal room = document ? document->textWidth() : -1;
    return room > 0 && m.width * em > room ? room / m.width : em;
}

// The layout's items, its top-left corner at `origin`. `ink` is the colour of
// what names none; `text` draws the glyphs KaTeX's fonts lack.
void draw(QPainter *p, const QPointF &origin, const leyline::MathLayout &m, qreal em, const QColor &ink, const QFont &text) {
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    for (const auto &item : m.items) {
        const QColor colour = item.color ? QColor::fromRgba(item.color) : ink;
        const QPointF at = origin + QPointF(item.x, item.y) * em;
        switch (item.kind) {
        case leyline::MathItemKind::Glyph: {
            const char32_t code = item.code;
            const QString character = QString::fromUcs4(&code, 1);
            const qreal size = em * item.scale;
            const QRawFont font = katexFont(qs(item.font), size);
            const QList<quint32> glyphs = font.isValid() ? font.glyphIndexesForString(character) : QList<quint32>();
            p->setPen(colour);
            if (glyphs.size() == 1 && glyphs[0] != 0) {
                QGlyphRun run;
                run.setRawFont(font);
                run.setGlyphIndexes(glyphs);
                run.setPositions({QPointF()});
                p->drawGlyphRun(at, run);
            } else {
                // Not a KaTeX glyph (CJK or an emoji inside \text): the text's own font.
                QFont fallback = text;
                fallback.setPixelSize(std::max(1, int(std::lround(size))));
                p->setFont(fallback);
                p->drawText(at, character);
            }
            break;
        }
        case leyline::MathItemKind::Rule: {
            qreal top = at.y(), height = item.height * em;
            if (height < 3) {
                // A fraction bar or an overline: whole pixels, so it is as
                // sharp and as heavy wherever on the page it falls.
                const qreal middle = top + height / 2;
                height = std::max(1.0, std::round(height));
                top = std::round(middle - height / 2);
            }
            const QRectF box(at.x(), top, item.width * em, height);
            if (item.dashed) {
                QPen pen(colour, height, Qt::DashLine, Qt::FlatCap);
                p->setPen(pen);
                p->drawLine(QPointF(box.left(), box.center().y()), QPointF(box.right(), box.center().y()));
            } else {
                p->fillRect(box, colour);
            }
            break;
        }
        case leyline::MathItemKind::Path: {
            // One path per outline: KaTeX builds a stretched arrow from parts
            // wound in opposite directions, which cancel when filled together.
            std::vector<QPainterPath> outlines;
            for (const auto &s : item.steps) {
                const QPointF to = at + QPointF(s.x, s.y) * em;
                if (s.op == 'M' || outlines.empty()) outlines.emplace_back();
                QPainterPath &path = outlines.back();
                switch (s.op) {
                case 'M': path.moveTo(to); break;
                case 'L': path.lineTo(to); break;
                case 'Q': path.quadTo(at + QPointF(s.x1, s.y1) * em, to); break;
                case 'C': path.cubicTo(at + QPointF(s.x1, s.y1) * em, at + QPointF(s.x2, s.y2) * em, to); break;
                case 'Z': path.closeSubpath(); break;
                }
            }
            for (QPainterPath &path : outlines) {
                path.setFillRule(Qt::WindingFill);
                if (item.filled) p->fillPath(path, colour);
                else p->strokePath(path, QPen(colour, std::max(1.0, 0.05 * em)));
            }
            break;
        }
        }
    }
    p->restore();
}

class Handler final : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)
public:
    using QObject::QObject;

    // Qt hangs an inline object below the baseline by the descent of the font
    // in the object's own format (QTextDocumentLayout::resizeInlineObject for
    // AlignBaseline) and gives it the rest of this height above. insert()
    // chose that font to reach at least as deep as the formula.
    QSizeF intrinsicSize(QTextDocument *document, int, const QTextFormat &format) override {
        const Layout m = layoutOf(format.stringProperty(texProperty), format.boolProperty(displayProperty));
        const qreal em = emIn(document, *m, format);
        return QSizeF(std::ceil(m->width * em),
                      std::ceil(m->height * em) + QFontMetrics(format.toCharFormat().font()).descent());
    }

    void drawObject(QPainter *p, const QRectF &rect, QTextDocument *document, int, const QTextFormat &format) override {
        const Layout m = layoutOf(format.stringProperty(texProperty), format.boolProperty(displayProperty));
        const QTextCharFormat text = format.toCharFormat();
        const qreal em = emIn(document, *m, format);
        const qreal baseline = rect.bottom() - QFontMetrics(text.font()).descent();
        draw(p, QPointF(rect.left(), baseline - m->height * em), *m, em, text.foreground().color(), text.font());
    }
};

Handler *handler() {
    static Handler *shared = new Handler(QCoreApplication::instance());
    return shared;
}

}  // namespace

namespace texmath {

QString problem(const QString &tex, bool display) {
    return qs(layoutOf(tex, display)->error);
}

// KaTeX's letters are Computer Modern, whose x-height is small for its size;
// set at the text's own size the math looks a size too small in most text
// fonts (KaTeX's stylesheet uses a flat 1.21). Matching x-heights instead
// follows whichever reading font is configured. KaTeX's x-height is 0.43056 em.
qreal emBeside(const QFont &text) {
    const qreal size = QFontInfo(text).pixelSize();
    const qreal matched = QFontMetricsF(text).xHeight() / 0.43056;
    return std::clamp(matched, size, size * 1.25);
}

void insert(QTextCursor &cursor, const QString &tex, bool display, const QTextCharFormat &text) {
    const Layout m = layoutOf(tex, display);
    cursor.document()->documentLayout()->registerHandler(objectType, handler());
    const qreal em = emBeside(text.font());
    // The format's font is how Qt learns where the baseline is (see
    // Handler::intrinsicSize): the text's own font while its descent covers
    // the formula's depth, and a larger cut of it for a deeper formula. The
    // font draws nothing.
    QFont reach = text.font();
    const int depth = int(std::ceil(m->depth * em));
    for (int size = QFontInfo(reach).pixelSize(), tries = 0; QFontMetrics(reach).descent() < depth && tries < 64; ++tries) {
        const int descent = std::max(1, QFontMetrics(reach).descent());
        size = std::max(size + 1, int(std::ceil(qreal(size) * depth / descent)));
        reach.setPixelSize(size);
    }
    QTextCharFormat format = text;
    format.setFont(reach);
    format.setVerticalAlignment(QTextCharFormat::AlignBaseline);
    format.setObjectType(objectType);
    format.setProperty(texProperty, tex);
    format.setProperty(displayProperty, display);
    format.setProperty(emProperty, em);
    cursor.insertText(QString(QChar::ObjectReplacementCharacter), format);
}

Box boxAt(const QTextDocument &document, int position) {
    QTextCharFormat format;
    const QTextBlock block = document.findBlock(position);
    for (auto it = block.begin(); !it.atEnd(); ++it)
        if (const QTextFragment piece = it.fragment(); piece.contains(position)) format = piece.charFormat();
    if (format.objectType() != objectType) return {};
    const Layout m = layoutOf(format.stringProperty(texProperty), format.boolProperty(displayProperty));
    const qreal em = emIn(&document, *m, format);
    return {m->width * em, m->height * em, m->depth * em, true};
}

bool formulaOf(const QTextFormat &format, QString *tex, bool *display) {
    if (format.objectType() != objectType) return false;
    *tex = format.stringProperty(texProperty);
    *display = format.boolProperty(displayProperty);
    return true;
}

Box extent(const QString &tex, bool display, qreal em) {
    const Layout m = layoutOf(tex, display);
    return {m->width * em, m->height * em, m->depth * em, m->error.empty()};
}

void paint(QPainter &painter, const QPointF &baseline, const QString &tex, bool display, qreal em,
           const QColor &ink, const QFont &text) {
    const Layout m = layoutOf(tex, display);
    draw(&painter, baseline - QPointF(0, m->height * em), *m, em, ink, text);
}

QImage image(const QString &tex, bool display, const QFont &text) {
    // Dark on white whatever the theme: where it will be pasted is unknown,
    // and that is the pair every destination shows legibly. Three device
    // pixels to one, so it survives being enlarged.
    const qreal em = emBeside(text) * 1.5, margin = em * 0.4, scale = 3;
    const Box box = extent(tex, display, em);
    if (!box.valid) return {};
    QImage out(QSizeF((box.width + 2 * margin) * scale, (box.ascent + box.descent + 2 * margin) * scale).toSize(),
               QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.scale(scale, scale);
    paint(painter, QPointF(margin, margin + box.ascent), tex, display, em, Qt::black, text);
    return out;
}

}  // namespace texmath

#include "tex_math.moc"
