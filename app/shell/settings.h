#pragma once

#include "listing/dirview.h"
#include "theme/theme.h"
#include "view/fileview.h"

#include <QByteArray>
#include <QStringList>

// What survives a restart. A plain value: loaded once, saved from a worker.
struct Settings {
    QByteArray geometry;
    QStringList tabs;
    int activeTab = 0;
    FileView::Mode mode = FileView::Mode::Details;
    Columns columns;
    qtx::SortKey sortKey = qtx::SortKey::Name;
    bool sortDescending = false, showHidden = false;
    Theme::Mode theme = Theme::Mode::System;
    int sidebarWidth = 216, previewWidth = 320;
    bool sidebar = true, sidebarFiles = false, preview = false;
    QStringList pins;
    QStringList searches, recent; // texts and folders, newest first

    static Settings load();
    void save() const; // any thread
};
