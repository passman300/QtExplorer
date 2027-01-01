#include "images/safefile.h"

#include <QFileInfo>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

std::unique_ptr<SafeFile> SafeFile::open(const QString &path, const qtx::CancelToken &token, Error *error)
{
    Error ignored;
    Error &e = error ? *error : ignored;
    std::unique_ptr<SafeFile> file(new SafeFile(path, token));
#ifdef Q_OS_UNIX
    const QByteArray name = QFile::encodeName(path);
    struct stat st{};
    // Looked at before opening, because opening a device can have side effects. Looked at
    // again after, because the name may point elsewhere by then.
    if (::stat(name.constData(), &st) != 0) {
        e = Error::Unreadable;
        return nullptr;
    }
    if (!S_ISREG(st.st_mode)) {
        e = Error::NotAFile;
        return nullptr;
    }
    const int fd = ::open(name.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
        e = Error::Unreadable;
        return nullptr;
    }
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        e = Error::NotAFile;
        return nullptr;
    }
    if (!file->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        e = Error::Unreadable;
        return nullptr;
    }
#else
    if (!file->open(QIODevice::ReadOnly)) {
        e = QFileInfo::exists(path) && !QFileInfo(path).isFile() ? Error::NotAFile : Error::Unreadable;
        return nullptr;
    }
#endif
    e = Error::None;
    return file;
}

qint64 SafeFile::readData(char *data, qint64 size)
{
    return token_.cancelled() ? -1 : QFile::readData(data, size);
}
