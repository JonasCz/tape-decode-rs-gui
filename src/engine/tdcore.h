// Thin C++ RAII layer over the tdgui-core C ABI (rust/tdgui-core/include/tdgui_core.h).
// All other C++ code talks to the Rust core only through this header.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <utility>

#include "engine/fielddata.h"

struct td_source;
struct td_spec;
struct td_rf_reader;
struct td_stream;
struct td_tbc_writer;
struct td_cancel;
struct td_hifi;

namespace td {

enum class InputFormat { U8 = 0, S8, S16LE, U16LE, F32LE, Flac };

QString formatName(InputFormat fmt);              // "u8", "s16le", ..., "flac"
bool formatFromName(const QString &name, InputFormat *fmt);
// Guess format/rate from a file name (MISRC / cxadc conventions). Returns false
// when nothing could be guessed; outputs are left untouched for unknown parts.
bool guessFormat(const QString &path, InputFormat *fmt, double *rfHz);
// Like guessFormat, but the rate is only taken when the name states one
// (td_format_guess falls back to 40 MHz for FLAC, which is wrong for a HiFi
// capture); *rfHz is set to 0 otherwise. Returns false when the format is unknown.
bool guessStatedFormat(const QString &path, InputFormat *fmt, double *rfHz);

// What a FLAC capture states and whether it opens at a given RF rate
// (td_flac_probe). Its length is the real sample count in the stream; a
// header or tags that disagree with it or with the rate only warn.
struct FlacInfo {
    quint32 headerRate = 0;   // STREAMINFO rate, Hz
    quint64 headerTotal = 0;  // STREAMINFO total (0 = unknown)
    int bitsPerSample = 0;
    int channels = 0;
    quint64 streamTotal = 0;  // samples in the stream (last frame)
    double statedRfHz = 0;    // RF_SAMPLE_RATE tag, else header rate x 1000 if an RF rate; 0 = none
    bool misrcTags = false;   // MISRC-GUI RF_* tags present
    bool misrc = false;       // header rate = RF rate / 1000 (MISRC-GUI convention)
    quint64 lenSamples = 0;   // accepted: RF length
};
enum class FlacCheck { Unreadable = -1, Rejected = 0, Ok = 1 };
// rfHz 0 = check at the rate the file states. *error gets the reason unless
// Ok; when Ok, the warnings (one per line), empty if none.
FlacCheck probeFlac(const QString &path, double rfHz, FlacInfo *info, QString *error);

QString coreVersion();
QStringList profileNames();
// Resolved option defaults of a profile, as a JSON object string (may be "{}").
QByteArray profileDefaultsJson(const QString &profile, QString *error = nullptr);
QByteArray exportProfileJson(const QString &profile, const QByteArray &optionsJson, double rfHz, QString *error);

// Thread-safe cancellation flag shared with the Rust core. Triggering it stops
// the streams opened with it, for good, without waiting for them.
class Cancel
{
public:
    Cancel();
    ~Cancel();
    Cancel(const Cancel &) = delete;
    Cancel &operator=(const Cancel &) = delete;
    void trigger();
    bool isTriggered() const;
    td_cancel *handle() const { return m_handle; }

private:
    td_cancel *m_handle;
};
using CancelPtr = std::shared_ptr<Cancel>;

// Describes an RF input. Each stream opens its own reader from it.
class Source
{
public:
    static std::shared_ptr<Source> open(const QString &path, InputFormat fmt, double rfHz, QString *error);
    ~Source();
    quint64 lengthSamples() const; // 0 = unknown
    // What the file states that does not match it (a FLAC's header or tags),
    // one warning per line; empty when nothing.
    QString warnings() const;
    const QString &path() const { return m_path; }
    InputFormat format() const { return m_format; }
    double rfHz() const { return m_rfHz; }
    td_source *handle() const { return m_handle; }

private:
    Source() = default;
    td_source *m_handle = nullptr;
    QString m_path;
    InputFormat m_format = InputFormat::S16LE;
    double m_rfHz = 0;
};
using SourcePtr = std::shared_ptr<Source>;

// A decoder spec built from a profile + options JSON. Immutable and shared
// between concurrently running streams.
class Spec
{
public:
    static std::shared_ptr<Spec> create(const SourcePtr &source, const QString &profile,
                                        const QByteArray &optionsJson, QString *error);
    ~Spec();
    const VideoParams &videoParams() const { return m_params; }
    td_spec *handle() const { return m_handle; }
    const QString &profile() const { return m_profile; }
    const QByteArray &optionsJson() const { return m_options; }
    // Complete .tbc.json for the given per-field JSON entries.
    QByteArray tbcJson(const QVector<QByteArray> &fieldInfoJson) const;

private:
    Spec() = default;
    td_spec *m_handle = nullptr;
    VideoParams m_params;
    QString m_profile;
    QByteArray m_options;
};
using SpecPtr = std::shared_ptr<Spec>;

struct RfSpectrum {
    QVector<float> raw, lumaGain, burstGain;
    QString error;
};
// One per RF window and capture. Only one measurement may run at a time.
class RfReader
{
public:
    explicit RfReader(SourcePtr source) : m_source(std::move(source)) {}
    ~RfReader();
    RfReader(const RfReader &) = delete;
    RfReader &operator=(const RfReader &) = delete;
    RfSpectrum spectrum(const SpecPtr &spec, quint64 start, QVector<float> cachedRaw = {});

private:
    SourcePtr m_source;
    td_rf_reader *m_handle = nullptr;
};

struct DecodeChunk
{
    QVector<FieldPtr> fields;
    quint64 position = 0; // RF sample decoded up to
    bool eof = false;
    bool error = false;
    QString errorText;
};

// A decode of an RF range (td_stream_*), running in the core's own threads
// from the moment it is opened and a few fields ahead of next(). Opening and
// destroying it wait for neither the disk nor the decoder.
class Stream
{
public:
    // Fields from `start` up to `end` (0: to the end of input), decoded with
    // `threads` threads; `cancel` stops it. Input errors come out of next().
    static std::unique_ptr<Stream> open(const SourcePtr &source, const SpecPtr &spec, quint64 start, quint64 end,
                                        int threads, const CancelPtr &cancel, QString *error);
    ~Stream();
    // Waits for at least one field, for the decoder to go maxSamples on without
    // one (0: no limit), for the end of the range or for the cancel flag.
    DecodeChunk next(int maxFields, quint64 maxSamples = 0);
    quint64 position() const;

private:
    Stream() = default;
    td_stream *m_handle = nullptr;
};

// <base>.tbc, <base>_chroma.tbc and <base>.tbc.json (td_tbc_writer_*).
class TbcWriter
{
public:
    static std::unique_ptr<TbcWriter> open(const QString &base, const SpecPtr &spec, QString *error);
    ~TbcWriter();
    // Appends a field as it came from a Stream (FieldData::decoded).
    bool write(const FieldPtr &field, QString *error);

private:
    TbcWriter() = default;
    td_tbc_writer *m_handle = nullptr;
};

// The files of the decoded-frame cache (DiskFrameStore): one or two fields.
bool writeFrameFile(const QString &path, const FieldPtr &first, const FieldPtr &second, qint64 *bytes);
// *second is null when the file holds one field. False if unreadable.
bool readFrameFile(const QString &path, FieldPtr *first, FieldPtr *second);

// HiFi RF decoder (td_hifi_*): stereo audio with random access, on the RF
// clock (output frame n = RF time n / sampleRate()). Thread-safe.
QByteArray hifiDefaultsJson(); // all options with their defaults

class HiFi
{
public:
    static std::unique_ptr<HiFi> open(const QString &path, InputFormat fmt, double rfHz,
                                      const QByteArray &optionsJson, QString *error);
    ~HiFi();
    HiFi(const HiFi &) = delete;
    HiFi &operator=(const HiFi &) = delete;
    double sampleRate() const;
    int channels() const;
    qint64 frames() const;
    // Blocking: decodes as needed.
    bool read(qint64 frame, int count, float *out) const;
    // Non-blocking: false (and silence) when not decoded yet; schedules the decode.
    bool tryRead(qint64 frame, int count, float *out) const;
    bool isReady(qint64 frame, qint64 count) const;
    void prefetch(qint64 frame, qint64 count) const;
    // td_hifi_peaks: bins × [min L, max L, min R, max R], NaN = not decoded yet.
    bool peaks(qint64 frame, qint64 count, int bins, float *out) const;
    QByteArray infoJson() const;

private:
    HiFi() = default;
    td_hifi *m_handle = nullptr;
};

} // namespace td
