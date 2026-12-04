// "Open RF capture" dialog: file, input format, RF rate and tape profile.
#pragma once

#include <QDialog>

#include "engine/tdcore.h"

class QComboBox;
class QDoubleSpinBox;
class QLineEdit;
class QLabel;

class OpenDialog : public QDialog
{
    Q_OBJECT
public:
    explicit OpenDialog(QWidget *parent = nullptr);
    void setPath(const QString &path);
    QString path() const;
    td::InputFormat format() const;
    double rfHz() const;
    QString profile() const;
    void setProfile(const QString &profile);
    QString sidecarPath() const;

private:
    void browse();
    void browseSidecar();
    void guess();
    QLineEdit *m_path;
    QComboBox *m_format;
    QDoubleSpinBox *m_rate;
    QComboBox *m_profile;
    QLineEdit *m_sidecar;
    QLabel *m_hint;
};
