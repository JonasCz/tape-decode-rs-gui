// Left-hand settings panel generated from the SettingsModel schema.
#pragma once

#include <QHash>
#include <QWidget>

#include "settings/settingsmodel.h"

class QFormLayout;
class QLabel;
class QLineEdit;
class QToolButton;
class QVBoxLayout;

class SettingsPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SettingsPanel(SettingsModel *model, QWidget *parent = nullptr);
    // Top-of-panel widget (e.g. profile selector).
    void setHeader(QWidget *w);
    void rebuild();
    // Expand a settings group and scroll to it (e.g. "export"); clears the filter.
    void revealGroup(const QString &group);

private:
    struct Row
    {
        QWidget *label = nullptr;
        QWidget *editor = nullptr;
        QWidget *container = nullptr;
        QString group;
    };
    struct GroupParts
    {
        QToolButton *header = nullptr;
        QWidget *body = nullptr;
    };
    QWidget *makeEditor(const SettingDef &d);
    void refreshValue(const QString &key);
    void refreshState();
    void applyFilter(const QString &text);
    void refreshAutoDisplay(const QString &key);
    void showHelp(const QString &key);
    void showResetMenu(const QString &key, const QPoint &globalPos);
    bool eventFilter(QObject *watched, QEvent *event) override;

    SettingsModel *m_model;
    QVBoxLayout *m_groupsLayout = nullptr;
    QVBoxLayout *m_headerLayout = nullptr;
    QLineEdit *m_filter = nullptr;
    QLabel *m_help = nullptr;
    QString m_helpKey;
    QHash<QString, Row> m_rows;
    QHash<QString, QWidget *> m_groupBoxes;
    QHash<QString, GroupParts> m_groupParts;
    QLabel *m_noMatch = nullptr;
    bool m_updating = false;
};
