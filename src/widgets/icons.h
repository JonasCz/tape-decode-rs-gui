// Small painted icons for the transport and timeline buttons (in, out,
// marker, ...). Drawn in the palette's text colour so they suit light and
// dark themes, at 1x and 2x for high-DPI screens.
#pragma once

#include <QIcon>

namespace icons {
QIcon stepBack();     // ◀| one frame back
QIcon stepForward();  // |▶ one frame forward
QIcon goToStart();    // |◀◀
QIcon goToEnd();      // ▶▶|
QIcon inPoint();
QIcon outPoint();
QIcon clearInOut();
QIcon addMarker();
QIcon removeMarker();
QIcon previousMarker();
QIcon nextMarker();
QIcon preview();      // ▶ over a time bar: play a few seconds
QIcon loop();         // loop in/out
QIcon reset();        // counter-clockwise arrow: revert to the default
QIcon warning();      // last error (status bar)
} // namespace icons
