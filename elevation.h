#ifndef ELEVATION_H
#define ELEVATION_H

#include <QStringList>

namespace Elevation {

// True when the process already has administrator rights (always true off Windows).
bool isElevated();

// Relaunches this executable through the UAC prompt with 'args'. Returns false
// if the user declined or the launch failed; the caller keeps running either way
// and should quit only on true.
bool relaunchElevated(const QStringList &args);

} // namespace Elevation

#endif // ELEVATION_H
