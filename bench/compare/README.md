# Comparing file managers

`qtx_compare.exe` opens File Explorer, QtExplorer, Arke, Rusty Files and Glint in turn and times them by watching the screen. It treats all of them alike and asks none of them for its own numbers.

## Run it

1. Install the apps that you want to compare (see below) and close them, also beside the clock. Start each once by hand first, so that welcome pages are out of the way, and leave it open until it has finished indexing. Some apps, QtExplorer among them, index the drive at the first start, and that would take time from every later test.
2. Plug the laptop in and close other programs.
3. Double-click `run-compare.cmd`, press Enter, and keep your hands off the mouse and the keyboard.
4. The report opens by itself. It is also in `results\`, as `report.html`, `results.csv` and `results.json`.

**Esc stops** the comparison, cleans up and still writes a report.

The console tells before the start which apps were found. For one that was not, add its path to `apps.json`, with every `\` written twice: `"path": "D:\\Tools\\Glint.exe"`.

| Option | Meaning |
|---|---|
| `--runs 10` | more repetitions (normally 5) |
| `--apps explorer,qtexplorer` | only these |
| `--tests small,large` | only these: `small`, `medium`, `large`, `running`, `copy` |
| `--delete` | also measure deleting; see below |
| `--sizes 100,10000,100000` | files in the small, medium and large folder |
| `--no-pictures` | no screenshots in the report |
| `--list` | only show what was found |
| `--self-test` | only check the measuring itself |

Options go after the command: `run-compare.cmd --runs 10 --delete`.

## Where to get the other apps

This tool installs and downloads nothing. Use only these addresses:

| App | Official source | Also |
|---|---|---|
| Arke | https://github.com/Koimsurai/Arke | `scoop bucket add arke https://github.com/Koimsurai/scoop-bucket`, `scoop install arke/arke` |
| Rusty Files | https://github.com/gelenmedya/rustyfiles | Scoop bucket `gelenmedya/scoop-rustyfiles` |
| Glint | https://github.com/shadijhade/glint | `winget install shadijhade.Glint` |

> **Warning.** The authors report copies that carry malware: `arke-explorer.com` and `github.com/arke-file-explorer` for Arke, and `rustyfiles.org` for Rusty Files. Do not download from them. The report lists the SHA-256 of every program it ran, to compare with the one on the release page.

## What the numbers mean

Less is better everywhere.

| Number | Measured |
|---|---|
| Window | from starting the program until its window is on the screen |
| Files visible | until the window shows at least a fifth of what the finished window has more than the same app with an empty folder |
| 98 % finished | from when on 98 % of the window stayed as it is at the end |
| Finished | the last visible change, once nothing changed for 1.5 s and the app is not computing. An app that computes for 8 s without showing anything new also counts as finished, with a note |
| Already open | the program is started again with another folder while it runs |
| Memory | private working set of every process the app started, 5 s after it finished |
| Processor time | of those processes, until the app counted as finished |
| Idle | share of one core over the following 5 s |
| Copy | from Ctrl+V until all files are there with their full size; the content of a sample is compared |
| Delete | from the Delete key until the folder is empty |

Times come from Desktop Duplication, which says when Windows showed each picture. Without it the tool falls back to reading the screen with GDI and says so.

The order is random in each round. The table shows the median and the lowest and highest run. The first start of each app in the session stands by itself: less of the app was in memory then, but **it is not a cold start**, because nothing was cleared. A winner is named only if there are at least three runs each and the ranges do not overlap.

A run does not count, and the report says why, if nothing happened in time, if the app showed a message or another folder, if its window was covered, or if somebody used the mouse or the keyboard.

Before each comparison the tool measures a window of its own that paints at times it writes down. The error stands in the report. It should be below two frames.

## Limits

- **File Explorer has a head start.** It is part of the desktop and always runs, so its "start" only opens a window. The test "already open" is the fairest one against it. Its memory and processor time are only the increase, and include what the desktop did meanwhile.
- **Arke, Rusty Files and Glint can stay in the background** after closing and then open faster. Here they are ended after each run, so the starts are real program starts. "Already open" shows the other side.
- **Restored tabs count.** An app that opens its last tabs again does more work. Set this alike in all of them.
- **Window sizes are made alike**, as far as an app remembers a size, and set back at the end. The first run still has the old size. The report lists the sizes.
- **"Finished" can hang on a detail**, such as a scroll bar that fades out a second later, or the counter of an app that is indexing the drive. Then the report says how small the last change was. Look at "98 % finished" too.
- **Settings differ**: details or icons, previews, sizes of folders, hidden files. The pictures in the report show what was on the screen.
- **Folders are new and in Windows' cache.** Old folders on a full disk take longer in every app. An app that indexes the drive may not have these folders in its index yet.
- **Defender** reads new files and programs that it does not know. It can slow down a new or unsigned program more than a known one.
- **Copies are in the cache** when they count as done, not necessarily on the disk.
- Watching costs some processor time, the same for every app.
- Some apps do not tell other programs which folder they show. Then the opening times count with a note, but no keys are sent, so copying and deleting are not measured.
- An app from the Microsoft Store may start through Windows itself. Then the tool cannot tell that the window is its own. Use the installer or the portable version.
- The shared machines of the automated build have no graphics card, and their numbers say little about a laptop.

## What it touches

- It makes its files in a folder `qtx-compare-…` below your temporary folder and deletes that at the end. After a crash, the next run does it.
- It closes only windows that it opened and ends only programs that it started. It never ends `explorer.exe`.
- The copy test uses the clipboard. Text in it comes back afterwards, anything else is lost.
- `--delete` uses the real Recycle Bin. Afterwards the tool removes from it exactly the files that came from its own folder.
- Each app is opened once before and once after the comparison to change its window size and to set it back.
- Each app may remember the test folders in its history or its last tabs.
- Screenshots show the app's sidebar, so look at them before you share a report, or use `--no-pictures`.
