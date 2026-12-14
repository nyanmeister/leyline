// An animated PNG (APNG), read far enough to play it, and the player that composes
// its frames. Qt's PNG reader shows such a file as its still picture and skips the
// rest. A frame is ordinary PNG data under another chunk name, so each one is rebuilt
// here as a small PNG file of its own and decoded by that same reader: animated art
// needs no codec beyond Qt's. docs/themes.md says why the format is this one.
#pragma once
#include <QByteArray>
#include <QImage>
#include <QList>
#include <QRect>
#include <QRegion>
#include <QSize>
#include <QString>

struct ApngFrame {
    QRect rect;  // where on the picture it goes
    int ms = 0;  // how long it is shown
    // What becomes of its rect when its time is up: the frame stays, the rect is
    // emptied, or it goes back to what was there before the frame was drawn.
    enum After { Stays, Emptied, Reverts } after = Stays;
    bool over = false;  // blended over what is there; else it replaces it, alpha and all
    QByteArray png;     // the frame as a PNG file of its own
};

struct Apng {
    QSize size;
    int plays = 0;  // 0: for ever
    // Whether the file's still picture, the one every PNG reader shows, is frame 0.
    bool stillIsFirst = false;
    QList<ApngFrame> frames;  // none: a still picture, or an animation with a fault
};

// No frame is shown for less than this, in milliseconds. The format lets a frame ask
// for no time at all, meaning as fast as the player can, which here is a busy core.
inline constexpr int kApngFastest = 30;

// The animation in a PNG file's bytes. A plain PNG gives no frames and no problem; an
// animation that cannot be played as written gives no frames and says why.
Apng readApng(const QByteArray &file, QString *problem = nullptr);

// Composes an animation onto one picture, a frame at a time, and says which parts of
// the picture each step changed, so that only those are repainted.
class ApngPlayer {
public:
    // still is what is shown while nothing moves: the file as any PNG reader gives it.
    void set(const QImage &still, const Apng &motion);
    const QImage &picture() const { return canvas_; }
    // Whether there is a next frame: false for a still, and once the plays are used up.
    bool moves() const;
    // How long the picture now shown stays, in milliseconds.
    int wait() const;
    // Shows the next frame and returns the parts of the picture that changed: where the
    // old frame went and where the new one is, which may be far apart.
    QRegion step();
    // The frame now shown; -1 while the still is up and is not one of the frames.
    int frame() const { return frame_; }

private:
    QImage canvas_;
    Apng motion_;
    QImage under_;  // what the frame now shown covered, when it Reverts
    int frame_ = -1;
    int played_ = 0;
    // Every frame after the first takes itself away again, so when the last one goes
    // frame 0 is on the picture and a new play has nothing to put back.
    bool restsOnFirst_ = false;
    // Otherwise a play ends by putting back what it touched: from a copy of the still
    // when the still is frame 0, to nothing when it is not. Decoding frame 0 again and
    // repainting the whole picture once a play would do, at many times the cost.
    QImage first_;
    QRegion touched_;
};
