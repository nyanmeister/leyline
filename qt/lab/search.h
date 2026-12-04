// Lab round 2 (asked 2026-10-21): whole-graph text search. Where do results
// live and when do they appear? Three panes over the same page, one matcher.
#pragma once
#include <QFont>
#include <QString>

struct Theme;
class QWidget;

// The lab window for the search round, or nullptr with `error` set.
QWidget *searchLabWindow(const QString &blocksPath, const QFont &font, const Theme &theme, QString *error);
