// Audio track list (plan §4.6 "Multiple sidecars", §4.9): sidecar files and
// HiFi RF captures, with per-track enable, title, language and offset (mapped
// to output audio tracks on export) and the HiFi decoder options.
#pragma once

#include <QDialog>
#include <QJsonObject>

class AudioEngine;
class QTableWidget;
class QGroupBox;
class QComboBox;
class QDoubleSpinBox;
class QCheckBox;
class QLabel;
struct HiFiParams;

class AudioTracksDialog : public QDialog
{
    Q_OBJECT
public:
    AudioTracksDialog(AudioEngine *audio, QWidget *parent = nullptr);

    // Format and rate of a HiFi RF capture from its name; asks for the rate
    // when the name states none. False when the user cancelled.
    static bool resolveHiFi(QWidget *parent, const QString &path, HiFiParams *params);
    // File chooser + resolveHiFi; empty when cancelled.
    static QString chooseHiFi(QWidget *parent, const QString &dir, HiFiParams *params);

private:
    void reload();
    void apply();
    void add();
    void addHiFi();
    void remove();
    void showHiFi();   // load the selected track's HiFi options into the editor
    void applyHiFi();  // editor -> track (reopens the source)
    AudioEngine *m_audio;
    QTableWidget *m_table;
    bool m_loading = false;
    QJsonObject m_defaults;
    QGroupBox *m_hifiBox;
    QComboBox *m_hFormat;
    QDoubleSpinBox *m_hRate;
    QComboBox *m_hStandard;
    QComboBox *m_hMode;
    QDoubleSpinBox *m_hGain;
    QCheckBox *m_hExpander;
    QCheckBox *m_hDeemph;
    QCheckBox *m_hHeadSwitch;
    QComboBox *m_hDoc;
    QLabel *m_hInfo;
};
