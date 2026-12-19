#include "engine/fieldindex.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>

#include <cmath>

FieldIndex::FieldIndex(QObject *parent) : QObject(parent) {}

void FieldIndex::clear(quint64 lengthSamples, double rfSamplesPerField)
{
    {
        QMutexLocker lock(&m_mutex);
        m_fields.clear();
        m_noSignal.clear();
        m_length = lengthSamples;
        m_spf = rfSamplesPerField;
    }
    emit changed();
}

bool FieldIndex::isFaulty(const FieldSummary &f)
{
    return f.decodeFaults != 0 || f.syncConf < 25;
}

void FieldIndex::addField(const FieldSummary &field)
{
    bool notify = false;
    {
        QMutexLocker lock(&m_mutex);
        m_fields[field.fileLoc] = field;
        // A field inside a recorded no-signal range shrinks that range.
        auto it = m_noSignal.upper_bound(field.fileLoc);
        if (it != m_noSignal.begin()) {
            --it;
            if (field.fileLoc >= it->first && field.fileLoc < it->second) {
                const quint64 b = it->first, e = it->second;
                m_noSignal.erase(it);
                if (field.fileLoc > b)
                    m_noSignal[b] = field.fileLoc;
                const quint64 after = field.fileLoc + quint64(m_spf);
                if (after < e)
                    m_noSignal[after] = e;
            }
        }
        if (!m_changePending) {
            m_changePending = true;
            notify = true;
        }
    }
    if (notify) {
        // Coalesce change notifications to the UI thread.
        QMetaObject::invokeMethod(
            this,
            [this] {
                {
                    QMutexLocker lock(&m_mutex);
                    m_changePending = false;
                }
                emit changed();
            },
            Qt::QueuedConnection);
    }
}

void FieldIndex::addNoSignalLocked(quint64 begin, quint64 end)
{
    if (end <= begin)
        return;
    // Merge with overlapping/adjacent ranges.
    auto it = m_noSignal.lower_bound(begin);
    if (it != m_noSignal.begin()) {
        auto prev = std::prev(it);
        if (prev->second >= begin) {
            begin = prev->first;
            end = std::max(end, prev->second);
            it = m_noSignal.erase(prev);
        }
    }
    while (it != m_noSignal.end() && it->first <= end) {
        end = std::max(end, it->second);
        it = m_noSignal.erase(it);
    }
    m_noSignal[begin] = end;
}

void FieldIndex::addNoSignal(quint64 begin, quint64 end)
{
    {
        QMutexLocker lock(&m_mutex);
        addNoSignalLocked(begin, end);
    }
    QMetaObject::invokeMethod(this, [this] { emit changed(); }, Qt::QueuedConnection);
}

bool FieldIndex::fieldAtOrAfter(quint64 sample, FieldSummary *out) const
{
    QMutexLocker lock(&m_mutex);
    auto it = m_fields.lower_bound(sample);
    if (it == m_fields.end())
        return false;
    if (out)
        *out = it->second;
    return true;
}

bool FieldIndex::fieldBefore(quint64 sample, FieldSummary *out) const
{
    QMutexLocker lock(&m_mutex);
    auto it = m_fields.lower_bound(sample);
    if (it == m_fields.begin())
        return false;
    --it;
    if (out)
        *out = it->second;
    return true;
}

bool FieldIndex::isNoSignal(quint64 sample, SampleRange *range) const
{
    QMutexLocker lock(&m_mutex);
    auto it = m_noSignal.upper_bound(sample);
    if (it == m_noSignal.begin())
        return false;
    --it;
    if (sample >= it->first && sample < it->second) {
        if (range)
            *range = {it->first, it->second};
        return true;
    }
    return false;
}

QVector<FieldIndex::Span> FieldIndex::coverage(quint64 begin, quint64 end) const
{
    QVector<Span> spans;
    auto push = [&spans](quint64 b, quint64 e, Coverage k) {
        if (e <= b)
            return;
        if (!spans.isEmpty() && spans.last().kind == k && spans.last().end >= b) {
            spans.last().end = std::max(spans.last().end, e);
            return;
        }
        spans.push_back({b, e, k});
    };
    QMutexLocker lock(&m_mutex);
    const quint64 spf = quint64(std::max(1.0, m_spf));
    // Decoded fields: each covers [fileLoc, fileLoc + spf).
    auto it = m_fields.lower_bound(begin > spf ? begin - spf : 0);
    for (; it != m_fields.end() && it->first < end; ++it) {
        const quint64 b = std::max(begin, it->first);
        const quint64 e = std::min(end, it->first + spf);
        const Coverage kind = it->second.estimatedSync ? Coverage::FreeRun
                              : isFaulty(it->second) ? Coverage::Faulty
                                                     : Coverage::Decoded;
        push(b, e, kind);
    }
    QVector<Span> out = spans;
    spans.clear();
    for (const auto &r : m_noSignal) {
        if (r.second <= begin || r.first >= end)
            continue;
        out.push_back({std::max(begin, r.first), std::min(end, r.second), Coverage::NoSignal});
    }
    std::sort(out.begin(), out.end(), [](const Span &a, const Span &b) { return a.begin < b.begin; });
    return out;
}

QVector<SampleRange> FieldIndex::noSignalRanges() const
{
    QMutexLocker lock(&m_mutex);
    QVector<SampleRange> out;
    for (const auto &r : m_noSignal)
        out.push_back({r.first, r.second});
    return out;
}

int FieldIndex::fieldCount() const
{
    QMutexLocker lock(&m_mutex);
    return int(m_fields.size());
}

QVector<QPair<quint64, float>> FieldIndex::quality(quint64 begin, quint64 end, int maxPoints) const
{
    QVector<QPair<quint64, float>> out;
    if (maxPoints <= 0 || end <= begin)
        return out;
    QMutexLocker lock(&m_mutex);
    const double bucket = double(end - begin) / maxPoints;
    int lastBucket = -1;
    for (auto it = m_fields.lower_bound(begin); it != m_fields.end() && it->first < end; ++it) {
        if (std::isnan(it->second.bPsnr))
            continue;
        const int b = int((it->first - begin) / bucket);
        if (b == lastBucket)
            continue;
        lastBucket = b;
        out.push_back({it->first, it->second.bPsnr});
    }
    return out;
}

QByteArray FieldIndex::toJson() const
{
    QMutexLocker lock(&m_mutex);
    QJsonArray fields;
    for (const auto &f : m_fields) {
        const FieldSummary &s = f.second;
        QJsonArray a{double(s.fileLoc), s.isFirstField ? 1 : 0, s.syncConf, double(s.decodeFaults),
                     s.dropoutCount, std::isnan(s.bPsnr) ? QJsonValue() : QJsonValue(s.bPsnr)};
        if (s.estimatedSync)
            a.append(1);
        fields.append(a);
    }
    QJsonArray ns;
    for (const auto &r : m_noSignal)
        ns.append(QJsonArray{double(r.first), double(r.second)});
    QJsonObject o{{"version", 1}, {"length", double(m_length)}, {"fields", fields}, {"noSignal", ns}};
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

void FieldIndex::fromJson(const QByteArray &json)
{
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.value("version").toInt() != 1)
        return;
    {
        QMutexLocker lock(&m_mutex);
        for (const auto &v : o.value("fields").toArray()) {
            const QJsonArray a = v.toArray();
            if (a.size() < 6)
                continue;
            FieldSummary s;
            s.fileLoc = quint64(a[0].toDouble());
            s.isFirstField = a[1].toInt() != 0;
            s.syncConf = a[2].toInt();
            s.decodeFaults = qint64(a[3].toDouble());
            s.dropoutCount = a[4].toInt();
            s.bPsnr = a[5].isNull() ? qQNaN() : float(a[5].toDouble());
            s.estimatedSync = a.size() > 6 && a[6].toInt() != 0;
            m_fields[s.fileLoc] = s;
        }
        for (const auto &v : o.value("noSignal").toArray()) {
            const QJsonArray a = v.toArray();
            if (a.size() == 2)
                addNoSignalLocked(quint64(a[0].toDouble()), quint64(a[1].toDouble()));
        }
    }
    emit changed();
}
