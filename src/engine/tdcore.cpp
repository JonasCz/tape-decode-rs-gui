#include "engine/tdcore.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <cmath>

#include "engine/tdcoreloader.h"
#include "tdgui_core_dyn.h"

namespace td {

namespace {

QString takeString(char *s)
{
    if (!s)
        return {};
    QString out = QString::fromUtf8(s);
    td_string_free(s);
    return out;
}

QByteArray takeBytes(char *s)
{
    if (!s)
        return {};
    QByteArray out(s);
    td_string_free(s);
    return out;
}

// Takes over `f`: the samples stay where the core has them.
FieldPtr convertField(td_field *f)
{
    auto d = std::make_shared<FieldData>();
    d->decoded = std::shared_ptr<const td_field>(f, [](const td_field *p) { td_field_free(const_cast<td_field *>(p)); });
    const td_field_meta info = td_field_info(f);
    d->fileLoc = info.file_loc;
    d->seqNo = int(info.seq_no);
    d->isFirstField = info.is_first_field;
    d->isDuplicateField = info.is_duplicate_field;
    d->syncConf = int(info.sync_conf);
    d->fieldPhaseId = int(info.field_phase_id);
    d->burstStartLine = int(info.burst_start_line);
    d->decodeFaults = info.decode_faults;
    d->estimatedSync = info.estimated_sync;
    d->bPsnr = info.b_psnr;
    d->wSnr = info.w_snr;
    size_t len = 0;
    const uint16_t *luma = td_field_luma(f, &len);
    d->luma = FieldSamples(d->decoded, luma, qsizetype(len));
    const uint16_t *chroma = td_field_chroma(f, &len);
    d->chroma = FieldSamples(d->decoded, chroma, qsizetype(len));
    d->dropouts.reserve(int(info.dropout_count));
    td_dropout run;
    for (size_t i = 0; i < info.dropout_count && td_field_dropout(f, i, &run); ++i)
        d->dropouts.push_back({int(run.field_line), int(run.startx), int(run.endx)});
    d->infoJson = takeBytes(td_field_info_json(f));
    return d;
}

td_input_format toC(InputFormat f)
{
    switch (f) {
    case InputFormat::U8: return TD_FORMAT_U8;
    case InputFormat::S8: return TD_FORMAT_S8;
    case InputFormat::S16LE: return TD_FORMAT_S16LE;
    case InputFormat::U16LE: return TD_FORMAT_U16LE;
    case InputFormat::F32LE: return TD_FORMAT_F32LE;
    case InputFormat::Flac: return TD_FORMAT_FLAC;
    }
    return TD_FORMAT_S16LE;
}

InputFormat fromC(td_input_format f)
{
    switch (f) {
    case TD_FORMAT_U8: return InputFormat::U8;
    case TD_FORMAT_S8: return InputFormat::S8;
    case TD_FORMAT_S16LE: return InputFormat::S16LE;
    case TD_FORMAT_U16LE: return InputFormat::U16LE;
    case TD_FORMAT_F32LE: return InputFormat::F32LE;
    case TD_FORMAT_FLAC: return InputFormat::Flac;
    }
    return InputFormat::S16LE;
}

} // namespace

QString formatName(InputFormat fmt)
{
    switch (fmt) {
    case InputFormat::U8: return QStringLiteral("u8");
    case InputFormat::S8: return QStringLiteral("s8");
    case InputFormat::S16LE: return QStringLiteral("s16le");
    case InputFormat::U16LE: return QStringLiteral("u16le");
    case InputFormat::F32LE: return QStringLiteral("f32le");
    case InputFormat::Flac: return QStringLiteral("flac");
    }
    return {};
}

bool formatFromName(const QString &name, InputFormat *fmt)
{
    for (auto f : {InputFormat::U8, InputFormat::S8, InputFormat::S16LE, InputFormat::U16LE, InputFormat::F32LE, InputFormat::Flac})
        if (formatName(f).compare(name, Qt::CaseInsensitive) == 0) {
            *fmt = f;
            return true;
        }
    return false;
}

bool guessFormat(const QString &path, InputFormat *fmt, double *rfHz)
{
    td_input_format f = toC(*fmt);
    double hz = *rfHz;
    if (!td_format_guess(path.toUtf8().constData(), &f, &hz))
        return false;
    *fmt = fromC(f);
    if (hz > 0)
        *rfHz = hz;
    return true;
}

bool guessStatedFormat(const QString &path, InputFormat *fmt, double *rfHz)
{
    double hz = 0;
    if (!guessFormat(path, fmt, &hz))
        return false;
    // The same "number + rate unit" tokens td_format_guess accepts
    // ("5msps", "28.636mhz", "20_msps", "10m"), in the name without extension.
    static const QRegularExpression stated(
        QStringLiteral("(^|[^a-z0-9.])\\d+(\\.\\d+)?(msps|mhz|ksps|khz|ms|m|[_ -](msps|mhz))([^a-z0-9.]|$)"));
    const QString stem = QFileInfo(path).completeBaseName().toLower();
    *rfHz = stated.match(stem).hasMatch() ? hz : 0;
    return true;
}

FlacCheck probeFlac(const QString &path, double rfHz, FlacInfo *info, QString *error)
{
    td_flac_info c{};
    char *err = nullptr;
    const int r = td_flac_probe(path.toUtf8().constData(), rfHz, &c, &err);
    const QString e = takeString(err);
    if (error)
        *error = e;
    if (info && r >= 0) {
        info->headerRate = c.header_rate;
        info->headerTotal = c.header_total;
        info->bitsPerSample = int(c.bits_per_sample);
        info->channels = int(c.channels);
        info->streamTotal = c.stream_total;
        info->statedRfHz = c.stated_rf_hz;
        info->misrcTags = c.has_misrc_tags;
        info->misrc = c.misrc;
        info->lenSamples = c.len_samples;
    }
    return r > 0 ? FlacCheck::Ok : r == 0 ? FlacCheck::Rejected : FlacCheck::Unreadable;
}

QString coreVersion()
{
    const QString flavor = tdcore_dyn::loadedFlavor();
    return QString::fromUtf8(td_core_version())
        + (flavor.isEmpty() ? QString() : QStringLiteral(", ") + flavor + QStringLiteral(" CPU build"));
}

QStringList profileNames()
{
    const QJsonArray a = QJsonDocument::fromJson(takeBytes(td_profile_names())).array();
    QStringList out;
    for (const auto &v : a)
        out << v.toString();
    return out;
}

QByteArray profileDefaultsJson(const QString &profile, QString *error)
{
    char *err = nullptr;
    QByteArray out = takeBytes(td_profile_defaults_json(profile.toUtf8().constData(), error ? &err : nullptr));
    if (error)
        *error = takeString(err);
    return out.isEmpty() ? QByteArray("{}") : out;
}

QByteArray exportProfileJson(const QString &profile, const QByteArray &optionsJson, double rfHz, QString *error)
{
    char *err = nullptr;
    const auto json = takeBytes(td_export_validated_profile_json(profile.toUtf8().constData(), optionsJson.constData(), rfHz, &err));
    if (err)
        *error = takeString(err);
    return json;
}

// --- Cancel ---

Cancel::Cancel() : m_handle(td_cancel_new()) {}
Cancel::~Cancel() { td_cancel_free(m_handle); }
void Cancel::trigger() { td_cancel_trigger(m_handle); }
bool Cancel::isTriggered() const { return td_cancel_is_triggered(m_handle); }

// --- Source ---

std::shared_ptr<Source> Source::open(const QString &path, InputFormat fmt, double rfHz, QString *error)
{
    char *err = nullptr;
    td_source *h = td_source_open(path.toUtf8().constData(), toC(fmt), rfHz, &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::shared_ptr<Source> s(new Source);
    s->m_handle = h;
    s->m_path = path;
    s->m_format = fmt;
    s->m_rfHz = rfHz;
    return s;
}

Source::~Source()
{
    if (m_handle)
        td_source_free(m_handle);
}

quint64 Source::lengthSamples() const
{
    return td_source_len_samples(m_handle);
}

QString Source::warnings() const
{
    return takeString(td_source_warnings(m_handle));
}

// --- Spec ---

std::shared_ptr<Spec> Spec::create(const SourcePtr &source, const QString &profile, const QByteArray &optionsJson,
                                   QString *error)
{
    char *err = nullptr;
    const QByteArray opts = optionsJson.isEmpty() ? QByteArray("{}") : optionsJson;
    td_spec *h = td_spec_new(source->handle(), profile.toUtf8().constData(), opts.constData(), &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::shared_ptr<Spec> s(new Spec);
    s->m_handle = h;
    s->m_profile = profile;
    s->m_options = opts;
    const td_video_params v = td_spec_video_params(h);
    VideoParams &p = s->m_params;
    p.system = QString::fromUtf8(v.system);
    p.colorSystem = QString::fromUtf8(v.color_system);
    p.is525 = v.is_525;
    p.chromaPhaseContinuous = v.chroma_phase_continuous;
    p.fieldWidth = int(v.field_width);
    p.fieldHeight = int(v.field_height);
    p.sampleRate = v.sample_rate;
    p.black16bIre = v.black_16b_ire;
    p.white16bIre = v.white_16b_ire;
    p.blanking16bIre = v.blanking_16b_ire;
    p.colourBurstStart = int(v.colour_burst_start);
    p.colourBurstEnd = int(v.colour_burst_end);
    p.activeVideoStart = int(v.active_video_start);
    p.activeVideoEnd = int(v.active_video_end);
    p.rfSampleRate = v.rf_sample_rate;
    p.fieldRate = v.field_rate;
    p.rfSamplesPerField = double(v.rf_samples_per_field);
    p.hasChroma = v.has_chroma;
    // .tbc.json members td_video_params does not carry (tapeFormat drives the
    // dropout corrector's overcorrect default, as in tbc-video-export).
    const QJsonObject jp = QJsonDocument::fromJson(s->tbcJson({})).object().value(QLatin1String("videoParameters")).toObject();
    p.tapeFormat = jp.value(QLatin1String("tapeFormat")).toString();
    p.isWidescreen = jp.value(QLatin1String("isWidescreen")).toBool();
    p.isSubcarrierLocked = jp.value(QLatin1String("isSubcarrierLocked")).toBool();
    return s;
}

RfReader::~RfReader()
{
    if (m_handle)
        td_rf_reader_free(m_handle);
}

RfSpectrum RfReader::spectrum(const SpecPtr &spec, quint64 start, QVector<float> cachedRaw)
{
    RfSpectrum result;
    char *err = nullptr;
    // Open on the analysis worker, never on the GUI thread.
    if (!m_handle)
        m_handle = td_rf_reader_open(m_source->handle(), &err);
    if (!m_handle) {
        result.error = takeString(err);
        return result;
    }
    const auto bins = qsizetype(td_rf_bins());
    const bool reuse = cachedRaw.size() == bins;
    result.raw = std::move(cachedRaw);
    result.raw.resize(bins);
    result.lumaGain.resize(bins);
    result.burstGain.resize(bins);
    const int status = td_rf_reader_spectrum(m_handle, spec->handle(), start,
                                             reuse ? nullptr : result.raw.data(), result.lumaGain.data(),
                                             result.burstGain.data(), &err);
    if (status < 0) {
        result = {};
        result.error = takeString(err);
    } else if (!status) {
        result.burstGain.clear();
    }
    return result;
}

Spec::~Spec()
{
    if (m_handle)
        td_spec_free(m_handle);
}

QByteArray Spec::tbcJson(const QVector<QByteArray> &fieldInfoJson) const
{
    QByteArray arr = "[";
    for (int i = 0; i < fieldInfoJson.size(); ++i) {
        if (i)
            arr += ',';
        arr += fieldInfoJson[i];
    }
    arr += ']';
    return takeBytes(td_tbc_json(m_handle, arr.constData(), nullptr));
}

// --- Stream ---

std::unique_ptr<Stream> Stream::open(const SourcePtr &source, const SpecPtr &spec, quint64 start, quint64 end,
                                     int threads, const CancelPtr &cancel, QString *error)
{
    char *err = nullptr;
    td_stream *h = td_stream_open(source->handle(), spec->handle(), start, end, threads,
                                  cancel ? cancel->handle() : nullptr, &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::unique_ptr<Stream> s(new Stream);
    s->m_handle = h;
    return s;
}

Stream::~Stream()
{
    td_stream_free(m_handle);
}

DecodeChunk Stream::next(int maxFields, quint64 maxSamples)
{
    DecodeChunk out;
    std::vector<td_field *> buf(size_t(std::max(1, maxFields)), nullptr);
    char *err = nullptr;
    const int n = td_stream_next(m_handle, buf.data(), int(buf.size()), maxSamples, &err);
    if (n < 0) {
        out.error = true;
        out.errorText = takeString(err);
    }
    for (int i = 0; i < n; ++i)
        out.fields.push_back(convertField(buf[size_t(i)]));
    out.position = td_stream_position(m_handle);
    out.eof = td_stream_eof(m_handle);
    return out;
}

quint64 Stream::position() const
{
    return td_stream_position(m_handle);
}

// --- TbcWriter ---

std::unique_ptr<TbcWriter> TbcWriter::open(const QString &base, const SpecPtr &spec, QString *error)
{
    char *err = nullptr;
    td_tbc_writer *h = td_tbc_writer_open(base.toUtf8().constData(), spec->handle(), &err);
    if (!h) {
        *error = takeString(err);
        return nullptr;
    }
    std::unique_ptr<TbcWriter> w(new TbcWriter);
    w->m_handle = h;
    return w;
}

TbcWriter::~TbcWriter()
{
    td_tbc_writer_free(m_handle);
}

bool TbcWriter::write(const FieldPtr &field, QString *error)
{
    char *err = nullptr;
    if (td_tbc_writer_write(m_handle, field->decoded.get(), &err))
        return true;
    *error = takeString(err);
    return false;
}

// --- Frame cache files ---

bool writeFrameFile(const QString &path, const FieldPtr &first, const FieldPtr &second, qint64 *bytes)
{
    td_field_view views[2];
    std::vector<td_dropout> runs[2];
    size_t count = 0;
    for (const FieldPtr &f : {first, second}) {
        if (!f)
            continue;
        for (const DropoutSpan &d : f->dropouts)
            runs[count].push_back({uint32_t(d.fieldLine), uint32_t(d.startx), uint32_t(d.endx)});
        td_field_view &v = views[count];
        v = {};
        v.meta.file_loc = f->fileLoc;
        v.meta.seq_no = uint64_t(f->seqNo);
        v.meta.is_first_field = f->isFirstField;
        v.meta.detected_first_field = f->isFirstField;
        v.meta.is_duplicate_field = f->isDuplicateField;
        v.meta.sync_conf = f->syncConf;
        v.meta.field_phase_id = f->fieldPhaseId;
        v.meta.burst_start_line = f->burstStartLine;
        v.meta.decode_faults = f->decodeFaults;
        v.meta.estimated_sync = f->estimatedSync;
        v.meta.b_psnr = f->bPsnr;
        v.meta.w_snr = f->wSnr;
        v.meta.dropout_count = runs[count].size();
        v.luma = f->luma.constData();
        v.luma_len = size_t(f->luma.size());
        v.chroma = f->chroma.constData();
        v.chroma_len = size_t(f->chroma.size());
        v.dropouts = runs[count].data();
        v.info_json = f->infoJson.constData();
        ++count;
    }
    *bytes = td_cache_write(path.toUtf8().constData(), views, count, nullptr);
    return *bytes >= 0;
}

bool readFrameFile(const QString &path, FieldPtr *first, FieldPtr *second)
{
    td_field *fields[2] = {};
    const int n = td_cache_read(path.toUtf8().constData(), fields, nullptr);
    *first = n > 0 ? convertField(fields[0]) : nullptr;
    *second = n > 1 ? convertField(fields[1]) : nullptr;
    return n > 0;
}

// --- HiFi ---

QByteArray hifiDefaultsJson()
{
    QByteArray out = takeBytes(td_hifi_defaults_json());
    return out.isEmpty() ? QByteArray("{}") : out;
}

std::unique_ptr<HiFi> HiFi::open(const QString &path, InputFormat fmt, double rfHz, const QByteArray &optionsJson,
                                 QString *error)
{
    char *err = nullptr;
    td_hifi *h = td_hifi_open(path.toUtf8().constData(), toC(fmt), rfHz,
                              optionsJson.isEmpty() ? nullptr : optionsJson.constData(), &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e.isEmpty() ? QStringLiteral("cannot open HiFi RF") : e;
        return nullptr;
    }
    std::unique_ptr<HiFi> d(new HiFi);
    d->m_handle = h;
    return d;
}

HiFi::~HiFi()
{
    if (m_handle)
        td_hifi_free(m_handle);
}

double HiFi::sampleRate() const { return td_hifi_sample_rate(m_handle); }
int HiFi::channels() const { return int(td_hifi_channels(m_handle)); }
qint64 HiFi::frames() const { return td_hifi_frames(m_handle); }
bool HiFi::read(qint64 frame, int count, float *out) const { return td_hifi_read(m_handle, frame, count, out); }
bool HiFi::tryRead(qint64 frame, int count, float *out) const { return td_hifi_try_read(m_handle, frame, count, out); }
bool HiFi::isReady(qint64 frame, qint64 count) const { return td_hifi_is_ready(m_handle, frame, count); }
void HiFi::prefetch(qint64 frame, qint64 count) const { td_hifi_prefetch(m_handle, frame, count); }
bool HiFi::peaks(qint64 frame, qint64 count, int bins, float *out) const { return td_hifi_peaks(m_handle, frame, count, bins, out); }
QByteArray HiFi::infoJson() const { return takeBytes(td_hifi_info_json(m_handle)); }

} // namespace td
