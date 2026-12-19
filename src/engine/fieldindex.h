// Sparse, growing index of everything known about the RF file (plan §4.3):
// decoded fields by RF sample, no-signal ranges and the decoded coverage.
#pragma once

#include <QMutex>
#include <QObject>
#include <QVector>

#include <map>

struct FieldSummary
{
    quint64 fileLoc = 0;
    bool isFirstField = false;
    int syncConf = 0;
    qint64 decodeFaults = 0;
    bool estimatedSync = false; // free-running: placed without vertical sync
    int dropoutCount = 0;
    float bPsnr = 0; // NaN when unknown
};

struct SampleRange
{
    quint64 begin = 0;
    quint64 end = 0; // exclusive
};

class FieldIndex : public QObject
{
    Q_OBJECT
public:
    enum class Coverage { Unknown, Decoded, Faulty, FreeRun, NoSignal };
    struct Span
    {
        quint64 begin, end;
        Coverage kind;
    };

    explicit FieldIndex(QObject *parent = nullptr);

    void clear(quint64 lengthSamples, double rfSamplesPerField);
    quint64 lengthSamples() const { return m_length; }
    double rfSamplesPerField() const { return m_spf; }

    // Thread-safe writers (called from decode workers).
    void addField(const FieldSummary &field);
    void addNoSignal(quint64 begin, quint64 end);

    // Thread-safe readers.
    bool fieldAtOrAfter(quint64 sample, FieldSummary *out) const;
    bool fieldBefore(quint64 sample, FieldSummary *out) const;
    bool isNoSignal(quint64 sample, SampleRange *range = nullptr) const;
    // Coverage spans clipped to [begin, end), merged, in order.
    QVector<Span> coverage(quint64 begin, quint64 end) const;
    QVector<SampleRange> noSignalRanges() const;
    int fieldCount() const;
    // Quality values (bPSNR) for the graph: fileLoc -> value.
    QVector<QPair<quint64, float>> quality(quint64 begin, quint64 end, int maxPoints) const;

    // Compact JSON summary for the project file and its inverse.
    QByteArray toJson() const;
    void fromJson(const QByteArray &json);

signals:
    void changed();

private:
    static bool isFaulty(const FieldSummary &f);
    void addNoSignalLocked(quint64 begin, quint64 end);
    mutable QMutex m_mutex;
    std::map<quint64, FieldSummary> m_fields;
    std::map<quint64, quint64> m_noSignal; // begin -> end, non-overlapping
    quint64 m_length = 0;
    double m_spf = 0;
    bool m_changePending = false;
};
