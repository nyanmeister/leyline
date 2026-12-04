// The window's rebindable keys (asked 2026-10-30; mockup C on 2026-11-01: a Keys tab in
// Options). One table of actions with their default keys; the Window builds its shortcuts
// from it and Settings carries the user's changes as keys/<id> (absent = default, empty =
// unbound). The editor's own keys (Enter, Tab, Ctrl+Z, Esc) are not here: they are what
// the editor is, not a binding.
#pragma once
#include <QKeySequence>
#include <QString>
#include <QVector>
struct Settings;

struct KeyAction {
    const char *id;
    const char *title;
    const char *defaultKey;  // QKeySequence portable text
};

const QVector<KeyAction> &keyActions();
// The key for an action under these settings: the user's, else the default. Empty = unbound.
QKeySequence keyFor(const Settings &settings, const QString &id);
// The id of the action already holding `key` under these settings, or empty.
QString keyOwner(const Settings &settings, const QKeySequence &key, const QString &except = {});
