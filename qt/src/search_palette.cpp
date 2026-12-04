#include "search_palette.h"
#include "rows.h"
#include "text_fold.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kMaxPages = 8, kMaxBlocks = 60;

QStringList tokens(const QString &query) {
    return foldText(query).split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
}

// `token` starts a word of `lower` (folded: case and diacritics gone, the FTS
// index's own rule, for titles).
bool wordPrefix(const QString &lower, const QString &token, int *where = nullptr) {
    int i = 0;
    while ((i = lower.indexOf(token, i)) >= 0) {
        if (i == 0 || !lower[i - 1].isLetterOrNumber()) {
            if (where) *where = i;
            return true;
        }
        ++i;
    }
    return false;
}

bool matchesAll(const QString &lower, const QStringList &toks) {
    for (const QString &t : toks)
        if (!wordPrefix(lower, t)) return false;
    return true;
}

// The block's first line, windowed around the first match, matches emphasised.
QString snippetHtml(const QString &plain, const QStringList &toks, const Theme &theme) {
    QString line = plain.section('\n', 0, 0).simplified();
    int at = 0;
    wordPrefix(foldText(line), toks.first(), &at);
    if (line.size() > 150) {
        const int from = std::max(0, at - 45);
        line = (from > 0 ? QStringLiteral("…") : QString()) + line.mid(from, 150) + QStringLiteral("…");
    }
    const QString lower = foldText(line);
    QString out;
    int i = 0;
    while (i < line.size()) {
        int hit = 0;
        if (i == 0 || !lower[i - 1].isLetterOrNumber())
            for (const QString &t : toks)
                if (lower.mid(i, t.size()) == t && t.size() > hit) hit = t.size();
        if (hit) {
            out += QStringLiteral("<b style='color:%1'>%2</b>").arg(theme.markText.name(), line.mid(i, hit).toHtmlEscaped());
            i += hit;
        } else {
            out += QString(line[i]).toHtmlEscaped();
            ++i;
        }
    }
    return out;
}

// Rows are HTML with their own colours (link, muted label, match). A selected
// row therefore cannot be the palette highlight with recoloured text: it is a
// lifted grey row with an accent bar at its left and the text left alone
// (mockup B, picked 2026-10-21 after the link-on-blue contrast complaint).
constexpr int kBar = 4, kPad = 10;

class HtmlDelegate : public QStyledItemDelegate {
  public:
    HtmlDelegate(const Theme &theme, QObject *parent) : QStyledItemDelegate(parent), theme_(theme) {}
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem o = option;
        initStyleOption(&o, index);
        o.text.clear();
        if (o.state & QStyle::State_Selected) {
            p->fillRect(o.rect, theme_.raised);
            p->fillRect(QRect(o.rect.left(), o.rect.top(), kBar, o.rect.height()), theme_.accent);
        } else {
            QStyle *style = o.widget ? o.widget->style() : QApplication::style();
            style->drawControl(QStyle::CE_ItemViewItem, &o, p, o.widget);
        }
        QTextDocument doc;
        doc.setDefaultFont(o.font);
        doc.setHtml(index.data(Qt::UserRole + 1).toString());
        doc.setTextWidth(o.rect.width() - kPad - 5);
        QAbstractTextDocumentLayout::PaintContext ctx;
        ctx.palette = o.palette;
        p->save();
        p->translate(o.rect.left() + kPad, o.rect.top() + 2);
        doc.documentLayout()->draw(p, ctx);
        p->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QTextDocument doc;
        doc.setDefaultFont(option.font);
        doc.setHtml(index.data(Qt::UserRole + 1).toString());
        doc.setTextWidth(option.rect.width() > 20 ? option.rect.width() - kPad - 5 : 540);
        return QSize(int(doc.idealWidth()) + kPad + 5, int(doc.size().height()) + 4);
    }

  private:
    Theme theme_;
};

// Roles: +1 the row's HTML, +2 a plain label, +3 kind ("page"/"block"),
// +4 the page path, +5 the block id.
QListWidgetItem *headerItem(QListWidget *list, const QString &text, const Theme &theme) {
    auto *item = new QListWidgetItem(list);
    item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1;font-size:small;letter-spacing:1px'>%2</span>")
                                        .arg(theme.muted.name(), text.toUpper()));
    item->setFlags(Qt::NoItemFlags);
    return item;
}

bool selectable(const QListWidgetItem *item) { return item->flags() & Qt::ItemIsSelectable; }

}  // namespace

SearchPalette::SearchPalette(Engine &engine, const QFont &font, const Theme &theme, QWidget *parent)
    : QFrame(parent), engine_(engine), theme_(theme) {
    setObjectName("searchPalette");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, theme.embed);
    setPalette(pal);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    box_ = new QLineEdit;
    box_->setObjectName("searchPaletteBox");
    box_->setFont(font);
    box_->setPlaceholderText(QStringLiteral("Search every page and block"));
    box_->setClearButtonEnabled(true);
    box_->installEventFilter(this);
    list_ = new QListWidget;
    list_->setObjectName("searchPaletteList");
    list_->setFont(font);
    list_->setItemDelegate(new HtmlDelegate(theme, list_));
    list_->setFocusPolicy(Qt::NoFocus);  // clicks on rows never take the box's focus
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setFrameShape(QFrame::NoFrame);
    list_->viewport()->installEventFilter(this);  // middle clicks, before the view turns them into itemClicked
    layout->addWidget(box_);
    layout->addWidget(list_, 1);
    // Mockup A (2026-10-21): a footer pinned under the list, the uncapped
    // count and the way to the full results page.
    footer_ = new QWidget;
    footer_->setObjectName("searchPaletteFooter");
    auto *footerLayout = new QHBoxLayout(footer_);
    footerLayout->setContentsMargins(4, 8, 4, 2);
    footerLink_ = new QLabel;
    footerLink_->setObjectName("searchPaletteViewAll");
    footerLink_->setFont(font);
    footerLink_->setTextFormat(Qt::RichText);
    footerLink_->setTextInteractionFlags(Qt::LinksAccessibleByMouse);  // no focus: the box keeps it
    footerLink_->setCursor(Qt::PointingHandCursor);
    connect(footerLink_, &QLabel::linkActivated, this, [this](const QString &) { openAll(); });
    auto *hint = new QLabel(QStringLiteral("<span style='color:%1'>Shift+Enter</span>").arg(theme.muted.name()));
    hint->setFont(font);
    footerLayout->addWidget(footerLink_);
    footerLayout->addStretch();
    footerLayout->addWidget(hint);
    footer_->hide();
    layout->addWidget(footer_);
    debounce_.setSingleShot(true);
    debounce_.setInterval(90);
    connect(&debounce_, &QTimer::timeout, this, &SearchPalette::refresh);
    connect(box_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) { activate(item); });
    hide();
}

void SearchPalette::place(const QRect &over) {
    const int w = std::min(over.width() - 40, 560);
    const int h = std::min(over.height() - 48, 440);
    setGeometry(over.left() + (over.width() - w) / 2, over.top() + 24, std::max(w, 200), std::max(h, 120));
}

void SearchPalette::open(const QString &query) {
    show();
    raise();
    if (!query.isEmpty()) box_->setText(query);  // textChanged starts the debounce
    box_->setFocus();
    box_->selectAll();
}

void SearchPalette::refresh() {
    const QString query = box_->text().trimmed();
    const QStringList toks = tokens(query);
    list_->clear();
    total_ = 0;
    footer_->hide();
    if (toks.isEmpty()) return;
    // Pages whose title has every typed word as a word prefix: the pages/ tree
    // before journals, as the lab showed them.
    struct PageHit {
        QString path, title;
    };
    QVector<PageHit> pages;
    const auto all = engine_.pages();
    for (int pass = 0; pass < 2 && pages.size() < kMaxPages; ++pass)
        for (const PageInfo &p : all) {
            if (pages.size() >= kMaxPages) break;
            if (p.journal != (pass == 1)) continue;
            const QString title = pageTitle(engine_, p);
            if (matchesAll(foldText(title), toks)) pages.push_back({p.path, title});
        }
    if (!pages.isEmpty()) {
        headerItem(list_, QStringLiteral("Pages · %1").arg(pages.size()), theme_);
        for (const PageHit &p : pages) {
            auto *item = new QListWidgetItem(list_);
            item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'>%2</span>").arg(theme_.link.name(), p.title.toHtmlEscaped()));
            item->setData(Qt::UserRole + 2, QStringLiteral("page %1").arg(p.title));
            item->setData(Qt::UserRole + 3, QStringLiteral("page"));
            item->setData(Qt::UserRole + 4, p.path);
        }
    }
    auto hits = engine_.search(query);
    total_ = int(hits.size());
    if (total_ > 0) {
        footerLink_->setText(QStringLiteral("<a href='#all' style='color:%1;text-decoration:none'>View all %2 %3 as a page ↗</a>")
                                 .arg(theme_.link.name()).arg(total_).arg(total_ == 1 ? QStringLiteral("result") : QStringLiteral("results")));
        footer_->show();
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Block &a, const Block &b) {
        const bool ja = a.page.startsWith(QStringLiteral("journals/")), jb = b.page.startsWith(QStringLiteral("journals/"));
        if (ja != jb) return !ja;
        return a.page != b.page ? a.page < b.page : a.ordinal < b.ordinal;
    });
    if (!hits.isEmpty()) {
        headerItem(list_, QStringLiteral("Blocks · %1%2").arg(std::min(int(hits.size()), kMaxBlocks)).arg(hits.size() > kMaxBlocks ? "+" : ""), theme_);
        QString lastPage, lastTitle;
        for (int i = 0; i < hits.size() && i < kMaxBlocks; ++i) {
            const Block &b = hits[i];
            if (b.page != lastPage) {
                lastPage = b.page;
                lastTitle = pageTitle(engine_, engine_.page(b.page));
            }
            const QString plain = Engine::plain(b.text);
            auto *item = new QListWidgetItem(list_);
            item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'>%2</span> &nbsp;%3")
                                                .arg(theme_.muted.name(), lastTitle.toHtmlEscaped(), snippetHtml(plain, toks, theme_)));
            item->setData(Qt::UserRole + 2, QStringLiteral("%1 › %2").arg(lastTitle, plain.section('\n', 0, 0).simplified().left(60)));
            item->setData(Qt::UserRole + 3, QStringLiteral("block"));
            item->setData(Qt::UserRole + 4, b.page);
            item->setData(Qt::UserRole + 5, b.id);
        }
    }
    if (list_->count() == 0) {
        auto *item = new QListWidgetItem(list_);
        item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'>No matches.</span>").arg(theme_.muted.name()));
        item->setFlags(Qt::NoItemFlags);
    }
    for (int i = 0; i < list_->count(); ++i)
        if (selectable(list_->item(i))) {
            list_->setCurrentRow(i);
            break;
        }
}

void SearchPalette::move(int delta) {
    for (int i = list_->currentRow() + delta; i >= 0 && i < list_->count(); i += delta)
        if (selectable(list_->item(i))) {
            list_->setCurrentRow(i);
            list_->scrollToItem(list_->item(i));
            return;
        }
}

void SearchPalette::activate(QListWidgetItem *item, bool newTab) {
    if (!item || !selectable(item)) return;
    Location loc{Location::PageView, item->data(Qt::UserRole + 4).toString(), {}};
    if (item->data(Qt::UserRole + 3).toString() == QStringLiteral("block")) loc.focus = item->data(Qt::UserRole + 5).toString();
    if (newTab) {
        emit newTabRequested(loc);  // the palette stays: open several, then Esc
        return;
    }
    hide();
    emit openRequested(loc);
}

void SearchPalette::openAll() {
    const QString query = box_->text().trimmed();
    if (query.isEmpty() || total_ == 0) return;
    hide();
    emit openRequested({Location::Search, query, {}});
}

bool SearchPalette::eventFilter(QObject *watched, QEvent *event) {
    if (watched == list_->viewport()) {
        // A middle press and release on the same row open it in a background
        // tab; the view never sees the button, so itemClicked does not fire.
        if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease &&
            event->type() != QEvent::MouseButtonDblClick)
            return false;
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() != Qt::MiddleButton) return false;
        QListWidgetItem *item = list_->itemAt(mouse->pos());
        if (event->type() == QEvent::MouseButtonRelease) {
            if (item && item == middlePressed_) activate(item, true);
            middlePressed_ = nullptr;
        } else {
            middlePressed_ = item;
        }
        return true;
    }
    if (watched != box_) return false;
    if (event->type() == QEvent::ShortcutOverride &&
        static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        event->accept();  // the window's Escape shortcut would take it first
        return true;
    }
    if (event->type() == QEvent::FocusOut) {
        // A click on a row never takes focus (NoFocus list); anything else
        // that does is the user leaving.
        hide();
        return false;
    }
    if (event->type() != QEvent::KeyPress) return false;
    auto *key = static_cast<QKeyEvent *>(event);
    switch (key->key()) {
    case Qt::Key_Down: move(+1); return true;
    case Qt::Key_Up: move(-1); return true;
    case Qt::Key_PageDown: move(+8); return true;
    case Qt::Key_PageUp: move(-8); return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (key->modifiers() & Qt::ShiftModifier) openAll();
        else activate(list_->currentItem(), key->modifiers() & Qt::ControlModifier);
        return true;
    case Qt::Key_Escape: hide(); return true;
    default: return false;
    }
}
