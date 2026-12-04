#include "graph_layout.h"
#include "graph_view.h"
#include "tabbar.h"
#include "library.h"
#include "rows.h"
#include "window.h"
#include "recycle_dialog.h"
#include "graph_setup.h"
#include "setup_wizard.h"
#include "advanced_panel.h"
#include "journal_format.h"
#include "favorites.h"
#include "keymap.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QSignalSpy>
#include <QStyle>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsPathItem>
#include <QGraphicsView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QFrame>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QScopeGuard>
#include "tex_math.h"
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QTextTable>
#include <QTimer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTableWidget>
#include "trace.h"
#include <QToolButton>
#include <QToolTip>
#include <QtTest>
#include <sqlite3.h>
#include <cmath>
#include <memory>

class BrowserCapture : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls.push_back(url); }
};

class Navigation : public QObject {
    Q_OBJECT
private:
    QTemporaryDir graph_;
    Engine engine_;
    std::unique_ptr<Window> window_;
    TabBar *tabs_ = nullptr;
    Reader *primary_ = nullptr;
    Reader *secondary_ = nullptr;
    BrowserCapture browser_;

    void codeRows(OutlineView *outline, const QString &raw) {
        std::vector<Row> rows;
        Row title;
        title.kind = RowKind::Title;
        title.text = "Code";
        rows.push_back(std::move(title));
        Row block;
        block.id = "code-sample";
        block.page = "pages/Sample.md";
        block.markup = std::make_shared<leyline::Markup>(Engine::markup(raw));
        rows.push_back(std::move(block));
        outline->setRows(std::move(rows));
        QTest::qWait(20);
    }
    QVector<QPoint> copyPoints(OutlineView *outline, int firstY = 101, int lastY = 101) {
        auto *viewport = outline->viewport();
        QVector<QPoint> result;
        for (int y = firstY; y <= std::min(lastY, viewport->height() - 1); y += 6)
            for (int x = 0; x < viewport->width(); x += 4) {
                const QPoint point(x, y);
                QMouseEvent move(QEvent::MouseMove, point, viewport->mapToGlobal(point),
                                 Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(viewport, &move);
                if (viewport->toolTip() == "Click to copy")
                    result.push_back(point);
            }
        return result;
    }

    void readerFocusRepro(const QVector<Block> &blocks, bool external) {
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        emit primary_->outline()->linkActivated("block:" + blocks[0].id);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(primary_->location().focus, blocks[0].id);
        QTest::qWait(30);
        if (external) {
            emit primary_->outline()->linkActivated("https://example.org/watch");
            QCOMPARE(browser_.urls.size(), 1);
        }
        auto *outline = primary_->outline();
        outline->scrollToRowWithId(blocks[60].id);
        QTest::qWait(20);
        emit outline->editRequested(blocks[60].id, -1);
        QTest::qWait(150); // Include deferred render/scroll callbacks and editor polling.
        auto *edit = primary_->findChild<QPlainTextEdit *>("blockText");
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), blocks[60].text);
        QVERIFY2(outline->viewport()->rect().intersects(edit->parentWidget()->geometry()),
                 qPrintable(QString("Editor lies outside viewport; scroll=%1, editorY=%2")
                                .arg(outline->scrollValue())
                                .arg(edit->parentWidget()->y())));
    }

    QMenu *openPageMenu(Window &window, const QString &path) {
        auto *index = window.findChild<QListWidget *>("pageIndex");
        if (!index)
            return nullptr;
        for (int i = 0; i < index->count(); ++i) {
            auto *item = index->item(i);
            if (item->data(Qt::UserRole).toString() != path)
                continue;
            QTest::mouseClick(index->viewport(), Qt::RightButton, Qt::NoModifier,
                              index->visualItemRect(item).center());
            for (auto *menu : window.findChildren<QMenu *>("pageMenu"))
                if (menu->isVisible())
                    return menu;
        }
        return nullptr;
    }
    void choosePageAction(Window &window, const QString &path, const QString &name) {
        QPointer<QMenu> menu = openPageMenu(window, path);
        QVERIFY(menu);
        auto *action = menu->findChild<QAction *>(name);
        QVERIFY(action);
        QVERIFY(action->isEnabled());
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                          menu->actionGeometry(action).center());
        QCoreApplication::processEvents();
        QVERIFY(!menu || !menu->isVisible());
    }

    void clickTab(int index, Qt::MouseButton button) {
        QTest::mouseClick(tabs_, button, Qt::NoModifier, tabs_->tabRect(index).center());
        QCoreApplication::processEvents();
    }
    // The first block is a real rendered [[Beta]] link. Hit-testing, not a
    // direct call to addTab(), must turn a middle mouse event into a tab.
    void middleLink(Reader *reader) {
        reader->outline()->setScrollValue(0);
        QTest::qWait(20);
        QTest::mouseClick(reader->outline()->viewport(), Qt::MiddleButton,
                          Qt::NoModifier, QPoint(std::max(72, reader->outline()->viewport()->width() / 2 - 400), 101));
        QCoreApplication::processEvents();
    }
    // First viewport point whose anchor is the page link to `target`.
    QPoint linkPoint(Reader *reader, const QString &target) {
        auto *view = reader->outline();
        const QRect area = view->viewport()->rect();
        for (int y = 0; y < area.height(); y += 2)
            for (int x = 0; x < area.width(); x += 4) {
                int row = -1;
                bool bullet = false;
                if (view->anchorAt(QPoint(x, y), &row, &bullet) == "page:" + target && !bullet)
                    return QPoint(x, y);
            }
        return QPoint(-1, -1);
    }
    QGraphicsView *canvas(Reader *reader) {
        return reader->findChild<QGraphicsView *>("graphCanvas");
    }
    void clickGraphPage(Reader *reader, const QString &path, Qt::MouseButton button = Qt::LeftButton) {
        auto *view = canvas(reader);
        QVERIFY(view);
        for (auto *item : view->scene()->items()) {
            if (item->data(1).toBool() && item->data(0).toString().mid(2) == path) {
                const QPoint point = view->mapFromScene(item->data(0).toString().startsWith("P:") ? item->scenePos() : item->sceneBoundingRect().center());
                QVERIFY(view->viewport()->rect().contains(point));
                QTest::mouseClick(view->viewport(), button, Qt::NoModifier, point);
                QCoreApplication::processEvents();
                return;
            }
        }
        QFAIL("Expected linked page missing from graph");
    }
private slots:
  void renderedInlineCodeCopiesExactly_data() {
      QTest::addColumn<QString>("contents");
      QTest::newRow("command") << "cool command to run in your terminal";
      QTest::newRow("metacharacters") << "printf '%s' \"$HOME\"; echo cats && true | cat %20";
      QTest::newRow("spaces-and-unicode") << QString("  echo 猫🙂é  ");
      QTest::newRow("literal-links") << "https://example.org/a?b=1&c=2 [[Beta]]";
  }
  void renderedInlineCodeCopiesExactly() {
      QFETCH(QString, contents);
      auto *outline = primary_->outline();
      codeRows(outline, "`" + contents + "` tail");
      const auto points = copyPoints(outline);
      QVERIFY(!points.isEmpty());
      QSignalSpy links(outline, &OutlineView::linkActivated),
          tabs(outline, &OutlineView::linkNewTabRequested),
          edits(outline, &OutlineView::editRequested);
      QApplication::clipboard()->setText("unchanged");
      QTest::mouseClick(outline->viewport(), Qt::MiddleButton, Qt::NoModifier,
                        points[points.size() / 2]);
      QCOMPARE(QApplication::clipboard()->text(), QString("unchanged"));
      for (const auto point : {points.first(), points[points.size() / 2], points.last()}) {
          QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, point);
          QCOMPARE(QApplication::clipboard()->text(), contents);
          if (QApplication::clipboard()->supportsSelection())  // X11: a middle click pastes it too (asked 2026-10-21)
              QCOMPARE(QApplication::clipboard()->text(QClipboard::Selection), contents);
          QCOMPARE(QToolTip::text(), QString("Copied"));
      }
      QCOMPARE(links.size(), 0);
      QCOMPARE(tabs.size(), 0);
      QCOMPARE(edits.size(), 0);
      QVERIFY(browser_.urls.isEmpty());
      QCOMPARE(tabs_->count(), 1);
      QVERIFY(!primary_->editing());
      QToolTip::hideText();
      // Neither the ordinary tail nor blank space inherits the copy action.
      QApplication::clipboard()->setText("keep");
      QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier,
                        QPoint(points.last().x() + 30, 101));
      QCOMPARE(QApplication::clipboard()->text(), QString("keep"));
      QCOMPARE(edits.size(), 1);
      QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier,
                        QPoint(outline->viewport()->width() - 4, 101));
      QCOMPARE(QApplication::clipboard()->text(), QString("keep"));
  }
  void multipleCodeSpansCopyTheirOwnContentsAndFencesStayPlain() {
      auto *outline = primary_->outline();
      codeRows(outline, "`first` between `second` tail");
      const auto points = copyPoints(outline);
      QVERIFY(!points.isEmpty());
      QSet<QString> seen;
      for (int i = 0; i < points.size(); i += 3) {
          QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, points[i]);
          seen.insert(QApplication::clipboard()->text());
      }
      QCOMPARE(seen, QSet<QString>({"first", "second"}));
      QToolTip::hideText();
      for (const QString &raw : {QString("```sh\nfirst\nsecond\n```"), QString("`unmatched")}) {
          codeRows(outline, raw);
          QVERIFY(copyPoints(outline, 90, 160).isEmpty());
          QApplication::clipboard()->setText("keep");
          QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier,
                            QPoint(std::max(72, outline->viewport()->width() / 2 - 390), 101));
          QCOMPARE(QApplication::clipboard()->text(), QString("keep"));
      }
  }
  void wrappedCodeCopiesTheWholeSpanInTheRightPane() {
      QTest::mouseClick(tabs_, Qt::RightButton, Qt::NoModifier, tabs_->tabRect(0).center());
      auto *outline = secondary_->outline();
      const QString contents = QString("echo 猫🙂 --option=value ").repeated(30);
      codeRows(outline, "`" + contents + "`");
      const auto points = copyPoints(outline, 90, 650);
      QVERIFY(!points.isEmpty());
      QVERIFY(points.last().y() > points.first().y() + 30);
      QSignalSpy edits(outline, &OutlineView::editRequested),
          links(outline, &OutlineView::linkActivated);
      QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, points.last());
      QCOMPARE(QApplication::clipboard()->text(), contents);
      QCOMPARE(edits.size(), 0);
      QCOMPARE(links.size(), 0);
      QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
      QVERIFY(!primary_->editing());
      QVERIFY(!secondary_->editing());
      QToolTip::hideText();
  }
  void editingFarFromFocusedLinkKeepsTheEditorInView_data() {
      QTest::addColumn<bool>("external");
      QTest::newRow("block-reference-only") << false;
      QTest::newRow("block-reference-and-browser") << true;
  }
  void editingFarFromFocusedLinkKeepsTheEditorInView() {
      QFETCH(bool, external);
      const auto blocks = engine_.blocks("pages/Alpha.md");
      readerFocusRepro(blocks, external);
  }
  void pagesMenuOpensViewsCopiesPinsAndShowsThePageFolder() {
      choosePageAction(*window_, "pages/Beta.md", "pageCopyReference");
      QCOMPARE(QApplication::clipboard()->text(), QString("[[Beta]]"));
      QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
      choosePageAction(*window_, "pages/Beta.md", "pageOpenTab");
      QCOMPARE(tabs_->count(), 2);
      QCOMPARE(tabs_->tabText(1), QString("Beta"));
      QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
      choosePageAction(*window_, "pages/Gamma.md", "pageOpenRight");
      QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
      QVERIFY(secondary_->isVisible());
      choosePageAction(*window_, "pages/Beta.md", "pagePin");
      window_->go({Location::Pinned, {}, {}});
      QVERIFY(primary_->outline()->rowCount() > 1);
      QPointer<QMenu> menu = openPageMenu(*window_, "pages/Beta.md");
      QVERIFY(menu);
      auto *unpin = menu->findChild<QAction *>("pagePin");
      QCOMPARE(unpin->text(), QString("Unpin"));
      QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(unpin).center());
      choosePageAction(*window_, "pages/Beta.md", "pageGraph");
      QCOMPARE(primary_->location().kind, Location::Graph);
      QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
      QDesktopServices::setUrlHandler("file", &browser_, "open");
      choosePageAction(*window_, "pages/Beta.md", "pageShowFolder");
      QDesktopServices::unsetUrlHandler("file");
      QCOMPARE(browser_.urls.size(), 1);
      QCOMPARE(browser_.urls[0], QUrl::fromLocalFile(graph_.filePath("pages")));
  }
  void referencesComeInWindowsAndUnlinkedMentionsOpenOnRequest() {
      // Sol's engine side (eb3f936): backlinks_page/has_more and unlinked_references.
      // Worked out by hand: 201 linking blocks on Visitor plus one on Other -> a
      // first window of 200 with more, 202 in all (the first run of this test
      // expected 201: the fixture's own Other link was forgotten); one plain
      // "Target" outside a link; "targets" is not the whole word; the block
      // that links is a backlink, never an unlinked mention.
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      auto put = [&graph](const QString &name, const QByteArray &bytes) {
          QFile file(graph.filePath("pages/" + name + ".md"));
          return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
      };
      QVERIFY(put("Target", "- subject\n"));
      QByteArray visitor;
      for (int i = 0; i < 201; ++i) visitor += QString("- [[Target]] %1\n").arg(i).toUtf8();
      QVERIFY(put("Visitor", visitor));
      QVERIFY(put("Other", "- Target mentioned\n- [[Target]] linked\n- targets plural\n"));
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Target.md", {}});
      window.show();
      QTest::qWait(20);
      auto *reader = window.findChild<Reader *>("primaryReader");
      auto *outline = reader->outline();
      auto section = [outline](const QString &prefix) {
          for (int i = 0; i < outline->rowCount(); ++i)
              if (outline->row(i).kind != RowKind::Block && outline->row(i).text.startsWith(prefix))
                  return outline->row(i).text;
          return QString();
      };
      auto control = [outline](const QString &href) {
          for (int i = 0; i < outline->rowCount(); ++i)
              if (outline->row(i).target == href) return true;
          return false;
      };
      auto shown = [outline](const QString &id) {
          for (int i = 0; i < outline->rowCount(); ++i)
              if (outline->row(i).kind == RowKind::Block && outline->row(i).id == id) return true;
          return false;
      };
      const auto other = engine.blocks("pages/Other.md");
      QCOMPARE(section("Linked references"), QString("Linked references · 200+"));
      QVERIFY(control("refs:more"));
      QCOMPARE(section("Unlinked references"), QString("Unlinked references ▸"));
      QVERIFY(control("refs:unlinked"));
      QVERIFY(shown(other[1].id));   // the linking block is a backlink
      QVERIFY(!shown(other[0].id));  // the plain mention waits for the section to open
      emit outline->linkActivated("refs:more");
      QCOMPARE(section("Linked references"), QString("Linked references · 202"));
      QVERIFY(!control("refs:more"));
      emit outline->linkActivated("refs:unlinked");
      QCOMPARE(section("Unlinked references"), QString("Unlinked references · 1 ▾"));
      QVERIFY(shown(other[0].id));
      QVERIFY(!shown(other[2].id));  // "targets" is another word
      emit outline->linkActivated("refs:unlinked");
      QCOMPARE(section("Unlinked references"), QString("Unlinked references ▸"));
      QVERIFY(!shown(other[0].id));
      // Another page starts over: one window, section closed.
      window.go({Location::PageView, "pages/Other.md", {}});
      QCOMPARE(section("Linked references"), QString("Linked references · 0"));
      window.go({Location::PageView, "pages/Target.md", {}});
      QCOMPARE(section("Linked references"), QString("Linked references · 200+"));
      QCOMPARE(section("Unlinked references"), QString("Unlinked references ▸"));
  }
  void optionsAndAdvancedSitSideBySideAndSplitTheRows() {
      // Asked 2026-10-27 (mockup A): the one "Advanced options…" button becomes
      // "Options…" | "Advanced…" in one row, and the spelling rows move to Options.
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      {
          QFile file(graph.filePath("pages/One.md"));
          QVERIFY(file.open(QIODevice::WriteOnly));
          file.write("- one\n");
      }
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/One.md", {}});
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      auto *options = window.findChild<QPushButton *>("options");
      auto *advanced = window.findChild<QPushButton *>("advancedOptions");
      auto *newGraph = window.findChild<QPushButton *>("newGraph");
      QVERIFY(options && advanced && newGraph);
      QCOMPARE(options->text(), QString("Options…"));
      QCOMPARE(advanced->text(), QString("Advanced…"));
      QVERIFY(!options->toolTip().isEmpty() && !advanced->toolTip().isEmpty());
      const QPoint o = options->mapTo(&window, QPoint()), a = advanced->mapTo(&window, QPoint());
      QCOMPARE(o.y(), a.y());                      // one row
      QVERIFY2(o.x() + options->width() <= a.x(),  // Options at the left, not overlapping
               qPrintable(QString("options %1+%2, advanced %3").arg(o.x()).arg(options->width()).arg(a.x())));
      QVERIFY(qAbs(options->width() - advanced->width()) <= 1);  // halves of the row
      QCOMPARE(options->height(), newGraph->height());
      // Together they span the column the buttons above them span.
      const QPoint n = newGraph->mapTo(&window, QPoint());
      QCOMPARE(o.x(), n.x());
      QCOMPARE(a.x() + advanced->width(), n.x() + newGraph->width());
      QVERIFY(o.y() > n.y());

      QTest::mouseClick(options, Qt::LeftButton);
      QPointer<OptionsDialog> dialog = window.findChild<OptionsDialog *>("options");
      QVERIFY(dialog && dialog->isVisible());
      for (const char *name : {"theme-dark", "theme-light", "theme-system"}) QVERIFY2(dialog->findChild<QRadioButton *>(name), name);
      QVERIFY(dialog->findChild<QRadioButton *>("theme-dark")->isChecked());
      QCOMPARE(dialog->findChild<QRadioButton *>("theme-system")->text(), QString("Follow the desktop"));
      QVERIFY(dialog->findChild<QFontComboBox *>("fontFamily"));
      QVERIFY(dialog->findChild<QDoubleSpinBox *>("fontSize"));
      QVERIFY(dialog->findChild<QSpinBox *>("columnWidth"));
      QVERIFY(dialog->findChild<QCheckBox *>("smoothScrolling"));
      QCOMPARE(dialog->findChild<QCheckBox *>("spellCheck")->text(), QString("Underline words the dictionary does not know"));
      QCOMPARE(dialog->findChild<QComboBox *>("spellKeyboard")->count(), 6);
      // The section names, top to bottom in the mockup's order.
      QStringList headings;
      QVector<std::pair<int, QString>> seen;
      for (auto *label : dialog->findChildren<QLabel *>())
          if (label->text() == label->text().toUpper() && label->text().size() > 3)
              seen.push_back({label->mapTo(dialog.data(), QPoint()).y(), label->text()});
      std::sort(seen.begin(), seen.end());
      for (const auto &[y, text] : seen) headings << text;
      QCOMPARE(headings, (QStringList{"THEME", "TEXT", "READING", "MATH", "SPELLING"}));
      // Advanced: opening it closes Options (one copy of the settings at a time) and it
      // no longer holds the spelling rows.
      QTest::mouseClick(advanced, Qt::LeftButton);
      QTRY_VERIFY(!dialog);
      auto *advancedDialog = window.findChild<AdvancedDialog *>("advancedOptions");
      QVERIFY(advancedDialog && advancedDialog->isVisible());
      QVERIFY(!advancedDialog->findChild<QCheckBox *>("spellCheck"));
      QVERIFY(!advancedDialog->findChild<QComboBox *>("spellKeyboard"));
      for (auto *label : advancedDialog->findChildren<QLabel *>()) QVERIFY2(label->text() != "Spelling", "a Spelling heading in Advanced");
      QVERIFY(advancedDialog->findChild<QCheckBox *>("outdentOnEnter"));
      QVERIFY(advancedDialog->findChild<QCheckBox *>("remoteImages"));
      QVERIFY(advancedDialog->findChild<QCheckBox *>("foldAccents"));
      advancedDialog->close();
  }
  void theThemeChoiceIsSavedAndSignalledOnce() {
      // Asked 2026-10-27: dark by default; Light and Follow the desktop beside it, saved
      // at once and handed to whoever rebuilds the window.
      QSettings(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline").remove("look/theme");
      {
          Settings fresh;
          fresh.load();
          QCOMPARE(fresh.theme, QString("dark"));
      }
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      Window window(engine, themeFromPalette(), Settings{});
      window.show();
      QSignalSpy spy(&window, &Window::themeChanged);
      window.openOptions();
      auto *dialog = window.findChild<OptionsDialog *>("options");
      QVERIFY(dialog);
      auto stored = [] { return QSettings(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline").value("look/theme").toString(); };
      dialog->findChild<QCheckBox *>("smoothScrolling")->click();  // another setting: no theme signal
      QCOMPARE(spy.count(), 0);
      dialog->findChild<QCheckBox *>("smoothScrolling")->click();
      dialog->findChild<QRadioButton *>("theme-light")->click();
      QCOMPARE(spy.count(), 1);
      QCOMPARE(spy.at(0).at(0).toString(), QString("light"));
      QCOMPARE(stored(), QString("light"));
      dialog->findChild<QRadioButton *>("theme-light")->click();  // already chosen: nothing
      QCOMPARE(spy.count(), 1);
      dialog->findChild<QRadioButton *>("theme-system")->click();
      QCOMPARE(spy.count(), 2);
      QCOMPARE(stored(), QString("system"));
      dialog->findChild<QRadioButton *>("theme-dark")->click();
      QCOMPARE(spy.count(), 3);
      QCOMPARE(spy.at(2).at(0).toString(), QString("dark"));
      QCOMPARE(stored(), QString("dark"));
      // A stored value outside the three reads as dark.
      QSettings(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline").setValue("look/theme", "sepia");
      Settings odd;
      odd.load();
      QCOMPARE(odd.theme, QString("dark"));
      QSettings(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline").remove("look/theme");
      dialog->close();
  }
  void thePaletteForEachThemeFollowsTheDesktopOnlyWhereItAgrees() {
      // Hand-made desktops: a light one (#f0f0f0 window, black text) and a dark one.
      QPalette light;
      light.setColor(QPalette::Window, QColor("#f0f0f0"));
      light.setColor(QPalette::Base, QColor("#ffffff"));
      light.setColor(QPalette::Text, QColor("#000000"));
      light.setColor(QPalette::Highlight, QColor("#308cc6"));
      QPalette dark;
      dark.setColor(QPalette::Window, QColor("#202020"));
      dark.setColor(QPalette::Base, QColor("#181818"));
      dark.setColor(QPalette::Text, QColor("#dddddd"));
      dark.setColor(QPalette::Highlight, QColor("#2a6fb0"));
      const QPalette darkOnLight = paletteForTheme("dark", light);
      QVERIFY2(darkOnLight.color(QPalette::Window).lightness() < 128, qPrintable(darkOnLight.color(QPalette::Window).name()));
      QVERIFY(darkOnLight.color(QPalette::Base).lightness() < 128);
      QVERIFY(darkOnLight.color(QPalette::Text).lightness() >= 128);
      const QPalette lightOnDark = paletteForTheme("light", dark);
      QVERIFY2(lightOnDark.color(QPalette::Window).lightness() >= 128, qPrintable(lightOnDark.color(QPalette::Window).name()));
      QVERIFY(lightOnDark.color(QPalette::Base).lightness() >= 128);
      QVERIFY(lightOnDark.color(QPalette::Text).lightness() < 128);
      QVERIFY(lightOnDark.color(QPalette::ButtonText).lightness() < 128);
      // Where the desktop already agrees, and for system, its palette comes back as is.
      QCOMPARE(paletteForTheme("dark", dark), dark);
      QCOMPARE(paletteForTheme("light", light), light);
      QCOMPARE(paletteForTheme("system", light), light);
      QCOMPARE(paletteForTheme("system", dark), dark);
      QCOMPARE(paletteForTheme("sepia", light).color(QPalette::Window), darkOnLight.color(QPalette::Window));
  }
  void aThemeRebuildKeepsTheGraphAndPageUnderTheNewPalette() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      for (const char *name : {"One", "Two"}) {
          QFile file(graph.filePath(QString("pages/%1.md").arg(name)));
          QVERIFY(file.open(QIODevice::WriteOnly));
          file.write("- text\n");
      }
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      const QPalette before = qApp->palette();
      const QString style = qApp->style()->name();
      auto restore = qScopeGuard([&] { applyTheme("system", before, style); });
      // setSourcePath records the graph in the (private) library; a later bare-start test
      // expects that library empty, so the record goes when this test ends.
      auto forget = qScopeGuard([&] { Library::forgetGraph({}, QFileInfo(graph.path()).canonicalFilePath()); Library::forgetGraph({}, graph.path()); });
      Window window(engine, themeFromPalette(), Settings{});
      window.setSourcePath(graph.path());
      window.setGeometry(40, 50, 1300, 760);
      window.go({Location::PageView, "pages/Two.md", {}});
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      const bool wasDark = themeFromPalette().surface.lightness() < 128;
      const QString other = wasDark ? "light" : "dark";
      std::unique_ptr<Window> fresh(window.rebuilt([&] { applyTheme(other, before, style); }));
      QVERIFY(fresh);
      QCOMPARE(fresh->location().kind, Location::PageView);
      QCOMPARE(fresh->location().key, QString("pages/Two.md"));
      QCOMPARE(fresh->geometry().size(), QSize(1300, 760));
      QCOMPARE(fresh->findChild<QLabel *>("graphName")->text(), window.findChild<QLabel *>("graphName")->text());
      // Built under the other palette: the new window's reading surface, as painted, is
      // on the other side of 128; the old window's Theme was fixed at construction.
      fresh->show();
      QVERIFY(QTest::qWaitForWindowExposed(fresh.get()));
      QTest::qWait(50);
      auto surface = [](Window *w) {
          const QImage shot = w->outline()->viewport()->grab().toImage();
          return shot.pixelColor(4, shot.height() - 4).lightness();
      };
      QVERIFY2((surface(fresh.get()) < 128) == !wasDark, qPrintable(QString::number(surface(fresh.get()))));
      // The Theme the widgets were built with (by value): the status line's muted colour
      // is the new palette's in the new window and the old one's in the old.
      const QString mutedNow = themeFromPalette().muted.name();
      QVERIFY2(fresh->findChild<QLabel *>("windowStatus")->styleSheet().contains(mutedNow),
               qPrintable(fresh->findChild<QLabel *>("windowStatus")->styleSheet()));
      QVERIFY(!window.findChild<QLabel *>("windowStatus")->styleSheet().contains(mutedNow));
  }
  void optionsTextRowsApplyToTheReaderLive() {
      // Size and column width from the dialog reach the open pane without a restart,
      // and are saved: 12 pt -> 15 pt, 860 px -> 640 px.
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      {
          QFile file(graph.filePath("pages/One.md"));
          QVERIFY(file.open(QIODevice::WriteOnly));
          file.write("- one\n");
      }
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      Window window(engine, themeFromPalette(), Settings{});
      window.go({Location::PageView, "pages/One.md", {}});
      window.show();
      QCOMPARE(window.outline()->documentFont().pointSizeF(), 12.0);
      QCOMPARE(window.outline()->columnWidth(), 860);
      window.openOptions();
      auto *dialog = window.findChild<OptionsDialog *>("options");
      QVERIFY(dialog);
      auto *size = dialog->findChild<QDoubleSpinBox *>("fontSize");
      auto *column = dialog->findChild<QSpinBox *>("columnWidth");
      QVERIFY(size && column);
      QCOMPARE(size->value(), 12.0);
      QCOMPARE(column->value(), 860);
      size->setValue(15);
      QCOMPARE(window.outline()->documentFont().pointSizeF(), 15.0);
      column->setValue(640);
      QCOMPARE(window.outline()->columnWidth(), 640);
      Settings saved;
      saved.load();
      QCOMPARE(saved.fontSize, 15.0);
      QCOMPARE(saved.columnWidth, 640);
      // Restore defaults puts both back, live too.
      dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::RestoreDefaults)->click();
      QCOMPARE(window.outline()->documentFont().pointSizeF(), 12.0);
      QCOMPARE(window.outline()->columnWidth(), 860);
      saved.load();
      QCOMPARE(saved.fontSize, 12.0);
      QCOMPARE(saved.columnWidth, 860);
      QCOMPARE(saved.theme, QString("dark"));
      dialog->close();
  }
  void advancedOptionsSwitchesApplyAndPersist() {
      // Asked 2026-10-22: a button under Reload files; four switches, each with its cost.
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      auto put = [&graph](const QString &name, const QByteArray &bytes) {
          QFile file(graph.filePath("pages/" + name + ".md"));
          return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
      };
      QVERIFY(put("Café", "- a town\n\t- child\n"));
      QVERIFY(put("Visitor", "- Cafe\n- Café\n"));
      QVERIFY(put("Pics", "- ![pic](https://example.invalid/a.png)\n"));
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      QVERIFY(engine.editable());
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Café.md", {}});
      window.show();
      QTest::qWait(20);
      auto *reader = window.findChild<Reader *>("primaryReader");
      auto *list = window.findChild<QListWidget *>("pageIndex");
      auto *search = window.findChild<QLineEdit *>("globalSearch");
      auto *button = window.findChild<QPushButton *>("advancedOptions");
      QVERIFY(reader && list && search && button);
      QTest::mouseClick(button, Qt::LeftButton);
      auto *dialog = window.findChild<QDialog *>("advancedOptions");
      QVERIFY(dialog && dialog->isVisible());
      auto *accents = dialog->findChild<QCheckBox *>("foldAccents");
      auto *folds = dialog->findChild<QCheckBox *>("foldsToFiles");
      auto *remote = dialog->findChild<QCheckBox *>("remoteImages");
      auto *trace = dialog->findChild<QCheckBox *>("traceTimings");
      auto *outdent = dialog->findChild<QCheckBox *>("outdentOnEnter");
      auto *snapshots = dialog->findChild<QSpinBox *>("recoverySnapshots");
      QVERIFY(accents && folds && remote && trace && outdent && snapshots);
      QVERIFY(outdent->isChecked());
      QCOMPARE(snapshots->value(), 200);
      // The count box is seven digits wide at the left, not the dialog's width, so the
      // wheel over the rest of that row scrolls the dialog (asked 2026-10-27).
      {
          auto *edit = snapshots->findChild<QLineEdit *>();
          QVERIFY(edit);
          QVERIFY2(edit->width() >= edit->fontMetrics().horizontalAdvance("0000000"),
                   qPrintable(QString("%1 px edit").arg(edit->width())));
          QVERIFY2(snapshots->width() < dialog->width() / 3,
                   qPrintable(QString("%1 px box in a %2 px dialog").arg(snapshots->width()).arg(dialog->width())));
          QCOMPARE(snapshots->mapTo(dialog, QPoint()).x(), outdent->mapTo(dialog, QPoint()).x());
      }
      // A partial typed count must not lower retention before Enter/focus-out.
      auto *countEdit = snapshots->findChild<QLineEdit *>();
      QVERIFY(countEdit);
      countEdit->setFocus();
      countEdit->selectAll();
      QTest::keyClicks(countEdit, "3");
      Settings pending;
      pending.load();
      QCOMPARE(pending.recoverySnapshots, 200);
      QTest::keyClick(countEdit, Qt::Key_Return);
      pending.load();
      QCOMPARE(pending.recoverySnapshots, 3);
      outdent->setChecked(false);
      snapshots->setValue(7);
      QVERIFY(accents->isChecked() && folds->isChecked() && remote->isChecked() && !trace->isChecked());
      // Every note shows all of its text: the dialog once opened too short and clipped
      // each to a line and a half (owner's desktop, 2026-10-22).
      for (const char *name : {"remoteImagesNote", "foldsToFilesNote", "foldAccentsNote", "traceTimingsNote", "outdentOnEnterNote", "recoverySnapshotsNote"}) {
          auto *note = dialog->findChild<QLabel *>(name);
          QVERIFY2(note, name);
          const QRect text = note->fontMetrics().boundingRect(
              QRect(0, 0, note->width() - note->contentsMargins().left(), 0), Qt::TextWordWrap, note->text());
          QVERIFY2(note->height() >= text.height() + note->contentsMargins().bottom(),
                   qPrintable(QString("%1: %2 px for %3 px of text").arg(name).arg(note->height()).arg(text.height())));
      }
      // The open reference section re-renders immediately when its accent policy changes.
      emit reader->outline()->linkActivated("refs:unlinked");
      auto mentions = [reader] {
          int count = 0;
          for (int i=0; i<reader->outline()->rowCount(); ++i) {
              const auto &row = reader->outline()->row(i);
              if (row.kind == RowKind::Block && row.page == "pages/Visitor.md") ++count;
          }
          return count;
      };
      QCOMPARE(mentions(),2);
      accents->setChecked(false);
      QCOMPARE(mentions(),1);
      accents->setChecked(true);
      QCOMPARE(mentions(),2);
      // Accents: the page filter follows the switch at once.
      search->setText("Cafe");
      QCOMPARE(list->count(), 1);
      accents->setChecked(false);
      QCOMPARE(list->count(), 0);
      accents->setChecked(true);
      QCOMPARE(list->count(), 1);
      search->clear();
      // Folds to files: block rows of an origin page stop being source folds.
      auto sourceFolds = [reader] {
          int n = 0;
          for (int i = 0; i < reader->outline()->rowCount(); ++i)
              if (reader->outline()->row(i).kind == RowKind::Block && reader->outline()->row(i).sourceFold) ++n;
          return n;
      };
      QCOMPARE(sourceFolds(), 2);
      folds->setChecked(false);
      QCOMPARE(sourceFolds(), 0);
      // Remote images: off, a remote image row counts no image (and fetches nothing).
      remote->setChecked(false);
      window.go({Location::PageView, "pages/Pics.md", {}});
      int images = 0;
      for (int i = 0; i < reader->outline()->rowCount(); ++i) images += reader->outline()->row(i).images;
      QCOMPARE(images, 0);
      // Timings: the Trace switch.
      QVERIFY(!Trace::enabled());
      trace->setChecked(true);
      QVERIFY(Trace::enabled());
      // Persisted on every change; Restore defaults puts all four back.
      Settings saved;
      saved.load();
      QVERIFY(!saved.foldsToFiles && !saved.remoteImages && saved.traceTimings && saved.foldAccents);
      QVERIFY(!saved.outdentOnEnter);
      QCOMPARE(saved.recoverySnapshots,7);
      QTest::mouseClick(dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::RestoreDefaults), Qt::LeftButton);
      QVERIFY(folds->isChecked() && remote->isChecked() && !trace->isChecked() && outdent->isChecked());
      QCOMPARE(snapshots->value(),200);
      QVERIFY(!Trace::enabled());
      saved.load();
      QVERIFY(saved.foldsToFiles && saved.remoteImages && !saved.traceTimings);
      QCOMPARE(sourceFolds(), 1);  // Pics: one block row, a source fold again (first run expected 0)
      window.go({Location::PageView, "pages/Café.md", {}});
      QCOMPARE(sourceFolds(), 2);
      dialog->close();
  }
  // The optimistic fold (asked 2026-11-30): while a collapsed:: write is in flight on a
  // big page, folds().pending shows the toggle at once. It must win over the file's
  // collapsed:: default on a source row, both ways, yet still yield to an ancestor that
  // navigation force-revealed. Dropping the pending check in FoldState::folded fails here.
  void pendingFoldWinsOverTheSourceDefault() {
      FoldState f;
      f.sourceDefaults = true;
      const QString key = QStringLiteral("block-1");  // no U+001F separator: a source row
      QVERIFY(!f.folded(key, false));  // file says open
      QVERIFY(f.folded(key, true));    // file says collapsed
      f.pending[key] = true;
      QVERIFY(f.folded(key, false));   // in-flight collapse shows over an open file default
      f.pending[key] = false;
      QVERIFY(!f.folded(key, true));   // in-flight open shows over a collapsed file default
      f.revealed.insert(key);
      f.pending[key] = true;
      QVERIFY(!f.folded(key, true));   // a force-revealed ancestor still wins
      f.revealed.remove(key);
      f.pending.remove(key);
      QVERIFY(f.folded(key, true));    // cleared: back to the file default
  }
  // Asked 2026-11-30: once folding is fast, a quick second click on a bullet lands
  // inside Qt's double-click window and arrives as a MouseButtonDblClick, not a
  // second press. Without a double-click handler the toggle is dropped. This sends a
  // real double-click on a bullet and checks the fold still fires; it fails if the
  // mouseDoubleClickEvent override is removed.
  void aDoubleClickOnABulletStillTogglesTheFold() {
      QTemporaryDir root;
      QVERIFY(QDir(root.path()).mkpath("pages"));
      QFile file(root.filePath("pages/A.md"));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("- Parent\n\t- Child\n");
      file.close();
      auto restore = qScopeGuard([&] { QString e; engine_.open(graph_.path(), &e); });
      QString error;
      QVERIFY2(engine_.open(root.path(), &error), qPrintable(error));
      auto window = std::make_unique<Window>(engine_, themeFromPalette(), Settings{});
      window->resize(1000, 600);
      window->go({Location::PageView, "pages/A.md", {}});
      window->show();
      QVERIFY(QTest::qWaitForWindowExposed(window.get()));
      auto *reader = window->findChild<Reader *>("primaryReader");
      QVERIFY(reader);
      auto *outline = reader->outline();
      auto *viewport = outline->viewport();
      QTest::qWait(30);
      // The first bullet from the top is the foldable Parent's.
      QPoint bullet(-1, -1);
      for (int y = 0; y < viewport->height() && bullet.x() < 0; y += 2)
          for (int x = 0; x < viewport->width(); x += 2) {
              int row = -1;
              bool isBullet = false;
              outline->anchorAt(QPoint(x, y), &row, &isBullet);
              if (isBullet && row >= 0 && outline->row(row).kind == RowKind::Block) {
                  bullet = QPoint(x, y);
                  break;
              }
          }
      QVERIFY2(bullet.x() >= 0, "no bullet pixel found on the Parent row");
      QSignalSpy folds(outline, &OutlineView::foldToggled);
      QMouseEvent dbl(QEvent::MouseButtonDblClick, bullet, viewport->mapToGlobal(bullet),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(viewport, &dbl);
      QCOMPARE(folds.count(), 1);
  }
  void renameUsesActualSourcePreservesAliasesAndRefusesCollisions() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      QFile original(graph.filePath("pages/Old.md"));
      QVERIFY(original.open(QIODevice::WriteOnly));
      original.write("\xEF\xBB\xBFtitle:: Old\r\ncustom:: keep\r\n- body\r\n");
      original.close();
      QFile linked(graph.filePath("pages/Links.md"));
      QVERIFY(linked.open(QIODevice::WriteOnly));
      linked.write("- [[Old]]\n");
      linked.close();
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Old.md", {}});
      window.show();
      QTest::qWait(20);
      auto *reader = window.findChild<Reader *>("primaryReader");
      emit reader->outline()->editRequested(engine.blocks("pages/Old.md")[0].id, -1);
      auto *edit = reader->findChild<QPlainTextEdit *>("blockText");
      QVERIFY(edit);
      edit->moveCursor(QTextCursor::Start);
      edit->insertPlainText("local ");
      QTimer::singleShot(20, &window, [&window] {
          auto *dialog = window.findChild<QInputDialog *>("renamePageDialog");
          QVERIFY(dialog);
          dialog->setTextValue("New, Name");
          dialog->accept();
      });
      choosePageAction(window, "pages/Old.md", "pageRename");
      QVERIFY2(error.isEmpty(), qPrintable(error));
      QCOMPARE(engine.page("pages/Old.md").title, QString("New, Name"));
      QCOMPARE(engine.resolvePage("Old"), QString("pages/Old.md"));
      QCOMPARE(engine.resolvePage("New, Name"), QString("pages/Old.md"));
      QCOMPARE(engine.backlinks("New, Name").size(), 1);
      auto *tabs = window.findChild<TabBar *>();
      QCOMPARE(tabs->tabText(0), QString("New, Name"));
      QVERIFY(original.open(QIODevice::ReadOnly));
      QCOMPARE(
          original.readAll(),
          QByteArray("\xEF\xBB\xBF"
                     "alias:: [[Old]]\r\ntitle:: New, Name\r\ncustom:: keep\r\n- local body\r\n"));
      original.close();
      QVERIFY(!reader->editing());
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      window.raise();
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
      reader->focusSurface();
      QTest::keyClick(reader->outline(), Qt::Key_Z, Qt::ControlModifier);
      QTRY_VERIFY(reader->editing());
      QCOMPARE(reader->findChild<QPlainTextEdit *>("blockText")->toPlainText(), QString("body"));
      QVERIFY(reader->finishEditing());
      QVERIFY(original.open(QIODevice::ReadOnly));
      QCOMPARE(original.readAll(),
               QByteArray("\xEF\xBB\xBF"
                          "alias:: [[Old]]\r\ntitle:: New, Name\r\ncustom:: keep\r\n- body\r\n"));
      original.close();
      QVERIFY(!engine.renamePage("pages/Old.md", "Links", &error));
      QVERIFY(error.contains("already"));
      QVERIFY(!QFile::exists(graph.filePath("pages/New, Name.md")));
      Engine reopened;
      QVERIFY(reopened.open(graph.path(), &error));
      QCOMPARE(reopened.resolvePage("Old"), QString("pages/Old.md"));
  }
  void trashKeepsRecoverableFileIncomingLinksAndPageHistory() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      QFile original(graph.filePath("pages/Old.md"));
      QVERIFY(original.open(QIODevice::WriteOnly));
      original.write("- distinctive trash contents\n");
      original.close();
      QFile links(graph.filePath("pages/Links.md"));
      QVERIFY(links.open(QIODevice::WriteOnly));
      links.write("- [[Old]]\n");
      links.close();
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Links.md", {}});
      window.go({Location::PageView, "pages/Old.md", {}});
      window.show();
      QTest::qWait(20);
      auto *editingReader = window.findChild<Reader *>("primaryReader");
      emit editingReader->outline()->editRequested(engine.blocks("pages/Old.md")[0].id,
                                                   -1);
      auto *edit = editingReader->findChild<QPlainTextEdit *>("blockText");
      QVERIFY(edit);
      edit->moveCursor(QTextCursor::Start);
      edit->insertPlainText("unsaved ");
      choosePageAction(window, "pages/Old.md", "pageOpenRight");
      choosePageAction(window, "pages/Old.md", "pageTrash");
      QVERIFY(!QFile::exists(graph.filePath("pages/Old.md")));
      QCOMPARE(engine.pageCount(), 1);
      QVERIFY(engine.resolvePage("Old").isEmpty());
      QCOMPARE(engine.backlinks("Old").size(), 1);
      auto *primary = window.findChild<Reader *>("primaryReader");
      auto *right = window.findChild<Reader *>("secondaryReader");
      QCOMPARE(primary->location().kind, Location::EmptyPage);
      QCOMPARE(primary->location().key, QString("Old"));
      QCOMPARE(right->location().kind, Location::EmptyPage);
      primary->back();
      QCOMPARE(primary->location().key, QString("pages/Links.md"));
      primary->forward();
      QCOMPARE(primary->location().kind, Location::EmptyPage);
      // Since 0.7.89 Trash is the graph's own logseq/.recycle folder (Logseq's, so the
      // rsync carries it) with a lifecycle record beside it; the unsaved draft is synced
      // into the file first, so the recycled copy holds it.
      QFile recycled(graph.filePath("logseq/.recycle/pages_Old.md"));
      QVERIFY(recycled.open(QIODevice::ReadOnly));
      QCOMPARE(recycled.readAll(), QByteArray("- unsaved distinctive trash contents\n"));
      QFile record(graph.filePath("logseq/.leyline/lifecycle/pages_Old.md.json"));
      QVERIFY(record.open(QIODevice::ReadOnly));
      QVERIFY(record.readAll().contains("\"state\":\"deleted\""));
      QString destination;
      QVERIFY(engine.trashPage("pages/Links.md", &error, &destination));
      // The engine reports the destination under the root as the platform spelled it when
      // the graph was opened: on Windows a backslashed root joined to "logseq/.recycle/...",
      // which Windows opens as readily as the all-forward form (the QFile below is the
      // check that matters). Only this test reads the value; compare it in Qt's spelling.
      QCOMPARE(QDir::fromNativeSeparators(destination), graph.filePath("logseq/.recycle/pages_Links.md"));
      QFile moved(destination);
      QVERIFY(moved.open(QIODevice::ReadOnly));
      QCOMPARE(moved.readAll(), QByteArray("- [[Old]]\n"));
      Engine empty;
      QVERIFY2(empty.open(graph.path(), &error), qPrintable(error));
      QCOMPARE(empty.pageCount(), 0);
  }
  void deletionsTravelAsRecordsAndAChangedCopyIsTheUsersCall() {
      // Asked 2026-11-04: a page deleted here must go away on the other machines, over a
      // no-delete, newest-wins rsync. The engine writes logseq/.leyline/lifecycle/<path>.json
      // and moves the file to logseq/.recycle; a copy the rsync brings back unchanged (same
      // bytes, or older than the record) is recycled again on reload; a copy with newer
      // changes stays, is announced, and the page menu offers Keep. Bytes by hand.
      QTemporaryDir graph;
      QDir().mkpath(graph.filePath("pages"));
      QDir().mkpath(graph.filePath("assets"));
      auto put = [&](const QString &rel, const QByteArray &bytes, qint64 ageSeconds = 0) {
          QFile f(graph.filePath(rel));
          QVERIFY(f.open(QIODevice::WriteOnly));
          QVERIFY(f.write(bytes) == bytes.size());
          f.close();
          if (ageSeconds) {
              QVERIFY(f.open(QIODevice::ReadWrite));
              QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-ageSeconds), QFileDevice::FileModificationTime));
          }
      };
      auto bytes = [&](const QString &rel) {
          QFile f(graph.filePath(rel));
          return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
      };
      put("pages/A.md", "- Alpha\n![r](../assets/r.png)\n");
      put("pages/B.md", "- Beta\n");
      put("assets/r.png", "PNGr");
      put("assets/u.png", "PNGu");
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.setSourcePath(graph.path());
      window.show();
      QTest::qWait(20);
      auto *status = window.findChild<QLabel *>("windowStatus");
      QVERIFY(status);
      choosePageAction(window, "pages/A.md", "pageTrash");
      QVERIFY(!QFile::exists(graph.filePath("pages/A.md")));
      QCOMPARE(bytes("logseq/.recycle/pages_A.md"), QByteArray("- Alpha\n![r](../assets/r.png)\n"));
      QVERIFY(bytes("logseq/.leyline/lifecycle/pages_A.md.json").contains("\"state\":\"deleted\""));
      QCOMPARE(engine.pageCount(), 1);
      // The rsync brings the old copy back (same bytes, an hour older than the record).
      put("pages/A.md", "- Alpha\n![r](../assets/r.png)\n", 3600);
      QVERIFY(window.reloadFiles());  // Reload files, as Ctrl+R does
      QTRY_VERIFY2(status->text().contains("were moved to the recycle folder"), qPrintable(status->text()));
      QVERIFY(!QFile::exists(graph.filePath("pages/A.md")));
      QCOMPARE(engine.pageCount(), 1);
      QCOMPARE(QDir(graph.filePath("logseq/.recycle")).entryList(QDir::Files).size(), 1);  // no duplicate
      // An offline edit: newer than the record and different. Kept, announced, decided by hand.
      QTest::qWait(1100);  // the record's second must be behind this file's mtime
      put("pages/A.md", "- Alpha edited offline\n![r](../assets/r.png)\n");
      QVERIFY(window.reloadFiles());  // Reload files, as Ctrl+R does
      QTRY_COMPARE(engine.pageCount(), 2);
      QVERIFY(QFile::exists(graph.filePath("pages/A.md")));
      QVERIFY2(status->text().contains("changed here"), qPrintable(status->text()));
      window.go({Location::PageView, "pages/A.md", {}});
      auto *primary = window.findChild<Reader *>("primaryReader");
      QTRY_VERIFY(primary->outline()->warning().contains("Deleted on"));
      choosePageAction(window, "pages/A.md", "pageKeep");
      QVERIFY(bytes("logseq/.leyline/lifecycle/pages_A.md.json").contains("\"state\":\"live\""));
      QVERIFY(window.reloadFiles());  // Reload files, as Ctrl+R does
      QTRY_COMPARE(engine.pageCount(), 2);
      QCOMPARE(bytes("pages/A.md"), QByteArray("- Alpha edited offline\n![r](../assets/r.png)\n"));
      window.go({Location::PageView, "pages/A.md", {}});
      QTRY_VERIFY(primary->outline()->warning().isEmpty());
      // The recycle dialog: B goes to the recycle folder and comes back; the unused asset
      // is the one no page mentions, and ticking it moves it there too.
      choosePageAction(window, "pages/B.md", "pageTrash");
      QVERIFY(!QFile::exists(graph.filePath("pages/B.md")));
      choosePageAction(window, "pages/A.md", "recycleDialog");
      RecycleDialog *dialog = nullptr;
      QTRY_VERIFY((dialog = window.findChild<RecycleDialog *>("recycleDialog")));
      auto *recycledList = dialog->findChild<QListWidget *>("recycledList");
      auto *assetsList = dialog->findChild<QListWidget *>("unusedAssetsList");
      QCOMPARE(recycledList->count(), 1);
      QCOMPARE(recycledList->item(0)->text(), QString("pages/B.md"));
      QCOMPARE(assetsList->count(), 1);
      QCOMPARE(assetsList->item(0)->text(), QString("assets/u.png"));
      recycledList->item(0)->setSelected(true);
      QTest::mouseClick(dialog->findChild<QPushButton *>("restoreRecycled"), Qt::LeftButton);
      QTRY_COMPARE(bytes("pages/B.md"), QByteArray("- Beta\n"));
      QTRY_VERIFY(bytes("logseq/.leyline/lifecycle/pages_B.md.json").contains("\"state\":\"live\""));
      QTRY_COMPARE(engine.pageCount(), 2);
      assetsList->item(0)->setCheckState(Qt::Checked);
      QTest::mouseClick(dialog->findChild<QPushButton *>("recycleAssets"), Qt::LeftButton);
      QTRY_VERIFY(!QFile::exists(graph.filePath("assets/u.png")));
      QCOMPARE(bytes("logseq/.recycle/assets_u.png"), QByteArray("PNGu"));
      QVERIFY(QFile::exists(graph.filePath("assets/r.png")));
      dialog->close();
      // setSourcePath remembered this graph (settings and library): the bare-start chooser
      // test later in this suite wants an empty library, as the Trash test above leaves it.
      Settings::rememberSource({});
      Library::forgetGraph({}, graph.path());
  }
  void whiteboardsShowAsReadOnlyPagesOfTheirCards() {
      // Asked 2026-11-04: Logseq whiteboards indexed and shown as pages; the layout stays
      // Logseq's. A board in the owner's shape (two portals side by side, a label below,
      // a line that has no card) reads top-down, left-right: Alpha, Beta, Friends, then the
      // count of shapes without a card. Its cards are embeds, so Alpha lists the board under
      // its references; the board itself refuses editing, renaming and Trash.
      QTemporaryDir graph;
      QDir().mkpath(graph.filePath("pages"));
      QDir().mkpath(graph.filePath("whiteboards"));
      auto put = [&](const QString &rel, const QByteArray &bytes) {
          QFile f(graph.filePath(rel));
          QVERIFY(f.open(QIODevice::WriteOnly));
          QVERIFY(f.write(bytes) == bytes.size());
      };
      put("pages/Alpha.md", "- Alpha's first block\n");
      put("pages/Beta.md", "- Beta's first block\n");
      put("whiteboards/Quest List.edn",
          "{:blocks (\n"
          "{:block/properties {:ls-type :whiteboard-shape :logseq.tldraw.shape {:blockType \"P\" :type \"logseq-portal\" :pageId \"Beta\" :point [480 64] :size [448 300] :id \"s2\" :index 1}}}\n"
          "{:block/properties {:ls-type :whiteboard-shape :logseq.tldraw.shape {:blockType \"P\" :type \"logseq-portal\" :pageId \"Alpha\" :point [0 64] :size [448 722] :id \"s1\" :index 0}}}\n"
          "{:block/properties {:ls-type :whiteboard-shape :logseq.tldraw.shape {:type \"text\" :text \"Friends\" :point [0 856] :size [100 30] :id \"s3\" :index 2}}}\n"
          "{:block/properties {:ls-type :whiteboard-shape :logseq.tldraw.shape {:type \"line\" :point [0 0] :size [10 10] :id \"s4\" :index 3}}})\n"
          ":pages ({:block/uuid #uuid \"68e9b176-3244-4af8-af74-e03e3142be3d\" :block/properties {:ls-type :whiteboard-page} :block/type \"whiteboard\" :block/name \"quest list\" :block/original-name \"Quest List\"})}\n");
      Engine engine;
      QString error;
      QVERIFY2(engine.open(graph.path(), &error), qPrintable(error));
      const PageInfo board = engine.page("whiteboards/Quest List.edn");
      QVERIFY(board.whiteboard);
      QCOMPARE(board.title, QString("Quest List"));
      QCOMPARE(engine.pageCount(), 3);
      QCOMPARE(engine.resolvePage("Quest List"), QString("whiteboards/Quest List.edn"));
      const auto blocks = engine.blocks("whiteboards/Quest List.edn");
      QCOMPARE(blocks.size(), 4);
      QCOMPARE(blocks[0].text, QString("{{embed [[Alpha]]}}"));
      QCOMPARE(blocks[1].text, QString("{{embed [[Beta]]}}"));
      QCOMPARE(blocks[2].text, QString("Friends"));
      QVERIFY2(blocks[3].text.startsWith("1 shape"), qPrintable(blocks[3].text));
      QCOMPARE(engine.backlinks("Alpha").size(), 1);
      QCOMPARE(engine.backlinks("Alpha")[0].page, QString("whiteboards/Quest List.edn"));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.show();
      QTest::qWait(20);
      auto *index = window.findChild<QListWidget *>("pageIndex");
      QStringList shown;
      for (int i = 0; i < index->count(); ++i) shown << index->item(i)->text();
      QVERIFY2(shown.contains(QString::fromUtf8("▦ Quest List")), qPrintable(shown.join(" | ")));
      window.go({Location::PageView, "whiteboards/Quest List.edn", {}});
      auto *primary = window.findChild<Reader *>("primaryReader");
      QString rendered;
      QTRY_VERIFY([&] {
          rendered.clear();
          for (const Row &r : primary->outline()->rows())
              if (r.doc) rendered += r.doc->toPlainText() + "\n";
          return rendered.contains("Alpha's first block") && rendered.contains("Beta's first block");
      }());
      QVERIFY2(rendered.indexOf("Alpha's first block") < rendered.indexOf("Beta's first block"), qPrintable(rendered));
      QVERIFY2(rendered.indexOf("Beta's first block") < rendered.indexOf("Friends"), qPrintable(rendered));
      // The board's own blocks refuse an editor; the embedded page's blocks are the way in.
      emit primary->outline()->editRequested(blocks[2].id, 0);
      QTRY_VERIFY2(primary->outline()->warning().contains("laid out in Logseq"), qPrintable(primary->outline()->warning()));
      QPointer<QMenu> menu = openPageMenu(window, "whiteboards/Quest List.edn");
      QVERIFY(menu);
      QVERIFY(!menu->findChild<QAction *>("pageRename")->isEnabled());
      QVERIFY(!menu->findChild<QAction *>("pageTrash")->isEnabled());
      QVERIFY(menu->findChild<QAction *>("pageCopyReference")->isEnabled());
      menu->close();
  }
  void ambiguousPageLinksReportAnErrorWithoutOpeningABlankPage() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      for (const auto &name : {"A", "B"}) {
          QFile file(graph.filePath(QString("pages/%1.md").arg(name)));
          QVERIFY(file.open(QIODevice::WriteOnly));
          file.write("alias:: Shared\n- text\n");
      }
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.go({Location::PageView, "pages/A.md", {}});
      auto *reader = window.findChild<Reader *>("primaryReader");
      QSignalSpy messages(reader, &Reader::warning);
      emit reader->outline()->linkActivated("page:Shared");
      QCOMPARE(reader->location().key, QString("pages/A.md"));
      QCOMPARE(messages.size(), 1);
      QVERIFY(messages[0][0].toString().contains("More than one"));
  }
  void unwrittenTagLinksOpenNamedEmptyPagesWithBacklinksTabsAndHistory() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      QFile file(graph.filePath("pages/Source.md"));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("- #[[Harbin Wester]]\n");
      file.close();
      QFile blank(graph.filePath("pages/Blank.md"));
      QVERIFY(blank.open(QIODevice::WriteOnly));
      blank.close();
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Source.md", {}});
      window.show();
      QTest::qWait(30);
      auto *reader = window.findChild<Reader *>("primaryReader");
      auto *tabs = window.findChild<TabBar *>();
      auto *viewport = reader->outline()->viewport();
      QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier,
                        QPoint(std::max(72, viewport->width() / 2 - 390), 101));
      QCOMPARE(reader->location().kind, Location::EmptyPage);
      QCOMPARE(reader->location().key, QString("Harbin Wester"));
      QCOMPARE(tabs->tabText(0), QString("Harbin Wester"));
      QVERIFY(reader->outline()->rowCount() >=
              4); // title, references, source page and source block
      QVERIFY(!QFile::exists(graph.filePath("pages/Harbin Wester.md")));
      QVERIFY(!QFile::exists(graph.filePath("logseq/leyline.id")));
      reader->back();
      QCOMPARE(reader->location().key, QString("pages/Source.md"));
      QTest::qWait(20); // The delegate builds link hitboxes during painting.
      QTest::mouseClick(viewport, Qt::MiddleButton, Qt::NoModifier,
                        QPoint(std::max(72, viewport->width() / 2 - 390), 101));
      QCOMPARE(tabs->count(), 2);
      QCOMPARE(tabs->tabText(1), QString("Harbin Wester"));
      QTest::mouseClick(tabs, Qt::RightButton, Qt::NoModifier, tabs->tabRect(1).center());
      auto *right = window.findChild<Reader *>("secondaryReader");
      QVERIFY(right->isVisible());
      QCOMPARE(right->location().kind, Location::EmptyPage);
      emit reader->outline()->linkActivated("page:Blank");
      QCOMPARE(reader->location().kind, Location::PageView);
      QCOMPARE(reader->location().key, QString("pages/Blank.md"));
  }
  void unwrittenPageCanCreateAndEditItsFirstBlock() {
      QTemporaryDir graph;
      QVERIFY(QDir().mkpath(graph.filePath("pages")));
      QFile source(graph.filePath("pages/Source.md"));
      QVERIFY(source.open(QIODevice::WriteOnly));
      source.write("- #Elias\n");
      source.close();
      Engine engine;
      QString error;
      QVERIFY(engine.open(graph.path(), &error));
      Window window(engine, themeFromPalette(), Settings{});
      window.resize(1400, 800);
      window.go({Location::PageView, "pages/Source.md", {}});
      window.show();
      window.raise();
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
      auto *reader = window.findChild<Reader *>("primaryReader");
      emit reader->outline()->linkActivated("page:Elias");
      QCOMPARE(reader->location().kind, Location::EmptyPage);
      const QString path = graph.filePath("pages/Elias.md");
      QVERIFY(!QFile::exists(path));
      auto *add = reader->findChild<QPushButton *>("addFirstBlock");
      QVERIFY(add);
      QVERIFY(add->isVisible());
      QTest::mouseClick(add, Qt::LeftButton);
      QCOMPARE(reader->location().kind, Location::PageView);
      QCOMPARE(reader->location().key, QString("pages/Elias.md"));
      QVERIFY(!add->isVisible());
      auto *edit = reader->findChild<QPlainTextEdit *>("blockText");
      QVERIFY(edit);
      QVERIFY(edit->hasFocus());
      QTest::keyClicks(edit, "a new note");
      QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
      const auto pageBytes = [&] {
          QFile page(path);
          return page.open(QIODevice::ReadOnly) ? page.readAll() : QByteArray{};
      };
      QTRY_COMPARE_WITH_TIMEOUT(pageBytes(), QByteArray("- a new note\n"), 5000);
      QCOMPARE(engine.blocks("pages/Elias.md").size(), 1);
  }
    void pageNamesFollowWindowsFileNameRules() {
        // Decided 2026-10-20: titles follow the Windows rules on every platform.
        QSignalSpy messages(primary_, &Reader::warning);
        primary_->go({Location::EmptyPage, "Cataclysm: Dark Days Ahead", {}});
        auto *add = primary_->findChild<QPushButton *>("addFirstBlock");
        QVERIFY(add && add->isVisible());
        QTest::mouseClick(add, Qt::LeftButton);
        QCOMPARE(messages.count(), 1);
        QVERIFY(messages.first().first().toString().contains("cannot contain"));
        QCOMPARE(primary_->location().kind, Location::EmptyPage);
        QVERIFY(!QFile::exists(graph_.filePath("pages/Cataclysm: Dark Days Ahead.md")));
        QString error;
        QVERIFY(!engine_.renamePage("pages/Alpha.md", "Alpha: renamed", &error));
        QVERIFY2(error.contains("cannot contain"), qPrintable(error));
        QVERIFY(!engine_.renamePage("pages/Alpha.md", "CON", &error));
        QVERIFY2(error.contains("reserved"), qPrintable(error));
        QVERIFY(QFile::exists(graph_.filePath("pages/Alpha.md")));
        QCOMPARE(engine_.resolvePage("Alpha"), QString("pages/Alpha.md"));
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
    }
    void createGraphMakesAFolderBothProgramsAccept() {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        QString error;
        const QString path = createGraph(parent.path(), "Campaign Notes", &error);
        QVERIFY2(!path.isEmpty(), qPrintable(error));
        QCOMPARE(QFileInfo(path).fileName(), QString("Campaign Notes"));
        for (const char *sub : {"pages", "journals", "logseq"})
            QVERIFY2(QFileInfo(QDir(path).filePath(sub)).isDir(), sub);
        // The config carries Logseq's default formats, spelled out; Leyline reads them back.
        const JournalFormat format = JournalFormat::read(path);
        QCOMPARE(format.title, QString("MMM do, yyyy"));
        QCOMPARE(format.fileName, QString("yyyy_MM_dd"));
        QFile config(QDir(path).filePath("logseq/config.edn"));
        QVERIFY(config.open(QIODevice::ReadOnly));
        const QString edn = QString::fromUtf8(config.readAll());
        QVERIFY(edn.startsWith("{:meta/version 1"));
        QVERIFY(edn.contains(":preferred-format :markdown"));
        QVERIFY(edn.endsWith("}\n"));
        // The engine opens it as an empty graph.
        Engine engine;
        QVERIFY2(engine.open(path, &error), qPrintable(error));
        QCOMPARE(engine.pageCount(), 0);
        // Refusals: the file-name rules, a path separator, an occupied folder, a missing parent.
        QVERIFY(createGraph(parent.path(), "Bad: name", &error).isEmpty());
        QVERIFY2(error.contains(':'), qPrintable(error));
        QVERIFY(!QFileInfo(QDir(parent.path()).filePath("Bad: name")).exists());
        QVERIFY(createGraph(parent.path(), "a/b", &error).isEmpty());
        QVERIFY(createGraph(parent.path(), "Campaign Notes", &error).isEmpty());
        QVERIFY2(error.contains("not empty"), qPrintable(error));
        QVERIFY(createGraph(parent.path() + "/missing", "x", &error).isEmpty());
        QVERIFY(createGraph(parent.path(), "   ", &error).isEmpty());
        // An existing empty folder is fine (a user made it first).
        QVERIFY(QDir(parent.path()).mkdir("Empty"));
        QVERIFY2(!createGraph(parent.path(), "Empty", &error).isEmpty(), qPrintable(error));
    }
    void theDefaultGraphFolderIsOutsideControlledFolderAccessOnWindows() {
        // Asked 2026-11-01: Documents is a protected folder there; the profile root is not.
#ifdef Q_OS_WIN
        QCOMPARE(defaultGraphParent(), QDir::toNativeSeparators(QDir::homePath() + "/Leyline"));
        for (const char *protectedName : {"Documents", "Pictures", "Music", "Videos", "Favorites"})
            QVERIFY(!defaultGraphParent().contains(QLatin1String(protectedName)));
#else
        QVERIFY(defaultGraphParent().startsWith(QDir::homePath()));
#endif
        // Creating into the default location makes it when it is missing (the home of
        // the test is private, so the default is a fresh path there).
        const QString home = QDir::homePath();
        QVERIFY(!home.isEmpty());
    }
    void aFolderThatRefusesWritesIsExplainedInTheFormAndTheChooser() {
        // Asked 2026-11-01: a Windows 10 laptop's Documents under Controlled folder access
        // answered every open with a bare "Access is denied (os error 5)". The form says
        // so as soon as such a folder is chosen (a write probe), and the chooser explains
        // the engine's refusal instead of echoing it.
#ifdef Q_OS_WIN
        QSKIP("needs a deny-write ACL; checked by hand on the guest with icacls");
#endif
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const QString locked = QDir(parent.path()).filePath("locked");
        QVERIFY(QDir().mkpath(locked + "/pages"));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        if (QFileInfo(locked).isWritable()) QSKIP("permissions do not bind this user (root?)");
        auto restore = qScopeGuard([&] {
            QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });
        QCOMPARE(writeProbe(parent.path()), QString());
        QVERIFY(!writeProbe(locked).isEmpty());
        QVERIFY(isRefusedWrite("Permission denied (os error 13)"));
        QVERIFY(isRefusedWrite("Access is denied. (os error 5)"));
        QVERIFY(!isRefusedWrite("Not a regular Markdown file: A.md"));
        NewGraphForm form;
        form.setLocation(parent.path());
        QCOMPARE(form.findChild<QLabel *>("graphError")->text(), QString());
        form.setLocation(locked);
        const QString formText = form.findChild<QLabel *>("graphError")->text();
        QVERIFY2(formText.startsWith("Leyline cannot write in " + locked), qPrintable(formText));
        // Creating into it: createGraph probes the parent and explains instead of "Could not create".
        form.setName("Fine");
        QCOMPARE(form.create(), QString());
        QVERIFY2(form.findChild<QLabel *>("graphError")->text().startsWith("Leyline cannot write in " + locked),
                 qPrintable(form.findChild<QLabel *>("graphError")->text()));
        QVERIFY(!QFileInfo(locked + "/Fine").exists());
        // The chooser explains the engine's own refusal the same way (an open reads only,
        // so the engine's wording is fed in as the editor would report it).
        QString error;
        QVERIFY(createGraph(locked, "Fine", &error).isEmpty());
        QVERIFY2(error.startsWith("Leyline cannot write in " + locked), qPrintable(error));
        QVERIFY(isRefusedWrite(error));  // the explanation still reads as a refusal downstream
    }
    void newGraphFromTheChooserIsTheWizardFromNameAndFolder() {
        // New graph… (mockup C, picked 2026-10-27): the setup wizard without its Welcome
        // page. Next on Ready creates the folder; a refused name keeps the page, with why.
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        Engine engine;
        SetupWizard wizard([&engine](const QString &path) {
            QString error;
            return engine.open(path, &error) ? QString() : error;
        }, false);
        wizard.show();
        QCOMPARE(wizard.currentPage()->title(), QString("Name and folder"));
        QVERIFY(!wizard.button(QWizard::BackButton)->isEnabled());
        QVERIFY(!wizard.button(QWizard::NextButton)->isEnabled());  // no name yet
        QCOMPARE(wizard.currentPage()->pixmap(QWizard::WatermarkPixmap).deviceIndependentSize().width(), 170.0);
        wizard.setLocation(parent.path());
        wizard.setName("Bad: name");
        QVERIFY(wizard.button(QWizard::NextButton)->isEnabled());
        wizard.next();
        QCOMPARE(wizard.currentPage()->title(), QString("Ready to create the graph"));
        const QString summary = wizard.findChild<QLabel *>("wizardSummary")->text();
        QVERIFY2(summary.contains(QDir(parent.path()).filePath("Bad: name")), qPrintable(summary));
        wizard.next();
        QCOMPARE(wizard.currentPage()->title(), QString("Ready to create the graph"));
        QVERIFY(!wizard.findChild<QLabel *>("wizardError")->text().isEmpty());
        QVERIFY(!QFileInfo(QDir(parent.path()).filePath("Bad: name")).exists());
        QCOMPARE(wizard.result(), int(QDialog::Rejected));
        wizard.back();
        wizard.setName("Fine");
        wizard.next();
        QVERIFY(wizard.findChild<QLabel *>("wizardError")->text().isEmpty());  // a fresh Ready page
        wizard.next();
        QCOMPARE(wizard.currentPage()->title(), QString("Completing the Leyline Setup Wizard"));
        const QString made = QFileInfo(QDir(parent.path()).filePath("Fine")).canonicalFilePath();
        QVERIFY(!made.isEmpty());
        QVERIFY(!wizard.button(QWizard::BackButton)->isEnabled());  // the folder exists now
        QVERIFY(wizard.button(QWizard::FinishButton)->isVisible());
        const QString finish = wizard.findChild<QLabel *>("wizardFinish")->text();
        // The label shows the folder as the platform writes it (backslashes on Windows).
        QVERIFY2(finish.contains("Fine") && finish.contains(QDir::toNativeSeparators(parent.path())), qPrintable(finish));
        QCOMPARE(engine.path(), made);  // opened before Finish
        QCOMPARE(wizard.result(), int(QDialog::Rejected));
        QTest::mouseClick(wizard.button(QWizard::FinishButton), Qt::LeftButton);
        QCOMPARE(wizard.result(), int(QDialog::Accepted));
        QCOMPARE(wizard.path(), made);
        for (const char *sub : {"pages", "journals", "logseq/config.edn"})
            QVERIFY2(QFileInfo::exists(QDir(made).filePath(sub)), sub);
    }
    // A disposable graph folder with the given pages and journals, for the chooser.
    static QString makeGraph(const QString &parent, const QString &name, int pages, int journals) {
        QDir root(QDir(parent).filePath(name));
        if (!root.mkpath("pages") || !root.mkpath("journals")) return {};
        for (int i = 0; i < pages; ++i) {
            QFile file(root.filePath(QString("pages/P%1.md").arg(i)));
            if (!file.open(QIODevice::WriteOnly) || file.write("- text\n") != 7) return {};
        }
        for (int i = 0; i < journals; ++i) {
            QFile file(root.filePath(QString("journals/2026_10_%1.md").arg(10 + i)));
            if (!file.open(QIODevice::WriteOnly) || file.write("- day\n") != 6) return {};
        }
        return QFileInfo(root.path()).canonicalFilePath();
    }
    static QStringList rowTexts(QListWidget *list, int row) {
        QStringList texts;
        if (QWidget *widget = list->itemWidget(list->item(row)))
            for (auto *label : widget->findChildren<QLabel *>()) texts << label->text();
        return texts;
    }
    void chooserListsGraphsNewestSelectedAndEnterOpensIt() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString db = dir.filePath("library.sqlite");
        const QString older = makeGraph(dir.path(), "Older", 3, 1);
        const QString newer = makeGraph(dir.path(), "Newer", 2, 4);
        QVERIFY(QDir(dir.path()).mkdir("Bare"));  // no pages or journals: the engine refuses it
        const QString empty = QFileInfo(dir.filePath("Bare")).canonicalFilePath();
        const QString gone = makeGraph(dir.path(), "Gone", 1, 0);
        QVERIFY(!older.isEmpty() && !newer.isEmpty() && !empty.isEmpty() && !gone.isEmpty());
        const QDateTime now = QDateTime::currentDateTime();
        Library::rememberGraph(db, empty, 0, 0, now.addDays(-30));
        Library::rememberGraph(db, older, 3, 1, now.addDays(-1));
        Library::rememberGraph(db, newer, 2, 4, now.addSecs(-60));
        Library::rememberGraph(db, gone, 1, 0, now);  // the newest, but its folder goes
        QVERIFY(QDir(gone).removeRecursively());
        Engine engine;
        auto tryOpen = [&engine](const QString &path) {
            QString error;
            return engine.open(path, &error) ? QString() : error;
        };
        {
            GraphChooser chooser(Library::graphs(db), {}, tryOpen);
            chooser.show();
            auto *list = chooser.findChild<QListWidget *>("chooserGraphs");
            QVERIFY(list);
            QCOMPARE(list->count(), 4);
            QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), gone);
            QVERIFY(!(list->item(0)->flags() & Qt::ItemIsEnabled));
            QVERIFY2(rowTexts(list, 0).join('|').contains("folder is gone"), qPrintable(rowTexts(list, 0).join('|')));
            QCOMPARE(rowTexts(list, 1).value(0), QString("Newer"));
            QVERIFY2(rowTexts(list, 1).value(1).endsWith("Newer · 2 pages · 4 journals"), qPrintable(rowTexts(list, 1).join('|')));
            QCOMPARE(rowTexts(list, 1).value(2), QString("today"));
            QVERIFY2(rowTexts(list, 2).value(1).endsWith("Older · 3 pages · 1 journal"), qPrintable(rowTexts(list, 2).join('|')));
            QCOMPARE(rowTexts(list, 2).value(2), QString("yesterday"));
            // The newest graph that is still there is selected; Up cannot reach the gone row.
            QCOMPARE(list->currentRow(), 1);
            QTest::keyClick(list, Qt::Key_Up);
            QCOMPARE(list->currentRow(), 1);
            QTest::keyClick(list, Qt::Key_Down);
            QCOMPARE(list->currentRow(), 2);
            QTest::keyClick(list, Qt::Key_Up);
            QCOMPARE(list->currentRow(), 1);
            QTest::keyClick(list, Qt::Key_Return);
            QCOMPARE(chooser.result(), int(QDialog::Accepted));
            QCOMPARE(chooser.path(), newer);
            QCOMPARE(engine.path(), newer);
            QCOMPARE(engine.pageCount(), 6);
        }
        {
            // The graph the last session had open is preselected; a graph that fails to
            // open says why in the dialog, which stays.
            GraphChooser chooser(Library::graphs(db), empty, tryOpen);
            chooser.show();
            auto *list = chooser.findChild<QListWidget *>("chooserGraphs");
            QCOMPARE(list->currentRow(), 3);
            QTest::keyClick(list, Qt::Key_Return);
            QVERIFY(chooser.isVisible());
            QCOMPARE(chooser.result(), int(QDialog::Rejected));
            QVERIFY(chooser.path().isEmpty());
            QVERIFY2(chooser.findChild<QLabel *>("chooserMessage")->text().contains("No pages, journals or whiteboards"),
                     qPrintable(chooser.findChild<QLabel *>("chooserMessage")->text()));
            // A double-click on a row, through the row's own widget as a pointer would:
            // press and release, then the second press arrives as the double-click.
            QWidget *row = list->itemWidget(list->item(2));
            QTest::mouseClick(row, Qt::LeftButton);
            QCOMPARE(chooser.result(), int(QDialog::Rejected));  // one click only selects
            QCOMPARE(list->currentRow(), 2);
            QTest::mouseDClick(row, Qt::LeftButton);
            QCOMPARE(chooser.result(), int(QDialog::Accepted));
            QCOMPARE(chooser.path(), older);
        }
        {
            GraphChooser chooser(Library::graphs(db), {}, tryOpen);
            chooser.show();
            chooser.activateWindow();  // not the fixture window, whose Escape closes Find
            QVERIFY(QTest::qWaitForWindowActive(&chooser));
            QTest::keyClick(chooser.findChild<QListWidget *>("chooserGraphs"), Qt::Key_Escape);
            QVERIFY(!chooser.isVisible());
            QCOMPARE(chooser.result(), int(QDialog::Rejected));  // Quit
        }
    }
    void chooserForgetsAGraphOnRequestAndTheLibraryDropsItsRecord() {
        // Asked 2026-10-27 after the real list showed a stale scratch graph: a row can be
        // forgotten; the record goes, the folder stays, the selection lands on a live row.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString db = dir.filePath("library.sqlite");
        const QString older = makeGraph(dir.path(), "Older", 3, 1);
        const QString newer = makeGraph(dir.path(), "Newer", 2, 4);
        const QDateTime now = QDateTime::currentDateTime();
        Library::rememberGraph(db, older, 3, 1, now.addDays(-1));
        Library::rememberGraph(db, newer, 2, 4, now);
        Engine engine;
        GraphChooser chooser(Library::graphs(db), {}, [](const QString &) { return QString(); });
        QSignalSpy forgotten(&chooser, &GraphChooser::forgotten);
        connect(&chooser, &GraphChooser::forgotten, [&db](const QString &path) { Library::forgetGraph(db, path); });
        chooser.show();
        auto *list = chooser.findChild<QListWidget *>("chooserGraphs");
        QVERIFY(list);
        QCOMPARE(list->count(), 2);
        list->setCurrentRow(0);  // Newer, the selected one
        chooser.forgetSelected();
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->currentRow(), 0);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), older);
        QCOMPARE(forgotten.count(), 1);
        QCOMPARE(forgotten.first().first().toString(), newer);
        const auto left = Library::graphs(db);
        QCOMPARE(left.size(), 1);
        QCOMPARE(left.first().path, older);
        QVERIFY(QFileInfo(newer).isDir());  // the folder is not touched
    }
    void firstRunWizardWelcomesThenOpensAnExistingFolderOrCreatesOne() {
        // The first run (no graph remembered) starts at Welcome, in the era's voice. "Open
        // a Logseq folder I already have" makes Next the folder dialog: cancelled, nothing;
        // a folder the engine refuses, the reason and the page stays; a graph, done.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString existing = makeGraph(dir.path(), "Existing", 2, 1);
        QVERIFY(!existing.isEmpty());
        QVERIFY(QDir(dir.path()).mkdir("Bare"));
        Engine engine;
        auto tryOpen = [&engine](const QString &path) {
            QString error;
            return engine.open(path, &error) ? QString() : error;
        };
        {
            SetupWizard wizard(tryOpen, true);
            wizard.show();
            QCOMPARE(wizard.currentPage()->title(), QString("Welcome to the Leyline Setup Wizard"));
            const QString welcome = wizard.findChild<QLabel *>("wizardWelcome")->text();
            QVERIFY2(welcome.contains("Leyline has no demo graph."), qPrintable(welcome));
            QVERIFY(wizard.findChild<QRadioButton *>("wizardCreate")->isChecked());
            QVERIFY(!wizard.button(QWizard::BackButton)->isEnabled());
            QCOMPARE(wizard.button(QWizard::NextButton)->text(), QString("&Next >"));
            QCOMPARE(wizard.currentPage()->pixmap(QWizard::WatermarkPixmap).deviceIndependentSize().height(), 336.0);
            wizard.findChild<QRadioButton *>("wizardOpen")->setChecked(true);
            QCOMPARE(wizard.button(QWizard::NextButton)->text(), QString("&Open…"));
            int asked = 0;
            wizard.setFolderPicker([&] {
                ++asked;
                return asked == 1 ? QString() : asked == 2 ? dir.filePath("Bare") : existing;
            });
            wizard.next();  // the folder dialog cancelled
            QCOMPARE(wizard.currentId(), 0);
            QVERIFY(wizard.findChild<QLabel *>("wizardMessage")->text().isEmpty());
            wizard.next();  // a folder with nothing in it
            QCOMPARE(wizard.currentId(), 0);
            QCOMPARE(wizard.result(), int(QDialog::Rejected));
            const QString message = wizard.findChild<QLabel *>("wizardMessage")->text();
            QVERIFY2(message.contains("No pages, journals or whiteboards"), qPrintable(message));
            wizard.next();  // the real graph: opened, and the wizard is done
            QCOMPARE(asked, 3);
            QCOMPARE(wizard.result(), int(QDialog::Accepted));
            QCOMPARE(wizard.path(), existing);
            QCOMPARE(engine.path(), existing);
        }
        {
            SetupWizard wizard(tryOpen, true);
            wizard.show();
            wizard.next();  // Create a new graph, the default
            QCOMPARE(wizard.currentPage()->title(), QString("Name and folder"));
            QVERIFY(wizard.button(QWizard::BackButton)->isEnabled());
            QVERIFY(!wizard.button(QWizard::NextButton)->isEnabled());
            auto *name = wizard.findChild<QLineEdit *>("graphName");
            QCOMPARE(wizard.focusWidget(), name);  // the window need not be active on a bare display
            wizard.setLocation(dir.path());
            QTest::keyClicks(name, "Campaign");
            QVERIFY(wizard.button(QWizard::NextButton)->isEnabled());
            QTest::keyClick(name, Qt::Key_Return);  // Enter is Next
            QCOMPARE(wizard.currentPage()->title(), QString("Ready to create the graph"));
            QCOMPARE(wizard.button(QWizard::CommitButton)->text(), QString("&Next >"));
            QTest::mouseClick(wizard.button(QWizard::CommitButton), Qt::LeftButton);
            QCOMPARE(wizard.currentPage()->title(), QString("Completing the Leyline Setup Wizard"));
            const QString made = QFileInfo(QDir(dir.path()).filePath("Campaign")).canonicalFilePath();
            QVERIFY(!made.isEmpty());
            QCOMPARE(engine.path(), made);
            QTest::mouseClick(wizard.button(QWizard::FinishButton), Qt::LeftButton);
            QCOMPARE(wizard.result(), int(QDialog::Accepted));
            QCOMPARE(wizard.path(), made);
            for (const char *sub : {"pages", "journals", "logseq/config.edn"})
                QVERIFY2(QFileInfo::exists(QDir(made).filePath(sub)), sub);
        }
    }
    void bareStartShowsTheChooserAndSourceBypassesIt() {
        // The program itself. With no arguments it shows the chooser even though a
        // graph is remembered (asked 2026-10-27); --screenshot captures the chooser,
        // which is the chooser's size, not the window's. --source skips it.
        Settings::rememberSource(graph_.path());
        Settings settings;
        settings.load();
        QCOMPARE(settings.lastSource, graph_.path());
        QString exe = QCoreApplication::applicationDirPath() + "/leyline-qt";
#ifdef Q_OS_WIN
        exe += ".exe";
#endif
        QVERIFY2(QFileInfo(exe).isExecutable(), qPrintable(exe));
        QTemporaryDir out;
        auto run = [&](const QStringList &arguments, const QString &png) {
            QProcess process;
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("QT_QPA_PLATFORM", "offscreen");
            process.setProcessEnvironment(env);
            process.start(exe, arguments + QStringList{"--screenshot", png, "--size", "900x600"});
            if (!process.waitForFinished(20000)) {
                process.kill();
                process.waitForFinished();
                return QString("did not exit");
            }
            if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
                return QString::fromUtf8(process.readAllStandardError());
            return QString();
        };
        const QString first = out.filePath("first.png"), bare = out.filePath("bare.png"), direct = out.filePath("direct.png");
        // No graph in the library yet: the setup wizard, its banner at the top left
        // (blue over red by a margin); the chooser is neutral grey there.
#ifdef Q_OS_WIN
        QSKIP("the child exe reads the real profile on Windows (no XDG override), so its library is not empty");
#endif
        QString failure = run({}, first);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const QImage wizard(first);
        QCOMPARE(wizard.width(), 640);
        QVERIFY(wizard.height() > 420);  // the banner column sets its height
        const QColor corner = wizard.pixelColor(40, 40);
        QVERIFY2(corner.blue() > corner.red() + 20, qPrintable(corner.name()));
        Library::rememberGraph({}, graph_.path(), 1, 1);  // the private library of this test
        failure = run({}, bare);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(QImage(bare).size(), QSize(640, 420));
        const QColor grey = QImage(bare).pixelColor(40, 40);
        QCOMPARE(grey.blue(), grey.red());
        failure = run({"--source", graph_.path()}, direct);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(QImage(direct).size(), QSize(900, 600));
    }
    void initTestCase() {
        // Private XDG directories and QSettings path: set in main(), before the application.
        QVERIFY(graph_.isValid());
        QVERIFY(QDir(graph_.path()).mkdir("pages"));
        for (const QString name : {"Alpha", "Beta", "Gamma"}) {
            QFile file(graph_.filePath("pages/" + name + ".md"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QByteArray text = "- [[Beta]]\n- [[Gamma]]\n";
            for (int i = 0; i < 80; ++i)
                text += "- " + name.toUtf8() + " paragraph " + QByteArray::number(i) + " findable\n";
            QCOMPARE(file.write(text), text.size());
        }
        QString error;
        QVERIFY2(engine_.open(graph_.path(), &error), qPrintable(error));
    }
    void init() {
        browser_.urls.clear();
        for (const auto *scheme : {"https", "http", "mailto"})
            QDesktopServices::setUrlHandler(scheme, &browser_, "open");
        Theme theme = themeFromPalette();
        window_ = std::make_unique<Window>(engine_, theme, Settings{});
        window_->resize(1400, 800);
        window_->go({Location::PageView, "pages/Alpha.md", {}});
        window_->show();
        tabs_ = window_->findChild<TabBar *>("pageTabs");
        primary_ = window_->findChild<Reader *>("primaryReader");
        secondary_ = window_->findChild<Reader *>("secondaryReader");
        QVERIFY(tabs_ && primary_ && secondary_);
        QTest::qWait(20);
        const QString artifacts = qEnvironmentVariable("LEYLINE_TEST_ARTIFACT_DIR");
        if (!artifacts.isEmpty())
            window_->grab().save(QDir(artifacts).filePath(QString::fromLatin1(QTest::currentTestFunction()) + ".png"));
    }
    void cleanup() {
        window_.reset();
        for (const auto *scheme : {"https", "http", "mailto"}) QDesktopServices::unsetUrlHandler(scheme);
    }

    void leftDragReordersTabsAndTheRightPaneMarkerFollows() {
        // Asked 2026-10-20. Alpha in tab 0 (primary), Beta in tab 1 with the right
        // pane. Drag Alpha past Beta: ids and titles swap, the current tab is
        // still Alpha, the marker follows Beta to index 0, and both panes keep
        // their pages.
        emit primary_->newTabRequested({Location::PageView, "pages/Beta.md", {}});
        QCOMPARE(tabs_->count(), 2);
        QTest::mouseClick(tabs_, Qt::LeftButton, Qt::NoModifier, tabs_->tabRect(0).center());
        QCOMPARE(tabs_->tabText(0), QString("Alpha"));
        QCOMPARE(tabs_->tabText(1), QString("Beta"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        const int alpha = tabs_->tabData(0).toInt();
        const int beta = tabs_->tabData(1).toInt();
        QTest::mouseClick(tabs_, Qt::RightButton, Qt::NoModifier, tabs_->tabRect(1).center());
        QVERIFY(secondary_->isVisible());
        QCOMPARE(tabs_->secondary(), 1);
        QCOMPARE(tabs_->currentIndex(), 0);
        const QPoint from = tabs_->tabRect(0).center();
        const QPoint to = tabs_->tabRect(1).center() + QPoint(tabs_->tabRect(1).width() / 2, 0);
        QTest::mousePress(tabs_, Qt::LeftButton, Qt::NoModifier, from);
        for (int x = from.x(); x <= to.x(); x += 4)
            QTest::mouseMove(tabs_, QPoint(x, from.y()));
        QTest::mouseRelease(tabs_, Qt::LeftButton, Qt::NoModifier, to);
        QCOMPARE(tabs_->tabText(0), QString("Beta"));
        QCOMPARE(tabs_->tabText(1), QString("Alpha"));
        QCOMPARE(tabs_->tabData(0).toInt(), beta);
        QCOMPARE(tabs_->tabData(1).toInt(), alpha);
        QCOMPARE(tabs_->currentIndex(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(tabs_->secondary(), 0);
        // Dragging a tab that is not current must not make it current (asked
        // 2026-10-20): drag Beta back past Alpha and the primary stays Alpha
        // throughout; only a click selects.
        const QPoint betaFrom = tabs_->tabRect(0).center();
        const QPoint betaTo = tabs_->tabRect(1).center() + QPoint(tabs_->tabRect(1).width() / 2, 0);
        // Not even a select-then-restore flicker: the selection never changes.
        QSignalSpy selections(tabs_, &QTabBar::currentChanged);
        QTest::mousePress(tabs_, Qt::LeftButton, Qt::NoModifier, betaFrom);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(tabs_->currentIndex(), 1);
        QCOMPARE(selections.count(), 0);
        for (int x = betaFrom.x(); x <= betaTo.x(); x += 4) {
            QTest::mouseMove(tabs_, QPoint(x, betaFrom.y()));
            QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        }
        QTest::mouseRelease(tabs_, Qt::LeftButton, Qt::NoModifier, betaTo);
        QCOMPARE(tabs_->tabText(0), QString("Alpha"));
        QCOMPARE(tabs_->tabText(1), QString("Beta"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(tabs_->currentIndex(), 0);
        QCOMPARE(tabs_->secondary(), 1);
        // QTabBar re-emits currentChanged when Alpha's index shifts under the
        // drag; that is still Alpha, never Beta.
        for (const auto &arguments : selections)
            QCOMPARE(tabs_->tabData(arguments.at(0).toInt()).toInt(), alpha);
        // A plain click selects on release.
        QTest::mouseClick(tabs_, Qt::LeftButton, Qt::NoModifier, tabs_->tabRect(1).center());
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(tabs_->currentIndex(), 1);
        // Middle-click still closes the tab under the pointer.
        QTest::mouseClick(tabs_, Qt::MiddleButton, Qt::NoModifier, tabs_->tabRect(1).center());
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(tabs_->tabText(0), QString("Alpha"));
        QVERIFY(!secondary_->isVisible());
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void journalTitlesFollowTheGraphsLogseqConfig() {
        // Logseq's own default when config.edn says nothing: "MMM do, yyyy".
        const JournalFormat defaults;
        QCOMPARE(defaults.titleFor("2026_10_04"), QString("Oct 4th, 2026"));
        QCOMPARE(defaults.titleFor("Scratch"), QString("Scratch"));
        QCOMPARE(defaults.fileStem(QDate(2026, 1, 2)), QString("2026_01_02"));
        QCOMPARE(JournalFormat::format(QDate(2026, 10, 4), "EEE do, MMM yyyy"), QString("Sun 4th, Oct 2026"));
        QCOMPARE(JournalFormat::format(QDate(2026, 3, 1), "EEEE, MMMM d, yyyy"),
                 QString("Sunday, March 1, 2026"));
        QCOMPARE(JournalFormat::format(QDate(2026, 10, 20), "yyyy-MM-dd"), QString("2026-10-20"));
        QCOMPARE(JournalFormat::format(QDate(2026, 1, 2), "dd/MM/yy"), QString("02/01/26"));
        QStringList ordinals;  // worked out by hand: the teens take th
        for (int day : {1, 2, 3, 4, 11, 12, 13, 21, 22, 23, 31})
            ordinals << JournalFormat::format(QDate(2026, 1, day), "do");
        QCOMPARE(ordinals, QStringList({"1st", "2nd", "3rd", "4th", "11th", "12th", "13th", "21st",
                                        "22nd", "23rd", "31st"}));
        // Parsing is the inverse, and refuses a stem laid out another way.
        QCOMPARE(JournalFormat::parse("2026-10-04", "yyyy-MM-dd"), QDate(2026, 10, 4));
        QCOMPARE(JournalFormat::parse("Oct 4th, 2026", "MMM do, yyyy"), QDate(2026, 10, 4));
        QCOMPARE(JournalFormat::parse("Sunday, March 1, 2026", "EEEE, MMMM d, yyyy"), QDate(2026, 3, 1));
        QVERIFY(!JournalFormat::parse("2026_10_04", "yyyy-MM-dd").isValid());
        QVERIFY(!JournalFormat::parse("2026-10-04x", "yyyy-MM-dd").isValid());
        // config.edn as Logseq ships it: a commented example above the live key.
        const QString edn = ";; :journal/page-title-format \"EEE do, MMM yyyy\"\n{:meta/version 1\n"
                            " :feature/enable-journals? true ; trailing comment with \"quotes\"\n"
                            " :journal/page-title-format \"yyyy-MM-dd\"\n"
                            " :journal/file-name-format \"yyyy-MM-dd\"}\n";
        QCOMPARE(JournalFormat::ednString(edn, ":journal/page-title-format"), QString("yyyy-MM-dd"));
        QCOMPARE(JournalFormat::ednString(edn, ":journal/file-name-format"), QString("yyyy-MM-dd"));
        QCOMPARE(JournalFormat::ednString(edn, ":journals-directory"), QString());
        // Through the engine: the graph's own config names its journals.
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("logseq") && QDir(root.path()).mkpath("journals"));
        for (const auto &f : QList<QPair<QString, QByteArray>>{
                 {"logseq/config.edn", edn.toUtf8()}, {"journals/2026-10-19.md", "- Rainy\n"}}) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        Engine engine;
        QString error;
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        QCOMPARE(engine.journal().title, QString("yyyy-MM-dd"));
        const PageInfo page = engine.page("journals/2026-10-19.md");
        QVERIFY2(page.journal, qPrintable("engine title: " + page.title));
        QCOMPARE(pageTitle(engine, page), QString("2026-10-19"));
    }
    void embedsShowTheTargetInACardAndTablesLayOutAsTables() {
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages"));
        const QString beast = "11111111-1111-4111-8111-111111111111";
        const QList<QPair<QString, QByteArray>> files = {
            {"pages/B.md", "- Beast\n  id:: " + beast.toUtf8() + "\n\t- Claws\n\t- Bite\n- Other\n"},
            {"pages/A.md", "- Host:\n\t- {{embed ((" + beast.toUtf8() + "))}}\n- {{embed [[B]]}}\n"
                           "- {{embed ((22222222-2222-4222-8222-222222222222))}}\n"},
            {"pages/C.md", "- {{embed [[C]]}}\n"},
            {"pages/T.md", "- ||\n  | **AC**: 12 |\n  | **HP**: 5 (2d4) |\n"
                           "- | Name | Score |\n  |---|---|\n  | Ann | 3 |\n"}};
        for (const auto &f : files) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        Engine engine;
        QString error;
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        // Block embed: the target and its children, one indent in, on their own page.
        const auto all = pageRows(engine, engine.page("pages/A.md"), FoldState{}, {});
        std::vector<const Row *> rows;  // the outline without the page title and the references section
        for (const auto &r : all)
            if (r.kind == RowKind::Block || (r.kind == RowKind::Group && !r.embed.isEmpty()))
                rows.push_back(&r);
        QStringList shape;
        for (const auto *row : rows)
            shape << QString("%1:%2:%3%4")
                         .arg(row->depth)
                         .arg(row->kind == RowKind::Group ? "group " + row->text : (row->embedding ? "embed" : row->page.mid(6, 1)))
                         .arg(row->embed.isEmpty() ? "" : "card")
                         .arg(row->embedding && !row->text.isEmpty() ? " " + row->text : "");
        QCOMPARE(shape, QStringList({"0:A:", "1:embed:", "2:B:card", "3:B:card", "3:B:card",
                                     "0:embed:", "1:group B:card", "1:B:card", "2:B:card", "2:B:card", "1:B:card",
                                     "0:embed: Embedded block not found"}));
        QCOMPARE(rows[2]->id, beast);
        QCOMPARE(rows[2]->embed, rows[1]->id);
        QCOMPARE(rows[6]->embed, rows[5]->id);
        // A page embedding itself stops at the loop instead of recursing.
        auto loop = pageRows(engine, engine.page("pages/C.md"), FoldState{}, {});
        int loops = 0;  // once in the outline, once more in the linked references
        for (const auto &r : loop) loops += r.embedding && r.text.contains("loops");
        QVERIFY(loops >= 1);
        QVERIFY2(loop.size() < 12, qPrintable(QString::number(loop.size())));
        // Tables: one row per line, the empty "||" header and the |---| rule dropped.
        OutlineView outline(themeFromPalette());
        outline.resize(700, 500);
        outline.setRows(pageRows(engine, engine.page("pages/T.md"), FoldState{}, {}));
        outline.show();
        QTest::qWait(60);
        auto tableOf = [&](int block) -> QTextTable * {
            int row = 0;  // skip the title row
            while (row < outline.rowCount() && outline.row(row).kind != RowKind::Block) ++row;
            const Row &r = outline.row(row + block);
            if (!r.doc) return nullptr;
            for (auto *frame : r.doc->rootFrame()->childFrames())
                if (auto *table = qobject_cast<QTextTable *>(frame)) return table;
            return nullptr;
        };
        auto cellText = [](QTextTable *table, int row, int col) {
            const auto cell = table->cellAt(row, col);
            QTextCursor cursor = cell.firstCursorPosition();
            cursor.setPosition(cell.lastCursorPosition().position(), QTextCursor::KeepAnchor);
            return cursor.selectedText();
        };
        QTextTable *stats = tableOf(0);
        QVERIFY(stats);
        QCOMPARE(stats->rows(), 2);
        QCOMPARE(stats->columns(), 1);
        QCOMPARE(cellText(stats, 0, 0), QString("AC: 12"));
        QCOMPARE(cellText(stats, 1, 0), QString("HP: 5 (2d4)"));
        QVERIFY(stats->cellAt(0, 0).firstCursorPosition().charFormat().fontWeight() >= QFont::Bold ||
                stats->cellAt(0, 0).firstCursorPosition().block().begin().fragment().charFormat().fontWeight() >= QFont::Bold);
        QTextTable *scores = tableOf(1);
        QVERIFY(scores);
        QCOMPARE(scores->rows(), 2);
        QCOMPARE(scores->columns(), 2);
        QCOMPARE(cellText(scores, 0, 0), QString("Name"));
        QCOMPARE(cellText(scores, 0, 1), QString("Score"));
        QCOMPARE(cellText(scores, 1, 0), QString("Ann"));
        QCOMPARE(cellText(scores, 1, 1), QString("3"));
        QVERIFY(scores->cellAt(0, 0).firstCursorPosition().block().begin().fragment().charFormat().fontWeight() >= QFont::Bold);
        QVERIFY(scores->cellAt(1, 0).firstCursorPosition().block().begin().fragment().charFormat().fontWeight() < QFont::Bold);
    }
    // TeX math (asked 2026-12-03): Logseq's delimiters, typeset in the row's document.
    void texMathStandsOnTheBaselineAndClicksReachItsSource() {
        const Theme theme = themeFromPalette();
        OutlineView outline(theme);
        outline.resize(700, 500);
        outline.show();
        auto docOf = [&](const QString &raw) -> QTextDocument * {
            codeRows(&outline, raw);
            QTest::qWait(40);
            return outline.row(1).doc.get();
        };
        auto firstLine = [](QTextDocument *doc, int block = 0) {
            return doc->findBlockByNumber(block).layout()->lineAt(0);
        };
        const QChar object = QChar::ObjectReplacementCharacter;

        // A letter: one character of the document, KaTeX's x (height 0.43056 em,
        // width 0.57153 em) scaled until its x-height is the text's, and no taller
        // a line than the same words without math.
        QTextDocument *plain = docOf("ab x cd");
        const qreal plainHeight = firstLine(plain).height(), textAscent = firstLine(plain).ascent();
        QTextDocument *doc = docOf("ab $x$ cd");
        QVERIFY(doc);
        QCOMPARE(doc->toRawText(), QString("ab ") + object + " cd");
        const texmath::Box x = texmath::boxAt(*doc, 3);
        QVERIFY(x.valid);
        QVERIFY2(qAbs(x.ascent / x.width - 0.43056 / 0.57153) < 0.001, qPrintable(QString::number(x.ascent / x.width)));
        const QFont font = doc->defaultFont();
        const qreal size = QFontInfo(font).pixelSize();
        QCOMPARE(qRound(x.ascent * 100), qRound(std::clamp(QFontMetricsF(font).xHeight(), 0.43056 * size, 0.43056 * 1.25 * size) * 100));
        QCOMPARE(x.descent, 0.0);
        QCOMPARE(firstLine(doc).height(), plainHeight);
        QVERIFY(!texmath::boxAt(*doc, 1).valid);

        // The rows of the document that carry ink in a formula's columns.
        auto inkRows = [&](QTextDocument *doc, int position, int block = 0) {
            QImage image(doc->size().toSize() + QSize(2, 40), QImage::Format_RGB32);
            image.fill(theme.surface);
            QPainter painter(&image);
            doc->drawContents(&painter);
            painter.end();
            const QTextLine line = firstLine(doc, block);
            const int local = position - doc->findBlockByNumber(block).position();
            const int left = int(std::ceil(line.cursorToX(local))) + 1, right = int(line.cursorToX(local + 1)) - 1;
            int top = -1, bottom = -1;
            for (int y = 0; y < image.height(); ++y)
                for (int xx = left; xx < right; ++xx)
                    if (image.pixel(xx, y) != theme.surface.rgb()) {
                        if (top < 0) top = y;
                        bottom = y;
                    }
            return QPair<int, int>(top, bottom + 1);
        };
        auto baselineOf = [&](QTextDocument *doc, int block = 0) {
            const QTextLine line = firstLine(doc, block);
            return doc->documentLayout()->blockBoundingRect(doc->findBlockByNumber(block)).top() + line.y() + line.ascent();
        };
        // \rule{1em}{1em} is a filled square standing on the baseline.
        doc = docOf("ab $\\rule{1em}{1em}$ cd");
        texmath::Box rule = texmath::boxAt(*doc, 3);
        QVERIFY(rule.valid);
        const qreal em = rule.width;
        QCOMPARE(rule.ascent, em);
        auto ink = inkRows(doc, 3);
        QVERIFY2(qAbs(ink.second - baselineOf(doc)) <= 1, qPrintable(QString("%1 vs %2").arg(ink.second).arg(baselineOf(doc))));
        QVERIFY2(qAbs(ink.first - (baselineOf(doc) - em)) <= 1.5, qPrintable(QString("%1 vs %2").arg(ink.first).arg(baselineOf(doc) - em)));
        // Lowered by an em it reaches far below the text's own descent: the line
        // makes room below, the formula still stands on the baseline, and the
        // line grows no taller above than the text or the formula needs.
        doc = docOf("ab $\\rule[-1em]{1em}{2em}$ cd");
        rule = texmath::boxAt(*doc, 3);
        QVERIFY(rule.valid);
        QCOMPARE(qRound(rule.descent * 100), qRound(em * 100));
        ink = inkRows(doc, 3);
        QVERIFY2(qAbs(ink.second - (baselineOf(doc) + em)) <= 1.5, qPrintable(QString("%1 vs %2").arg(ink.second).arg(baselineOf(doc) + em)));
        QVERIFY2(qAbs(ink.first - (baselineOf(doc) - em)) <= 1.5, qPrintable(QString("%1 vs %2").arg(ink.first).arg(baselineOf(doc) - em)));
        QVERIFY2(firstLine(doc).descent() >= em - 0.01 && firstLine(doc).descent() <= em + 3, qPrintable(QString::number(firstLine(doc).descent())));
        QVERIFY2(firstLine(doc).ascent() <= std::max(textAscent, em) + 1.5, qPrintable(QString::number(firstLine(doc).ascent())));

        // Displayed math takes a centred line; the words after it start the next
        // line at the left, and clicks land on the source character under them.
        doc = docOf("before $$x$$ after");
        QCOMPARE(doc->toRawText(), QString("before ") + QChar::ParagraphSeparator + object + QChar::ParagraphSeparator + "after");
        QCOMPARE(doc->findBlockByNumber(1).blockFormat().alignment(), Qt::AlignHCenter);
        QCOMPARE(doc->findBlockByNumber(2).blockFormat().alignment(), Qt::AlignLeft);
        QCOMPARE(outline.sourceCaret(1, 8), 7);    // on the formula: before its $$
        QCOMPARE(outline.sourceCaret(1, 9), 12);   // past it: after the closing $$
        QCOMPARE(outline.sourceCaret(1, 10), 13);  // the a of after
        QCOMPARE(outline.sourceCaret(1, 11), 14);  // its f
        // In display style the same letter is the same size, alone on its line.
        QCOMPARE(qRound(texmath::boxAt(*doc, 8).ascent * 100), qRound(x.ascent * 100));

        // A formula wider than the column is drawn smaller, not cut off.
        doc = docOf("$$" + QString("x+").repeated(200) + "x$$");
        const texmath::Box wide = texmath::boxAt(*doc, 0);
        QVERIFY(wide.valid);
        QVERIFY2(wide.width <= doc->textWidth() + 0.5 && wide.width > doc->textWidth() - 1, qPrintable(QString::number(wide.width)));
        QVERIFY(wide.ascent < x.ascent / 4);

        // What cannot be typeset shows its TeX in the warning colour, says why on
        // hover, and is still text to click into.
        doc = docOf("bad $\\foo$ here");
        QCOMPARE(doc->toRawText(), QString("bad \\foo here"));
        QTextCursor at(doc);
        at.setPosition(6);
        QCOMPARE(at.charFormat().foreground().color(), theme.warn);
        QCOMPARE(outline.sourceCaret(1, 5), 6);  // the f of \foo
        QStringList reasons;
        for (int y = 60; y < 160; y += 4)
            for (int xx = 0; xx < outline.viewport()->width(); xx += 4) {
                const QPoint point(xx, y);
                QMouseEvent move(QEvent::MouseMove, point, outline.viewport()->mapToGlobal(point), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(outline.viewport(), &move);
                if (!outline.viewport()->toolTip().isEmpty() && !reasons.contains(outline.viewport()->toolTip())) reasons << outline.viewport()->toolTip();
            }
        QCOMPARE(reasons, QStringList("Undefined control sequence: \\foo"));

        // A right-click on a formula offers its TeX and a picture of it. The
        // picture is dark on white whatever the theme: it is for somewhere else.
        doc = docOf("ab $x^2$ cd");
        // Opens the menu a right-click at `at` gives, chooses `choice` in it when it
        // is there, and answers the menu's name.
        auto menuAt = [&](const QPoint &at, const QString &choice) {
            QString name;
            // The timer lives in this call. A click that opens no menu returns at once,
            // and a shot left pending would fire inside a later call's menu and write
            // through this call's dead `name` (it crashed the suite under MSVC).
            QTimer pick;
            pick.setSingleShot(true);
            QObject::connect(&pick, &QTimer::timeout, &outline, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu) return;
                name = menu->objectName();
                for (QAction *action : menu->actions())
                    if (action->text() == choice) {
                        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(action).center());
                        return;
                    }
                menu->close();
            });
            pick.start(50);
            QContextMenuEvent event(QContextMenuEvent::Mouse, at, outline.viewport()->mapToGlobal(at));
            QApplication::sendEvent(outline.viewport(), &event);
            return name;
        };
        // Source offset 3 is the formula's left half (and the space before it), 8 its
        // right half (and the space after): where 3 turns into 8 is its middle. The
        // mapping answers for the nearest line at any height, so the row itself is
        // found by where the formula's menu opens.
        int middle = -1;
        for (int xx = 2; xx < outline.viewport()->width() && middle < 0; xx += 2)
            if (outline.sourceCaret(1, QPoint(xx - 2, 100)) == 3 && outline.sourceCaret(1, QPoint(xx, 100)) == 8) middle = xx;
        QVERIFY(middle > 0);
        QPoint onFormula;
        for (int y = 40; y < 200 && onFormula.isNull(); y += 3)
            if (menuAt(QPoint(middle, y), {}) == "formulaMenu") onFormula = QPoint(middle, y);
        QVERIFY(!onFormula.isNull());
        // All of the formula answers, not only the half nearer its start.
        QCOMPARE(menuAt(onFormula + QPoint(4, 0), {}), QString("formulaMenu"));
        QCOMPARE(menuAt(onFormula - QPoint(4, 0), {}), QString("formulaMenu"));
        QGuiApplication::clipboard()->clear();
        menuAt(onFormula, "Copy TeX");
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("x^2"));
        menuAt(onFormula, "Copy as image");
        const QImage picture = QGuiApplication::clipboard()->image();
        QVERIFY(!picture.isNull());
        QCOMPARE(picture.pixelColor(0, 0), QColor(Qt::white));
        int dark = 0;
        for (int y = 0; y < picture.height(); ++y)
            for (int xx = 0; xx < picture.width(); ++xx) dark += picture.pixelColor(xx, y).lightness() < 80;
        QVERIFY2(dark > 100, qPrintable(QString::number(dark)));
        QVERIFY(texmath::image("\\foo", false, doc->defaultFont()).isNull());
    }
    void advancedPanelOffersRecoveryNewestFirstAndGatesOnContent() {
        const Theme theme = themeFromPalette();
        AdvancedPanel panel(theme);
        auto exportCountOf = [](const AdvancedPanel &p) {
            int n = 0;
            for (auto *b : p.findChildren<QPushButton *>(QString(), Qt::FindChildrenRecursively))
                n += b->text().startsWith("Export");
            return n;
        };
        auto hasEditLauncher = [](const AdvancedPanel &p) {
            for (auto *b : p.findChildren<QPushButton *>(QString(), Qt::FindChildrenRecursively))
                if (b->text().startsWith("Edit page metadata")) return true;
            return false;
        };
        // A page with no recovery snapshots has no Export buttons, but the metadata
        // editor is always offered now (asked 2026-10-29), so its launcher is present.
        panel.setPage("pages/A.md", {}, false);
        QCOMPARE(exportCountOf(panel), 0);
        QVERIFY(hasEditLauncher(panel));
        // Recovery snapshots add a View/Export pair each, newest (largest id) first.
        panel.setPage("pages/A.md", {5, 9}, false);
        QVERIFY(panel.available());
        const auto exports = panel.findChildren<QPushButton *>(QString(), Qt::FindChildrenRecursively);
        QCOMPARE(exportCountOf(panel), 2);
        // The first Export button in layout order is the newest snapshot (id 9).
        QSignalSpy spy(&panel, &AdvancedPanel::exportSnapshotRequested);
        QPushButton *firstExport = nullptr;
        for (auto *b : exports)
            if (b->text().startsWith("Export")) { firstExport = b; break; }
        QVERIFY(firstExport);
        QTest::mouseClick(firstExport, Qt::LeftButton);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), QString("pages/A.md"));
        QCOMPARE(spy.at(0).at(1).toLongLong(), qint64(9));
        // A pre-block (none here) is a separate section; with neither, nothing shows.
        panel.setPage("pages/A.md", {}, true);
        QVERIFY(panel.available());
    }

    void advancedDisclosureStartsCollapsedAndClosesWhenUnavailable() {
        OutlineView outline(themeFromPalette());
        AdvancedPanel panel(themeFromPalette());
        panel.setParent(outline.viewport());
        std::vector<Row> rows;
        Row title;
        title.kind = RowKind::Title;
        title.text = "A Page";
        title.page = "pages/A.md";
        rows.push_back(std::move(title));
        for (int i = 0; i < 20; ++i) {
            Row r;
            r.id = QString("row-%1").arg(i);
            r.page = "pages/A.md";
            r.markup = std::make_shared<leyline::Markup>(Engine::markup(QString("Block %1").arg(i)));
            rows.push_back(std::move(r));
        }
        outline.setRows(std::move(rows));
        outline.resize(700, 500);
        outline.show();
        QVERIFY(QTest::qWaitForWindowExposed(&outline));
        panel.setPage("pages/A.md", {1, 2}, false);
        outline.setAdvanced(&panel, true);
        QTest::qWait(30);
        // The disclosure is offered, but a page always opens with the fold collapsed:
        // the panel is not shown until the user clicks the control.
        QVERIFY(!outline.advancedOpen());
        QVERIFY(!panel.isVisible());
        // When the page has nothing advanced, the control and any open fold are gone.
        outline.setAdvanced(&panel, false);
        QVERIFY(!outline.advancedOpen());
        QVERIFY(!panel.isVisible());
    }

    void wheelNotchesGlideWhilePreciseDevicesAndNavigationJump() {
        OutlineView outline(themeFromPalette());
        std::vector<Row> rows;
        for (int i = 0; i < 300; ++i) {
            Row r;
            r.id = QString("row-%1").arg(i);
            r.page = "pages/Long.md";
            r.markup = std::make_shared<leyline::Markup>(Engine::markup(QString("Paragraph %1 of the long page").arg(i)));
            rows.push_back(std::move(r));
        }
        outline.setRows(std::move(rows));
        outline.resize(600, 400);
        outline.show();
        QVERIFY(QTest::qWaitForWindowExposed(&outline));
        QTest::qWait(30);
        auto *bar = outline.verticalScrollBar();
        auto *viewport = outline.viewport();
        // One notch moves what Qt's own scroll bar would move for it (the oracle is
        // Qt's setting, not this code), eased over time rather than at once.
        const int step = std::min(bar->pageStep(), QApplication::wheelScrollLines() * bar->singleStep());
        QVERIFY(step > 0 && step < bar->pageStep());
        const QPoint point(300, 200);
        auto notch = [&](int units) {
            QWheelEvent wheel(point, viewport->mapToGlobal(point), QPoint(), QPoint(0, units), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(viewport, &wheel);
        };
        notch(-120);
        QVERIFY(outline.scrolling());
        QCOMPARE(outline.scrollValue(), step);  // the resting position is known at once
        QVERIFY2(bar->value() < step, qPrintable(QString::number(bar->value())));
        QTRY_COMPARE_WITH_TIMEOUT(bar->value(), step, 2000);
        QTRY_VERIFY(!outline.scrolling());
        // A second notch during a glide extends the target instead of restarting it.
        notch(-120);
        QTest::qWait(20);
        notch(-120);
        QCOMPARE(outline.scrollValue(), 3 * step);
        QTRY_COMPARE_WITH_TIMEOUT(bar->value(), 3 * step, 2000);
        // An ordinary mouse on X11 arrives with a pixel delta (libinput's scroll
        // distance, 15 by default); it is a notch all the same and glides.
        QWheelEvent x11Mouse(point, viewport->mapToGlobal(point), QPoint(0, -15), QPoint(0, -120), Qt::NoButton,
                             Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(viewport, &x11Mouse);
        QVERIFY(outline.scrolling());
        QCOMPARE(outline.scrollValue(), 4 * step);
        QTRY_COMPARE_WITH_TIMEOUT(bar->value(), 4 * step, 2000);
        // A gesture in progress, and anything finer than a notch, land immediately
        // by Qt's own arithmetic (wheelScrollLines × singleStep per 120 units).
        const int fine = qRound(40 / 120.0 * QApplication::wheelScrollLines() * bar->singleStep());
        QWheelEvent gesture(point, viewport->mapToGlobal(point), QPoint(0, -40), QPoint(0, -40), Qt::NoButton,
                            Qt::NoModifier, Qt::ScrollUpdate, false);
        QApplication::sendEvent(viewport, &gesture);
        QCOMPARE(bar->value(), 4 * step + fine);
        QVERIFY(!outline.scrolling());
        QWheelEvent subNotch(point, viewport->mapToGlobal(point), QPoint(), QPoint(0, -40), Qt::NoButton,
                             Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(viewport, &subNotch);
        QCOMPARE(bar->value(), 4 * step + 2 * fine);
        QVERIFY(!outline.scrolling());
        // Navigation jumps: the row is in view the moment the call returns.
        outline.scrollToRowWithId("row-250");
        QVERIFY(!outline.scrolling());
        const int jumped = bar->value();
        QVERIFY(jumped > 4 * step + 2 * fine);
        // A glide in flight is cancelled by a jump, and the jump wins.
        notch(120);
        QVERIFY(outline.scrolling());
        outline.setScrollValue(0);
        QVERIFY(!outline.scrolling());
        QTest::qWait(300);
        QCOMPARE(bar->value(), 0);
        // With the setting off, a notch is immediate.
        outline.setSmoothScrolling(false);
        notch(-120);
        QVERIFY(!outline.scrolling());
        QCOMPARE(bar->value(), step);
    }
    void anEmbeddedBlockFoldsApartFromItsOwnPage() {
        // A stat block collapsed on Monsters comes up exploded where an article embeds
        // it, and a fold in either place leaves the other as it was.
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages"));
        const QString beast = "11111111-1111-4111-8111-111111111111";
        const QList<QPair<QString, QByteArray>> files = {
            {"pages/B.md", "- Beast\n  collapsed:: true\n  id:: " + beast.toUtf8() + "\n\t- Claws\n\t- Bite\n"},
            {"pages/A.md", "- {{embed ((" + beast.toUtf8() + "))}}\n"}};
        for (const auto &f : files) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        Engine engine;
        QString error;
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        auto blockRows = [&](const QString &page, const FoldState &fold) {
            QStringList out;
            for (const auto &r : pageRows(engine, engine.page(page), fold, {}))
                if (r.kind == RowKind::Block && !r.embedding)
                    out << Engine::plain(QString::fromUtf8(r.markup->spans.empty() ? "" : r.markup->spans[0].text.c_str())) +
                               (r.folded ? QString(" [%1 hidden]").arg(r.hidden) : QString());
            return out;
        };
        FoldState fold;
        QCOMPARE(blockRows("pages/B.md", fold), QStringList({"Beast [2 hidden]"}));
        QCOMPARE(blockRows("pages/A.md", fold), QStringList({"Beast", "Claws", "Bite"}));
        // The embedded row's key names its place; its default there is open.
        const auto rows = pageRows(engine, engine.page("pages/A.md"), fold, {});
        const Row *embedded = nullptr;
        for (const auto &r : rows)
            if (r.id == beast) embedded = &r;
        QVERIFY(embedded);
        QVERIFY(embedded->foldKey != beast && embedded->foldKey.endsWith(FoldState::separator + beast));
        QVERIFY(!embedded->foldDefault);
        // Folding inside the card leaves Monsters as it was, and the other way round.
        fold.overrides.insert(embedded->foldKey, true);
        QCOMPARE(blockRows("pages/A.md", fold), QStringList({"Beast [2 hidden]"}));
        QCOMPARE(blockRows("pages/B.md", fold), QStringList({"Beast [2 hidden]"}));
        fold.overrides.clear();
        fold.revealed.insert(beast);
        QCOMPARE(blockRows("pages/B.md", fold), QStringList({"Beast", "Claws", "Bite"}));
        QCOMPARE(blockRows("pages/A.md", fold), QStringList({"Beast", "Claws", "Bite"}));
        // Through the reader: a bullet click in the card toggles that place only.
        // The fixture's engine is shared by every test: point it back afterwards.
        auto restore = qScopeGuard([&] {
            QString restoreError;
            engine_.open(graph_.path(), &restoreError);
        });
        QVERIFY(engine_.open(root.path(), &error));
        primary_->go({Location::PageView, "pages/A.md", {}});
        QTest::qWait(30);
        QString liveKey;  // the window's engine gives the embed block its own id
        for (int i = 0; i < primary_->outline()->rowCount(); ++i)
            if (primary_->outline()->row(i).id == beast) liveKey = primary_->outline()->row(i).foldKey;
        QVERIFY(liveKey.endsWith(FoldState::separator + beast));
        emit primary_->outline()->foldToggled(liveKey, false, false);
        QTest::qWait(30);
        QStringList shown;
        for (int i = 0; i < primary_->outline()->rowCount(); ++i) {
            const Row &r = primary_->outline()->row(i);
            if (r.kind == RowKind::Block && !r.embedding) shown << (r.folded ? "folded" : "open");
        }
        QCOMPARE(shown, QStringList({"folded"}));
        primary_->go({Location::PageView, "pages/B.md", {}});
        QTest::qWait(30);
        QCOMPARE(primary_->outline()->row(1).folded, true);  // still its own file's collapsed:: true
    }
    void foldsPersistInTheLibraryAcrossWindowsAndPanes() {
        // The Library remembers folds by place; a new window shows them; forgetting
        // an override deletes its row; a renamed identity carries its folds along.
        QTemporaryDir scratch;
        {
            Library lib("/graph/one", scratch.filePath("lib.sqlite"));
            QVERIFY2(lib.error().isEmpty(), qPrintable(lib.error()));
            lib.setFold("a", true);
            lib.setFold(QString("x") + FoldState::separator + "a", false);
            lib.setFold("b", false);
            QCOMPARE(lib.folds().size(), 3);
            QCOMPARE(lib.folds().value("a"), true);
            lib.setFold("b", std::nullopt);
            QCOMPARE(lib.folds().size(), 2);
            lib.renameFold("a", "a2");
            const auto after = lib.folds();
            QCOMPARE(after.keys().size(), 2);
            QVERIFY(after.contains("a2") && after.value("a2"));
            QVERIFY(after.contains(QString("x") + FoldState::separator + "a2"));
const QString repeated=QString("a2")+FoldState::separator+"x"+FoldState::separator+"a2";
lib.setFold(repeated,true);
lib.renameFolds({{"a2","a3"},{"x","owner"}});
const auto moved=lib.folds();
QVERIFY(moved.contains(QString("a3")+FoldState::separator+"owner"+FoldState::separator+"a3"));
QVERIFY(!moved.contains(repeated));
            Library otherGraph("/graph/two", scratch.filePath("lib.sqlite"));
            QVERIFY(otherGraph.folds().isEmpty());
        }
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages"));
        {
            QFile file(root.filePath("pages/P.md"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("- Parent\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\n\t- Child\n- Other\n");
        }
        auto restore = qScopeGuard([&] {
            QString restoreError;
            engine_.open(graph_.path(), &restoreError);
        });
        QString error;
        QVERIFY(engine_.open(root.path(), &error));
        auto foldedRows = [&](Reader *reader) {
            QStringList out;
            for (int i = 0; i < reader->outline()->rowCount(); ++i) {
                const Row &r = reader->outline()->row(i);
                if (r.kind == RowKind::Block) out << (r.folded ? "folded" : "open");
            }
            return out;
        };
        const QString parent = engine_.blocks("pages/P.md")[0].id;
        auto open = [&] {
            window_ = std::make_unique<Window>(engine_, themeFromPalette(), Settings{});
            window_->resize(1000, 600);
            window_->go({Location::PageView, "pages/P.md", {}});
            window_->show();
            primary_ = window_->findChild<Reader *>("primaryReader");
            secondary_ = window_->findChild<Reader *>("secondaryReader");
            QTest::qWait(30);
        };
        open();
        QCOMPARE(foldedRows(primary_), QStringList({"open", "open", "open"}));
        // The right pane shows the same page; a fold in the left pane folds it there too.
        choosePageAction(*window_, "pages/P.md", "pageOpenRight");
        QTest::qWait(30);
        QVERIFY(secondary_->isVisible());
        QCOMPARE(secondary_->location().key, QString("pages/P.md"));
        emit primary_->outline()->foldToggled(parent, false, true);
        QTest::qWait(30);
        {
            QFile saved(root.filePath("pages/P.md"));
            QVERIFY(saved.open(QIODevice::ReadOnly));
            QVERIFY2(saved.readAll().contains("collapsed:: true"), "An origin-page fold must update the Markdown");
            Library lib(engine_.path());
            QVERIFY(!lib.folds().contains(parent));
        }

QCOMPARE(foldedRows(primary_), QStringList({"folded", "open"}));
        QCOMPARE(foldedRows(secondary_), QStringList({"folded", "open"}));
        // A new window reads the fold back from the Library.
        window_.reset();
        open();
        QCOMPARE(foldedRows(primary_), QStringList({"folded", "open"}));
        // Toggling back to the file's own state forgets the override.
        emit primary_->outline()->foldToggled(parent, true, true);
        QTest::qWait(30);
        window_.reset();
        open();
        QCOMPARE(foldedRows(primary_), QStringList({"open", "open", "open"}));
    }
    void originFoldsAndEmbedOverridesUseDifferentStores() {
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages"));
        const QByteArray a = "- Local parent\n  - Local child\n- {{embed "
                             "((2fb62b62-13c8-45f1-88bf-2f12d581c27e))}}\n";
        const QByteArray b = "- Beast\n  id:: 2fb62b62-13c8-45f1-88bf-2f12d581c27e\n\t- Child\n";
        for (const auto &entry : {qMakePair(QString("A"), a), qMakePair(QString("B"), b)}) {
            QFile file(root.filePath("pages/" + entry.first + ".md"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(entry.second);
        }
        auto read = [&](const QString &name) {
            QFile f(root.filePath("pages/" + name + ".md"));
            if (!f.open(QIODevice::ReadOnly))
                return QByteArray();
            return f.readAll();
        };
        auto restore = qScopeGuard([&] {
            QString error;
            engine_.open(graph_.path(), &error);
        });
        QString error;
        QVERIFY2(engine_.open(root.path(), &error), qPrintable(error));
        auto open = [&] {
            window_ = std::make_unique<Window>(engine_, themeFromPalette(), Settings{});
            window_->resize(1000, 600);
            window_->go({Location::PageView, "pages/A.md", {}});
            window_->show();
            primary_ = window_->findChild<Reader *>("primaryReader");
            secondary_ = window_->findChild<Reader *>("secondaryReader");
            QTest::qWait(30);
        };
        auto beast = [&]() -> const Row * {
            for (int i = 0; i < primary_->outline()->rowCount(); ++i) {
                const auto &row = primary_->outline()->row(i);
                if (row.id == "2fb62b62-13c8-45f1-88bf-2f12d581c27e")
                    return &row;
            }
            return nullptr;
        };
        open();
        QVERIFY(beast());
        QVERIFY(!beast()->sourceFold);
        QString key = beast()->foldKey;
        emit primary_->outline()->foldToggled(key, false, false);
        QTest::qWait(20);
        QCOMPARE(read("A"), a);
        QCOMPARE(read("B"), b);
        Library lib(engine_.path());
        QVERIFY(lib.folds().value(key));
        window_.reset();
        open();
        QVERIFY(beast());
        QVERIFY(beast()->folded);
        primary_->go({Location::PageView, "pages/B.md", {}});
        QTest::qWait(20);
        QVERIFY(beast());
        QVERIFY(beast()->sourceFold);
        emit primary_->outline()->foldToggled(beast()->foldKey, false, true);
        QTest::qWait(20);
        const QByteArray folded =
            b.left(b.indexOf("\t- Child")) + "  collapsed:: true\n\t- Child\n";
        QCOMPARE(read("B"), folded);
        QCOMPARE(read("A"), a);
        QVERIFY(lib.folds().value(key));
        primary_->outline()->setFocus();
        QTest::keyClick(primary_->outline(), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read("B"), b);
        QVERIFY(QApplication::focusWidget());
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(read("B"), folded);
        QVERIFY(lib.folds().value(key));
        // A historical plain SQLite override cannot mask the origin's file flag.
        lib.setFold("2fb62b62-13c8-45f1-88bf-2f12d581c27e", false);
        window_.reset();
        open();
        primary_->go({Location::PageView, "pages/B.md", {}});
        QTest::qWait(20);
        QVERIFY(beast());
        QVERIFY(beast()->folded);
        emit primary_->outline()->foldToggled(beast()->foldKey, true, true);
        QTest::qWait(20);
        // Expanding removes the line, as Logseq does; `collapsed:: false` is never written.
        const QByteArray unfolded = b;
        QCOMPARE(read("B"), unfolded);
        QVERIFY(lib.folds().value(key));
        primary_->go({Location::PageView, "pages/A.md", {}});
        QTest::qWait(20);
        QVERIFY(beast());
        QVERIFY(beast()->folded);
        const QString oldKey = key;
        emit primary_->outline()->foldToggled(engine_.blocks("pages/A.md")[0].id, false, true);
        QTest::qWait(20);
        QVERIFY(beast());
        QVERIFY2(beast()->folded, "Adopting the host page's causal IDs must retain its embed fold");
        // Since 0.7.9 the card is keyed by its place (host page + target), so the
        // host adopting ids leaves the key, and the stored fold, exactly as they were.
        key = beast()->foldKey;
        QCOMPARE(key, oldKey);
        QVERIFY(lib.folds().value(key));
        // Stale external source is reported instead of overwritten by a fold click.
        primary_->go({Location::PageView, "pages/B.md", {}});
        QTest::qWait(20);
        QByteArray external = unfolded;
        external.replace("Beast", "External Beast");
        {
            QFile f(root.filePath("pages/B.md"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(external);
        }
        QSignalSpy messages(primary_, &Reader::warning);
        emit primary_->outline()->foldToggled(beast()->foldKey, false, true);
        QTest::qWait(20);
        QVERIFY(!messages.isEmpty());
        QCOMPARE(read("B"), external);
        QVERIFY(lib.folds().value(key));
    }

    void cardFoldsAndJournalFoldsSurviveAFreshEngine() {
        // A real restart: a new Engine regenerates provisional ids for blocks without
        // id::, so the embedding block's id is gone. The card's folds are keyed by the
        // place (host page + target) and come back; a fold in the Journals view was
        // written to the journal file and comes back from there.
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages") && QDir(root.path()).mkpath("journals"));
        const QByteArray beast = "11111111-1111-4111-8111-111111111111";
        const QByteArray article = "- Host:\n\t- {{embed ((" + beast + "))}}\n";
        const QByteArray journal = "- Morning\n\t- Coffee\n- Evening\n";
        for (const auto &f : QList<QPair<QString, QByteArray>>{
                 {"pages/Monsters.md", "- Beast\n  id:: " + beast + "\n\t- Claws\n\t- Bite\n"},
                 {"pages/Article.md", article}, {"journals/2026_10_20.md", journal}}) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        auto read = [&](const QString &path) {
            QFile f(root.filePath(path));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        auto rowsOf = [](Reader *reader) {
            QStringList out;
            for (int i = 0; i < reader->outline()->rowCount(); ++i) {
                const Row &r = reader->outline()->row(i);
                if (r.kind == RowKind::Block && !r.embedding)
                    out << Engine::plain(QString::fromUtf8(r.markup->spans.empty() ? "" : r.markup->spans[0].text.c_str())) +
                               (r.folded ? "*" : "");
            }
            return out;
        };
        QString cardKey;
        {
            Engine first;
            QString error;
            QVERIFY2(first.open(root.path(), &error), qPrintable(error));
            Window window(first, themeFromPalette(), Settings{});
            window.resize(1000, 600);
            window.go({Location::PageView, "pages/Article.md", {}});
            window.show();
            auto *reader = window.findChild<Reader *>("primaryReader");
            QTest::qWait(30);
            QCOMPARE(rowsOf(reader), QStringList({"Host:", "Beast", "Claws", "Bite"}));
            for (int i = 0; i < reader->outline()->rowCount(); ++i)
                if (reader->outline()->row(i).id == beast) cardKey = reader->outline()->row(i).foldKey;
            QVERIFY(cardKey.startsWith("pages/Article.md" + QString(FoldState::separator) + beast));
            emit reader->outline()->foldToggled(cardKey, false, false);
            QTest::qWait(30);
            QCOMPARE(rowsOf(reader), QStringList({"Host:", "Beast*"}));
            QCOMPARE(read("pages/Monsters.md").contains("collapsed"), false);
            // Journals: the fold is a source fold and lands in the journal file.
            window.go({Location::Journals, {}, {}});
            QTest::qWait(30);
            const Row *morning = nullptr;
            for (int i = 0; i < reader->outline()->rowCount(); ++i)
                if (reader->outline()->row(i).page == "journals/2026_10_20.md" &&
                    reader->outline()->row(i).kind == RowKind::Block)
                    { morning = &reader->outline()->row(i); break; }
            QVERIFY(morning && morning->sourceFold);
            emit reader->outline()->foldToggled(morning->foldKey, false, true);
            QTRY_COMPARE_WITH_TIMEOUT(read("journals/2026_10_20.md"),
                                      QByteArray("- Morning\n  collapsed:: true\n\t- Coffee\n- Evening\n"), 5000);
            QCOMPARE(read("pages/Article.md"), article);
        }
        Engine second;  // a different Engine: new provisional ids for Host:, Coffee, Evening
        QString error;
        QVERIFY2(second.open(root.path(), &error), qPrintable(error));
        Window window(second, themeFromPalette(), Settings{});
        window.resize(1000, 600);
        window.go({Location::PageView, "pages/Article.md", {}});
        window.show();
        auto *reader = window.findChild<Reader *>("primaryReader");
        QTest::qWait(30);
        QCOMPARE(rowsOf(reader), QStringList({"Host:", "Beast*"}));
        window.go({Location::Journals, {}, {}});
        QTest::qWait(30);
        QCOMPARE(rowsOf(reader), QStringList({"Morning*", "Evening"}));
    }
    void ctrlTOpensAJournalsTabAndCtrlWClosesIt() {
        // Asked 2026-10-30 (Wireleaf TODO, keybinds): Ctrl+T is a new tab on the journals,
        // made current; Ctrl+W closes the current tab and the previous one is back.
        QCOMPARE(tabs_->count(), 1);
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier);
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(tabs_->currentIndex(), 1);
        QCOMPARE(primary_->location().kind, Location::Journals);
        QTest::keyClick(window_.get(), Qt::Key_W, Qt::ControlModifier);
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void keysTabRebindsAWindowShortcutAndRefusesATakenOne() {
        // Mockup C (2026-11-01): Options has a Keys tab, one row per action with its
        // default beside it. Rebinding "New tab on the journals" to Ctrl+Shift+N moves
        // the shortcut; a key another action holds is refused with a note and the cell
        // falls back; Restore Defaults clears the overrides.
        Settings bound;
        bound.keys.insert("newTab", "Ctrl+Shift+N");
        window_->applySettings(bound);
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier);
        QCOMPARE(tabs_->count(), 1);  // Ctrl+T no longer
        QTest::keyClick(window_.get(), Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(tabs_->count(), 2);
        OptionsDialog dialog(bound);
        auto *table = dialog.findChild<QTableWidget *>("keyTable");
        QVERIFY(table);
        QCOMPARE(table->rowCount(), int(keyActions().size()));
        int newTab = -1, closeTab = -1;
        for (int r = 0; r < table->rowCount(); ++r) {
            const QString id = table->item(r, 0)->data(Qt::UserRole).toString();
            if (id == "newTab") newTab = r;
            if (id == "closeTab") closeTab = r;
        }
        QVERIFY(newTab >= 0 && closeTab >= 0);
        QCOMPARE(table->item(newTab, 1)->text(), QString("Ctrl+Shift+N"));
        QCOMPARE(table->item(newTab, 2)->text(), QString("Ctrl+T"));
        QSignalSpy changed(&dialog, &OptionsDialog::changed);
        table->item(closeTab, 1)->setText("Ctrl+K");  // search's key: refused
        QCOMPARE(table->item(closeTab, 1)->text(), QString("Ctrl+W"));
        QCOMPARE(changed.count(), 0);
        QVERIFY(dialog.findChild<QLabel *>("keyNote")->text().contains("Search every page"));
        table->item(closeTab, 1)->setText("Ctrl+E");
        QCOMPARE(changed.count(), 1);
        const Settings after = changed.takeFirst().at(0).value<Settings>();
        QCOMPARE(after.keys.value("closeTab"), QString("Ctrl+E"));
        QCOMPARE(after.keys.value("newTab"), QString("Ctrl+Shift+N"));
        table->item(closeTab, 1)->setText("Ctrl+W");  // back to the default: no override kept
        QVERIFY(!changed.takeFirst().at(0).value<Settings>().keys.contains("closeTab"));
        dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::RestoreDefaults)->click();
        QVERIFY(changed.count() >= 1);
        QVERIFY(changed.first().at(0).value<Settings>().keys.isEmpty());
        QCOMPARE(table->item(newTab, 1)->text(), QString("Ctrl+T"));
        window_->applySettings(Settings{});
    }
    void sessionStateRoundTripsTabsPanesAndHistory() {
        // The relaunch (interface scale) carries the whole session (asked 2026-11-01: the
        // first version kept only the edited page): tab 0 Alpha -> Beta, tab 1 journals
        // (current), the right pane on tab 0. A fresh window restores all of it, through
        // the JSON text the file would hold.
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier);
        clickTab(0, Qt::RightButton);
        QVERIFY(secondary_->isVisible());
        const QJsonObject session = QJsonDocument::fromJson(QJsonDocument(window_->sessionState()).toJson()).object();
        QCOMPARE(session["tabs"].toArray().size(), 2);
        QCOMPARE(session["current"].toInt(), 1);
        QCOMPARE(session["secondary"].toInt(), 0);
        Window fresh(engine_, themeFromPalette(), Settings{});
        fresh.restoreSession(session);
        auto *tabs = fresh.findChild<TabBar *>("pageTabs");
        auto *primary = fresh.findChild<Reader *>("primaryReader");
        auto *secondary = fresh.findChild<Reader *>("secondaryReader");
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(primary->location().kind, Location::Journals);
        QVERIFY(!secondary->isHidden());
        QCOMPARE(secondary->location().key, QString("pages/Beta.md"));
        secondary->back();
        QCOMPARE(secondary->location().key, QString("pages/Alpha.md"));
        // Nothing to restore leaves the window as it was, for the caller's fallback.
        Window empty(engine_, themeFromPalette(), Settings{});
        empty.restoreSession(QJsonObject{{"tabs", QJsonArray{}}});
        QCOMPARE(empty.tabCount(), 0);
    }
    void ctrlShiftTReopensTheLastClosedTabWithItsHistory() {
        // Firefox's habit (asked 2026-11-01): the closed tab comes back where it was,
        // history and all, newest first; nothing left means nothing happens.
        primary_->go({Location::PageView, "pages/Beta.md", {}});  // tab 0: Alpha -> Beta
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier);  // tab 1: journals
        QCOMPARE(tabs_->count(), 2);
        QTest::keyClick(window_.get(), Qt::Key_W, Qt::ControlModifier);  // closes journals
        QTest::keyClick(window_.get(), Qt::Key_W, Qt::ControlModifier);  // closes Alpha/Beta
        QCOMPARE(tabs_->count(), 0);
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        primary_->back();
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(primary_->location().kind, Location::Journals);
        QTest::keyClick(window_.get(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(tabs_->count(), 2);
    }
    void pagesIndexMiddleClickOpensABackgroundTab() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        QVERIFY(index);
        QListWidgetItem *beta = nullptr;
        for (int i = 0; i < index->count(); ++i)
            if (index->item(i)->data(Qt::UserRole).toString() == "pages/Beta.md") beta = index->item(i);
        QVERIFY(beta);
        QTest::mouseClick(index->viewport(), Qt::MiddleButton, Qt::NoModifier, index->visualItemRect(beta).center());
        QCOMPARE(tabs_->count(), 3);
        QCOMPARE(tabs_->tabText(2), QString("Beta"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(tabs_->currentIndex(), 0);
    }
    void helpButtonOnTheTabRowOpensTheKeysOverTheActivePane() {
        // Asked 2026-10-21 mid-turn. The button sits right of the tab bar and
        // does what ? does: the overlay appears over the primary pane, and it
        // takes no focus of its own.
        auto *button = window_->findChild<QToolButton *>("helpButton");
        QVERIFY(button && button->isVisible());
        QVERIFY(button->x() > tabs_->x() + tabs_->width() - 1);
        QVERIFY(!primary_->findChild<QFrame *>("helpOverlay"));
        QTest::mouseClick(button, Qt::LeftButton);
        auto *help = primary_->findChild<QFrame *>("helpOverlay");
        QVERIFY(help && help->isVisible());
        QVERIFY(QApplication::focusWidget() != button);
        QTest::keyClick(help, Qt::Key_Escape);
        QVERIFY(!help->isVisible());
    }
    void searchPaletteMiddleClickOrCtrlEnterOpensABackgroundTab() {
        // Asked 2026-10-21. "Gamma": the page Gamma, then blocks sorted by page
        // path and ordinal: Alpha's [[Gamma]], Beta's [[Gamma]], then Gamma's own
        // 81 (its link and 80 paragraphs), capped at 60. Rows: header, page,
        // header, 60 blocks = 63. A middle click on the page row adds a
        // background tab and leaves the palette up; Ctrl+Enter on the selected
        // row does the same; a middle press on one row released on another
        // opens nothing; a block row opens its page (Beta, not Gamma).
        auto *palette = primary_->findChild<QLineEdit *>("searchPaletteBox");
        QVERIFY(!palette);
        primary_->openSearchPalette();
        auto *box = primary_->findChild<QLineEdit *>("searchPaletteBox");
        auto *list = primary_->findChild<QListWidget *>("searchPaletteList");
        QVERIFY(box && list);
        QTest::keyClicks(box, "Gamma");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 63, 3000);
        QCOMPARE(list->item(1)->data(Qt::UserRole + 2).toString(), QString("page Gamma"));
        QCOMPARE(list->item(3)->data(Qt::UserRole + 4).toString(), QString("pages/Alpha.md"));
        QCOMPARE(list->item(4)->data(Qt::UserRole + 4).toString(), QString("pages/Beta.md"));
        QCOMPARE(tabs_->count(), 1);
        QTest::mouseClick(list->viewport(), Qt::MiddleButton, Qt::NoModifier, list->visualItemRect(list->item(1)).center());
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(tabs_->tabText(1), QString("Gamma"));
        QCOMPARE(tabs_->currentIndex(), 0);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(box->isVisible());
        QCOMPARE(list->currentRow(), 1);
        QTest::keyClick(box, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(tabs_->count(), 3);
        QCOMPARE(tabs_->tabText(2), QString("Gamma"));
        QVERIFY(box->isVisible());
        QTest::mousePress(list->viewport(), Qt::MiddleButton, Qt::NoModifier, list->visualItemRect(list->item(3)).center());
        QTest::mouseRelease(list->viewport(), Qt::MiddleButton, Qt::NoModifier, list->visualItemRect(list->item(4)).center());
        QCOMPARE(tabs_->count(), 3);
        QTest::mouseClick(list->viewport(), Qt::MiddleButton, Qt::NoModifier, list->visualItemRect(list->item(4)).center());
        QCOMPARE(tabs_->count(), 4);
        QCOMPARE(tabs_->tabText(3), QString("Beta"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QTest::keyClick(box, Qt::Key_Escape);
        QVERIFY(!box->isVisible());
    }
    void repeatedClicksOnTheSamePageAddOneHistoryStep() {
        // Hand-derived: [Alpha] -> click Beta -> [Alpha, Beta]; a second click and a
        // double-click (itemClicked twice plus itemActivated) revisit Beta without
        // adding steps, so one Back returns to Alpha. The old code grew to 5 entries.
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        QVERIFY(index);
        QListWidgetItem *beta = nullptr;
        for (int i = 0; i < index->count(); ++i)
            if (index->item(i)->data(Qt::UserRole).toString() == "pages/Beta.md") beta = index->item(i);
        QVERIFY(beta);
        const QPoint at = index->visualItemRect(beta).center();
        QTest::mouseClick(index->viewport(), Qt::LeftButton, Qt::NoModifier, at);
        QTest::mouseClick(index->viewport(), Qt::LeftButton, Qt::NoModifier, at);
        QTest::mouseDClick(index->viewport(), Qt::LeftButton, Qt::NoModifier, at);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(primary_->state()->history.size(), 2);
        QCOMPARE(primary_->state()->cursor, 1);
        primary_->back();
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(primary_->state()->cursor + 1 < primary_->state()->history.size());
    }
    void pagesIndexIgnoresWhitespaceDragsAndStaleRows() {
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        QVERIFY(index);
        const QPoint alpha = index->visualItemRect(index->item(0)).center();
        const QPoint beta = index->visualItemRect(index->item(1)).center();
        QTest::mousePress(index->viewport(), Qt::MiddleButton, Qt::NoModifier, alpha);
        QTest::mouseRelease(index->viewport(), Qt::MiddleButton, Qt::NoModifier, beta);
        QCOMPARE(tabs_->count(), 1);
        QTest::mouseClick(index->viewport(), Qt::MiddleButton, Qt::NoModifier, QPoint(12, index->viewport()->height() - 2));
        QCOMPARE(tabs_->count(), 1);
        QTest::mousePress(index->viewport(), Qt::MiddleButton, Qt::NoModifier, beta);
        window_->findChild<QLineEdit *>("globalSearch")->setText("Alpha");
        QTest::mouseRelease(index->viewport(), Qt::MiddleButton, Qt::NoModifier, alpha);
        QCOMPARE(tabs_->count(), 1);
        window_->findChild<QLineEdit *>("globalSearch")->clear();
        QTest::mouseClick(index->viewport(), Qt::LeftButton, Qt::NoModifier, beta);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(tabs_->count(), 1);
    }
    void externalLinksReachTheBrowser_data() {
        QTest::addColumn<QString>("raw");
        QTest::addColumn<QString>("url");
        QTest::addColumn<int>("button");
        const QList<QPair<QString, QString>> cases{
            {"[Watch](https://youtu.be/GnQyVckGZYg)", "https://youtu.be/GnQyVckGZYg"},
            {"https://youtu.be/GnQyVckGZYg", "https://youtu.be/GnQyVckGZYg"},
            {"{{video https://www.youtube.com/watch?v=G9aBCktC2wc}}", "https://www.youtube.com/watch?v=G9aBCktC2wc"},
            {"<https://example.org/music?album=a_b&start=12#track>", "https://example.org/music?album=a_b&start=12#track"},
            {"http://example.org/music", "http://example.org/music"},
            {"[Mail](mailto:person@example.org)", "mailto:person@example.org"}
        };
        for (int i = 0; i < cases.size(); ++i)
            for (const auto button : {Qt::LeftButton, Qt::MiddleButton}) {
                const QByteArray name = QByteArray::number(i) + (button == Qt::LeftButton ? "-left" : "-middle");
                QTest::newRow(name) << cases[i].first << cases[i].second << int(button);
            }
    }
    void externalLinksReachTheBrowser() {
        QFETCH(QString, raw); QFETCH(QString, url); QFETCH(int, button);
        std::vector<Row> rows;
        Row title; title.kind = RowKind::Title; title.text = "Links"; rows.push_back(std::move(title));
        Row link; link.markup = std::make_shared<leyline::Markup>(Engine::markup(raw)); rows.push_back(std::move(link));
        primary_->outline()->setRows(std::move(rows));
        QTest::qWait(20);
        const auto *view = primary_->outline()->viewport();
        QTest::mouseClick(primary_->outline()->viewport(), Qt::MouseButton(button), Qt::NoModifier,
            QPoint(std::max(72, view->width() / 2 - 400), 101));
        QCOMPARE(browser_.urls.size(), 1);
        QCOMPARE(browser_.urls.first(), QUrl(url));
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void musicLinksOpenFromTheGraphPage() {
        // Default: disposable folded-page fixture. Set LEYLINE_TEST_GRAPH to
        // exercise these same gestures against an existing read-only graph.
        QTemporaryDir fixture;
        QVERIFY(QDir(fixture.path()).mkdir("pages"));
        QFile file(fixture.filePath("pages/Music.md"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QByteArray text;
        for (int i = 0; i < 80; ++i) text += "- Before music\n";
        text += "- Albums\n  collapsed:: true\n\t- https://youtu.be/GnQyVckGZYg\n"
                "\t- {{video https://www.youtube.com/watch?v=G9aBCktC2wc}}\n";
        for (int i = 0; i < 80; ++i) text += "- After music\n";
        QCOMPARE(file.write(text), text.size()); file.close();
        const QString requested = qEnvironmentVariable("LEYLINE_TEST_GRAPH");
        Engine engine; QString error;
        QVERIFY2(engine.open(requested.isEmpty() ? fixture.path() : requested, &error), qPrintable(error));
        Window music(engine, themeFromPalette(), Settings{});
        music.resize(1400, 900);
        music.go({Location::PageView, "pages/Music.md", {}});
        music.show();
        auto *reader = music.findChild<Reader *>("primaryReader");
        for (const QString url : {"https://youtu.be/GnQyVckGZYg", "https://www.youtube.com/watch?v=G9aBCktC2wc"}) {
            const auto blocks = engine.blocks("pages/Music.md");
            const auto block = std::find_if(blocks.cbegin(), blocks.cend(), [&url](const auto &b) { return b.text.contains(url); });
            QVERIFY(block != blocks.cend());
            reader->openFind();
            auto *find = reader->findChild<QLineEdit *>();
            find->setText(url);
            QTest::qWait(20);
            QTest::keyClick(find, Qt::Key_Return);
            QTest::qWait(20);
            auto *viewport = reader->outline()->viewport();
            const int column = std::min(860, std::max(200, viewport->width() - 56));
            const QString artifacts = qEnvironmentVariable("LEYLINE_TEST_ARTIFACT_DIR");
            if (!artifacts.isEmpty()) music.grab().save(QDir(artifacts).filePath("music-page.png"));
            QCOMPARE(reader->findChild<QLabel *>()->text(), QString("1 / 1"));
            // Click the visibly highlighted row, not an assumed scroll offset:
            // virtualized row measurement can move it slightly after Find.
            const auto pixels = viewport->grab().toImage().scaled(viewport->size());
            const QRgb highlight = themeFromPalette().highlight.rgb();
            const int markerX = (viewport->width() - column) / 2 - 2;
            int first = -1, last = -1;
            for (int y = 0; y < pixels.height(); ++y) {
                if (pixels.pixelColor(markerX, y).rgb() == highlight) {
                    if (first < 0) first = y;
                    last = y;
                } else if (first >= 0) break;
            }
            QVERIFY(first >= 0);
            browser_.urls.clear();
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier,
                QPoint((viewport->width() - column) / 2 + block->depth * 26 + 30, (first + last) / 2));
            QCOMPARE(browser_.urls.size(), 1);
            QCOMPARE(browser_.urls.first(), QUrl(url));
            QCOMPARE(reader->location().key, QString("pages/Music.md"));
        }
    }

    void graphOpensInsideThePrimaryTab() {
        primary_->outline()->setFocus();
        QTest::keyClick(primary_->outline(), Qt::Key_G, Qt::ControlModifier);
        QCoreApplication::processEvents();
        auto *graph = primary_->findChild<QWidget *>("pageGraph");
        QVERIFY(graph);
        QVERIFY(graph->isVisible());
        QVERIFY(!graph->isWindow());
        QCOMPARE(tabs_->count(), 1);
        QVERIFY(tabs_->tabText(0).startsWith("Graph"));
    }
    void overviewIndexSelectionDoesNotMoveTheMap() {
        QTest::mouseClick(window_->findChild<QPushButton *>("navGraph"), Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString());
        auto *index = primary_->findChild<QListWidget *>("graphIndex");
        auto *filter = primary_->findChild<QLineEdit *>("graphFilter");
        QVERIFY(index && filter);
        QCOMPARE(index->count(), 3);
        QTest::qWait(20);
        const auto before = canvas(primary_)->mapToScene(canvas(primary_)->viewport()->rect().center());
        const auto scale = canvas(primary_)->transform().m11();
        filter->setText("gAmMa");
        QCOMPARE(index->count(), 1);
        QCOMPARE(index->item(0)->data(Qt::UserRole).toString(), QString("pages/Gamma.md"));
        QTest::mouseClick(index->viewport(), Qt::LeftButton, Qt::NoModifier, index->visualItemRect(index->item(0)).center());
        QCOMPARE(primary_->location().graph.selected, QString("P:pages/Gamma.md"));
        QVERIFY(QLineF(before,canvas(primary_)->mapToScene(canvas(primary_)->viewport()->rect().center())).length() < 1);
        QCOMPARE(canvas(primary_)->transform().m11(), scale);
        QTest::mouseClick(primary_->findChild<QPushButton *>("graphOpenRight"), Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString());
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        QVERIFY(tabs_->tabText(0).contains("All pages"));
    }
    void overviewCollapseHistoryAndMiddleClick() {
        primary_->go({Location::Graph, {}, {}});
        QTest::qWait(20);
        auto *index = primary_->findChild<QListWidget *>("graphIndex");
        auto *filter = primary_->findChild<QLineEdit *>("graphFilter");
        auto *toggle = primary_->findChild<QToolButton *>("graphIndexToggle");
        QVERIFY(index && filter && toggle);
        auto *outer=window_->findChild<QToolButton *>("sidebarToggle");
        const int width=canvas(primary_)->width();
        QTest::mouseClick(outer,Qt::LeftButton);
        QTest::qWait(20);
        QVERIFY(canvas(primary_)->width()>width);
        QVERIFY(index->isVisible());
        QTest::mouseClick(outer,Qt::LeftButton);
        filter->setText("Beta");
        QTest::mouseClick(index->viewport(), Qt::MiddleButton, Qt::NoModifier,index->visualItemRect(index->item(0)).center());
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(primary_->location().key, QString());
        QTest::mousePress(index->viewport(),Qt::MiddleButton,Qt::NoModifier,index->visualItemRect(index->item(0)).center());
        filter->setText("Gamma"); // Replaces the row while the button is held.
        QTest::mouseRelease(index->viewport(),Qt::MiddleButton,Qt::NoModifier,index->visualItemRect(index->item(0)).center());
        QCOMPARE(tabs_->count(),2);
        filter->setText("Beta");
        QTest::mouseClick(toggle, Qt::LeftButton);
        QVERIFY(!index->isVisible());
        QTest::mouseClick(primary_->findChild<QToolButton *>("graphZoomIn"), Qt::LeftButton);
        const auto scale = canvas(primary_)->transform().m11();
        clickTab(1, Qt::LeftButton);
        clickTab(0, Qt::LeftButton);
        QTest::qWait(20);
        QVERIFY(!index->isVisible());
        QCOMPARE(filter->text(), QString("Beta"));
        QCOMPARE(canvas(primary_)->transform().m11(), scale);
        QTest::mouseClick(toggle, Qt::LeftButton);
        QCOMPARE(index->count(), 1);
        filter->setFocus();
        QTest::keyClick(filter, Qt::Key_Backspace);
        QCOMPARE(primary_->location().kind, Location::Graph); // Editing the filter is safe.
    }
    void overviewMapGesturesAndLocalHistory() {
        primary_->go({Location::Graph, {}, {}});
        QTest::qWait(20);
        clickGraphPage(primary_,"pages/Gamma.md");
        QCOMPARE(primary_->location().graph.selected,QString("P:pages/Gamma.md"));
        auto *evidence=primary_->findChild<QListWidget *>("graphEvidence");
        QVERIFY(evidence->count()>0);
        bool found=false;
        for (int i=0;i<evidence->count();++i) {
            if (evidence->item(i)->data(Qt::UserRole).toString()=="pages/Alpha.md" &&
                engine_.block(evidence->item(i)->data(Qt::UserRole+1).toString()).text=="[[Gamma]]") found=true;
        }
        QVERIFY(found);
        clickGraphPage(primary_,"pages/Beta.md",Qt::MiddleButton);
        QCOMPARE(tabs_->count(),2);
        QCOMPARE(primary_->location().graph.selected,QString("P:pages/Gamma.md"));
        auto *filter=primary_->findChild<QLineEdit *>("graphFilter");
        filter->setText("Gamma");
        primary_->findChild<QComboBox *>("graphSort")->setCurrentIndex(1);
        QTest::mouseClick(primary_->findChild<QPushButton *>("graphExploreLocal"),Qt::LeftButton);
        QCOMPARE(primary_->location().key,QString("pages/Gamma.md"));
        canvas(primary_)->setFocus(); QTest::keyClick(canvas(primary_),Qt::Key_Backspace);
        QTest::qWait(20);
        QCOMPARE(primary_->location().key,QString());
        QCOMPARE(primary_->location().graph.selected,QString("P:pages/Gamma.md"));
        QCOMPARE(filter->text(),QString("Gamma"));
        QCOMPARE(primary_->findChild<QComboBox *>("graphSort")->currentIndex(),1);
        QTest::mouseClick(primary_->findChild<QPushButton *>("graphOpenPage"),Qt::LeftButton);
        QCOMPARE(primary_->location().kind,Location::PageView);
        QCOMPARE(primary_->location().key,QString("pages/Gamma.md"));
        primary_->back(); QTest::qWait(20);
        auto *view=canvas(primary_);
        for (auto *item : view->scene()->items()) if (item->data(0).toString()=="P:pages/Alpha.md") {
            QTest::mouseDClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->mapFromScene(item->scenePos()));
            break;
        }
        QCOMPARE(primary_->location().kind,Location::PageView);
        QCOMPARE(primary_->location().key,QString("pages/Alpha.md"));
        primary_->back(); QTest::qWait(20);
        filter->setText("Beta");
        auto *index=primary_->findChild<QListWidget *>("graphIndex");
        const auto point=index->visualItemRect(index->item(0)).center();
        QTest::mouseClick(index->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QTest::mouseDClick(index->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QCOMPARE(primary_->location().kind,Location::PageView);
        QCOMPARE(primary_->location().key,QString("pages/Beta.md"));
    }
    void overviewPinAndReloadKeepTheWholeGraphTarget() {
        primary_->go({Location::Graph, {}, {}});
        auto *pin=window_->findChild<QToolButton *>("pinCurrent");
        QTest::mouseClick(pin,Qt::LeftButton); QVERIFY(pin->isChecked());
        window_->setSourcePath(graph_.path());
        QTest::keyClick(canvas(primary_),Qt::Key_R,Qt::ControlModifier);
        QTest::qWait(20);
        QCOMPARE(primary_->location().kind,Location::Graph);
        QCOMPARE(primary_->location().key,QString());
        QVERIFY(pin->isChecked());
        QCOMPARE(primary_->findChild<QListWidget *>("graphIndex")->count(),3);
        // Pinned replaces the page list (2026-10-28): the whole-graph pin is a row there,
        // with an empty key, and the reader stays on the graph overview.
        auto *library=window_->findChild<QListWidget *>("libraryIndex");
        QTest::mouseClick(window_->findChild<QPushButton *>("navPinned"),Qt::LeftButton);
        QVERIFY(library->isVisible());
        QCOMPARE(primary_->location().kind,Location::Graph);
        bool wholeGraphPinned=false;
        for (int i=0;i<library->count();++i)
            if (library->item(i)->data(Qt::UserRole).toInt()==Location::Graph &&
                library->item(i)->data(Qt::UserRole+1).toString().isEmpty()) wholeGraphPinned=true;
        QVERIFY2(wholeGraphPinned,"the whole-graph pin is a row in the Pinned list");
        primary_->go({Location::Graph, {}, {}});
        QTest::mouseClick(pin,Qt::LeftButton); QVERIFY(!pin->isChecked());
    }
    void unlinkedReferencesCoverAPagesAliases() {
        // Wireleaf TODO "Unlinked references for article aliases" (2026-10-30): the
        // engine's query reads the page's names table, aliases included, so a plain
        // "Crow" mention is an unlinked reference of Krow (title:: Krow, alias:: Crow).
        // Expected by hand: the two plain mentions, not the linked one, not the page itself.
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkpath("pages"));
        for (const auto &f : QList<QPair<QString, QByteArray>>{
                 {"pages/Crow.md", "title:: Krow\nalias:: [[Crow]]\n\n- the bird, Crow to his friends\n"},
                 {"pages/Notes.md", "- a crow flew by\n- [[Krow]] linked\n- Krow plain\n- [[Crow]] linked by alias\n"}}) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        Engine engine;
        QString error;
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        QStringList texts;
        for (const Block &b : engine.unlinkedReferences("Krow")) texts << b.text;
        texts.sort();
        QCOMPARE(texts, (QStringList{"Krow plain", "a crow flew by"}));
        texts.clear();
        for (const Block &b : engine.unlinkedReferences("Crow")) texts << b.text;  // by the alias
        texts.sort();
        QCOMPARE(texts, (QStringList{"Krow plain", "a crow flew by"}));
        // The alias is what carries the "crow" mention: a page without it gets only its title.
        QFile raven(root.filePath("pages/Raven.md"));
        QVERIFY(raven.open(QIODevice::WriteOnly));
        raven.write("- the other bird\n");
        raven.close();
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        QCOMPARE(engine.unlinkedReferences("Raven").size(), 0);
        QCOMPARE(engine.unlinkedReferences("Krow").size(), 2);
    }
    void favoritesEditsTouchOnlyTheVector() {
        // Hand-derived: the commented example above the live key is not the key; a string
        // with an escaped quote and a ] survives; only the vector's characters change.
        const QString edn = ";; :favorites [\"example\"]\n{:meta/version 1\n"
                            " :favorites [\"The Wise\" \"a \\\"q\\\" ]b\" \"2026-06-30\"] ; trailing\n"
                            " :journal/page-title-format \"yyyy-MM-dd\"}\n";
        QCOMPARE(Favorites::parse(edn), (QStringList{"The Wise", "a \"q\" ]b", "2026-06-30"}));
        QString error;
        QCOMPARE(Favorites::rewrite(edn, {"Only"}, &error),
                 QString(";; :favorites [\"example\"]\n{:meta/version 1\n"
                         " :favorites [\"Only\"] ; trailing\n"
                         " :journal/page-title-format \"yyyy-MM-dd\"}\n"));
        QVERIFY(error.isEmpty());
        // No key: added as the map's last entry, the rest byte for byte.
        QCOMPARE(Favorites::rewrite("{:meta/version 1\n :preferred-format :markdown}\n", {"A", "B \"q\""}, &error),
                 QString("{:meta/version 1\n :preferred-format :markdown\n :favorites [\"A\" \"B \\\"q\\\"\"]\n}\n"));
        QCOMPARE(Favorites::parse(";; :favorites [\"x\"]\n{}"), QStringList());
        QCOMPARE(Favorites::rewrite("", {"A"}, &error), QString("{:favorites [\"A\"]}\n"));
        QVERIFY(Favorites::rewrite("{:favorites nil}", {"A"}, &error).isEmpty());
        QVERIFY2(error.contains("vector"), qPrintable(error));
        QVERIFY(Favorites::rewrite("not a map", {"A"}, &error).isEmpty());
        // Names through the engine: journals are favorites by their formatted title, pages
        // by title whatever the case, as Logseq matches them.
        QTemporaryDir root;
        for (const char *dir : {"logseq", "journals", "pages"}) QVERIFY(QDir(root.path()).mkpath(dir));
        for (const auto &f : QList<QPair<QString, QByteArray>>{
                 {"logseq/config.edn", "{:journal/page-title-format \"yyyy-MM-dd\"\n"
                                       " :journal/file-name-format \"yyyy-MM-dd\"\n"
                                       " :favorites [\"2026-10-19\" \"alpha\"]}\n"},
                 {"journals/2026-10-19.md", "- Rainy\n"}, {"pages/Alpha.md", "- A\n"}}) {
            QFile file(root.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        Engine engine;
        QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        QCOMPARE(favoritePath(engine, "2026-10-19"), QString("journals/2026-10-19.md"));
        QCOMPARE(favoriteName(engine, "journals/2026-10-19.md"), QString("2026-10-19"));
        QCOMPARE(favoritePath(engine, "alpha"), QString("pages/Alpha.md"));
        QCOMPARE(favoriteName(engine, "pages/Alpha.md"), QString("Alpha"));
        QCOMPARE(favoritePath(engine, "Nowhere"), QString());
        QCOMPARE(favoritePath(engine, "2026-10-20"), QString());  // a date with no journal
    }
    void pinnedPagesAreTheGraphsFavorites() {
        // A page pin is written to logseq/config.edn's :favorites, which travels with the
        // graph (asked 2026-10-30: pins did not follow between machines); the local
        // library keeps graph and search pins only.
        const QString config = graph_.filePath("logseq/config.edn");
        QFile::remove(config);
        auto *pin = window_->findChild<QToolButton *>("pinCurrent");
        QVERIFY(!pin->isChecked());
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(pin->isChecked());
        QFile file(config);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(file.readAll()), QString("{:favorites [\"Alpha\"]}\n"));
        file.close();
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        QTest::mouseClick(window_->findChild<QPushButton *>("navPinned"), Qt::LeftButton);
        QCOMPARE(library->count(), 1);
        QCOMPARE(library->item(0)->data(Qt::UserRole + 1).toString(), QString("pages/Alpha.md"));
        // Another machine (or Logseq) rewrote the list: the next navigation picks it up.
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{:favorites [\"beta\" \"Nowhere\"]}\n");
        file.close();
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QVERIFY(pin->isChecked());
        QCOMPARE(library->count(), 1);
        QCOMPARE(library->item(0)->data(Qt::UserRole + 1).toString(), QString("pages/Beta.md"));
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        QVERIFY(!pin->isChecked());
        // Unpinning removes the name whatever its case and leaves the rest.
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(!pin->isChecked());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(file.readAll()), QString("{:favorites [\"Nowhere\"]}\n"));
        file.close();
        // A page pin from before 0.7.76 sits in the library; opening the graph moves it over.
        Library local(graph_.path());
        local.togglePin({Location::PageView, "pages/Gamma.md", {}});
        QString error;
        QVERIFY2(migratePagePins(engine_, local, &error), qPrintable(error));
        QCOMPARE(Favorites::read(graph_.path()), (QStringList{"Nowhere", "Gamma"}));
        QVERIFY(!local.pinned({Location::PageView, "pages/Gamma.md", {}}));
        QFile::remove(config);
    }
    void overviewEdgeKeepsDirectedSourceEvidence() {
        primary_->go({Location::Graph, {}, {}}); QTest::qWait(20);
        auto *view=canvas(primary_);
        bool clicked=false;
        for (auto *item : view->scene()->items()) {
            if (item->data(0).toString().startsWith("E:") && item->toolTip().startsWith("Alpha → Beta")) {
                auto *edge=static_cast<QGraphicsPathItem *>(item);
                QTest::mouseClick(view->viewport(),Qt::LeftButton,Qt::NoModifier,view->mapFromScene(edge->path().pointAtPercent(.5)));
                clicked=true; break;
            }
        }
        QVERIFY(clicked);
        QVERIFY(primary_->location().graph.selected.startsWith("E:"));
        auto *evidence=primary_->findChild<QListWidget *>("graphEvidence");
        QCOMPARE(evidence->count(),1);
        QCOMPARE(evidence->item(0)->data(Qt::UserRole).toString(),QString("pages/Alpha.md"));
        QCOMPARE(engine_.block(evidence->item(0)->data(Qt::UserRole+1).toString()).text,QString("[[Beta]]"));
        QTest::mouseClick(primary_->findChild<QPushButton *>("graphOpenRight"),Qt::LeftButton);
        QCOMPARE(secondary_->location().key,QString("pages/Beta.md"));
    }
    void overviewLayoutHandlesEmptyDisconnectedAndLargerGraphs() {
        QVERIFY(graphLayout(0,{}).isEmpty());
        QVector<std::pair<int,int>> edges;
        for (int i=0;i<700;++i) edges.push_back({i,i+1});
        QElapsedTimer timer; timer.start();
        const auto points=graphLayout(1000,edges);
        QCOMPARE(points.size(),1000);
        QSet<QPair<qint64,qint64>> distinct;
        for (const auto &p : points) {
            QVERIFY(std::isfinite(p.x()) && std::isfinite(p.y()));
            distinct.insert({qRound64(p.x()*1000),qRound64(p.y()*1000)});
        }
        QCOMPARE(distinct.size(),1000);
        qInfo("1000-page fixed layout: %lld ms",timer.elapsed());
    }
    void overviewEdgeSelectionSurvivesAnEarlierConnectionOnReload() {
        QTemporaryDir root; QVERIFY(QDir(root.path()).mkdir("pages"));
        auto write=[&root](const QString &name,const QByteArray &text) {
            QFile file(root.filePath("pages/"+name+".md"));
            return file.open(QIODevice::WriteOnly) && file.write(text)==text.size();
        };
        QVERIFY(write("A","- Empty\n")); QVERIFY(write("B","- Target\n")); QVERIFY(write("C","- [[B]]\n"));
        Engine engine; QString error; QVERIFY2(engine.open(root.path(),&error),qPrintable(error));
        GraphView graph(engine,themeFromPalette(),Settings{}.font()); graph.resize(1100,800); graph.show();
        graph.setPage({},{}); QTest::qWait(20);
        for (auto *item : graph.findChild<QGraphicsView *>("graphCanvas")->scene()->items())
            if (item->data(0).toString().startsWith("E:")) { item->setSelected(true); break; }
        const auto saved=graph.state(); QVERIFY(saved.selected.startsWith("E:"));
        QVERIFY(write("A","- [[B]]\n")); // Sorts before C → B in the new snapshot.
        QVERIFY2(engine.open(root.path(),&error),qPrintable(error));
        graph.setPage({},saved); QTest::qWait(20);
        const auto *evidence=graph.findChild<QListWidget *>("graphEvidence");
        QCOMPARE(evidence->count(),1);
        QCOMPARE(evidence->item(0)->data(Qt::UserRole).toString(),QString("pages/C.md"));
        QCOMPARE(graph.state().selected,saved.selected);
    }
    void overviewReadsOriginalGraphAndCanGiveTheMapItsSpace() {
        const auto source=qEnvironmentVariable("LEYLINE_TEST_GRAPH",graph_.path());
        Engine engine; QString error;
        QVERIFY2(engine.open(source,&error),qPrintable(error));
        Window window(engine,themeFromPalette(),Settings{}); window.resize(1400,900); window.show();
        auto *reader=window.findChild<Reader *>("primaryReader");
        QElapsedTimer timer; timer.start();
        window.go({Location::Graph,{}, {}}); QTest::qWait(20);
        qInfo("Overview query/layout/first event processing: %lld ms",timer.elapsed());
        auto *index=reader->findChild<QListWidget *>("graphIndex");
        const auto files=QDir(QDir(source).filePath("pages")).entryList({"*.md"},QDir::Files);
        QCOMPARE(index->count(),files.size());
        for (const auto &file : files) {
            bool found=false;
            for (int row=0;row<index->count();++row) if (index->item(row)->data(Qt::UserRole).toString()=="pages/"+file) found=true;
            QVERIFY2(found,qPrintable(file));
        }
        const QString name=files.contains("Alpha.md") ? QString("Alpha.md") : files.first();
        const QString target="pages/"+name;
        auto *filter=reader->findChild<QLineEdit *>("graphFilter");
        filter->setText(QFileInfo(name).completeBaseName());
        for (int row=0;row<index->count();++row) if (index->item(row)->data(Qt::UserRole).toString()==target) index->setCurrentRow(row);
        QCOMPARE(reader->location().graph.selected,"P:"+target);
        QTest::mouseClick(window.findChild<QToolButton *>("sidebarToggle"),Qt::LeftButton);
        QTest::qWait(20);
        const QString artifacts=qEnvironmentVariable("LEYLINE_TEST_ARTIFACT_DIR");
        if (!artifacts.isEmpty()) window.grab().save(QDir(artifacts).filePath("overview-real-selected.png"));
        QTest::mouseClick(reader->findChild<QToolButton *>("graphIndexToggle"),Qt::LeftButton);
        QTest::qWait(20);
        QVERIFY(!index->isVisible());
        QVERIFY(!window.findChild<QWidget *>("pageSidebar")->isVisible());
        if (!artifacts.isEmpty()) window.grab().save(QDir(artifacts).filePath("overview-real-map-only.png"));
    }
    void overviewIncludesUnlinkedPagesAndOptionalJournals() {
        QTemporaryDir root;
        QVERIFY(QDir(root.path()).mkdir("pages"));
        QVERIFY(QDir(root.path()).mkdir("journals"));
        const QList<QPair<QString,QByteArray>> files = {
            {"pages/A.md", "- [[B]]\n"}, {"pages/B.md", "- Target\n"},
            {"pages/Lone.md", "- Isolated\n"}, {"journals/2026_10_19.md", "- [[A]]\n"}};
        for (const auto &f : files) { QFile file(root.filePath(f.first)); QVERIFY(file.open(QIODevice::WriteOnly)); file.write(f.second); }
        Engine engine; QString error; QVERIFY2(engine.open(root.path(), &error), qPrintable(error));
        GraphView graph(engine, themeFromPalette(), Settings{}.font());
        graph.resize(1100,800); graph.show(); graph.setPage({}, {});
        QTest::qWait(20);
        auto *index = graph.findChild<QListWidget *>("graphIndex");
        QVERIFY(index); QCOMPARE(index->count(), 3);
        auto count = [&graph] { int n=0; for (auto *item : graph.findChild<QGraphicsView *>("graphCanvas")->scene()->items()) if (item->data(1).toBool()) ++n; return n; };
        QCOMPARE(count(), 3);
        auto *filter = graph.findChild<QLineEdit *>("graphFilter");
        filter->setText("Lone");
        QTest::mouseClick(index->viewport(), Qt::LeftButton, Qt::NoModifier,index->visualItemRect(index->item(0)).center());
        QCOMPARE(graph.state().selected, QString("P:pages/Lone.md"));
        QVERIFY(graph.findChild<QPushButton *>("graphOpenPage")->isEnabled());
        QCOMPARE(graph.findChild<QListWidget *>("graphEvidence")->count(), 0);
        graph.findChild<QCheckBox *>("graphJournals")->setChecked(true);
        QCOMPARE(count(), 4);
        filter->clear(); QCOMPARE(index->count(), 4);
    }
    void graphEvidenceAndRightOpeningKeepTheGraph() {
        primary_->openGraph();
        QTest::qWait(20);
        clickGraphPage(primary_, "pages/Gamma.md");
        auto *evidence = primary_->findChild<QListWidget *>("graphEvidence");
        QCOMPARE(evidence->count(), 1);
        QCOMPARE(evidence->item(0)->text(), QString("Alpha · Gamma"));
        QCOMPARE(engine_.block(evidence->item(0)->data(Qt::UserRole + 1).toString()).text, QString("[[Gamma]]"));
        QTest::mouseClick(primary_->findChild<QPushButton *>("graphOpenRight"), Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(secondary_->isVisible());
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(tabs_->count(), 2);
    }
    void graphHistoryAndTabsRestoreTheReadingAndGraphStates() {
        primary_->outline()->setScrollValue(180);
        primary_->openGraph();
        QTest::qWait(20);
        auto *journals = primary_->findChild<QCheckBox *>("graphJournals");
        journals->setChecked(true);
        clickGraphPage(primary_, "pages/Gamma.md");
        QTest::mouseClick(primary_->findChild<QToolButton *>("graphZoomIn"), Qt::LeftButton);
        const qreal scale = canvas(primary_)->transform().m11();
        const QString selected = primary_->location().graph.selected;
        QVERIFY(!selected.isEmpty());
        clickGraphPage(primary_, "pages/Beta.md", Qt::MiddleButton);
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(primary_->location().kind, Location::Graph);
        clickTab(1, Qt::LeftButton);
        clickTab(0, Qt::LeftButton);
        QTest::qWait(20);
        QVERIFY(journals->isChecked());
        QCOMPARE(primary_->location().graph.selected, selected);
        QVERIFY(qAbs(canvas(primary_)->transform().m11() - scale) < .00001);
        canvas(primary_)->setFocus();
        QTest::keyClick(canvas(primary_), Qt::Key_Backspace);
        QCOMPARE(primary_->location().kind, Location::PageView);
        QCOMPARE(primary_->outline()->scrollValue(), 180);
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace, Qt::ShiftModifier);
        QTest::qWait(20);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QVERIFY(journals->isChecked());
        QVERIFY(qAbs(canvas(primary_)->transform().m11() - scale) < .00001);
        QCOMPARE(primary_->location().graph.selected, selected);
    }
    void graphInputAndSharedTabPanesKeepIndependentState() {
        primary_->openGraph();
        QTest::qWait(20);
        primary_->findChild<QCheckBox *>("graphJournals")->setChecked(true);
        clickTab(0, Qt::RightButton);
        QTest::qWait(20);
        QVERIFY(primary_->findChild<QCheckBox *>("graphJournals")->isChecked());
        QVERIFY(!secondary_->findChild<QCheckBox *>("graphJournals")->isChecked());
        // A distinct center gives the earlier graph a forward entry to catch
        // accidental Shift+Backspace interception in the editable combo.
        primary_->go({Location::Graph, "pages/Gamma.md", {}});
        primary_->back();
        QTest::qWait(20);
        auto *combo = primary_->findChild<QComboBox *>("graphCenter");
        combo->lineEdit()->setFocus();
        combo->lineEdit()->setCursorPosition(0);
        QTest::keyClick(combo->lineEdit(), Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        canvas(primary_)->setFocus();
        QTest::keyClick(canvas(primary_), Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md")); // Shared history.
    }
    void aliasChipsShowAddAndRemoveAliasesAndTheFilterFindsThem() {
        // Mockup C + B (2026-10-27): a page's alias:: names are chips beside its title,
        // with a dashed "Add Alias +" (or "+" after chips) that opens a field in place;
        // an alias chip's menu removes it. Aliases complete and the sidebar filter
        // finds a page by one. Modelled on a real page: Crow.md, title:: Krow, alias:: [[Crow]].
        {
            QFile file(graph_.filePath("pages/Crow.md"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("title:: Krow\nalias:: [[Crow]]\n- Giant bear man.\n");
        }
        window_->setSourcePath(graph_.path());
        window_->activateWindow();  // Ctrl+R is a window shortcut: only an active window hears it
        QVERIFY(QTest::qWaitForWindowActive(window_.get()));
        QTest::keyClick(window_.get(), Qt::Key_R, Qt::ControlModifier);  // reload the files
        QCOMPARE(engine_.resolvePage("Crow"), QString("pages/Crow.md"));
        QCOMPARE(engine_.pageAliases("pages/Crow.md"), QStringList{"Crow"});
        window_->go({Location::PageView, "pages/Crow.md", {}});
        auto *outline = primary_->outline();
        QVERIFY(QTest::qWaitFor([outline] { return outline->rowCount() > 0 && !outline->row(0).chips.isEmpty(); }));
        const Row &title = outline->row(0);
        QCOMPARE(title.kind, RowKind::Title);
        QCOMPARE(title.aliases, QStringList{"Crow"});
        QCOMPARE(title.chips.size(), 2);
        QCOMPARE(title.chips[0].text, QString("Crow"));
        QVERIFY(!title.chips[0].add);
        QCOMPARE(title.chips[1].text, QString("+"));
        QVERIFY(title.chips[1].add);
        QVERIFY(title.chips[1].rect.left() > title.chips[0].rect.right());
        // The dashed chip opens the field in its place; Enter adds the alias to the file.
        QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, title.chips[1].rect.center());
        auto *entry = primary_->findChild<QLineEdit *>("aliasEntry");
        QVERIFY(entry && entry->isVisible());
        QCOMPARE(primary_->focusWidget(), entry);
        QTest::keyClicks(entry, "Bad: name");
        QTest::keyClick(entry, Qt::Key_Return);
        QVERIFY(entry->isVisible());  // refused: the field stays, the status says why
        entry->selectAll();
        QTest::keyClicks(entry, "Krowbar");
        QTest::keyClick(entry, Qt::Key_Return);
        QVERIFY(!entry->isVisible());
        QFile written(graph_.filePath("pages/Crow.md"));
        QVERIFY(written.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(written.readAll()), QString("title:: Krow\nalias:: [[Crow]], [[Krowbar]]\n- Giant bear man.\n"));
        written.close();  // an open handle makes Windows refuse the next save's rename-over
        QCOMPARE(engine_.resolvePage("Krowbar"), QString("pages/Crow.md"));
        QVERIFY(QTest::qWaitFor([outline] { return outline->rowCount() > 0 && outline->row(0).chips.size() == 3; }));
        QCOMPARE(outline->row(0).chips[1].text, QString("Krowbar"));
        // The sidebar filter finds Krow by its alias, and says which name matched.
        auto *search = window_->findChild<QLineEdit *>("globalSearch");
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        search->setText("krowb");
        QCOMPARE(index->count(), 1);
        QCOMPARE(index->item(0)->text(), QString("Krow  (Krowbar)"));
        search->clear();
        // A page with no alias offers the words.
        window_->go({Location::PageView, "pages/Alpha.md", {}});
        QVERIFY(QTest::qWaitFor([outline] { return outline->rowCount() > 0 && outline->row(0).chips.size() == 1; }));
        QCOMPARE(outline->row(0).chips[0].text, QString("Add Alias +"));
        QVERIFY(outline->row(0).chips[0].add);
        // Removing through the engine the way the chip's menu does.
        QString error;
        QVERIFY2(engine_.removeAlias("pages/Crow.md", "Krowbar", &error), qPrintable(error));
        QVERIFY(engine_.resolvePage("Krowbar").isEmpty());
        QFile after(graph_.filePath("pages/Crow.md"));  // a fresh handle: the writer replaced the file
        QVERIFY(after.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(after.readAll()), QString("title:: Krow\nalias:: [[Crow]]\n- Giant bear man.\n"));
    }
    void newPageButtonMakesThePageAndOpensItsFirstBlock() {
        // The + beside Pages and Ctrl+N (asked 2026-10-23, 2026-10-27): the newcomer's way
        // to a page. The engine's name rules apply; a name that is a page already just opens.
        // The button is the page-with-a-badge icon and the words "New Page"; the click
        // opens a name field above the list (G), not a dialog.
        auto *plus = window_->findChild<QToolButton *>("newPage");
        QVERIFY(plus && plus->toolTip().contains("Ctrl+N"));
        QCOMPARE(plus->text(), QString("New Page"));
        QVERIFY(!plus->icon().isNull());
        auto *entry = window_->findChild<QLineEdit *>("newPageEntry");
        auto *hint = window_->findChild<QLabel *>("newPageHint");
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        auto *status = window_->findChild<QLabel *>("windowStatus");
        QVERIFY(entry && hint && index && status);
        QVERIFY(!entry->isVisible() && !hint->isVisible());
        const int before = index->count();
        QTest::mouseClick(plus, Qt::LeftButton);
        QVERIFY(entry->isVisible() && hint->isVisible());
        QCOMPARE(window_->focusWidget(), entry);
        QTest::keyClicks(entry, "Bad: name");
        QTest::keyClick(entry, Qt::Key_Return);
        QVERIFY(!QFileInfo::exists(QDir(graph_.path()).filePath("pages/Bad: name.md")));
        QVERIFY2(!status->text().isEmpty(), "the engine's reason is shown");
        QVERIFY(entry->isVisible());  // the field stays, with the text, for a fix
        QCOMPARE(entry->text(), QString("Bad: name"));
        QCOMPARE(index->count(), before);
        entry->selectAll();
        QTest::keyClicks(entry, "  Fresh Page ");
        QTest::keyClick(entry, Qt::Key_Return);
        QCOMPARE(primary_->location().kind, Location::PageView);
        QCOMPARE(primary_->location().key, QString("pages/Fresh Page.md"));
        QVERIFY(QFileInfo::exists(QDir(graph_.path()).filePath("pages/Fresh Page.md")));
        auto *edit = primary_->findChild<QPlainTextEdit *>("blockText");
        QVERIFY2(edit && edit->isVisible(), "the first block is open for typing");
        QCOMPARE(index->count(), before + 1);
        QVERIFY(!entry->isVisible() && entry->text().isEmpty());  // done with the field
        QTest::mouseClick(plus, Qt::LeftButton);
        QVERIFY(entry->isVisible());
        // Active, as under a window manager: the window's own Escape shortcut (Find)
        // must not take the key before the field does (the suite caught this).
        window_->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window_.get()));
        QTest::keyClick(entry, Qt::Key_Escape);
        QVERIFY(!entry->isVisible() && !hint->isVisible());
        window_->newPage("Alpha");  // a page already: opens it, makes nothing
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(index->count(), before + 1);
    }
    void sidebarSectionsAndLibraryViewsAreFunctional() {
        auto *pages = window_->findChild<QToolButton *>("pagesSection");
        auto *pageIndex = window_->findChild<QListWidget *>("pageIndex");
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        auto *search = window_->findChild<QLineEdit *>("globalSearch");
        auto *title = window_->findChild<QLabel *>("graphName");
        QVERIFY(pages && pageIndex && library && search && title);
        QTest::mouseClick(pages, Qt::LeftButton);   // the Pages header collapses its list
        QVERIFY(!pageIndex->isVisible());
        QTest::mouseClick(pages, Qt::LeftButton);   // and expands it again
        QVERIFY(pageIndex->isVisible());
        auto *graphButton = window_->findChild<QPushButton *>("navGraph");
        QVERIFY(graphButton->isVisible());
        QTest::mouseClick(graphButton, Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Graph);
        // Recent and Pinned replace the page list in place, the way the graph name opens
        // the graph list (2026-10-28): the sidebar list changes, the reading pane does not.
        auto *recent = window_->findChild<QPushButton *>("navRecent");
        auto *pinned = window_->findChild<QPushButton *>("navPinned");
        QVERIFY(recent && pinned);
        QTest::mouseClick(recent, Qt::LeftButton);
        QVERIFY(library->isVisible() && !pageIndex->isVisible());
        QVERIFY(recent->isChecked());
        QCOMPARE(search->placeholderText(), QString("Filter recent"));
        QCOMPARE(primary_->location().kind, Location::Graph);  // the reader did not move
        QVERIFY(library->count() >= 1);
        QTest::mouseClick(pinned, Qt::LeftButton);  // one overlay at a time
        QVERIFY(pinned->isChecked() && !recent->isChecked());
        QVERIFY(library->isVisible());
        QCOMPARE(search->placeholderText(), QString("Filter pinned"));
        QTest::mouseClick(pinned, Qt::LeftButton);  // a second click on the lit button puts the pages back
        QVERIFY(!pinned->isChecked());
        QVERIFY(pageIndex->isVisible() && !library->isVisible());
        QCOMPARE(search->placeholderText(), QString("Filter pages"));
        QTest::mouseClick(window_->findChild<QPushButton *>("navJournals"), Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Journals);
        // The Search button is gone (mockup B, 2026-10-22): the box filters the list, and
        // its text goes to the Ctrl+K palette on Enter, on Ctrl+K, or through the offer
        // that replaces the graph name while the box has text. The box clears on hand-off.
        QVERIFY(!window_->findChild<QPushButton *>("navSearch"));
        const QString graphTitle = title->text();
        QVERIFY(!graphTitle.contains("Search all pages"));
        search->setFocus();
        search->setText("findable");
        QVERIFY2(title->text().contains("Search all pages for “findable”"), qPrintable(title->text()));
        QTest::keyClick(search, Qt::Key_Return);
        auto *paletteBox = primary_->findChild<QLineEdit *>("searchPaletteBox");
        QVERIFY(paletteBox && paletteBox->isVisible());
        QCOMPARE(paletteBox->text(), QString("findable"));
        QCOMPARE(QApplication::focusWidget(), paletteBox);
        QCOMPARE(search->text(), QString());
        QCOMPARE(title->text(), graphTitle);
        QTest::keyClick(paletteBox, Qt::Key_Escape);
        QVERIFY(!paletteBox->isVisible());
        // Ctrl+K from the page carries the box's text too.
        search->setText("Alp");
        QTest::keyClick(primary_->outline(), Qt::Key_K, Qt::ControlModifier);
        QVERIFY(paletteBox->isVisible());
        QCOMPARE(paletteBox->text(), QString("Alp"));
        QCOMPARE(search->text(), QString());
        QTest::keyClick(paletteBox, Qt::Key_Escape);
        // The offer in the title row is a link to the same hand-off.
        search->setText("Beta");
        emit title->linkActivated("palette");
        QVERIFY(paletteBox->isVisible());
        QCOMPARE(paletteBox->text(), QString("Beta"));
        QCOMPARE(search->text(), QString());
        QTest::keyClick(paletteBox, Qt::Key_Escape);
        QVERIFY(!paletteBox->isVisible());
    }
    void recentAndPinnedSwitchDirectlyAndEscapeReturnsToPages() {
        // Asked 2026-10-28: clicking Recent then Pinned switches straight to Pinned, and
        // Escape undoes the switch back to the plain page list.
        auto *pageIndex = window_->findChild<QListWidget *>("pageIndex");
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        auto *recent = window_->findChild<QPushButton *>("navRecent");
        auto *pinned = window_->findChild<QPushButton *>("navPinned");
        QVERIFY(pageIndex && library && recent && pinned);
        QTest::mouseClick(recent, Qt::LeftButton);
        QVERIFY(library->isVisible() && recent->isChecked() && !pinned->isChecked());
        QTest::mouseClick(pinned, Qt::LeftButton);  // straight to the other overlay, not via Pages
        QVERIFY(library->isVisible() && pinned->isChecked() && !recent->isChecked());
        QVERIFY(library->hasFocus());  // the list has the keys, so Escape reaches the window shortcut
        QTest::keyClick(library, Qt::Key_Escape);
        QVERIFY(pageIndex->isVisible() && !library->isVisible());
        QVERIFY(!recent->isChecked() && !pinned->isChecked());
    }
    void navCountsAndHighlightFamilies() {
        // Asked 2026-10-28: Recent/Pinned carry a live count, and a pane-opener (Journals,
        // Page graph) wears gold where a page-list swapper (Recent, Pinned) wears blue.
        auto *recent = window_->findChild<QPushButton *>("navRecent");
        auto *pinned = window_->findChild<QPushButton *>("navPinned");
        auto *journals = window_->findChild<QPushButton *>("navJournals");
        auto *pin = window_->findChild<QToolButton *>("pinCurrent");
        QVERIFY(recent && pinned && journals && pin);
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        QVERIFY(library);
        auto count = [](QPushButton *b) {
            const QString t = b->text();
            const int i = t.indexOf(QChar(0x00B7));  // "Recent · N"
            return i < 0 ? 0 : t.mid(i + 1).trimmed().toInt();
        };
        auto enabled = [](QListWidget *l) {
            int n = 0;
            for (int i = 0; i < l->count(); ++i)
                if (l->item(i)->flags() & Qt::ItemIsEnabled) ++n;
            return n;
        };
        // The Recent count equals the list it opens — the invariant, order-independent.
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QTest::mouseClick(recent, Qt::LeftButton);
        QVERIFY(count(recent) >= 2);                 // at least Alpha and Beta
        QCOMPARE(count(recent), enabled(library));
        // Pinning the current page raises Pinned's count and matches its list.
        const int pinsBefore = count(pinned);
        QTest::mouseClick(pin, Qt::LeftButton);       // pin Beta (the primary page)
        QVERIFY(pin->isChecked());                    // newly pinned, not toggled off
        QTest::mouseClick(pinned, Qt::LeftButton);    // open the Pinned list
        QCOMPARE(count(pinned), pinsBefore + 1);
        QCOMPARE(count(pinned), enabled(library));
        QTest::mouseClick(pin, Qt::LeftButton);        // unpin, leave the fixture clean
        QCOMPARE(count(pinned), pinsBefore);
        // The two families wear different checked styles: gold edge vs the blue fill.
        const Theme th = themeFromPalette();
        QVERIFY2(journals->styleSheet().contains(th.goldEdge.name()), qPrintable(journals->styleSheet()));
        QVERIFY(!recent->styleSheet().contains(th.goldEdge.name()));
        QVERIFY(recent->styleSheet().contains(th.refBg.name()));
    }
    void paneButtonStaysLitWhenClickedAgain() {
        // Asked 2026-10-28: Journals/Page graph show where the reader is, not a toggle. A
        // checkable button flips on every click, so clicking the lit one (already there)
        // must re-assert its lit state, not blank it while the reader stays put.
        auto *graph = window_->findChild<QPushButton *>("navGraph");
        auto *journals = window_->findChild<QPushButton *>("navJournals");
        QVERIFY(graph && journals);
        QTest::mouseClick(graph, Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QVERIFY(graph->isChecked());
        QTest::mouseClick(graph, Qt::LeftButton);  // already on the graph: stays there, stays lit
        QCOMPARE(primary_->location().kind, Location::Graph);
        QVERIFY2(graph->isChecked(), "Page graph blanked on a second click");
        QTest::mouseClick(journals, Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Journals);
        QVERIFY(journals->isChecked());
        QTest::mouseClick(journals, Qt::LeftButton);
        QCOMPARE(primary_->location().kind, Location::Journals);
        QVERIFY2(journals->isChecked(), "Journals blanked on a second click");
    }
    void graphNameListsGraphsAndChoosingOneOpensIt() {
        // Mockup D as a bonus (2026-10-27): a click on the sidebar's graph name lists
        // the graphs in place of the pages; one click on another opens it here.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = makeGraph(dir.path(), "First Graph", 2, 1);
        const QString second = makeGraph(dir.path(), "Second Graph", 3, 2);
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        Library::rememberGraph({}, second, 3, 2, QDateTime::currentDateTime().addDays(-2));
        Engine engine;
        QString error;
        QVERIFY2(engine.open(first, &error), qPrintable(error));
        Window window(engine, themeFromPalette(), Settings{});
        window.resize(1400, 800);
        window.setSourcePath(first);  // as main does: records the open
        window.go({Location::Journals, {}, {}});
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QCOMPARE(Library::graphs({}).value(0).path, first);
        auto *title = window.findChild<QLabel *>("graphName");
        auto *search = window.findChild<QLineEdit *>("globalSearch");
        auto *pages = window.findChild<QListWidget *>("pageIndex");
        auto *graphs = window.findChild<QListWidget *>("graphIndex");
        QVERIFY(title && search && pages && graphs);
        QCOMPARE(title->text(), QString("First Graph"));
        auto rowOf = [graphs](const QString &path) {
            for (int i = 0; i < graphs->count(); ++i)
                if (graphs->item(i)->data(Qt::UserRole).toString() == path) return i;
            return -1;
        };
        QTest::mouseClick(title, Qt::LeftButton);
        QVERIFY(graphs->isVisible());
        QVERIFY(!pages->isVisible());
        QCOMPARE(search->placeholderText(), QString("Filter graphs"));
        QVERIFY(rowOf(first) >= 0 && rowOf(second) >= 0);
        QCOMPARE(graphs->currentRow(), rowOf(first));  // the open graph
        QVERIFY2(rowTexts(graphs, rowOf(second)).join('|').contains("3 pages"), qPrintable(rowTexts(graphs, rowOf(second)).join('|')));
        // The filter box filters graphs now, and does not become the offer line.
        search->setText("second");
        QCOMPARE(graphs->count(), 1);
        QCOMPARE(rowOf(second), 0);
        QCOMPARE(title->text(), QString("First Graph"));
        // Escape in the list, or another click on the name, puts the pages back.
        graphs->setFocus();
        QTest::keyClick(graphs, Qt::Key_Escape);
        QVERIFY(!graphs->isVisible());
        QVERIFY(pages->isVisible());
        QCOMPARE(search->text(), QString());
        QCOMPARE(search->placeholderText(), QString("Filter pages"));
        QTest::mouseClick(title, Qt::LeftButton);
        QVERIFY(graphs->isVisible());
        QTest::mouseClick(title, Qt::LeftButton);
        QVERIFY(!graphs->isVisible() && pages->isVisible());
        // Choosing the other graph opens it in this window and records the open.
        QTest::mouseClick(title, Qt::LeftButton);
        const int row = rowOf(second);
        QTest::mouseClick(graphs->itemWidget(graphs->item(row))->findChild<QLabel *>(), Qt::LeftButton);  // on the name, as a pointer
        QCOMPARE(engine.path(), second);
        QCOMPARE(title->text(), QString("Second Graph"));
        QVERIFY(!graphs->isVisible() && pages->isVisible());
        QCOMPARE(pages->count(), 3);
        QCOMPARE(Library::graphs({}).value(0).path, second);
        QCOMPARE(Library::graphs({}).value(0).pages, 3);
        // With text in the box the title row is the offer: a click does not list graphs,
        // and the hand-off still takes the text to the palette.
        search->setFocus();
        search->setText("P1");
        QVERIFY2(title->text().contains("Search all pages for"), qPrintable(title->text()));
        QTest::mouseClick(title, Qt::LeftButton, {}, QPoint(2, title->height() / 2));
        QVERIFY(!graphs->isVisible());
        emit title->linkActivated("palette");
        auto *paletteBox = window.findChild<QLineEdit *>("searchPaletteBox");
        QVERIFY(paletteBox && paletteBox->isVisible());
        QCOMPARE(paletteBox->text(), QString("P1"));
        QCOMPARE(search->text(), QString());
    }
    void libraryPersistsTargetsAndSeparatesGraphs() {
        QTemporaryDir dir;
        const QString path = dir.filePath("library.sqlite");
        const Location alpha{Location::PageView, "pages/Alpha.md", {}};
        const Location beta{Location::PageView, "pages/Beta.md", {}};
        const Location gamma{Location::PageView, "pages/Gamma.md", {}};
        const Location query{Location::Search, "'quoted' 日本語 : ; DROP TABLE views;", {}};
        {
            Library library("graphA", path);
            QVERIFY(library.error().isEmpty());
            library.visit(alpha); library.visit(beta); library.visit(alpha);
            QCOMPARE(library.list(false).size(), 2);
            QCOMPARE(library.list(false)[0].key, alpha.key);
            QCOMPARE(library.list(false)[1].key, beta.key);
            library.togglePin(query);
            library.togglePin(alpha);
        }
        Library reopened("graphA", path);
        QVERIFY(reopened.pinned(query));
        QVERIFY(reopened.pinned(alpha));
        QCOMPARE(reopened.list(true).size(), 2);
        reopened.setGraph("graphB");
        QVERIFY(reopened.list(true).isEmpty());
        QVERIFY(reopened.list(false).isEmpty());
        reopened.visit(gamma); reopened.togglePin(gamma);
        reopened.setGraph("graphA");
        QVERIFY(!reopened.pinned(gamma)); // Exists only in the other graph.
        QCOMPARE(reopened.list(false).size(), 2);
        reopened.togglePin(query);
        QVERIFY(!reopened.pinned(query));
        Library unavailable("graphA", dir.path()); // A directory is not a DB file.
        QVERIFY(!unavailable.error().isEmpty());
        unavailable.visit(alpha); unavailable.togglePin(alpha);
        QVERIFY(unavailable.list(true).isEmpty());
    }
    void libraryRemembersGraphsNewestFirstAndSeedsFromViews() {
        // The chooser's rows. An older library has only views rows: the graph folders
        // they name that still exist are seeded once, with unknown counts and time.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString db = dir.filePath("library.sqlite");
        QDir root(dir.path());
        for (const char *name : {"Seeded", "One", "Two", "Later"}) QVERIFY(root.mkdir(name));
        QFile archive(dir.filePath("graph.leyline"));
        QVERIFY(archive.open(QIODevice::WriteOnly));
        archive.close();
        {
            sqlite3 *raw = nullptr;
            QCOMPARE(sqlite3_open(db.toUtf8().constData(), &raw), SQLITE_OK);
            const QString sql = QString(
                "CREATE TABLE views (graph TEXT NOT NULL, kind INTEGER NOT NULL, target TEXT NOT NULL,"
                " visited INTEGER NOT NULL DEFAULT 0, pinned INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(graph,kind,target));"
                "INSERT INTO views(graph,kind,target,visited) VALUES('%1',0,'a',1),('%1',0,'b',2),"
                "('%2',0,'a',1),('%3',0,'a',1);")
                .arg(root.filePath("Seeded"), root.filePath("Gone"), archive.fileName());
            QCOMPARE(sqlite3_exec(raw, sql.toUtf8().constData(), nullptr, nullptr, nullptr), SQLITE_OK);
            sqlite3_close(raw);
        }
        auto rows = Library::graphs(db);
        QCOMPARE(rows.size(), 1);  // not the gone folder, not the archive file, Seeded once
        QCOMPARE(rows[0].path, QFileInfo(root.filePath("Seeded")).canonicalFilePath());
        QCOMPARE(rows[0].name, QString("Seeded"));
        QCOMPARE(rows[0].pages, -1);
        QCOMPARE(rows[0].journals, -1);
        QVERIFY(!rows[0].opened.isValid());
        const QDateTime noon(QDate(2026, 10, 20), QTime(12, 0));
        Library::rememberGraph(db, root.filePath("Two"), 5, 2, noon);
        Library::rememberGraph(db, root.filePath("One"), 3, 1, noon.addSecs(3600));
        rows = Library::graphs(db);
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0].name, QString("One"));
        QCOMPARE(rows[0].pages, 3);
        QCOMPARE(rows[0].journals, 1);
        QCOMPARE(rows[0].opened, noon.addSecs(3600));
        QCOMPARE(rows[1].name, QString("Two"));
        QCOMPARE(rows[2].name, QString("Seeded"));  // never opened since: last
        // Re-opening moves a graph to the top with its new counts; a spelling of the same
        // folder through "." is the same row.
        Library::rememberGraph(db, root.filePath("Two") + "/.", 6, 3, noon.addSecs(7200));
        rows = Library::graphs(db);
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0].name, QString("Two"));
        QCOMPARE(rows[0].pages, 6);
        QCOMPARE(rows[1].name, QString("One"));
        // The seed ran once: a views row for another folder now adds no graph.
        Library later(root.filePath("Later"), db);
        later.visit({Location::Journals, {}, {}});
        QCOMPARE(Library::graphs(db).size(), 3);
    }
    void pinnedRowsOpenRealSavedTargetsInTabs() {
        // Pinned now replaces the page list (2026-10-28). A pin row opens in the primary
        // on a left click (and the pages return), or in a background tab on a middle click
        // (and the list stays). Pin a saved search and a page so both labels are known.
        auto *pin = window_->findChild<QToolButton *>("pinCurrent");
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        auto *pageIndex = window_->findChild<QListWidget *>("pageIndex");
        QVERIFY(pin && library && pageIndex);
        primary_->go({Location::Search, "findable", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(pin->isChecked());
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(pin->isChecked());
        const Location onBeta = primary_->location();
        QTest::mouseClick(window_->findChild<QPushButton *>("navPinned"), Qt::LeftButton);
        QVERIFY(library->isVisible() && !pageIndex->isVisible());
        QCOMPARE(primary_->location().key, onBeta.key);  // the reader did not move
        auto rowWith = [library](const QString &needle) {
            for (int i = 0; i < library->count(); ++i)
                if (library->item(i)->text().contains(needle)) return i;
            return -1;
        };
        auto labels = [library] {
            QStringList out;
            for (int i = 0; i < library->count(); ++i) out << library->item(i)->text();
            return out.join(" | ");
        };
        QVERIFY2(rowWith("findable") >= 0 && rowWith("Beta") >= 0, qPrintable(labels()));
        auto centerOf = [library](int row) { return library->visualItemRect(library->item(row)).center(); };
        // Middle-click a pin: a background tab, the reader and the list unchanged.
        const int tabsBefore = tabs_->count();
        QTest::mouseClick(library->viewport(), Qt::MiddleButton, Qt::NoModifier, centerOf(rowWith("findable")));
        QCOMPARE(tabs_->count(), tabsBefore + 1);
        QCOMPARE(primary_->location().key, onBeta.key);
        QVERIFY(library->isVisible());
        clickTab(tabsBefore, Qt::LeftButton);  // the new tab holds the saved search
        QCOMPARE(primary_->location().kind, Location::Search);
        QCOMPARE(primary_->location().key, QString("findable"));
        // Left-click a pin: it opens in the primary and the page list comes back.
        QVERIFY(library->isVisible());
        QTest::mouseClick(library->viewport(), Qt::LeftButton, Qt::NoModifier, centerOf(rowWith("Beta")));
        QCOMPARE(primary_->location().kind, Location::PageView);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        QVERIFY(pageIndex->isVisible() && !library->isVisible());
        // Leave the shared fixture unpinned.
        QTest::mouseClick(pin, Qt::LeftButton);  // the primary is on Beta
        QVERIFY(!pin->isChecked());
        primary_->go({Location::Search, "findable", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(!pin->isChecked());
    }
    void graphCenterReloadAndLastTabLifecycle() {
        primary_->openGraph();
        QTest::qWait(20);
        auto *combo = primary_->findChild<QComboBox *>("graphCenter");
        combo->setFocus();
        QTest::keyClick(combo, Qt::Key_Down);
        QTest::keyClick(combo, Qt::Key_Return);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        window_->setSourcePath(graph_.path());
        QTest::keyClick(canvas(primary_), Qt::Key_R, Qt::ControlModifier);
        QTest::qWait(20);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QCOMPARE(primary_->state()->cursor, 0);
        clickGraphPage(primary_, "pages/Gamma.md");
        auto *evidence = primary_->findChild<QListWidget *>("graphEvidence");
        QCOMPARE(evidence->count(), 1);
        QCOMPARE(engine_.block(evidence->item(0)->data(Qt::UserRole + 1).toString()).text, QString("[[Gamma]]"));
        clickTab(0, Qt::MiddleButton);
        QVERIFY(!primary_->state());
        QTest::mouseClick(window_->findChild<QPushButton *>("navGraph"), Qt::LeftButton);
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().kind, Location::Graph);
        QCOMPARE(primary_->location().key, QString()); // Sidebar opens the whole graph.
    }
    void openLibraryListTracksPinsAndVisitsInPlace() {
        // The Pinned and Recent lists live in the sidebar now (2026-10-28), one list, not a
        // reader view per pane. An open list refreshes in place as you pin or visit.
        auto *pin = window_->findChild<QToolButton *>("pinCurrent");
        auto *library = window_->findChild<QListWidget *>("libraryIndex");
        QVERIFY(pin && library);
        auto enabledRows = [library] {
            int n = 0;
            for (int i = 0; i < library->count(); ++i)
                if (library->item(i)->flags() & Qt::ItemIsEnabled) ++n;
            return n;
        };
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(pin->isChecked());
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(pin->isChecked());
        QTest::mouseClick(window_->findChild<QPushButton *>("navPinned"), Qt::LeftButton);
        QVERIFY(library->isVisible());
        const int pinnedShown = enabledRows();
        QVERIFY(pinnedShown >= 2);  // at least Alpha and Beta
        // Unpinning the open-and-current page drops its row in place, no reopen.
        QTest::mouseClick(pin, Qt::LeftButton);  // the primary is on Beta
        QVERIFY(!pin->isChecked());
        QCOMPARE(enabledRows(), pinnedShown - 1);
        // Recent tracks visits: a background tab is not a visit, bringing it forward is.
        QTest::mouseClick(window_->findChild<QPushButton *>("navRecent"), Qt::LeftButton);
        QVERIFY(library->isVisible());
        const int recentShown = enabledRows();
        emit primary_->newTabRequested({Location::Search, "new-unvisited-search", {}});
        QCOMPARE(enabledRows(), recentShown);
        clickTab(tabs_->count() - 1, Qt::LeftButton);
        QCOMPARE(enabledRows(), recentShown + 1);
        // Leave the shared fixture unpinned.
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        QVERIFY(!pin->isChecked());
    }
    void recentListsAPageOnceAtItsLatestVisit() {
        // Asked 2026-10-27: the same page showed twice in Recent. The owner's library
        // held "Black Viper" as an empty-page view (visited before the page existed)
        // beside pages/Black Viper.md. Visits: Alpha, Gamma, the empty-page view named
        // Alpha, Beta. Recent is Beta, Alpha, Gamma: one Alpha, at its later visit, and
        // it opens the page. Pinned still lists both pinned views.
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        primary_->go({Location::EmptyPage, "Alpha", {}});
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        primary_->go({Location::Recent, {}, {}});
        auto titles = [this] {
            QStringList out;
            for (int i = 0; i < primary_->outline()->rowCount(); ++i)
                if (primary_->outline()->row(i).kind == RowKind::Group) out << primary_->outline()->row(i).text;
            return out;
        };
        const QStringList recent = titles();
        QVERIFY2(recent.mid(0, 3) == QStringList({"Beta", "Alpha", "Gamma"}), qPrintable(recent.join(" | ")));
        QCOMPARE(recent.count("Alpha"), 1);
        QString alphaHref;
        for (int i = 0; i < primary_->outline()->rowCount(); ++i)
            if (primary_->outline()->row(i).text == "Alpha") alphaHref = primary_->outline()->row(i).target;
        emit primary_->outline()->linkActivated(alphaHref);
        QCOMPARE(primary_->location().kind, Location::PageView);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        auto *pin = window_->findChild<QToolButton *>("pinCurrent");
        QTest::mouseClick(pin, Qt::LeftButton);  // pages/Alpha.md
        primary_->go({Location::EmptyPage, "Alpha", {}});
        QTest::mouseClick(pin, Qt::LeftButton);  // the empty-page view
        primary_->go({Location::Pinned, {}, {}});
        QCOMPARE(titles().count("Alpha"), 2);
        primary_->go({Location::EmptyPage, "Alpha", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        QTest::mouseClick(pin, Qt::LeftButton);
        primary_->go({Location::Pinned, {}, {}});
        QCOMPARE(titles().count("Alpha"), 0);
    }
    void libraryRandomizedVisitsAndPinsMatchAnIndependentList() {
        QTemporaryDir dir;
        Library library("A", dir.filePath("library.sqlite"));
        const quint32 seed = QRandomGenerator::global()->generate();
        qInfo("Library randomized seed: %u", seed);
        QRandomGenerator random(seed);
        QVector<Location> targets;
        for (int i = 0; i < 12; ++i)
            targets.push_back({i % 2 ? Location::Search : Location::PageView, QString("target '%1' α").arg(i), {}});
        QVector<int> recent[2]; QSet<int> pins[2];
        for (int step = 0; step < 250; ++step) {
            const int graph = random.bounded(2), target = random.bounded(targets.size());
            library.setGraph(graph ? "B" : "A");
            if (random.bounded(2)) {
                library.visit(targets[target]);
                recent[graph].removeAll(target); recent[graph].prepend(target);
            } else {
                library.togglePin(targets[target]);
                if (pins[graph].contains(target)) pins[graph].remove(target); else pins[graph].insert(target);
            }
            const auto actualRecent = library.list(false);
            QCOMPARE(actualRecent.size(), recent[graph].size());
            for (int i = 0; i < actualRecent.size(); ++i)
                QCOMPARE(actualRecent[i].key, targets[recent[graph][i]].key);
            QCOMPARE(library.list(true).size(), pins[graph].size());
            for (int i = 0; i < targets.size(); ++i) QCOMPARE(library.pinned(targets[i]), pins[graph].contains(i));
        }
    }

    void middleLinkRetainsOriginalAndOpensBackground() {
        QCOMPARE(tabs_->count(), 1);
        middleLink(primary_);
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(tabs_->tabText(0), QString("Alpha"));
        QCOMPARE(tabs_->tabText(1), QString("Beta"));
        QCOMPARE(tabs_->currentIndex(), 0);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(!secondary_->isVisible());
    }
    void tabButtonsDoNotAccidentallySelectPrimary() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        QVERIFY(secondary_->isVisible());
        QCOMPARE(tabs_->currentIndex(), 0);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
        clickTab(1, Qt::RightButton);
        QVERIFY(!secondary_->isVisible());
        QCOMPARE(tabs_->count(), 2);
        clickTab(1, Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        clickTab(0, Qt::MiddleButton);
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
    }
    void paneNavigationAndScrollAreIndependent() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        primary_->outline()->setScrollValue(170);
        secondary_->outline()->setScrollValue(410);
        QCOMPARE(primary_->outline()->scrollValue(), 170);
        QCOMPARE(secondary_->outline()->scrollValue(), 410);
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(primary_->outline()->scrollValue(), 170);
        QCOMPARE(tabs_->tabText(1), QString("Gamma"));
        secondary_->back();
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(secondary_->outline()->scrollValue(), 410);
    }
    void tabsAndSecondaryToggleRestoreScroll() {
        middleLink(primary_);
        primary_->outline()->setScrollValue(240);
        clickTab(1, Qt::LeftButton);
        primary_->outline()->setScrollValue(470);
        clickTab(0, Qt::LeftButton);
        QCOMPARE(primary_->outline()->scrollValue(), 240);
        clickTab(1, Qt::LeftButton);
        QCOMPARE(primary_->outline()->scrollValue(), 470);
        clickTab(0, Qt::RightButton);
        secondary_->outline()->setScrollValue(360);
        clickTab(0, Qt::RightButton);
        clickTab(0, Qt::RightButton);
        QCOMPARE(secondary_->outline()->scrollValue(), 360);
        // Primary width changes when the split closes; its reading anchor is
        // preserved by resizeEvent, so its absolute pixel offset may change.
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
    }
    void sameTabCanOccupyBothPanesWithSeparateScroll() {
        clickTab(0, Qt::RightButton);
        QVERIFY(secondary_->isVisible());
        primary_->outline()->setScrollValue(160);
        secondary_->outline()->setScrollValue(380);
        QCOMPARE(primary_->outline()->scrollValue(), 160);
        QCOMPARE(secondary_->outline()->scrollValue(), 380);
        QCOMPARE(primary_->state()->history[0].scroll, 160);
        QCOMPARE(primary_->state()->history[0].rightScroll, 380);
        emit primary_->newTabRequested({Location::PageView, "pages/Beta.md", {}});
        clickTab(1, Qt::LeftButton);
        clickTab(0, Qt::LeftButton);
        QCOMPARE(primary_->outline()->scrollValue(), 160);
        QCOMPARE(secondary_->outline()->scrollValue(), 380);
        clickTab(1, Qt::RightButton);
        primary_->outline()->setScrollValue(210);
        clickTab(0, Qt::RightButton);
        QCOMPARE(secondary_->outline()->scrollValue(), 380);
        QCOMPARE(primary_->outline()->scrollValue(), 210);
        clickTab(0, Qt::RightButton);
        clickTab(0, Qt::RightButton);
        QCOMPARE(secondary_->outline()->scrollValue(), 380);
        // Same tab follows its page in both views; the scrollbars stay separate.
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        clickTab(0, Qt::RightButton);
        QVERIFY(!secondary_->isVisible());
    }
    void closingSecondaryPrimaryAndLastTabsIsSafe() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        clickTab(1, Qt::MiddleButton);
        QVERIFY(!secondary_->isVisible());
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        middleLink(primary_);
        clickTab(0, Qt::MiddleButton);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        clickTab(0, Qt::RightButton);
        clickTab(0, Qt::MiddleButton);
        QCOMPARE(tabs_->count(), 0);
        QVERIFY(!secondary_->isVisible());
        QVERIFY(!primary_->state());
        window_->openFind(); // No dangling current-tab access after closing last.
        window_->go({Location::PageView, "pages/Gamma.md", {}});
        QCOMPARE(tabs_->count(), 1);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
    }
    void paneFindAndBackgroundLinksStayLocal() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        primary_->openFind();
        secondary_->openFind();
        auto *leftFind = primary_->findChild<QLineEdit *>();
        auto *rightFind = secondary_->findChild<QLineEdit *>();
        QVERIFY(leftFind && rightFind);
        leftFind->setText("Alpha paragraph");
        rightFind->setText("Beta paragraph");
        QCOMPARE(leftFind->text(), QString("Alpha paragraph"));
        QCOMPARE(rightFind->text(), QString("Beta paragraph"));
        primary_->closeFind();
        secondary_->closeFind();
        const auto leftPage = primary_->location().key;
        middleLink(secondary_);
        QCOMPARE(tabs_->count(), 3);
        QCOMPARE(primary_->location().key, leftPage);
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
    }
    void splitterIsResizableAndOnlyTwoReadersExist() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        auto *split = window_->findChild<QSplitter *>("readerPanes");
        QVERIFY(split);
        split->setSizes({300, 700});
        QVERIFY(split->sizes()[1] > split->sizes()[0]);
        QCOMPARE(window_->findChildren<OutlineView *>().size(), 2);
    }
    void ordinaryLinksNavigateOnlyTheirOwnPane() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        secondary_->outline()->setScrollValue(0);
        QTest::qWait(20);
        // Find the rendered [[Gamma]] link by hit-testing; its pixel position
        // depends on the platform's fonts.
        QTest::mouseClick(secondary_->outline()->viewport(), Qt::LeftButton,
                         Qt::NoModifier, linkPoint(secondary_, "Gamma"));
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(tabs_->tabText(1), QString("Gamma"));
    }
    void manyBackgroundTabsDoNotCreateHiddenReaders() {
        for (int i = 0; i < 24; ++i) middleLink(primary_);
        QCOMPARE(tabs_->count(), 25);
        QCOMPARE(tabs_->currentIndex(), 0);
        QCOMPARE(window_->findChildren<OutlineView *>().size(), 2);
        tabs_->setCurrentIndex(24);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        tabs_->setCurrentIndex(0);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void closingEarlierTabKeepsSecondaryIdentity() {
        middleLink(primary_);
        middleLink(primary_);
        clickTab(2, Qt::RightButton);
        clickTab(1, Qt::MiddleButton);
        QCOMPARE(tabs_->count(), 2);
        QVERIFY(secondary_->isVisible());
        QCOMPARE(tabs_->currentIndex(), 0);
        clickTab(1, Qt::RightButton);
        QVERIFY(!secondary_->isVisible());
    }
    void reloadRefreshesAllTabsWithoutOldBlockTargets() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        window_->setSourcePath(graph_.path());
        const auto oldCount = engine_.blockCount();
        QFile file(graph_.filePath("pages/Alpha.md"));
        QVERIFY(file.open(QIODevice::Append));
        QVERIFY(file.write("- Reloaded block\n") > 0);
        file.close();
        QTest::keyClick(window_.get(), Qt::Key_R, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(engine_.blockCount(), oldCount + 1);
        QCOMPARE(tabs_->count(), 2);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(primary_->location().focus.isEmpty());
        QVERIFY(!secondary_->isVisible());
        clickTab(1, Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
    }
    void backspaceOnReadingSurfaceUsesItsOwnHistory() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        secondary_->outline()->setFocus();
        QTest::keyClick(secondary_->outline(), Qt::Key_Backspace);
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        primary_->outline()->setFocus();
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        // At the first history entry this is an ordinary no-op.
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void shiftBackspaceMovesForwardOnlyOnReadingSurfaces() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        primary_->back();
        secondary_->back();
        secondary_->outline()->setFocus();
        QTest::keyClick(secondary_->outline(), Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(secondary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        primary_->outline()->setFocus();
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace,
                        Qt::ShiftModifier | Qt::ControlModifier);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        QTest::keyClick(primary_->outline(), Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md")); // End no-op.
        primary_->back(); // Leave a forward entry available for every focus check.
        primary_->openFind();
        auto *find = primary_->findChild<QLineEdit *>();
        auto *search = window_->findChild<QLineEdit *>("globalSearch");
        QVERIFY(find && search);
        for (auto *field : {find, search}) {
            field->setText("AB");
            field->setFocus();
            QTest::keyClick(field, Qt::Key_Backspace, Qt::ShiftModifier);
            QCOMPARE(field->text(), QString("A"));
            field->setCursorPosition(0);
            QTest::keyClick(field, Qt::Key_Backspace, Qt::ShiftModifier);
            QCOMPARE(field->text(), QString("A"));
            QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        }
        QWidget editor(primary_->outline()->viewport());
        editor.setFocusPolicy(Qt::StrongFocus);
        editor.resize(100, 30);
        editor.show();
        editor.setFocus();
        QTest::keyClick(&editor, Qt::Key_Backspace, Qt::ShiftModifier);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
    }
    void backspaceInTextFieldsNeverNavigates() {
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        auto *search = window_->findChild<QLineEdit *>("globalSearch");
        QVERIFY(search);
        search->setText("AB");
        search->setFocus();
        QTest::keyClick(search, Qt::Key_Backspace);
        QCOMPARE(search->text(), QString("A"));
        search->setCursorPosition(0);
        QTest::keyClick(search, Qt::Key_Backspace);
        QCOMPARE(search->text(), QString("A"));
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        primary_->openFind();
        auto *find = primary_->findChild<QLineEdit *>();
        find->setText("AB");
        find->setFocus();
        QTest::keyClick(find, Qt::Key_Backspace);
        QCOMPARE(find->text(), QString("A"));
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        // Model a future editor inside the page, including an unhandled key
        // at its start: propagation to the read-only parent must not go back.
        QWidget editor(primary_->outline()->viewport());
        editor.setFocusPolicy(Qt::StrongFocus);
        editor.resize(100, 30);
        editor.show();
        editor.setFocus();
        QTest::keyClick(&editor, Qt::Key_Backspace);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
    }
    void historyButtonsUseMarginsAndHideUnavailableDirections() {
        auto *view = primary_->outline();
        auto *controls = view->findChild<QWidget *>("historyControls");
        auto *back = view->findChild<QToolButton *>("historyBack");
        auto *forward = view->findChild<QToolButton *>("historyForward");
        QVERIFY(controls && back && forward);
        const QRect viewport = view->viewport()->geometry();
        QVERIFY(!controls->isVisible());
        primary_->go({Location::PageView, "pages/Beta.md", {}});
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        QVERIFY(back->isVisible());
        QVERIFY(!forward->isVisible());
        QTest::mouseClick(back, Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        QVERIFY(back->isVisible());
        QVERIFY(forward->isVisible());
        QVERIFY(controls->width() <= 28); // Entirely inside the existing gutter.
        QCOMPARE(controls->mapTo(view->viewport(), QPoint()), QPoint(0, 2));
        QCOMPARE(view->viewport()->geometry(), viewport); // No toolbar/reflow.
        QTest::mouseClick(back, Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString("pages/Alpha.md"));
        QVERIFY(!back->isVisible());
        QVERIFY(forward->isVisible());
        QTest::mouseClick(forward, Qt::LeftButton);
        QCOMPARE(primary_->location().key, QString("pages/Beta.md"));
        primary_->go({Location::PageView, "pages/Alpha.md", {}});
        QVERIFY(back->isVisible());
        QVERIFY(!forward->isVisible()); // New navigation discarded forward branch.
        QCOMPARE(view->viewport()->geometry(), viewport);
    }
    void historyButtonsTargetTheirPaneAndFocusIt() {
        middleLink(primary_);
        clickTab(1, Qt::RightButton);
        primary_->go({Location::PageView, "pages/Gamma.md", {}});
        secondary_->go({Location::PageView, "pages/Gamma.md", {}});
        primary_->outline()->setFocus();
        auto *back = secondary_->outline()->findChild<QToolButton *>("historyBack");
        QVERIFY(back->isVisible());
        QTest::mouseClick(back, Qt::LeftButton);
        QCOMPARE(secondary_->location().key, QString("pages/Beta.md"));
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
        QCOMPARE(QApplication::focusWidget(), secondary_->outline());
        QTest::keyClick(secondary_->outline(), Qt::Key_Backspace);
        QCOMPARE(primary_->location().key, QString("pages/Gamma.md"));
    }
    void sidebarToggleStaysReachableAndTracksShortcuts() {
        auto *sidebar = window_->findChild<QWidget *>("pageSidebar");
        auto *toggle = window_->findChild<QToolButton *>("sidebarToggle");
        QVERIFY(sidebar && toggle);
        QVERIFY(sidebar->isVisible());
        QVERIFY(toggle->isChecked());
        const int y = primary_->outline()->mapTo(window_.get(), QPoint()).y();
        QTest::mouseClick(toggle, Qt::LeftButton);
        QVERIFY(!sidebar->isVisible());
        QVERIFY(toggle->isVisible());
        QVERIFY(!toggle->isChecked());
        QCOMPARE(primary_->outline()->mapTo(window_.get(), QPoint()).y(), y);
        QTest::mouseClick(toggle, Qt::LeftButton);
        QVERIFY(sidebar->isVisible());
        QVERIFY(toggle->isChecked());
        QTest::keyClick(primary_->outline(), Qt::Key_B, Qt::ControlModifier);
        QVERIFY(!sidebar->isVisible());
        QVERIFY(!toggle->isChecked());
        // Ctrl+K no longer reopens the sidebar: it is the search palette
        // (2026-10-21). Ctrl+B still does.
        QTest::keyClick(primary_->outline(), Qt::Key_K, Qt::ControlModifier);
        QVERIFY(!sidebar->isVisible());
        auto *paletteBox = primary_->findChild<QLineEdit *>("searchPaletteBox");
        QVERIFY(paletteBox && paletteBox->isVisible());
        QTest::keyClick(paletteBox, Qt::Key_Escape);
        QTest::keyClick(primary_->outline(), Qt::Key_B, Qt::ControlModifier);
        QVERIFY(sidebar->isVisible());
        QVERIFY(toggle->isChecked());
    }
    void sidebarStartupAndAutomaticCollapseAreConsistent() {
        auto *sidebar = window_->findChild<QWidget *>("pageSidebar");
        auto *toggle = window_->findChild<QToolButton *>("sidebarToggle");
        window_->resize(900, 800);
        QCoreApplication::processEvents();
        QVERIFY(!sidebar->isVisible());
        QVERIFY(!toggle->isChecked());
        QTest::mouseClick(toggle, Qt::LeftButton);
        window_->resize(850, 800);
        QCoreApplication::processEvents();
        QVERIFY(sidebar->isVisible()); // Manual choice wins over automatic hiding.
        Window unopened(engine_, themeFromPalette(), Settings{});
        unopened.resize(1400, 800);
        unopened.go({Location::PageView, "pages/Alpha.md", {}});
        unopened.toggleSidebar(); // Same pre-show path as --no-sidebar.
        unopened.show();
        QCoreApplication::processEvents();
        QVERIFY(!unopened.findChild<QWidget *>("pageSidebar")->isVisible());
        QVERIFY(!unopened.findChild<QToolButton *>("sidebarToggle")->isChecked());
    }
};

// QSettings fixes its user path when the first QSettings object is made, which
// QApplication's construction does, so a private XDG_CONFIG_HOME set in
// initTestCase never reached it: Window::setSourcePath wrote graph/lastSource
// into the owner's real ~/.config (bitten 2026-10-21). Settings use the ini
// format explicitly (the registry on Windows cannot be moved), so its user path
// set here, before the application, is where every suite's settings go.
int main(int argc, char **argv) {
    static QTemporaryDir settingsHome;
    for (const char *name : {"XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"}) {
        const QString dir = settingsHome.filePath(QString::fromLatin1(name).mid(4).toLower());
        QDir().mkpath(dir);
        qputenv(name, dir.toUtf8());
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsHome.filePath("config_home"));
    #ifdef Q_OS_WIN
    // Windows ignores XDG_DATA_HOME. Keep synthetic caches out of the real profile.
    const auto normalData = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    QStandardPaths::setTestModeEnabled(true);
    const auto testData = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (QDir::cleanPath(testData) == QDir::cleanPath(normalData)) {
        qCritical("Refusing tests in the normal application data directory");
        return 2;
    }
    // Qt's test mode is one fixed folder, not a fresh one per run as the XDG dirs are on
    // Linux: the previous run's library, recent graphs and personal word list came back
    // in the next run (2026-11-01). Start from nothing, inside the test folder only.
    if (!QDir(QDir(testData).filePath("leyline")).removeRecursively()) qWarning("could not clear the test data folder");
    qInfo("Windows test data: %s", qPrintable(testData));
    #endif
    QApplication app(argc, argv);
    Navigation test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "navigation.moc"
