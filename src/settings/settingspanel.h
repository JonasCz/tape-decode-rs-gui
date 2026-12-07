// Left-hand settings panel generated from the SettingsModel schema.
#pragma once

#include <QHash>
#include <QWidget>

#include "settings/settingsmodel.h"

class QFormLayout;
class QLabel;
class QMenu;
class QLineEdit;
class QToolButton;
class QAction;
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
    // Whether a capture is open; with none, the help box says the settings apply
    // to the next capture. MainWindow calls this from updateSourceState().
    void setHasCapture(bool open);
    // What "Copy as command line" writes besides the changed options: the tape
    // profile key (built-in name, "user:<name>" or a profile file path), input
    // format name, RF rate in MHz (<= 0: unknown) and the input path. Empty
    // values become <placeholders>.
    void setCommandContext(const QString &profile, const QString &inputFormat, double rfMHz, const QString &inputPath = QString());
    // The changed settings as "Group / Label: value" lines, and as a
    // tape-decode command line (options without a CLI equivalent trail as
    // comment lines).
    QString changedSettingsText() const;
    QString commandLineText() const;
    int changedCount() const;

private:
    struct Row
    {
        QWidget *label = nullptr;
        QWidget *editor = nullptr;
        QWidget *container = nullptr;
        QWidget *field = nullptr; // editor + reset button: the form's field widget
        QToolButton *reset = nullptr;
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
    void refreshReset(const QString &key);
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void updateChanged();
    QList<const SettingDef *> changedDefs() const;
    QMenu *makeCopyMenu(QWidget *parent) const;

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
    QToolButton *m_changedOnly = nullptr;
    QLabel *m_badge = nullptr;
    bool m_hasCapture = false;
    QString m_cmdProfile, m_cmdFormat, m_cmdInput;
    double m_cmdRateMHz = 0;
    bool m_updating = false;
};
