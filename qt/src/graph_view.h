// Local and whole-graph views, with source evidence and independent pane state.
#pragma once
#include "engine.h"
#include "location.h"
#include "theme.h"
#include <QMap>
#include <QPersistentModelIndex>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QGraphicsScene;
class QGraphicsView;
class QGraphicsItem;
class QGraphicsPathItem;
class QLineEdit;
class QSplitter;
class QToolButton;
class QLabel;
class QListWidget;
class QPushButton;
class HistoryControls;

class GraphView : public QWidget {
    Q_OBJECT
public:
    GraphView(Engine &engine, const Theme &theme, const QFont &font, QWidget *parent = nullptr);
    ~GraphView() override;
    void setPage(const QString &page, const GraphState &state);
    GraphState state() const;
    void setHistoryAvailable(bool back, bool forward);
    void focusCanvas();
    void setDocumentFont(const QFont &font);
signals:
    void centerRequested(const QString &page);
    void pageRequested(const QString &page, const QString &block);
    void rightRequested(const QString &page, const QString &block);
    void newTabRequested(const QString &page);
    void backRequested();
    void forwardRequested();
    void viewChanged();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    void rebuild();
    void rebuildOverview();
    void filterIndex();
    void selectOverview(const QString &key);
    void fit();
    void refreshLabels();
    QString selectedPage() const;
    void selectRelation(const QString &key);
    void zoom(qreal factor);
    QString title(const QString &path) const;
    Engine &engine_;
    Theme theme_;
    QFont font_;
    QString page_, selected_;
    quint64 revision_ = 0;
    bool rebuilding_ = false;
    QMap<QString, PageInfo> pages_;
    QMap<QString, QVector<GraphLink>> relations_;
    QCheckBox *journals_;
    QComboBox *center_;
    QLabel *centerLabel_;
    QToolButton *allPages_, *aroundPage_, *indexToggle_;
    QWidget *indexPanel_;
    QLineEdit *filter_;
    QComboBox *sort_;
    QListWidget *index_;
    QSplitter *horizontal_;
    QPushButton *exploreLocal_;
    int indexWidth_ = 240;
    QPersistentModelIndex middleIndex_;
    QVector<GraphEdge> edges_;
    QMap<QString, int> edgeIds_;
    QMap<QString, QGraphicsItem *> nodes_;
    QVector<QGraphicsPathItem *> edgeItems_;
    QMap<QString, int> degrees_;
    QGraphicsScene *scene_;
    QGraphicsView *view_;
    QLabel *evidenceHeading_;
    QListWidget *evidence_;
    QPushButton *openPage_, *openRight_;
    HistoryControls *history_;
};
