#ifndef SCANCONTROL_H
#define SCANCONTROL_H

#include <QtGlobal>

#include <atomic>
#include <functional>

// Shared by every scanner: cooperative cancellation plus a progress callback.
// The callback is invoked from worker threads, so it must be thread-safe
// (the Indexer simply emits a queued signal from it).
struct ScanControl {
    std::atomic<bool> cancel{false};
    std::function<void(quint64 entriesSoFar)> progress;

    void report(quint64 n) const
    {
        if (progress)
            progress(n);
    }
};

#endif // SCANCONTROL_H
