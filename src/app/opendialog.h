// "Open RF capture" dialog: file, input format, RF rate, tape profile and
// optional same-clock audio (sidecar file, HiFi RF).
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
    QString hifiPath() const;
    void setSidecarPath(const QString &path);
    void setHiFiPath(const QString &path);

private:
    void browse();
    void browseSidecar();
    void browseHiFi();
    void guess();
    void setHint(bool guessed = false, bool rateStated = false, bool rateFromFlac = false);
    void updateInfo();
    QLineEdit *m_path;
    QComboBox *m_format;
    QDoubleSpinBox *m_rate;
    QComboBox *m_profile;
    QLineEdit *m_sidecar;
    QLineEdit *m_hifi;
    QLabel *m_hint;
    QLabel *m_info;
};
