// The whole-graph search palette (lab round 2, option B, picked 2026-10-21):
// Ctrl+K opens it over the page being read. Results arrive as you type: pages
// whose title matches first, then blocks with their page and a snippet, the
// typed words emphasised. Enter opens the selected one; a middle click or
// Ctrl+Enter opens it in a background tab and keeps the palette up; a footer
// bar (mockup A, 2026-10-21) or Shift+Enter opens every hit as the results
// page. Esc closes, a click elsewhere closes; the page under it never left.
#pragma once
#include "engine.h"
#include "location.h"
#include "theme.h"
#include <QFrame>
#include <QTimer>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;

class SearchPalette : public QFrame {
    Q_OBJECT
  public:
    SearchPalette(Engine &engine, const QFont &font, const Theme &theme, QWidget *parent);
    void open(const QString &query = QString());  // show, focus; a query replaces the box text and searches
    void place(const QRect &over);   // centred near the top of `over` (parent coordinates)
  signals:
    void openRequested(const Location &loc);
    void newTabRequested(const Location &loc);  // middle click or Ctrl+Enter: a background tab

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    void refresh();
    void activate(QListWidgetItem *item, bool newTab = false);
    void move(int delta);
    void openAll();  // the footer: every block hit on the results page
    Engine &engine_;
    Theme theme_;
    QLineEdit *box_;
    QListWidget *list_;
    QWidget *footer_;
    QLabel *footerLink_;
    int total_ = 0;  // block hits for the current query, uncapped
    QTimer debounce_;
    QListWidgetItem *middlePressed_ = nullptr;  // the row a middle press landed on
};
