// The top of the Decode Settings dock: the Preset row, the RF capture
// ("Source": file, sample format, sample rate, Recording format, System and Variant, what
// the file looks like with them) and its same-clock audio ("Audio Tracks":
// sidecar file, HiFi RF capture, A/V offset). Replaces the former Open
// dialog: MainWindow opens the capture as soon as a file is chosen and
// reopens it when the sample format or rate changes.
#pragma once

#include <QTimer>
#include <QWidget>

#include "engine/tdcore.h"
#include "settings/rowlayout.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QToolButton;
class PathField;

class SourcePanel : public QWidget
{
    Q_OBJECT
public:
    explicit SourcePanel(QWidget *parent = nullptr);

    // The Preset combo and its ▾ menu button (owned by MainWindow): the first row.
    void setPresetWidgets(QComboBox *combo, QToolButton *menuButton);

    // Shows a capture's file, format and rate (no signals).
    void setInput(const QString &path, td::InputFormat format, double rfHz);
    QString path() const;
    td::InputFormat format() const;
    double rfHz() const;
    // What was guessed from the file name that should be checked (shown as a
    // warning under the fields); empty: nothing to check.
    void setHint(const QString &hint);

    // The tape profile shown by the Format, System and Variant combos: a built-in name
    // or a profile file path (no signals).
    void setTapeProfile(const QString &key);
    void importProfile(const QString &file);
    QString tapeProfile() const { return m_tape; }

    // The audio fields show the open capture's tracks (no signals).
    void setSidecarPath(const QString &path);
    void setHiFiPath(const QString &path);
    void setCaptureOpen(bool open);
    QDoubleSpinBox *offsetBox() const { return m_offset; }
    QLabel *offsetLabel() const { return m_offsetLabel; }

    // Expand the Source section and put the focus on the sample format.
    void reveal();

    // QSettings "open/format", "open/rateMHz": the values a new file starts from.
    void rememberInput() const;

signals:
    void browseRequested();                    // the folder button of the file row
    void pathEntered(const QString &path);     // Enter in the file field
    void inputChanged();                       // format or rate changed by the user
    void importedRfChosen(const QString &path);
    void tapeProfileChosen(const QString &key); // Format / System / Variant / Custom Profile File…
    void sidecarChosen(const QString &path);   // empty: remove the sidecar track
    void hifiChosen(const QString &path);      // empty: remove the HiFi track

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateSummary();
    void updateRowsVisible();
    void fillTapeCombos();
    void appendProfileFiles();
    void formatActivated(int index);
    void chooseTape(const QString &id);
    void browseSidecar();
    void browseHiFi();
    void updateAudioSection();

    rowlayout::Section m_sourceSection, m_audioSection;
    QWidget *m_presetRow = nullptr;
    QGridLayout *m_presetGrid = nullptr;
    PathField *m_path = nullptr;
    QComboBox *m_format = nullptr;
    QDoubleSpinBox *m_rate = nullptr;
    QList<QWidget *> m_inputRow; // format and rate rows: only with a file
    QComboBox *m_system = nullptr;
    QComboBox *m_tapeFormat = nullptr;
    QComboBox *m_variant = nullptr;
    QCheckBox *m_override = nullptr;
    QString m_removePath;
    QString m_tape;              // the tape profile shown
    QLabel *m_summary = nullptr;
    QLabel *m_hintLabel = nullptr;
    QString m_hint;
    PathField *m_sidecar = nullptr;
    PathField *m_hifi = nullptr;
    QToolButton *m_sidecarButton = nullptr;
    QToolButton *m_hifiButton = nullptr;
    QLabel *m_hifiSummary = nullptr;
    QDoubleSpinBox *m_offset = nullptr;
    QLabel *m_offsetLabel = nullptr;
    QToolButton *m_offsetReset = nullptr; // sets the offset back to 0 ms
    QString m_sidecarShown, m_hifiShown; // what the tracks are (setSidecarPath/setHiFiPath)
    bool m_captureOpen = false;
    bool m_hadTracks = false;
    QTimer m_inputTimer;                 // debounces rate steps
    bool m_updating = false;
};
