#pragma once

#include <QString>

// Shared wording for sizes, dates and times in the preview and the map.
QString sizeText(quint64 bytes);     // "1.2 GB"
QString dateText(qint64 mtimeMs);    // "Today 14:32", "Yesterday 09:10", else the short date
QString lengthText(qint64 ms);       // "3:07", "1:02:03"
