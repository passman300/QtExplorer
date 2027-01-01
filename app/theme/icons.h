#pragma once

#include "theme/theme.h"

#include <QPixmap>

class QPainter;

// Every icon is a path on a 16 x 16 grid, rendered once per colour, size and pixel ratio.
enum class Glyph : uint8_t {
    Back, Forward, Up, Refresh, Home, Desktop, Document, Download, Picture, Music, Film, Drive, Network,
    Bin, Pin, ChevronRight, ChevronDown, Close, Plus, Ellipsis, Filter, Search, Sort, View, Map, Preview,
    NewFolder, Cut, Copy, Paste, Rename, Undo, Check, Warning, Scan,
    Folder, File, ImageFile, VideoFile, AudioFile, DocumentFile, ArchiveFile, CodeFile, ProgramFile,
    LinkMark, LockMark,
    None
};

QPixmap glyphPixmap(Glyph, QColor, int px, qreal devicePixelRatio);
// Centred in the rectangle. px = 0 uses the rectangle's shorter side.
void paintGlyph(QPainter &, const QRect &, Glyph, QColor, int px = 0);

struct FileIcon {
    Glyph glyph;
    Tok color;
};
FileIcon fileIcon(QStringView extension, quint16 attrs); // qtx::Attr bits
