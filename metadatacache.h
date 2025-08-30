#ifndef METADATACACHE_H
#define METADATACACHE_H

#include "fileindex.h"

#include <QString>

// Persists a finalized FileIndex so the next launch can show a tree instantly
// while a fresh scan runs in the background.
//
// The cache is a flat binary dump: a small header, the node array exactly as it
// sits in memory, then the UTF-16 name pool. Loading is two big reads straight
// into the vectors; nothing is parsed per file. Entries are keyed by the scan
// root (one file per root) in the user's cache directory.
namespace MetadataCache {

QString cacheFilePath(const QString &rootPath);

// Atomic write (QSaveFile). Returns false on any IO error.
bool save(const FileIndex &index);

// Returns false when there is no cache, or it was written by an incompatible
// build (version / struct size mismatch) or is truncated.
bool load(const QString &rootPath, FileIndex &out);

// Seconds since the cache for 'rootPath' was written, or -1 if absent.
qint64 ageSeconds(const QString &rootPath);

void remove(const QString &rootPath);
void removeAll();

} // namespace MetadataCache

#endif // METADATACACHE_H
