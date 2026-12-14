// The page graph as one painted surface: every page a node, every link a tie, laid
// out by one of several modes. It knows pages only by index and title, so it links
// no engine. A timer runs while something moves and stops when nothing does.
#pragma once
#include "theme.h"
#include <QHash>
#include <QPixmap>
#include <QPointF>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <vector>

struct GraphPage {
    QString key, title;
    bool operator==(const GraphPage &other) const { return key == other.key && title == other.title; }
};
// Two pages that link, in either direction; weight counts the blocks that say so.
struct GraphTie {
    int a, b, weight;
    bool operator==(const GraphTie &other) const { return a == other.a && b == other.b && weight == other.weight; }
};

class GraphCanvas : public QWidget {
    Q_OBJECT
public:
    enum class Mode {
        Constellation,  // a live simulation: drag a page and its links pull the rest
        Atlas,          // communities as islands, the links between two islands as one line
        Orbit,          // one page in the middle, its links ringed around it by distance
    };
    explicit GraphCanvas(const Theme &theme, QWidget *parent = nullptr);
    void setGraph(const QVector<GraphPage> &pages, const QVector<GraphTie> &ties);
    void setMode(Mode mode);
    Mode mode() const { return mode_; }
    void fit();
    void zoomBy(double factor);
    // Selects the first page whose title starts with, else contains, the text, and
    // brings it into view. False when none does.
    bool find(const QString &text);
    // The selection is one page or one tie, never both. These set it without a signal.
    void selectPage(int page);
    void selectTie(int tie);
    int selectedPage() const { return selected_; }
    int selectedTie() const { return selectedTie_; }
    void clearSelection();
    // The world point at the widget's centre, and the scale: where a zoom or a fit
    // still under way will end, so a view saved mid-move is the one it was heading for.
    QPointF viewCentre() const;
    double viewScale() const { return zooming_ || framing_ ? scaleAim_ : scale_; }
    void setView(const QPointF &centre, double scale);
    // Brings whatever is moving to rest at once.
    void settle();
    bool moving() const { return tick_.isActive(); }
    double paintMs() const { return paintMs_; }
    double stepMs() const { return stepMs_; }
    // What the layouts decided, for whoever needs to aim at a page or check one.
    int pageCount() const { return n_; }
    int pageIndex(const QString &key) const;  // -1 when the map holds no such page
    int tieBetween(int a, int b) const;       // -1 when the two do not link
    QPoint pagePoint(int page) const;  // where a page is drawn now, in widget coordinates
    QPoint tiePoint(int tie) const;    // the middle of a tie, likewise
    int islandCount() const { return int(islands_.size()); }
    int islandOf(int page) const { return island_[page]; }
    int depthOf(int page) const { return depth_[page]; }  // links from the orbit's focus; -1 when none lead there
    QPointF pageAim(int page) const { return QPointF(tx_[page], ty_[page]); }  // where an atlas or orbit wants it
    QPointF pageSpot(int page) const { return QPointF(x_[page], y_[page]); }   // where it is now, in the world
signals:
    void pageHovered(int page);        // -1 when the pointer is over none
    void pageSelected(int page);       // a click; -1 when it cleared the selection
    void tieSelected(int tie);         // a click on the line between two pages
    void pageActivated(int page);      // a double-click
    void pageMiddleClicked(int page);
    void viewMoved();                  // panned, zoomed or fitted by hand
    void measured();
protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    struct Island {
        float x = 0, y = 0, r = 0;
        int hub = -1, size = 0;
        QColor colour;
    };
    struct Bundle {
        int a, b, weight;
    };
    void step();
    void kick();
    void applyMode(bool jump);
    void simulate();
    void findIslands();
    void placeIslands();
    void aimAtIslands();
    bool settleIslands(bool attract, int pinned);
    void aimAtOrbit();
    void frame(bool jump);
    QPointF toWorld(const QPointF &screen) const;
    QPointF toScreen(double wx, double wy) const;
    int pageAt(const QPointF &screen) const;
    int tieAt(const QPointF &screen) const;
    bool tieDrawn(const GraphTie &tie) const;
    int islandAt(const QPointF &world) const;
    int active() const { return hover_ >= 0 ? hover_ : selected_; }
    double nodeSize(int page) const;
    // A gradient per page per frame costs most of a frame, so each is drawn once per
    // colour and stamped: the lit orb of a glossy theme, the glow under a busy page,
    // and the light behind everything.
    const QPixmap &orb(const QColor &colour);
    const QPixmap &halo(const QColor &colour);
    QHash<QRgb, QPixmap> orbs_, halos_;
    QPixmap backdrop_;

    Theme theme_;
    Mode mode_ = Mode::Constellation;
    QVector<GraphPage> pages_;
    QVector<GraphTie> ties_;
    int n_ = 0;
    // Per page: position, velocity, where its mode wants it, radius, its angle on an
    // orbit ring, and how hard it pushes others in the simulation.
    std::vector<float> x_, y_, vx_, vy_, tx_, ty_, r_, angle_, charge_;
    std::vector<int> degree_, rank_, order_, island_, depth_;
    std::vector<int> adjStart_, adj_;  // neighbours of page i: adj_[adjStart_[i] .. adjStart_[i + 1])
    std::vector<Island> islands_;
    std::vector<Bundle> bundles_;
    std::vector<int> bundleGrid_;  // links between islands a and b at [a * islands + b]
    int unlinked_ = -1;            // the island of pages with no links, if there is one
    double ring_[3] = {0, 0, 0};
    int focus_ = -1;
    // The view: the world point at the widget's centre and the scale. A wheel zoom
    // keeps the world point under the pointer where it is.
    QPointF centre_, centreAim_, anchorWorld_, anchorScreen_;
    double scale_ = 1, scaleAim_ = 1;
    bool zooming_ = false, framing_ = false, viewTouched_ = false;
    int hover_ = -1, selected_ = -1, selectedTie_ = -1, dragPage_ = -1, dragIsland_ = -1, pressPage_ = -1;
    bool panning_ = false, dragged_ = false;
    bool afterDoubleClick_ = false;  // the release that ends a double-click is not a click
    QPointF press_, last_;
    double heat_ = 0, heatAim_ = 0;  // the simulation's temperature; it cools to rest
    int islandsHot_ = 0, frames_ = 0;
    double flow_ = 0;                // moves the dashes along the hovered page's ties
    double paintMs_ = 0, stepMs_ = 0;
    QTimer tick_;
};
