#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QTimer>
#include <QSet>
#include <QJsonObject>

#include "engine/previewengine.h"

class QLabel;
class QPushButton;
class RfVideo;
class RfPlot;
class SettingsModel;

class RfSpectrumWindow : public QDialog
{
    Q_OBJECT
public:
    RfSpectrumWindow(PreviewEngine *engine, SettingsModel *settings, QWidget *parent, QAction *play = nullptr);
    static QStringList filterKeys();
    void setPlaying(bool playing);
    td::SpecPtr acceptedSpec() const { return m_design.spec; }

signals:
    void pauseRequested();
    void spectrumReady(quint64 sample);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    struct RfGroup;
    static QList<RfGroup> rfGroups();
    void recordUndo(QJsonObject before);
    void undo();
    void redo();
    void restoreEdit(QList<QJsonObject> &from, QList<QJsonObject> &to);
    bool eventFilter(QObject *watched, QEvent *event) override;
    QList<QJsonObject> m_history;
    QList<QJsonObject> m_redoHistory;
    QPushButton *m_undo;
    QPushButton *m_redo;
    void refresh();
    void updateFilters();
    QSet<QString> m_changedKeys;
    QLabel *m_changeCount;
    QPushButton *m_apply;
    QTimer m_redecode;
    struct Design {
        QByteArray options;
        td::SpecPtr spec;
        QString error;
    };
    QFutureWatcher<Design> m_builder;
    Design m_design;
    bool m_building = false;
    bool m_acceptRequested = false;
    PreviewEngine *m_engine;
    SettingsModel *m_settings;
    void updateVideo();
    RfVideo *m_video;
    QPushButton *m_hold;
    QPushButton *m_split;
    QLabel *m_version;
    bool m_playing = false;
    bool m_holding = false;
    const td::SourcePtr m_openingSource;
    PreviewEngine::Picture m_original;
    FramePtr m_displayed;
    qint64 m_displayKey = 0;
    QString m_disabledReason;
    FramePtr m_requested;
    FramePtr m_unavailable;
    td::CancelPtr m_cancel;
    QFutureWatcher<PreviewEngine::Picture> m_comparison;
    RfPlot *m_plot;
    QLabel *m_status;
    QTimer m_timer;
    QFutureWatcher<td::RfSpectrum> m_worker;
    std::shared_ptr<td::RfReader> m_reader;
    td::SourcePtr m_source;
    const td::SpecPtr m_openingSpec;
    td::SpecPtr m_spec;
    quint64 m_start = 0;
    bool m_pending = false;
};
