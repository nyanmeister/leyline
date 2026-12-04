// The setup wizard: a stepped installer in the Windows 2000 frame (mockup C,
// picked 2026-10-27: "installation wizard, 90s-2000s vibes"), a night-sky banner
// with the step list down the left, Back / Next / Finish across the bottom.
// The first run starts at Welcome, where a Logseq folder that already exists
// can be opened instead; New graph… from the chooser starts at Name and folder.
#pragma once
#include <QFont>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QWizard>
#include <functional>

class NewGraphForm;

class SetupWizard : public QWizard {
    Q_OBJECT
  public:
    // tryOpen(path) returns an error or empty once the engine has the graph open.
    SetupWizard(std::function<QString(const QString &)> tryOpen, bool firstRun, const QFont &font = QFont(),
                QWidget *parent = nullptr);
    QString path() const { return path_; }  // the graph to show, once accepted
    void setName(const QString &name);
    void setLocation(const QString &location);
    // How "Open a Logseq folder I already have" asks for the folder; tests replace the dialog.
    void setFolderPicker(std::function<QString()> pick) { pickFolder_ = std::move(pick); }

    // For the pages.
    QString tryOpen(const QString &path) const { return tryOpen_(path); }
    QString pickFolder() const { return pickFolder_(); }
    void finishWith(const QString &path);  // an existing graph opened from Welcome
    void setPath(const QString &path) { path_ = path; }
    NewGraphForm *form() const { return form_; }
    QPixmap banner(int step) const;  // the left column with this step bold
    static constexpr int bannerWidth = 170, bannerHeight = 336;

  private:
    std::function<QString(const QString &)> tryOpen_;
    std::function<QString()> pickFolder_;
    QStringList steps_;
    NewGraphForm *form_ = nullptr;
    QString path_;
};
