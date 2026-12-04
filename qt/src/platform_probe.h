// The two native calls leyline-qt --probe needs, kept away from graph_setup.cpp:
// windows.h defines `small` as `char` and that file has a QFont called small
// (found 2026-11-01 when the first --probe build failed on MSVC).
#pragma once
#include <QString>
#include <QStringList>

// Attribute flags worth naming for a folder (reparse point, Files On-Demand recall,
// read-only, EFS); empty where the platform has none to report.
QStringList nativeFolderFlags(const QString &nativePath);
// Rename `from` over `to`, replacing it, the way a save does (MoveFileEx REPLACE_EXISTING
// on Windows, rename(2) elsewhere). Empty on success, else the error.
QString renameOverNative(const QString &from, const QString &to);
