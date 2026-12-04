// Sidecar audio track list (plan §4.6 "Multiple sidecars"): per-track enable,
// title, language and offset, mapped to output audio tracks on export.
#pragma once

#include <QDialog>

class AudioEngine;
class QTableWidget;

class AudioTracksDialog : public QDialog
{
    Q_OBJECT
public:
    AudioTracksDialog(AudioEngine *audio, QWidget *parent = nullptr);

private:
    void reload();
    void apply();
    void add();
    void remove();
    AudioEngine *m_audio;
    QTableWidget *m_table;
    bool m_loading = false;
};
