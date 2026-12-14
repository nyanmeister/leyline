#include "block_editor.h"
#include "math_preview.h"
#include "rows.h"  // isPreBlockId / preBlockSentinel
#include "spelling.h"
#include <QSyntaxHighlighter>
#include "tabbar.h"
#include "window.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QTimeZone>
#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QImage>
#include <QMimeData>
#include <QRegularExpression>
#include <QUrl>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QInputMethodEvent>
#include "text_fold.h"
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTextBlock>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTextLayout>
#include <QMenu>
#include <QContextMenuEvent>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QSettings>
#include <QtTest>
#include <QToolButton>
#include <algorithm>
#include <sqlite3.h>

class Editing : public QObject {
    Q_OBJECT
    QTemporaryDir root_;
    Engine engine_;
    std::unique_ptr<Window> window_;
    Reader *reader_ = nullptr;
    const QByteArray original_ =
        "- north south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n";
    QString source() const { return root_.filePath("pages/A.md"); }
    QByteArray read() const {
        QFile file(source());
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }
    bool write(const QString &name, const QByteArray &bytes) {
        QFile file(root_.filePath("pages/" + name + ".md"));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }
    void openEdit(Reader *reader, bool start = true) {
        reader->window()->raise();
        reader->window()->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(reader->window()));
        auto *outline = reader->outline();
        outline->setScrollValue(0);
        QTest::qWait(20);
        auto *viewport = outline->viewport();
        for (int y = 60; y < 180; y += 2) {
            QTest::mouseMove(viewport, QPoint(viewport->width() / 2, y));
            if (viewport->cursor().shape() == Qt::IBeamCursor) {
                QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier,
                                  QPoint(viewport->width() / 2, y));
                QCoreApplication::processEvents();
                if (start) {
                    auto *edit = text(reader);
                    QVERIFY(edit);
                    QTest::keyClick(edit, Qt::Key_Home, Qt::ControlModifier);
                }
                return;
            }
        }
        QFAIL("No visible editable block found");
    }
    QPlainTextEdit *text(Reader *reader) {
        return reader->findChild<QPlainTextEdit *>("blockText");
    }
    QPlainTextEdit *liveText(Reader *reader) {
        for (auto *edit : reader->findChildren<QPlainTextEdit *>("blockText"))
            if (edit->isVisible())
                return edit;
        return nullptr;
    }
    void setCaret(QPlainTextEdit *edit, int at) {
        auto cursor = edit->textCursor();
        cursor.setPosition(at);
        edit->setTextCursor(cursor);
        edit->ensureCursorVisible();
    }
    void selectRange(QPlainTextEdit *edit, int from, int to) {
        auto cursor = edit->textCursor();
        cursor.setPosition(from);
        cursor.setPosition(to, QTextCursor::KeepAnchor);
        edit->setTextCursor(cursor);
    }
    QListWidget *visiblePopup() {
        for (auto *popup : window_->findChildren<QListWidget *>("completerPopup"))
            if (popup->isVisible())
                return popup;
        return nullptr;
    }
    int caretX(QPlainTextEdit *edit) {
        return edit->viewport()->mapToGlobal(edit->cursorRect().topLeft()).x();
    }
    void controlSql(const char *sql) {
        const auto path =
            QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                .filePath("leyline/files.sqlite")
                .toUtf8();
        sqlite3 *db = nullptr;
        QCOMPARE(sqlite3_open(path.constData(), &db), SQLITE_OK);
        const int result = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        sqlite3_close(db);
        QCOMPARE(result, SQLITE_OK);
    }
  private slots:
void enterAtTheEndOfAFoldedParentAddsASiblingBelowItsSubtree() {
    // Logseq: Enter at the end of a collapsed block adds a sibling after its hidden
    // children (asked 2026-10-30; 0.7.75 put an invisible first child under the fold,
    // and the fold popped open to show it). Expected bytes by hand.
    const QByteArray original("- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- After\n");
    QVERIFY(write("A", original));
    QString error;
    QVERIFY(engine_.open(root_.path(), &error));
    reader_->refresh();
    const auto blocks = engine_.blocks("pages/A.md");
    QCOMPARE(blocks.size(), 4);
    auto shownBlocks = [this] {
        int n = 0;
        for (const Row &r : reader_->outline()->rows())
            if (r.kind == RowKind::Block) ++n;
        return n;
    };
    QCOMPARE(shownBlocks(), 2);  // Parent (folded), After
    emit reader_->outline()->editRequested(blocks[0].id, 0);
    QTRY_VERIFY(liveText(reader_));
    QCOMPARE(liveText(reader_)->toPlainText(), QString("Parent"));
    setCaret(liveText(reader_), 6);  // end of "Parent", before the property line
    QTest::keyClick(liveText(reader_), Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n  collapsed:: true\n\t- Child\n\t\t- Grand\n- \n- After\n"), 5000);
    QTRY_VERIFY(liveText(reader_) && liveText(reader_)->toPlainText().isEmpty());
    QCOMPARE(shownBlocks(), 3);  // the parent stays folded; the new sibling is in view
    QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(read(), original, 5000);
    QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
    QTRY_VERIFY(!liveText(reader_));
    // Opened by its bullet (an origin-page fold writes the file: collapsed:: goes): Enter
    // at the same place makes a first child, as an open parent always did.
    QString foldKey;
    bool sourceFold = false;
    for (const Row &r : reader_->outline()->rows())
        if (r.kind == RowKind::Block && r.folded) { foldKey = r.foldKey; sourceFold = r.sourceFold; }
    QVERIFY(!foldKey.isEmpty() && sourceFold);
    emit reader_->outline()->foldToggled(foldKey, true, sourceFold);
    QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Child\n\t\t- Grand\n- After\n"), 5000);
    QTRY_COMPARE(shownBlocks(), 4);
    emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, 0);
    QTRY_VERIFY(liveText(reader_));
    QCOMPARE(liveText(reader_)->toPlainText(), QString("Parent"));
    setCaret(liveText(reader_), 6);
    QTest::keyClick(liveText(reader_), Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- \n\t- Child\n\t\t- Grand\n- After\n"), 5000);
}
void enterOutdentsAnEmptyFinalChildAndTheSwitchDisablesIt() {
    const QByteArray original("- Parent\n\t- Child\n\t- \n- After\n");
    QVERIFY(write("A", original));
    QString error;
    QVERIFY(engine_.open(root_.path(), &error));
    reader_->refresh();
    emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, 0);
    QTRY_VERIFY(liveText(reader_));
    QTest::keyClick(liveText(reader_), Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Child\n- \n- After\n"), 5000);
    QVERIFY(liveText(reader_)->toPlainText().isEmpty());
    QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(read(), original, 5000);
    Settings settings;
    settings.outdentOnEnter = false;
    reader_->applySettings(settings);
    QTest::keyClick(liveText(reader_), Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Child\n\t- \n\t- \n- After\n"), 5000);
}
    void attributesStayOutOfTheEditorAndEnterAtItsEndMakesASibling() {
        // The 2026-11-04 screenshot: a DONE block with hidden children showed
        // "collapsed:: true" as a second line in its editor, and Enter at the end of that
        // line was refused ("Place the caret in block text…"). Logseq keeps collapsed::
        // and id:: out of the editor; the engine view now does too (0.7.31), so the end of
        // the text is the content end and Enter there lands a sibling below the folded
        // subtree. "View block attributes in-line" shows the raw block again, and the
        // rendered rows list the two keys with the other properties. Bytes by hand.
        const QByteArray original(
            "- DONE Task\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- After\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        const auto blocks = engine_.blocks("pages/A.md");
        QCOMPARE(blocks.size(), 3);
        auto firstRow = [this] {
            for (const Row &r : reader_->outline()->rows())
                if (r.kind == RowKind::Block && r.doc) return r.doc->toPlainText();
            return QString();
        };
        QVERIFY(!firstRow().contains("collapsed"));
        QVERIFY(!firstRow().contains("6987e31a"));
        emit reader_->outline()->editRequested(blocks[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("DONE Task"));
        setCaret(liveText(reader_), 9);
        QTest::keyClick(liveText(reader_), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            read(),
            QByteArray("- DONE Task\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- \n- After\n"),
            5000);
        QTRY_VERIFY(liveText(reader_) && liveText(reader_)->toPlainText().isEmpty());
        QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), original, 5000);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        // Typing at the visible end lands before the hidden lines, not after them.
        emit reader_->outline()->editRequested(blocks[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        setCaret(liveText(reader_), 9);
        QTest::keyClicks(liveText(reader_), " now");
        QTRY_COMPARE_WITH_TIMEOUT(
            read(),
            QByteArray("- DONE Task now\n  collapsed:: true\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- After\n"),
            5000);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        Settings shown;
        shown.showAttributes = true;
        reader_->applySettings(shown);
        QTRY_VERIFY(firstRow().contains("collapsed: true"));
        QVERIFY(firstRow().contains("id: 6987e31a-b962-425a-ad5d-35200975c732"));
        emit reader_->outline()->editRequested(blocks[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(),
                 QString("DONE Task now\ncollapsed:: true\nid:: 6987e31a-b962-425a-ad5d-35200975c732"));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        reader_->applySettings(Settings());
        QTRY_VERIFY(!firstRow().contains("collapsed"));
    }
    void backspaceAtTheStartJoinsOntoTheBlockAboveAndTheSwitchDisablesIt() {
        // Logseq: Backspace at the start of a block joins it onto the block above, its
        // children going with it; Delete at the end of a block pulls the one below up the
        // same way (asked 2026-11-04). The engine refuses when both blocks have children.
        // Off, both keys fall back to removing only an empty neighbour. Bytes by hand.
        const QByteArray original("- Alpha\n- Beta\n\t- Kid\n- Gamma\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        const QByteArray joined("- AlphaBeta\n\t- Kid\n- Gamma\n");
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Beta"));
        setCaret(liveText(reader_), 0);
        QTest::keyClick(liveText(reader_), Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(read(), joined, 5000);
        QTRY_VERIFY(liveText(reader_) && liveText(reader_)->toPlainText() == "AlphaBeta");
        QCOMPARE(liveText(reader_)->textCursor().position(), 5);
        QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), original, 5000);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        // Delete at the end of Alpha: the same join from the other side.
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Alpha"));
        setCaret(liveText(reader_), 5);
        QTest::keyClick(liveText(reader_), Qt::Key_Delete);
        QTRY_COMPARE_WITH_TIMEOUT(read(), joined, 5000);
        QTRY_VERIFY(liveText(reader_) && liveText(reader_)->toPlainText() == "AlphaBeta");
        QCOMPARE(liveText(reader_)->textCursor().position(), 5);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        // Both blocks with children: refused, nothing written, the editor stays put.
        const QByteArray nested("- P\n\t- Beta\n\t\t- Kid\n\t- S\n");
        QVERIFY(write("A", nested));
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Beta"));
        setCaret(liveText(reader_), 0);
        QTest::keyClick(liveText(reader_), Qt::Key_Backspace);
        QTest::qWait(400);
        QCOMPARE(read(), nested);
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Beta"));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        QTRY_VERIFY(!liveText(reader_));
        // The switch off: Backspace at the start of a block beside a nonempty one does nothing.
        QVERIFY(write("A", original));
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        Settings off;
        off.mergeOnBackspace = false;
        reader_->applySettings(off);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(liveText(reader_));
        setCaret(liveText(reader_), 0);
        QTest::keyClick(liveText(reader_), Qt::Key_Backspace);
        QTest::qWait(400);
        QCOMPARE(read(), original);
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Beta"));
        reader_->applySettings(Settings());
    }
    void undoGroupingSettingReachesTheLiveEditor() {
        // The Advanced "Undo groups edits by" setting (asked 2026-10-29) must reach the
        // engine for the editor that is open. Word and keystroke are told apart from the
        // default (pause) with no real delay: in word mode a space ends the group, so one
        // Ctrl+Z undoes only the second word; in keystroke mode one Ctrl+Z undoes a single
        // character. Under pause, fast typing is one group and a single Ctrl+Z would clear
        // the whole block, so each expectation below fails if the setting is ignored.
        const QByteArray original("- \n- \n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();

        Settings word;
        word.undoGrouping = "word";
        reader_->applySettings(word);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QTest::keyClicks(liveText(reader_), "cat dog");
        QTRY_COMPARE_WITH_TIMEOUT(liveText(reader_)->toPlainText(), QString("cat dog"), 2000);
        QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(liveText(reader_)->toPlainText(), QString("cat "), 2000);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4

        Settings keystroke;
        keystroke.undoGrouping = "keystroke";
        reader_->applySettings(keystroke);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QTest::keyClicks(liveText(reader_), "cat");
        QTRY_COMPARE_WITH_TIMEOUT(liveText(reader_)->toPlainText(), QString("cat"), 2000);
        QTest::keyClick(liveText(reader_), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(liveText(reader_)->toPlainText(), QString("ca"), 2000);
    }
    void pastedRemoteImageUrlDownloadsToAssetsWithASourceProperty() {
        // A bare remote image URL on the clipboard (asked 2026-10-29, Wireleaf line 22):
        // when "Fetch remote images" is on, download it into assets like Logseq does and
        // keep the URL as a source:: property; when off, leave it as plain text, no fetch.
        QByteArray png;
        {
            QImage image(2, 2, QImage::Format_ARGB32);
            image.fill(Qt::red);
            QBuffer buffer(&png);
            buffer.open(QIODevice::WriteOnly);
            image.save(&buffer, "PNG");
        }
        QTcpServer server;
        int served = 0;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&server, &png, &served] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &png, &served] {
                socket->readAll();  // the request line is irrelevant for this stub
                ++served;
                const QByteArray head = "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: "
                                        + QByteArray::number(png.size()) + "\r\nConnection: close\r\n\r\n";
                socket->write(head + png);
                socket->flush();
                socket->disconnectFromHost();
            });
        });
        const QString url = QStringLiteral("http://127.0.0.1:%1/photo.png").arg(server.serverPort());

        QVERIFY(write("A", QByteArray("- \n- \n")));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, 0);
        QTRY_VERIFY(liveText(reader_));

        QApplication::clipboard()->setText(url);
        QTest::keyClick(liveText(reader_), Qt::Key_V, Qt::ControlModifier);

        // The download is async: wait for the image markdown, then check the whole shape.
        QTRY_VERIFY_WITH_TIMEOUT(liveText(reader_)->toPlainText().contains("![](../assets/"), 5000);
        const QString block = liveText(reader_)->toPlainText();
        QVERIFY2(block.contains(QStringLiteral("\nsource:: ") + url), qPrintable(block));
        const QString name =
            QRegularExpression("\\.\\./assets/([^) ]+\\.png)").match(block).captured(1);
        QVERIFY(name.startsWith("photo_"));  // the URL stem plus the bytes' sha256
        QFile asset(QDir(root_.path()).filePath("assets/" + name));
        QVERIFY(asset.open(QIODevice::ReadOnly));
        QCOMPARE(asset.readAll(), png);  // the served bytes, stored verbatim
        QCOMPARE(served, 1);

        // Gating: with remote images off, the same paste stays plain text and never fetches.
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        Settings off;
        off.remoteImages = false;
        reader_->applySettings(off);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QApplication::clipboard()->setText(url);
        QTest::keyClick(liveText(reader_), Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(liveText(reader_)->toPlainText(), url, 2000);
        QTest::qWait(150);  // give any erroneous fetch time to arrive
        QCOMPARE(served, 1);  // still only the first request
        QVERIFY(!liveText(reader_)->toPlainText().contains("assets/"));
    }
    void outdentAdoptsLaterSiblingsWhenTheSwitchIsOnAndRefusesWhenOff() {
        // Asked 2026-10-26 ("bypass indentation logic"): Logseq's default outdent.
        // Expected bytes by hand: First leaves Parent; Last keeps its own bytes, so
        // it is First's child now, Grandchild still under Last.
        const QByteArray original("- Parent\n\t- First\n\t- Last\n\t\t- Grandchild\n- After\n");
        const QByteArray adopted("- Parent\n- First\n\t- Last\n\t\t- Grandchild\n- After\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QSignalSpy messages(reader_, &Reader::warning);  // refusals and failed saves since 0.7.63
        QTest::keyClick(edit, Qt::Key_Backtab, Qt::ShiftModifier);  // off: refused, with the reason
        QCOMPARE(read(), original);
        QVERIFY(std::any_of(messages.cbegin(), messages.cend(), [](const QList<QVariant> &m) {
            return m.first().toString().contains("later siblings");
        }));
        Settings settings;
        settings.adoptSiblings = true;
        reader_->applySettings(settings);
        QTest::keyClick(edit, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(read(), adopted);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(read(), original);
        // The selection path takes the same switch: First selected, Shift+Tab.
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        QTest::keyClick(outline, Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), adopted, 5000);
    }
    void aTopLevelSelectionsShiftTabAndAFirstBlocksTabAreSilentNoOps() {
        // Found by Sol 2026-10-27: the engine already answered "nothing to do"; the
        // bridge turned that into "These blocks are already at the top level" and
        // "No block above to move these under". The inline editor was silent all along.
        const QByteArray original("- First\n- Second\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        QSignalSpy messages(reader_, &Reader::warning);  // refusals and failed saves since 0.7.63
        QTest::keyClick(outline, Qt::Key_Backtab, Qt::ShiftModifier);
        QTest::keyClick(outline, Qt::Key_Tab);
        QTest::qWait(100);
        QCOMPARE(read(), original);
        QVERIFY(messages.isEmpty());
        QVERIFY(outline->hasSelection());
    }
    void aBareHeadingFirstLineIsANormalFirstBlockNotAPreBlock() {
        // Asked 2026-10-29: a page whose first line is a bare heading (no `- `) is a
        // malformed first bullet, NOT a special pre-block row. The engine (Sol) now parses
        // it as a normal block 0; the shell renders it as an ordinary bullet. RowKind::
        // PreBlock is never emitted on the default path. Merely viewing the page must not
        // repair the file (repair happens only on an edit-save). #Morgan tag stays live.
        const QByteArray original("## Bare heading #Morgan\n\t- First\n\t- Last\n- Later\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        for (int i = 0; i < outline->rowCount(); ++i)
            QVERIFY2(outline->row(i).kind != RowKind::PreBlock, "no pre-block row should remain");
        const auto blocks = engine_.blocks("pages/A.md");
        QCOMPARE(blocks[0].text, QString("## Bare heading #Morgan"));  // block 0 is the heading
        int row0 = -1;
        for (int i = 0; i < outline->rowCount(); ++i)
            if (outline->row(i).kind == RowKind::Block && outline->row(i).id == blocks[0].id) row0 = i;
        QVERIFY2(row0 >= 0, "the heading renders as a normal block row");
        QVERIFY(outline->row(row0).markup && outline->row(row0).markup->heading == 2);
        QCOMPARE(read(), original);  // viewing did not touch the file
    }

    void clickingTheBareFirstLineRepairsItToABulletOnSave() {
        // The bare heading is block 0, clickable like any block (no pre-block sentinel).
        // Editing it saves the file with the repaired `- ` prepended; the bullets below
        // keep their exact bytes and ids. (Tested by the owner 2026-10-29.)
        const QByteArray original("## Heading text\n- First\n- Last\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        const auto blocksBefore = engine_.blocks("pages/A.md");
        QCOMPARE(blocksBefore[0].text, QString("## Heading text"));
        int target = -1;
        for (int i = 0; i < outline->rowCount(); ++i)
            if (outline->row(i).id == blocksBefore[0].id) target = i;
        QVERIFY2(target >= 0, "block 0 has a row");
        // Click it the way a user would, through the real hit-test. anchorAt fills
        // rowIndex for any row under the point; click the row's vertical centre.
        reader_->window()->raise();
        reader_->window()->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(reader_->window()));
        outline->setScrollValue(0);
        QTest::qWait(20);
        auto *viewport = outline->viewport();
        const int x = viewport->width() / 2;
        int firstY = -1, lastY = -1;
        for (int y = 2; y < viewport->height(); ++y) {
            int rowIndex = -1;
            bool onBullet = false;
            outline->anchorAt(QPoint(x, y), &rowIndex, &onBullet);
            if (rowIndex == target) {
                if (firstY < 0) firstY = y;
                lastY = y;
            }
        }
        QVERIFY2(firstY >= 0, "first-line row not locatable by hit-test");
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier,
                          QPoint(x, (firstY + lastY) / 2));
        QCoreApplication::processEvents();
        auto *edit = liveText(reader_);
        QVERIFY2(edit, "clicking the bare first line should open an editor on it");
        // It is an ordinary block editor, not the dormant pre-block path.
        auto *be = reader_->findChild<BlockEditor *>("blockEditor");
        QVERIFY(be);
        QVERIFY2(!isPreBlockId(be->blockId()), "block 0 is a normal block, not a pre-block");
        QTest::keyClick(edit, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(edit, "## New heading");
        QVERIFY(reader_->finishEditing());
        // Repaired to a bullet; the bullets below keep their exact bytes and order. (Ids
        // materialize to positional source: ids on first edit, as for any id-less block,
        // so the saved BYTES — not an id comparison — are the check; no id:: is written.)
        QCOMPARE(read(), QByteArray("- ## New heading\n- First\n- Last\n"));
    }

    void aMultiLineBareFirstBlockRepairsAndKeepsItsMalformedMetaLine() {
        // Vanya's real shape: a bare heading AND a malformed "-*meta*" line (no space
        // after the dash, so not a bullet) are both block 0's text — one multi-line block.
        // Editing the heading and saving repairs only the first line to a bullet; the
        // malformed continuation and the real bullet below stay byte-for-byte.
        const QByteArray original("## Vanya\n-*meta*\n- real\n");
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        for (int i = 0; i < outline->rowCount(); ++i)
            QVERIFY2(outline->row(i).kind != RowKind::PreBlock, "no pre-block row should remain");
        const auto blocks = engine_.blocks("pages/A.md");
        QCOMPARE(blocks[0].text, QString("## Vanya\n-*meta*"));  // both lines, one block
        QCOMPARE(read(), original);  // viewing did not repair
        emit outline->editRequested(blocks[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("## Vanya\n-*meta*"));
        setCaret(edit, 8);  // end of "## Vanya"
        QTest::keyClicks(edit, " X");
        QVERIFY(reader_->finishEditing());
        QCOMPARE(read(), QByteArray("- ## Vanya X\n-*meta*\n- real\n"));  // only the heading gains "- "
    }

    // Tag completion (lab round 1, option B, 2026-10-21). Expected bytes worked
    // out by hand from the typed keys, not read off the completer.
    void completingASpacedTagWithEnterWritesABracketedReference() {
        // " #Lyza B" keeps matching "Lyza Bauer" across the space; Enter accepts
        // it as #[[Lyza Bauer]] and does NOT split the block (one line stays one).
        QVERIFY(write("Lyza Bauer", "- a page\n"));
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " #Lyza B");
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- north south #[[Lyza Bauer]]\n"), 5000);
    }
    void completingABracketReferenceWithTabDoesNotIndent() {
        // "[[Lyz" + Tab: the popup takes the Tab, so the block is completed, not indented.
        QVERIFY(write("Lyza Bauer", "- a page\n"));
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " [[Lyz");
        QTest::keyClick(edit, Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- north south [[Lyza Bauer]]\n"), 5000);
    }
    void aTagMatchingNoPageLeavesEnterAsTheSplit() {
        // " #Lyza did": no page matches once "did" is typed, the popup is gone,
        // and Enter is the ordinary block split: two blocks, the first untouched.
        QVERIFY(write("Lyza Bauer", "- a page\n"));
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " #Lyza did");
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(read().count('\n') == 2, 5000);
        QVERIFY2(read().startsWith("- north south #Lyza did\n"), read().constData());
    }
    // Empty pages last (asked 2026-10-27): "Lyza Aa" sorts first alphabetically
    // but has no blocks, so it goes below every populated match, including the
    // inner match "Old Lyza" that ranks below the prefix matches.
    void completionListsEmptyPagesAfterEveryPageWithContent() {
        QVERIFY(write("Lyza Aa", ""));
        QVERIFY(write("Lyza Cole", "- a page\n"));
        QVERIFY(write("Lyza Bauer", "- a page\n"));
        QVERIFY(write("Old Lyza", "- a page\n"));
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " [[Lyz");
        QListWidget *popup = visiblePopup();
        QVERIFY(popup);
        QStringList rows;
        for (int i = 0; i < popup->count(); ++i)
            rows << popup->item(i)->data(Qt::UserRole).toString();
        QCOMPARE(rows, QStringList({"Lyza Bauer", "Lyza Cole", "Old Lyza", "Lyza Aa"}));
    }
    void misspelledWordsAreUnderlinedExceptInReferencesTagsCodeAndLinks() {
        // Asked 2026-10-23. Expected marks worked out by hand: of the five "Teh"s only
        // the bare one is prose; the reference, the tag, the code span and the link are
        // never checked, nor is a property line. Learning a word clears it and keeps it.
        if (!Spelling::instance().available()) QSKIP("no hunspell dictionary on this machine");
        openEdit(reader_);
        auto *edit = liveText(reader_);
        auto *editor = reader_->findChild<BlockEditor *>();
        QVERIFY(edit && editor);
        edit->selectAll();
        editor->insertAtCaret("Teh quick [[Teh]] #Teh `Teh` http://teh.example/Teh fox's");
        auto marked = [edit] {
            QStringList out;
            const QTextBlock block = edit->document()->firstBlock();
            for (const QTextLayout::FormatRange &r : block.layout()->formats())
                if (r.format.underlineStyle() == QTextCharFormat::SpellCheckUnderline) out << block.text().mid(r.start, r.length);
            return out;
        };
        QTRY_COMPARE(marked(), QStringList{"Teh"});
        int start = -1, length = 0;
        QCOMPARE(Spelling::wordAt(edit->document()->firstBlock().text(), 2, &start, &length), QString("Teh"));
        QCOMPARE(start, 0);
        QCOMPARE(length, 3);
        QVERIFY(Spelling::wordAt("alias:: [[Teh]], teh", 18, nullptr, nullptr).isEmpty());
        QCOMPARE(Spelling::words("fox's 3rd  Café").size(), 2);  // no digits; accents are letters
        // TeX is not prose: nothing inside a formula, and no \command anywhere.
        auto wordsOf = [](const QString &text) {
            QStringList out;
            for (const auto &[start, length] : Spelling::words(text)) out << text.mid(start, length);
            return out;
        };
        QCOMPARE(wordsOf("energy $E=mc^2$ and $$\\frac{rise}{run}$$ here"), QStringList({"energy", "and", "here"}));
        QCOMPARE(wordsOf("\\begin{aligned} speed &= \\frac{dist}{time}"), QStringList({"aligned", "speed", "dist", "time"}));
        QCOMPARE(wordsOf("it cost $5 and then $10 more"), QStringList({"it", "cost", "and", "then", "more"}));
        const QStringList spellings = Spelling::instance().suggest("Teh");
        QVERIFY2(spellings.contains("The"), qPrintable(spellings.join("|")));
        Spelling::instance().learn("Teh");
        auto *highlighter = edit->document()->findChild<QSyntaxHighlighter *>();
        QVERIFY(highlighter);
        highlighter->rehighlight();
        QCOMPARE(marked(), QStringList{});
        QFile list(Spelling::personalListPath(Spelling::instance().language()));
        QVERIFY2(list.open(QIODevice::ReadOnly | QIODevice::Text), qPrintable(list.fileName()));  // CRLF on Windows
        QVERIFY(QString::fromUtf8(list.readAll()).split('\n').contains("Teh"));
        editor->setSpellCheck(false);  // the switch takes the underlines away
        QVERIFY(!edit->document()->findChild<QSyntaxHighlighter *>());
        editor->setSpellCheck(true);
        QVERIFY(edit->document()->findChild<QSyntaxHighlighter *>());
        // The same switch from the Options dialog reaches the open editor (0.7.64, moved
        // there from Advanced; asked 2026-10-27), and saves; on again, the marks return.
        // A typed Ctrl+, opens it, so the shortcut is covered by the same hop.
        window_->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window_.get()));
        QTest::keyClick(window_.get(), Qt::Key_Comma, Qt::ControlModifier);
        auto *dialog = window_->findChild<OptionsDialog *>("options");
        QVERIFY(dialog);
        auto *box = dialog->findChild<QCheckBox *>("spellCheck");
        QVERIFY(box && box->isChecked());
        box->click();
        QVERIFY(!edit->document()->findChild<QSyntaxHighlighter *>());
        Settings saved;
        saved.load();
        QVERIFY(!saved.spellCheck);
        box->click();
        QVERIFY(edit->document()->findChild<QSyntaxHighlighter *>());
        saved.load();
        QVERIFY(saved.spellCheck);
        dialog->close();
        delete dialog;
    }

    void anOutsideEditOfTheShownPageArrivesByItselfAndEditingOpensOnIt() {
        // Asked 2026-10-27, after a pane went stale and refused every click with "Page
        // changed since it was displayed": with no editor open the pane re-reads a shown
        // page whose file changed outside within the two-second watch, and a click then
        // edits the new text instead of being refused.
        auto shown = [this] {  // the first block's rendered text, as the pane paints it
            const auto &rows = reader_->outline()->rows();
            return rows.size() > 1 && rows[1].doc ? rows[1].doc->toPlainText() : QString();
        };
        QTRY_VERIFY(shown().contains("north south"));
        QVERIFY(write("A", "- north WEST\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n"));
        QTRY_VERIFY_WITH_TIMEOUT(engine_.blocks("pages/A.md").value(0).text.contains("WEST"), 4500);
        QTRY_VERIFY2(shown().contains("north WEST"), qPrintable(shown()));
        openEdit(reader_);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QVERIFY2(edit->toPlainText().startsWith("north WEST"), qPrintable(edit->toPlainText()));
        auto *status = window_->findChild<QLabel *>("windowStatus");
        QVERIFY(status);
        QVERIFY2(!status->text().contains("refresh before editing"), qPrintable(status->text()));
    }
    void aClickOnAStalePageReloadsItInsteadOfRefusing() {
        // The 15:40 specimen of 2026-10-27: the file rewritten in place between the watch's
        // ticks and the click. The refusal is caught, the page re-read, the edit retried on
        // the block at the same position; no warning is shown for it.
        auto *watch = reader_->findChild<QTimer *>("sourceWatch");
        QVERIFY(watch);
        watch->stop();
        QVERIFY(write("A", "- north WEST\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n"));
        QVERIFY(!engine_.blocks("pages/A.md").value(0).text.contains("WEST"));  // the pane is stale
        openEdit(reader_);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QVERIFY2(edit->toPlainText().startsWith("north WEST"), qPrintable(edit->toPlainText()));
        QVERIFY(engine_.blocks("pages/A.md").value(0).text.contains("WEST"));
        QVERIFY(reader_->outline()->rows()[0].warning.isEmpty());
        auto *status = window_->findChild<QLabel *>("windowStatus");
        QVERIFY2(!status->text().contains("refresh before editing"), qPrintable(status->text()));
    }
    void aFailedSaveColoursTheStatusLineAndMarksTheTitleUntilTheNextSuccess() {
        // Asked 2026-10-27: this class of error reads in the warn colour at the bottom and
        // puts a hazard sign before the page title; a later successful save clears both.
        openEdit(reader_);
        auto *edit = text(reader_);
        QVERIFY(edit);
        auto *status = window_->findChild<QLabel *>("windowStatus");
        QVERIFY(status);
        const Theme theme = themeFromPalette();
        QVERIFY(!status->styleSheet().contains(theme.warn.name()));
        controlSql("CREATE TRIGGER reject_gui_edit BEFORE UPDATE ON file_pages BEGIN SELECT "
                   "RAISE(ABORT,'injected write failure'); END;");
        edit->insertPlainText("KEPT ");
        QTest::keyClick(edit, Qt::Key_Tab);
        QTRY_VERIFY2(status->styleSheet().contains(theme.warn.name()), qPrintable(status->styleSheet()));
        QVERIFY2(status->text().contains("injected write failure"), qPrintable(status->text()));
        QVERIFY(!reader_->outline()->rows()[0].warning.isEmpty());
        controlSql("DROP TRIGGER reject_gui_edit");
        edit->insertPlainText("ON ");  // the autosave lands now
        QTRY_VERIFY2(read().contains("KEPT ON north"), read().constData());
        QTRY_VERIFY(reader_->outline()->rows()[0].warning.isEmpty());
        QTRY_VERIFY2(status->styleSheet().contains(theme.muted.name()), qPrintable(status->styleSheet()));
        if (!qEnvironmentVariableIsEmpty("LEYLINE_TEST_SHOT")) {
            // A real capture of the hazard for the owner's sheet: re-arm the failure once.
            controlSql("CREATE TRIGGER reject_gui_edit BEFORE UPDATE ON file_pages BEGIN SELECT "
                       "RAISE(ABORT,'Save failed: the page file could not be written'); END;");
            edit->insertPlainText("x");
            QTest::keyClick(edit, Qt::Key_Tab);  // the flush before a structural change reports the failure
            QTRY_VERIFY(!reader_->outline()->rows()[0].warning.isEmpty());
            QTest::qWait(150);
            window_->grab().save(qEnvironmentVariable("LEYLINE_TEST_SHOT"));
            controlSql("DROP TRIGGER reject_gui_edit");
        }
    }
    void spellKeyboardWritesADerivedAffixOnlyWhenItChanges() {
        // Asked 2026-10-27. Hunspell takes KEY rows from the affix file only, so a layout
        // other than QWERTY gets a copy with its KEY line set (replaced, or added at the
        // end), every other line as it was. The expected files are written out by hand.
        QTemporaryDir dir;
        auto put = [&](const QString &name, const QByteArray &bytes) {
            QFile f(dir.filePath(name));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        auto slurp = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<unreadable>");
        };
        put("with.aff", "SET UTF-8\nTRY esianrt\nKEY qwertyuiop|asdfghjkl|zxcvbnm\nSFX A Y 1\n");
        put("without.aff", "SET UTF-8\nTRY esianrt\nSFX A Y 1\n");
        const QString base = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath("leyline/hunspell/");
        const QString replaced = Spelling::keyboardAffix(dir.filePath("with.aff"), "xx_WITH", "norman");
        QCOMPARE(replaced, base + "xx_WITH-norman.aff");
        QCOMPARE(slurp(replaced), QByteArray("SET UTF-8\nTRY esianrt\nKEY qwdfkjurl|asetgynioh|zxcvbpm\nSFX A Y 1\n"));
        const QString added = Spelling::keyboardAffix(dir.filePath("without.aff"), "xx_WITHOUT", "dvorak");
        QCOMPARE(slurp(added), QByteArray("SET UTF-8\nTRY esianrt\nSFX A Y 1\nKEY pyfgcrl|aoeuidhtns|qjkxbmwvz\n"));
        // QWERTY is hunspell's default and an unknown name means QWERTY: the system file.
        QCOMPARE(Spelling::keyboardAffix(dir.filePath("with.aff"), "xx_WITH", "qwerty"), dir.filePath("with.aff"));
        QCOMPARE(Spelling::keyboardAffix(dir.filePath("with.aff"), "xx_WITH", "azerty"), dir.filePath("with.aff"));
        // Unchanged content is not rewritten: an old mtime survives a second call...
        const QDateTime old(QDate(2001, 1, 1), QTime(0, 0), QTimeZone::UTC);
        {
            QFile f(replaced);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(old, QFileDevice::FileModificationTime));
        }
        QCOMPARE(Spelling::keyboardAffix(dir.filePath("with.aff"), "xx_WITH", "norman"), replaced);
        QCOMPARE(QFileInfo(replaced).lastModified(QTimeZone::UTC), old);
        // ...and a changed system file is carried over.
        put("with.aff", "SET UTF-8\nTRY esianrtol\nKEY qwertyuiop|asdfghjkl|zxcvbnm\nSFX A Y 1\n");
        Spelling::keyboardAffix(dir.filePath("with.aff"), "xx_WITH", "norman");
        QCOMPARE(slurp(replaced), QByteArray("SET UTF-8\nTRY esianrtol\nKEY qwdfkjurl|asetgynioh|zxcvbpm\nSFX A Y 1\n"));
        QVERIFY(QFileInfo(replaced).lastModified(QTimeZone::UTC) > old);
        // The real dictionary: TRY intact, one KEY line, which is Norman's.
        if (!QFileInfo::exists("/usr/share/hunspell/en_US.aff")) return;
        const QByteArray system = slurp("/usr/share/hunspell/en_US.aff");
        const QByteArray derived = slurp(Spelling::keyboardAffix("/usr/share/hunspell/en_US.aff", "xx_SYSTEM", "norman"));
        const QByteArray from = system.mid(system.indexOf("\nTRY ") + 1);
        const QByteArray tryLine = from.left(from.indexOf('\n'));
        QVERIFY(tryLine.startsWith("TRY "));
        QVERIFY(derived.contains("\n" + tryLine + "\n"));
        QCOMPARE(derived.count("\nKEY "), 1);
        QVERIFY(derived.contains("\nKEY qwdfkjurl|asetgynioh|zxcvbpm\n"));
        QCOMPARE(derived.size(), system.size() + int(strlen("KEY qwdfkjurl|asetgynioh|zxcvbpm\n")));
    }
    void aNormanKeyboardRanksANormanSlipFirst() {
        // Expected orders from the hunspell 1.7.5 CLI, 2026-10-27: `hunspell -d X -a` with
        // X the system en_US.aff (QWERTY) and with a copy carrying
        // "KEY qwdfkjurl|asetgynioh|zxcvbpm" (Norman). By hand: R and L sit together on
        // Norman's top row (...U R L), O and H on its home row (...I O H); on QWERTY
        // neither pair touches. So "thele" and "toere" are one-key slips for "there" on
        // Norman only, and hunspell's neighbour-key pass, which runs before its
        // extra-letter and TRY-letter passes, puts "there" first there.
        Spelling &spelling = Spelling::instance();
        if (!spelling.available()) QSKIP("no hunspell dictionary on this machine");
        Spelling::setKeyboard("qwerty");
        QCOMPARE(spelling.keyboard(), QString("qwerty"));
        QCOMPARE(spelling.suggest("thele"), (QStringList{"thee", "tele", "these", "there", "thole", "theme", "thebe", "lethe"}));
        QCOMPARE(spelling.suggest("toere"), (QStringList{"tore", "there", "to ere", "to-ere", "toe re", "toe-re", "totterer", "tourer"}));
        Spelling::setKeyboard("norman");
        QCOMPARE(spelling.keyboard(), QString("norman"));
        QCOMPARE(spelling.suggest("thele"), (QStringList{"there", "thee", "tele", "these", "thole", "theme", "thebe", "lethe"}));
        QCOMPARE(spelling.suggest("toere"), (QStringList{"there", "tore", "to ere", "to-ere", "toe re", "toe-re", "totterer", "tourer"}));
        QVERIFY(!spelling.knows("thele"));  // knowing is the dictionary's, whatever the keys
        QVERIFY(spelling.knows("there"));
        Spelling::setKeyboard("auto");
    }
    void spellKeyboardRoundTripsThroughSettingsAndAppliesWithoutARestart() {
        // The token is stored as typed in the combo's data (lowercase), read back as is,
        // and the window hands a change to the dictionary at once.
        QCOMPARE(Settings{}.spellKeyboard, QString("auto"));
        Settings saved;
        saved.load();
        const QString before = saved.spellKeyboard;
        saved.spellKeyboard = "dvorak";
        saved.save();
        Settings loaded;
        loaded.load();
        QCOMPARE(loaded.spellKeyboard, QString("dvorak"));
        QCOMPARE(QSettings(QSettings::IniFormat, QSettings::UserScope, "leyline", "leyline").value("advanced/spellKeyboard").toString(), QString("dvorak"));
        saved.spellKeyboard = before;
        saved.save();
        // Through the window's own button and dialog, as the owner would change it: the
        // layout moved from Advanced to Options in 0.7.64 (asked 2026-10-27).
        auto *button = window_->findChild<QPushButton *>("options");
        QVERIFY(button);
        button->click();
        auto *dialog = window_->findChild<OptionsDialog *>("options");
        QVERIFY(dialog);
        auto *combo = dialog->findChild<QComboBox *>("spellKeyboard");
        QVERIFY(combo);
        QCOMPARE(combo->count(), 6);
        QCOMPARE(combo->currentData().toString(), QString("auto"));  // the fixture window's Settings{}
        combo->setCurrentIndex(combo->findText("Workman"));
        Settings settings;
        settings.load();
        QCOMPARE(settings.spellKeyboard, QString("workman"));
        QCOMPARE(Spelling::instance().keyboard(), QString("workman"));
        combo->setCurrentIndex(combo->findText("Auto"));
        QCOMPARE(Spelling::instance().keyboard(), Spelling::resolveKeyboard("auto", QGuiApplication::platformName()));
        dialog->close();
        delete dialog;
        settings.load();
        settings.spellKeyboard = before;
        settings.save();
    }
    void autoKeyboardIsQwertyOffX11() {
        // Only X11 has setxkbmap to ask; anywhere else, and for names outside the table, QWERTY.
        QCOMPARE(Spelling::resolveKeyboard("auto", "offscreen"), QString("qwerty"));
        QCOMPARE(Spelling::resolveKeyboard("auto", "wayland"), QString("qwerty"));
        QCOMPARE(Spelling::resolveKeyboard("norman", "offscreen"), QString("norman"));
        QCOMPARE(Spelling::resolveKeyboard("bepo", "xcb"), QString("qwerty"));
        // The suite's Xvfb is set to plain us (native.sh), so auto there is QWERTY too.
        if (QGuiApplication::platformName() == "xcb" && qEnvironmentVariableIsSet("LEYLINE_COMPOSE_TEST"))
            QCOMPARE(Spelling::resolveKeyboard("auto", "xcb"), QString("qwerty"));
    }
    void completionOffersAnAliasAsNameArrowPage() {
        // An alias:: name completes too (2026-10-27), shown as "Crow → Krow"; what is
        // inserted is the alias itself, which the engine resolves to the page.
        QVERIFY(write("Crow", "title:: Krow\nalias:: [[Crow]]\n- bear\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " [[Cro");
        QListWidget *popup = visiblePopup();
        QVERIFY(popup);
        QStringList labels, names;
        for (int i = 0; i < popup->count(); ++i) {
            labels << popup->item(i)->text();
            names << popup->item(i)->data(Qt::UserRole).toString();
        }
        QVERIFY2(labels.contains("Crow → Krow"), qPrintable(labels.join("|")));
        popup->setCurrentRow(names.indexOf("Crow"));
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(edit->toPlainText().section(QLatin1Char('\n'), 0, 0), QString("north south [[Crow]]"));  // the id:: line follows
    }
    // The formula at the caret, typeset under it while it is typed (asked 2026-12-03).
    void aFormulaIsShownUnderTheCaretWhileItIsTyped() {
        // Which formula a caret stands in. Offsets counted by hand.
        auto at = [](const QString &text, int caret) {
            const auto f = formulaAtCaret(text, caret);
            return f ? QString("%1|%2|%3").arg(f->tex).arg(f->display ? "display" : "inline").arg(f->start) : QString("none");
        };
        const QString closed = "ab $x^2$ cd";  // $ at 3 and 7
        QCOMPARE(at(closed, 3), QString("none"));  // before the opening dollar
        QCOMPARE(at(closed, 4), QString("x^2|inline|3"));
        QCOMPARE(at(closed, 8), QString("x^2|inline|3"));  // just past the closing dollar: still looking at it
        QCOMPARE(at(closed, 9), QString("none"));
        // A lone dollar is prose until it is closed; the unmistakable openers are not.
        QCOMPARE(at("it cost $5 and", 14), QString("none"));
        QCOMPARE(at("see $$\\frac{a}{b", 16), QString("\\frac{a}{b|display|4"));
        QCOMPARE(at("see \\(x+", 8), QString("x+|inline|4"));
        QCOMPARE(at("see \\[x+", 8), QString("x+|display|4"));
        QCOMPARE(at("a $$x$$ b $$y", 13), QString("y|display|10"));
        QCOMPARE(at("a $$x$$ b", 9), QString("none"));       // the nearest $$ closes a finished formula
        QCOMPARE(at("`a $$b` c", 9), QString("none"));       // code
        QCOMPARE(at("\\$$ x", 5), QString("none"));          // an escaped dollar opens nothing
        QCOMPARE(at("one\n$$x", 2), QString("none"));        // another line's opener
        QCOMPARE(at("one\n$$x", 7), QString("x|display|4"));
        QCOMPARE(at("see $$", 6), QString("none"));          // nothing typed yet

        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        auto *preview = static_cast<MathPreview *>(reader_->outline()->viewport()->findChild<QWidget *>("mathPreview"));
        QVERIFY(preview);
        QVERIFY(!preview->isVisible());  // "north south": no formula
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, " $$\\frac{1}{2");
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(preview->drawn(), QString());  // an open brace: nothing typesets yet, only the reason shows
        QVERIFY2(preview->problem().contains("end of input"), qPrintable(preview->problem()));
        QTest::keyClicks(edit, "}");
        QCOMPARE(preview->drawn(), QString("\\frac{1}{2}"));
        QCOMPARE(preview->problem(), QString());
        // Under the caret's line, inside the page, and never taking the keys.
        const QRect caret(edit->viewport()->mapTo(reader_->outline()->viewport(), edit->cursorRect().topLeft()), edit->cursorRect().size());
        QVERIFY2(preview->geometry().top() >= caret.bottom(), qPrintable(QString("%1 vs %2").arg(preview->geometry().top()).arg(caret.bottom())));
        QVERIFY(reader_->outline()->viewport()->rect().contains(preview->geometry()));
        QVERIFY(edit->hasFocus());
        // A broken continuation keeps the last good form up, with the reason.
        QTest::keyClicks(edit, "\\fo");
        QCOMPARE(preview->drawn(), QString("\\frac{1}{2}"));
        QVERIFY2(preview->problem().contains("\\fo"), qPrintable(preview->problem()));
        for (int i = 0; i < 3; ++i) QTest::keyClick(edit, Qt::Key_Backspace);
        QTest::keyClicks(edit, "$$");
        QVERIFY(preview->isVisible());  // closed, the caret just past it
        QCOMPARE(preview->problem(), QString());
        QTest::keyClicks(edit, " x");
        QVERIFY(!preview->isVisible());
        // The option reaches the open editor.
        QTest::keyClick(edit, Qt::Key_Left);
        QTest::keyClick(edit, Qt::Key_Left);
        QVERIFY(preview->isVisible());
        Settings off;
        off.mathPreview = false;
        reader_->applySettings(off);
        QVERIFY(!preview->isVisible());
        reader_->applySettings(Settings());
        QVERIFY(preview->isVisible());
    }
    // Wrapping a selection (asked 2026-10-27, as Logseq does). Expected text
    // worked out by hand from the keys.
    void aMarkTypedOverASelectionWrapsItAndOneUndoRemovesEachWrap() {
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        selectRange(edit, 0, 5);  // "north"
        QTest::keyClicks(edit, "[");
        QCOMPARE(edit->toPlainText().left(13), QString("[north] south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        QTest::keyClicks(edit, "[");
        QCOMPARE(edit->toPlainText().left(15), QString("[[north]] south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY2(read().startsWith("- [[north]] south\n"), read().constData());
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY2(read().startsWith("- [north] south\n"), read().constData());
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY2(read().startsWith("- north south\n"), read().constData());
        // Each mark, and the closing brackets, on "south" (offset 6, five long).
        const QList<QPair<QString, QString>> cases = {
            {"[", "[south]"}, {"]", "[south]"}, {"(", "(south)"}, {")", "(south)"},
            {"{", "{south}"}, {"}", "{south}"}, {"`", "`south`"}, {"~", "~south~"},
            {"*", "*south*"}, {"_", "_south_"}, {"\"", "\"south\""}, {"$", "$south$"}};
        for (const auto &[typed, wrapped] : cases) {
            selectRange(edit, 6, 11);
            QTest::keyClicks(edit, typed);
            QCOMPARE(edit->toPlainText().mid(6, 7), wrapped);
            QCOMPARE(edit->textCursor().selectedText(), QString("south"));
            QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(edit->toPlainText().mid(6, 6), QString("south"));  // the id line is hidden (engine 0.7.30)
        }
        // Doubling the strikethrough mark.
        selectRange(edit, 6, 11);
        QTest::keyClicks(edit, "~~");
        QCOMPARE(edit->toPlainText().mid(6, 9), QString("~~south~~"));
        // Without a selection a mark is just a character: no pair is added.
        setCaret(edit, 0);
        QTest::keyClicks(edit, "[");
        QCOMPARE(edit->toPlainText().left(7), QString("[north "));
    }
    void ctrlBAndCtrlIToggleBoldAndItalicAroundTheSelection() {
        // Asked 2026-11-15: "Control+B Control+I, replaces highlighting text and hitting *".
        // Every expected text is written out by hand. Ctrl+B is also the window's sidebar
        // key: in an editor the press must reach the text and leave the page list alone.
        auto *sidebar = window_->findChild<QWidget *>("pageSidebar");
        QVERIFY(sidebar);
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        const bool shown = sidebar->isVisible();
        selectRange(edit, 0, 5);  // "north"
        QTest::keyClick(edit, Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(15), QString("**north** south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        QCOMPARE(sidebar->isVisible(), shown);
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY2(read().startsWith("- **north** south\n"), read().constData());
        QTest::keyClick(edit, Qt::Key_I, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(17), QString("***north*** south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        QTest::keyClick(edit, Qt::Key_B, Qt::ControlModifier);  // bold off, italic stays
        QCOMPARE(edit->toPlainText().left(13), QString("*north* south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        QTest::keyClick(edit, Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(17), QString("***north*** south"));
        QTest::keyClick(edit, Qt::Key_I, Qt::ControlModifier);  // italic off, bold stays
        QCOMPARE(edit->toPlainText().left(15), QString("**north** south"));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);  // one press, one undo step
        QTRY_COMPARE(edit->toPlainText().left(17), QString("***north*** south"));
        // A selection that takes its marks along loses them the same way.
        selectRange(edit, 0, 11);  // "***north***"
        QTest::keyClick(edit, Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(13), QString("*north* south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        selectRange(edit, 0, 7);  // "*north*"
        QTest::keyClick(edit, Qt::Key_I, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(11), QString("north south"));
        QCOMPARE(edit->textCursor().selectedText(), QString("north"));
        // Nothing selected: the pair goes in around the caret, typing lands between.
        setCaret(edit, 6);
        QTest::keyClick(edit, Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(15), QString("north ****south"));
        QCOMPARE(edit->textCursor().position(), 8);
        QVERIFY(!edit->textCursor().hasSelection());
        QTest::keyClicks(edit, "x");
        QCOMPARE(edit->toPlainText().left(16), QString("north **x**south"));
        // An empty pair comes off again on the second press.
        setCaret(edit, 0);
        QTest::keyClick(edit, Qt::Key_I, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(8), QString("**north "));
        QCOMPARE(edit->textCursor().position(), 1);
        QTest::keyClick(edit, Qt::Key_I, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText().left(16), QString("north **x**south"));
        QCOMPARE(edit->textCursor().position(), 0);
        // Outside an editor the key is still the window's: the page list toggles.
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!liveText(reader_));
        QTest::keyClick(reader_->outline(), Qt::Key_B, Qt::ControlModifier);
        QTRY_COMPARE(sidebar->isVisible(), !shown);
    }
    void wrappingKeepsWholeCharactersAndNewlines() {
        // An emoji (a surrogate pair), Cyrillic, a combining accent, and a
        // two-line block whose newline must stay a newline in the file.
        QVERIFY(write("A", QString::fromUtf8("- a\U0001F600b При éx\n  two\n").toUtf8()));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        // The emoji, chosen by the keyboard: one Shift+Right after "a".
        setCaret(edit, 1);
        QTest::keyClick(edit, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(edit->textCursor().selectedText(), QString::fromUtf8("\U0001F600"));
        QTest::keyClicks(edit, "_");
        QCOMPARE(edit->textCursor().selectedText(), QString::fromUtf8("\U0001F600"));
        QTest::keyClicks(edit, "_");
        // "a__😀__b При": a, two marks, two units of emoji, two marks, b, space: 9..12.
        selectRange(edit, 9, 12);
        QCOMPARE(edit->textCursor().selectedText(), QString::fromUtf8("При"));
        QTest::keyClicks(edit, "(");
        // "(При) " ends at 15: "e" + combining acute is one Shift+Right from there.
        setCaret(edit, 15);
        QTest::keyClick(edit, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(edit->textCursor().selectedText(), QString::fromUtf8("é"));
        QTest::keyClicks(edit, "`");
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(
            read(), QString::fromUtf8("- a__\U0001F600__b (При) `é`x\n  two\n").toUtf8(), 5000);
        // Across the newline: the file keeps it, with its continuation indent.
        edit->selectAll();
        QTest::keyClicks(edit, "*");
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(
            read(), QString::fromUtf8("- *a__\U0001F600__b (При) `é`x\n  two*\n").toUtf8(), 5000);
    }
    void doubleBracketAroundASelectionOpensCompletion() {
        // "[[" over "Lyz" leaves [[Lyz]] with Lyz selected and the popup open, as
        // typing "[[Lyz" does; Enter takes the page and consumes the "]]".
        QVERIFY(write("Lyza Bauer", "- a page\n"));
        QVERIFY(write("A", "- north Lyz south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        selectRange(edit, 6, 9);
        QTest::keyClicks(edit, "[");
        QVERIFY(!visiblePopup());
        QTest::keyClicks(edit, "[");
        QVERIFY(visiblePopup());
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- north [[Lyza Bauer]] south\n"), 5000);
    }
    // Block selection and empty parents (asked 2026-10-21). Expected bytes by hand.
    void backspaceInAnEmptyParentPromotesItsChildren() {
        // The empty parent is the page's first block: nothing above to move into,
        // so its first child takes its place and the caret.
        QVERIFY(write("A", "- \n\t- Cloth\n\t- Rope\n\t\t- Hemp\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        QTest::qWait(50);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit->toPlainText().isEmpty());
        QTest::keyClick(edit, Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Cloth\n- Rope\n\t- Hemp\n- After\n"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(liveText(reader_) && liveText(reader_)->toPlainText() == "Cloth", 5000);
    }
    void aSelectedBlocksShiftTabOutdentsTheRun() {
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        QTest::qWait(50);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        QVERIFY(!liveText(reader_));
        QCOMPARE(outline->selectedBlockIds().size(), 1);
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        // The run is Cloth, Rope, Candles; Hemp rides along as Rope's child
        // and is not a selected block (the model of 2026-10-21, as the paste
        // test below also states). Until 2026-10-26 this counted every row
        // between the anchor and the extent, Hemp included: 4.
        QCOMPARE(outline->selectedBlockIds().size(), 3);
        QTest::keyClick(outline, Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n- Cloth\n- Rope\n\t- Hemp\n- Candles\n- After\n"), 5000);
        QVERIFY(outline->hasSelection());  // the moved run stays selected
        QCOMPARE(outline->selectedBlockIds().size(), 3);
    }
    void ctrlCCopiesTheSelectedBlocksAsMarkdownWithoutIds() {
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t  id:: 6987e31a-b962-425a-ad5d-35200975c732\n"
                           "\t\t- Hemp\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        QApplication::clipboard()->setText(QString());
        QTest::keyClick(outline, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("- Cloth\n- Rope\n\t- Hemp\n- Candles\n"));
    }
    void ctrlXCutsSelectedParentsWithSubtreesAndCtrlVPastesThemAfterAnotherBlock() {
        // Asked 2026-10-21: "that whole parent, and potentially even multiple
        // parents, and cut and paste them". Ordinals: Parent 0, Cloth 1, Rope 2,
        // Hemp 3, Candles 4, After 5. Cloth..Rope (two rows; Hemp rides along) cut; the
        // selection lands on Candles, now ordinal 1. Down moves it to After;
        // Ctrl+V pastes the three after After at its level and selects the two
        // top-level ones; Delete removes them again and selects After.
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(outline->selectedBlockIds().size(), 2);  // Cloth, Rope: Hemp rides along as Rope's child
        QApplication::clipboard()->setText(QString());
        QTest::keyClick(outline, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("- Cloth\n- Rope\n\t- Hemp\n"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Candles\n- After\n"), 5000);
        QVERIFY(outline->hasSelection());
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[1].id);
        outline->selectBlock(engine_.blocks("pages/A.md")[2].id);  // After (a plain Down opens its text since 0.8.3)
        QTest::keyClick(outline, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Candles\n- After\n- Cloth\n- Rope\n\t- Hemp\n"), 5000);
        const auto blocks = engine_.blocks("pages/A.md");
        QCOMPARE(outline->selectionFirst(), blocks[3].id);
        QCOMPARE(outline->selectionLast(), blocks[4].id);
        QCOMPARE(outline->selectedBlockIds().size(), 2);
        QTest::keyClick(outline, Qt::Key_Delete);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Candles\n- After\n"), 5000);
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[2].id);
    }
    void escapeAndAClickInThePageMarginLetGoOfTheText() {
        // Asked 2026-11-15: "clicking far enough to the right or left of the article blocks
        // will unselect text, and hitting Escape once will also unselect".
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const int far = 2 * outline->fontMetrics().height(), vw = viewport->width();
        QVERIFY2(vw > 860 + 2 * (far + 12), "the window must leave a margin beside the 860 px column");
        const int left = (vw - 860) / 2, right = left + 860;
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        const int y = edit->mapTo(viewport, QPoint(0, 0)).y() + 6;  // level with the edited row
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!liveText(reader_));
        QVERIFY(!outline->hasSelection());
        QVERIFY(outline->hasFocus());
        QCOMPARE(read(), original_);
        // Just inside the band beside the column a click still edits the row level with it.
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(right + far - 4, y));
        QTRY_VERIFY(liveText(reader_));
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(right + far + 6, y));
        QTRY_VERIFY(!liveText(reader_));
        QVERIFY(!outline->hasSelection());
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(left - far + 4, y));
        QTRY_VERIFY(liveText(reader_));
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(left - far - 6, y));
        QTRY_VERIFY(!liveText(reader_));
        // A block selection goes the same way.
        outline->selectBlock(engine_.blocks("pages/A.md")[0].id);
        QVERIFY(outline->hasSelection());
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(right + far + 6, y));
        QVERIFY(!outline->hasSelection());
        QVERIFY(!liveText(reader_));
    }
    void plainArrowsLeaveASelectionForTheTextBesideIt() {
        // Asked 2026-11-15: with blocks selected, "hit just up or down, to go up to the
        // bottom of the previous block (up) or the start of the next block (down), instead
        // of switching the whole block selection". Ordinals: Parent 0, Cloth 1, Rope 2,
        // Hemp 3, Candles 4, After 5.
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        // The open editor's text and caret; no selection beside it.
        const auto editing = [&](const QString &text, int caret) {
            auto *edit = liveText(reader_);
            return edit && edit->hasFocus() && edit->toPlainText() == text &&
                   edit->textCursor().position() == caret && !outline->hasSelection();
        };
        const auto escape = [&] {
            QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
            QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        };
        emit outline->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        QTRY_VERIFY(liveText(reader_));
        escape();  // Cloth selected
        QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(outline->selectedBlockIds().size(), 2);  // Cloth, Rope; Hemp rides along
        QTest::keyClick(outline, Qt::Key_Down);  // past Hemp, to the start of Candles
        QTRY_VERIFY(editing("Candles", 0));
        escape();
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // Rope..Candles
        QCOMPARE(outline->selectedBlockIds().size(), 2);
        QTest::keyClick(outline, Qt::Key_Up);  // to the end of Cloth
        QTRY_VERIFY(editing("Cloth", 5));
        escape();
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // onto Parent: the run is Parent alone
        QCOMPARE(outline->selectedBlockIds().size(), 1);
        QTest::keyClick(outline, Qt::Key_Up);  // nothing above: the run's own start
        QTRY_VERIFY(editing("Parent", 0));
        escape();
        QTest::keyClick(outline, Qt::Key_Down);  // past every child riding along
        QTRY_VERIFY(editing("After", 0));
        escape();
        QTest::keyClick(outline, Qt::Key_Down);  // nothing below: the run's own end
        QTRY_VERIFY(editing("After", 5));
        // Cut, step down, paste: the blocks land after the block stepped into.
        emit outline->editRequested(engine_.blocks("pages/A.md")[1].id, 0);
        QTRY_VERIFY(editing("Cloth", 0));
        escape();
        QTest::keyClick(outline, Qt::Key_X, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"), 5000);
        QVERIFY(outline->hasSelection());  // Rope, Hemp riding along
        QTest::keyClick(outline, Qt::Key_Down);
        QTRY_VERIFY(editing("Candles", 0));
        QTest::keyClick(liveText(reader_), Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Rope\n\t\t- Hemp\n\t- Candles\n\t- Cloth\n- After\n"), 5000);
    }
    void ctrlXOnAParentReachedThroughItsChildCutsAndPastesTheWholeSubtree() {
        // Asked 2026-10-26: "Cut-and-paste (Control-X) doesn't cut first,
        // specifically if you have a parent and a child block. Siblings work
        // fine. Parent-and-child simply copies." And: a child's unselected
        // sibling belongs in the case. Ordinals: Parent 0, Cloth 1, Rope 2,
        // Hemp 3, Twine 4, Candles 5, After 6. Escape on Rope, Shift+Down lands
        // the extent on Hemp; the run is Rope alone at depth 1, so Hemp AND
        // Twine ride along: Ctrl+X puts all three on the clipboard and removes
        // all three; Ctrl+V after After brings all three back. Before the fix
        // selectionLast() was Hemp: the clipboard was filled, then remove_run
        // refused Rope..Hemp as not siblings and the page kept the blocks
        // (reproduced on a copy of a real graph).
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        const auto before = engine_.blocks("pages/A.md");  // ids as the open page derives them
        QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(outline->selectionFirst(), before[2].id);
        QCOMPARE(outline->selectionLast(), before[2].id);  // Rope, not Hemp
        QCOMPARE(outline->selectedBlockIds(), QStringList{before[2].id});
        QApplication::clipboard()->setText(QString());
        QTest::keyClick(outline, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("- Rope\n\t- Hemp\n\t- Twine\n"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Cloth\n\t- Candles\n- After\n"), 5000);
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[2].id);  // Candles
        outline->selectBlock(engine_.blocks("pages/A.md")[3].id);  // After
        QTest::keyClick(outline, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Cloth\n\t- Candles\n- After\n- Rope\n\t- Hemp\n\t- Twine\n"), 5000);
        const auto after = engine_.blocks("pages/A.md");
        QCOMPARE(outline->selectionFirst(), after[4].id);  // the pasted run: Rope, its children riding
        QCOMPARE(outline->selectionLast(), after[4].id);
        QCOMPARE(outline->selectedBlockIds().size(), 1);
    }
    void promoteOrphansCutsExactlyTheLitRowsAndTheOrphanTakesTheParentsPlace() {
        // Asked 2026-10-26: the "Promote orphaned blocks" option. Ordinals:
        // Parent 0, Cloth 1, Rope 2, Hemp 3, Twine 4, Candles 5, After 6. With
        // the option on, Escape on Rope and Shift+Down onto Hemp lights exactly
        // Rope and Hemp; Ctrl+X takes those two and Twine moves up into Rope's
        // place. Ctrl+Z restores the page. Escape on Rope alone still takes the
        // whole subtree. With the option off the same keys cut Rope with both
        // children (the 0.7.50 test above).
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        Settings settings;
        settings.promoteOrphans = true;
        reader_->applySettings(settings);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        const auto before = engine_.blocks("pages/A.md");
        QCOMPARE(outline->selectedBlockIds(), QStringList{before[2].id});  // Rope alone: subtree rides
        QTest::keyClick(outline, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(outline->selectionLast(), before[3].id);  // Hemp: exactly the rows
        QCOMPARE(outline->selectedBlockIds(), (QStringList{before[2].id, before[3].id}));
        QApplication::clipboard()->setText(QString());
        QTest::keyClick(outline, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("- Rope\n\t- Hemp\n"));
        QTest::keyClick(outline, Qt::Key_X, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QString("- Rope\n\t- Hemp\n"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Cloth\n\t- Twine\n\t- Candles\n- After\n"), 5000);
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[2].id);  // Twine, in Rope's place
        QTest::keyClick(outline, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t\t- Twine\n\t- Candles\n- After\n"), 5000);
        if (liveText(reader_)) QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4  // the undo opened an editor
        outline->selectBlock(engine_.blocks("pages/A.md")[2].id);
        QCOMPARE(outline->selectedBlockIds().size(), 1);
        QTest::keyClick(outline, Qt::Key_Delete);  // Rope alone, option on: the subtree still goes
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Parent\n\t- Cloth\n\t- Candles\n- After\n"), 5000);
        settings.promoteOrphans = false;
        reader_->applySettings(settings);
    }
    void aSelectionReachingIntoASubtreeIsTheSiblingRunAtTheShallowestDepth() {
        // Ordinals: Parent 0, Cloth 1, Rope 2, Hemp 3, Candles 4, After 5. From
        // Candles, Shift+Up onto Hemp selects Rope..Candles (Rope is Hemp's
        // parent at Candles' depth); onto Rope, the same; onto Cloth,
        // Cloth..Candles; onto Parent, Parent alone, its whole subtree riding
        // along, which Ctrl+C copies.
        QVERIFY(write("A", "- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[4].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        const auto b = engine_.blocks("pages/A.md");
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // onto Hemp
        QCOMPARE(outline->selectionFirst(), b[2].id);
        QCOMPARE(outline->selectionLast(), b[4].id);
        QCOMPARE(outline->selectedBlockIds(), (QStringList{b[2].id, b[4].id}));
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // onto Rope
        QCOMPARE(outline->selectionFirst(), b[2].id);
        QCOMPARE(outline->selectedBlockIds().size(), 2);
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // onto Cloth
        QCOMPARE(outline->selectionFirst(), b[1].id);
        QCOMPARE(outline->selectedBlockIds().size(), 3);
        QTest::keyClick(outline, Qt::Key_Up, Qt::ShiftModifier);  // onto Parent
        QCOMPARE(outline->selectionFirst(), b[0].id);
        QCOMPARE(outline->selectionLast(), b[0].id);
        QCOMPARE(outline->selectedBlockIds(), QStringList{b[0].id});
        QApplication::clipboard()->setText(QString());
        QTest::keyClick(outline, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(),
                 QString("- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n"));
        QCOMPARE(read(), QByteArray("- Parent\n\t- Cloth\n\t- Rope\n\t\t- Hemp\n\t- Candles\n- After\n"));
    }
    void pastingBlockMarkdownWhileEditingReplacesAnEmptyBlockAndPlainTextStaysText() {
        // Plain text pastes into the editor as before. Block Markdown pasted
        // in the empty second block replaces it with the blocks, the editor
        // closes, and the pasted top-level run (X; Y is its child) is selected.
        QVERIFY(write("A", "- A\n- \n- C\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QApplication::clipboard()->setText(QStringLiteral("hello"));
        QTest::keyClick(edit, Qt::Key_V, Qt::ControlModifier);
        QVERIFY2(edit->toPlainText().contains("hello"), qPrintable(edit->toPlainText()));
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- A\n- \n- helloC\n"), 5000);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        edit = liveText(reader_);
        QVERIFY(edit);
        QApplication::clipboard()->setText(QStringLiteral("- X\n\t- Y\n"));
        QTest::keyClick(edit, Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- A\n- X\n\t- Y\n- helloC\n"), 5000);
        QVERIFY(!liveText(reader_));
        auto *outline = reader_->outline();
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[1].id);
        QCOMPARE(outline->selectedBlockIds().size(), 1);  // X; its child Y is not a selected row
    }
    void searchPaletteFindsPagesAndBlocksAsYouTypeAndEnterOpens() {
        // Lab round 2, option B (2026-10-21). "Lyza B": the page Lyza Bauer by
        // title, and A's first block by prefix terms ("Lyza"* "B"*: lyza, be).
        // Rows: header, page, header, block. Enter on the page opens it; a
        // second query with only a block hit opens its page at that block.
        QVERIFY(write("Lyza Bauer", "- She is a wizard\n"));
        QVERIFY(write("A", "- Believes Lyza's work to be impractical.\n- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->openSearchPalette();
        auto *box = reader_->findChild<QLineEdit *>("searchPaletteBox");
        auto *list = reader_->findChild<QListWidget *>("searchPaletteList");
        QVERIFY(box && list);
        QTest::keyClicks(box, "Lyza B");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 4, 3000);
        QCOMPARE(list->item(1)->data(Qt::UserRole + 2).toString(), QString("page Lyza Bauer"));
        QVERIFY2(list->item(3)->data(Qt::UserRole + 2).toString().startsWith("A › Believes"),
                 qPrintable(list->item(3)->data(Qt::UserRole + 2).toString()));
        QTest::keyClick(box, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(reader_->location().key, QString("pages/Lyza Bauer.md"), 3000);
        QVERIFY(!box->isVisible());
        reader_->openSearchPalette();
        QTest::keyClicks(box, "impractical");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 2, 3000);
        QTest::keyClick(box, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(reader_->location().key, QString("pages/A.md"), 3000);
        QCOMPARE(reader_->location().focus, engine_.blocks("pages/A.md")[0].id);
    }
    void findBarsAllPagesButtonCarriesTheTextIntoThePalette() {
        // Asked 2026-10-21. Ctrl+F "impractical" on page A finds one match in
        // the page; All pages closes the find bar and opens the palette with
        // the same text already searched: header + A's block = 2 rows, the
        // box text selected so typing replaces it.
        QVERIFY(write("Lyza Bauer", "- She is a wizard\n"));
        QVERIFY(write("A", "- Believes Lyza's work to be impractical.\n- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->openFind();
        auto *find = reader_->findChild<QLineEdit *>("findEdit");
        auto *button = reader_->findChild<QPushButton *>("findAllPages");
        QVERIFY(find && button && find->isVisible());
        QTest::keyClicks(find, "impractical");
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(!find->isVisible());
        auto *box = reader_->findChild<QLineEdit *>("searchPaletteBox");
        auto *list = reader_->findChild<QListWidget *>("searchPaletteList");
        QVERIFY(box && list && box->isVisible());
        QCOMPARE(box->text(), QString("impractical"));
        QCOMPARE(box->selectedText(), QString("impractical"));
        QCOMPARE(QApplication::focusWidget(), box);
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 2, 3000);
        QVERIFY2(list->item(1)->data(Qt::UserRole + 2).toString().startsWith("A › Believes"),
                 qPrintable(list->item(1)->data(Qt::UserRole + 2).toString()));
        QCOMPARE(reader_->location().key, QString("pages/A.md"));
    }
    void searchPaletteFooterCountsEveryHitAndShiftEnterOpensTheResultsPage() {
        // Mockup A, picked 2026-10-21. "Lyza B" hits one block (A's first) and
        // one page by title; the footer counts blocks only, uncapped, so it
        // reads "1 result". Shift+Enter opens the results page for the query
        // and hides the palette. An empty query and a query with no block
        // hits ("wizard" matches only Lyza Bauer's block, "zzz" nothing) keep
        // the footer hidden or show it accordingly.
        QVERIFY(write("Lyza Bauer", "- She is a wizard\n"));
        QVERIFY(write("A", "- Believes Lyza's work to be impractical.\n- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->openSearchPalette();
        auto *box = reader_->findChild<QLineEdit *>("searchPaletteBox");
        auto *footer = reader_->findChild<QWidget *>("searchPaletteFooter");
        auto *link = reader_->findChild<QLabel *>("searchPaletteViewAll");
        QVERIFY(box && footer && link);
        QVERIFY(!footer->isVisible());
        QTest::keyClicks(box, "zzz");
        QTest::qWait(200);
        QVERIFY(!footer->isVisible());
        box->clear();
        QTest::keyClicks(box, "Lyza B");
        QTRY_VERIFY_WITH_TIMEOUT(footer->isVisible(), 3000);
        QVERIFY2(link->text().contains("View all 1 result as a page"), qPrintable(link->text()));
        QTest::keyClick(box, Qt::Key_Return, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(reader_->location().kind, Location::Search, 3000);
        QCOMPARE(reader_->location().key, QString("Lyza B"));
        QVERIFY(!box->isVisible());
    }
    void searchPaletteSelectedRowIsRaisedWithAnAccentBarNotTheHighlight() {
        // Mockup B, picked 2026-10-21 after link-blue text on the blue
        // highlight. Hand-derived from the theme: the selected row's left 4 px
        // are theme.accent, its background theme.raised; an unselected row
        // shows neither. The link text keeps theme.link (no recolouring).
        QVERIFY(write("Lyza Bauer", "- She is a wizard\n"));
        QVERIFY(write("A", "- Believes Lyza's work to be impractical.\n- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->openSearchPalette();
        auto *box = reader_->findChild<QLineEdit *>("searchPaletteBox");
        auto *list = reader_->findChild<QListWidget *>("searchPaletteList");
        QVERIFY(box && list);
        QTest::keyClicks(box, "Lyza B");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 4, 3000);
        QCOMPARE(list->currentRow(), 1);
        const Theme theme = themeFromPalette();
        const QImage shot = list->viewport()->grab().toImage();
        const QRect sel = list->visualItemRect(list->item(1));
        const QRect other = list->visualItemRect(list->item(3));
        QCOMPARE(shot.pixelColor(sel.left() + 1, sel.center().y()).name(), theme.accent.name());
        QCOMPARE(shot.pixelColor(sel.left() + 6, sel.top() + 1).name(), theme.raised.name());
        QVERIFY(shot.pixelColor(other.left() + 1, other.center().y()).name() != theme.accent.name());
        QVERIFY(shot.pixelColor(other.left() + 6, other.top() + 1).name() != theme.raised.name());
        // The row's text is still the link colour somewhere in the selected row.
        bool linkSeen = false;
        for (int y = sel.top(); y < sel.bottom() && !linkSeen; ++y)
            for (int x = sel.left() + 10; x < sel.right() && !linkSeen; ++x)
                if (shot.pixelColor(x, y).name() == theme.link.name()) linkSeen = true;
        QVERIFY(linkSeen);
    }
    QPoint rowPoint(OutlineView *outline, const QString &id) {
        // A viewport point inside the direct row of block `id`, by hit-testing.
        for (int y = 0; y < outline->viewport()->height(); y += 2) {
            int i = -1;
            bool bullet = false;
            outline->anchorAt(QPoint(outline->viewport()->width() / 2, y), &i, &bullet);
            if (i >= 0 && outline->row(i).id == id) return QPoint(outline->viewport()->width() / 2, y + 4);
        }
        return QPoint(-1, -1);
    }
    void shiftUpInAnEditorTakesTheWholeBlockThenGrowsABlockSelection() {
        // Asked 2026-10-21, as Logseq: Shift+Up on the first line selects the
        // whole text first; the next Shift+Up leaves the editor with this
        // block and the one above selected. Shift+Down mirrors it downward.
        QVERIFY(write("A", "- Above\n- Target\n- After\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        const auto blocks = engine_.blocks("pages/A.md");
        emit reader_->outline()->editRequested(blocks[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 6);
        QTest::keyClick(edit, Qt::Key_Up, Qt::ShiftModifier);
        QVERIFY(liveText(reader_));
        QCOMPARE(edit->textCursor().selectedText(), QString("Target"));
        QTest::keyClick(edit, Qt::Key_Up, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!liveText(reader_), 3000);
        auto *outline = reader_->outline();
        QVERIFY(outline->hasSelection());
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[0].id);
        QCOMPARE(outline->selectionLast(), engine_.blocks("pages/A.md")[1].id);
        QTest::keyClick(outline, Qt::Key_Escape);
        emit outline->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(edit->textCursor().selectedText(), QString("Above"));
        QTest::keyClick(edit, Qt::Key_Down, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!liveText(reader_), 3000);
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[0].id);
        QCOMPARE(outline->selectionLast(), engine_.blocks("pages/A.md")[1].id);
    }
    void draggingAcrossBlocksSelectsTheRunFromTheSurfaceOrOutOfAnEditor() {
        // Asked 2026-10-21. A left press on D opens its editor; dragging up
        // onto B closes it and selects B..D. Then a drag that starts inside
        // an open editor on A and leaves it downward selects A..C.
        QVERIFY(write("A", "- A\n- B\n- C\n- D\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        const auto blocks = engine_.blocks("pages/A.md");
        const QPoint d = rowPoint(outline, blocks[3].id), b = rowPoint(outline, blocks[1].id);
        QVERIFY(d.y() > 0 && b.y() > 0 && b.y() < d.y());
        QTest::mousePress(outline->viewport(), Qt::LeftButton, Qt::NoModifier, d);
        QTRY_VERIFY_WITH_TIMEOUT(liveText(reader_), 3000);
        QTest::mouseMove(outline->viewport(), b);
        QTRY_VERIFY_WITH_TIMEOUT(!liveText(reader_), 3000);
        QVERIFY(outline->hasSelection());
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[1].id);
        QCOMPARE(outline->selectionLast(), engine_.blocks("pages/A.md")[3].id);
        QTest::mouseRelease(outline->viewport(), Qt::LeftButton, Qt::NoModifier, b);
        QCOMPARE(outline->selectedBlockIds().size(), 3);
        QTest::keyClick(outline, Qt::Key_Escape);
        QVERIFY(!outline->hasSelection());
        emit outline->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        const QPoint inside(10, edit->viewport()->height() / 2);
        QTest::mousePress(edit->viewport(), Qt::LeftButton, Qt::NoModifier, inside);
        const QPoint c = rowPoint(outline, engine_.blocks("pages/A.md")[2].id);
        QVERIFY(c.y() > 0);
        const QPoint below = edit->viewport()->mapFromGlobal(outline->viewport()->mapToGlobal(c));
        QVERIFY(below.y() >= edit->viewport()->height());
        QTest::mouseMove(edit->viewport(), below);
        QTRY_VERIFY_WITH_TIMEOUT(!liveText(reader_), 3000);
        QVERIFY(outline->hasSelection());
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[0].id);
        QCOMPARE(outline->selectionLast(), engine_.blocks("pages/A.md")[2].id);
        QTest::mouseRelease(outline->viewport(), Qt::LeftButton, Qt::NoModifier, c);
    }
    void searchIgnoresAccentsInTitlesSnippetsAndTheSidebarFilter() {
        // Asked 2026-10-21: "Cafe" must match the page Café; Brûlée too.
        // foldText keeps length: offsets found in the fold index the original.
        // ø has no decomposition and stays, as in the FTS tokenizer. A token as
        // long as the word emphasises the whole word, accent included.
        QCOMPARE(foldText(QStringLiteral("Café Brûlée Ærø 日本")), QStringLiteral("cafe brulee ærø 日本"));
        QCOMPARE(foldText(QStringLiteral("Café")).size(), 4);
        QVERIFY(write("Café", "- Brûlée served at the Café tonight\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->openSearchPalette();
        auto *box = reader_->findChild<QLineEdit *>("searchPaletteBox");
        auto *list = reader_->findChild<QListWidget *>("searchPaletteList");
        QVERIFY(box && list);
        QTest::keyClicks(box, "Cafe");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 4, 3000);  // header, page, header, block
        QCOMPARE(list->item(1)->data(Qt::UserRole + 2).toString(), QString("page Café"));
        QVERIFY2(list->item(3)->data(Qt::UserRole + 1).toString().contains(">Café</b>"),
                 qPrintable(list->item(3)->data(Qt::UserRole + 1).toString()));
        box->clear();
        QTest::keyClicks(box, "brulee");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 2, 3000);  // header, block
        QVERIFY2(list->item(1)->data(Qt::UserRole + 1).toString().contains(">Brûlée</b>"),
                 qPrintable(list->item(1)->data(Qt::UserRole + 1).toString()));
    }
    void findBarsCloseXIsABigRedButtonThatSinksWhenPressedAndEscapeStillCloses() {
        // Asked 2026-10-27: a big red X (mockup option B, XP manner): red at rest, and
        // it sinks in while pressed, so the pressed button is darker. A click and Esc close.
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto reds = [](QWidget *w) {
            const QImage image = w->grab().toImage();
            int n = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const QColor c = image.pixelColor(x, y);
                    if (c.red() > 180 && c.green() < 130 && c.blue() < 130) ++n;
                }
            return n;
        };
        reader_->openFind();
        auto *find = reader_->findChild<QLineEdit *>("findEdit");
        auto *close = reader_->findChild<QToolButton *>("findClose");
        QVERIFY(find && close && close->isVisible());
        auto brightness = [](QWidget *w) {
            const QImage image = w->grab().toImage();
            qint64 sum = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    sum += image.pixelColor(x, y).lightness();
            return double(sum) / (image.width() * image.height());
        };
        QVERIFY2(reds(close) > 100, qPrintable(QString("%1 red pixels at rest").arg(reds(close))));
        const double rest = brightness(close);
        close->setDown(true);
        QVERIFY2(brightness(close) < rest - 8,
                 qPrintable(QString("pressed %1 vs rest %2").arg(brightness(close)).arg(rest)));
        close->setDown(false);
        QTest::mouseClick(close, Qt::LeftButton);
        QVERIFY(!find->isVisible());
        reader_->openFind();
        QVERIFY(find->isVisible());
        QTest::keyClick(find, Qt::Key_Escape);
        QVERIFY(!find->isVisible());
    }
    // Asked 2026-10-27: the task box is a control. Expected bytes by hand: only the
    // keyword at the start changes; a priority after it, a later "TODO" in the
    // text, a heading's #s and the rest of the line stay as they were.
    QPoint taskBox(int block) {
        auto *outline = reader_->outline();
        const QString href = "task:" + engine_.blocks("pages/A.md")[block].id;
        QTest::qWait(20);  // a re-rendered row has no document until it is painted
        for (int y = 0; y < outline->viewport()->height(); y += 2)
            for (int x = 0; x < 500; ++x) {
                int row;
                bool bullet;
                if (outline->anchorAt(QPoint(x, y), &row, &bullet) == href)
                    return QPoint(x + 2, y + 2);
            }
        return {-1, -1};
    }
    // Sends a right-click's context menu event at `at`; returns the popup's object name
    // and entries, choosing `choose` when given, else closing it.
    QStringList contextMenuAt(QPoint at, const QString &choose = {}) {
        QStringList seen;
        // The timer lives in this call: a shot left pending by a click that opened no
        // menu would fire inside a later call's menu and write through a dead `seen`.
        QTimer shot;
        shot.setSingleShot(true);
        connect(&shot, &QTimer::timeout, this, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            seen << menu->objectName();
            QAction *pick = nullptr;
            for (auto *action : menu->actions()) {
                if (action->isSeparator()) continue;
                seen << action->text() + (action->isChecked() ? "*" : "");
                if (action->text() == choose) pick = action;
            }
            if (pick) QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(pick).center());
            else menu->close();
        });
        shot.start(50);
        auto *viewport = reader_->outline()->viewport();
        QContextMenuEvent event(QContextMenuEvent::Mouse, at, viewport->mapToGlobal(at));
        QApplication::sendEvent(viewport, &event);
        return seen;
    }
    // A point on a block's text: the first y where the pointer is a text cursor.
    QPoint textPointOf(int rowFromTop) {
        auto *viewport = reader_->outline()->viewport();
        int seen = 0, lastY = -100;
        for (int y = 40; y < 400; y += 2) {
            QTest::mouseMove(viewport, QPoint(viewport->width() / 2, y));
            if (viewport->cursor().shape() != Qt::IBeamCursor) continue;
            if (y - lastY > 12) ++seen;  // a new row of text
            lastY = y;
            if (seen == rowFromTop + 1) return QPoint(viewport->width() / 2, y);
        }
        return QPoint(-1, -1);
    }
    void copyBlockReferenceSettlesAnIdOnceAndTheEditorHidesIt() {
        // Block references (asked 2026-10-22, picked 2026-11-01): right-click a block ->
        // Copy block reference puts ((uuid)) on the clipboard, writing id:: into the file
        // first when the block has none, once; the embed form wraps it; the editor never
        // shows the generated id line (engine 0.7.30). Expected bytes by hand.
        QVERIFY(write("A", "- Alpha target\n- other\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(20);
        const QPoint first = textPointOf(0);
        QVERIFY(first.x() >= 0);
        QCOMPARE(contextMenuAt(first, "Copy block reference"),
                 QStringList({"blockMenu", "Copy block reference", "Copy block embed"}));
        const QRegularExpression ref("^\\(\\(([0-9a-f-]{36})\\)\\)$");
        QTRY_VERIFY_WITH_TIMEOUT(ref.match(QApplication::clipboard()->text()).hasMatch(), 5000);
        const QString uuid = ref.match(QApplication::clipboard()->text()).captured(1);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- Alpha target\n  id:: " + uuid.toUtf8() + "\n- other\n"), 5000);
        QApplication::clipboard()->setText("");
        contextMenuAt(textPointOf(0), "Copy block embed");
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), QString("{{embed ((%1))}}").arg(uuid), 5000);
        QCOMPARE(read(), QByteArray("- Alpha target\n  id:: " + uuid.toUtf8() + "\n- other\n"));  // once
        // The editor shows the text alone; typing keeps the id in the file.
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, 0);
        QTRY_VERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Alpha target"));
        QTest::keyClick(liveText(reader_), Qt::Key_End);
        QTest::keyClicks(liveText(reader_), " X");
        QVERIFY(reader_->finishEditing());
        QCOMPARE(read(), QByteArray("- Alpha target X\n  id:: " + uuid.toUtf8() + "\n- other\n"));
    }
    void taskBoxClickTogglesAndRightClickChoosesAState() {
        QVERIFY(QDir().mkpath(assetsDir()));
        QImage picture(40, 40, QImage::Format_RGB32);
        picture.fill(Qt::darkCyan);
        QVERIFY(picture.save(QDir(assetsDir()).filePath("pic.png")));
        QVERIFY(write("A", "- TODO [#A] buy rope, TODO later too\n"
                           "- DONE fixed it\n"
                           "- ## LATER heading task\n"
                           "- plain TODO in text ![pic](../assets/pic.png)\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->setAssetsRoot(QFileInfo(assetsDir()).canonicalFilePath());
        reader_->refresh();
        QTest::qWait(20);
        auto *outline = reader_->outline();
        auto taskOf = [&](int block) {
            const QString id = engine_.blocks("pages/A.md")[block].id;
            for (int i = 0; i < outline->rowCount(); ++i)
                if (outline->row(i).id == id && outline->row(i).markup) return qs(outline->row(i).markup->task);
            return QString("missing");
        };
        // Not a task: no box on the fourth block.
        QCOMPARE(taskBox(3), QPoint(-1, -1));
        // TODO -> DONE, the row redrawn at once (no wait), the file written.
        QPoint box = taskBox(0);
        QVERIFY(box.x() >= 0);
        QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, box);
        QCOMPARE(taskOf(0), QString("DONE"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- DONE [#A] buy rope, TODO later too\n"
                                                     "- DONE fixed it\n"
                                                     "- ## LATER heading task\n"
                                                     "- plain TODO in text ![pic](../assets/pic.png)\n"), 5000);
        // DONE -> TODO.
        QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, taskBox(1));
        QCOMPARE(taskOf(1), QString("TODO"));
        // LATER under a heading -> DONE, the #s kept.
        QTest::mouseClick(outline->viewport(), Qt::LeftButton, Qt::NoModifier, taskBox(2));
        QCOMPARE(taskOf(2), QString("DONE"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- DONE [#A] buy rope, TODO later too\n"
                                                     "- TODO fixed it\n"
                                                     "- ## DONE heading task\n"
                                                     "- plain TODO in text ![pic](../assets/pic.png)\n"), 5000);
        QVERIFY(!liveText(reader_));  // a click on the box edits; it does not open an editor
        // One undo takes back exactly the last click.
        emit outline->undoRequested(false);
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- DONE [#A] buy rope, TODO later too\n"
                                                     "- TODO fixed it\n"
                                                     "- ## LATER heading task\n"
                                                     "- plain TODO in text ![pic](../assets/pic.png)\n"), 5000);
        QVERIFY(reader_->finishEditing());
        QTest::qWait(20);
        // Right-click on a box: every state, the current one checked; WAITING replaces DONE.
        QStringList menu = contextMenuAt(taskBox(0), "WAITING");
        QCOMPARE(menu, QStringList({"taskMenu", "TODO", "DOING", "DONE*", "LATER", "NOW", "WAITING", "CANCELED"}));
        QCOMPARE(taskOf(0), QString("WAITING"));
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- WAITING [#A] buy rope, TODO later too\n"
                                                     "- TODO fixed it\n"
                                                     "- ## LATER heading task\n"
                                                     "- plain TODO in text ![pic](../assets/pic.png)\n"), 5000);
        // Choosing the current state writes nothing.
        QCOMPARE(contextMenuAt(taskBox(0), "WAITING").value(6), QString("WAITING*"));
        QTest::qWait(400);
        QVERIFY(read().startsWith("- WAITING [#A]"));
        // The image's own menu still opens on the image, and nothing on plain text.
        auto *viewport = outline->viewport();
        const QPoint plain = taskBox(2);  // the task row: its text right of the box
        QPoint image(-1, -1);
        int imageRow = -1;
        for (int i = 0; i < outline->rowCount(); ++i)
            if (outline->row(i).images) imageRow = i;
        QVERIFY(imageRow >= 0);
        // Find the image's own clickable pixel wherever it rendered. The bullet is clickable
        // too, and the image's x depends on the width of the text before it, which varies with
        // the machine's fonts: a fixed scan from x=900 found the bullet instead on a second machine
        // (2026-10-29). In this row only the bullet and the image are clickable, so a
        // hand-cursor pixel that anchorAt does not call a bullet is the image.
        for (int y = 0; y < viewport->height() && image.x() < 0; y += 3) {
            for (int x = viewport->width() - 1; x > 0 && image.x() < 0; x -= 2) {
                int row;
                bool bullet;
                outline->anchorAt(QPoint(x, y), &row, &bullet);
                if (row != imageRow || bullet) continue;
                QTest::mouseMove(viewport, QPoint(x, y));
                if (viewport->cursor().shape() == Qt::PointingHandCursor) image = QPoint(x, y);
            }
        }
        QVERIFY(image.x() >= 0);
        menu = contextMenuAt(image);
        QVERIFY2(!menu.isEmpty() && menu.contains("Open image") && !menu.contains("TODO"), qPrintable(menu.join(",")));
        // Plain text of a block: its own menu (block references, 0.7.83), not the image menu.
        QCOMPARE(contextMenuAt(QPoint(plain.x() + 120, plain.y())), QStringList({"blockMenu", "Copy block reference", "Copy block embed"}));
        // A middle click on a box opens no tab.
        auto *tabs = window_->findChild<TabBar *>("pageTabs");
        const int count = tabs->count();
        QTest::mouseClick(viewport, Qt::MiddleButton, Qt::NoModifier, taskBox(1));
        QCOMPARE(tabs->count(), count);
    }
    void findInPageIgnoresAccents() {
        // Asked 2026-10-21, after the palette: Ctrl+F "cafe" finds Café twice
        // on this page (block and title), the count says so, and F3 walks
        // them without losing the current one; "brulee" finds Brûlée once.
        QVERIFY(write("Café", "- Brûlée served at the Café tonight\n- plain\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->go({Location::PageView, "pages/Café.md", {}});
        reader_->openFind();
        auto *find = reader_->findChild<QLineEdit *>("findEdit");
        auto *count = reader_->findChild<QLabel *>("findCount");
        QVERIFY(find && count);
        QTest::keyClicks(find, "cafe");
        QTRY_COMPARE_WITH_TIMEOUT(count->text(), QString("1 / 2"), 3000);
        QTest::keyClick(find, Qt::Key_F3);
        QCOMPARE(count->text(), QString("2 / 2"));
        find->clear();
        QTest::keyClicks(find, "brulee");
        QTRY_COMPARE_WITH_TIMEOUT(count->text(), QString("1 / 1"), 3000);
        find->clear();
        QTest::keyClicks(find, "zzz");
        QTRY_VERIFY2_WITH_TIMEOUT(count->text().startsWith("0"), qPrintable(count->text()), 3000);
    }
    void questionMarkShowsTheKeysOverThePageAndEscapeHidesThem() {
        // Asked 2026-10-21. On the reading surface ? opens the overlay; in an
        // editor it is text. Esc on the overlay hides it.
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->window()->raise();
        reader_->window()->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(reader_->window()));  // window shortcuts need it
        reader_->outline()->setFocus();
        QTest::keyClick(reader_->outline(), Qt::Key_Question, Qt::NoModifier);
        auto *help = reader_->findChild<QFrame *>("helpOverlay");
        QVERIFY(help);
        QTRY_VERIFY_WITH_TIMEOUT(help->isVisible(), 2000);
        QTest::keyClick(help, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!help->isVisible(), 2000);
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClicks(edit, "?");
        QVERIFY(!help->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- ?north south\n"), 5000);
    }
    void aPollReplyThatReplacesTheEditorsTextIsLogged() {
        // The trap for the unreproduced input-loss report: when the engine's
        // reply changes the block under the caret, one line lands in the log.
        const QString log = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                                .filePath("leyline/editor-events.log");
        QFile::remove(log);
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClicks(edit, "x");
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- xnorth south\n"), 5000);
        QVERIFY(write("A", "- xnorth south OUTSIDE\n"));
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClicks(edit, "y");  // the next save merges the outside text back
        QTRY_VERIFY_WITH_TIMEOUT(liveText(reader_) && liveText(reader_)->toPlainText().contains("OUTSIDE"), 5000);
        QFile f(log);
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(log));
        const QByteArray line = f.readAll();
        QVERIFY2(line.contains("\treplaced\tpages/A.md\t") && line.contains("engine[xnorth southy OUTSIDE]") ||
                     line.contains("engine[xnorth south OUTSIDEy]"),
                 line.constData());
    }
    void typingAHashBracketInANewBlockBelowATagKeepsTheInput() {
        // Reported 2026-10-21 (before completion existed): in a new block below
        // #[[Xanathar Guild]], typing "#[" sometimes stopped showing input and
        // left "garbage with an indent". Repeat the sequence; the widget and the
        // file must both hold exactly what was typed.
        for (int round = 0; round < 12; ++round) {
            QVERIFY(write("A", "- #[[Xanathar Guild]]\n"));
            QString error;
            QVERIFY(engine_.open(root_.path(), &error));
            reader_->refresh();
            emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, BlockEditor::caretAtEnd);
            QTest::qWait(30);
            auto *edit = liveText(reader_);
            QVERIFY(edit);
            QTest::keyClick(edit, Qt::Key_End);
            QTest::keyClick(edit, Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(liveText(reader_) && liveText(reader_)->toPlainText().isEmpty(), 3000);
            edit = liveText(reader_);
            QTest::keyClicks(edit, "#[");
            if (round % 2) QTest::keyClicks(edit, "[Xa");
            const QString typed = round % 2 ? "#[[Xa" : "#[";
            QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- #[[Xanathar Guild]]\n- " + typed.toUtf8() + "\n"), 5000);
            QVERIFY2(liveText(reader_) && liveText(reader_)->toPlainText() == typed,
                     qPrintable(QString("round %1: widget shows '%2'").arg(round).arg(liveText(reader_) ? liveText(reader_)->toPlainText() : "<none>")));
            QVERIFY(reader_->finishEditing());
        }
    }
    void autosaveWithoutExplicitFlush_data() {
        QTest::addColumn<int>("lines");
        QTest::newRow("small") << 0;
        QTest::newRow("large") << 1800;
    }
    void autosaveWithoutExplicitFlush() {
        QFETCH(int, lines);
        QByteArray original = "- north south\n";
        for (int i = 0; i < lines; ++i)
            original += "- Filler " + QByteArray::number(i) + ": " + QByteArray("unchanged synthetic text ").repeated(15) + "\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        QTest::keyClicks(text(reader_), "x");
        QTRY_VERIFY_WITH_TIMEOUT(read().startsWith("- xnorth south\n"), 5000);
        original.insert(2, 'x');
        QCOMPARE(read(), original);
    }
    QByteArray tinyPng() {
        QImage image(4, 3, QImage::Format_RGB32);
        image.fill(Qt::red);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return bytes;
    }
    QString assetsDir() const { return root_.filePath("assets"); }
    void pastingBytesLogseqAlreadyStoredLinksThatFileInsteadOfACopy() {
        // Wireleaf TODO (2026-10-30): a graph imported from Logseq holds images under
        // Logseq's names (image_<ms>_<n>.png); re-pasting one must not make a hash-named
        // twin. Same bytes anywhere in assets (size, then sha256) -> the existing file is
        // the link. A same-sized file of other bytes is not it.
        QVERIFY(write("A", "- north south\n"));
        QVERIFY(QDir(root_.path()).mkpath("assets"));
        const QByteArray png = tinyPng();
        QByteArray other = png;
        other[other.size() - 1] = other[other.size() - 1] ^ 1;  // same size, different bytes
        for (const auto &f : QList<QPair<QString, QByteArray>>{
                 {"assets/image_1700000000000_0.png", png}, {"assets/image_1700000000001_0.png", other}}) {
            QFile file(root_.filePath(f.first));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(f.second);
        }
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 0);
        auto *mime = new QMimeData;
        mime->setData("image/png", png);
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        QTRY_COMPARE_WITH_TIMEOUT(read(), QByteArray("- ![image.png](../assets/image_1700000000000_0.png)north south\n"), 5000);
        QCOMPARE(QDir(assetsDir()).entryList(QDir::Files).size(), 2);  // no third file
    }
    void pastingAnImageWritesItToAssetsAndLinksItAtTheCaret() {
        // Asked 2026-10-26: image paste into Logseq's assets folder. PNG bytes
        // on the clipboard land in assets/image_<sha256>.png exactly as copied,
        // and the block gets ![image.png](../assets/<file>) at the caret.
        // Pasting the same bytes again links the same file ("makes a new image
        // each paste ... use a hash as the internal name"); other bytes make a
        // second file.
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QVERIFY(!QDir(assetsDir()).exists());
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 0);
        const QByteArray png = tinyPng();
        auto *mime = new QMimeData;
        mime->setData("image/png", png);
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        const QRegularExpression once("^- !\\[image\\.png\\]\\(\\.\\./assets/(image_[0-9a-f]{64}\\.png)\\)north south\\n$");
        QTRY_VERIFY_WITH_TIMEOUT(once.match(QString::fromUtf8(read())).hasMatch(), 5000);
        const QString name = once.match(QString::fromUtf8(read())).captured(1);
        QFile stored(QDir(assetsDir()).filePath(name));
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QCOMPARE(stored.readAll(), png);  // the bytes as copied, not re-encoded
        QCOMPARE(name, QString("image_%1.png").arg(QString::fromLatin1(QCryptographicHash::hash(png, QCryptographicHash::Sha256).toHex())));
        setCaret(edit, edit->toPlainText().size());
        mime = new QMimeData;
        mime->setData("image/png", png);
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        const QRegularExpression twice("north south!\\[image\\.png\\]\\(\\.\\./assets/(image_[0-9a-f]{64}\\.png)\\)\\n$");
        QTRY_VERIFY_WITH_TIMEOUT(twice.match(QString::fromUtf8(read())).hasMatch(), 5000);
        QCOMPARE(twice.match(QString::fromUtf8(read())).captured(1), name);  // the same file
        QCOMPARE(QDir(assetsDir()).entryList(QDir::Files).size(), 1);
        QImage other(4, 3, QImage::Format_RGB32);
        other.fill(Qt::green);
        QByteArray otherPng;
        QBuffer buffer(&otherPng);
        buffer.open(QIODevice::WriteOnly);
        other.save(&buffer, "PNG");
        mime = new QMimeData;
        mime->setData("image/png", otherPng);
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        QTRY_COMPARE_WITH_TIMEOUT(QDir(assetsDir()).entryList(QDir::Files).size(), 2, 5000);
    }
    void pastingABrowserImageKeepsItsOriginAsTheLinkTitle() {
        // A copy from a browser carries the image's origin in text/html. The
        // file is named after it and the link keeps the URL as its title, which
        // the inline parser accepts (and Logseq renders).
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 0);
        auto *mime = new QMimeData;
        mime->setData("image/png", tinyPng());
        mime->setHtml("<meta charset=\"utf-8\"><img src=\"https://example.org/art/pic.jpg\" alt=\"a picture\">");
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        const QRegularExpression link("^- !\\[pic\\.jpg\\]\\(\\.\\./assets/pic_[0-9a-f]{64}\\.png \"https://example\\.org/art/pic\\.jpg\"\\)north south\\n$");
        QTRY_VERIFY_WITH_TIMEOUT(link.match(QString::fromUtf8(read())).hasMatch(), 5000);
    }
    void pastingAnImageFileCopiesItIntoAssetsUnderItsOwnName() {
        // A file copied in the file manager arrives as a file:// URL. It is
        // copied into assets as <stem>_<sha256>.<ext>, bytes intact, and the alt
        // text is its original name.
        QVERIFY(write("A", "- north south\n"));
        QImage photo(6, 5, QImage::Format_RGB32);
        photo.fill(Qt::blue);
        const QString source = root_.filePath("photo.jpg");
        QVERIFY(photo.save(source, "JPEG"));
        QFile original(source);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray bytes = original.readAll();
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 0);
        auto *mime = new QMimeData;
        mime->setUrls({QUrl::fromLocalFile(source)});
        QApplication::clipboard()->setMimeData(mime);
        edit->paste();
        const QRegularExpression link("^- !\\[photo\\.jpg\\]\\(\\.\\./assets/(photo_[0-9a-f]{64}\\.jpg)\\)north south\\n$");
        QTRY_VERIFY_WITH_TIMEOUT(link.match(QString::fromUtf8(read())).hasMatch(), 5000);
        QFile copy(QDir(assetsDir()).filePath(link.match(QString::fromUtf8(read())).captured(1)));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), bytes);
    }
    void pastingAnImageOntoASelectionAddsABlockAfterIt() {
        QVERIFY(write("A", "- A\n- B\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        QTest::qWait(50);
        QVERIFY(liveText(reader_));
        QVERIFY(reader_->leaveEditorSelected());  // was Esc until 0.8.4
        auto *outline = reader_->outline();
        QTRY_VERIFY_WITH_TIMEOUT(outline->hasSelection(), 2000);
        auto *mime = new QMimeData;
        mime->setData("image/png", tinyPng());
        QApplication::clipboard()->setMimeData(mime);
        QTest::keyClick(outline, Qt::Key_V, Qt::ControlModifier);
        const QRegularExpression block("^- A\\n- !\\[image\\.png\\]\\(\\.\\./assets/image_[0-9a-f]{64}\\.png\\)\\n- B\\n$");
        QTRY_VERIFY_WITH_TIMEOUT(block.match(QString::fromUtf8(read())).hasMatch(), 5000);
        QCOMPARE(outline->selectionFirst(), engine_.blocks("pages/A.md")[1].id);  // the new block is selected
    }
    void pastingANonBreakingSpaceKeepsItInTheFile() {
        // QTextDocument::toPlainText() folds U+00A0 into a plain space; the file must
        // carry the character that was pasted. Expected bytes: "- a" C2 A0 "bnorth south".
        QVERIFY(write("A", "- north south\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        openEdit(reader_);
        QApplication::clipboard()->setText(QString("a\u00a0b"));
        QVERIFY(liveText(reader_));
        liveText(reader_)->paste();
        const QByteArray expected = QByteArray("- a\xC2\xA0") + "bnorth south\n";
        QTRY_COMPARE_WITH_TIMEOUT(read(), expected, 5000);
    }
    void editingThroughAnEmbedWritesTheEmbeddedPage() {
        // An embedded block belongs to its own page: typing into it changes that file.
        const QByteArray beast = "11111111-1111-4111-8111-111111111111";
        const QByteArray remote = "- Beast\n  id:: " + beast + "\n\t- Claws\n";
        QVERIFY(write("B", remote));
        QVERIFY(write("A", "- Host:\n\t- {{embed ((" + beast + "))}}\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->go({Location::PageView, "pages/A.md", {}});
        QTest::qWait(50);
        emit reader_->outline()->editRequested(QString::fromLatin1(beast), -1);
        QTest::qWait(50);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY2(edit->toPlainText().startsWith("Beast"), qPrintable(edit->toPlainText()));  // the id line is hidden
        QTest::keyClick(edit, Qt::Key_Home, Qt::ControlModifier);
        QTest::keyClicks(edit, "x");
        auto remoteNow = [&] {
            QFile file(root_.filePath("pages/B.md"));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QTRY_COMPARE_WITH_TIMEOUT(remoteNow(), QByteArray("- xBeast\n  id:: " + beast + "\n\t- Claws\n"), 5000);
        QCOMPARE(read(), QByteArray("- Host:\n\t- {{embed ((" + beast + "))}}\n"));
    }
    void theReadingRowIsNotPaintedUnderItsEditor() {
        // Editing a table block: the raw lines are shorter than the rendered table,
        // and the table's shaded bands used to show through below the editor.
        QVERIFY(write("A", "- | Size | Price |\n  | Medium | 500 |\n  | Large | 800 |\n  | Huge | 3600 |\n"
                           "  | Gargantuan | none |\n- Below one\n- Below two\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        auto *viewport = reader_->outline()->viewport();
        const QRgb band = themeFromPalette().code.rgb();
        auto solidBandRows = [&](const QRect &exclude) {
            const QImage image = viewport->grab().toImage();
            int rows = 0;
            for (int y = 0; y < image.height(); ++y) {
                if (y >= exclude.top() && y <= exclude.bottom()) continue;
                int run = 0, longest = 0;
                for (int x = 0; x < image.width(); ++x) {
                    run = image.pixel(x, y) == band ? run + 1 : 0;
                    longest = std::max(longest, run);
                }
                if (longest >= 100) ++rows;  // a table band, never antialiased text
            }
            return rows;
        };
        QVERIFY(solidBandRows(QRect()) > 10);  // the reading table is there before editing
        openEdit(reader_);
        auto *block = reader_->findChild<BlockEditor *>("blockEditor");
        QVERIFY(block && liveText(reader_));
        QTest::qWait(120);
        QCOMPARE(solidBandRows(block->geometry()), 0);
    }
    void initTestCase() {
        // Private XDG directories and QSettings path: set in main(), before the application.
    }
    void editingNearThePageBottomKeepsUnchangedRowsInPlace() {
        QByteArray original;
        for (int i = 0; i < 100; ++i)
            original += "- Paragraph " + QByteArray::number(i) + " for the viewport check\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        window_->resize(1200, 850);
        window_->toggleSidebar();
        QTest::qWait(80);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const QPoint point(viewport->width() - 80, 400);
        for (int i = 0; i < 12; ++i) {
            QWheelEvent wheel(point, viewport->mapToGlobal(point), QPoint(), QPoint(0, -120),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(viewport, &wheel);
            QTest::qWait(15);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!outline->scrolling(), 2000);
        QTest::qWait(80);
        const QRect band(80, 0, viewport->width() - 180, 90);
        const auto before = viewport->grab(band).toImage();
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier,
                          QPoint(viewport->width() / 2, viewport->height() - 200));
        QVERIFY(liveText(reader_));
        QTest::qWait(100);
        QCOMPARE(read(), original);
        QVERIFY2(viewport->grab(band).toImage() == before,
                 "Opening a visible editor shifted unchanged rows above it");
    }
    void openingAnEditorKeepsTheRowsAboveAndBelowInPlace() {
        // Asked 2026-10-19: the edited row grew taller than its neighbours. A plain
        // block's editor must occupy exactly its reading row minus the row's 3px
        // padding (outline.cpp), so nothing above or below it moves.
        QVERIFY(write("A", "- Alpha beta gamma\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(50);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const int x = viewport->width() / 2;
        // Probe the real hover handler synchronously: QTest::mouseMove warps the
        // native pointer and its delayed/coalesced event can describe a previous
        // position, making a row boundary measurement depend on X11 timing.
        auto editable = [&](int y) {
            const QPoint point(x, y);
            QMouseEvent move(QEvent::MouseMove, point, viewport->mapToGlobal(point),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &move);
            return viewport->cursor().shape() == Qt::IBeamCursor;
        };
        int top = -1, below = -1;
        for (int y = 40; y < 400 && below < 0; y += 4) {
            if (top < 0 && editable(y))
                top = y;
            else if (top >= 0 && !editable(y))
                below = y;
        }
        QVERIFY(top > 0 && below > top);
        while (top > 40 && editable(top - 1))
            --top;
        while (below > top && !editable(below - 1))
            --below;
        const QRect above(0, 0, viewport->width() - 180, top - 1);
        const QRect under(0, below + 1, viewport->width() - 180, viewport->height() - below - 1);
        const auto aboveBefore = viewport->grab(above).toImage();
        const auto underBefore = viewport->grab(under).toImage();
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(x, top + 10));
        auto *block = reader_->findChild<BlockEditor *>("blockEditor");
        QVERIFY(block && liveText(reader_));
        QTest::qWait(100);
        QCOMPARE(block->y(), top + 3);
        QCOMPARE(block->height(), below - top - 6);
        QVERIFY2(viewport->grab(above).toImage() == aboveBefore,
                 "Opening the editor moved the rows above it");
        QVERIFY2(viewport->grab(under).toImage() == underBefore,
                 "Opening the editor moved the rows below it");
    }
    void clickingLastLineOfWrappedBlockKeepsItsFirstLineVisible() {
        const QByteArray original =
            "- There is a local belief that the Bauer family follows Tyr. Their emblems "
            "depict scales, in one case for justice and in the other for fair trade. "
            "That detail may be lost in translation, though people still repeat the story. "
            "The town remembers the claim from several travelers, each of whom tells "
            "it differently and adds another reason to believe the old comparison.\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        auto *viewport = reader_->outline()->viewport();
        const int x = viewport->width() / 2;
        auto editable = [&](int y) {
            const QPoint point(x, y);
            QMouseEvent move(QEvent::MouseMove, point, viewport->mapToGlobal(point),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &move);
            return viewport->cursor().shape() == Qt::IBeamCursor;
        };
        int top = -1, below = -1;
        for (int y = 40; y < 400 && below < 0; ++y) {
            if (top < 0 && editable(y))
                top = y;
            else if (top >= 0 && !editable(y))
                below = y;
        }
        QVERIFY(top >= 0 && below > top);
        const QPoint click(x, below - 8);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, click);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(100);
        QVERIFY(edit->document()->firstBlock().layout()->lineCount() >= 3);
        QVERIFY2(edit->textCursor().position() > edit->toPlainText().size() / 2,
                 "The click did not land on the lower lines");
        QCOMPARE(edit->verticalScrollBar()->value(), 0);
        QCOMPARE(read(), original);
    }
    void anOpenEditorDoesNotRepaintWhileIdle() {
        // Found 2026-10-20: with an editor open and no input, the main thread ran
        // at ~97% of a core on every page size. A settled view may repaint a few
        // times (focus, caret, status); hundreds of paints in half a second is a loop.
        openEdit(reader_);
        QVERIFY(liveText(reader_));
        QTest::qWait(300);
        int paints = 0;
        auto connection = connect(reader_->outline(), &OutlineView::painted, [&] { ++paints; });
        QTest::qWait(500);
        disconnect(connection);
        QVERIFY2(paints <= 5, qPrintable(QString("%1 paints in 500 ms with an idle editor").arg(paints)));
    }
    void caretRectangleRevealUsesOnlyTheMissingPixels() {
        QByteArray original;
        for (int i = 0; i < 100; ++i)
            original += "- Row\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(50);
        auto *outline = reader_->outline();
        outline->setScrollValue(500);
        outline->revealRect(QRect(20, 11, 1, 21));
        QCOMPARE(outline->scrollValue(), 500);
        outline->revealRect(QRect(20, -9, 1, 21));
        QCOMPARE(outline->scrollValue(), 491);
        // Top H+9, height19 => bottom H+27, exactly28 pixels past H-1.
        outline->revealRect(QRect(20, outline->viewport()->height() + 9, 1, 19));
        QCOMPARE(outline->scrollValue(), 519);
    }
    void offscreenCaretScrollsOnlyToTheNearestViewportEdge() {
        QByteArray original;
        for (int i = 0; i < 100; ++i)
            original += "- Paragraph " + QByteArray::number(i) + "\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(50);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        emit outline->editRequested(engine_.blocks("pages/A.md")[50].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(100);
        const auto caret = [&] {
            return QRect(edit->viewport()->mapTo(viewport, edit->cursorRect().topLeft()),
                         edit->cursorRect().size());
        };
        QVERIFY(viewport->rect().contains(caret()));
        outline->setScrollValue(0);
        QTest::qWait(30);
        const int bottomDelta = caret().bottom() - viewport->rect().bottom();
        QVERIFY2(bottomDelta > 0, qPrintable(QString("scroll=%1 caretY=%2 viewportH=%3 text=%4")
                                                 .arg(outline->scrollValue())
                                                 .arg(caret().top())
                                                 .arg(viewport->height())
                                                 .arg(edit->toPlainText())));
        QTest::keyClick(edit, Qt::Key_Right);
        // Settled caret geometry includes the outline's next lazy measurement.
        QTRY_COMPARE(caret().bottom(), viewport->rect().bottom());
        QVERIFY(outline->scrollValue() > 0);
        outline->setScrollValue(outline->verticalScrollBar()->maximum());
        QTest::qWait(30);
        QVERIFY(caret().top() < 0);
        QTest::keyClick(edit, Qt::Key_Left);
        QTRY_COMPARE(caret().top(), 0);
    }
    void tallEditorUsesVisibleCaretEvenWhenItsBlockTopIsOffscreen() {
        QByteArray original = "- Above\n- Long block\n";
        for (int i = 0; i < 80; ++i)
            original += "  continuation " + QByteArray::number(i) + "\n";
        for (int i = 0; i < 80; ++i)
            original += "- After " + QByteArray::number(i) + "\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(50);
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(60);
        setCaret(edit, edit->toPlainText().size());
        QTest::qWait(60);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        outline->setScrollValue(outline->scrollValue() + edit->parentWidget()->y() + 120);
        QTest::qWait(30);
        QVERIFY(edit->parentWidget()->y() < 0);
        const QRect caret(edit->viewport()->mapTo(viewport, edit->cursorRect().topLeft()),
                          edit->cursorRect().size());
        QVERIFY(viewport->rect().contains(caret));
        const int before = outline->scrollValue();
        QTest::keyClick(edit, Qt::Key_Left);
        QTest::qWait(50);
        QCOMPARE(outline->scrollValue(), before);
    }
    void revealingTheRightPaneCaretLeavesThePrimaryViewportAlone() {
        QByteArray original;
        for (int i = 0; i < 100; ++i)
            original += "- Paragraph " + QByteArray::number(i) + "\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *tabs = window_->findChild<TabBar *>();
        QTest::mouseClick(tabs, Qt::RightButton, Qt::NoModifier, tabs->tabRect(0).center());
        auto *right = window_->findChild<Reader *>("secondaryReader");
        QVERIFY(right && right->isVisible());
        QTest::qWait(60);
        reader_->outline()->setScrollValue(700);
        QTest::qWait(30);
        emit right->outline()->editRequested(engine_.blocks("pages/A.md")[70].id, -1);
        QTest::qWait(100);
        auto *edit = liveText(right);
        QVERIFY(edit);
        QCOMPARE(reader_->outline()->scrollValue(), 700);
        QVERIFY(right->outline()->scrollValue() > 0);
        const QRect caret(
            edit->viewport()->mapTo(right->outline()->viewport(), edit->cursorRect().topLeft()),
            edit->cursorRect().size());
        QVERIFY(right->outline()->viewport()->rect().contains(caret));
    }
    void visibleCaretKeepsViewportSteadyAcrossClickIndentUndoAndSplit() {
        QByteArray original;
        for (int i = 0; i < 100; ++i)
            original += "- Paragraph " + QByteArray::number(i) + " with text\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        auto *outline = reader_->outline();
        outline->setScrollValue(700);
        QTest::qWait(60);
        outline->setScrollValue(700);
        QTest::qWait(30);
        auto *viewport = outline->viewport();
        QPoint target(viewport->width() / 2, viewport->height() - 160);
        for (int y = target.y(); y > target.y() - 40; --y) {
            QTest::mouseMove(viewport, QPoint(target.x(), y));
            if (viewport->cursor().shape() == Qt::IBeamCursor) {
                target.setY(y);
                break;
            }
        }
        const int before = outline->scrollValue();
        QCOMPARE(before, 700);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, target);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(100);
        QCOMPARE(outline->scrollValue(), before);
        const auto caret = [&] {
            return QRect(edit->viewport()->mapTo(viewport, edit->cursorRect().topLeft()),
                         edit->cursorRect().size());
        };
        QVERIFY(viewport->rect().contains(caret()));
        QTest::keyClick(edit, Qt::Key_Tab);
        QTest::qWait(50);
        QCOMPARE(outline->scrollValue(), before);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(outline->scrollValue(), before);
        QTest::keyClick(edit, Qt::Key_Return);
        QTest::qWait(50);
        QCOMPARE(outline->scrollValue(), before);
        QVERIFY(viewport->rect().contains(caret()));
    }
    void tabWaitsForDraftDurabilityBeforeChangingStructure() {
        const QByteArray original = "- Above\n- Target\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        controlSql("CREATE TRIGGER reject_gui_edit BEFORE UPDATE ON file_pages BEGIN SELECT "
                   "RAISE(ABORT,'injected write failure'); END;");
        edit->insertPlainText("KEPT ");
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(read(), original);
        QCOMPARE(edit->toPlainText(), QString("KEPT Target"));
        controlSql("DROP TRIGGER reject_gui_edit");
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(read(), QByteArray("- Above\n\t- KEPT Target\n"));
    }
    void addingTodayKeepsItVisibleBehindFutureDatedJournals() {
        QVERIFY(QDir(root_.path()).mkdir("journals"));
        for (int i = 1; i <= 12; ++i) {
            QFile future(root_.filePath(
                "journals/" + QDate::currentDate().addDays(i).toString("yyyy_MM_dd") + ".md"));
            QVERIFY(future.open(QIODevice::WriteOnly));
            future.write("- Future entry\n");
        }
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        emit reader_->sourceChanged({});
        reader_->go({Location::Journals, {}, {}});
        auto *button = reader_->findChild<QPushButton *>("addTodayJournal");
        QVERIFY(button && button->isVisible());
        QTest::mouseClick(button, Qt::LeftButton);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(100);
        QVERIFY(edit->geometry().intersects(reader_->outline()->viewport()->rect()));
        QVERIFY(edit->hasFocus());
        QCOMPARE(edit->toPlainText(), QString());
    }
    void tabRevealsCollapsedParentAndPreservesSelection() {
        const QByteArray original = "- Above\n  collapsed:: true\n\t- Hidden\n- Target\n- After\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        auto cursor = edit->textCursor();
        cursor.setPosition(1);
        cursor.setPosition(4, QTextCursor::KeepAnchor);
        edit->setTextCursor(cursor);
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(edit->textCursor().selectedText(), QString("arg"));
        QCOMPARE(read(),
                 QByteArray("- Above\n  collapsed:: true\n\t- Hidden\n\t- Target\n- After\n"));
        QTest::qWait(40);
        QVERIFY(edit->isVisible());
        QVERIFY(edit->geometry().intersects(reader_->outline()->viewport()->rect()));
        QVERIFY(reader_->state()->fold->revealed.contains(engine_.blocks("pages/A.md")[0].id));
        QVERIFY(!reader_->outline()->row(1).folded);
    }
    void tabIndentsSubtreeShiftTabOutdentsAndBothRedoBindingsWork() {
        const QByteArray original = "- Above\n- Target\n\t- Child\n- After\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 3);
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(read(), QByteArray("- Above\n\t- Target\n\t\t- Child\n- After\n"));
        QCOMPARE(edit->toPlainText(), QString("Target"));
        QCOMPARE(edit->textCursor().position(), 3);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(read(), original);
        QTest::keyClick(edit, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(engine_.blocks("pages/A.md")[1].depth, 1);
        QTest::keyClick(edit, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(read(), original);
        QCOMPARE(edit->textCursor().position(), 3);
        QVERIFY(edit->hasFocus());
    }
    void tabEligibilityPreservesRootFirstSiblingCodeAndComposition() {
        const QByteArray original =
            "- Above\n- [link](https://example.com)\n  ```rust\n  code\n  ```\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(edit->toPlainText(), QString("Above"));
        QTest::keyClick(edit, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(read(), original);
        QVERIFY(reader_->finishEditing());
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        edit = liveText(reader_);
        QVERIFY(edit);
        const int code = edit->toPlainText().indexOf("code");
        setCaret(edit, code);
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(engine_.blocks("pages/A.md")[1].depth, 0);
        QVERIFY(edit->toPlainText().contains("\tcode"));
        setCaret(edit, 0);
        QInputMethodEvent preedit("compose", {});
        QApplication::sendEvent(edit, &preedit);
        const QString beforeComposition = edit->toPlainText();
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(engine_.blocks("pages/A.md")[1].depth, 0);
        QCOMPARE(edit->toPlainText(), beforeComposition);
        QInputMethodEvent cancel;
        QApplication::sendEvent(edit, &cancel);
    }
    void journalsCreateTodayOnlyOnRequestAndStartEditing() {
        reader_->go({Location::Journals, {}, {}});
        auto *button = reader_->findChild<QPushButton *>("addTodayJournal");
        QVERIFY(button && button->isVisible());
        QVERIFY(!QFile::exists(root_.filePath("journals")));
        QVERIFY(!QFile::exists(root_.filePath("logseq/leyline.id")));
        const QString page = "journals/" + QDate::currentDate().toString("yyyy_MM_dd") + ".md";
        QTest::mouseClick(button, Qt::LeftButton);
        QFile journal(root_.filePath(page));
        QVERIFY(journal.open(QIODevice::ReadOnly));
        QCOMPARE(journal.readAll(), QByteArray("- \n"));
        QVERIFY(!button->isVisible());
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString());
        QTRY_VERIFY(edit->hasFocus());
        edit->insertPlainText("Today's notes");
        // Close our read handle before the save: Windows refuses the
        // rename-over while another handle is open (the draft is retained
        // for a retry instead, which is not what this test is about).
        journal.close();
        QVERIFY(reader_->finishEditing());
        QVERIFY(journal.open(QIODevice::ReadOnly));
        QCOMPARE(journal.readAll(), QByteArray("- Today's notes\n"));
        reader_->go({Location::PageView, "pages/A.md", {}});
        QVERIFY(!button->isVisible());
        reader_->go({Location::Journals, {}, {}});
        QVERIFY(!button->isVisible());
    }
    void deferredSaveIsAnnouncedAndRetriedWhenTheFileIsReleased() {
        // Windows refuses the rename-over while another handle without
        // share-delete is open; Unix lets a read-only folder stand in (the
        // save's temp file cannot be created). Either way the engine keeps the
        // draft and the window retries until the file takes it.
        openEdit(reader_);
        auto *edit = text(reader_);
        QVERIFY(edit);
#ifdef Q_OS_WIN
        QFile hold(source());
        QVERIFY(hold.open(QIODevice::ReadOnly));
        const auto release = [&] { hold.close(); };
#else
        const QString pages = root_.filePath("pages");
        const QFile::Permissions before = QFile(pages).permissions();
        QVERIFY(QFile::setPermissions(pages, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto release = [&] { QVERIFY(QFile::setPermissions(pages, before)); };
#endif
        QSignalSpy messages(reader_, &Reader::warning);  // refusals and failed saves since 0.7.63
        QTest::keyClicks(edit, "x");
        QVERIFY(reader_->finishEditing());
        QCOMPARE(read(), original_);
        QVERIFY(std::any_of(messages.cbegin(), messages.cend(), [](const QList<QVariant> &m) {
            return m.first().toString().contains("file not written");
        }));
        auto *status = window_->findChild<QLabel *>("windowStatus");
        QVERIFY(status);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("Save waiting for A"), 9000);
        QCOMPARE(read(), original_);
        release();
        QTRY_VERIFY_WITH_TIMEOUT(read().startsWith("- xnorth south\n"), 9000);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("Saved A"), 9000);
    }
    void journalButtonPreservesAConcurrentCreatorsEntry() {
        reader_->go({Location::Journals, {}, {}});
        auto *button = reader_->findChild<QPushButton *>("addTodayJournal");
        QVERIFY(button && button->isVisible());
        QVERIFY(QDir(root_.path()).mkdir("journals"));
        const QString page = "journals/" + QDate::currentDate().toString("yyyy_MM_dd") + ".md";
        QFile journal(root_.filePath(page));
        QVERIFY(journal.open(QIODevice::WriteOnly));
        const QByteArray external = "- Already here\r\n\t- Existing child\r\n";
        QCOMPARE(journal.write(external), external.size());
        journal.close();
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(journal.open(QIODevice::ReadOnly));
        QCOMPARE(journal.readAll(), external);
        QVERIFY(!button->isVisible());
        QVERIFY(liveText(reader_));
        QCOMPARE(liveText(reader_)->toPlainText(), QString("Already here"));
        QVERIFY(reader_->finishEditing());
    }
    void journalCreationFailureLeavesSourceUntouchedAndActionAvailable() {
        reader_->go({Location::Journals, {}, {}});
        auto *button = reader_->findChild<QPushButton *>("addTodayJournal");
        QFile obstruction(root_.filePath("journals"));
        QVERIFY(obstruction.open(QIODevice::WriteOnly));
        obstruction.write("keep me");
        obstruction.close();
        QSignalSpy messages(reader_, &Reader::warning);  // refusals and failed saves since 0.7.63
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(!messages.isEmpty());
        QVERIFY(!reader_->editing());
        QVERIFY(button->isVisible());
        QVERIFY(obstruction.open(QIODevice::ReadOnly));
        QCOMPARE(obstruction.readAll(), QByteArray("keep me"));
    }
    void clickingRawBacktickTextInTheEditorDoesNotCopy() {
        const QByteArray original = "- `echo raw` text\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QApplication::clipboard()->setText("keep this clipboard");
        setCaret(edit, 4);
        QTest::mouseClick(edit->viewport(), Qt::LeftButton, Qt::NoModifier,
                          edit->cursorRect().center());
        QCOMPARE(QApplication::clipboard()->text(), QString("keep this clipboard"));
        QCOMPARE(edit->toPlainText(), QString("`echo raw` text"));
        QCOMPARE(read(), original);
    }
    void arrowsCrossOnlyTheEdgeLineFlushDraftsAndKeepUndo() {
        const QByteArray original =
            "- abcdefghij Above head\n  abcdefghij Above tail\n- abcdefghij Middle head\n  "
            "abcdefghij Middle tail\n- abcdefghij Below head\n  abcdefghij Below tail\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 5);
        edit->insertPlainText("X");
        setCaret(edit, 5);
        const int x = caretX(edit), history = reader_->state()->cursor;
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("abcdefghij Above head\nabcdefghij Above tail"));
        QCOMPARE(edit->textCursor().position(), QString("abcdefghij Above head\n").size() + 5);
        QVERIFY(std::abs(caretX(edit) - x) <= 1);
        QCOMPARE(
            read(),
            QByteArray(
                "- abcdefghij Above head\n  abcdefghij Above tail\n- abcdeXfghij Middle head\n  "
                "abcdefghij Middle tail\n- abcdefghij Below head\n  abcdefghij Below tail\n"));
        QTest::keyClick(edit, Qt::Key_Up); // Native movement inside this block.
        QCOMPARE(liveText(reader_), edit);
        QCOMPARE(edit->textCursor().position(), 5);
        QTest::keyClick(edit, Qt::Key_Up); // First block has no preceding neighbor.
        QCOMPARE(liveText(reader_), edit);
        QCOMPARE(edit->textCursor().position(), 5);
        QTest::keyClick(edit, Qt::Key_Down);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 5);
        QVERIFY(edit->toPlainText().startsWith("abcdeXfghij Middle"));
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(liveText(reader_), edit);
        QCOMPARE(edit->textCursor().position(), QString("abcdeXfghij Middle head\n").size() + 5);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit->toPlainText().startsWith("abcdefghij Below"));
        QCOMPARE(edit->textCursor().position(), 5);
        QVERIFY(std::abs(caretX(edit) - x) <= 1);
        QCOMPARE(reader_->state()->cursor, history);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original);
        QVERIFY(liveText(reader_)->toPlainText().startsWith("abcdefghij Middle"));
    }
    void arrowsRetainPreferredPixelPositionThroughShortAndIndentedBlocks() {
        const QByteArray original =
            "- WWWWiiii abcdefghijklmnop\n- x\n- WWWWiiii abcdefghijklmnop\n  - iiiiiiii "
            "WWWWWWWWWWWWWWWWWWWWW\n- WWWWiiii abcdefghijklmnop\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 12);
        const int x = caretX(edit);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("x"));
        QCOMPARE(edit->textCursor().position(), 1);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 12);
        QVERIFY(std::abs(caretX(edit) - x) <= 1);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit->toPlainText().startsWith("iiiiiiii"));
        QVERIFY(std::abs(caretX(edit) - x) <= edit->fontMetrics().horizontalAdvance('W') / 2 + 2);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 12);
        QVERIFY(std::abs(caretX(edit) - x) <= 1);
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("x"));
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 12);
        QTest::keyClick(edit, Qt::Key_Left); // Horizontal movement resets the vertical goal.
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 11);
        QTest::keyClick(edit, Qt::Key_Home);
        const int left = caretX(edit);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 0); // Desired X is left of this indented viewport.
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 0);
        QCOMPARE(caretX(edit), left);
        QCOMPARE(read(), original);
    }
    void arrowsPreserveUnicodeCaretBoundaries() {
        const QByteArray original = QString("- 猫🙂é abcdef\n- x\n- 猫🙂é abcdef\n").toUtf8();
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 4);
        const int x = caretX(edit);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 1);
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->textCursor().position(), 4);
        QVERIFY(std::abs(caretX(edit) - x) <= 1);
        QCOMPARE(read(), original);
    }
    void arrowsUseWrappedRowsAndReachTheOppositeVisualEdge() {
        const QByteArray paragraph = QByteArray("Wide WWW narrow iii cats ").repeated(80);
        const QByteArray original = "- " + paragraph + "\n- " + paragraph + "\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 5);
        const int x = caretX(edit);
        const auto *initial = edit;
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(liveText(reader_), initial);
        QVERIFY(edit->textCursor().position() >
                5); // A wrapped row, still the same logical paragraph.
        setCaret(edit, 5);
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit != initial);
        QVERIFY(edit->textCursor().position() > paragraph.size() / 2);
        QTextCursor end(edit->document());
        end.movePosition(QTextCursor::End);
        QCOMPARE(edit->cursorRect().top(), edit->cursorRect(end).top());
        QVERIFY(std::abs(caretX(edit) - x) <= edit->fontMetrics().horizontalAdvance('W') / 2 + 2 ||
                edit->textCursor().atEnd());
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit->textCursor().position() < 15);
        QVERIFY(std::abs(caretX(edit) - x) <= 2);
        setCaret(edit, edit->toPlainText().size());
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(liveText(reader_), edit);
        QVERIFY(edit->textCursor().atEnd());
        QCOMPARE(read(), original);
    }
    void arrowsLeaveSelectionModifiersAndCompositionToQt() {
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        setCaret(edit, 0);
        QTest::keyClick(edit, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(liveText(reader_), edit);
        QVERIFY(edit->textCursor().hasSelection());
        setCaret(edit, 0);
        QTest::keyClick(edit, Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(liveText(reader_), edit);
        QInputMethodEvent preedit("に", {});
        QApplication::sendEvent(edit, &preedit);
        QTest::keyClick(edit, Qt::Key_Up);
        QCOMPARE(liveText(reader_), edit);
        QInputMethodEvent cancel;
        QApplication::sendEvent(edit, &cancel);
        QCOMPARE(read(), original_);
    }
    void arrowsUseVisibleFoldedNeighborsAndTheirOwnPane() {
        const QByteArray original = "- Parent\n  collapsed:: true\n  - Hidden child\n- Last\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        reader_->refresh();
        auto *tabs = window_->findChild<TabBar *>();
        QTest::mouseClick(tabs, Qt::RightButton, Qt::NoModifier, tabs->tabRect(0).center());
        auto *right = window_->findChild<Reader *>("secondaryReader");
        QVERIFY(right->isVisible());
        emit right->outline()->editRequested(engine_.blocks("pages/A.md")[2].id, -1);
        auto *edit = liveText(right);
        QVERIFY(edit);
        setCaret(edit, 1);
        QTest::keyClick(edit, Qt::Key_Up);
        edit = liveText(right);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("Parent"));
        QVERIFY(!reader_->editing());
        QCOMPARE(read(), original);
    }
    void arrowSwitchWaitsForDurabilityAndRetriesAfterFailure() {
        openEdit(reader_);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        controlSql("CREATE TRIGGER reject_gui_edit BEFORE UPDATE ON file_pages BEGIN SELECT "
                   "RAISE(ABORT,'injected write failure'); END;");
        edit->insertPlainText("KEPT ");
        setCaret(edit, edit->toPlainText().size());
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(liveText(reader_), edit);
        QVERIFY(edit->toPlainText().startsWith("KEPT "));
        QCOMPARE(read(), original_);
        controlSql("DROP TRIGGER reject_gui_edit");
        QTest::keyClick(edit, Qt::Key_Down);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("Child"));
        QVERIFY(read().startsWith("- KEPT north south\n"));
    }
    void emptyBlockKeysSelectTheCorrectNeighborAndUndo() {
        const QByteArray original = "- Above\n- \n- Below\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        for (bool backwards : {true, false}) {
            const auto blocks = engine_.blocks("pages/A.md");
            emit reader_->outline()->editRequested(blocks[1].id, -1);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            auto *edit = text(reader_);
            QVERIFY(edit);
            QCOMPARE(edit->toPlainText(), QString());
            const int history = reader_->state()->cursor;
            QTest::keyClick(edit, backwards ? Qt::Key_Backspace : Qt::Key_Delete);
            QTRY_COMPARE(read(), QByteArray("- Above\n- Below\n"));
            QCOMPARE(edit->toPlainText(), backwards ? QString("Above") : QString("Below"));
            QCOMPARE(edit->textCursor().position(), backwards ? 5 : 0);
            QCOMPARE(reader_->state()->cursor, history);
            QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(read(), original);
            QCOMPARE(edit->toPlainText(), QString());
            QVERIFY(reader_->finishEditing());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    }
    void backspaceAtStartAndDeleteAtEndRemoveAnEmptyNeighborOnly() {
        // Hand-derived: the empty leaf beside the caret goes; a neighbor with
        // text, or an empty one with children, stays and the key does nothing.
        // Since 0.7.88 that second half is the off state of "Backspace joins onto
        // the block above" (on by default, it joins instead: the test above it).
        Settings off;
        off.mergeOnBackspace = false;
        reader_->applySettings(off);
        struct Case {
            bool backwards;
            QByteArray original, expected;
            int caret;
        };
        const Case cases[] = {
            {true, "- Before\n- \n- Target\n- After\n", "- Before\n- Target\n- After\n", 0},
            {false, "- Before\n- Target\n- \n- After\n", "- Before\n- Target\n- After\n", 6},
            {true, "- \n\t- Child\n- Target\n", "- \n\t- Child\n- Target\n", 0},
        };
        for (const Case &c : cases) {
            QVERIFY(write("A", c.original));
            QString error;
            QVERIFY(engine_.open(root_.path(), &error));
            reader_->refresh();
            const auto blocks = engine_.blocks("pages/A.md");
            QString target;
            for (const auto &b : blocks)
                if (b.text == "Target")
                    target = b.id;
            QVERIFY(!target.isEmpty());
            emit reader_->outline()->editRequested(target, -1);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            auto *edit = text(reader_);
            QVERIFY(edit);
            QCOMPARE(edit->toPlainText(), QString("Target"));
            setCaret(edit, c.caret);
            QTest::keyClick(edit, c.backwards ? Qt::Key_Backspace : Qt::Key_Delete);
            QTRY_COMPARE(read(), c.expected);
            QTest::qWait(50);
            edit = liveText(reader_);
            QVERIFY(edit);
            QCOMPARE(edit->toPlainText(), QString("Target"));
            QCOMPARE(edit->textCursor().position(), c.caret);
            // The remaining neighbor is not empty: the key leaves it alone.
            QTest::keyClick(edit, c.backwards ? Qt::Key_Backspace : Qt::Key_Delete);
            QTest::qWait(50);
            QCOMPARE(read(), c.expected);
            QCOMPARE(liveText(reader_)->toPlainText(), QString("Target"));
            QVERIFY(reader_->finishEditing());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        reader_->applySettings(Settings());
    }
    void keypadEnterSplitsLikeReturnAndEnterAfterANewlineMakesAnEmptyBlock() {
        openEdit(reader_);
        auto *edit = text(reader_);
        setCaret(edit, 6);
        QTest::keyClick(edit, Qt::Key_Enter, Qt::KeypadModifier);
        // The block has a child: the text split off keeps it, with the id (asked 2026-11-15).
        const QByteArray split =
            "- north\n- south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n";
        QTRY_COMPARE(read(), split);
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("south"));
        // A trailing Shift+Enter line, then Enter at the end of the first line:
        // the new block is empty, not a block whose text is a newline.
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClick(edit, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(edit->toPlainText(), QString("south\n"));
        QTest::keyClick(edit, Qt::Key_Up);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE(read(), QByteArray("- north\n- south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n"
                                        "\t- Child\n- \n- Next\n"));
        edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString());
        QCOMPARE(edit->document()->lineCount(), 1);
    }
    void lastDeleteDoesNothingBackspaceRemovesAndSoleEmptyBlockStays() {
        QVERIFY(write("A", "- Above\n- "));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Delete);
        QCOMPARE(read(), QByteArray("- Above\n- "));
        QCOMPARE(edit->toPlainText(), QString());
        QTest::keyClick(edit, Qt::Key_Backspace);
        QTRY_COMPARE(read(), QByteArray("- Above\n"));
        QCOMPARE(edit->toPlainText(), QString("Above"));
        QVERIFY(reader_->finishEditing());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(write("A", "- \n"));
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->go({Location::PageView, "pages/B.md", {}});
        reader_->go({Location::PageView, "pages/A.md", {}});
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        edit = text(reader_);
        QVERIFY(edit);
        const int history = reader_->state()->cursor;
        QTest::keyClick(edit, Qt::Key_Backspace);
        QTest::keyClick(edit, Qt::Key_Delete);
        QCOMPARE(read(), QByteArray("- \n"));
        QCOMPARE(edit->toPlainText(), QString());
        QCOMPARE(reader_->state()->cursor, history);
        QVERIFY(reader_->editing());
    }
    void backspaceIntoFoldedPreviousBlockUsesTheVisibleParent() {
        const QByteArray original = "- Parent\n  collapsed:: true\n  - Hidden child\n- \n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        const auto blocks = engine_.blocks("pages/A.md");
        reader_->refresh();
        emit reader_->outline()->editRequested(blocks[2].id, -1);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QTest::keyClick(edit, Qt::Key_Backspace);
        QTRY_COMPARE(read(), QByteArray("- Parent\n  collapsed:: true\n  - Hidden child\n"));
        QCOMPARE(edit->toPlainText(), QString("Parent"));
        QCOMPARE(edit->textCursor().position(), 6);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original);
    }
    void redoAliasesWorkInEditorAndReadingSurface() {
        openEdit(reader_);
        auto *edit = text(reader_);
        QTest::keyClicks(edit, "OUR ");
        const QByteArray ours = QByteArray("- OUR ") + original_.mid(2);
        for (bool useY : {true, false}) {
            QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(read(), original_);
            QTest::keyClick(edit, useY ? Qt::Key_Y : Qt::Key_Z,
                            useY ? Qt::ControlModifier : (Qt::ControlModifier | Qt::ShiftModifier));
            QTRY_COMPARE(read(), ours);
            QTest::keyClick(edit, Qt::Key_Escape);
            QTRY_VERIFY(!reader_->editing());
            QTest::keyClick(reader_->outline(), Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(read(), original_);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            edit = text(reader_);
            QVERIFY(edit);
            QTest::keyClick(edit, Qt::Key_Escape);
            QTRY_VERIFY(!reader_->editing());
            QTest::keyClick(reader_->outline(), useY ? Qt::Key_Y : Qt::Key_Z,
                            useY ? Qt::ControlModifier : (Qt::ControlModifier | Qt::ShiftModifier));
            QTRY_COMPARE(read(), ours);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            edit = text(reader_);
            QVERIFY(edit);
        }
    }
    void enterAtTheStartInsertsAnEmptyBlockAboveAndKeepsEditingTheSame() {
        openEdit(reader_);  // caret at Home
        auto *edit = text(reader_);
        QCOMPARE(edit->textCursor().position(), 0);
        const int before = reader_->outline()->rowCount();
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE(read(), QByteArray("- \n") + original_);
        edit = text(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("north south"));  // the id line is hidden (engine 0.7.30)
        QCOMPARE(edit->textCursor().position(), 0);
        QTRY_COMPARE(reader_->outline()->rowCount(), before + 1);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original_);
        QCOMPARE(text(reader_)->toPlainText(), QString("north south"));  // the id line is hidden
    }
    void typingIntoABareBulletKeepsTheBlockAndLaterKeys() {
        // Sol, 2026-10-21: Logseq writes an empty block as a bare `-`.
        // The first key made `-#`, the parser lost the block, and every later key
        // hit "Block structure changed" until Escape. Engine 0.7.14 adds the
        // separator in the same splice; this is the same keys through the editor.
        QVERIFY(write("A", "## Session 4\n-\n- Next\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        // block 0 is now the bare heading (a normal first block since 0.7.68); the empty
        // bullet is block 1. Editing it repairs the heading to `- ## Session 4` on save.
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[1].id, -1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(50);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString());
        QTest::keyClicks(edit, "#");
        QTRY_COMPARE(read(), QByteArray("- ## Session 4\n- #\n- Next\n"));
        QTest::keyClicks(edit, "# Session 4:");
        QTRY_COMPARE(read(), QByteArray("- ## Session 4\n- ## Session 4:\n- Next\n"));
        QCOMPARE(text(reader_)->toPlainText(), QString("## Session 4:"));
        QVERIFY(reader_->finishEditing());
    }
    void logseqsUntouchedContentsPageIsListedFromTheFirstKeyTypedInIt() {
        // Logseq leaves `pages/contents.md` holding a bare bullet in every graph (asked
        // 2026-12-12). The page list leaves it out while it holds nothing, a link to it
        // still opens it, and the first key typed there lists it.
        QVERIFY(write("contents", "-"));
        QVERIFY(write("B", "- See [[contents]]\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        window_ = std::make_unique<Window>(engine_, themeFromPalette(), Settings{});
        window_->resize(1400, 900);
        window_->setSourcePath(root_.path());
        window_->show();
        reader_ = window_->findChild<Reader *>("primaryReader");
        auto *index = window_->findChild<QListWidget *>("pageIndex");
        QVERIFY(reader_ && index);
        const auto listed = [index] {
            QStringList titles;
            for (int row = 0; row < index->count(); ++row)
                titles << index->item(row)->text();
            return titles;
        };
        QCOMPARE(listed(), QStringList({"A", "B"}));
        // The count under the sidebar is of the listed pages, so it agrees with the list.
        QVERIFY2(window_->findChild<QLabel *>("windowStatus")->text().startsWith("2 pages · "),
                 qPrintable(window_->findChild<QLabel *>("windowStatus")->text()));
        QCOMPARE(engine_.resolvePage("contents"), QString("pages/contents.md"));
        window_->go({Location::PageView, "pages/contents.md", {}});
        emit reader_->outline()->editRequested(engine_.blocks("pages/contents.md")[0].id, -1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(50);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QTest::keyClicks(edit, "x");
        QTRY_COMPARE(listed(), QStringList({"A", "B", "contents"}));
        QVERIFY(reader_->finishEditing());
    }
    void longEditorTextGrowsTheEditorInsteadOfScrolling() {
        // Seen 2026-10-20 on a real page: links render short but edit long, so a block
        // that reads as one line edits as two. The editor must take the laid-out
        // height: no horizontal scrollbar, no second line hidden under it.
        QByteArray page = "-";
        for (int i = 0; i < 28; ++i)
            page += " [[ab]]";
        page += "\n- Next\n";
        QVERIFY(write("A", page));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        emit reader_->outline()->editRequested(engine_.blocks("pages/A.md")[0].id, -1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(50);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QVERIFY(edit->document()->lineCount() >= 2);
        // Whether a wrapped line's trailing space overflows the viewport depends
        // on the exact width (it did at 812 px on the owner's page: 816.1 px of
        // document), so sweep widths. Qt would then show a horizontal scrollbar
        // that steals the second line; the editor must show every line at every
        // width and never that bar.
        int overflowing = 0;
        for (int width = 1400; width >= 900; width -= 20) {
            window_->resize(width, 900);
            QTest::qWait(30);
            edit = liveText(reader_);
            QVERIFY(edit);
            const auto *layout = edit->document()->documentLayout();
            if (layout->documentSize().width() > edit->viewport()->width())
                ++overflowing;
            QVERIFY2(!edit->horizontalScrollBar()->isVisible(),
                     qPrintable(QString("horizontal scrollbar at %1 px").arg(width)));
            QVERIFY2(edit->viewport()->height() >=
                         edit->document()->lineCount() * edit->fontMetrics().lineSpacing(),
                     qPrintable(QString("lines hidden at %1 px").arg(width)));
        }
        // Whether any width reproduces the overflow is a font lottery (none does on
        // the host's fonts, 2026-11-06); the guards above hold at every width either
        // way, so report the coverage instead of failing on it.
        if (overflowing == 0)
            qWarning("longEditorText: no width in 900..1400 reproduced the trailing-space overflow with this font");
        QVERIFY(reader_->finishEditing());
    }
    void enterSplitsShiftEnterAddsNewlineAndBothUndoAsActions() {
        openEdit(reader_);
        auto *edit = text(reader_);
        auto caret = edit->textCursor();
        caret.setPosition(6);
        edit->setTextCursor(caret);
        QTest::keyClick(edit, Qt::Key_Return);
        // Asked 2026-11-15: "the split-off part should be the new parent". The head goes
        // above as a new block; "south" keeps the child and the id.
        const QByteArray split =
            "- north\n- south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n";
        QTRY_COMPARE(read(), split);
        QCOMPARE(edit->toPlainText(), QString("south"));
        caret = edit->textCursor();
        caret.setPosition(3);
        edit->setTextCursor(caret);
        QTest::keyClick(edit, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(edit->toPlainText(), QString("sou\nth"));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(edit->toPlainText(), QString("south"));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original_);
        QCOMPARE(edit->toPlainText(), QString("north south"));  // the id line is hidden (engine 0.7.30)
        QCOMPARE(edit->textCursor().position(), 6);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(read(), split);
        QCOMPARE(edit->toPlainText(), QString("south"));
    }
    void undoRetainsForeignAndExternalTextAndGroupsTyping() {
        openEdit(reader_);
        auto *edit = text(reader_);
        QTest::keyClicks(edit, "red");
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith("- rednorth south\n"));
        auto external = read();
        external.replace("rednorth", "rGOLDEDednorth");
        QVERIFY(write("A", external));
        QTRY_VERIFY2(edit->toPlainText().startsWith("rGOLDEDednorth"),
                     qPrintable("editor=" + edit->toPlainText() + " file=" + QString::fromUtf8(read()) +
                                " status=" + reader_->findChild<QLabel *>("editStatus")->text()));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith("- GOLDEDnorth south\n"));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(read(), external);
    }
    void undoSurvivesSwitchingBlocksAndLeavingTheEditor() {
        openEdit(reader_);
        auto *edit = text(reader_);
        QTest::keyClicks(edit, "OUR ");
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        const auto blocks = engine_.blocks("pages/A.md");
        QVERIFY(blocks.size() > 1);
        emit reader_->outline()->editRequested(blocks[1].id, -1);
        edit = text(reader_);
        // Deferred-deleted widgets can remain findable until event processing.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        edit = text(reader_);
        QCOMPARE(edit->toPlainText(), QString("Child"));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original_);
        QCOMPARE(edit->toPlainText(), QString("north south"));  // the id line is hidden (engine 0.7.30)
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        QTest::keyClick(reader_->outline(), Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(read().startsWith("- OUR north south\n"));
    }
    void saveStatusUsesTheRightMarginWithoutButtonsInWideAndSplitPanes() {
        openEdit(reader_);
        QVERIFY(!reader_->findChild<QPushButton *>("editAddBlock"));
        QVERIFY(!reader_->findChild<QPushButton *>("editDone"));
        auto *status = reader_->findChild<QLabel *>("editStatus");
        QVERIFY(status);
        QTRY_COMPARE(status->text(), QStringLiteral("✓"));
        QCOMPARE(status->toolTip(), QString("Saved"));
        QTest::keyClicks(text(reader_), "x");
        QCOMPARE(status->text(), QStringLiteral("⏳"));
        QCOMPARE(status->toolTip(), QString("Saving…"));
        QTRY_COMPARE(status->text(), QStringLiteral("✓"));
        auto check = [&](Reader *reader) {
            auto *block = reader->findChild<BlockEditor *>("blockEditor");
            auto *margin = reader->findChild<QWidget *>("editMargin");
            QVERIFY(block && margin);
            QVERIFY(margin->isVisible());
            QCOMPARE(margin->y(), block->y());
            QVERIFY(margin->x() > block->geometry().right());
            QCOMPARE(margin->x(), reader->outline()->viewport()->width() - 24);
            QCOMPARE(margin->width(), 20);
            QVERIFY(margin->geometry().right() < reader->outline()->viewport()->width());
            QVERIFY(block->height() >= block->fontMetrics().lineSpacing());
        };
        check(reader_);
        window_->resize(780, 900);
        // A tiling WM may keep the window wider; make the document column use
        // the viewport so this checks the gutter rather than unused page space.
        reader_->outline()->setColumnWidth(1600);
        QTest::qWait(30);
        auto *block = reader_->findChild<BlockEditor *>("blockEditor");
        const int unused = reader_->outline()->viewport()->width() - block->geometry().right();
        QVERIFY2(unused <= 36, qPrintable(QString("editor left %1 px unused").arg(unused)));
        check(reader_);
        auto *tabs = window_->findChild<TabBar *>();
        QTest::mouseClick(tabs, Qt::RightButton, Qt::NoModifier, tabs->tabRect(0).center());
        auto *right = window_->findChild<Reader *>("secondaryReader");
        QVERIFY(right && right->isVisible());
        openEdit(right);
        QCoreApplication::processEvents();
        check(right);
    }
    void imeConfirmationDoesNotSplitAndCommittedTextUndoesTogether() {
        openEdit(reader_);
        auto *edit = text(reader_);
        QInputMethodEvent preedit("に", {});
        QApplication::sendEvent(edit, &preedit);
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(edit->toPlainText(), QString::fromUtf8(original_.mid(2).split('\n').first()));  // the id line is hidden
        QCOMPARE(read(), original_);
        QInputMethodEvent commit;
        commit.setCommitString("猫🙂");
        QApplication::sendEvent(edit, &commit);
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original_);
        QVERIFY(!edit->toPlainText().contains("猫"));
    }
    void nativeComposeSequencesIncludingEnterAndTabAreTextInput() {
        if (QApplication::platformName() != "xcb")
            QSKIP("Requires isolated native X11 display and XCOMPOSEFILE");
        QVERIFY(qEnvironmentVariableIsSet("LEYLINE_COMPOSE_TEST"));
        openEdit(reader_);
        auto *edit = text(reader_);
        edit->setFocus();
        window_->raise();
        window_->activateWindow();
        QTRY_VERIFY(edit->hasFocus());
        QCOMPARE(QProcess::execute("xdotool", {"key", "Multi_key", "apostrophe", "e"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("é")));
        QCOMPARE(QProcess::execute("xdotool", {"key", "Multi_key", "Return", "a"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("éÅ")));
        QCOMPARE(QProcess::execute("xdotool", {"key", "Multi_key", "Tab", "a"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("éÅΩ")));
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith(QString::fromUtf8("- éÅΩnorth south\n").toUtf8()));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith(QString::fromUtf8("- éÅnorth south\n").toUtf8()));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith(QString::fromUtf8("- énorth south\n").toUtf8()));
        QTest::keyClick(edit, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(read(), original_);
    }
    void nativeLayoutChangesDeadKeysAndNonLatinInputWorkWhileOpen() {
        if (QApplication::platformName() != "xcb")
            QSKIP("Requires isolated native X11 display");
        QVERIFY(qEnvironmentVariableIsSet("LEYLINE_COMPOSE_TEST"));
        struct RestoreKeymap {
            ~RestoreKeymap() {
                QProcess::execute("setxkbmap",
                                  {"-layout", "us", "-option", "", "-option", "compose:ralt"});
            }
        } restore;
        openEdit(reader_);
        auto *edit = text(reader_);
        QCOMPARE(QProcess::execute("setxkbmap", {"-layout", "us", "-variant", "intl"}), 0);
        QTest::qWait(50);
        QCOMPARE(QProcess::execute("xdotool", {"key", "dead_acute", "e"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("é")));
        QCOMPARE(QProcess::execute("setxkbmap", {"-layout", "ru", "-variant", ""}), 0);
        QTest::qWait(50);
        QCOMPARE(QProcess::execute("xdotool", {"key", "Cyrillic_ya"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("éя")));
        QCOMPARE(QProcess::execute("setxkbmap", {"-layout", "us", "-variant", "norman"}), 0);
        QTest::qWait(50);
        QCOMPARE(QProcess::execute("xdotool", {"key", "e"}), 0);
        QTRY_VERIFY(edit->toPlainText().startsWith(QString::fromUtf8("éяe")));
        QTest::keyClick(edit, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(read().startsWith(QString::fromUtf8("- éяenorth south\n").toUtf8()));
    }
    // The first viewport y on which the pointer shows an I-beam, plus `below`.
    int editableY(QWidget *viewport, int below = 10) {
        for (int y = 40; y < 400; ++y) {
            const QPoint point(viewport->width() / 2, y);
            QMouseEvent move(QEvent::MouseMove, point, viewport->mapToGlobal(point), Qt::NoButton,
                             Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &move);
            if (viewport->cursor().shape() == Qt::IBeamCursor)
                return y + below;
        }
        return -1;
    }
    void clickOnRenderedTextOpensTheCaretAtTheSourceCharacter() {
        // Rendered "abc Page def" over source "abc [[Page]] def" (asked 2026-10-21:
        // the click must land on the character under the pointer, not at the
        // same x in the longer source).
        const QByteArray original = "- abc [[Page]] def\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const int y = editableY(viewport);
        QVERIFY(y > 0);
        // The link's left edge on screen, found by the anchor under the pointer.
        int row = -1, left = -1;
        for (int x = 0; x < viewport->width() && left < 0; ++x) {
            bool bullet;
            if (outline->anchorAt(QPoint(x, y), &row, &bullet) == "page:Page")
                left = x;
        }
        QVERIFY(left > 0 && row >= 0);
        const QTextDocument *doc = outline->row(row).doc.get();
        QVERIFY(doc);
        // Screen x of each rendered position, from Qt's layout of "abc Page def",
        // taken now: the document is rebuilt once an editor closes.
        const auto line = doc->firstBlock().layout()->lineAt(0);
        int screenX[13];
        for (int p = 0; p <= 12; ++p)
            screenX[p] = left + qRound(line.cursorToX(p) - line.cursorToX(4));
        auto caretAfterClick = [&](int x) {
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(x, y));
            auto *edit = liveText(reader_);
            if (!edit)
                return -2;
            QTest::qWait(30);
            const int caret = edit->textCursor().position();
            QTest::keyClick(edit, Qt::Key_Escape);
            for (int i = 0; i < 50 && reader_->editing(); ++i)
                QTest::qWait(10);
            return reader_->editing() ? -3 : caret;
        };
        // The anchor sweep finds the glyph box, about a pixel right of the layout's
        // x, so every click sits well inside a glyph or just left of its boundary.
        QCOMPARE(caretAfterClick(screenX[1] + 2), 1);   // two pixels into b
        QCOMPARE(caretAfterClick(screenX[4] - 1), 4);   // before [[, at the link's edge
        QCOMPARE(caretAfterClick(screenX[5] - 1), 7);   // between P and a, inside the brackets
        QCOMPARE(caretAfterClick(screenX[8] - 1), 12);  // after ]], at the link's right edge
        QCOMPARE(caretAfterClick(screenX[12] + 80), 16);  // past the text, inside the column: the end
        QCOMPARE(caretAfterClick(viewport->width() - 20), -2);  // out in the page margin: no editor (0.8.4)
        QCOMPARE(read(), original);
    }
    void renderedPositionsMapBackThroughHiddenMarkup() {
        // The reported block: rendered "#Hyustus Staget ... \"You're ... overboard.\""
        // hides `#[[`, `]]` and `==`. Expected carets are string searches on the
        // source, not on the renderer's output.
        const QByteArray raw =
            "#[[Hyustus Staget]] notably doesn't drink alcohol. The two men with him are "
            "apprehensive about ordering after he asks for a non-alcoholic drink, and he "
            "catches onto this. ==\"You're not on-duty, lads. Just don't go overboard.\"==";
        QVERIFY(write("A", "- " + raw + "\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        auto *outline = reader_->outline();
        int row = -1;
        for (int i = 0; i < outline->rowCount() && row < 0; ++i)
            if (outline->row(i).kind == RowKind::Block)
                row = i;
        QVERIFY(row >= 0 && outline->row(row).doc);
        const QString rendered = outline->row(row).doc->toPlainText();
        const QString source = QString::fromUtf8(raw);
        QVERIFY(rendered.startsWith("#Hyustus Staget notably"));
        QCOMPARE(outline->sourceCaret(row, 0), 0);
        QCOMPARE(outline->sourceCaret(row, 1), 3);  // after #[[
        QCOMPARE(outline->sourceCaret(row, rendered.indexOf("Staget")), source.indexOf("Staget"));
        QCOMPARE(outline->sourceCaret(row, rendered.indexOf(" notably")), source.indexOf("]]") + 2);
        QCOMPARE(outline->sourceCaret(row, rendered.lastIndexOf('.')), source.lastIndexOf('.'));
        QCOMPARE(outline->sourceCaret(row, rendered.indexOf('"')), source.indexOf("=="));  // before ==
        QCOMPARE(outline->sourceCaret(row, rendered.size()), source.size());
        QCOMPARE(outline->sourceCaret(row, rendered.size() + 5), source.size());
    }
    void clickOnTheSecondLineOfAWrappedBlockMapsThroughHiddenMarkup() {
        // The reported click: between "d" and "." of "overboard." on the wrapped
        // second line, with a real press at the layout's pixel for that seam.
        const QByteArray raw =
            "#[[Hyustus Staget]] notably doesn't drink alcohol. The two men with him are "
            "apprehensive about ordering after he asks for a non-alcoholic drink, and he "
            "catches onto this. ==\"You're not on-duty, lads. Just don't go overboard.\"==";
        QVERIFY(write("A", "- " + raw + "\n"));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const int top = editableY(viewport, 0);  // the row's top edge
        QVERIFY(top > 0);
        int row = -1, left = -1;
        for (int x = 0; x < viewport->width() && left < 0; ++x) {
            bool bullet;
            if (outline->anchorAt(QPoint(x, top + 10), &row, &bullet) == "page:Hyustus Staget")
                left = x;
        }
        QVERIFY(left > 0 && row >= 0 && outline->row(row).doc);
        const QTextDocument *doc = outline->row(row).doc.get();
        const QString rendered = doc->toPlainText(), source = QString::fromUtf8(raw);
        const int dot = rendered.lastIndexOf('.');
        const auto line = doc->firstBlock().layout()->lineForTextPosition(dot);
        QVERIFY2(line.lineNumber() >= 1, "the block did not wrap");
        const int x = left + qRound(line.cursorToX(dot));
        const int y = top + 3 /* block row padding */ + qRound(line.y() + line.height() / 2);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(x - 1, y));
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(30);
        QCOMPARE(edit->textCursor().position(), source.lastIndexOf('.'));
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        // Three pixels into the "d" from its right: still nearer that seam.
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, QPoint(x - 3, y));
        edit = liveText(reader_);
        QVERIFY(edit);
        QTest::qWait(30);
        QCOMPARE(edit->textCursor().position(), source.lastIndexOf('.'));
    }
    void leftAtTheStartAndRightAtTheEndContinueInTheNeighborBlock() {
        const QByteArray original = "- Alpha one\n- Beta two\n- Gamma\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        QTest::qWait(60);
        const auto blocks = engine_.blocks("pages/A.md");
        emit reader_->outline()->editRequested(blocks[1].id, 0);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("Beta two"));
        QTest::keyClick(edit, Qt::Key_Left);
        QTRY_VERIFY((edit = liveText(reader_)) && edit->toPlainText() == "Alpha one");
        QCOMPARE(edit->textCursor().position(), 9);  // the end of "Alpha one"
        QTest::keyClick(edit, Qt::Key_Left);
        QCOMPARE(edit->textCursor().position(), 8);  // inside the block: an ordinary move
        setCaret(edit, 0);
        QTest::keyClick(edit, Qt::Key_Left);  // no block above: stays
        QTest::qWait(30);
        QVERIFY((edit = liveText(reader_)) && edit->toPlainText() == "Alpha one");
        QCOMPARE(edit->textCursor().position(), 0);
        setCaret(edit, 9);
        QTest::keyClick(edit, Qt::Key_Right);
        QTRY_VERIFY((edit = liveText(reader_)) && edit->toPlainText() == "Beta two");
        QCOMPARE(edit->textCursor().position(), 0);
        QTest::keyClick(edit, Qt::Key_Right);
        QCOMPARE(edit->textCursor().position(), 1);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClick(edit, Qt::Key_Right);
        QTRY_VERIFY((edit = liveText(reader_)) && edit->toPlainText() == "Gamma");
        QCOMPARE(edit->textCursor().position(), 0);
        QTest::keyClick(edit, Qt::Key_End);
        QTest::keyClick(edit, Qt::Key_Right);  // no block below: stays
        QTest::qWait(30);
        QVERIFY((edit = liveText(reader_)) && edit->toPlainText() == "Gamma");
        QCOMPARE(edit->textCursor().position(), 5);
        QCOMPARE(read(), original);
    }
    void clickingOutsideTheBlocksClosesTheEditorLikeEscape() {
        openEdit(reader_);
        auto *edit = text(reader_);
        QVERIFY(edit);
        QTest::keyClicks(edit, "x");
        auto *viewport = reader_->outline()->viewport();
        // Below the short page's last row: nothing editable under the pointer.
        const QPoint below(viewport->width() / 2, viewport->height() - 5);
        QTest::mouseMove(viewport, below);
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, below);
        QTRY_VERIFY(!reader_->editing());
        QTRY_VERIFY(read().startsWith("- xnorth south\n"));
        // The page title row is not a block either.
        openEdit(reader_);
        QVERIFY(reader_->editing());
        const QPoint title(viewport->width() / 2, 12);
        QTest::mouseMove(viewport, title);
        QVERIFY(viewport->cursor().shape() != Qt::IBeamCursor);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, title);
        QTRY_VERIFY(!reader_->editing());
    }
    void clickPlacesCaretNearTheClickedText() {
        openEdit(reader_, false);
        auto *editor = text(reader_);
        QVERIFY(editor);
        QCOMPARE(editor->textCursor().position(), 11);
    }
    void repeatedBlockClicksSwitchEditorsWithoutChangingSource() {
        connect(reader_->outline(), &OutlineView::editRequested, this,
                [](const QString &id, int) {
                    // Every synchronous receiver must see the requested ID alive,
                    // including receivers called after opening the new editor.
                    QVERIFY(!id.isEmpty());
                });
        openEdit(reader_);
        auto *viewport = reader_->outline()->viewport();
        for (int turn = 0; turn < 40; ++turn) {
            QPoint target(-1, -1);
            QRect current;
            for (auto *editor : reader_->findChildren<BlockEditor *>())
                if (editor->isVisible())
                    current = editor->geometry().adjusted(-4, -4, 4, 4);
            for (int y = 60; y < std::min(500, viewport->height()); y += 2) {
                const QPoint point(viewport->width() / 2, y);
                if (viewport->childAt(point) || current.contains(point))
                    continue;
                QTest::mouseMove(viewport, point);
                if (viewport->cursor().shape() == Qt::IBeamCursor) {
                    target = point;
                    break;
                }
            }
            QVERIFY2(target.x() >= 0, "No other visible block available to click");
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, target);
            QCoreApplication::processEvents();
            QPlainTextEdit *active = nullptr;
            for (auto *candidate : reader_->findChildren<QPlainTextEdit *>("blockText"))
                if (candidate->isVisible())
                    active = candidate;
            QVERIFY2(active, "Clicking another block closed the active editor");
            QCOMPARE(active->toPlainText().section('\n', 0, 0),
                     turn % 2 == 0 ? QString("Child") : QString("north south"));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        QVERIFY(reader_->finishEditing());
        QCOMPARE(read(), original_);
    }
    void oneBlockClickKeepsItsSignalTargetAliveDuringRedraw() {
        QVERIFY(write("A", "- Solo\n"));
        QVERIFY(QFile::remove(root_.filePath("pages/B.md")));
        QString error;
        QVERIFY2(engine_.open(root_.path(), &error), qPrintable(error));
        reader_->refresh();
        connect(reader_->outline(), &OutlineView::editRequested, this,
                [](const QString &id, int) { QVERIFY(!id.isEmpty()); });
        openEdit(reader_);
        QVERIFY(reader_->editing());
        QCOMPARE(text(reader_)->toPlainText(), QString("Solo"));
        QVERIFY(reader_->finishEditing());
        QCOMPARE(read(), QByteArray("- Solo\n"));
    }
    void foldingKeepsItsSignalTargetAliveDuringRedraw() {
        auto *outline = reader_->outline();
        auto *viewport = outline->viewport();
        const int before = outline->rowCount();
        QString observed;
        connect(outline, &OutlineView::foldToggled, this, [&](const QString &id) {
            QVERIFY(!id.isEmpty());
            observed = id;
        });
        int row = -1;
        for (int y = 60; y < 180; y += 2) {
            QTest::mouseMove(viewport, QPoint(viewport->width() / 2, y));
            if (viewport->cursor().shape() == Qt::IBeamCursor) {
                row = y;
                break;
            }
        }
        QVERIFY(row >= 0);
        QPoint bullet(-1, -1);
        for (int x = 0; x < viewport->width() / 2; ++x) {
            QTest::mouseMove(viewport, QPoint(x, row));
            if (viewport->cursor().shape() == Qt::PointingHandCursor) {
                bullet = QPoint(x, row);
                break;
            }
        }
        QVERIFY(bullet.x() >= 0);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, bullet);
        QCOMPARE(observed, QString("6987e31a-b962-425a-ad5d-35200975c732"));
        QCOMPARE(outline->rowCount(), before - 1);
        QByteArray expected = original_;
        expected.replace("\t- Child", "  collapsed:: true\n\t- Child");
        QCOMPARE(read(), expected);
        // Opening it again removes the line, as Logseq does; never `collapsed:: false`.
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, bullet);
        QTRY_COMPARE(outline->rowCount(), before);
        QCOMPARE(read(), original_);
    }
    void init() {
        QVERIFY(root_.isValid());
        QDir(root_.path()).removeRecursively();
        QVERIFY(QDir().mkpath(root_.filePath("pages")));
        QVERIFY(write("A", original_));
        QVERIFY(write("B", "- Other page\n"));
        QString error;
        QVERIFY2(engine_.open(root_.path(), &error), qPrintable(error));
        window_ = std::make_unique<Window>(engine_, themeFromPalette(), Settings{});
        window_->resize(1400, 900);
        window_->setSourcePath(root_.path());
        window_->go({Location::PageView, "pages/A.md", {}});
        window_->show();
        reader_ = window_->findChild<Reader *>("primaryReader");
        QVERIFY(reader_);
        QTest::qWait(20);
    }
    void cleanup() {
        const auto db = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                            .filePath("leyline/files.sqlite");
        if (QFile::exists(db))
            controlSql("DROP TRIGGER IF EXISTS reject_gui_edit");
        window_.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    void plainBlockEditingSavesExactSourceAndBackspaceDoesNotNavigate() {
        openEdit(reader_);
        auto *editor = text(reader_);
        QVERIFY(editor);
        QCOMPARE(editor->toPlainText(), QString("north south"));  // the id line is hidden (engine 0.7.30)
        QTest::keyClicks(editor, "LEFT ");
        QTest::keyClick(editor, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE(read(),
                     QByteArray("- LEFT north south\n  id:: "
                                "6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n"));
        const int history = reader_->state()->cursor;
        QTest::keyClick(editor, Qt::Key_Backspace);
        QCOMPARE(reader_->state()->cursor, history);
        QTest::keyClick(editor, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        QCOMPARE(read(), QByteArray("- LEFTnorth south\n  id:: "
                                    "6987e31a-b962-425a-ad5d-35200975c732\n\t- Child\n- Next\n"));
    }
    void twoWindowsKeepTypingAndSelectionAcrossRemoteChanges() {
        if (QApplication::platformName() == "offscreen")
            QSKIP("The second window's editable row is never found offscreen; qt/tests/native.sh runs it");
        Engine second;
        QString error;
        QVERIFY2(second.open(root_.path(), &error), qPrintable(error));
        Window other(second, themeFromPalette(), Settings{});
        other.resize(1400, 900);
        other.go({Location::PageView, "pages/A.md", {}});
        other.show();
        auto *right = other.findChild<Reader *>("primaryReader");
        openEdit(reader_);
        openEdit(right);
        auto *a = text(reader_);
        auto *b = text(right);
        QVERIFY(a && b);
        QTest::keyClicks(a, "LEFT ");
        QTextCursor caret = b->textCursor();
        caret.setPosition(11);
        b->setTextCursor(caret);
        QTest::keyClicks(b, " RIGHT");
        QTest::keyClick(a, Qt::Key_S, Qt::ControlModifier);
        QTest::keyClick(b, Qt::Key_S, Qt::ControlModifier);
        // The id:: line stays hidden across the merge (0.7.88); it is still in the file.
        const QString expected = "LEFT north south RIGHT";
        QTRY_COMPARE(a->toPlainText(), expected);
        QTRY_COMPARE(b->toPlainText(), expected);
        QCOMPARE(a->textCursor().position(), 5);
        QCOMPARE(b->textCursor().position(), 22);
        caret = a->textCursor();
        caret.setPosition(5);
        caret.setPosition(10, QTextCursor::KeepAnchor);
        a->setTextCursor(caret);
        caret = b->textCursor();
        caret.setPosition(0);
        b->setTextCursor(caret);
        QTest::keyClicks(b, "PRE ");
        QTest::keyClick(b, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(a->toPlainText().startsWith("PRE LEFT north south RIGHT"));
        QCOMPARE(a->textCursor().selectedText(), QString("north"));
        QVERIFY(write("A", read().replace("south", "SOUTH")));
        QTRY_VERIFY(a->toPlainText().contains("NORTH") == false &&
                    a->toPlainText().contains("SOUTH"));
        QTRY_COMPARE(a->toPlainText(), b->toPlainText());
        QVERIFY(other.close());
    }
    void inputMethodCompositionDefersRemotePatchesUntilCommit() {
        if (QApplication::platformName() == "offscreen")
            QSKIP("The second window's editable row is never found offscreen; qt/tests/native.sh runs it");
        Engine second;
        QString error;
        QVERIFY(second.open(root_.path(), &error));
        Window other(second, themeFromPalette(), Settings{});
        other.resize(1400, 900);
        other.go({Location::PageView, "pages/A.md", {}});
        other.show();
        auto *right = other.findChild<Reader *>("primaryReader");
        openEdit(reader_);
        openEdit(right);
        auto *a = text(reader_);
        auto *b = text(right);
        QVERIFY(a && b);
        QInputMethodEvent preedit("に", {});
        QApplication::sendEvent(a, &preedit);
        QTest::keyClicks(b, "REMOTE ");
        QTest::keyClick(b, Qt::Key_S, Qt::ControlModifier);
        QTest::qWait(800);
        QVERIFY(a->toPlainText().startsWith("north south"));
        QInputMethodEvent commit;
        commit.setCommitString("猫🙂");
        QApplication::sendEvent(a, &commit);
        QTest::keyClick(a, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(a->toPlainText().contains("猫🙂") && a->toPlainText().contains("REMOTE "));
        QTRY_COMPARE(a->toPlainText(), b->toPlainText());
        QVERIFY(read().contains(QString("猫🙂").toUtf8()));
        QVERIFY(other.close());
    }
    void failedPersistenceBlocksNavigationAndCloseUntilRetry() {
        openEdit(reader_);
        auto *editor = text(reader_);
        QVERIFY(editor);
        controlSql("CREATE TRIGGER reject_gui_edit BEFORE UPDATE ON file_pages BEGIN SELECT "
                   "RAISE(ABORT,'injected write failure'); END;");
        QTest::keyClicks(editor, "KEPT ");
        const auto kept = editor->toPlainText();
        QTest::keyClick(editor, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor->toPlainText(), kept);
        reader_->go({Location::PageView, "pages/B.md", {}});
        QCOMPARE(reader_->location().key, QString("pages/A.md"));
        QVERIFY(reader_->editing());
        QVERIFY(!window_->close());
        QCOMPARE(read(), original_);
        QTest::keyClick(editor, Qt::Key_Q, Qt::ControlModifier);
        QVERIFY(window_->isVisible());
        QVERIFY(reader_->editing());
        QCOMPARE(read(), original_);
        controlSql("DROP TRIGGER reject_gui_edit");
        reader_->go({Location::PageView, "pages/B.md", {}});
        QCOMPARE(reader_->location().key, QString("pages/B.md"));
        QVERIFY(read().startsWith("- KEPT north south\n"));
    }
    void addBlockKeepsExistingMetadataAndChildren() {
        openEdit(reader_);
        auto *editor = text(reader_);
        QVERIFY(editor);
        QTest::keyClick(editor, Qt::Key_Return, Qt::ControlModifier);
        QTest::keyClicks(editor, "New sibling");
        QTest::keyClick(editor, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        QCOMPARE(read(),
                 QByteArray("- north south\n  id:: 6987e31a-b962-425a-ad5d-35200975c732\n\t- "
                            "Child\n- New sibling\n- Next\n"));
    }
    void enterAtEndOfParentStartsItsFirstChild() {
        const QByteArray original =
            "- Top\n- ## For #[[The Wise]]:\n\t- Sister\n\t\t- Grandchild\n\t- Adherent\n- After\n";
        QVERIFY(write("A", original));
        QString error;
        QVERIFY(engine_.open(root_.path(), &error));
        reader_->refresh();
        const auto blocks = engine_.blocks("pages/A.md");
        emit reader_->outline()->editRequested(blocks[1].id, -1);
        auto *edit = liveText(reader_);
        QVERIFY(edit);
        QCOMPARE(edit->toPlainText(), QString("## For #[[The Wise]]:"));
        setCaret(edit, edit->toPlainText().size());
        QTest::keyClick(edit, Qt::Key_Return);
        QTest::keyClicks(edit, "New note");
        QTRY_COMPARE(read(),
                     QByteArray("- Top\n- ## For #[[The Wise]]:\n\t- New note\n\t- Sister\n"
                                "\t\t- Grandchild\n\t- Adherent\n- After\n"));
        const auto after = engine_.blocks("pages/A.md");
        QCOMPARE(after[2].parent, after[1].id);
        QCOMPARE(edit->toPlainText(), QString("New note"));
    }
    void unavailableSourceKeepsTheReadProjectionAndReportsTheDurableDraft() {
        openEdit(reader_);
        auto *editor = text(reader_);
        QVERIFY(editor);
        QVERIFY(QFile::remove(source()));
        QTest::keyClicks(editor, "DRAFT ");
        QTest::keyClick(editor, Qt::Key_Escape);
        QTRY_VERIFY(!reader_->editing());
        QVERIFY(!QFile::exists(source()));
        QVERIFY(engine_.blocks("pages/A.md").first().text.startsWith("north south"));
        bool reported = false;
        for (auto *label : window_->findChildren<QLabel *>())
            if (label->text().contains("Draft saved; source unavailable"))
                reported = true;
        QVERIFY(reported);
    }
    void sharedTabPanesFlushBothEditorsBeforeHistoryChanges() {
        auto *tabs = window_->findChild<TabBar *>();
        QVERIFY(tabs);
        QTest::mouseClick(tabs, Qt::RightButton, Qt::NoModifier, tabs->tabRect(0).center());
        auto *right = window_->findChild<Reader *>("secondaryReader");
        QVERIFY(right->isVisible());
        QCOMPARE(right->state(), reader_->state());
        openEdit(reader_);
        openEdit(right);
        auto *a = text(reader_);
        auto *b = text(right);
        QVERIFY(a && b);
        QTest::keyClicks(a, "LEFT ");
        QTextCursor caret = b->textCursor();
        caret.setPosition(11);
        b->setTextCursor(caret);
        QTest::keyClicks(b, " RIGHT");
        right->go({Location::PageView, "pages/B.md", {}});
        QVERIFY(!reader_->editing());
        QVERIFY(!right->editing());
        QCOMPARE(reader_->location().key, QString("pages/B.md"));
        QCOMPARE(right->location().key, QString("pages/B.md"));
        QVERIFY(read().startsWith("- LEFT north south RIGHT\n"));
    }
    void switchingTabsFlushesTheUnsavedBlock() {
        emit reader_->newTabRequested({Location::PageView, "pages/B.md", {}});
        auto *tabs = window_->findChild<TabBar *>();
        QCOMPARE(tabs->count(), 2);
        openEdit(reader_);
        auto *editor = text(reader_);
        QVERIFY(editor);
        QTest::keyClicks(editor, "TAB ");
        QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, tabs->tabRect(1).center());
        QCOMPARE(reader_->location().key, QString("pages/B.md"));
        QVERIFY(!reader_->editing());
        QVERIFY(read().startsWith("- TAB north south\n"));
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
    Editing test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "editing.moc"
