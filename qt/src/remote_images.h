#pragma once
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPair>
#include <QQueue>
#include <QSet>
#include <QString>

// Immutable originals keyed by source URL, downloaded only when a row is built.
class RemoteImages : public QObject {
    Q_OBJECT
public:
    explicit RemoteImages(QObject *parent = nullptr);
    QString localPath(const QString &source);
    QString root() const { return root_; }
signals:
    void available(const QString &source);
private:
    void pump();
    QString root_;
    QNetworkAccessManager network_;
    QHash<QString, QString> paths_;
    QSet<QString> pending_, failed_;
    QQueue<QPair<QString, QString>> waiting_;  // source, URL digest
    int active_ = 0;
};
