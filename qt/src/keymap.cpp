#include "keymap.h"
#include "settings.h"

const QVector<KeyAction> &keyActions() {
    static const QVector<KeyAction> actions = {
        {"search", "Search every page", "Ctrl+K"},
        {"find", "Find in this page", "Ctrl+F"},
        {"findNext", "Find next", "F3"},
        {"findPrevious", "Find previous", "Shift+F3"},
        {"journals", "Journals", "Ctrl+J"},
        {"graph", "Page graph", "Ctrl+G"},
        {"newPage", "New page", "Ctrl+N"},
        {"newTab", "New tab on the journals", "Ctrl+T"},
        {"closeTab", "Close this tab", "Ctrl+W"},
        {"reopenTab", "Reopen the last closed tab", "Ctrl+Shift+T"},
        {"back", "History back", "Alt+Left"},
        {"forward", "History forward", "Alt+Right"},
        {"sidebar", "Show or hide the page list", "Ctrl+B"},
        {"reload", "Reload the source files", "Ctrl+R"},
        {"options", "Options", "Ctrl+,"},
        {"quit", "Quit", "Ctrl+Q"},
    };
    return actions;
}

QKeySequence keyFor(const Settings &settings, const QString &id) {
    const auto it = settings.keys.constFind(id);
    if (it != settings.keys.constEnd()) return QKeySequence(it.value(), QKeySequence::PortableText);
    for (const KeyAction &a : keyActions())
        if (id == QLatin1String(a.id)) return QKeySequence(QLatin1String(a.defaultKey), QKeySequence::PortableText);
    return {};
}

QString keyOwner(const Settings &settings, const QKeySequence &key, const QString &except) {
    if (key.isEmpty()) return {};
    for (const KeyAction &a : keyActions()) {
        const QString id = QLatin1String(a.id);
        if (id != except && keyFor(settings, id) == key) return id;
    }
    return {};
}
