// .tdproj project files (plan §4.10): RF input, profile + option overrides,
// sidecar tracks, in/out and markers, export settings and a FieldIndex
// summary so the timeline coverage is instant on reopen. Auto-saved.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

struct ProjectTrack
{
    QString path;
    QString title;
    QString language;
    bool enabled = true;
    double offsetSeconds = 0;
};

struct Project
{
    QString rfPath;
    QString format;       // td::formatName
    double rfHz = 40e6;
    QString profile;
    QJsonObject settings; // non-default SettingsModel values (all consumers)
    QVector<ProjectTrack> tracks;
    bool hasIn = false, hasOut = false;
    quint64 in = 0, out = 0;
    QVector<quint64> markers;
    quint64 playhead = 0;
    QByteArray fieldIndex; // FieldIndex::toJson()

    QJsonObject toJson() const;
    static Project fromJson(const QJsonObject &o, const QString &baseDir);
    bool save(const QString &path, QString *error) const;
    static bool load(const QString &path, Project *out, QString *error);
    // Default auto-save location for an RF file: "<rf>.tdproj" next to it when
    // writable, else in the application data directory.
    static QString autoSavePath(const QString &rfPath);
};
