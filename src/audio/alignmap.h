// Live AutoAudioAlign (plan §2.5, §4.6): maps each decoded field's RF span to
// its span in a same-clock audio source and resamples it to exactly the
// output samples that field owns, so audio and video stay locked and an
// export range trims both identically (R12).
#pragma once

#include <QVector>

#include "audio/audiosource.h"

struct AlignParams
{
    double rfRate = 40e6;           // RF capture rate (Hz)
    double fieldRate = 50.0;        // output fields per second
    double outRate = 48000.0;       // output audio rate (Hz)
    double nominalRfPerField = 0;   // RF samples per field (0: rfRate / fieldRate)
    double offsetSeconds = 0;       // manual nudge: positive = audio later in the file
};

struct FieldSpan
{
    double srcStart = 0;  // in source frames
    double srcLen = 0;    // in source frames
    int outLen = 0;       // output frames owned by this field
    bool sectionStart = false; // gap before this field (AAA section break)
};

class AlignMap
{
public:
    AlignMap(const AlignParams &params, double sourceRate);
    // Output frames owned by output field `index` (counted from the output origin).
    int outLen(qint64 index) const;
    // Spans for consecutive output fields with the given RF file locations.
    // `nextLoc` is the fileLoc of the field after the last one (0 = unknown);
    // `index0` is the output index of the first field; `prevLoc` the fileLoc of
    // the field before the first (0 = none).
    QVector<FieldSpan> spans(const QVector<quint64> &fileLocs, quint64 nextLoc, qint64 index0, quint64 prevLoc = 0) const;
    double rfToSource(double rf) const;
    const AlignParams &params() const { return m_p; }

private:
    AlignParams m_p;
    double m_srcRate;
    double m_nominal;
};

// Assigns each field of a decoded stream the RF position its audio is taken
// from. Normally that is the field's fileLoc. Where the decoder skipped a
// field it writes a duplicate (carrying the location of the field it repeats)
// and the fields around it sit off their regular slots; when such a stretch
// holds as many output fields as it spans field slots of RF time, its fields
// take consecutive slots instead, so the audio stays continuous (a jump or a
// repeat would break it). Otherwise real fields keep their fileLoc and a
// duplicate takes the slot after the field before it.
class FieldAudioLocator
{
public:
    explicit FieldAudioLocator(double nominalRfPerField);
    void push(quint64 fileLoc, bool duplicate);
    // Resolve every pushed field (end of stream).
    void finish();
    // Leading pushed fields whose position is known.
    int resolved() const { return m_resolved; }
    // Position of pushed field `i` (counted from the oldest kept); i < resolved().
    quint64 at(int i) const { return m_out[i]; }
    // Forget the oldest `n` fields (all resolved).
    void drop(int n);
    // The latest regular field spacing (RF samples).
    double spacing() const { return m_spacing; }

private:
    void resolve(bool final);
    bool regular(quint64 from, quint64 to) const;
    void assign(int i, quint64 loc);
    double m_nominal;
    double m_spacing;
    quint64 m_last = 0; // position of the last resolved field (0: none yet)
    QVector<quint64> m_locs;
    QVector<bool> m_dup;
    QVector<quint64> m_out;
    int m_resolved = 0;
};

// Streams field spans through a band-limited resampler (libsamplerate).
// Contiguous spans are resampled seamlessly; a discontinuity (gap, drop,
// duplicate) restarts the converter with a short fade-in.
class FieldAudioRenderer
{
public:
    explicit FieldAudioRenderer(AudioSourcePtr source, int quality = 1 /* SRC_SINC_MEDIUM_QUALITY */);
    ~FieldAudioRenderer();
    FieldAudioRenderer(const FieldAudioRenderer &) = delete;
    FieldAudioRenderer &operator=(const FieldAudioRenderer &) = delete;
    int channels() const;
    void reset();
    // Read with AudioSource::tryRead (silence where the source is not ready)
    // instead of blocking: for playback on the UI thread. Default: blocking.
    void setNonBlocking(bool on) { m_nonBlocking = on; }
    // Appends span.outLen interleaved frames to `out`.
    void render(const FieldSpan &span, QVector<float> &out);

private:
    static long callback(void *self, float **data);
    AudioSourcePtr m_source;
    void *m_src = nullptr; // SRC_STATE*
    int m_quality;
    qint64 m_readPos = 0;
    double m_expected = -1e300;
    bool m_nonBlocking = false;
    QVector<float> m_inBuf;
};
