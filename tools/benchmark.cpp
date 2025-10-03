// Command-line benchmark for the indexing back ends.
//
//   qtexplorer_bench <path-or-drive> [--mft] [--baseline]
//
// Prints entries, elapsed time and entries/second for each method so the numbers
// quoted in the README can be reproduced. --mft needs an elevated shell and an
// NTFS drive root such as C:/. --baseline also times a plain QDirIterator walk,
// which is roughly what a naive file manager does.
#include "dirscanner.h"
#include "mftscanner.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QTextStream>

static void report(QTextStream &out, const char *label, quint64 entries, qint64 ms)
{
    const double secs = ms / 1000.0;
    out << QString("%1: %2 entries in %3 s (%4 entries/s)\n")
               .arg(label, -22).arg(entries).arg(secs, 0, 'f', 2)
               .arg(secs > 0 ? quint64(entries / secs) : 0);
    out.flush();
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QStringList args = app.arguments();
    if (args.size() < 2) {
        out << "usage: qtexplorer_bench <path-or-drive> [--mft] [--baseline]\n";
        return 2;
    }
    const QString root = args.at(1);

    if (args.contains("--baseline")) {
        QElapsedTimer t;
        t.start();
        quint64 n = 0;
        QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            it.fileInfo().size(); // a file manager needs the size, which costs a stat
            ++n;
        }
        report(out, "QDirIterator baseline", n, t.elapsed());
    }

    {
        ScanControl ctl;
        QElapsedTimer t;
        t.start();
        const FileIndex idx = scanDirectory(root, ctl);
        report(out, "Parallel dir scan", idx.size(), t.elapsed());
        out << "  total size: " << idx.totalSize(idx.root()) / (1024 * 1024) << " MiB\n";
    }

    if (args.contains("--mft")) {
        const MftProbe probe = probeMft(root.left(2));
        if (!probe.canOpenRaw) {
            out << "MFT scan unavailable: " << probe.reason << "\n";
            return 1;
        }
        ScanControl ctl;
        FileIndex idx;
        QString err;
        QElapsedTimer t;
        t.start();
        if (!scanMft(root.left(2), ctl, idx, err)) {
            out << "MFT scan failed: " << err << "\n";
            return 1;
        }
        report(out, "NTFS MFT scan", idx.size(), t.elapsed());
    }
    return 0;
}
