#include "assets.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMimeData>
#include <QRegularExpression>
#include <QUrl>

namespace {
const QStringList &imageSuffixes() {
    static const QStringList suffixes{"png", "jpg", "jpeg", "gif", "webp", "bmp", "svg", "avif", "jxl"};
    return suffixes;
}

QStringList localImageFiles(const QMimeData *mime) {
    QStringList files;
    if (!mime->hasUrls()) return files;
    for (const QUrl &url : mime->urls()) {
        if (!url.isLocalFile()) continue;
        const QFileInfo file(url.toLocalFile());
        if (file.isFile() && imageSuffixes().contains(file.suffix().toLower())) files << file.filePath();
    }
    return files;
}

// <stem>_<sha256 of the bytes>.<ext>. Writes the file unless it is already there
// with the same size (the same bytes, then: a 256-bit collision is not a case);
// a same-named file of another size gets a counter, which should never happen.
QString store(const QDir &assets, const QString &stem, const QByteArray &bytes, const QString &suffix,
              QString *error) {
    const QString hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    // An asset Logseq stored under its own name (image_<ms>_<n>.png) is not found by
    // the hash name, so a re-paste of it would make a second copy (asked 2026-10-30:
    // "first-line defense against duplication"). Same bytes anywhere in assets, by
    // size first and then the hash, means the existing file is the link: nothing to
    // run at import, no symlinks for rsync or Logseq to meet.
    for (const QFileInfo &other : assets.entryInfoList(QDir::Files)) {
        if (other.size() != bytes.size() || other.suffix().compare(suffix, Qt::CaseInsensitive) != 0) continue;
        QFile file(other.filePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        if (QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex() == hash) return other.fileName();
    }
    for (int n = 0;; ++n) {
        const QString name = n ? QString("%1_%2_%3.%4").arg(stem, hash).arg(n).arg(suffix)
                               : QString("%1_%2.%3").arg(stem, hash, suffix);
        const QFileInfo existing(assets.filePath(name));
        if (existing.exists()) {
            if (existing.size() == bytes.size()) return name;  // the same image, pasted again
            continue;
        }
        QFile file(assets.filePath(name));
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(bytes) != bytes.size()) {
            *error = QStringLiteral("Could not write %1 into assets").arg(name);
            return {};
        }
        return name;
    }
}

QString safeStem(QString stem) {
    static const QRegularExpression unsafe("[^A-Za-z0-9._-]+");
    stem.replace(unsafe, "_");
    while (stem.startsWith('_') || stem.startsWith('.')) stem.remove(0, 1);
    while (stem.endsWith('_')) stem.chop(1);
    return stem.isEmpty() ? QStringLiteral("image") : stem;
}

// The first <img src> in a browser's HTML copy, when it names a web address.
QString originFromHtml(const QString &html) {
    static const QRegularExpression src("<img[^>]*\\bsrc=[\"']([^\"']+)[\"']",
                                        QRegularExpression::CaseInsensitiveOption);
    const QString url = src.match(html).captured(1);
    return url.startsWith("http://") || url.startsWith("https://") ? url : QString();
}

QString link(const QString &alt, const QString &name, const QString &title) {
    QString markdown = "![" + alt + "](../assets/" + name;
    if (!title.isEmpty()) markdown += " \"" + title + "\"";
    return markdown + ")";
}
}  // namespace

bool hasPastableImage(const QMimeData *mime) {
    return mime && (mime->hasFormat("image/png") || mime->hasImage() || !localImageFiles(mime).isEmpty());
}

PastedImages storePastedImages(const QString &root, const QMimeData *mime) {
    PastedImages out;
    if (!mime) return out;
    const QDir assets(QDir(root).filePath("assets"));
    if (!assets.exists() && !QDir(root).mkpath("assets")) {
        out.error = QStringLiteral("Could not create the assets folder");
        return out;
    }
    QStringList links;
    const QStringList files = localImageFiles(mime);
    if (!files.isEmpty()) {
        for (const QString &path : files) {
            const QFileInfo file(path);
            QFile source(path);
            if (!source.open(QIODevice::ReadOnly)) {
                out.error = QStringLiteral("Could not read %1").arg(file.fileName());
                return out;
            }
            const QString name =
                store(assets, safeStem(file.completeBaseName()), source.readAll(), file.suffix().toLower(), &out.error);
            if (name.isEmpty()) return out;
            links << link(file.fileName(), name, QString());
        }
    } else {
        QByteArray bytes;
        if (mime->hasFormat("image/png")) bytes = mime->data("image/png");  // as copied: no decode, no re-encode
        if (bytes.isEmpty() && mime->hasImage()) {
            const QImage image = qvariant_cast<QImage>(mime->imageData());
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            if (!image.isNull()) image.save(&buffer, "PNG");
        }
        if (bytes.isEmpty()) {
            out.error = QStringLiteral("The clipboard has no image");
            return out;
        }
        const QString origin = mime->hasHtml() ? originFromHtml(mime->html()) : QString();
        QString stem = QStringLiteral("image"), alt = QStringLiteral("image.png");
        if (!origin.isEmpty()) {
            const QFileInfo named(QUrl(origin).path());
            if (!named.completeBaseName().isEmpty()) {
                stem = safeStem(named.completeBaseName());
                alt = named.fileName();
            }
        }
        const QString name = store(assets, stem, bytes, QStringLiteral("png"), &out.error);
        if (name.isEmpty()) return out;
        links << link(alt, name, origin);
    }
    out.markdown = links.join('\n');
    return out;
}

QString remoteImageUrl(const QMimeData *mime) {
    if (!mime || hasPastableImage(mime)) return {};  // real image data takes the other path
    QString text;
    if (mime->hasUrls()) {
        const auto urls = mime->urls();
        if (urls.size() == 1) text = urls.first().toString();
    }
    if (text.isEmpty() && mime->hasText()) text = mime->text().trimmed();
    static const QRegularExpression whitespace("\\s");
    if (text.isEmpty() || text.contains(whitespace)) return {};  // a single URL, not prose
    const QUrl url(text);
    if (url.scheme() != "http" && url.scheme() != "https") return {};
    const QString suffix = QFileInfo(url.path()).suffix().toLower();
    return imageSuffixes().contains(suffix) ? text : QString();
}

QString imageSuffixForContentType(const QString &contentType) {
    const QString sub = contentType.section(';', 0, 0).trimmed().toLower();
    if (!sub.startsWith("image/")) return {};
    const QString ext = sub.mid(6);
    if (ext == "jpeg") return QStringLiteral("jpg");
    if (ext == "svg+xml") return QStringLiteral("svg");
    return imageSuffixes().contains(ext) ? ext : QString();
}

PastedImages storeDownloadedImage(const QString &root, const QByteArray &bytes,
                                  const QString &stem, const QString &suffix) {
    PastedImages out;
    if (bytes.isEmpty()) {
        out.error = QStringLiteral("The downloaded image was empty");
        return out;
    }
    const QDir assets(QDir(root).filePath("assets"));
    if (!assets.exists() && !QDir(root).mkpath("assets")) {
        out.error = QStringLiteral("Could not create the assets folder");
        return out;
    }
    const QString name = store(assets, safeStem(stem), bytes, suffix, &out.error);
    if (name.isEmpty()) return out;
    out.markdown = link(QString(), name, QString());  // provenance goes to the block's source:: property
    return out;
}
