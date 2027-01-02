#include "ops/clipboard.h"

#include "core/os.h"
#include "view/format.h"
#include "ops/optext.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QThread>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace Qt::StringLiterals;

namespace clipboard {

namespace {

constexpr auto kGnome = "x-special/gnome-copied-files"_L1; // "copy" or "cut", then one URL per line
constexpr auto kKde = "application/x-kde-cutselection"_L1; // "1" for cut, beside text/uri-list
constexpr auto kMark = "application/x-qtx-mark"_L1;
constexpr auto kUriList = "text/uri-list"_L1;
#ifdef Q_OS_WIN
constexpr auto kDropEffect = "application/x-qt-windows-mime;value=\"Preferred DropEffect\""_L1;
constexpr quint32 kEffectCopy = 1, kEffectMove = 2, kEffectLink = 4;
#endif

// From the raw bytes: a name that is not valid UTF-8 would not survive QUrl::fromLocalFile.
QUrl urlOf(const QString &path)
{
#ifdef Q_OS_WIN
    return QUrl::fromLocalFile(path);
#else
    return QUrl::fromEncoded("file://" + QByteArray::fromStdString(toNative(path)).toPercentEncoding("/"));
#endif
}

#ifndef Q_OS_WIN
// Keeps the list as text. QMimeData would turn it into a QUrl for every file, and freeing
// 100,000 of those takes 20 ms on the UI thread.
class FileMime : public QMimeData {
public:
    explicit FileMime(QByteArray list) : list_(std::move(list)) {}
    bool hasFormat(const QString &type) const override { return type == kUriList || QMimeData::hasFormat(type); }
    QStringList formats() const override { return QStringList(kUriList) + QMimeData::formats(); }

protected:
    QVariant retrieveData(const QString &type, QMetaType preferred) const override
    {
        return type == kUriList ? QVariant(list_) : QMimeData::retrieveData(type, preferred);
    }

private:
    const QByteArray list_;
};
#endif

QString pathOf(const QUrl &url)
{
    if (!url.isLocalFile())
        return {};
#ifdef Q_OS_WIN
    const std::string path = toNative(url.toLocalFile());
#else
    const std::string path = QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1()).toStdString();
#endif
    return toQString(qtx::normalizePath(path));
}

} // namespace

QMimeData *make(const QStringList &paths, Intent intent, const QByteArray &mark)
{
#ifdef Q_OS_WIN
    auto *mime = new QMimeData;
    QList<QUrl> urls; // which Qt looks at again for every format that it offers
    urls.reserve(paths.size());
    for (const QString &p : paths)
        urls.push_back(urlOf(p));
    mime->setUrls(urls);
#else
    QByteArray list, gnome = intent == Intent::Cut ? "cut" : "copy";
    for (const QString &p : paths) {
        const QByteArray url = urlOf(p).toEncoded();
        list += url + "\r\n";
        gnome += '\n' + url;
    }
    auto *mime = new FileMime(list);
#endif
    if (!mark.isEmpty())
        mime->setData(kMark, mark);
    if (intent == Intent::Drag)
        return mime; // the drag itself carries the action
    const bool cut = intent == Intent::Cut;
#ifdef Q_OS_WIN
    const quint32 effect = cut ? kEffectMove : kEffectCopy | kEffectLink; // little endian, as Windows is
    mime->setData(kDropEffect, QByteArray(reinterpret_cast<const char *>(&effect), sizeof(effect)));
#else
    mime->setData(kGnome, gnome);
    mime->setData(kKde, cut ? "1" : "0");
#endif
    return mime;
}

bool hasFiles(const QMimeData *mime) { return mime && (mime->hasFormat(kGnome) || mime->hasUrls()); }

QByteArray markOf(const QMimeData *mime) { return mime ? mime->data(kMark) : QByteArray(); }

Bulk bulkOf(const QMimeData *mime)
{
#ifdef Q_OS_WIN
    return {{}, {}, mime->urls()};
#else
    return {mime->data(kUriList), mime->data(kGnome), {}};
#endif
}

Files read(const QMimeData *mime)
{
    Files out;
    if (!mime)
        return out;
    out.mark = markOf(mime);
    const QByteArray gnome = mime->data(kGnome);
    if (!gnome.isEmpty()) {
        const QList<QByteArray> lines = gnome.split('\n');
        out.cut = lines.front().trimmed() == "cut";
        for (qsizetype i = 1; i < lines.size(); ++i) {
            if (const QString p = pathOf(QUrl::fromEncoded(lines[i].trimmed())); !p.isEmpty())
                out.paths.push_back(p);
        }
        if (!out.paths.isEmpty())
            return out;
    }
    for (const QUrl &u : mime->urls()) {
        if (const QString p = pathOf(u); !p.isEmpty())
            out.paths.push_back(p);
    }
    out.cut = mime->data(kKde).startsWith('1');
#ifdef Q_OS_WIN
    const QByteArray effect = mime->data(kDropEffect);
    if (effect.size() >= 4) {
        quint32 v = 0;
        memcpy(&v, effect.constData(), sizeof(v));
        out.cut = (v & kEffectMove) && !(v & kEffectCopy);
    }
#endif
    return out;
}

static bool systemHasFiles() // without opening it
{
#ifdef Q_OS_WIN
    return QGuiApplication::platformName() == "windows"_L1 && IsClipboardFormatAvailable(CF_HDROP);
#else
    return false;
#endif
}

bool holdsFiles() { return hasFiles(QGuiApplication::clipboard()->mimeData()) || systemHasFiles(); }

Files read()
{
    Files out = read(QGuiApplication::clipboard()->mimeData());
    for (int i = 0; out.paths.isEmpty() && i < 10 && systemHasFiles(); ++i) {
        QThread::msleep(10);
        out = read(QGuiApplication::clipboard()->mimeData());
    }
    return out;
}

} // namespace clipboard
