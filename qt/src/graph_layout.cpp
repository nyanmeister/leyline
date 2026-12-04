#include "graph_layout.h"
#include <algorithm>
#include <cmath>

QVector<QPointF> graphLayout(int nodes, const QVector<std::pair<int, int>> &edges) {
    QVector<QPointF> points(nodes), force(nodes);
    for (int i = 0; i < nodes; ++i) {
        const qreal angle = i * 2.399963229728653;
        const qreal radius = 45 * std::sqrt(i + 1.);
        points[i] = {radius * std::cos(angle), radius * std::sin(angle)};
    }
    // Exact repulsion for small graphs. Larger graphs use a rotating sample
    // and fewer iterations, keeping work proportional to nodes plus edges.
    const int samples = nodes <= 400 ? nodes : 48;
    const int rounds = std::clamp(6000000 / std::max(1, nodes * samples), 8, 100);
    for (int round = 0; round < rounds; ++round) {
        std::fill(force.begin(), force.end(), QPointF());
        for (int i = 0; i < nodes; ++i) {
            for (int k = 0; k < samples; ++k) {
                const int j = nodes <= 400 ? k : int((qint64(k) * nodes / samples + round * 17) % nodes);
                if (i == j)
                    continue;
                const QPointF delta = points[i] - points[j];
                const qreal distance = std::max(1., std::hypot(delta.x(), delta.y()));
                force[i] += delta * (1800. * nodes / samples / (distance * distance * distance));
            }
            force[i] -= points[i] * .002;
        }
        for (auto [a, b] : edges) {
            const QPointF delta = points[b] - points[a];
            const qreal distance = std::max(1., std::hypot(delta.x(), delta.y()));
            const QPointF pull = delta * ((distance - 85) * .016 / distance);
            force[a] += pull;
            force[b] -= pull;
        }
        for (int i = 0; i < nodes; ++i) {
            const qreal magnitude = std::hypot(force[i].x(), force[i].y());
            points[i] += force[i] * (magnitude > 10 ? 10 / magnitude : 1);
        }
    }
    // Free-floating isolates otherwise dominate Fit while the useful network
    // shrinks into the middle. Give them an orderly row below the network.
    QVector<bool> linked(nodes, false);
    for (auto [a, b] : edges)
        linked[a] = linked[b] = true;
    qreal left = 0, right = 0, bottom = 0;
    bool first = true;
    for (int i = 0; i < nodes; ++i)
        if (linked[i]) {
            left = first ? points[i].x() : std::min(left, points[i].x());
            right = first ? points[i].x() : std::max(right, points[i].x());
            bottom = first ? points[i].y() : std::max(bottom, points[i].y());
            first = false;
        }
    const int columns = std::max(1, int(std::max(500., right - left) / 90));
    int isolate = 0;
    for (int i = 0; i < nodes; ++i)
        if (!linked[i]) {
            points[i] = {left + (isolate % columns) * 90, bottom + 100 + (isolate / columns) * 75};
            ++isolate;
        }
    return points;
}
