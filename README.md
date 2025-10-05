<div align="center">

# Qt Explorer

### A fast file manager and disk-usage explorer built with **C++17** and **Qt 6**

![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)
![Qt 6](https://img.shields.io/badge/Qt-6.5%2B-41CD52?style=for-the-badge&logo=qt&logoColor=white)
![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C?style=for-the-badge&logo=cmake&logoColor=white)
![Windows](https://img.shields.io/badge/Windows-NTFS%20fast%20path-0078D4?style=for-the-badge)

*Browse folders, see where the space went, and preview files without leaving the window.*

</div>

---

## Features

| Feature | Details |
|---|---|
| **Fast indexing** | Parses the NTFS Master File Table directly (Windows, administrator), or falls back to a multi-threaded directory scanner anywhere. |
| **Chunked file list** | Big folders open instantly: rows load 2000 at a time, sorting runs off the UI thread, metadata comes from the index instead of the disk. |
| **Metadata cache** | The index is saved to disk, so the next launch shows your files immediately while a fresh scan refreshes them in the background. |
| **Treemap** | Squarified treemap of the folder you are in, sized by bytes. Click into folders, hover for size and share. |
| **Colour schemes** | Colour the treemap by file type, size, age or depth. |
| **Previews** | Images (PNG, JPG, GIF, BMP, WebP), SVG, video (MP4, WMV, ...), audio (MP3, WAV, ...) and PDF, in a pane that follows your selection. |
| **Image thumbnails** | Icon view shows real thumbnails for images, loaded lazily in the background. |
| **Familiar browsing** | Folder tree, icon/list views, address bar, up/refresh/new folder, hidden-file toggle. |

PDF preview needs the optional Qt PDF module (see [Build](#build)). Without it, PDFs show an info card instead.

## How the speed-ups work

**Reading the MFT instead of walking folders.** On NTFS, every file has a fixed-size record in one big file, the Master File Table, holding its name, parent, size and timestamps. A normal listing asks the filesystem about each folder, then each file, which is millions of calls. Qt Explorer opens the volume, reads the MFT front to back in 8 MB chunks, and parses the records on all cores. Paths are rebuilt afterwards from each record's parent reference, so there are no per-file system calls. Because this needs a raw volume handle, Windows only allows it for administrators: **Index > Fast Index Drive (NTFS MFT)** restarts the app through the UAC prompt, and anything that fails (not NTFS, declined prompt) falls back to the directory scanner.

**A parallel directory scanner as the fallback.** Each directory is one unit of work on a shared queue, so threads stay busy across the tree. On Windows each folder is listed with `FindFirstFileEx` in large-fetch mode, which returns size and modified time with the name, so no extra `stat` per file. Every worker fills its own buffer without locks, and the buffers are merged once. Symlinks and junctions are recorded but not followed.

**A compact index.** Files are stored in one flat array with all names in one shared UTF-16 buffer, rather than one object per file. Parent links are resolved through a dense table, child lists are packed arrays, and folder totals are rolled up in a single pass. That keeps a million entries to tens of megabytes and makes the treemap and folder sizes cheap.

**Chunked, cached loading.** The file list model never touches the disk in `data()`. It exposes rows in chunks of 2000 through `fetchMore`, sorts on a worker thread, and shows the cached listing first. A live listing then verifies it using an order-independent fingerprint of names, sizes and times, and the view only changes if something actually differs. The whole index is written as a flat binary file, so loading it is two bulk reads with no per-file parsing.

**Cheap previews.** Images decode off the UI thread at no more than twice the pane size and thumbnails go through a small thread pool and an LRU cache. Media players and decoded pixmaps are released as soon as the selection changes or the pane is hidden.

### Measuring it yourself

Performance depends heavily on the disk, antivirus and file count, so no figures are quoted here. A benchmark target is included:

```powershell
# parallel scan vs a QDirIterator baseline
.\build\qtexplorer_bench.exe C:\Users\you --baseline

# NTFS MFT scan (elevated terminal, drive root)
.\build\qtexplorer_bench.exe C:\ --mft --baseline
```

It prints entries, seconds and entries per second for each method.

## Keyboard Shortcuts

| Shortcut | Action |
|---|---|
| <kbd>Enter</kbd> | Open the selected file or folder |
| <kbd>Backspace</kbd> | Go up one level |
| <kbd>F5</kbd> | Refresh |
| <kbd>F3</kbd> | Toggle the preview pane |
| <kbd>Ctrl</kbd>+<kbd>R</kbd> | Rescan the current folder |
| <kbd>Ctrl</kbd>+<kbd>N</kbd> | New folder |
| <kbd>Ctrl</kbd>+<kbd>Q</kbd> | Quit |

Copy, cut, paste, delete and rename are present in the menus but not wired up yet.

## Project Structure

```
QtExplorer/
├── main.cpp                  # Entry point, parses --mft <drive>
├── mainwindow.{h,cpp}        # Menus, toolbar, tabs (Files / Treemap), preview pane
├── fileindex.{h,cpp}         # Compact flat index with subtree size roll-up
├── mftparser.{h,cpp}         # NTFS record parsing (fixups, attributes, data runs)
├── mftscanner.{h,cpp}        # Raw-volume MFT reader, parallel chunk parsing
├── dirscanner.{h,cpp}        # Multi-threaded directory walker (fallback)
├── indexer.{h,cpp}           # Background orchestration: cache, MFT or scan
├── metadatacache.{h,cpp}     # On-disk index cache
├── elevation.{h,cpp}         # UAC relaunch helper
├── chunkedfilemodel.{h,cpp}  # Index-backed, chunked list model
├── filelistview.{h,cpp}      # Icon/list view
├── directorytreeview.{h,cpp} # Folder tree
├── filesystemmodel.{h,cpp}   # QFileSystemModel for the tree and file operations
├── treemaplayout.{h,cpp}     # Squarified treemap algorithm (GUI-free)
├── treemapwidget.{h,cpp}     # Treemap view, colour schemes, legend
├── previewpanel.{h,cpp}      # Image / SVG / video / audio / PDF preview
├── tools/benchmark.cpp       # Command-line benchmark
└── tests/                    # Qt Test suites (ctest)
```

## Build

### Prerequisites

| Tool | Version |
|---|---|
| [Qt](https://www.qt.io/download-qt-installer) | 6.5 or newer, with Core, Widgets, Concurrent, Multimedia, Svg |
| Qt PDF *(optional)* | Add it in the Qt Maintenance Tool to enable PDF preview |
| [CMake](https://cmake.org/download/) | 3.16 or newer |
| C++ compiler | C++17 (MinGW, MSVC, GCC or Clang) |

### Qt Creator

Open `CMakeLists.txt`, choose a Qt 6 kit, and press Run.

### Command line

```powershell
git clone https://github.com/passman300/QtExplorer.git
cd QtExplorer
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.9.1/mingw_64
cmake --build build
.\build\QtExplorer.exe
```

Run the tests with `ctest --test-dir build`.

## Roadmap

- [x] Directory tree and file list
- [x] NTFS MFT indexing with directory-scan fallback
- [x] Chunked list loading and on-disk metadata cache
- [x] Treemap with colour schemes
- [x] Image, SVG, video, audio and PDF preview
- [ ] Back / Forward history
- [ ] Editable address bar
- [ ] Copy, cut, paste, delete and rename
- [ ] Incremental index updates from the NTFS change journal
- [ ] Search over the index

---

<div align="center">

Made with Qt by [@passman300](https://github.com/passman300)

</div>
