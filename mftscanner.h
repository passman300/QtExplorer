#ifndef MFTSCANNER_H
#define MFTSCANNER_H

#include "fileindex.h"
#include "scancontrol.h"

#include <QString>

// Indexes an entire NTFS volume by reading its Master File Table directly,
// instead of asking the filesystem for one directory listing at a time.
//
// The MFT is one big, mostly contiguous file holding a fixed-size record for
// every file on the volume, with name, parent, size and timestamps inline. So
// we read it front to back in multi-megabyte chunks and parse the records on
// all cores: a handful of large sequential IOs rather than millions of
// open/enumerate/stat syscalls.
//
// This needs a handle on the raw volume (\\.\C:), which Windows only grants to
// elevated processes. On any failure scanMft() returns false with a reason and
// the caller falls back to the directory scanner.

// True if 'drive' ("C:" or "C:\") is an NTFS volume; also tells whether the
// current process can open it raw (needsElevation when it can't).
struct MftProbe {
    bool isNtfs = false;
    bool canOpenRaw = false;
    QString reason;
};
MftProbe probeMft(const QString &drive);

// Fills 'out' (finalized, rooted at "C:/"). On failure returns false and sets
// 'error'. Honors control.cancel.
bool scanMft(const QString &drive, ScanControl &control, FileIndex &out, QString &error);

#endif // MFTSCANNER_H
