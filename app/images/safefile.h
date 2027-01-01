#pragma once

#include "core/jobs.h"

#include <QFile>

#include <memory>

// Opens a file for reading off the UI thread, and never hangs on what is not a plain file:
// a FIFO or device is refused without waiting for it. Reads fail once the token is
// cancelled, which ends a decoder in the middle of its work.
class SafeFile : public QFile {
public:
    enum class Error : uint8_t { None, NotAFile, Unreadable };
    static std::unique_ptr<SafeFile> open(const QString &path, const qtx::CancelToken &, Error * = nullptr);

protected:
    qint64 readData(char *data, qint64 size) override;

private:
    SafeFile(const QString &path, qtx::CancelToken token) : QFile(path), token_(std::move(token)) {}
    using QFile::open;
    qtx::CancelToken token_;
};
