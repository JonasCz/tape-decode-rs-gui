// Shared in-memory representation of decoded TBC fields on the C++ side.
// Produced from td_field handles (tdgui-core C ABI) by engine/tdcore.cpp and
// consumed by the chroma stage, the dropout corrector, scopes and export.
#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <algorithm>
#include <memory>

struct td_field;

// Per-capture video parameters (the `videoParameters` of a .tbc.json).
struct VideoParams
{
    QString system;            // videoParameters.system: "PAL", "NTSC" or "PAL-M"
    QString colorSystem;       // "PAL", "NTSC", "SECAM" or "MONOCHROME" (chroma decoder family)
    bool is525 = false;
    bool chromaPhaseContinuous = false;
    int fieldWidth = 0;        // samples per line (4fsc)
    int fieldHeight = 0;       // lines per field
    double sampleRate = 0;     // TBC (4fsc) sample rate, Hz
    double black16bIre = 0;
    double white16bIre = 0;
    double blanking16bIre = 0;
    int colourBurstStart = 0;
    int colourBurstEnd = 0;
    int activeVideoStart = 0;
    int activeVideoEnd = 0;
    double rfSampleRate = 0;   // RF capture rate, Hz
    double fieldRate = 0;      // nominal fields/s (50, 59.94, ...)
    double rfSamplesPerField = 0; // nominal RF samples per field
    bool hasChroma = false;    // a separate chroma (C) TBC is produced
    bool isSubcarrierLocked = false; // videoParameters.isSubcarrierLocked (4fsc PAL field alignment)
    bool isWidescreen = false;       // videoParameters.isWidescreen (y4m pixel aspect)
    QString tapeFormat;              // videoParameters.tapeFormat ("" = LaserDisc; tape sources default to overcorrect)
    bool isValid() const { return fieldWidth > 0 && fieldHeight > 0; }
};

struct DropoutSpan
{
    int fieldLine = 0; // 1-based, as in .tbc.json
    int startx = 0;
    int endx = 0;
};

// The samples of a field's luma or chroma: shared, immutable, and where the
// decoder left them (copying one copies no samples). A QVector converts to it.
class FieldSamples
{
public:
    FieldSamples() = default;
    FieldSamples(QVector<quint16> samples)
    {
        auto owner = std::make_shared<const QVector<quint16>>(std::move(samples));
        m_data = owner->constData();
        m_size = owner->size();
        m_owner = std::move(owner);
    }
    // `size` samples at `data`, which `owner` keeps alive.
    FieldSamples(std::shared_ptr<const void> owner, const quint16 *data, qsizetype size)
        : m_owner(std::move(owner)), m_data(data), m_size(data ? size : 0)
    {
    }
    const quint16 *constData() const { return m_data; }
    const quint16 *data() const { return m_data; }
    const quint16 *begin() const { return m_data; }
    const quint16 *end() const { return m_data + m_size; }
    qsizetype size() const { return m_size; }
    bool isEmpty() const { return m_size == 0; }
    const quint16 &operator[](qsizetype i) const { return m_data[i]; }
    QVector<quint16> toVector() const { return QVector<quint16>(begin(), end()); }
    friend bool operator==(const FieldSamples &a, const FieldSamples &b)
    {
        return a.m_size == b.m_size && (a.m_data == b.m_data || std::equal(a.begin(), a.end(), b.begin()));
    }
    friend bool operator!=(const FieldSamples &a, const FieldSamples &b) { return !(a == b); }

private:
    std::shared_ptr<const void> m_owner;
    const quint16 *m_data = nullptr;
    qsizetype m_size = 0;
};

// One decoded field. Immutable once built; shared between stages.
struct FieldData
{
    quint64 fileLoc = 0;       // first RF sample of the field
    int seqNo = 0;             // 1-based position in the stream's output
    bool isFirstField = false;
    bool isDuplicateField = false;
    int syncConf = 0;
    int fieldPhaseId = 0;
    int burstStartLine = 0;
    qint64 decodeFaults = 0;
    bool estimatedSync = false; // no vertical sync: placed by the estimate (free-running)
    double bPsnr = qQNaN();
    double wSnr = qQNaN();
    FieldSamples luma;         // fieldWidth * fieldHeight
    FieldSamples chroma;       // empty when no chroma output
    QVector<DropoutSpan> dropouts;
    QByteArray infoJson;       // the field's FieldInfoEntry JSON (for .tbc.json)
    std::shared_ptr<const td_field> decoded; // the core's field this was made from, null if none
};

using FieldPtr = std::shared_ptr<const FieldData>;
