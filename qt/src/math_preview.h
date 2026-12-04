// The formula at the editor's caret, typeset beside it while it is typed. The
// editor shows TeX as source, so without this a formula, or what is wrong with
// it, is only seen once the block is left.
#pragma once
#include "theme.h"
#include <QString>
#include <QWidget>
#include <optional>

class QPlainTextEdit;

// The formula a caret stands in: its TeX, TeX's style, and where its opening
// delimiter is in the text.
struct CaretFormula {
    QString tex;
    bool display = false;
    int start = 0;
};
// A finished formula the caret is inside or just past (the engine's reading of
// the text), or one still being typed after `$$`, `\(` or `\[` on the caret's
// line. A lone `$` is too common in prose to guess at ("it cost $5 and"): its
// formula shows once the closing dollar is typed.
std::optional<CaretFormula> formulaAtCaret(const QString &text, int caret);

class MathPreview : public QWidget {
  public:
    // Floats on `surface`, a widget the editor lies in; takes no input.
    MathPreview(QPlainTextEdit *editor, const Theme &theme, QWidget *surface);
    void setActive(bool active);
    // What it shows, for tests: the TeX drawn (the last that typeset) and the
    // reason the current text does not, if it does not.
    QString drawn() const { return drawn_.tex; }
    QString problem() const { return problem_; }

  protected:
    void paintEvent(QPaintEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    void refresh();
    QPlainTextEdit *editor_;
    Theme theme_;
    bool active_ = true;
    CaretFormula drawn_;  // while a formula is mid-edit and broken, the last form of it that typeset stays up, dimmed
    QString problem_;
    qreal em_ = 0;
};
