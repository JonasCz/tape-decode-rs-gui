// One row layout for the whole Decode Settings dock (Preset row, Source,
// Audio Tracks and the settings groups): a label column of one shared
// width, the field, and one trailing accessory column (folder button, ▾
// menu, reset button). Labels wrap onto more lines when the column is narrow.
#pragma once

#include <QString>

class QGridLayout;
class QLabel;
class QToolButton;
class QWidget;

namespace rowlayout {

struct Section
{
    QWidget *box = nullptr;      // header + body
    QToolButton *header = nullptr;
    QWidget *body = nullptr;
    QGridLayout *grid = nullptr; // the rows (in body)
};

// A collapsible section: a bold header with a disclosure arrow over a grid of
// rows. `stateKey`: QSettings key remembering the expanded state (empty: not
// remembered).
Section makeSection(const QString &title, const QString &stateKey, bool defaultExpanded);
// Expand or collapse (as a click on the header would).
void setExpanded(const Section &s, bool on);
// A grid of rows in `body` (an existing widget without a layout). topLevel:
// not in a section (the Preset row): less indent, same field column.
QGridLayout *makeGrid(QWidget *body, bool topLevel = false);
// Appends a row: label, field, optional accessory. Returns the row index.
int addRow(QGridLayout *grid, QWidget *label, QWidget *field, QWidget *accessory = nullptr);
// A row label (wraps when narrow), its buddy gets the focus on the mnemonic and is
// named after it for screen readers.
QLabel *makeLabel(const QString &text, QWidget *buddy = nullptr);
// A small auto-raise button for the accessory column.
QToolButton *accessoryButton();
// Gives every row grid under `root` the same label column width: the widest
// label, or less when `width` (the room for a row, e.g. the scroll area's
// viewport) is too small (labels wrap then).
void align(QWidget *root, int width = -1);

} // namespace rowlayout
