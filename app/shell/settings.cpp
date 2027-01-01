#include "shell/settings.h"

#include <QSettings>

using namespace Qt::StringLiterals;

namespace {

// Values written by hand or by another version must not become invalid enumerators.
template <typename E>
E readEnum(const QSettings &s, const QString &key, E fallback, E last)
{
    bool ok = false;
    const int value = s.value(key).toInt(&ok);
    return ok && value >= 0 && value <= int(last) ? E(value) : fallback;
}

int readWidth(const QSettings &s, const QString &key, int fallback, int low, int high)
{
    bool ok = false;
    const int value = s.value(key).toInt(&ok);
    return ok ? qBound(low, value, high) : fallback;
}

} // namespace

Settings Settings::load()
{
    const QSettings s;
    Settings v;
    v.geometry = s.value(u"window/geometry"_s).toByteArray();
    v.tabs = s.value(u"window/tabs"_s).toStringList();
    v.activeTab = s.value(u"window/activeTab"_s).toInt();
    v.mode = readEnum(s, u"view/mode"_s, v.mode, FileView::Mode::GridLarge);
    v.columns.date = readWidth(s, u"view/dateWidth"_s, v.columns.date, 60, 600);
    v.columns.type = readWidth(s, u"view/typeWidth"_s, v.columns.type, 60, 600);
    v.columns.size = readWidth(s, u"view/sizeWidth"_s, v.columns.size, 60, 600);
    v.sortKey = readEnum(s, u"view/sort"_s, v.sortKey, qtx::SortKey::Type);
    v.sortDescending = s.value(u"view/descending"_s, false).toBool();
    v.showHidden = s.value(u"view/hidden"_s, false).toBool();
    v.theme = readEnum(s, u"view/theme"_s, v.theme, Theme::Mode::Dark);
    v.sidebarWidth = readWidth(s, u"sidebar/width"_s, v.sidebarWidth, 160, 360);
    v.sidebar = s.value(u"sidebar/visible"_s, true).toBool();
    v.sidebarFiles = s.value(u"sidebar/files"_s, false).toBool();
    v.pins = s.value(u"sidebar/pins"_s).toStringList();
    v.previewWidth = readWidth(s, u"preview/width"_s, v.previewWidth, 240, 560);
    v.preview = s.value(u"preview/visible"_s, false).toBool();
    v.searches = s.value(u"history/searches"_s).toStringList().mid(0, 8);
    v.recent = s.value(u"history/folders"_s).toStringList().mid(0, 30);
    return v;
}

void Settings::save() const
{
    QSettings s;
    s.setValue(u"window/geometry"_s, geometry);
    s.setValue(u"window/tabs"_s, tabs);
    s.setValue(u"window/activeTab"_s, activeTab);
    s.setValue(u"view/mode"_s, int(mode));
    s.setValue(u"view/dateWidth"_s, columns.date);
    s.setValue(u"view/typeWidth"_s, columns.type);
    s.setValue(u"view/sizeWidth"_s, columns.size);
    s.setValue(u"view/sort"_s, int(sortKey));
    s.setValue(u"view/descending"_s, sortDescending);
    s.setValue(u"view/hidden"_s, showHidden);
    s.setValue(u"view/theme"_s, int(theme));
    s.setValue(u"sidebar/width"_s, sidebarWidth);
    s.setValue(u"sidebar/visible"_s, sidebar);
    s.setValue(u"sidebar/files"_s, sidebarFiles);
    s.setValue(u"sidebar/pins"_s, pins);
    s.setValue(u"preview/width"_s, previewWidth);
    s.setValue(u"preview/visible"_s, preview);
    s.setValue(u"history/searches"_s, searches);
    s.setValue(u"history/folders"_s, recent);
    s.sync();
}
