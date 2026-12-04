// leyline-advanced-lab: behaviour round 2 (2026-10-29). The fork: where a page's
// "advanced" surface lives — recovery snapshots + pre-block/page-metadata editing.
// A = a gear by the title opens a modal dialog; B = an "Advanced" disclosure folds
// a panel inline under the title. The advanced *content* is one shared widget, built
// twice; only the container differs, so the pick is purely dialog-vs-inline feel.
// Links no engine (real theme/font only), so a change rebuilds in seconds.
#include "theme.h"
#include <QApplication>
#include <QDialog>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QStyleFactory>
#include <QVBoxLayout>
#include <QWidget>
#include <cstdio>
#include <cstring>

#define LAB_VERSION "0.3.0"

static void forceDark() {
    QPalette p = qApp->palette();
    if (p.color(QPalette::Window).lightness() < 128) return;
    QPalette d;
    d.setColor(QPalette::Window, QColor("#242627"));
    d.setColor(QPalette::WindowText, QColor("#dcdee0"));
    d.setColor(QPalette::Base, QColor("#1b1d1e"));
    d.setColor(QPalette::Text, QColor("#dcdee0"));
    d.setColor(QPalette::Button, QColor("#2b3034"));
    d.setColor(QPalette::ButtonText, QColor("#dcdee0"));
    d.setColor(QPalette::Highlight, QColor("#3a5570"));
    d.setColor(QPalette::HighlightedText, QColor("#ffffff"));
    qApp->setPalette(d);
    qApp->setStyle(QStyleFactory::create("Fusion"));
}

static QString hex(const QColor &c) { return c.name(); }

// A small rounded chip (alias, button-ish label).
static QLabel *chip(const QString &text, const QColor &bg, const QColor &fg, const QColor &border,
                    bool dashed = false) {
    auto *l = new QLabel(text);
    const QString bgs = bg.alpha() ? hex(bg) : QStringLiteral("transparent");
    const QString style = dashed ? QStringLiteral("dashed") : QStringLiteral("solid");
    l->setStyleSheet(QString("QLabel{color:%1;background:%2;border:1px %3 %4;border-radius:12px;"
                             "padding:2px 10px;}")
                         .arg(hex(fg), bgs, style, hex(border)));
    return l;
}

static QPushButton *btn(const QString &text, const Theme &t, bool accent = false) {
    auto *b = new QPushButton(text);
    b->setCursor(Qt::PointingHandCursor);
    if (accent)
        b->setStyleSheet(QString("QPushButton{color:%1;background:%2;border:1px solid %3;"
                                 "border-radius:5px;padding:4px 12px;}QPushButton:hover{background:%4;}")
                             .arg(hex(t.link), hex(t.refBg), hex(t.link.darker(130)), hex(t.refBg.lighter(120))));
    else
        b->setStyleSheet(QString("QPushButton{color:%1;background:%2;border:1px solid %3;"
                                 "border-radius:5px;padding:4px 12px;}QPushButton:hover{background:%4;}")
                             .arg(hex(t.text), hex(t.surface.lighter(130)), hex(t.rule), hex(t.surface.lighter(160))));
    return b;
}

// The shared advanced body: Recovered text + Page metadata, with help text.
static QWidget *advancedBody(const Theme &t) {
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(16, 14, 16, 14);
    v->setSpacing(6);

    auto head = [&](const QString &s, const QColor &c) {
        auto *l = new QLabel(s);
        l->setStyleSheet(QString("color:%1;font-weight:bold;font-size:15px;").arg(hex(c)));
        return l;
    };
    auto help = [&](const QString &s) {
        auto *l = new QLabel(s);
        l->setWordWrap(true);
        l->setStyleSheet(QString("color:%1;font-style:italic;font-size:12px;").arg(hex(t.muted)));
        return l;
    };

    v->addWidget(head("Recovered text", t.warn));
    auto *box = new QFrame;
    box->setObjectName("recoveryBox");
    box->setStyleSheet(QString("QFrame#recoveryBox{background:%1;border:1px solid %2;border-radius:7px;}")
                           .arg(hex(t.goldBg), hex(t.goldEdge.darker(140))));
    auto *bv = new QVBoxLayout(box);
    bv->setContentsMargins(12, 10, 12, 10);
    bv->setSpacing(6);
    auto *warnLine = new QLabel("⚠ An outside change removed text you had typed here.");
    warnLine->setStyleSheet(QString("color:%1;font-size:13px;border:none;").arg(hex(t.goldText)));
    bv->addWidget(warnLine);
    auto *row = new QHBoxLayout;
    auto *snap = new QLabel("Snapshot 3 · today 02:14 · 1.2 KB");
    snap->setStyleSheet(QString("color:%1;font-size:13px;border:none;").arg(hex(t.text)));
    row->addWidget(snap);
    row->addStretch();
    row->addWidget(btn("View", t));
    row->addWidget(btn("Export…", t));
    bv->addLayout(row);
    v->addWidget(box);
    v->addWidget(help("Exported as a new file — never reinserted into the page automatically."));

    v->addSpacing(8);
    v->addWidget(head("Page metadata · advanced", t.link));
    auto *desc = new QLabel("Edit the text above the first bullet: a bare heading, or page "
                            "properties like title:: / tags::.");
    desc->setWordWrap(true);
    desc->setStyleSheet(QString("color:%1;font-size:13px;").arg(hex(t.text)));
    v->addWidget(desc);
    auto *edit = btn("Edit pre-block…", t, true);
    auto *er = new QHBoxLayout;
    er->addWidget(edit);
    er->addStretch();
    v->addLayout(er);
    v->addWidget(help("Most pages don't have this. Changing it rewrites the top of the file, "
                      "so Leyline leaves it alone unless you ask here."));
    return w;
}

// One pane: a little "article" (title row + control + content). inlineMode=false (A) opens
// the body in a modal dialog from a gear; inlineMode=true (B) folds the body inline.
static QWidget *article(const Theme &t, bool inlineMode) {
    auto *frame = new QFrame;
    frame->setStyleSheet(QString("QFrame#article{background:%1;border:1px solid %2;border-radius:8px;}")
                             .arg(hex(t.surface), hex(t.rule)));
    frame->setObjectName("article");
    auto *v = new QVBoxLayout(frame);
    v->setContentsMargins(16, 14, 16, 16);
    v->setSpacing(10);

    // title row
    auto *titleRow = new QHBoxLayout;
    auto *hazard = new QLabel("⚠");
    hazard->setStyleSheet(QString("color:%1;font-size:18px;").arg(hex(t.warn)));
    auto *title = new QLabel("Vanya Armstrong");
    title->setStyleSheet(QString("color:%1;font-size:20px;font-weight:bold;").arg(hex(t.heading)));
    titleRow->addWidget(hazard);
    titleRow->addWidget(title);
    titleRow->addWidget(chip("Goliath", t.refBg, t.link, t.link.darker(140)));
    titleRow->addSpacing(4);
    titleRow->addWidget(chip("+ Add Alias", QColor(0, 0, 0, 0), t.muted, t.muted, true));
    titleRow->addStretch();
    // Collapsed: a left-pointing triangle sized to the text (U+25C0), a space before it;
    // flips to a down triangle (U+25BC) when the panel is open (asked 2026-10-29).
    auto *control = new QPushButton(inlineMode ? "Advanced ◀" : "⚙ Advanced");
    control->setCursor(Qt::PointingHandCursor);
    control->setStyleSheet(QString("QPushButton{color:%1;background:%2;border:1px solid %3;"
                                   "border-radius:6px;padding:4px 12px;}QPushButton:hover{background:%4;}")
                               .arg(hex(t.goldText), hex(t.goldBg), hex(t.goldEdge), hex(t.goldBg.lighter(120))));
    titleRow->addWidget(control);
    v->addLayout(titleRow);

    // inline panel (B): a bordered body with a gold left bar, hidden until toggled.
    QFrame *panel = nullptr;
    if (inlineMode) {
        panel = new QFrame;
        panel->setObjectName("inlinePanel");
        // Scope to the object name: QLabel is a QFrame subclass, so a bare `QFrame{...}`
        // rule here would paint the gold left-bar on every inner label.
        panel->setStyleSheet(QString("QFrame#inlinePanel{background:%1;border:1px solid %2;"
                                     "border-left:4px solid %3;border-radius:6px;}")
                                 .arg(hex(t.surface.darker(110)), hex(t.rule), hex(t.goldEdge)));
        auto *pv = new QVBoxLayout(panel);
        pv->setContentsMargins(0, 0, 0, 0);
        pv->addWidget(advancedBody(t));
        panel->setVisible(false);
        v->addWidget(panel);
        QObject::connect(control, &QPushButton::clicked, panel, [control, panel] {
            bool show = !panel->isVisible();
            panel->setVisible(show);
            control->setText(show ? "Advanced ▼" : "Advanced ◀");
        });
    } else {
        QObject::connect(control, &QPushButton::clicked, frame, [frame, &t] {
            auto *dlg = new QDialog(frame);
            dlg->setWindowTitle("Vanya Armstrong — Advanced");
            dlg->setModal(true);
            auto *dv = new QVBoxLayout(dlg);
            dv->setContentsMargins(10, 10, 10, 10);
            auto *header = new QLabel("<b>Vanya Armstrong &mdash; Advanced</b><br>"
                                      "<span style='color:" + hex(t.muted) + "'>Infrequent actions for this one page.</span>");
            dv->addWidget(header);
            dv->addWidget(advancedBody(t));
            auto *close = btn("Close", t);
            auto *cr = new QHBoxLayout;
            cr->addStretch();
            cr->addWidget(close);
            dv->addLayout(cr);
            QObject::connect(close, &QPushButton::clicked, dlg, &QDialog::accept);
            dlg->resize(560, 420);
            dlg->exec();
            dlg->deleteLater();
        });
    }

    // a few content bullets so the page feels real and B's fold has something to push
    const char *lines[] = {"meta: This is a player character.",
                           "Chosen of #Hanseath, as someone will keep their spirits up.",
                           "Path of the God-Killer; wields a maul named Last Call."};
    for (const char *s : lines) {
        auto *row = new QHBoxLayout;
        auto *dot = new QLabel("•");
        dot->setStyleSheet(QString("color:%1;font-size:15px;").arg(hex(t.bullet)));
        auto *l = new QLabel(QString::fromUtf8(s));
        l->setStyleSheet(QString("color:%1;font-size:14px;").arg(hex(t.text)));
        row->addWidget(dot);
        row->addWidget(l);
        row->addStretch();
        v->addLayout(row);
    }
    v->addStretch();
    return frame;
}

static QWidget *pane(const Theme &t, const QString &letter, const QString &rule, bool inlineMode) {
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(14, 14, 14, 14);
    v->setSpacing(8);
    auto *lt = new QLabel(letter);
    lt->setStyleSheet(QString("color:%1;font-size:30px;font-weight:bold;").arg(hex(t.text)));
    v->addWidget(lt);
    auto *r = new QLabel(rule);
    r->setWordWrap(true);
    r->setStyleSheet(QString("color:%1;font-size:13px;").arg(hex(t.muted)));
    v->addWidget(r);
    v->addWidget(article(t, inlineMode));
    v->addStretch();
    return w;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--version")) {
            std::printf("leyline-advanced-lab %s\n", LAB_VERSION);
            return 0;
        }
    forceDark();
    QFont f("Source Sans 3", 11);
    app.setFont(f);
    Theme t = themeFromPalette();

    QWidget win;
    win.setWindowTitle("Leyline lab: where the advanced surface lives");
    win.setStyleSheet(QString("background:%1;").arg(hex(t.surface.darker(115))));
    auto *h = new QHBoxLayout(&win);
    h->setSpacing(0);
    h->addWidget(pane(t, "A", "A gear by the title opens a modal dialog. Click ⚙ Advanced.", false));
    auto *sep = new QFrame;
    sep->setFrameShape(QFrame::VLine);
    sep->setStyleSheet(QString("color:%1;").arg(hex(t.rule)));
    h->addWidget(sep);
    h->addWidget(pane(t, "B", "An inline panel folds under the title. Click Advanced ▾ to open and close.", true));
    win.resize(1000, 620);
    win.show();
    return app.exec();
}
