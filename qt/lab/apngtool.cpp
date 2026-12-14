// leyline-apngtool: assemble, inspect, unpack and time animated sidebar art
// (docs/themes.md, "A picture that moves"). It uses the shell's own reader and player
// (src/apng.*), so what it reports is what the program does. Not installed.
//
//   apngtool info FILE                 frames, where each goes, how long, how it blends
//   apngtool join OUT BASE MANIFEST    BASE is frame 0, whole; MANIFEST's first line is its
//                                      time in ms, then "file x y ms" per frame, each blended
//                                      over frame 0 and taken away again when its time is up
//   apngtool frames FILE DIR           one play, composed, as DIR/f-000.png ... and DIR/delays
//   apngtool bench FILE [plays]        decode and compose timings; any format Qt animates
#include "apng.h"
#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImageReader>
#include <QTextStream>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cstdio>

static QTextStream out(stdout);

static QByteArray slurp(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        fprintf(stderr, "cannot read %s\n", qPrintable(path));
        exit(2);
    }
    return f.readAll();
}

static quint32 crc(const QByteArray &bytes) {
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 n = 0; n < 256; ++n) {
            quint32 c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    quint32 c = 0xffffffffu;
    for (const char byte : bytes) c = table[(c ^ quint8(byte)) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

static QByteArray be(quint32 v) {
    QByteArray b(4, Qt::Uninitialized);
    qToBigEndian<quint32>(v, b.data());
    return b;
}

static QByteArray chunk(const char *name, const QByteArray &data) {
    const QByteArray body = QByteArray(name, 4) + data;
    return be(quint32(data.size())) + body + be(crc(body));
}

// A picture as Qt's PNG writer encodes it, RGBA, eight bits: every frame of one file
// must share the still's pixel format, and this is how they are made to.
static QByteArray encode(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.convertToFormat(QImage::Format_RGBA8888).save(&buffer, "PNG", 0);
    return bytes;
}

// The IDAT data of an encoded picture, joined.
static QByteArray pictureData(const QByteArray &png) {
    QByteArray data;
    for (qsizetype at = 8; at + 12 <= png.size();) {
        const quint32 length = qFromBigEndian<quint32>(png.constData() + at);
        if (png.mid(at + 4, 4) == "IDAT") data += png.mid(at + 8, length);
        at += 12 + length;
    }
    return data;
}

static QByteArray control(quint32 sequence, const QRect &rect, int ms, int after, int blend) {
    QByteArray c = be(sequence) + be(rect.width()) + be(rect.height()) + be(rect.x()) + be(rect.y());
    QByteArray rest(6, 0);
    qToBigEndian<quint16>(quint16(ms), rest.data());
    qToBigEndian<quint16>(1000, rest.data() + 2);
    rest[4] = char(after);
    rest[5] = char(blend);
    return chunk("fcTL", c + rest);
}

static int join(const QString &target, const QString &basePath, const QString &manifestPath) {
    const QImage base(basePath);
    if (base.isNull()) return fprintf(stderr, "cannot read %s\n", qPrintable(basePath)), 2;
    const QList<QByteArray> lines = slurp(manifestPath).split('\n');
    const QDir dir = QFileInfo(manifestPath).dir();
    struct Patch { QImage image; QRect rect; int ms; };
    QList<Patch> patches;
    for (const QByteArray &line : lines.mid(1)) {
        const QList<QByteArray> f = line.simplified().split(' ');
        if (f.size() != 4) continue;
        Patch p{QImage(dir.filePath(f[0])), {}, f[3].toInt()};
        if (p.image.isNull()) return fprintf(stderr, "cannot read %s\n", f[0].constData()), 2;
        p.rect = QRect(QPoint(f[1].toInt(), f[2].toInt()), p.image.size());
        if (!base.rect().contains(p.rect)) return fprintf(stderr, "%s lies outside the picture\n", f[0].constData()), 2;
        patches.append(p);
    }
    const QByteArray still = encode(base);
    QByteArray file = still.left(8 + 25);  // signature and IHDR
    quint32 sequence = 0;
    file += chunk("acTL", be(quint32(patches.size() + 1)) + be(0));
    file += control(sequence++, base.rect(), lines.value(0).trimmed().toInt(), 0, 0);
    file += chunk("IDAT", pictureData(still));
    for (const Patch &p : patches) {
        file += control(sequence++, p.rect, p.ms, 2, 1);
        file += chunk("fdAT", be(sequence++) + pictureData(encode(p.image)));
    }
    file += chunk("IEND", {});
    QFile f(target);
    if (!f.open(QIODevice::WriteOnly) || f.write(file) != file.size()) return fprintf(stderr, "cannot write %s\n", qPrintable(target)), 2;
    out << target << ": " << patches.size() + 1 << " frames, " << file.size() << " bytes\n";
    return 0;
}

static int info(const QString &path) {
    QString problem;
    const QByteArray bytes = slurp(path);
    const Apng a = readApng(bytes, &problem);
    if (!problem.isEmpty()) return out << "fault: " << problem << "\n", 1;
    if (a.frames.isEmpty()) return out << "a still picture\n", 0;
    const char *after[] = {"stays", "emptied", "reverts"};
    qint64 area = 0, ms = 0;
    out << bytes.size() << " bytes, " << a.size.width() << "x" << a.size.height() << ", " << a.frames.size() << " frames, plays " << a.plays
        << (a.stillIsFirst ? ", the still is frame 0\n" : ", the still is not a frame\n");
    for (int i = 0; i < a.frames.size(); ++i) {
        const ApngFrame &f = a.frames[i];
        area += qint64(f.rect.width()) * f.rect.height();
        ms += f.ms;
        out << QString("%1  %2x%3+%4+%5  %6 ms  %7  %8  %9 bytes\n").arg(i, 3).arg(f.rect.width()).arg(f.rect.height()).arg(f.rect.x()).arg(f.rect.y())
                   .arg(f.ms).arg(f.over ? "over" : "replace", after[f.after]).arg(f.png.size());
    }
    out << "one play: " << ms << " ms, " << area << " pixels decoded, " << (ms ? area * 1000 / ms : 0) << " pixels a second\n";
    return 0;
}

static int frames(const QString &path, const QString &dirPath) {
    QString problem;
    const Apng a = readApng(slurp(path), &problem);
    if (a.frames.isEmpty()) return fprintf(stderr, "no animation: %s\n", qPrintable(problem)), 1;
    QDir().mkpath(dirPath);
    ApngPlayer player;
    player.set(QImage(path), a);
    QFile delays(QDir(dirPath).filePath("delays"));
    if (!delays.open(QIODevice::WriteOnly)) return 2;
    for (int i = 0; i < a.frames.size(); ++i) {
        if (player.frame() != i) player.step();
        player.picture().save(QDir(dirPath).filePath(QString("f-%1.png").arg(i, 3, 10, QChar('0'))));
        delays.write(QByteArray::number(player.wait()) + "\n");
        if (i + 1 < a.frames.size()) player.step();
    }
    return 0;
}

static void report(const char *what, QList<qint64> ns) {
    if (ns.isEmpty()) return;
    std::sort(ns.begin(), ns.end());
    qint64 sum = 0;
    for (qint64 v : ns) sum += v;
    out << QString("%1: mean %2 ms, median %3 ms, worst %4 ms over %5\n").arg(what, -34).arg(sum / double(ns.size()) / 1e6, 0, 'f', 3)
               .arg(ns[ns.size() / 2] / 1e6, 0, 'f', 3).arg(ns.last() / 1e6, 0, 'f', 3).arg(ns.size());
}

static int bench(const QString &path, int plays) {
    const QByteArray bytes = slurp(path);
    QElapsedTimer clock;
    out << path << ": " << bytes.size() << " bytes\n";
    QString problem;
    clock.start();
    const Apng a = readApng(bytes, &problem);
    const qint64 parse = clock.nsecsElapsed();
    if (!a.frames.isEmpty()) {
        clock.restart();
        const QImage still = QImage::fromData(bytes, "PNG");
        const qint64 stillNs = clock.nsecsElapsed();
        out << QString("read the frames out of the file: %1 ms; decode the still: %2 ms\n").arg(parse / 1e6, 0, 'f', 3).arg(stillNs / 1e6, 0, 'f', 3);
        ApngPlayer player;
        player.set(still, a);
        QList<qint64> steps;
        qint64 changed = 0, shown = 0;
        for (int i = 0; i < plays * a.frames.size(); ++i) {
            shown += player.wait();
            clock.restart();
            const QRect rect = player.step().boundingRect();
            steps << clock.nsecsElapsed();
            changed += qint64(rect.width()) * rect.height();
        }
        report("a step (decode and compose)", steps);
        qint64 sum = 0, held = 0, decoded = 0;
        for (qint64 v : steps) sum += v;
        for (const ApngFrame &f : a.frames) {
            held += f.png.size();
            decoded += qint64(f.rect.width()) * f.rect.height() * 4;
        }
        out << QString("busy %1% of one core while playing (steps only, no painting)\n").arg(100.0 * sum / 1e6 / shown, 0, 'f', 3);
        out << QString("changed per step: %1 pixels of %2\n").arg(changed / steps.size()).arg(a.size.width() * a.size.height());
        out << QString("held while playing: the picture %1 KiB + frames as files %2 KiB; frames decoded and kept would be %3 KiB\n")
                   .arg(a.size.width() * a.size.height() * 4 / 1024).arg(held / 1024).arg(decoded / 1024);
        return 0;
    }
    // Not an APNG: whatever Qt's readers animate (WebP, GIF), a whole picture per frame.
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    clock.restart();
    QImageReader reader(&buffer);
    if (!reader.supportsAnimation()) return out << "not animated, as Qt reads it: " << problem << "\n", 1;
    const int count = reader.imageCount();
    const QSize size = reader.size();
    QList<qint64> first, reads;
    qint64 shown = 0;
    for (int play = 0; play < plays; ++play) {
        for (int i = 0; i < count; ++i) {
            clock.restart();
            const QImage image = reader.read();
            const qint64 ns = clock.nsecsElapsed();
            if (image.isNull()) return out << "frame " << i << ": " << reader.errorString() << "\n", 1;
            (play == 0 && i == 0 ? first : reads) << ns;
            shown += reader.nextImageDelay();
        }
        // Qt's readers do not rewind; a new play is a new reader, as QMovie does it.
        clock.restart();
        buffer.seek(0);
        reader.setDevice(&buffer);
        reads << clock.nsecsElapsed() + 0;
    }
    report("open and the first frame", first);
    report("a frame (decode, whole picture)", reads);
    qint64 sum = 0;
    for (qint64 v : reads) sum += v;
    out << QString("format %1, %2 frames, busy %3% of one core while playing (reads only, no painting)\n").arg(QString(reader.format())).arg(count)
               .arg(shown ? 100.0 * sum / 1e6 / shown : 0, 0, 'f', 3);
    out << QString("changed per step: unknown to the reader, so the whole picture: %1 pixels\n").arg(size.width() * size.height());
    out << QString("held while playing: one picture %1 KiB + the file %2 KiB; frames decoded and kept would be %3 KiB\n")
               .arg(size.width() * size.height() * 4 / 1024).arg(bytes.size() / 1024).arg(qint64(size.width()) * size.height() * 4 * count / 1024);
    return 0;
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    const QString verb = args.value(0);
    if (verb == "info" && args.size() == 2) return info(args[1]);
    if (verb == "join" && args.size() == 4) return join(args[1], args[2], args[3]);
    if (verb == "frames" && args.size() == 3) return frames(args[1], args[2]);
    if (verb == "bench" && args.size() >= 2) return bench(args[1], qMax(1, args.value(2, "5").toInt()));
    fprintf(stderr, "usage: apngtool info FILE | join OUT BASE MANIFEST | frames FILE DIR | bench FILE [plays]\n");
    return 2;
}
