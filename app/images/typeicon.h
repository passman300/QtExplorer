#pragma once

#include "theme/theme.h"

#include <QPixmap>

// The drawn icon for a type, px device pixels square, in the current theme. UI thread.
// Cached, so a call from a paint event costs one lookup.
QPixmap typeIconPixmap(Tok type, uint16_t attrs, int px);
