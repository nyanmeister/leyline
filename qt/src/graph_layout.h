// A fixed, deterministic overview layout. No simulation runs while idle.
#pragma once
#include <QPointF>
#include <QVector>
#include <utility>

QVector<QPointF> graphLayout(int nodes, const QVector<std::pair<int, int>> &edges);
