// Small painted icons for the transport and timeline buttons (in, out,
// marker, ...). Drawn in the palette's text colour so they suit light and
// dark themes, at 1x and 2x for high-DPI screens.
#pragma once

#include <QIcon>

namespace icons {
QIcon inPoint();
QIcon outPoint();
QIcon clearInOut();
QIcon addMarker();
QIcon removeMarker();
QIcon previousMarker();
QIcon nextMarker();
} // namespace icons
