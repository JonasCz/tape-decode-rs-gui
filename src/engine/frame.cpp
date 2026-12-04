#include "engine/frame.h"

#include <algorithm>
#include <cmath>

namespace {

// Map a 16-bit IRE-scaled sample to 8 bits using the capture's black/white levels.
struct LevelMap
{
    double black, scale;
    explicit LevelMap(const VideoParams &p)
    {
        black = p.black16bIre;
        const double white = p.white16bIre > p.black16bIre ? p.white16bIre : 65535.0;
        scale = 255.0 / (white - black);
    }
    uchar operator()(quint16 v) const
    {
        const double y = (double(v) - black) * scale;
        return uchar(std::clamp(y, 0.0, 255.0));
    }
};

void drawField(QImage &img, const FieldData *field, int lineOffset, const VideoParams &p, bool chroma)
{
    if (!field)
        return;
    const QVector<quint16> &plane = chroma ? field->chroma : field->luma;
    if (plane.size() < p.fieldWidth * p.fieldHeight)
        return;
    LevelMap map(p);
    for (int line = 0; line < p.fieldHeight; ++line) {
        const int y = line * 2 + lineOffset;
        if (y >= img.height())
            break;
        uchar *dst = img.scanLine(y);
        const quint16 *src = plane.constData() + size_t(line) * p.fieldWidth;
        if (chroma) {
            // Chroma TBC is centred on mid-scale; show with gain around grey.
            for (int x = 0; x < p.fieldWidth; ++x) {
                const int v = 128 + (int(src[x]) - 32768) / 64;
                const uchar g = uchar(std::clamp(v, 0, 255));
                dst[x * 3] = dst[x * 3 + 1] = dst[x * 3 + 2] = g;
            }
        } else {
            for (int x = 0; x < p.fieldWidth; ++x) {
                const uchar g = map(src[x]);
                dst[x * 3] = dst[x * 3 + 1] = dst[x * 3 + 2] = g;
            }
        }
    }
}

} // namespace

QImage RawRenderer::render(const QVector<FramePtr> &window, int target, const VideoParams &p,
                           const RenderSettings &settings)
{
    const FramePtr &frame = window.value(target);
    if (!frame || !p.isValid())
        return {};
    QImage img(p.fieldWidth, p.fieldHeight * 2, QImage::Format_RGB888);
    img.fill(Qt::black);
    const bool chroma = settings.source == RenderSettings::Source::ChromaOnly;
    const FieldData *first = frame->first.get();
    const FieldData *second = frame->second.get();
    // First field on even frame lines, second on odd (as tbc-tools weaves).
    const bool firstIsFirst = first && first->isFirstField;
    drawField(img, first, firstIsFirst ? 0 : 1, p, chroma);
    if (second)
        drawField(img, second, firstIsFirst ? 1 : 0, p, chroma);
    else // line-double a lone field
        for (int y = 0; y + 1 < img.height(); y += 2)
            memcpy(img.scanLine(y + (firstIsFirst ? 1 : 0)), img.scanLine(y + (firstIsFirst ? 0 : 1)),
                   size_t(img.bytesPerLine()));
    return img;
}
