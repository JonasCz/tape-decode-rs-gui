// Left-hand settings panel generated from the SettingsModel schema.
#pragma once

#include <QHash>
#include <QWidget>

#include "settings/settingsmodel.h"

class QFormLayout;
class QLabel;
class QLineEdit;
class QVBoxLayout;

class SettingsPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SettingsPanel(SettingsModel *model, QWidget *parent = nullptr);
    // Top-of-panel widget (e.g. profile selector).
    void setHeader(QWidget *w);
    void rebuild();

private:
    struct Row
    {
        QWidget *label = nullptr;
        QWidget *editor = nullptr;
        QWidget *container = nullptr;
    };
    QWidget *makeEditor(const SettingDef &d);
    void refreshValue(const QString &key);
    void refreshState();
    void applyFilter(const QString &text);
    void refreshAutoDisplay(const QString &key);
    void showHelp(const QString &key);
    bool eventFilter(QObject *watched, QEvent *event) override;

    SettingsModel *m_model;
    QVBoxLayout *m_groupsLayout = nullptr;
    QVBoxLayout *m_headerLayout = nullptr;
    QLineEdit *m_filter = nullptr;
    QLabel *m_help = nullptr;
    QString m_helpKey;
    QHash<QString, Row> m_rows;
    QHash<QString, QWidget *> m_groupBoxes;
    bool m_updating = false;
};
