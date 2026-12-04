#include "remote_images.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <memory>

namespace {
constexpr qint64 maxBytes = 32 * 1024 * 1024;
constexpr qint64 maxPixels = 100'000'000;

bool remoteUrl(const QUrl &url) {
    return (url.scheme() == "http" || url.scheme() == "https") && !url.host().isEmpty();
}

QByteArray imageFormat(const QByteArray &bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    QSize size = reader.size();
    if (!size.isValid() || size.width() > 16384 || size.height() > 16384 ||
        qint64(size.width()) * size.height() > maxPixels) return {};
    QByteArray format = reader.format().toLower();
    reader.setScaledSize(size.scaled(640, 420, Qt::KeepAspectRatio));
    if (reader.read().isNull()) return {};
    if (format == "jpeg") format = "jpg";
    for (char c : format)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return {};
    return format.size() >= 2 && format.size() <= 8 ? format : QByteArray{};
}
}

RemoteImages::RemoteImages(QObject *parent) : QObject(parent), network_(this) {
    QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (data.isEmpty()) return;
    QString directory = QDir(data).filePath("leyline/remote-images");
    if (QDir().mkpath(directory)) root_ = QFileInfo(directory).canonicalFilePath();
}

QString RemoteImages::localPath(const QString &source) {
    QUrl url(source);
    if (root_.isEmpty() || !remoteUrl(url)) return {};
    if (auto found = paths_.constFind(source); found != paths_.cend()) return *found;

    // The digest names a URL, not image contents. Keep the first valid download.
    QString key = QString::fromLatin1(QCryptographicHash::hash(
        url.toEncoded(QUrl::RemoveFragment), QCryptographicHash::Sha256).toHex());
    QDir dir(root_);
    QStringList files = dir.entryList({key + ".*"}, QDir::Files | QDir::NoSymLinks);
    for (const QString &name : files) {
        QString path = QFileInfo(dir.filePath(name)).canonicalFilePath();
        if (QFileInfo(path).canonicalPath() == root_) {
            paths_.insert(source, path);
            return path;
        }
    }
    paths_.insert(source, {});
    if (!pending_.contains(source) && !failed_.contains(source)) {
        pending_.insert(source);
        waiting_.enqueue({source, key});
        pump();
    }
    return {};
}

void RemoteImages::pump() {
    while (active_ < 4 && !waiting_.isEmpty()) {
        auto [source, key] = waiting_.dequeue();
        QUrl url(source);
        url.setFragment({});
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setMaximumRedirectsAllowed(5);
        request.setTransferTimeout(15000);
        QNetworkReply *reply = network_.get(request);
        ++active_;
        auto bytes = std::make_shared<QByteArray>();
        connect(reply, &QIODevice::readyRead, this, [reply, bytes] {
            bytes->append(reply->readAll());
            if (bytes->size() > maxBytes) reply->abort();
        });
        QTimer::singleShot(30000, reply, [reply] {
            if (reply->isRunning()) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, source, key, reply, bytes] {
            bytes->append(reply->readAll());
            bool saved = false;
            if (reply->error() == QNetworkReply::NoError && bytes->size() <= maxBytes &&
                remoteUrl(reply->url())) {
                QByteArray format = imageFormat(*bytes);
                if (!format.isEmpty()) {
                    QString path = QDir(root_).filePath(key + "." + QString::fromLatin1(format));
                    QSaveFile file(path);
                    if (file.open(QIODevice::WriteOnly) && file.write(*bytes) == bytes->size() &&
                        file.commit()) {
                        paths_.insert(source, path);
                        saved = true;
                    }
                }
            }
            pending_.remove(source);
            if (saved) emit available(source); else failed_.insert(source);
            --active_;
            reply->deleteLater();
            pump();
        });
    }
}
