// Preferences: the machine-level settings (schema "scope": "machine") —
// threads, buffers, the ffmpeg executable, the low-disk-space pause. They
// belong to this computer, not to a capture: not in presets, not reset by
// Reset All. Changes apply at once; MainWindow remembers them.
#pragma once

#include <QDialog>
#include <QHash>

class SettingsModel;
class QLabel;
class QWidget;

class PreferencesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit PreferencesDialog(SettingsModel *model, QWidget *parent = nullptr);

private:
    QWidget *makeEditor(const QString &key);
    void refresh(const QString &key);
    void showHelp(const QString &key);
    bool eventFilter(QObject *watched, QEvent *event) override;

    SettingsModel *m_model;
    QHash<QString, QWidget *> m_editors;
    QLabel *m_help = nullptr;
    bool m_updating = false;
};
