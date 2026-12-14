#include "apng.h"
#include <QPainter>
#include <QtEndian>
#include <array>

namespace {

const QByteArray kSignature("\x89PNG\r\n\x1a\n", 8);
// The chunks ahead of the picture data that change how it decodes. A frame's own file
// carries the same ones, so it comes out in the colours of the still.
const char *const kDecoding[] = {"PLTE", "tRNS", "gAMA", "cHRM", "sRGB", "iCCP", "sBIT"};

quint32 be32(const QByteArray &bytes, qsizetype at) { return qFromBigEndian<quint32>(bytes.constData() + at); }
quint16 be16(const QByteArray &bytes, qsizetype at) { return qFromBigEndian<quint16>(bytes.constData() + at); }

// PNG's checksum, over a chunk's name and data.
quint32 crc(const QByteArray &bytes) {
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

QByteArray chunk(const char *name, const QByteArray &data) {
    QByteArray out(4, Qt::Uninitialized);
    qToBigEndian<quint32>(quint32(data.size()), out.data());
    const QByteArray body = QByteArray(name, 4) + data;
    QByteArray sum(4, Qt::Uninitialized);
    qToBigEndian<quint32>(crc(body), sum.data());
    return out + body + sum;
}

}  // namespace

Apng readApng(const QByteArray &file, QString *problem) {
    const auto fault = [&](const QString &why) {
        if (problem) *problem = why;
        return Apng();
    };
    if (problem) problem->clear();
    if (!file.startsWith(kSignature)) return {};
    Apng found;
    QByteArray header;   // IHDR's data
    QByteArray decoding; // the kDecoding chunks, whole
    QByteArray data;     // the open frame's picture data, as IDAT chunks
    bool animated = false, pictureSeen = false, open = false;
    quint32 declared = 0, sequence = 0;
    ApngFrame frame;
    const auto close = [&] {
        if (!open) return true;
        open = false;
        if (data.isEmpty()) return false;
        QByteArray own = header;
        qToBigEndian<quint32>(quint32(frame.rect.width()), own.data());
        qToBigEndian<quint32>(quint32(frame.rect.height()), own.data() + 4);
        frame.png = kSignature + chunk("IHDR", own) + decoding + data + chunk("IEND", {});
        found.frames.append(frame);
        data.clear();
        return true;
    };
    for (qsizetype at = 8; at + 12 <= file.size();) {
        const quint32 length = be32(file, at);
        if (length > quint32(file.size() - at - 12)) return animated ? fault("the file is cut short") : Apng();
        const QByteArray name = file.mid(at + 4, 4);
        const QByteArray body = file.mid(at + 8, length);
        const qsizetype whole = 12 + qsizetype(length);
        if (name == "IHDR" && length == 13) {
            header = body;
            found.size = QSize(int(be32(body, 0)), int(be32(body, 4)));
        } else if (name == "acTL") {
            // Named after the picture data it is no animation at all: a reader that knows
            // the format must then show the file as a still.
            if (pictureSeen || length != 8) return {};
            animated = true;
            declared = be32(body, 0);
            found.plays = int(qMin(be32(body, 4), quint32(1) << 30));
        } else if (name == "fcTL" && animated) {
            if (length != 26) return fault("a frame's header is the wrong length");
            if (!close()) return fault(QString("frame %1 has no picture").arg(found.frames.size()));
            if (be32(body, 0) != sequence++) return fault("the frames are out of order");
            frame = ApngFrame();
            // Nothing this large is a picture here, and the sums below stay inside an int.
            const quint32 w = be32(body, 4), h = be32(body, 8), x = be32(body, 12), y = be32(body, 16);
            if ((w | h | x | y) >> 24) return fault(QString("frame %1 lies outside the picture").arg(found.frames.size()));
            frame.rect = QRect(int(x), int(y), int(w), int(h));
            const int over = be16(body, 20), under = be16(body, 22) ? be16(body, 22) : 100;
            frame.ms = qMax(kApngFastest, (over * 1000 + under / 2) / under);
            const int after = quint8(body[24]), blend = quint8(body[25]);
            if (after > 2 || blend > 1) return fault(QString("frame %1 asks for something the format does not have").arg(found.frames.size()));
            frame.after = ApngFrame::After(after);
            frame.over = blend == 1;
            if (frame.rect.isEmpty() || !QRect(QPoint(), found.size).contains(frame.rect))
                return fault(QString("frame %1 lies outside the picture").arg(found.frames.size()));
            if (!pictureSeen) {
                // The still is this frame, and the format wants it the whole picture.
                if (frame.rect.size() != found.size) return fault("the first frame is not the whole picture");
                found.stillIsFirst = true;
            }
            open = true;
        } else if (name == "IDAT") {
            pictureSeen = true;
            // The still's data belongs to the frame whose header came before it, if one did.
            if (open && found.stillIsFirst && found.frames.isEmpty()) data += file.mid(at, whole);
        } else if (name == "fdAT" && animated) {
            if (!open || length < 4 || !pictureSeen) return fault("picture data without a frame to belong to");
            if (be32(body, 0) != sequence++) return fault("the frames are out of order");
            data += chunk("IDAT", body.mid(4));
        } else if (name == "IEND") {
            break;
        } else if (!pictureSeen) {
            for (const char *kept : kDecoding)
                if (name == kept) decoding += file.mid(at, whole);
        }
        at += whole;
    }
    if (!animated) return {};
    if (header.isEmpty() || !pictureSeen) return fault("the file is cut short");
    if (!close()) return fault(QString("frame %1 has no picture").arg(found.frames.size()));
    if (quint32(found.frames.size()) != declared)
        return fault(QString("it says it has %1 frames and holds %2").arg(declared).arg(found.frames.size()));
    // One frame is a still. And nothing lies under the first frame to go back to, so
    // the format has it emptied instead.
    if (found.frames.size() < 2) return {};
    if (found.frames.first().after == ApngFrame::Reverts) found.frames.first().after = ApngFrame::Emptied;
    return found;
}

void ApngPlayer::set(const QImage &still, const Apng &motion) {
    canvas_ = still.isNull() ? still : still.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    motion_ = canvas_.size() == motion.size ? motion : Apng();
    under_ = first_ = QImage();
    touched_ = QRegion();
    played_ = 0;
    QList<ApngFrame> &frames = motion_.frames;
    if (frames.isEmpty()) motion_ = Apng();
    frame_ = motion_.stillIsFirst ? 0 : -1;
    restsOnFirst_ = motion_.stillIsFirst && frames.first().after == ApngFrame::Stays &&
                    std::all_of(frames.cbegin() + 1, frames.cend(), [](const ApngFrame &f) { return f.after == ApngFrame::Reverts; });
    if (!motion_.stillIsFirst) return;
    // The still is frame 0, decoded already, so its file is not kept a second time.
    frames.first().png.clear();
    if (!restsOnFirst_) first_ = canvas_;
}

bool ApngPlayer::moves() const {
    if (motion_.frames.isEmpty()) return false;
    // The last frame of the last play stays up.
    return !(motion_.plays > 0 && played_ == motion_.plays - 1 && frame_ == motion_.frames.size() - 1);
}

int ApngPlayer::wait() const { return frame_ < 0 || !moves() ? 0 : motion_.frames.at(frame_).ms; }

QRegion ApngPlayer::step() {
    if (!moves()) return {};
    QRegion changed;
    QRect retired;  // what the frame now shown gives up as it goes
    QPainter p(&canvas_);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    if (frame_ < 0) {  // the still comes down: a play starts on an empty picture
        p.fillRect(canvas_.rect(), Qt::transparent);
        changed = canvas_.rect();
    } else if (frame_ < motion_.frames.size() - 1 || restsOnFirst_) {
        const ApngFrame &old = motion_.frames.at(frame_);
        if (old.after == ApngFrame::Emptied) p.fillRect(old.rect, Qt::transparent);
        if (old.after == ApngFrame::Reverts) p.drawImage(old.rect.topLeft(), under_);
        if (old.after != ApngFrame::Stays) changed = retired = old.rect;
    } else {  // a play is over: what it touched goes back to how a play starts
        for (const QRect &part : touched_) {
            if (motion_.stillIsFirst) p.drawImage(part.topLeft(), first_, part);
            else p.fillRect(part, Qt::transparent);
        }
        changed = touched_;
        touched_ = QRegion();
    }
    int next = frame_ + 1;
    if (next == motion_.frames.size()) {
        ++played_;
        next = 0;
        if (motion_.stillIsFirst) {  // frame 0 is on the picture again
            frame_ = 0;
            return changed;
        }
    }
    const ApngFrame &frame = motion_.frames.at(next);
    const QImage picture = QImage::fromData(frame.png, "PNG").convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (picture.size() != frame.rect.size()) {  // its data is damaged: what is up stays up, and still
        motion_ = Apng();
        return changed;
    }
    if (frame.after == ApngFrame::Reverts) under_ = canvas_.copy(frame.rect);
    if (frame.over) p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.drawImage(frame.rect.topLeft(), picture);
    frame_ = next;
    // A frame that is emptied leaves a hole the still never had, so where it was counts
    // as touched too, frame 0's own going included.
    if (!restsOnFirst_) touched_ += QRegion(frame.rect) + retired;
    return changed + frame.rect;
}
