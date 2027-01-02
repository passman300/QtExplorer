#pragma once

#include "index/indexservice.h"
#include "shell/scoped.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <vector>

class AppContext;

// Finds names below one folder or on all indexed drives. Results come from the index. A
// folder that is on no indexed drive is read on a worker instead, and its results arrive in
// batches. Searching never blocks the UI thread, and a new search ends the previous one.
class Finder : public QObject {
    Q_OBJECT
public:
    explicit Finder(AppContext &, QObject *parent = nullptr);

    void start(const QString &text, const QString &under); // under empty = all indexed drives
    void stop();

    const std::vector<qtx::Hit> &hits() const { return hits_; }
    quint64 total() const { return total_; } // also those that are not in hits()
    double ms() const { return ms_; }
    bool isRunning() const { return running_; }

    static constexpr int kMost = 500;

Q_SIGNALS:
    void changed(bool restarted); // false: more hits after the ones that were there

private:
    void readFolders(const std::string &text, const std::string &under);

    AppContext &ctx_;
    ScopedToken token_;
    std::vector<qtx::Hit> hits_;
    quint64 total_ = 0;
    double ms_ = 0;
    bool running_ = false, first_ = false;
};
