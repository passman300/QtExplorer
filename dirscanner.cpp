#include "dirscanner.h"

#include <QDir>
#include <QThread>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <filesystem>
#endif

namespace {

struct DirTask {
    QString path; // native-style absolute path of the directory
    quint64 id;
};

class Walker
{
public:
    Walker(ScanControl &control, int threads, bool recursive)
        : m_control(control), m_threads(threads), m_recursive(recursive)
    {
    }

    FileIndex run(const QString &rootPath)
    {
        const QString absRoot = QDir(rootPath).absolutePath();
        FileIndex result;
        result.add(kRootId, 0, absRoot, FileIndex::Dir, 0, 0);
        m_queue.push_back({QDir::toNativeSeparators(absRoot), kRootId});
        m_active = 0;

        std::vector<FileIndex> chunks;
        chunks.resize(size_t(m_threads));
        std::vector<std::thread> pool;
        for (int i = 0; i < m_threads; ++i)
            pool.emplace_back([this, &chunks, i] { worker(chunks[size_t(i)]); });
        for (std::thread &t : pool)
            t.join();

        for (const FileIndex &c : chunks)
            result.append(c);
        result.setRoot(absRoot, kRootId, true);
        result.finalize();
        return result;
    }

private:
    static constexpr quint64 kRootId = 1;

    bool pop(DirTask &task)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            if (m_control.cancel.load(std::memory_order_relaxed))
                return false;
            if (!m_queue.empty()) {
                task = std::move(m_queue.back()); // LIFO keeps the queue small
                m_queue.pop_back();
                ++m_active;
                return true;
            }
            if (m_active == 0)
                return false; // nothing queued and nobody can add more
            m_cv.wait(lock);
        }
    }

    void finish(std::vector<DirTask> &found)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (DirTask &t : found)
                m_queue.push_back(std::move(t));
            --m_active;
        }
        m_cv.notify_all();
        found.clear();
    }

    void worker(FileIndex &chunk)
    {
        chunk.reserve(1 << 14, 1 << 18);
        std::vector<DirTask> found;
        DirTask task;
        while (pop(task)) {
            enumerate(task, chunk, found);
            if (!m_recursive)
                found.clear();
            finish(found);
        }
        m_cv.notify_all();
    }

    void count(quint64 n)
    {
        const quint64 total = m_seen.fetch_add(n, std::memory_order_relaxed) + n;
        if ((total & 0x3FFF) < n) // roughly every 16k entries
            m_control.report(total);
    }

#ifdef Q_OS_WIN
    static qint64 fileTimeToMs(const FILETIME &ft)
    {
        const quint64 t = (quint64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        return t < 116444736000000000ULL ? 0 : qint64((t - 116444736000000000ULL) / 10000);
    }

    void enumerate(const DirTask &task, FileIndex &chunk, std::vector<DirTask> &found)
    {
        std::wstring pattern;
        // \\?\ lifts the 260 character limit; UNC paths would need \\?\UNC\.
        if (task.path.size() >= 2 && task.path[1] == QLatin1Char(':'))
            pattern = L"\\\\?\\";
        pattern.append(reinterpret_cast<const wchar_t *>(task.path.utf16()),
                       size_t(task.path.size()));
        if (pattern.back() != L'\\')
            pattern.push_back(L'\\');
        const size_t dirLen = pattern.size();
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            return; // access denied etc.: skip the directory

        quint64 n = 0;
        do {
            const wchar_t *name = fd.cFileName;
            if (name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0)))
                continue;
            ++n;

            quint8 flags = 0;
            const bool isDir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            const bool reparse = fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
            if (isDir)
                flags |= FileIndex::Dir;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
                flags |= FileIndex::Hidden;
            if (reparse)
                flags |= FileIndex::Reparse;

            const int nameLen = int(wcslen(name));
            const qint64 mtime = fileTimeToMs(fd.ftLastWriteTime);
            if (isDir) {
                const quint64 id = m_nextId.fetch_add(1, std::memory_order_relaxed);
                chunk.add(id, task.id, reinterpret_cast<const char16_t *>(name), nameLen,
                          flags, 0, mtime);
                if (!reparse) { // never follow junctions/symlinks: avoids loops
                    QString sub = task.path;
                    if (!sub.endsWith(QLatin1Char('\\')))
                        sub += QLatin1Char('\\');
                    sub += QString::fromWCharArray(name, nameLen);
                    found.push_back({std::move(sub), id});
                }
            } else {
                const qint64 size = (qint64(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                chunk.add(0, task.id, reinterpret_cast<const char16_t *>(name), nameLen,
                          flags, size, mtime);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        (void)dirLen;
        count(n);
    }
#else
    void enumerate(const DirTask &task, FileIndex &chunk, std::vector<DirTask> &found)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::directory_iterator it(fs::path(task.path.toStdString()),
                                  fs::directory_options::skip_permission_denied, ec);
        quint64 n = 0;
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const fs::directory_entry &e = *it;
            std::error_code e2;
            const bool symlink = e.is_symlink(e2);
            const bool isDir = !symlink && e.is_directory(e2);
            const QString name = QString::fromStdString(e.path().filename().string());
            quint8 flags = 0;
            if (isDir)
                flags |= FileIndex::Dir;
            if (symlink)
                flags |= FileIndex::Reparse;
            if (name.startsWith(QLatin1Char('.')))
                flags |= FileIndex::Hidden;
            qint64 mtime = 0;
            auto ft = e.last_write_time(e2);
            if (!e2)
                mtime = std::chrono::duration_cast<std::chrono::milliseconds>(
                            ft.time_since_epoch()).count();
            ++n;
            if (isDir) {
                const quint64 id = m_nextId.fetch_add(1, std::memory_order_relaxed);
                chunk.add(id, task.id, name, flags, 0, mtime);
                found.push_back({QString::fromStdString(e.path().string()), id});
            } else {
                const qint64 size = (symlink || e2) ? 0 : qint64(e.file_size(e2));
                chunk.add(0, task.id, name, flags, e2 ? 0 : size, mtime);
            }
        }
        count(n);
    }
#endif

    ScanControl &m_control;
    int m_threads;
    bool m_recursive;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<DirTask> m_queue;
    int m_active = 0;
    std::atomic<quint64> m_nextId{kRootId + 1};
    std::atomic<quint64> m_seen{0};
};

} // namespace

FileIndex scanDirectory(const QString &rootPath, ScanControl &control,
                        const DirScanOptions &options)
{
    int threads = options.recursive ? options.threads : 1;
    if (threads <= 0)
        threads = qBound(4, QThread::idealThreadCount() * 2, 16);
    Walker walker(control, threads, options.recursive);
    return walker.run(rootPath);
}
