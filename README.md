<div align="center">

# Qt Explorer

### A file manager and disk-usage explorer that is built to be fast. C++20, Qt 6 Widgets.

![Details view with preview](docs/details-light.png)

</div>

Version 2 is a rewrite from the ground up. The rule behind it: the interface thread never waits for a disk, and what it paints never depends on how many files a folder holds.

| Grid, dark | Map |
|---|---|
| ![Grid of thumbnails in the dark theme](docs/grid-dark.png) | ![Treemap of a folder](docs/treemap.png) |

## Features

- **Folders open at once.** The first names appear while the rest is still being read. Details, list and three grid sizes, natural sorting by every column, a live filter, and tabs that come back after a restart.
- **Folder sizes in the list**, taken from an index of the drive. The status bar says how old that index is.
- **Map.** A treemap of the current folder, coloured by type, size, age or depth. Open folders in it, go back, and delete or copy what you find.
- **Search** in this folder or on all indexed drives while you type. A folder that is on no indexed drive is read directly, and the results arrive as they are found.
- **Command palette** for folders and every command.
- **File operations**: copy, move, rename, new folder, delete to the Recycle Bin or for good, drag and drop, one window for all name conflicts, progress with time left, undo and redo.
- **Preview** of images, SVG, animations, text, video, audio and PDF beside the files, or enlarged with Space. It never plays by itself.
- **Light and dark**, following the system or set by hand. Everything can be reached with the keyboard.

## Speed

Measured with `qtx_bench all` on a 4-core Intel Xeon cloud machine with 15 GB of memory, Ubuntu 24.04, GCC 13, Qt 6.4.2, release build, files in the system cache. Drawing is measured without a screen, start with a virtual X server. The Windows numbers come from a shared GitHub test machine with 4 threads, Windows Server 2025, MSVC and Qt 6.11.3. They vary from run to run, and the two columns are different machines. **Bold** is over the budget.

| What | Linux | Windows | Budget |
|---|---|---|---|
| Folder of 100,000 files: first names | 3.9 ms | 3.6 ms | 30 ms |
| Folder of 100,000 files: complete and sorted | 61 ms | 55 to 102 ms | 100 ms |
| Sort 100,000 files again (name / type) | 13 / 19 ms | 17 / 23 ms | 40 ms |
| Filter 100,000 files | 6.2 ms | 8.4 ms | 40 ms |
| Scan 202,041 entries in 2,000 folders | 68 ms | 49 to 96 ms | 100 ms |
| Search 1,000,000 names (median / 95th percentile) | 2.0 / 4.4 ms | 3.3 / 9.5 ms | 15 ms (95th) |
| Load the index of 1,000,000 files | 26 ms | 46 ms | 150 ms |
| Memory of that index | 74 MB | 74 MB | 90 MB |
| Scroll step in details, 100,000 files (median / 99th percentile) | 0.39 / 0.47 ms | 0.92 / 1.9 ms | 4 / 8 ms |
| Full page in the grid (median / 99th percentile) | 1.9 / 2.4 ms | 2.7 to 7.6 / up to **14.5 ms** | 4 / 8 ms |
| Program start to painted folder | 52 ms | 154 ms | 300 ms |

Drawing and start are measured on the whole window with every feature attached. Opening a folder of 200,000 files held the interface thread for 11 ms at most on Linux, and for 11 to 23 ms on Windows.

On Windows, listing takes about 2.0 to 2.3 times as long as the bare system calls; `qtx_bench floor` measures both. The NTFS file table of the test machine, 1.4 million records, was read and indexed through the helper in 3.4 s (about 415,000 records/s). The first read was slower, at about 170,000 records/s, and another machine of the same kind managed only 120,000.

Measure it yourself, on your own folder if you like:

```
build/bench/qtx_bench all
build/bench/qtx_bench list D:\Photos
build/bench/qtx_bench mft C:\        (Windows only; asks for permission)
```

Beside other programs, timed from outside on the shared Windows test machine (medians of 3 runs, 2 January 2027; less is better):

| What | QtExplorer | File Explorer | Arke 0.15.2 |
|---|---|---|---|
| Start with a folder of 20,000 files, until they are visible | **133 ms** | 1,337 ms | 264 ms |
| Another folder while it runs, 2,000 files | 129 ms (2 runs) | 1,219 ms | **88 ms** |
| Copy 1,000 small files | **801 ms** | 6,094 ms | 6,632 ms |
| Delete 500 files to the Recycle Bin | 1,533 ms | 2,078 ms | **521 ms** |
| Memory with 20,000 files open | 133 MB | 48 MB | **28 MB** |
| Processor time until nothing changes any more | 24.3 s | 1.9 s | **1.2 s** |

QtExplorer was indexing the drive for the first time in each of these runs, which takes processor time and memory. The machines differ: on a quicker one Arke copied the same files in 507 ms and QtExplorer in 588 ms. A machine without a graphics card says little about a laptop.

To compare it with File Explorer, Arke, Rusty Files and Glint on your own computer, double-click `compare\run-compare.cmd` in the Windows package. [How that works and what it cannot tell](bench/compare/README.md).

## How it works

```
engine/    no Qt: listing, sorting, index, search, NTFS reader, file operations
helper/    small Windows program that reads the NTFS file table with administrator rights
app/       Qt Widgets
  view/        list and grid that draw items instead of making an object for each
  shell/       window, tabs, address bar, sidebar, commands
  ops/ preview/ treemap/ images/ overlay/   one feature each, unaware of each other
  integration/ joins them to a window
  media/       plugin for video, audio and PDF, loaded when first needed
bench/     qtx_bench and its budgets
tests/     engine and interface tests
```

- **Workers make the rows.** A folder is read, sorted and turned into an immutable snapshot on a worker. The interface thread only swaps a pointer. A newer request cancels the older one, and a network drive that hangs holds up only its own tab.
- **The view computes positions.** Where row 90,000 is, is arithmetic, so scrolling costs the same for ten files and for a million.
- **One compact index per drive.** Names lie in one block of memory beside fixed-size records, with the totals of every folder ready. It is saved, loaded at the next start and then refreshed. Folders you open and operations you run correct it on the way. Drives are not watched as a whole, so the index has an age, and the window shows it.
- **NTFS file table, on request.** *Index drive faster* in the command palette starts the helper after Windows has asked for permission. The app itself never runs as administrator, and it checks everything the helper sends. The index then also lists names of files you may not be able to open. Without permission, the normal scan is used.

## Keyboard

| Keys | |
|---|---|
| Ctrl+F, Ctrl+E, F3 | Search. Tab switches between this folder and everywhere, Ctrl+Enter shows the result in its folder |
| Ctrl+K | Go to a folder or run a command |
| Ctrl+L, Alt+D, F4 | Edit the address |
| Ctrl+Shift+F | Filter this folder |
| Alt+Left, Alt+Right, Alt+Up | Back, forward, up. Backspace also goes back |
| Alt+Home, F5 | Home, refresh |
| Enter, Ctrl+Enter | Open, open in a new tab |
| Ctrl+T, Ctrl+W, Ctrl+Shift+T | New tab, close tab, reopen closed tab |
| Ctrl+Tab, Ctrl+1 to Ctrl+9 | Next tab, go to a tab |
| Ctrl+N, F11 | New window, full screen |
| Ctrl+C, Ctrl+X, Ctrl+V | Copy, cut, paste |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| F2, Ctrl+Shift+N | Rename, new folder |
| Delete, Shift+Delete | Delete, delete permanently |
| Space, Alt+P | Enlarge the preview, show the preview pane |
| Ctrl+Shift+M | Map |
| Ctrl+Shift+1, 2, 3, 5, 6 | Large, medium and small grid, list, details |
| Ctrl+H, Ctrl+B | Hidden items, sidebar |
| Ctrl+Shift+C | Copy path |
| F6 | Next part of the window |
| F1 | The full list |

## Build

Use Qt 6.11.2 or newer if you can: older versions have known security flaws in SVG files, and the preview opens those.

CMake 3.21, a C++20 compiler (GCC, Clang, MSVC or MinGW) and Qt 6.4 or newer with Widgets and Svg. Qt Multimedia and Qt PDF are optional; without them the preview says what is missing.

Windows:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.11.3/msvc2022_64
cmake --build build
cmake --install build --prefix dist    # a folder that runs on any PC
dist\bin\QtExplorer.exe
```

Ubuntu:

```sh
sudo apt install ninja-build qt6-base-dev libqt6svg6-dev qt6-multimedia-dev qt6-pdf-dev libgl1-mesa-dev
cmake -S . -B build -G Ninja && cmake --build build
build/app/QtExplorer
```

Tests: `ctest --test-dir build`, or with `-LE bench` to leave out the speed checks. For a run with sanitizers, configure another directory with `-DQTX_SANITIZE=address,undefined`.

## Windows

Every push is built and tested with MSVC and MinGW on Windows Server 2025, with administrator rights and a real NTFS drive. Proven there:

- The NTFS file table agrees with a walk through the folders: a test tree of 6,229 entries with hard links, junctions, long and unusual names without a difference, read directly and through the real helper. In `C:\Windows`, with 212,000 entries, about 20 files differed, nearly all of them logs and databases that Windows writes to all the time.
- Copy, move, rename, delete and the Recycle Bin through Windows, with undo and redo, name conflicts, cancelling, files in use and long paths.
- The clipboard formats that Windows Explorer uses.
- The MSVC package starts without Qt installed, shows its window and closes cleanly.

Nobody has tried these yet:

- the permission prompt itself (the test machine already has administrator rights)
- the desktop of Windows 10 and 11, and dragging to and from Windows Explorer by hand
- thumbnails from the Windows shell, for file types the app does not read itself
- files that are online only, such as in OneDrive, and network shares on another computer
- high contrast, screen readers and mixed display scaling
- long paths where Windows has them turned off

---

<div align="center">

Made with Qt by [@passman300](https://github.com/passman300)

</div>
