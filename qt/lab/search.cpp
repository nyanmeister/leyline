#include "search.h"
#include "theme.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QRegularExpression>
#include <QShortcut>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

namespace {

// ---- data: every block of the graph, from blocks.tsv (page, depth, text) ----

struct Entry {
    QString page, title, text, lower;
    int depth = 0;
    bool journal = false;
};

QVector<Entry> loadBlocks(const QString &path, QString *error) {
    QVector<Entry> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        *error = "cannot read " + path;
        return out;
    }
    for (const QByteArray &raw : f.readAll().split('\n')) {
        const QString line = QString::fromUtf8(raw);
        const int t1 = line.indexOf('\t');
        const int t2 = t1 < 0 ? -1 : line.indexOf('\t', t1 + 1);
        if (t2 < 0) continue;
        Entry e;
        e.page = line.left(t1);
        e.depth = line.mid(t1 + 1, t2 - t1 - 1).toInt();
        e.text = line.mid(t2 + 1);
        e.text.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
        e.title = QFileInfo(e.page).completeBaseName();
        e.journal = e.page.startsWith(QStringLiteral("journals/"));
        e.lower = e.text.toLower();
        out.push_back(e);
    }
    return out;
}

// ---- matching: every word of the query is a prefix of some word in the text ----

QStringList tokens(const QString &query) {
    return query.toLower().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
}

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

struct Page {
    QString path, title, lower;
    bool journal = false;
};

struct Results {
    QVector<const Page *> pages;
    QVector<const Entry *> blocks;
};

constexpr int kMaxPages = 8, kMaxBlocks = 60;

// Pages whose title matches, then blocks: the pages/ tree before journals/,
// each in file order, as today's results page sorts them.
Results runSearch(const QVector<Page> &pages, const QVector<Entry> &blocks, const QString &query) {
    Results r;
    const QStringList toks = tokens(query);
    if (toks.isEmpty()) return r;
    for (const Page &p : pages)
        if (r.pages.size() < kMaxPages && matchesAll(p.lower, toks)) r.pages.push_back(&p);
    for (int pass = 0; pass < 2 && r.blocks.size() < kMaxBlocks; ++pass)
        for (const Entry &e : blocks) {
            if (r.blocks.size() >= kMaxBlocks) break;
            if (e.journal != (pass == 1)) continue;
            if (matchesAll(e.lower, toks)) r.blocks.push_back(&e);
        }
    return r;
}

// The block's first line, windowed around the first match, matches emphasised.
QString snippetHtml(const Entry &e, const QStringList &toks, const Theme &theme) {
    QString line = e.text.section('\n', 0, 0);
    int at = 0;
    wordPrefix(line.toLower(), toks.first(), &at);
    if (line.size() > 150) {
        const int from = std::max(0, at - 45);
        line = (from > 0 ? QStringLiteral("…") : QString()) + line.mid(from, 150) + QStringLiteral("…");
    }
    const QString lower = line.toLower();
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

// ---- a list that draws HTML rows ----

class HtmlDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem o = option;
        initStyleOption(&o, index);
        o.text.clear();
        QStyle *style = o.widget ? o.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &o, p, o.widget);
        QTextDocument doc;
        doc.setDefaultFont(o.font);
        doc.setHtml(index.data(Qt::UserRole + 1).toString());
        doc.setTextWidth(o.rect.width() - 10);
        QAbstractTextDocumentLayout::PaintContext ctx;
        ctx.palette = o.palette;
        if (o.state & QStyle::State_Selected) ctx.palette.setColor(QPalette::Text, o.palette.highlightedText().color());
        p->save();
        p->translate(o.rect.left() + 5, o.rect.top() + 2);
        doc.documentLayout()->draw(p, ctx);
        p->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QTextDocument doc;
        doc.setDefaultFont(option.font);
        doc.setHtml(index.data(Qt::UserRole + 1).toString());
        doc.setTextWidth(option.rect.width() > 20 ? option.rect.width() - 10 : 560);
        return QSize(int(doc.idealWidth()) + 10, int(doc.size().height()) + 4);
    }
};

QListWidget *htmlList(const QFont &font) {
    auto *list = new QListWidget;
    list->setFont(font);
    list->setItemDelegate(new HtmlDelegate(list));
    list->setFocusPolicy(Qt::NoFocus);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setFrameShape(QFrame::NoFrame);
    return list;
}

QListWidgetItem *headerItem(QListWidget *list, const QString &text, const Theme &theme) {
    auto *item = new QListWidgetItem(list);
    item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1;font-size:small;letter-spacing:1px'>%2</span>")
                                        .arg(theme.muted.name(), text.toUpper()));
    item->setFlags(Qt::NoItemFlags);
    return item;
}

// Fill a results list. `grouped`: block rows sit under a header per page (as
// today's results page does); otherwise each block row names its page inline.
void fillResults(QListWidget *list, const Results &r, const QStringList &toks, const Theme &theme, bool grouped) {
    list->clear();
    if (!r.pages.isEmpty()) {
        headerItem(list, QStringLiteral("Pages · %1").arg(r.pages.size()), theme);
        for (const Page *p : r.pages) {
            auto *item = new QListWidgetItem(list);
            item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'>%2</span>").arg(theme.link.name(), p->title.toHtmlEscaped()));
            item->setData(Qt::UserRole + 2, QStringLiteral("page %1").arg(p->title));
        }
    }
    if (!r.blocks.isEmpty()) {
        headerItem(list, QStringLiteral("Blocks · %1%2").arg(r.blocks.size()).arg(r.blocks.size() >= kMaxBlocks ? "+" : ""), theme);
        QString currentPage;
        for (const Entry *e : r.blocks) {
            if (grouped && e->page != currentPage) {
                currentPage = e->page;
                auto *item = new QListWidgetItem(list);
                item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'><b>%2</b></span>").arg(theme.link.name(), e->title.toHtmlEscaped()));
                item->setData(Qt::UserRole + 2, QStringLiteral("page %1").arg(e->title));
            }
            auto *item = new QListWidgetItem(list);
            const QString where = grouped ? QString() : QStringLiteral("<span style='color:%1'>%2</span> &nbsp;").arg(theme.muted.name(), e->title.toHtmlEscaped());
            item->setData(Qt::UserRole + 1, where + snippetHtml(*e, toks, theme));
            item->setData(Qt::UserRole + 2, QStringLiteral("%1 › %2").arg(e->title, e->text.section('\n', 0, 0).left(60)));
        }
    }
    if (list->count() == 0) {
        auto *item = new QListWidgetItem(list);
        item->setData(Qt::UserRole + 1, QStringLiteral("<span style='color:%1'>No matches.</span>").arg(theme.muted.name()));
        item->setFlags(Qt::NoItemFlags);
    }
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->flags() & Qt::ItemIsSelectable) {
            list->setCurrentRow(i);
            break;
        }
}

void moveSelection(QListWidget *list, int delta) {
    int row = list->currentRow();
    for (int i = row + delta; i >= 0 && i < list->count(); i += delta)
        if (list->item(i)->flags() & Qt::ItemIsSelectable) {
            list->setCurrentRow(i);
            list->scrollToItem(list->item(i));
            return;
        }
}

// ---- the page behind: Trollskull Alley as it reads today ----

QTextEdit *pageView(const QVector<Entry> &blocks, const QString &page, const QFont &font, const Theme &theme) {
    auto *view = new QTextEdit;
    view->setReadOnly(true);
    view->setFont(font);
    view->setFrameShape(QFrame::NoFrame);
    QPalette pal = view->palette();
    pal.setColor(QPalette::Base, theme.surface);
    view->setPalette(pal);
    QString html = QStringLiteral("<h2 style='margin-bottom:6px'>%1</h2>").arg(QFileInfo(page).completeBaseName().toHtmlEscaped());
    for (const Entry &e : blocks)
        if (e.page == page)
            html += QStringLiteral("<div style='margin-left:%1px;color:%2'>• %3</div>")
                        .arg(e.depth * 26)
                        .arg(theme.text.name(), e.text.section('\n', 0, 0).toHtmlEscaped());
    view->setHtml(html);
    return view;
}

// ---- one pane per option ----

enum class Form { Today, Palette, LivePage };

class Pane : public QFrame {
  public:
    Pane(Form shape, const QString &letter, const QString &title, const QString &rule, const QVector<Page> &pages,
         const QVector<Entry> &blocks, const QFont &font, const Theme &theme)
        : shape_(shape), pages_(pages), blocks_(blocks), theme_(theme) {
        setFrameShape(QFrame::StyledPanel);
        auto *outer = new QVBoxLayout(this);
        auto *head = new QLabel(QStringLiteral("<b style='font-size:20pt'>%1</b>&nbsp;&nbsp;%2").arg(letter, title));
        auto *ruleLabel = new QLabel(rule);
        ruleLabel->setWordWrap(true);
        QPalette muted = ruleLabel->palette();
        muted.setColor(QPalette::WindowText, theme.muted);
        ruleLabel->setPalette(muted);
        outer->addWidget(head);
        outer->addWidget(ruleLabel);

        box_ = new QLineEdit;
        box_->setFont(font);
        box_->setPlaceholderText(QStringLiteral("Search all pages  (Ctrl+K)"));
        box_->setClearButtonEnabled(true);
        box_->installEventFilter(this);
        results_ = htmlList(font);
        page_ = pageView(blocks, QStringLiteral("pages/Trollskull Alley.md"), font, theme);
        stack_ = new QStackedWidget;
        stack_->addWidget(page_);
        // The palette owns its own list: a widget removed from a QStackedWidget
        // is hidden by that removal (first smoke run: an invisible results list).
        if (shape_ != Form::Palette) stack_->addWidget(results_);

        auto *body = new QHBoxLayout;
        body->setSpacing(8);
        if (shape_ == Form::Palette) {
            body->addWidget(stack_, 1);
            // The palette: a child floating over the page, centred near the top.
            palette_ = new QFrame(stack_);
            palette_->setFrameShape(QFrame::StyledPanel);
            palette_->setAutoFillBackground(true);
            QPalette pp = palette_->palette();
            pp.setColor(QPalette::Window, theme.embed);
            palette_->setPalette(pp);
            auto *pl = new QVBoxLayout(palette_);
            pl->setContentsMargins(8, 8, 8, 8);
            pl->addWidget(box_);
            pl->addWidget(results_, 1);
            palette_->hide();
        } else {
            auto *side = new QVBoxLayout;
            side->setSpacing(6);
            side->addWidget(box_);
            if (shape_ == Form::Today) {
                titles_ = new QListWidget;
                titles_->setFont(font);
                titles_->setFocusPolicy(Qt::NoFocus);
                titles_->setFrameShape(QFrame::NoFrame);
                side->addWidget(titles_, 1);
                filterTitles(QString());
            } else {
                auto *hint = new QLabel(QStringLiteral("Journals · Page graph · Search · Recent"));
                hint->setPalette(muted);
                side->addWidget(hint);
                side->addStretch(1);
            }
            auto *sideWidget = new QWidget;
            sideWidget->setLayout(side);
            sideWidget->setFixedWidth(190);
            body->addWidget(sideWidget);
            body->addWidget(stack_, 1);
        }
        outer->addLayout(body, 1);
        status_ = new QLabel(QStringLiteral("Enter would open: nothing yet"));
        status_->setPalette(muted);
        status_->setWordWrap(true);
        outer->addWidget(status_);

        connect(box_, &QLineEdit::textChanged, this, [this](const QString &q) { typed(q); });
        auto *k = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
        k->setContext(Qt::WidgetWithChildrenShortcut);
        connect(k, &QShortcut::activated, this, [this] { summon(); });
        if (shape_ == Form::Palette) QTimer::singleShot(0, this, [this] { summon(); });
    }

  protected:
    void resizeEvent(QResizeEvent *e) override {
        QFrame::resizeEvent(e);
        placePalette();
    }
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched != box_ || event->type() != QEvent::KeyPress) return false;
        auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Down: moveSelection(results_, +1); announce(); return true;
        case Qt::Key_Up: moveSelection(results_, -1); announce(); return true;
        case Qt::Key_Return:
        case Qt::Key_Enter: entered(); return true;
        case Qt::Key_Escape: escaped(); return true;
        default: return false;
        }
    }

  private:
    void placePalette() {
        if (!palette_) return;
        const int w = std::min(stack_->width() - 40, 520);
        palette_->setGeometry((stack_->width() - w) / 2, 24, w, std::min(stack_->height() - 48, 420));
    }
    void summon() {
        if (palette_) {
            placePalette();
            palette_->show();
            palette_->raise();
        }
        box_->setFocus();
        box_->selectAll();
    }
    void filterTitles(const QString &q) {
        titles_->clear();
        const QStringList toks = tokens(q);
        for (const Page &p : pages_)
            if (toks.isEmpty() || matchesAll(p.lower, toks)) titles_->addItem(p.title);
    }
    void showResults(const QString &q, bool grouped) {
        const Results r = runSearch(pages_, blocks_, q);
        fillResults(results_, r, tokens(q), theme_, grouped);
        if (shape_ != Form::Palette) stack_->setCurrentWidget(results_);
        announce();
    }
    void announce() {
        auto *item = results_->currentItem();
        status_->setText(item ? QStringLiteral("Enter would open: %1").arg(item->data(Qt::UserRole + 2).toString())
                              : QStringLiteral("Enter would open: nothing"));
    }
    void typed(const QString &q) {
        switch (shape_) {
        case Form::Today: filterTitles(q); break;
        case Form::Palette: showResults(q, false); break;
        case Form::LivePage:
            if (tokens(q).isEmpty()) {
                stack_->setCurrentWidget(page_);
                status_->setText(QStringLiteral("Enter would open: nothing yet"));
            } else {
                showResults(q, true);
            }
            break;
        }
    }
    void entered() {
        if (shape_ == Form::Today) {
            if (stack_->currentWidget() != results_) {
                showResults(box_->text(), true);
                return;
            }
        }
        auto *item = results_->currentItem();
        if (!item) return;
        status_->setText(QStringLiteral("Opened: %1").arg(item->data(Qt::UserRole + 2).toString()));
        if (shape_ == Form::Palette) palette_->hide();
        if (shape_ == Form::LivePage) stack_->setCurrentWidget(page_);
    }
    void escaped() {
        if (shape_ == Form::Palette) {
            palette_->hide();
            return;
        }
        box_->clear();
        stack_->setCurrentWidget(page_);
        status_->setText(QStringLiteral("Enter would open: nothing yet"));
    }

    Form shape_;
    const QVector<Page> &pages_;
    const QVector<Entry> &blocks_;
    Theme theme_;
    QLineEdit *box_ = nullptr;
    QListWidget *results_ = nullptr;
    QListWidget *titles_ = nullptr;
    QTextEdit *page_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QFrame *palette_ = nullptr;
    QLabel *status_ = nullptr;
};

}  // namespace

QWidget *searchLabWindow(const QString &blocksPath, const QFont &font, const Theme &theme, QString *error) {
    static QVector<Entry> blocks;
    static QVector<Page> pages;
    blocks = loadBlocks(blocksPath, error);
    if (blocks.isEmpty()) {
        if (error->isEmpty()) *error = "no blocks in " + blocksPath;
        return nullptr;
    }
    QString last;
    for (const Entry &e : blocks)
        if (e.page != last) {
            last = e.page;
            pages.push_back({e.page, e.title, e.title.toLower(), e.journal});
        }
    std::stable_sort(pages.begin(), pages.end(), [](const Page &a, const Page &b) { return a.journal < b.journal; });

    auto *win = new QWidget;
    win->setWindowTitle(QStringLiteral("Leyline lab: whole-graph search, round 2"));
    auto *outer = new QVBoxLayout(win);
    auto *head = new QLabel(QStringLiteral(
        "Three shapes for search over every block (%1 blocks, %2 pages, journals included). Each pane sits on "
        "the Trollskull Alley page. Type into the box (Ctrl+K focuses it), Up/Down pick, Enter opens, Esc "
        "leaves. All three match the same way: every word you type is the start of a word in the block, any "
        "order, any case. Reply with a letter.")
                                .arg(blocks.size())
                                .arg(pages.size()));
    head->setWordWrap(true);
    outer->addWidget(head);
    auto *row = new QHBoxLayout;
    row->addWidget(new Pane(Form::Today, "A", "Today's shape, better matching",
                            "The box filters page titles as you type. Enter turns the pane into a results page, "
                            "grouped by page. Esc brings the page back.",
                            pages, blocks, font, theme), 1);
    row->addWidget(new Pane(Form::Palette, "B", "Palette over the page",
                            "Ctrl+K opens a palette over what you are reading. Results appear as you type: "
                            "pages, then blocks with their page and a snippet. Enter opens, Esc closes; the "
                            "page never left.",
                            pages, blocks, font, theme), 1);
    row->addWidget(new Pane(Form::LivePage, "C", "Live results page",
                            "The box stays in the sidebar; the pane becomes the results page as you type, "
                            "pages first, then blocks grouped by page. Enter opens the selected one, Esc "
                            "returns to the page.",
                            pages, blocks, font, theme), 1);
    outer->addLayout(row, 1);
    win->resize(1900, 860);
    return win;
}
