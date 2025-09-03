#ifndef DIRSCANNER_H
#define DIRSCANNER_H

#include "fileindex.h"
#include "scancontrol.h"

#include <QString>

// Portable multi-threaded directory walker. Works on any filesystem and needs
// no special privileges; it is the default path and the fallback whenever the
// NTFS MFT cannot be read.
//
// Directories are the unit of work: workers pull a directory off a shared
// queue, enumerate it in one pass (on Windows with FindFirstFileEx, which hands
// back size and timestamps with the directory listing, so no per-file stat) and
// push subdirectories back. Each worker appends to its own FileIndex chunk, so
// the hot loop takes no locks; the chunks are merged once at the end.
struct DirScanOptions {
    int threads = 0; // 0 = pick automatically (IO bound, so more than cores)
    bool recursive = true; // false: list only the entries directly inside the root
};

// Returns a finalized index rooted at 'rootPath'. If cancelled, the partial
// result is returned (still finalized).
FileIndex scanDirectory(const QString &rootPath, ScanControl &control,
                        const DirScanOptions &options = {});

#endif // DIRSCANNER_H
