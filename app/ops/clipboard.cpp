#include "ops/clipboard.h"

#include "core/os.h"
#include "ops/optext.h"

#include <QMimeData>
#include <QUrl>

using namespace Qt::StringLiterals;

namespace clipboard {

namespace {

constexpr auto kGnome = "x-special/gnome-copied-files"_L1; // "copy" or "cut", then one URL per line
constexpr auto kKde = "application/x-kde-cutselection"_L1; // "1" for cut, beside text/uri-list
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
    return QUrl::fromEncoded("file://" + QByteArray::fromStdString(optext::toEngine(path)).toPercentEncoding("/"));
#endif
}

QString pathOf(const QUrl &url)
{
    if (!url.isLocalFile())
        return {};
#ifdef Q_OS_WIN
    const std::string path = optext::toEngine(url.toLocalFile());
#else
    const std::string path = QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1()).toStdString();
#endif
    return optext::fromEngine(qtx::normalizePath(path));
}

} // namespace

QMimeData *make(const QStringList &paths, Intent intent)
{
    QList<QUrl> urls;
    urls.reserve(paths.size());
    for (const QString &p : paths)
        urls.push_back(urlOf(p));
    auto *mime = new QMimeData;
    mime->setUrls(urls);
    if (intent == Intent::Drag)
        return mime; // the drag itself carries the action
    const bool cut = intent == Intent::Cut;
#ifdef Q_OS_WIN
    const quint32 effect = cut ? kEffectMove : kEffectCopy | kEffectLink; // little endian, as Windows is
    mime->setData(kDropEffect, QByteArray(reinterpret_cast<const char *>(&effect), sizeof(effect)));
#else
    QByteArray gnome = cut ? "cut" : "copy";
    for (const QUrl &u : urls)
        gnome += '\n' + u.toEncoded();
    mime->setData(kGnome, gnome);
    mime->setData(kKde, cut ? "1" : "0");
#endif
    return mime;
}

Files read(const QMimeData *mime)
{
    Files out;
    if (!mime)
        return out;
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

} // namespace clipboard
