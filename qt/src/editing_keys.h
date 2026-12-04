#pragma once
#include <QKeyEvent>

// Both familiar redo bindings work independently of the desktop's standard-key
// list. Reading and editing surfaces must make the same decision.
inline bool isRedoKey(const QKeyEvent *key) {
    return key->matches(QKeySequence::Redo) ||
           (key->key() == Qt::Key_Y && key->modifiers() == Qt::ControlModifier) ||
           (key->key() == Qt::Key_Z &&
            key->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier));
}
