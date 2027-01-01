#include "preview/format.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QLocale>

QString sizeText(quint64 bytes)
{
    const auto shown = qint64(qMin<quint64>(bytes, quint64(std::numeric_limits<qint64>::max())));
    return QLocale().formattedDataSize(shown, 1, QLocale::DataSizeTraditionalFormat)
        .replace(QLatin1String("kB"), QLatin1String("KB"));
}

QString dateText(qint64 mtimeMs)
{
    if (!mtimeMs)
        return {};
    const QDateTime when = QDateTime::fromMSecsSinceEpoch(mtimeMs);
    const QDate today = QDate::currentDate();
    const QString time = when.toString(QStringLiteral("HH:mm"));
    if (when.date() == today)
        return QCoreApplication::translate("Format", "Today %1").arg(time);
    if (when.date() == today.addDays(-1))
        return QCoreApplication::translate("Format", "Yesterday %1").arg(time);
    return QLocale().toString(when.date(), QLocale::ShortFormat) + QLatin1Char(' ') + time;
}

QString lengthText(qint64 ms)
{
    const qint64 s = qMax<qint64>(ms, 0) / 1000;
    const auto two = [](qint64 v) { return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0')); };
    return s >= 3600 ? QStringLiteral("%1:%2:%3").arg(s / 3600).arg(two(s / 60 % 60), two(s % 60))
                     : QStringLiteral("%1:%2").arg(s / 60).arg(two(s % 60));
}
