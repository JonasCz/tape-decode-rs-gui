// The top of the settings dock: the RF capture ("Source": file, input format,
// RF rate, tape profile, what the file looks like with them) and its
// same-clock audio ("Audio": sidecar file, HiFi RF capture, A/V offset).
// Replaces the former Open dialog: MainWindow opens the capture as soon as a
// file is chosen and reopens it when the format or rate changes.
#pragma once

#include <QTimer>
#include <QWidget>

#include "engine/tdcore.h"

class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QToolButton;

class SourcePanel : public QWidget
{
    Q_OBJECT
public:
    explicit SourcePanel(QWidget *parent = nullptr);

    // The tape profile combo and its ⋯ menu button (owned by MainWindow).
    void setProfileWidgets(QComboBox *combo, QToolButton *menuButton);

    // Shows a capture's file, format and rate (no signals).
    void setInput(const QString &path, td::InputFormat format, double rfHz);
    QString path() const;
    td::InputFormat format() const;
    double rfHz() const;
    // The second summary line: what was guessed.
    void setHint(const QString &hint);

    // The audio fields show the open capture's tracks (no signals).
    void setSidecarPath(const QString &path);
    void setHiFiPath(const QString &path);
    void setCaptureOpen(bool open);
    QDoubleSpinBox *offsetBox() const { return m_offset; }
    QLabel *offsetLabel() const { return m_offsetLabel; }

    // Expand the Source section and put the focus on the input format.
    void reveal();

    // QSettings "open/format", "open/rateMHz": the values a new file starts from.
    void rememberInput() const;

signals:
    void browseRequested();                 // the folder button of the file row
    void pathEntered(const QString &path);  // Enter in the file field
    void inputChanged();                    // format or rate changed by the user
    void sidecarChosen(const QString &path); // empty: remove the sidecar track
    void hifiChosen(const QString &path);    // empty: remove the HiFi track

private:
    QWidget *addSection(const QString &key, const QString &title, QGridLayout **grid);
    QLineEdit *addFileRow(QGridLayout *grid, int row, const QString &label, const QString &tip, QToolButton **button);
    void updateSummary();
    void browseSidecar();
    void browseHiFi();

    QLineEdit *m_path = nullptr;
    QComboBox *m_format = nullptr;
    QDoubleSpinBox *m_rate = nullptr;
    QGridLayout *m_sourceGrid = nullptr;
    QLabel *m_summary = nullptr;
    QString m_hint;
    QLineEdit *m_sidecar = nullptr;
    QLineEdit *m_hifi = nullptr;
    QToolButton *m_sidecarButton = nullptr;
    QToolButton *m_hifiButton = nullptr;
    QLabel *m_hifiSummary = nullptr;
    QDoubleSpinBox *m_offset = nullptr;
    QLabel *m_offsetLabel = nullptr;
    QToolButton *m_sourceHeader = nullptr;
    QString m_sidecarShown, m_hifiShown; // what the tracks are (setSidecarPath/setHiFiPath)
    QTimer m_inputTimer;                 // debounces rate steps
    bool m_updating = false;
};
