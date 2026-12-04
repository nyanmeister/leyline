// `?` on the reading surface (asked 2026-10-21): the keys, over the pane, until
// Esc, `?` again, a click, or focus leaves. Nothing else changes.
#pragma once
#include "theme.h"
#include <QFrame>

struct Settings;
class HelpOverlay : public QFrame {
    Q_OBJECT
  public:
    HelpOverlay(const QFont &font, const Theme &theme, const Settings &settings, QWidget *parent);
    void open();
    void place(const QRect &over);  // centred over `over` (parent coordinates)

  protected:
    bool event(QEvent *event) override;  // keeps Esc and ? from the window's shortcuts
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

  private:
    int wanted_ = 0;  // height the text asks for at the current width
};
