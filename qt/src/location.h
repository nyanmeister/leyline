// Small view values survive tab switches; visible panes own the widgets.
#pragma once
#include <QPointF>
#include <QString>

struct GraphState {
    bool journals = false;
    QString selected;
    qreal zoom = 1;
    QPointF center;
    bool positioned = false;
    bool indexVisible = true;
    QString filter;
    int sort = 0;
    int indexWidth = 240;
    int layout = -1;  // the whole-graph map's layout (GraphCanvas::Mode); -1 is the one used last
};

struct Location {
    // Stored in the local library: keep these discriminants stable.
    enum Kind {
        PageView = 0,
        Journals = 1,
        Search = 2,
        BlockRefs = 3,
        Graph = 4,
        Recent = 5,
        Pinned = 6,
        EmptyPage = 7
    } kind = PageView;
    QString key, focus;
    int scroll = 0;
    int rightScroll = 0;
    GraphState graph, rightGraph;
};
