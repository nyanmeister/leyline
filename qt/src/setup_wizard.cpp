#include "setup_wizard.h"
#include "graph_setup.h"
#include <QDir>
#include <QFileDialog>
#include <QFontMetrics>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QRadioButton>
#include <QVBoxLayout>
#include <QWizardPage>

namespace {

// A page: its title, the banner for its step, and word-wrapped paragraphs.
class Page : public QWizardPage {
  public:
    Page(SetupWizard *wizard, const QString &title, int step) : wizard_(wizard) {
        setTitle(title);
        setPixmap(QWizard::WatermarkPixmap, wizard->banner(step));
        layout_ = new QVBoxLayout(this);
        layout_->setSpacing(12);
    }
    QLabel *paragraph(const QString &text, const char *name = nullptr) {
        auto *label = new QLabel(text);
        label->setWordWrap(true);
        if (name) label->setObjectName(name);
        layout_->addWidget(label);
        return label;
    }
    QLabel *trouble(const char *name) {  // why Next did nothing, in the form's warning colour
        QLabel *label = paragraph({}, name);
        label->setStyleSheet("color: #e9a16b");
        return label;
    }
    void closing(const QString &text) {  // the era's last line: what the buttons do
        layout_->addStretch();
        paragraph(text)->setStyleSheet("color: palette(placeholder-text)");
    }

  protected:
    SetupWizard *wizard_;
    QVBoxLayout *layout_;
};

class WelcomePage : public Page {
  public:
    WelcomePage(SetupWizard *wizard, int step) : Page(wizard, "Welcome to the Leyline Setup Wizard", step) {
        paragraph("This wizard will create your first graph: a folder of Markdown pages and journals that "
                  "Leyline opens on every start. Leyline has no demo graph.", "wizardWelcome");
        paragraph("It is strongly recommended that you close Logseq before continuing.");
        create_ = new QRadioButton("Create a new graph (recommended)");
        create_->setObjectName("wizardCreate");
        create_->setChecked(true);
        open_ = new QRadioButton("Open a Logseq folder I already have");
        open_->setObjectName("wizardOpen");
        layout_->addWidget(create_);
        layout_->addWidget(open_);
        message_ = trouble("wizardMessage");
        closing("To continue, click Next.");
        connect(open_, &QRadioButton::toggled, this, [this](bool open) {
            wizard_->setButtonText(QWizard::NextButton, open ? "&Open…" : "&Next >");
        });
    }
    // Opening an existing folder is the whole job: the wizard ends here on success.
    bool validatePage() override {
        if (!open_->isChecked()) return true;
        const QString chosen = wizard_->pickFolder();
        if (chosen.isEmpty()) return false;
        const QString error = wizard_->tryOpen(chosen);
        if (!error.isEmpty()) {
            message_->setText(isRefusedWrite(error) ? explainRefusedWrite(chosen, error) : QString("%1: %2").arg(chosen, error));
            return false;
        }
        wizard_->finishWith(chosen);
        return false;  // the wizard is closed; there is no next page to go to
    }

  private:
    QRadioButton *create_ = nullptr, *open_ = nullptr;
    QLabel *message_ = nullptr;
};

class NamePage : public Page {
  public:
    NamePage(SetupWizard *wizard, int step) : Page(wizard, "Name and folder", step) {
        paragraph("Type a name for your graph and choose the folder that will hold it. The graph is a folder "
                  "of that name with pages, journals and a Logseq config; everything you write is saved there "
                  "as Markdown.");
        layout_->addWidget(wizard->form());
        closing("To continue, click Next.");
        connect(wizard->form(), &NewGraphForm::changed, this, &QWizardPage::completeChanged);
    }
    bool isComplete() const override { return !wizard_->form()->name().trimmed().isEmpty(); }
    void initializePage() override { wizard_->form()->focusName(); }
};

class ReadyPage : public Page {
  public:
    ReadyPage(SetupWizard *wizard, int step) : Page(wizard, "Ready to create the graph", step) {
        paragraph("Setup has enough information to create your graph. Current settings:");
        summary_ = paragraph({}, "wizardSummary");
        summary_->setIndent(24);
        error_ = trouble("wizardError");
        closing("To create the graph, click Next.");
        setCommitPage(true);  // past here the folder exists, so Back is not offered
    }
    void initializePage() override {
        const NewGraphForm *form = wizard_->form();
        const QString name = form->name().trimmed();
        summary_->setText(QString("Name:  %1\nFolder:  %2").arg(name, QDir(form->location()).filePath(name)));
        error_->clear();
    }
    bool validatePage() override {
        QString error;
        const QString path = createGraph(wizard_->form()->location(), wizard_->form()->name(), &error);
        if (path.isEmpty()) {
            error_->setText(isRefusedWrite(error) ? explainRefusedWrite(wizard_->form()->location(), error) : error);
            return false;
        }
        error = wizard_->tryOpen(path);
        if (!error.isEmpty()) {
            error_->setText(isRefusedWrite(error) ? explainRefusedWrite(path, error) : QString("%1: %2").arg(path, error));
            return false;
        }
        wizard_->setPath(path);
        return true;
    }

  private:
    QLabel *summary_ = nullptr, *error_ = nullptr;
};

class FinishPage : public Page {
  public:
    FinishPage(SetupWizard *wizard, int step) : Page(wizard, "Completing the Leyline Setup Wizard", step) {
        done_ = paragraph({}, "wizardFinish");
        closing("To close this wizard and open the graph, click Finish.");
    }
    void initializePage() override {
        done_->setText(QString("Setup has finished creating %1 in %2.")
                           .arg(wizard_->form()->name().trimmed(), QDir::toNativeSeparators(wizard_->path())));
    }

  private:
    QLabel *done_ = nullptr;
};
}  // namespace

SetupWizard::SetupWizard(std::function<QString(const QString &)> tryOpen, bool firstRun, const QFont &font,
                         QWidget *parent)
    : QWizard(parent), tryOpen_(std::move(tryOpen)) {
    setWindowTitle("Leyline Setup");
    if (font != QFont()) setFont(font);
    setWizardStyle(QWizard::ClassicStyle);
    setButtonText(QWizard::CommitButton, "&Next >");  // Ready's Next creates; the word stays Next
    pickFolder_ = [this] {
        return QFileDialog::getExistingDirectory(this, "Open Logseq graph folder", defaultGraphParent(),
                                                 QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
    };
    if (firstRun) steps_ << "Welcome";
    steps_ << "Name and folder" << "Ready" << "Finish";
    form_ = new NewGraphForm;
    int step = 0;
    if (firstRun) addPage(new WelcomePage(this, step++));
    addPage(new NamePage(this, step++));
    addPage(new ReadyPage(this, step++));
    addPage(new FinishPage(this, step++));
    resize(640, 420);
}

void SetupWizard::setName(const QString &name) { form_->setName(name); }
void SetupWizard::setLocation(const QString &location) { form_->setLocation(location); }

void SetupWizard::finishWith(const QString &path) {
    path_ = path;
    // Not QWizard::done, which validates the current page again: this is called from
    // inside that page's validatePage and would recurse (found by the test, 2026-10-27).
    QDialog::done(QDialog::Accepted);
}

// The banner's night sky, its lower third left empty for the step list, with
// the blue that the era's installers faded to deepening toward the foot.
QPixmap SetupWizard::banner(int current) const {
    const qreal dpr = devicePixelRatioF();
    QPixmap out(QSize(bannerWidth, bannerHeight) * dpr);
    out.setDevicePixelRatio(dpr);
    out.fill(QColor("#06061a"));
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    // LEYLINE_SETUP_BANNER names another art file, to try one without a rebuild.
    QPixmap art(qEnvironmentVariable("LEYLINE_SETUP_BANNER", ":/setup/banner.png"));
    if (!art.isNull()) {
        QPixmap scaled = art.scaledToHeight(int(bannerHeight * dpr), Qt::SmoothTransformation);
        scaled.setDevicePixelRatio(dpr);
        p.drawPixmap(0, 0, scaled);
    }
    QLinearGradient blue(0, bannerHeight * 0.45, 0, bannerHeight);
    blue.setColorAt(0, QColor(13, 63, 176, 0));
    blue.setColorAt(1, QColor(13, 63, 176, 150));
    p.fillRect(0, 0, bannerWidth, bannerHeight, blue);
    QFont f = font();
    const int line = QFontMetrics(f).height() + 8;
    int y = bannerHeight - 14 - line * steps_.size();
    for (int i = 0; i < steps_.size(); ++i, y += line) {
        f.setBold(i == current);
        p.setFont(f);
        p.setPen(i == current ? QColor(Qt::white) : QColor("#8fa6d6"));
        p.drawText(QRect(18, y, bannerWidth - 18, line), Qt::AlignLeft | Qt::AlignVCenter,
                   QString("%1   %2").arg(i + 1).arg(steps_[i]));
    }
    return out;
}
