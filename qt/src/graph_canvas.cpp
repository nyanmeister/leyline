#include "graph_canvas.h"
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace {
constexpr double pi = 3.14159265358979323846;
constexpr double golden = 2.399963229728653;  // the golden angle: successive points never line up

QColor faded(QColor c, double alpha) {
    c.setAlphaF(std::clamp(alpha, 0.0, 1.0));
    return c;
}
QColor mixed(const QColor &a, const QColor &b, double t) {
    return QColor::fromRgbF(a.redF() * (1 - t) + b.redF() * t, a.greenF() * (1 - t) + b.greenF() * t,
                            a.blueF() * (1 - t) + b.blueF() * t);
}
}

GraphCanvas::GraphCanvas(const Theme &theme, QWidget *parent) : QWidget(parent), theme_(theme) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);  // every paint covers the whole widget
    tick_.setInterval(16);
    tick_.setTimerType(Qt::PreciseTimer);
    connect(&tick_, &QTimer::timeout, this, &GraphCanvas::step);
}

void GraphCanvas::setGraph(const QVector<GraphPage> &pages, const QVector<GraphTie> &ties) {
    pages_ = pages;
    ties_ = ties;
    n_ = pages.size();
    hover_ = selected_ = selectedTie_ = dragPage_ = dragIsland_ = pressPage_ = focus_ = -1;
    degree_.assign(n_, 0);
    for (const GraphTie &t : ties_) {
        ++degree_[t.a];
        ++degree_[t.b];
    }
    adjStart_.assign(n_ + 1, 0);
    for (int i = 0; i < n_; ++i) adjStart_[i + 1] = adjStart_[i] + degree_[i];
    adj_.assign(adjStart_[n_], 0);
    std::vector<int> fill(adjStart_.begin(), adjStart_.end() - 1);
    for (const GraphTie &t : ties_) {
        adj_[fill[t.a]++] = t.b;
        adj_[fill[t.b]++] = t.a;
    }
    r_.resize(n_);
    charge_.resize(n_);
    for (int i = 0; i < n_; ++i) {
        r_[i] = 3.2f + 1.3f * std::sqrt(float(degree_[i]));
        charge_[i] = 320.f * (1 + 0.22f * std::sqrt(float(degree_[i])));
    }
    order_.resize(n_);
    std::iota(order_.begin(), order_.end(), 0);
    std::stable_sort(order_.begin(), order_.end(), [this](int a, int b) { return degree_[a] > degree_[b]; });
    rank_.resize(n_);
    for (int k = 0; k < n_; ++k) rank_[order_[k]] = k;

    // Every layout starts from the same spiral, the most linked pages innermost, so
    // the same graph always comes to rest the same way.
    x_.resize(n_);
    y_.resize(n_);
    for (int k = 0; k < n_; ++k) {
        const double out = 30 * std::sqrt(k + 1.0);
        x_[order_[k]] = float(out * std::cos(k * golden));
        y_[order_[k]] = float(out * std::sin(k * golden));
    }
    tx_ = x_;
    ty_ = y_;
    vx_.assign(n_, 0);
    vy_.assign(n_, 0);
    angle_.assign(n_, 0);
    depth_.assign(n_, -1);
    findIslands();
    applyMode(true);
}

void GraphCanvas::setMode(Mode mode) {
    if (mode == mode_) return;
    mode_ = mode;
    applyMode(false);
}

void GraphCanvas::kick() {
    if (!tick_.isActive()) tick_.start();
}

// Sets where the mode wants each page. With `jump` the pages are put there at once;
// otherwise they travel, so one layout turns into the next.
void GraphCanvas::applyMode(bool jump) {
    dragPage_ = dragIsland_ = -1;
    panning_ = false;
    if (n_ == 0) return;
    switch (mode_) {
    case Mode::Constellation:
        heat_ = 1;
        heatAim_ = 0;
        // A graph just opened is shown nearly at rest: the first, violent part of
        // the simulation runs unseen, a fixed count of ticks so the result repeats.
        if (jump)
            while (heat_ > 0.05) simulate();
        break;
    case Mode::Atlas:
        placeIslands();
        aimAtIslands();
        break;
    case Mode::Orbit:
        if (focus_ < 0) focus_ = selected_ >= 0 ? selected_ : order_[0];
        aimAtOrbit();
        break;
    }
    if (jump && mode_ != Mode::Constellation) {
        x_ = tx_;
        y_ = ty_;
    }
    viewTouched_ = false;
    frame(jump);
    kick();
}

// Aims the view at everything, as large as fits.
void GraphCanvas::frame(bool jump) {
    if (n_ == 0) return;
    const std::vector<float> &px = mode_ == Mode::Constellation ? x_ : tx_;
    const std::vector<float> &py = mode_ == Mode::Constellation ? y_ : ty_;
    float left = px[0], right = px[0], top = py[0], bottom = py[0];
    for (int i = 1; i < n_; ++i) {
        left = std::min(left, px[i]);
        right = std::max(right, px[i]);
        top = std::min(top, py[i]);
        bottom = std::max(bottom, py[i]);
    }
    const double w = std::max(width(), 300), h = std::max(height(), 300);
    centreAim_ = QPointF((left + right) / 2, (top + bottom) / 2);
    scaleAim_ = std::clamp(std::min(w / (right - left + 140), h / (bottom - top + 140)), 0.04, 2.2);
    zooming_ = false;
    if (jump) {
        centre_ = centreAim_;
        scale_ = scaleAim_;
        framing_ = false;
        update();
    } else {
        framing_ = true;
    }
}

void GraphCanvas::fit() {
    viewTouched_ = false;
    frame(false);
    kick();
    emit viewMoved();
}

void GraphCanvas::zoomBy(double factor) {
    if (!zooming_) scaleAim_ = scale_;
    anchorScreen_ = QPointF(width() / 2.0, height() / 2.0);
    anchorWorld_ = centre_;
    scaleAim_ = std::clamp(scaleAim_ * factor, 0.04, 8.0);
    zooming_ = true;
    framing_ = false;
    viewTouched_ = true;
    kick();
    emit viewMoved();
}

QPointF GraphCanvas::viewCentre() const {
    if (framing_) return centreAim_;
    if (zooming_) return anchorWorld_ - (anchorScreen_ - QPointF(width() / 2.0, height() / 2.0)) / scaleAim_;
    return centre_;
}

void GraphCanvas::setView(const QPointF &centre, double scale) {
    centre_ = centreAim_ = centre;
    scale_ = scaleAim_ = std::clamp(scale, 0.04, 8.0);
    zooming_ = framing_ = false;
    viewTouched_ = true;
    update();
}

void GraphCanvas::settle() {
    for (int guard = 0; guard < 5000 && tick_.isActive(); ++guard) step();
}

void GraphCanvas::selectPage(int page) {
    selected_ = page;
    selectedTie_ = -1;
    if (mode_ == Mode::Orbit && page >= 0 && page != focus_) {
        focus_ = page;
        aimAtOrbit();
        viewTouched_ = false;
        frame(false);
        kick();
    }
    update();
}

void GraphCanvas::selectTie(int tie) {
    selectedTie_ = tie;
    selected_ = -1;
    update();
}

int GraphCanvas::pageIndex(const QString &key) const {
    for (int i = 0; i < n_; ++i)
        if (pages_[i].key == key) return i;
    return -1;
}

int GraphCanvas::tieBetween(int a, int b) const {
    for (int k = 0; k < ties_.size(); ++k)
        if ((ties_[k].a == a && ties_[k].b == b) || (ties_[k].a == b && ties_[k].b == a)) return k;
    return -1;
}

QPoint GraphCanvas::pagePoint(int page) const {
    return toScreen(x_[page], y_[page]).toPoint();
}

QPoint GraphCanvas::tiePoint(int tie) const {
    const GraphTie &t = ties_[tie];
    return toScreen((x_[t.a] + x_[t.b]) / 2, (y_[t.a] + y_[t.b]) / 2).toPoint();
}

void GraphCanvas::step() {
    QElapsedTimer timer;
    timer.start();
    bool busy = false;
    const QPointF mid(width() / 2.0, height() / 2.0);
    if (zooming_) {
        scale_ += (scaleAim_ - scale_) * 0.28;
        if (std::abs(scaleAim_ - scale_) < 0.002 * scale_) {
            scale_ = scaleAim_;
            zooming_ = false;
        }
        centre_ = anchorWorld_ - (anchorScreen_ - mid) / scale_;
        busy = true;
    }
    if (framing_) {
        centre_ += (centreAim_ - centre_) * 0.16;
        scale_ += (scaleAim_ - scale_) * 0.16;
        const QPointF off = (centreAim_ - centre_) * scale_;
        if (std::abs(off.x()) + std::abs(off.y()) < 0.5 && std::abs(scaleAim_ - scale_) < 0.002 * scale_) framing_ = false;
        busy = true;
    }
    ++frames_;
    if (mode_ == Mode::Constellation) {
        if (heat_ > 0.004 || heatAim_ > 0) {
            simulate();
            busy = true;
            // Until the view is taken in hand it follows the graph as it spreads.
            if (!viewTouched_ && heat_ > 0.03 && frames_ % 6 == 0) frame(false);
        }
    } else {
        if (mode_ == Mode::Atlas && (dragIsland_ >= 0 || islandsHot_ > 0)) {
            settleIslands(false, dragIsland_);
            if (islandsHot_ > 0) --islandsHot_;
            busy = true;
        }
        float furthest = 0;
        for (int i = 0; i < n_; ++i) {
            if (i == dragPage_) continue;
            const float dx = tx_[i] - x_[i], dy = ty_[i] - y_[i];
            x_[i] += dx * 0.17f;
            y_[i] += dy * 0.17f;
            furthest = std::max(furthest, std::max(std::abs(dx), std::abs(dy)));
        }
        if (furthest > 0.3f) busy = true;
    }
    if (hover_ >= 0) {
        flow_ += 0.7;
        busy = true;
    }
    stepMs_ = stepMs_ * 0.9 + timer.nsecsElapsed() / 1e6 * 0.1;
    if (!busy) tick_.stop();
    if (!busy || frames_ % 20 == 0) emit measured();
    update();
}

// One tick of the simulation, after d3-force: pages repel, ties are springs, a weak
// pull keeps the whole near the origin, and the heat scales every force as it cools.
void GraphCanvas::simulate() {
    const int n = n_;
    const float heat = float(heat_);
    const float reach = 260, reach2 = reach * reach;
    auto push = [&](int i, int j) {
        float dx = x_[i] - x_[j], dy = y_[i] - y_[j];
        float d2 = dx * dx + dy * dy;
        if (d2 >= reach2) return;
        if (d2 < 1) {  // two pages on one spot: part them along a direction of their own
            dx = 0.5f - ((i * 7 + j) % 10) * 0.1f;
            dy = 0.31f;
            d2 = 1;
        }
        const float f = heat / d2;
        vx_[i] += dx * f * charge_[j];
        vy_[i] += dy * f * charge_[j];
        vx_[j] -= dx * f * charge_[i];
        vy_[j] -= dy * f * charge_[i];
    };
    if (n <= 500) {
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j) push(i, j);
    } else {
        // Past a few hundred pages the pairs are found through a grid of cells one
        // reach wide, so each page meets only those around it.
        struct Cell {
            int cx, cy;
            std::vector<int> pages;
        };
        std::unordered_map<qint64, Cell> cells;
        cells.reserve(n);
        auto key = [](int cx, int cy) { return (qint64(cx) << 32) ^ qint64(quint32(cy)); };
        for (int i = 0; i < n; ++i) {
            const int cx = int(std::floor(x_[i] / reach)), cy = int(std::floor(y_[i] / reach));
            Cell &cell = cells[key(cx, cy)];
            cell.cx = cx;
            cell.cy = cy;
            cell.pages.push_back(i);
        }
        static const int ahead[4][2] = {{1, -1}, {1, 0}, {1, 1}, {0, 1}};
        for (const auto &entry : cells) {
            const Cell &cell = entry.second;
            for (size_t a = 0; a < cell.pages.size(); ++a)
                for (size_t b = a + 1; b < cell.pages.size(); ++b) push(cell.pages[a], cell.pages[b]);
            for (const auto &step : ahead) {
                const auto other = cells.find(key(cell.cx + step[0], cell.cy + step[1]));
                if (other == cells.end()) continue;
                for (int i : cell.pages)
                    for (int j : other->second.pages) push(i, j);
            }
        }
    }
    for (const GraphTie &t : ties_) {
        const int a = t.a, b = t.b;
        const float dx = x_[b] + vx_[b] - x_[a] - vx_[a], dy = y_[b] + vy_[b] - y_[a] - vy_[a];
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d < 0.01f) continue;
        const int least = std::min(degree_[a], degree_[b]);
        const float want = 64 + 5.f * std::sqrt(float(least));
        const float pull = (d - want) / d * heat * std::min(0.7f, 1.f / least);
        const float bias = float(degree_[a]) / (degree_[a] + degree_[b]);  // the busier end moves less
        vx_[b] -= dx * pull * bias;
        vy_[b] -= dy * pull * bias;
        vx_[a] += dx * pull * (1 - bias);
        vy_[a] += dy * pull * (1 - bias);
    }
    for (int i = 0; i < n; ++i) {
        if (i == dragPage_) {
            vx_[i] = vy_[i] = 0;
            continue;
        }
        // Pages with no links have no spring to hold them, so the pull inward is
        // stronger on them: they ring the rest closely and not from far off.
        const float inward = (degree_[i] ? 0.02f : 0.07f) * heat;
        vx_[i] = (vx_[i] - x_[i] * inward) * 0.6f;
        vy_[i] = (vy_[i] - y_[i] * inward) * 0.6f;
        const float speed = std::sqrt(vx_[i] * vx_[i] + vy_[i] * vy_[i]);
        if (speed > 50) {
            vx_[i] *= 50 / speed;
            vy_[i] *= 50 / speed;
        }
        x_[i] += vx_[i];
        y_[i] += vy_[i];
    }
    heat_ += (heatAim_ - heat_) * 0.022;
}

// Groups pages into communities that link among themselves more than outward, by
// modularity (the Louvain method: move each page to the neighbouring community that
// gains most, then treat each community as one page and repeat).
void GraphCanvas::findIslands() {
    struct Arc {
        int to;
        double w;
    };
    std::vector<int> label(n_);
    std::iota(label.begin(), label.end(), 0);
    std::vector<std::vector<Arc>> g(n_);
    double total = 0;  // the weight of every tie, counted from both ends
    for (const GraphTie &t : ties_) {
        const double w = 1 + 0.5 * std::log2(double(std::max(1, t.weight)));
        g[t.a].push_back({t.b, w});
        g[t.b].push_back({t.a, w});
        total += 2 * w;
    }
    for (int level = 0; level < 8 && total > 0; ++level) {
        const int count = int(g.size());
        std::vector<int> home(count);
        std::iota(home.begin(), home.end(), 0);
        std::vector<double> weight(count, 0), inside(count, 0), toward(count, 0);
        for (int i = 0; i < count; ++i)
            for (const Arc &arc : g[i]) weight[i] += arc.w;
        inside = weight;
        bool movedEver = false;
        for (int pass = 0; pass < 16; ++pass) {
            bool moved = false;
            for (int i = 0; i < count; ++i) {
                std::vector<int> touched;
                for (const Arc &arc : g[i]) {
                    if (arc.to == i) continue;
                    const int c = home[arc.to];
                    if (toward[c] == 0) touched.push_back(c);
                    toward[c] += arc.w;
                }
                const int old = home[i];
                inside[old] -= weight[i];
                int best = old;
                double bestGain = toward[old] - inside[old] * weight[i] / total;
                for (int c : touched) {
                    const double gain = toward[c] - inside[c] * weight[i] / total;
                    if (gain > bestGain + 1e-9) {
                        bestGain = gain;
                        best = c;
                    }
                }
                inside[best] += weight[i];
                home[i] = best;
                if (best != old) moved = movedEver = true;
                for (int c : touched) toward[c] = 0;
            }
            if (!moved) break;
        }
        if (!movedEver) break;
        std::vector<int> renumber(count, -1);
        int next = 0;
        for (int i = 0; i < count; ++i) {
            if (renumber[home[i]] < 0) renumber[home[i]] = next++;
            home[i] = renumber[home[i]];
        }
        for (int &l : label) l = home[l];
        std::vector<std::unordered_map<int, double>> sums(next);
        for (int i = 0; i < count; ++i)
            for (const Arc &arc : g[i]) sums[home[i]][home[arc.to]] += arc.w;
        std::vector<std::vector<Arc>> merged(next);
        for (int c = 0; c < next; ++c)
            for (const auto &[to, w] : sums[c]) merged[c].push_back({to, w});
        g.swap(merged);
        if (next == count) break;
    }
    // Islands by size, largest first; pages with no links share one island, last.
    std::unordered_map<int, int> sizes;
    for (int i = 0; i < n_; ++i)
        if (degree_[i] > 0) ++sizes[label[i]];
    std::vector<std::pair<int, int>> bySize;  // (-size, label)
    for (const auto &[l, size] : sizes) bySize.push_back({-size, l});
    std::sort(bySize.begin(), bySize.end());
    std::unordered_map<int, int> index;
    for (size_t k = 0; k < bySize.size(); ++k) index[bySize[k].second] = int(k);
    int count = int(bySize.size());
    unlinked_ = -1;
    island_.assign(n_, 0);
    for (int i = 0; i < n_; ++i) {
        if (degree_[i] > 0) {
            island_[i] = index[label[i]];
        } else {
            if (unlinked_ < 0) unlinked_ = count++;
            island_[i] = unlinked_;
        }
    }
    islands_.assign(count, Island{});
    const bool dark = theme_.surface.lightness() < 128;
    const double hue = std::max(0.0, double(theme_.link.hslHueF()));
    for (int k = 0; k < count; ++k)
        islands_[k].colour = k == unlinked_ ? theme_.muted
                                            : QColor::fromHslF(std::fmod(hue + k * 0.381966, 1.0), dark ? 0.62 : 0.6, dark ? 0.66 : 0.36);
    for (int page : order_) {  // most linked first, so an island's first page is its hub
        Island &island = islands_[island_[page]];
        if (island.hub < 0) island.hub = page;
        ++island.size;
    }
    bundleGrid_.assign(size_t(count) * count, 0);
    for (const GraphTie &t : ties_) {
        const int a = island_[t.a], b = island_[t.b];
        if (a == b) continue;
        ++bundleGrid_[size_t(a) * count + b];
        ++bundleGrid_[size_t(b) * count + a];
    }
    bundles_.clear();
    for (int a = 0; a < count; ++a)
        for (int b = a + 1; b < count; ++b)
            if (const int weight = bundleGrid_[size_t(a) * count + b]) bundles_.push_back({a, b, weight});
}

// A page's place inside its island: the hub in the middle, the rest spiralling out
// in order of links (a sunflower's packing, even at any count).
void GraphCanvas::aimAtIslands() {
    std::vector<int> seen(islands_.size(), 0);
    for (int page : order_) {
        const Island &island = islands_[island_[page]];
        const int k = seen[island_[page]]++;
        if (k == 0) {
            tx_[page] = island.x;
            ty_[page] = island.y;
        } else {
            const float out = 15.5f * std::sqrt(float(k)) + 0.6f * r_[island.hub];
            tx_[page] = island.x + out * float(std::cos(k * golden));
            ty_[page] = island.y + out * float(std::sin(k * golden));
        }
    }
}

void GraphCanvas::placeIslands() {
    for (size_t k = 0; k < islands_.size(); ++k) {
        Island &island = islands_[k];
        island.r = 15.5f * std::sqrt(float(island.size)) + 0.6f * r_[island.hub] + 16;
        const double out = 170 * std::sqrt(double(k));
        island.x = float(out * std::cos(k * golden));
        island.y = float(out * std::sin(k * golden));
    }
    for (int round = 0; round < 600; ++round)
        if (!settleIslands(true, -1)) break;
}

// One round of the islands finding room: two that overlap part, and with `attract`
// two that share links close up. The pinned island (under the pointer) stays and the
// others give way. Outside the first placement, pages are carried with their island.
bool GraphCanvas::settleIslands(bool attract, int pinned) {
    const int count = int(islands_.size());
    std::vector<float> dx(count, 0), dy(count, 0);
    for (int a = 0; a < count; ++a)
        for (int b = a + 1; b < count; ++b) {
            float ex = islands_[b].x - islands_[a].x, ey = islands_[b].y - islands_[a].y;
            float d = std::sqrt(ex * ex + ey * ey);
            if (d < 0.01f) {
                ex = 1;
                ey = 0;
                d = 1;
            }
            const float room = islands_[a].r + islands_[b].r + 64;
            float shift = 0;  // how far each moves toward the other; negative parts them
            if (d < room) {
                shift = (d - room) * 0.5f;
            } else if (attract) {
                const int links = bundleGrid_[size_t(a) * count + b];
                if (links) shift = std::min((d - room) * 0.02f * std::min(1.f, links / 6.f), 8.f);
            }
            if (shift == 0) continue;
            const float ux = ex / d * shift, uy = ey / d * shift;
            const float shareA = a == pinned ? 0 : b == pinned ? 2 : 1, shareB = 2 - shareA;
            dx[a] += ux * shareA;
            dy[a] += uy * shareA;
            dx[b] -= ux * shareB;
            dy[b] -= uy * shareB;
        }
    bool moved = false;
    for (int k = 0; k < count; ++k) {
        if (k == pinned) continue;
        if (attract) {
            dx[k] -= islands_[k].x * 0.01f;
            dy[k] -= islands_[k].y * 0.01f;
        }
        if (std::abs(dx[k]) + std::abs(dy[k]) > 0.05f) moved = true;
        islands_[k].x += dx[k];
        islands_[k].y += dy[k];
    }
    if (!attract && moved)
        for (int i = 0; i < n_; ++i) {
            tx_[i] += dx[island_[i]];
            ty_[i] += dy[island_[i]];
        }
    return moved;
}

// Rings around the focus page: its links on the first, theirs on the second, each
// near the pages that lead to it, and everything further in rows outside.
void GraphCanvas::aimAtOrbit() {
    depth_.assign(n_, -1);
    std::vector<int> queue{focus_};
    depth_[focus_] = 0;
    for (size_t at = 0; at < queue.size(); ++at) {
        const int page = queue[at];
        for (int k = adjStart_[page]; k < adjStart_[page + 1]; ++k)
            if (depth_[adj_[k]] < 0) {
                depth_[adj_[k]] = depth_[page] + 1;
                queue.push_back(adj_[k]);
            }
    }
    std::vector<int> one, rest;
    std::vector<std::pair<double, int>> two;
    for (int i = 0; i < n_; ++i) {
        if (depth_[i] == 1) one.push_back(i);
        else if (depth_[i] != 0 && depth_[i] != 2) rest.push_back(i);
    }
    auto byIslandThenTitle = [this](int a, int b) {
        if (island_[a] != island_[b]) return island_[a] < island_[b];
        return pages_[a].title.compare(pages_[b].title, Qt::CaseInsensitive) < 0;
    };
    std::sort(one.begin(), one.end(), byIslandThenTitle);
    std::sort(rest.begin(), rest.end(), [&](int a, int b) {
        if ((depth_[a] < 0) != (depth_[b] < 0)) return depth_[b] < 0;
        return byIslandThenTitle(a, b);
    });
    auto ring = [this](int page, double radius, double angle) {
        angle_[page] = float(angle);
        tx_[page] = float(radius * std::cos(angle));
        ty_[page] = float(radius * std::sin(angle));
    };
    ring_[0] = std::max(170.0, one.size() * 18.0 / (2 * pi));
    for (size_t k = 0; k < one.size(); ++k) ring(one[k], ring_[0], -pi / 2 + 2 * pi * k / one.size());
    for (int i = 0; i < n_; ++i) {
        if (depth_[i] != 2) continue;
        double sx = 0, sy = 0;
        for (int k = adjStart_[i]; k < adjStart_[i + 1]; ++k)
            if (depth_[adj_[k]] == 1) {
                sx += std::cos(angle_[adj_[k]]);
                sy += std::sin(angle_[adj_[k]]);
            }
        two.push_back({std::atan2(sy, sx), i});
    }
    std::sort(two.begin(), two.end());
    ring_[1] = std::max(ring_[0] + 190, two.size() * 12.0 / (2 * pi));
    for (size_t k = 0; k < two.size(); ++k) ring(two[k].second, ring_[1], two[0].first + 2 * pi * k / two.size());
    // The rest fill rows outside the second ring, as many as it takes: one ring for
    // all of them would grow with the graph and shrink the middle out of sight.
    ring_[2] = ring_[1] + 130;
    double radius = ring_[2];
    for (size_t k = 0; k < rest.size();) {
        const size_t room = std::max<size_t>(1, size_t(2 * pi * radius / 9.0));
        const size_t row = std::min(room, rest.size() - k);
        for (size_t slot = 0; slot < row; ++slot) ring(rest[k + slot], radius, -pi / 2 + 2 * pi * slot / row);
        k += row;
        radius += 14;
    }
    tx_[focus_] = ty_[focus_] = 0;
    angle_[focus_] = 0;
}

const QPixmap &GraphCanvas::orb(const QColor &colour) {
    QPixmap &sprite = orbs_[colour.rgb()];
    if (sprite.isNull()) {
        const double size = 64;
        sprite = QPixmap(int(size), int(size));
        sprite.fill(Qt::transparent);
        QPainter p(&sprite);
        p.setRenderHint(QPainter::Antialiasing);
        QRadialGradient lit(QPointF(size * 0.33, size * 0.3), size * 0.75);
        lit.setColorAt(0, Qt::white);
        lit.setColorAt(0.4, colour.lighter(112));
        lit.setColorAt(1, colour.darker(160));
        p.setPen(Qt::NoPen);
        p.setBrush(lit);
        p.drawEllipse(QRectF(1, 1, size - 2, size - 2));
    }
    return sprite;
}

const QPixmap &GraphCanvas::halo(const QColor &colour) {
    QPixmap &sprite = halos_[colour.rgb()];
    if (sprite.isNull()) {
        const double size = 96;
        sprite = QPixmap(int(size), int(size));
        sprite.fill(Qt::transparent);
        QPainter p(&sprite);
        QRadialGradient glow(QPointF(size / 2, size / 2), size / 2);
        glow.setColorAt(0, faded(colour, 0.4));
        glow.setColorAt(1, faded(colour, 0));
        p.fillRect(sprite.rect(), glow);
    }
    return sprite;
}

QPointF GraphCanvas::toWorld(const QPointF &screen) const {
    return centre_ + (screen - QPointF(width() / 2.0, height() / 2.0)) / scale_;
}

QPointF GraphCanvas::toScreen(double wx, double wy) const {
    return QPointF((wx - centre_.x()) * scale_ + width() / 2.0, (wy - centre_.y()) * scale_ + height() / 2.0);
}

// Whether a mode draws this tie as a line of its own: an atlas folds the ties between
// islands into one line, an orbit leaves out those beyond the second ring. The active
// page's ties are always drawn.
bool GraphCanvas::tieDrawn(const GraphTie &t) const {
    const int act = active();
    if (t.a == act || t.b == act) return true;
    switch (mode_) {
    case Mode::Constellation: return true;
    case Mode::Atlas: return island_[t.a] == island_[t.b];
    case Mode::Orbit: {
        const int da = depth_[t.a], db = depth_[t.b];
        return da == 0 || db == 0 || (da == 1 && db == 1) || (da == 1 && db == 2) || (da == 2 && db == 1);
    }
    }
    return true;
}

// The drawn tie nearest the point, within a few pixels of it.
int GraphCanvas::tieAt(const QPointF &screen) const {
    int best = -1;
    double bestD = 36;  // six pixels, squared
    for (int k = 0; k < ties_.size(); ++k) {
        const GraphTie &t = ties_[k];
        if (!tieDrawn(t)) continue;
        const QPointF a = toScreen(x_[t.a], y_[t.a]), b = toScreen(x_[t.b], y_[t.b]);
        const QPointF ab = b - a, ap = screen - a;
        const double length2 = ab.x() * ab.x() + ab.y() * ab.y();
        const double along = length2 > 0 ? std::clamp((ap.x() * ab.x() + ap.y() * ab.y()) / length2, 0.0, 1.0) : 0;
        const QPointF off = ap - ab * along;
        const double d2 = off.x() * off.x() + off.y() * off.y();
        if (d2 < bestD) {
            bestD = d2;
            best = k;
        }
    }
    return best;
}

// A page's radius in the world. On an orbit the focus is larger and the far rows small.
double GraphCanvas::nodeSize(int page) const {
    if (mode_ != Mode::Orbit) return r_[page];
    if (page == focus_) return r_[page] * 1.5;
    return depth_[page] == 1 || depth_[page] == 2 ? r_[page] : r_[page] * 0.6;
}

int GraphCanvas::pageAt(const QPointF &screen) const {
    const double grow = std::pow(scale_, 0.45);
    int best = -1;
    double bestD = 1e18;
    for (int i = 0; i < n_; ++i) {
        const QPointF at = toScreen(x_[i], y_[i]);
        const double dx = at.x() - screen.x(), dy = at.y() - screen.y(), d2 = dx * dx + dy * dy;
        const double reach = std::max(1.3, nodeSize(i) * grow) + 5;
        if (d2 < reach * reach && d2 < bestD) {
            bestD = d2;
            best = i;
        }
    }
    return best;
}

int GraphCanvas::islandAt(const QPointF &world) const {
    for (size_t k = 0; k < islands_.size(); ++k) {
        const double dx = world.x() - islands_[k].x, dy = world.y() - islands_[k].y;
        if (dx * dx + dy * dy < double(islands_[k].r) * islands_[k].r) return int(k);
    }
    return -1;
}

bool GraphCanvas::find(const QString &text) {
    const QString want = text.trimmed();
    if (want.isEmpty()) return false;
    int found = -1;
    for (int pass = 0; pass < 2 && found < 0; ++pass)
        for (int page : order_) {
            const QString &title = pages_[page].title;
            if (pass == 0 ? title.startsWith(want, Qt::CaseInsensitive) : title.contains(want, Qt::CaseInsensitive)) {
                found = page;
                break;
            }
        }
    if (found < 0) return false;
    selected_ = found;
    selectedTie_ = -1;
    if (mode_ == Mode::Orbit) {
        focus_ = found;
        aimAtOrbit();
        frame(false);
    } else {
        const bool live = mode_ == Mode::Constellation;
        centreAim_ = QPointF(live ? x_[found] : tx_[found], live ? y_[found] : ty_[found]);
        scaleAim_ = std::max(scale_, 1.3);
        framing_ = true;
        zooming_ = false;
        viewTouched_ = true;
    }
    emit pageSelected(found);
    kick();
    return true;
}

void GraphCanvas::clearSelection() {
    if (selected_ < 0 && selectedTie_ < 0) return;
    selected_ = selectedTie_ = -1;
    emit pageSelected(-1);
    update();
}

void GraphCanvas::paintEvent(QPaintEvent *) {
    QElapsedTimer timer;
    timer.start();
    QPainter p(this);
    const bool dark = theme_.surface.lightness() < 128;
    const double w = width(), h = height();
    if (backdrop_.size() != size() * devicePixelRatioF()) {  // the surface with a faint light behind the middle
        backdrop_ = QPixmap(size() * devicePixelRatioF());
        backdrop_.setDevicePixelRatio(devicePixelRatioF());
        backdrop_.fill(theme_.surface);
        QPainter back(&backdrop_);
        QRadialGradient light(QPointF(w / 2, h / 2), std::max(w, h) * 0.62);
        light.setColorAt(0, faded(theme_.accent, dark ? 0.11 : 0.05));
        light.setColorAt(1, faded(theme_.accent, 0));
        back.fillRect(rect(), light);
    }
    p.drawPixmap(0, 0, backdrop_);
    if (n_ == 0) return;
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    // Screen position and size of every page. Sizes grow slower than the zoom, so
    // zooming in opens room between pages.
    std::vector<float> sx(n_), sy(n_), rs(n_);
    const double grow = std::pow(scale_, 0.45);
    for (int i = 0; i < n_; ++i) {
        sx[i] = float((x_[i] - centre_.x()) * scale_ + w / 2);
        sy[i] = float((y_[i] - centre_.y()) * scale_ + h / 2);
        rs[i] = float(std::max(1.3, nodeSize(i) * grow));
    }
    auto visible = [&](int i) { return sx[i] > -60 && sx[i] < w + 60 && sy[i] > -60 && sy[i] < h + 60; };
    // The active page (hovered, else selected) and its links stay bright; with one
    // active everything else steps back.
    const int act = active();
    const int tie = act < 0 ? selectedTie_ : -1;  // a selected tie lights its two ends
    std::vector<char> lit(n_, act < 0 && tie < 0);
    if (act >= 0) {
        lit[act] = 1;
        for (int k = adjStart_[act]; k < adjStart_[act + 1]; ++k) lit[adj_[k]] = 1;
    } else if (tie >= 0) {
        lit[ties_[tie].a] = lit[ties_[tie].b] = 1;
    }
    const double quiet = act < 0 && tie < 0 ? 1.0 : 0.4;
    auto colourOf = [&](int i) -> QColor {
        switch (mode_) {
        case Mode::Atlas: return islands_[island_[i]].colour;
        case Mode::Orbit:
            if (i == focus_) return mixed(theme_.link, dark ? QColor(Qt::white) : theme_.text, 0.45);
            if (depth_[i] == 1) return theme_.link;
            if (depth_[i] == 2) return mixed(theme_.link, theme_.surface, 0.38);
            return theme_.muted;
        default: return theme_.link;
        }
    };

    if (mode_ == Mode::Atlas) {
        for (const Island &island : islands_) {
            const QPointF c = toScreen(island.x, island.y);
            const double radius = island.r * scale_;
            if (c.x() + radius < 0 || c.x() - radius > w || c.y() + radius < 0 || c.y() - radius > h) continue;
            QRadialGradient ground(c, radius * 1.15);
            ground.setColorAt(0, faded(island.colour, dark ? 0.22 : 0.15));
            ground.setColorAt(0.75, faded(island.colour, dark ? 0.10 : 0.07));
            ground.setColorAt(1, faded(island.colour, 0));
            p.setPen(Qt::NoPen);
            p.setBrush(ground);
            p.drawEllipse(c, radius * 1.15, radius * 1.15);
            p.setPen(QPen(faded(island.colour, 0.3), 1));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(c, radius, radius);
        }
        // Every link between two islands is one line, as wide as they are many.
        for (const Bundle &bundle : bundles_) {
            const Island &a = islands_[bundle.a], &b = islands_[bundle.b];
            const QPointF pa = toScreen(a.x, a.y), pb = toScreen(b.x, b.y);
            const double dx = pb.x() - pa.x(), dy = pb.y() - pa.y(), d = std::hypot(dx, dy);
            if (d < 1) continue;
            const QPointF unit(dx / d, dy / d);
            const QPointF from = pa + unit * a.r * scale_, to = pb - unit * b.r * scale_;
            const QPointF bend = (from + to) / 2 + QPointF(-unit.y(), unit.x()) * d * 0.09;
            const bool involved = act >= 0 && (island_[act] == bundle.a || island_[act] == bundle.b);
            const double alpha = act < 0 ? 0.36 : involved ? 0.5 : 0.08;
            QLinearGradient along(from, to);
            along.setColorAt(0, faded(a.colour, alpha));
            along.setColorAt(1, faded(b.colour, alpha));
            QPainterPath path(from);
            path.quadTo(bend, to);
            p.setPen(QPen(QBrush(along), (1.0 + 1.5 * std::log2(1.0 + bundle.weight)) * std::clamp(scale_, 0.45, 1.6), Qt::SolidLine, Qt::RoundCap));
            p.drawPath(path);
        }
    }
    if (mode_ == Mode::Orbit) {
        const QPointF c = toScreen(0, 0);
        p.setPen(QPen(faded(theme_.text, 0.08), 1));
        p.setBrush(Qt::NoBrush);
        for (double radius : ring_) p.drawEllipse(c, radius * scale_, radius * scale_);
    }

    // Ties, batched by pen.
    QVector<QLineF> plain, spokes, second;
    std::vector<QVector<QLineF>> within(mode_ == Mode::Atlas ? islands_.size() : 0);
    for (const GraphTie &t : ties_) {
        const int a = t.a, b = t.b;
        if ((sx[a] < 0 && sx[b] < 0) || (sx[a] > w && sx[b] > w) || (sy[a] < 0 && sy[b] < 0) || (sy[a] > h && sy[b] > h)) continue;
        const QLineF line(sx[a], sy[a], sx[b], sy[b]);
        switch (mode_) {
        case Mode::Constellation: plain.append(line); break;
        case Mode::Atlas:
            if (island_[a] == island_[b]) within[island_[a]].append(line);
            break;
        case Mode::Orbit:
            if (a == focus_ || b == focus_) spokes.append(line);
            else if (depth_[a] == 1 && depth_[b] == 1) plain.append(line);
            else if ((depth_[a] == 1 && depth_[b] == 2) || (depth_[a] == 2 && depth_[b] == 1)) second.append(line);
            break;
        }
    }
    const double crowd = ties_.size() > 3000 ? 0.6 : 1.0;  // many ties: each fainter
    if (mode_ == Mode::Orbit) {
        p.setPen(QPen(faded(theme_.text, 0.07 * quiet), 1));
        p.drawLines(plain);
        p.setPen(QPen(faded(theme_.text, 0.13 * quiet), 1));
        p.drawLines(second);
        p.setPen(QPen(faded(theme_.link, 0.5 * quiet), 1.3));
        p.drawLines(spokes);
    } else {
        p.setPen(QPen(faded(theme_.text, (dark ? 0.14 : 0.18) * quiet * crowd), 1));
        p.drawLines(plain);
        for (size_t k = 0; k < within.size(); ++k) {
            p.setPen(QPen(faded(islands_[k].colour, 0.26 * quiet), 1));
            p.drawLines(within[k]);
        }
    }
    if (act >= 0) {
        QPen pen(mode_ == Mode::Atlas ? islands_[island_[act]].colour.lighter(dark ? 125 : 100) : theme_.link, 1.8);
        if (hover_ >= 0) {  // the hovered page's ties run outward from it
            pen.setDashPattern({5, 4});
            pen.setDashOffset(-flow_);
        }
        p.setPen(pen);
        for (int k = adjStart_[act]; k < adjStart_[act + 1]; ++k) p.drawLine(QLineF(sx[act], sy[act], sx[adj_[k]], sy[adj_[k]]));
    }
    if (tie >= 0) {
        p.setPen(QPen(theme_.link, 2.6));
        p.drawLine(QLineF(sx[ties_[tie].a], sy[ties_[tie].a], sx[ties_[tie].b], sy[ties_[tie].b]));
    }

    // Pages: a glow under the most linked (dark surfaces only: light adds up there),
    // then the bodies, least linked first so hubs sit on top.
    p.setPen(Qt::NoPen);
    if (dark) {
        p.setCompositionMode(QPainter::CompositionMode_Plus);
        for (int k = 0; k < n_ && k < 80; ++k) {
            const int i = order_[k];
            if (degree_[i] < 6) break;
            if (!visible(i)) continue;
            const double radius = rs[i] * 3.4;
            const QPixmap &sprite = halo(colourOf(i));
            p.setOpacity(lit[i] ? 1.0 : 0.2);
            p.drawPixmap(QRectF(sx[i] - radius, sy[i] - radius, 2 * radius, 2 * radius), sprite, QRectF(sprite.rect()));
        }
        p.setOpacity(1);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }
    for (int k = n_ - 1; k >= 0; --k) {
        const int i = order_[k];
        if (!visible(i)) continue;
        const QColor c = colourOf(i);
        const double alpha = lit[i] ? 1.0 : 0.2;
        const QPointF at(sx[i], sy[i]);
        if (theme_.glossy && rs[i] > 2.4) {
            const QPixmap &sprite = orb(c);
            p.setOpacity(alpha);
            p.drawPixmap(QRectF(at.x() - rs[i], at.y() - rs[i], 2 * rs[i], 2 * rs[i]), sprite, QRectF(sprite.rect()));
            p.setOpacity(1);
        } else {
            p.setBrush(faded(c, alpha));
            p.drawEllipse(at, rs[i], rs[i]);
        }
    }
    p.setBrush(Qt::NoBrush);
    for (int page : {selected_, hover_, mode_ == Mode::Orbit ? focus_ : -1}) {
        if (page < 0) continue;
        p.setPen(QPen(theme_.text, 1.6));
        p.drawEllipse(QPointF(sx[page], sy[page]), rs[page] + 3.5, rs[page] + 3.5);
    }

    // Names. Some are owed (the active page, an orbit's focus); the rest are offered
    // in order of links, as many as the zoom allows, and one that would cover another
    // is left out.
    const QFont plainFont = font();
    QFont strongFont = plainFont;
    strongFont.setBold(true);
    const QFontMetricsF plainMetrics(plainFont), strongMetrics(strongFont);
    QVector<QRectF> taken;
    auto name = [&](int i, bool owed, bool strong) {
        const QFontMetricsF &metrics = strong ? strongMetrics : plainMetrics;
        const QString &title = pages_[i].title;
        QRectF box(sx[i] + rs[i] + 5, sy[i] - metrics.height() / 2, metrics.horizontalAdvance(title) + 8, metrics.height());
        if (box.right() > w - 2) box.moveRight(sx[i] - rs[i] - 5);
        if (!owed)
            for (const QRectF &other : taken)
                if (other.intersects(box)) return;
        taken.append(box);
        p.setPen(Qt::NoPen);
        p.setBrush(faded(theme_.surface, 0.78));
        p.drawRoundedRect(box, 4, 4);
        p.setFont(strong ? strongFont : plainFont);
        p.setPen(strong ? theme_.heading : theme_.text);
        p.drawText(box.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, title);
    };
    if (mode_ == Mode::Atlas) {
        QFont islandFont = strongFont;
        islandFont.setPointSizeF(plainFont.pointSizeF() * 1.12);
        const QFontMetricsF metrics(islandFont);
        p.setFont(islandFont);
        for (size_t k = 0; k < islands_.size(); ++k) {
            const Island &island = islands_[k];
            const QPointF c = toScreen(island.x, island.y);
            const QString text = (int(k) == unlinked_ ? QStringLiteral("No links") : pages_[island.hub].title) + QStringLiteral("  ·  %1").arg(island.size);
            QRectF box(0, 0, metrics.horizontalAdvance(text) + 10, metrics.height());
            box.moveCenter(QPointF(c.x(), c.y() - island.r * scale_ - metrics.height() / 2 - 3));
            if (!box.intersects(QRectF(0, 0, w, h))) continue;
            taken.append(box);
            p.setPen(Qt::NoPen);
            p.setBrush(faded(theme_.surface, 0.7));
            p.drawRoundedRect(box, 4, 4);
            p.setPen(dark ? island.colour.lighter(125) : island.colour.darker(125));
            p.drawText(box, Qt::AlignCenter, text);
        }
    }
    auto isHubOfIsland = [&](int i) { return mode_ == Mode::Atlas && islands_[island_[i]].hub == i; };
    if (act >= 0) {
        name(act, true, true);
        for (int k = 0; k < n_; ++k)  // its links, most linked first
            if (order_[k] != act && lit[order_[k]] && visible(order_[k]) && !(mode_ == Mode::Orbit && depth_[order_[k]] == 1 && order_[k] != focus_ && scale_ > 0.5))
                name(order_[k], false, false);
    }
    if (tie >= 0) {
        name(ties_[tie].a, true, true);
        name(ties_[tie].b, true, true);
    }
    if (mode_ == Mode::Orbit) {
        if (focus_ != act) name(focus_, true, true);
        // The first ring's names are written outward along the spokes, every one
        // while there is room between them and every second or third when not.
        if (scale_ > 0.5) {
            int count = 0;
            for (int i = 0; i < n_; ++i) count += depth_[i] == 1;
            const double room = count ? 2 * pi * ring_[0] * scale_ / count : 0;
            const int every = std::max(1, int(std::ceil(plainMetrics.height() * 0.9 / std::max(room, 0.01))));
            p.setFont(plainFont);
            for (int i = 0; i < n_; ++i) {
                if (depth_[i] != 1 || !visible(i)) continue;
                const int slot = int(std::lround((angle_[i] + pi / 2) / (2 * pi) * count));
                if (slot % every != 0 && i != act) continue;
                const QString text = plainMetrics.elidedText(pages_[i].title, Qt::ElideRight, 150);
                const bool flip = std::cos(angle_[i]) < 0;  // on the left the text reads inward, upright
                p.save();
                p.translate(sx[i], sy[i]);
                p.rotate(angle_[i] * 180 / pi + (flip ? 180 : 0));
                p.setPen(faded(theme_.text, lit[i] ? 1.0 : 0.3));
                const double th = plainMetrics.height();
                if (flip) p.drawText(QRectF(-rs[i] - 6 - 160, -th / 2, 160, th), Qt::AlignRight | Qt::AlignVCenter, text);
                else p.drawText(QRectF(rs[i] + 6, -th / 2, 160, th), Qt::AlignLeft | Qt::AlignVCenter, text);
                p.restore();
            }
        }
    }
    if (act < 0 && tie < 0) {
        const int allowance = std::clamp(int(18 * scale_ * scale_), 8, 600);
        for (int k = 0; k < n_ && k < allowance; ++k) {
            const int i = order_[k];
            if (!visible(i) || isHubOfIsland(i) || (mode_ == Mode::Orbit && depth_[i] <= 1)) continue;
            name(i, false, k < 6);
        }
    }
    paintMs_ = paintMs_ * 0.9 + timer.nsecsElapsed() / 1e6 * 0.1;
}

void GraphCanvas::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::MiddleButton) {
        if (const int page = pageAt(event->position()); page >= 0) emit pageMiddleClicked(page);
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    press_ = last_ = event->position();
    dragged_ = false;
    pressPage_ = pageAt(press_);
    if (pressPage_ >= 0 && (mode_ == Mode::Constellation || mode_ == Mode::Atlas)) {
        dragPage_ = pressPage_;
    } else if (mode_ == Mode::Atlas && pressPage_ < 0 && islandAt(toWorld(press_)) >= 0) {
        dragIsland_ = islandAt(toWorld(press_));
    } else {
        panning_ = true;
    }
}

void GraphCanvas::mouseMoveEvent(QMouseEvent *event) {
    const QPointF at = event->position();
    if (!(event->buttons() & Qt::LeftButton)) {
        const int over = pageAt(at);
        if (over != hover_) {
            hover_ = over;
            setCursor(over >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
            emit pageHovered(over);
            kick();
            update();
        }
        return;
    }
    const QPointF delta = at - last_;
    last_ = at;
    if (!dragged_ && (at - press_).manhattanLength() > 4) {
        dragged_ = true;
        if (dragPage_ >= 0 && mode_ == Mode::Constellation) heatAim_ = 0.3;  // warm while a page is carried
        // Carrying something takes the view in hand: it must not re-fit under the pointer.
        if (dragPage_ >= 0 || dragIsland_ >= 0) {
            viewTouched_ = true;
            framing_ = false;
        }
    }
    if (!dragged_) return;
    if (dragPage_ >= 0) {
        const QPointF world = toWorld(at);
        x_[dragPage_] = tx_[dragPage_] = float(world.x());
        y_[dragPage_] = ty_[dragPage_] = float(world.y());
        vx_[dragPage_] = vy_[dragPage_] = 0;
        kick();
    } else if (dragIsland_ >= 0) {
        const QPointF move = delta / scale_;
        islands_[dragIsland_].x += float(move.x());
        islands_[dragIsland_].y += float(move.y());
        for (int i = 0; i < n_; ++i)
            if (island_[i] == dragIsland_) {
                x_[i] += float(move.x());
                tx_[i] += float(move.x());
                y_[i] += float(move.y());
                ty_[i] += float(move.y());
            }
        islandsHot_ = 40;
        kick();
    } else if (panning_) {
        centre_ -= delta / scale_;
        viewTouched_ = true;
        zooming_ = framing_ = false;
        emit viewMoved();
    }
    update();
}

void GraphCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    if (afterDoubleClick_) {
        afterDoubleClick_ = false;
        return;
    }
    if (!dragged_) {  // a click: on a page, else on a tie, else on nothing
        const int tie = pressPage_ < 0 ? tieAt(event->position()) : -1;
        if (pressPage_ >= 0) {
            selectPage(pressPage_);
            emit pageSelected(selected_);
        } else if (tie >= 0) {
            selectTie(tie);
            emit tieSelected(tie);
        } else {
            selected_ = selectedTie_ = -1;
            emit pageSelected(-1);
        }
    }
    if (dragPage_ >= 0 && mode_ == Mode::Constellation) heatAim_ = 0;
    if (dragIsland_ >= 0) islandsHot_ = 40;
    dragPage_ = dragIsland_ = pressPage_ = -1;
    panning_ = false;
    kick();
    update();
}

void GraphCanvas::mouseDoubleClickEvent(QMouseEvent *event) {
    const int page = pageAt(event->position());
    if (page < 0) return;
    afterDoubleClick_ = true;
    emit pageActivated(page);
}

void GraphCanvas::wheelEvent(QWheelEvent *event) {
    if (!zooming_) scaleAim_ = scale_;
    anchorScreen_ = event->position();
    anchorWorld_ = toWorld(anchorScreen_);
    scaleAim_ = std::clamp(scaleAim_ * std::pow(1.0016, event->angleDelta().y()), 0.04, 8.0);
    zooming_ = true;
    framing_ = false;
    viewTouched_ = true;
    kick();
    emit viewMoved();
    event->accept();
}

void GraphCanvas::leaveEvent(QEvent *) {
    if (hover_ < 0) return;
    hover_ = -1;
    emit pageHovered(-1);
    update();
}

void GraphCanvas::resizeEvent(QResizeEvent *) {
    if (!viewTouched_) frame(true);
}

// Hidden under the pointer, no leave may follow: the page must not stay lit, with the
// timer running for it, behind another tab.
void GraphCanvas::hideEvent(QHideEvent *) {
    hover_ = -1;
    dragPage_ = dragIsland_ = pressPage_ = -1;
    panning_ = afterDoubleClick_ = false;
}
