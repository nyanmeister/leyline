// Stage timing for the shell, printed to stderr only when LEYLINE_QT_TRACE is set.
// Usage: { Trace t("undo.flush"); ... }  → "trace undo.flush 256.1 ms".
// Off by default it costs one static bool read per scope; nothing else.
#pragma once
#include <QElapsedTimer>
#include <cstdio>
#include <cstdlib>

class Trace {
public:
    static bool &flag() {
        static bool on = std::getenv("LEYLINE_QT_TRACE") != nullptr;
        return on;
    }
    static bool enabled() { return flag(); }
    static void setEnabled(bool on) { flag() = on; }  // the Advanced option "Trace timings"

    explicit Trace(const char *stage) : stage_(stage) {
        if (enabled())
            timer_.start();
    }
    ~Trace() {
        if (enabled())
            std::fprintf(stderr, "trace %s %.1f ms\n", stage_, timer_.nsecsElapsed() / 1e6);
    }
    Trace(const Trace &) = delete;
    Trace &operator=(const Trace &) = delete;

private:
    const char *stage_;
    QElapsedTimer timer_;
};
