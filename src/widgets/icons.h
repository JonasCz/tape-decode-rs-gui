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
QIcon loop();         // loop in/out
QIcon reset();        // counter-clockwise arrow: revert to the default
QIcon warning();      // last error (transport bar)
QIcon play();         // ▶
QIcon pause();        // ❚❚
QIcon volume();       // speaker with sound waves (audio on)
QIcon muted();        // speaker with a cross (audio muted)
QIcon sidebarLeft();  // window with a left panel (Decode Settings)
QIcon sidebarRight(); // window with a right panel (Scopes)
QIcon panelBottom();  // window with a bottom panel (Timeline)
QIcon legend();       // circled "i": what the colours mean
QIcon exportOut();    // an arrow leaving an open box (Quick Export)
QIcon revert();       // undo arrow: reset a setting to its default
QIcon copy();         // two sheets: copy to the clipboard
} // namespace icons
