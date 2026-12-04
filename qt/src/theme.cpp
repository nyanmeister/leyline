#include "theme.h"
#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>

static QColor mix(const QColor &a, const QColor &b, double t) {
    return QColor::fromRgbF(a.redF() * (1 - t) + b.redF() * t, a.greenF() * (1 - t) + b.greenF() * t,
                            a.blueF() * (1 - t) + b.blueF() * t);
}

Theme themeFromPalette() {
    QPalette p = qApp->palette();
    QColor surface = p.color(QPalette::Base);
    QColor text = p.color(QPalette::Text);
    QColor accent = p.color(QPalette::Highlight);
    Theme t;
    t.surface = surface;
    t.text = mix(text, surface, 0.08);
    t.heading = text;
    t.muted = mix(text, surface, 0.45);
    t.faint = mix(text, surface, 0.72);
    t.rule = mix(text, surface, 0.85);
    t.bullet = mix(text, surface, 0.6);
    t.link = mix(accent, Qt::white, 0.35);
    t.tag = mix(accent, text, 0.55);
    t.mark = mix(QColor("#d9a400"), surface, 0.72);
    t.markText = mix(QColor("#ffe08a"), text, 0.3);
    t.code = mix(text, surface, 0.9);
    t.refBg = mix(accent, surface, 0.82);
    t.highlight = mix(accent, surface, 0.7);
    t.edit = mix(accent, surface, 0.9);  // the block being edited, behind its editor
    t.embed = mix(text, surface, 0.95);  // the card an embedded block or page sits in
    t.accent = accent;
    t.warn = mix(QColor("#f0a020"), text, 0.1);  // amber, readable on dark and light surfaces
    t.raised = mix(text, surface, 0.86);  // mockup B (2026-10-21): a lifted row, text colours untouched
    // Gold for a lit pane-opener (mockup D, 2026-10-28): a slim edge bar, a faint warm tint
    // behind the row, and gold text. Parallel to refBg/link, so light themes track it too.
    const QColor gold("#d9a400");
    t.goldEdge = gold;
    t.goldBg = mix(gold, surface, 0.86);      // subtler than the blue fill: the bar carries it
    t.goldText = mix(gold, Qt::white, 0.3);
    return t;
}

static QPalette builtIn(bool dark) {
    struct Colours { const char *window, *text, *base, *alternate, *button, *highlight, *highlighted, *placeholder, *disabled; };
    // Light: near-white surfaces, near-black text, a blue that reads on both.
    const Colours c = dark ? Colours{"#2b2b2b", "#e6e6e6", "#1e1e1e", "#262626", "#2b2b2b", "#3c8ce6", "#ffffff", "#8a8a8a", "#7a7a7a"}
                           : Colours{"#efefef", "#1d1d1d", "#ffffff", "#f5f5f5", "#e6e6e6", "#2f72c4", "#ffffff", "#7a7a7a", "#9a9a9a"};
    QPalette p;
    p.setColor(QPalette::Window, QColor(c.window));
    p.setColor(QPalette::WindowText, QColor(c.text));
    p.setColor(QPalette::Base, QColor(c.base));
    p.setColor(QPalette::AlternateBase, QColor(c.alternate));
    p.setColor(QPalette::Text, QColor(c.text));
    p.setColor(QPalette::Button, QColor(c.button));
    p.setColor(QPalette::ButtonText, QColor(c.text));
    p.setColor(QPalette::Highlight, QColor(c.highlight));
    p.setColor(QPalette::HighlightedText, QColor(c.highlighted));
    p.setColor(QPalette::PlaceholderText, QColor(c.placeholder));
    p.setColor(QPalette::ToolTipBase, QColor(c.base));
    p.setColor(QPalette::ToolTipText, QColor(c.text));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, QColor(c.disabled));
    return p;
}

QPalette paletteForTheme(const QString &theme, const QPalette &desktop) {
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
    qApp->setPalette(palette);
}
