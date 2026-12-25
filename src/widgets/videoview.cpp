#include "widgets/videoview.h"
#include "settings/settingsmodel.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <QPainter>
#include <QWheelEvent>

#include <cmath>

namespace {
// Default active frame lines as tbc-chroma-decoder uses them.
void activeLines(const VideoParams &p, int *first, int *last)
{
    const bool is525 = p.fieldHeight < 290;
    *first = is525 ? 40 : 44;
    *last = is525 ? 525 : 620;
    *last = std::min(*last, p.fieldHeight * 2);
}

// The parts of VideoParams the picture's layout and shape depend on.
bool sameLayoutParams(const VideoParams &a, const VideoParams &b)
{
    return a.fieldHeight == b.fieldHeight && a.fieldWidth == b.fieldWidth && a.activeVideoStart == b.activeVideoStart
        && a.activeVideoEnd == b.activeVideoEnd && a.isWidescreen == b.isWidescreen;
}

// Device pixels a target rectangle covers (snapped, as painted).
QRect deviceRect(const QRectF &target, qreal dpr)
{
    return QRect(qRound(target.left() * dpr), qRound(target.top() * dpr), std::max(1, qRound(target.width() * dpr)),
                 std::max(1, qRound(target.height() * dpr)));
}
} // namespace

// Layout and geometry as pure functions of a snapshot of the view's state:
// paintEvent() uses them on the GUI thread, displayTransform() on the
// engine's render threads.
QRect VideoView::sourceRectFor(const QImage &image, Range range, const VideoParams &params)
{
    if (image.isNull())
        return {};
    if (range == Range::Full || !params.isValid())
        return image.rect();
    int first, last;
    activeLines(params, &first, &last);
    const int x0 = std::clamp(params.activeVideoStart, 0, image.width() - 1);
    const int x1 = std::clamp(params.activeVideoEnd, x0 + 1, image.width());
    return QRect(x0, first, x1 - x0, std::max(1, last - first));
}

QImage VideoView::composeLayout(const QImage &image, const LayoutState &st)
{
    if (image.isNull())
        return {};
    const QRect src = sourceRectFor(image, st.range, st.params);
    QImage woven = image.copy(src);
    if (st.blackLevel > 0) {
        // colorlevels=rimin=N/255 (…): out = (in - N) / (255 - N) * 255.
        if (woven.format() != QImage::Format_RGB888 && woven.format() != QImage::Format_Grayscale8)
            woven = woven.convertToFormat(QImage::Format_RGB888);
        uchar lut[256];
        const double scale = 255.0 / (255 - st.blackLevel);
        for (int v = 0; v < 256; ++v)
            lut[v] = uchar(std::clamp(int(std::lround((v - st.blackLevel) * scale)), 0, 255));
        const int bytes = woven.width() * (woven.format() == QImage::Format_RGB888 ? 3 : 1);
        for (int y = 0; y < woven.height(); ++y) {
            uchar *line = woven.scanLine(y);
            for (int x = 0; x < bytes; ++x)
                line[x] = lut[line[x]];
        }
    }
    if (st.picture == Picture::Frame)
        return woven;
    // Lines of the first field are the even frame lines of the full frame.
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int h = woven.height();
    auto fieldImage = [&](int parity) {
        const int lines = (h - parity + 1) / 2;
        QImage out(woven.width(), std::max(1, lines), woven.format());
        for (int y = 0; y < lines; ++y) {
            const int srcLine = y * 2 + parity;
            if (srcLine < h)
                memcpy(out.scanLine(y), woven.constScanLine(srcLine), size_t(std::min(out.bytesPerLine(), woven.bytesPerLine())));
        }
        return out;
    };
    const QImage f1 = fieldImage(parityFirst);
    const QImage f2 = fieldImage(1 - parityFirst);
    switch (st.picture) {
    case Picture::SplitFields: {
        QImage out(woven.width(), f1.height() + f2.height() + 4, woven.format());
        out.fill(Qt::darkGray);
        QPainter p(&out);
        p.drawImage(0, 0, f1);
        p.drawImage(0, f1.height() + 4, f2);
        return out;
    }
    case Picture::FirstField:
        return f1;
    case Picture::SecondField:
        return f2;
    case Picture::StretchedField:
        return f1.scaled(f1.width(), f1.height() * 2, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    default:
        return woven;
    }
}

QRectF VideoView::targetRectFor(const QSize &imageSize, const LayoutState &st)
{
    if (imageSize.isEmpty())
        return {};
    double w = imageSize.width(), h = imageSize.height();
    if (st.aspect && st.params.isValid()) {
        int first, last;
        activeLines(st.params, &first, &last);
        const double activeW = std::max(1, st.params.activeVideoEnd - st.params.activeVideoStart);
        const double activeH = last - first;
        const double dar = st.widescreen || st.params.isWidescreen ? 16.0 / 9.0 : 4.0 / 3.0;
        const double par = (dar * activeH) / activeW; // pixel aspect ratio of the frame
        double lineScale = 1.0;
        if (st.picture == Picture::FirstField || st.picture == Picture::SecondField)
            lineScale = 2.0;
        w = w * par;
        h = h * lineScale;
    }
    const double vw = st.viewSize.width(), vh = st.viewSize.height();
    double scale;
    if (st.zoom > 0)
        scale = st.zoom;
    else
        scale = std::min(vw / w, vh / h);
    const double tw = w * scale, th = h * scale;
    return QRectF((vw - tw) / 2, (vh - th) / 2, tw, th);
}

VideoView::LayoutState VideoView::layoutState() const
{
    LayoutState st;
    st.picture = m_picture;
    st.range = m_range;
    st.blackLevel = m_blackLevel;
    st.aspect = m_aspect;
    st.widescreen = m_widescreen;
    st.zoom = m_zoom;
    st.params = m_params;
    st.viewSize = size();
    st.dpr = devicePixelRatioF();
    return st;
}

VideoView::DisplayTransform VideoView::displayTransform() const
{
    const LayoutState st = layoutState();
    if (st.viewSize.isEmpty())
        return {};
    return [st](const QImage &image) -> QImage {
        const QImage laid = composeLayout(image, st);
        if (laid.isNull())
            return {};
        const QRect dev = deviceRect(targetRectFor(laid.size(), st), st.dpr);
        // Zoomed past the view: only part would be shown; leave it to the
        // painter rather than keep huge images.
        if (dev.width() > qRound(st.viewSize.width() * st.dpr) + 2 || dev.height() > qRound(st.viewSize.height() * st.dpr) + 2)
            return {};
        const QImage src = laid.format() == QImage::Format_RGB32 ? laid : laid.convertToFormat(QImage::Format_RGB32);
        QImage out = src.size() == dev.size() ? src : src.scaled(dev.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        out.setDevicePixelRatio(st.dpr);
        return out;
    };
}

void VideoView::layoutChanged()
{
    ++m_transformSerial;
    m_display = QImage();
    emit displayTransformChanged();
}

void VideoView::setDisplayImage(const QImage &image, quint64 serial)
{
    m_display = image;
    m_displaySerial = serial;
    m_displayFor = m_image.cacheKey();
    if (!image.isNull())
        update();
}

VideoView::VideoView(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(320, 240);
    // Takes the keyboard focus (on click, and from the window at start), so
    // the single-key commands do not end up in a text field.
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(&m_scaleWatcher, &QFutureWatcher<QImage>::finished, this, &VideoView::onScaled);

    // Empty state: drawn on the dark picture background, so its colours are fixed.
    m_emptyPanel = new QWidget(this);
    m_emptyPanel->setObjectName(QStringLiteral("emptyPanel"));
    m_emptyPanel->setStyleSheet(QStringLiteral(
        "#emptyPanel QLabel { color: #9a9a9a; }"
        "#emptyPanel QLabel#emptyTitle { color: #e6e6e6; }"
        "#emptyPanel QLabel#recentHeading { color: #9a9a9a; font-weight: bold; }"
        "#emptyPanel QPushButton#openButton { color: white; background: #2f6fd0; border: 1px solid #3c7de0;"
        "  border-radius: 6px; padding: 7px 22px; }"
        "#emptyPanel QPushButton#openButton:hover { background: #3a7ce0; }"
        "#emptyPanel QPushButton#openButton:pressed { background: #285fb3; }"
        "#emptyPanel QPushButton#openButton:focus { border: 1px solid #a9c8ff; }"
        "#emptyPanel QPushButton#recentItem { background: transparent; border: 1px solid transparent; border-radius: 5px;"
        "  text-align: left; padding: 0; }"
        "#emptyPanel QPushButton#recentItem:hover { background: #333333; }"
        "#emptyPanel QPushButton#recentItem:focus { border: 1px solid #4a7fd0; }"
        "#emptyPanel QLabel#recentName { color: #dcdcdc; }"
        "#emptyPanel QLabel#recentDir { color: #8c8c8c; }"));
    auto *l = new QVBoxLayout(m_emptyPanel);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(10);
    auto *title = new QLabel(tr("No capture open"));
    title->setObjectName(QStringLiteral("emptyTitle"));
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() * 1.5);
    title->setFont(tf);
    title->setAlignment(Qt::AlignCenter);
    l->addWidget(title);
    auto *open = new QPushButton(tr("Open RF Capture…"));
    open->setObjectName(QStringLiteral("openButton"));
    open->setCursor(Qt::PointingHandCursor);
    QFont of = open->font();
    of.setPointSizeF(of.pointSizeF() * 1.1);
    open->setFont(of);
    connect(open, &QPushButton::clicked, this, &VideoView::emptyClicked);
    auto *openRow = new QHBoxLayout;
    openRow->addStretch();
    openRow->addWidget(open);
    openRow->addStretch();
    l->addLayout(openRow);
    auto *hint = new QLabel(tr("or drop an RF capture or project file here"));
    hint->setAlignment(Qt::AlignCenter);
    l->addWidget(hint);
    m_recentBox = new QWidget;
    auto *rl = new QVBoxLayout(m_recentBox);
    rl->setContentsMargins(0, 14, 0, 0);
    rl->setSpacing(2);
    l->addWidget(m_recentBox);
    m_recentBox->hide();
    updateEmptyPanel();
}

void VideoView::setEmptyState(bool empty)
{
    if (m_empty == empty)
        return;
    m_empty = empty;
    updateEmptyPanel();
    update();
}

void VideoView::setRecentFiles(const QStringList &files)
{
    auto *l = static_cast<QVBoxLayout *>(m_recentBox->layout());
    while (QLayoutItem *item = l->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (!files.isEmpty()) {
        auto *heading = new QLabel(tr("Recent"));
        heading->setObjectName(QStringLiteral("recentHeading"));
        heading->setContentsMargins(9, 0, 0, 2);
        l->addWidget(heading);
    }
    for (const QString &f : files) {
        const QFileInfo fi(f);
        auto *b = new QPushButton;
        b->setObjectName(QStringLiteral("recentItem"));
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(QDir::toNativeSeparators(f));
        b->setAccessibleName(tr("Open Recent: %1").arg(fi.fileName()));
        b->setAccessibleDescription(QDir::toNativeSeparators(f));
        auto *bl = new QHBoxLayout(b);
        bl->setContentsMargins(8, 4, 8, 4);
        bl->setSpacing(16);
        auto *name = new QLabel(fi.fileName());
        name->setObjectName(QStringLiteral("recentName"));
        auto *dir = new QLabel;
        dir->setObjectName(QStringLiteral("recentDir"));
        const QString d = QDir::toNativeSeparators(fi.absolutePath());
        dir->setText(dir->fontMetrics().elidedText(d, Qt::ElideMiddle, 240));
        for (QLabel *lab : {name, dir})
            lab->setAttribute(Qt::WA_TransparentForMouseEvents);
        bl->addWidget(name);
        bl->addStretch(1);
        bl->addWidget(dir);
        b->setMinimumHeight(name->sizeHint().height() + 10);
        b->setMinimumWidth(bl->sizeHint().width());
        connect(b, &QPushButton::clicked, this, [this, f] { emit recentFileClicked(f); });
        l->addWidget(b);
    }
    m_recentBox->setVisible(!files.isEmpty());
    updateEmptyPanel();
}

void VideoView::updateEmptyPanel()
{
    const bool show = m_empty && m_image.isNull() && m_message.isEmpty();
    m_emptyPanel->setVisible(show);
    if (!show)
        return;
    const QSize hint = m_emptyPanel->sizeHint();
    const int w = std::min(std::max(hint.width(), 420), std::max(200, width() - 40));
    const int h = std::min(hint.height(), std::max(100, height() - 20));
    m_emptyPanel->setGeometry((width() - w) / 2, std::max(10, (height() - h) / 2 - 20), w, h);
}

void VideoView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateEmptyPanel();
    layoutChanged();
}

VideoView::~VideoView()
{
    m_scaleWatcher.waitForFinished();
}

void VideoView::requestScaled(const QImage &img, const QSize &size, qreal dpr)
{
    const ScaleRequest req{img, size, dpr};
    if (m_scaling) {
        m_scalePending = req; // replaces an older waiting request
        m_hasScalePending = true;
        return;
    }
    m_scaling = true;
    m_scaleRunning = req;
    m_scaleWatcher.setFuture(QtConcurrent::run([req] {
        const QImage src = req.image.format() == QImage::Format_RGB32 ? req.image : req.image.convertToFormat(QImage::Format_RGB32);
        QImage out = src.size() == req.size ? src : src.scaled(req.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        out.setDevicePixelRatio(req.dpr);
        return out;
    }));
}

void VideoView::onScaled()
{
    m_scaling = false;
    m_scaled = m_scaleWatcher.result();
    m_scaledKey = m_scaleRunning.image.cacheKey();
    m_scaleRunning = ScaleRequest{};
    if (m_hasScalePending) {
        m_hasScalePending = false;
        const ScaleRequest req = m_scalePending;
        m_scalePending = ScaleRequest{};
        // Still the shown picture, and not the one just scaled?
        const bool done = req.image.cacheKey() == m_scaledKey && req.size == m_scaled.size()
            && qFuzzyCompare(req.dpr, m_scaled.devicePixelRatio());
        if (!done && req.image.cacheKey() == m_layoutCache.cacheKey())
            requestScaled(req.image, req.size, req.dpr);
    }
    update();
}

void VideoView::setFrame(const FramePtr &frame, const QImage &image, const VideoParams &params)
{
    m_frame = frame;
    m_image = image;
    const bool paramsChanged = !sameLayoutParams(m_params, params);
    m_params = params;
    m_layoutDirty = true;
    m_display = QImage(); // setDisplayImage() follows when there is one
    if (paramsChanged)
        layoutChanged();
    updateEmptyPanel();
    update();
}

void VideoView::setPlaying(bool playing)
{
    if (m_playing == playing)
        return;
    m_playing = playing;
    if (!playing) {
        m_fast = QImage();
        m_fastKey = 0;
    }
    update(); // paused: the smoothed picture
}

void VideoView::clearFrame()
{
    m_frame.reset();
    m_image = QImage();
    m_layoutDirty = true;
    updateEmptyPanel();
    update();
}

void VideoView::setPicture(Picture p)
{
    m_picture = p;
    m_layoutDirty = true;
    layoutChanged();
    update();
}

void VideoView::setRange(Range r)
{
    m_range = r;
    m_layoutDirty = true;
    layoutChanged();
    update();
}

void VideoView::setAspectCorrection(bool on)
{
    m_aspect = on;
    layoutChanged();
    update();
}

void VideoView::applyPreviewLook(const SettingsModel &settings)
{
    setWidescreen(settings.flag(QStringLiteral("preview_anamorphic")));
    const QString black = settings.value(QStringLiteral("preview_black_level")).toString();
    setBlackLevel(black == QLatin1String("auto") ? 0 : black.toInt());
}

void VideoView::setWidescreen(bool on)
{
    m_widescreen = on;
    layoutChanged();
    update();
}

void VideoView::setBlackLevel(int level)
{
    level = std::clamp(level, 0, 254);
    if (level == m_blackLevel)
        return;
    m_blackLevel = level;
    m_layoutDirty = true;
    layoutChanged();
    update();
}

void VideoView::setShowDropouts(bool on)
{
    m_dropouts = on;
    update();
}

void VideoView::setShowGuides(bool on)
{
    m_guides = on;
    update();
}

void VideoView::setLineMarkerVisible(bool visible)
{
    if (visible == m_lineMarkerVisible)
        return;
    m_lineMarkerVisible = visible;
    update();
}

void VideoView::setZoom(double zoom)
{
    m_zoom = zoom;
    layoutChanged();
    update();
}

void VideoView::setMessage(const QString &message, const QString &action)
{
    if (m_message == message && m_messageAction == action)
        return;
    m_message = message;
    m_messageAction = message.isEmpty() ? QString() : action;
    if (m_messageAction.isEmpty()) {
        m_actionRect = QRect();
        unsetCursor();
    }
    updateEmptyPanel();
    update();
}

QRect VideoView::sourceRect() const
{
    return sourceRectFor(m_image, m_range, m_params);
}

QImage VideoView::layout() const
{
    if (!m_layoutDirty)
        return m_layoutCache;
    m_layoutDirty = false;
    m_layoutCache = composeLayout(m_image, layoutState());
    return m_layoutCache;
}

QImage VideoView::composedImage() const
{
    return layout();
}

QRectF VideoView::targetRect(const QSize &imageSize) const
{
    return targetRectFor(imageSize, layoutState());
}

void VideoView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QImage img = layout();
    QRectF target = targetRect(img.size());
    {
        // Background around the picture only (the picture is opaque).
        QRegion bg(rect());
        if (!img.isNull())
            bg -= QRect(QPoint(int(std::ceil(target.left())), int(std::ceil(target.top()))),
                        QPoint(int(std::floor(target.right())) - 1, int(std::floor(target.bottom())) - 1));
        for (const QRect &r : bg)
            p.fillRect(r, QColor(24, 24, 24));
    }
    if (!img.isNull()) {
        // The picture is scaled to the target's device pixels once per
        // picture and size, on a worker thread (newest request wins), and
        // cached: repaints (window activation, overlays, hover) only blit it.
        const qreal dpr = devicePixelRatioF();
        const QRect dev = deviceRect(target, dpr);
        target = QRectF(dev.left() / dpr, dev.top() / dpr, dev.width() / dpr, dev.height() / dpr);
        if (!m_display.isNull() && m_displaySerial == m_transformSerial && m_displayFor == m_image.cacheKey()
            && m_display.size() == dev.size() && qFuzzyCompare(m_display.devicePixelRatio(), dpr)) {
            // Scaled ahead by the engine's render threads (displayTransform()).
            p.drawImage(target.topLeft(), m_display);
        } else if (m_scaledKey == img.cacheKey() && m_scaled.size() == dev.size() && qFuzzyCompare(m_scaled.devicePixelRatio(), dpr)) {
            p.drawImage(target.topLeft(), m_scaled);
        } else if (m_playing) {
            // Playing, not scaled ahead (yet: just after a resize or a
            // seek): the frame now, when the playback clock shows it, not
            // when a worker's scaled copy is done (that came a variable few
            // ms later, or a frame late: uneven frame times). Bilinear in
            // the painter is fast enough per frame; RGB32 is its fast path.
            if (m_fastKey != img.cacheKey()) {
                m_fastKey = img.cacheKey();
                m_fast = img.format() == QImage::Format_RGB32 ? img : img.convertToFormat(QImage::Format_RGB32);
            }
            p.save();
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(target, m_fast);
            p.restore();
        } else {
            requestScaled(img, dev.size(), dpr);
            // Meanwhile: the previous picture if it fits (one picture late for
            // a few ms, e.g. in playback), else this one without smoothing.
            if (m_scaled.size() == dev.size() && qFuzzyCompare(m_scaled.devicePixelRatio(), dpr))
                p.drawImage(target.topLeft(), m_scaled);
            else
                p.drawImage(target, img);
        }
        const QRect src = sourceRect();
        const double sx = target.width() / img.width();
        const double sy = target.height() / img.height();

        // Dropout overlay (frame and split layouts).
        if (m_dropouts && m_frame && (m_picture == Picture::Frame || m_picture == Picture::SplitFields)) {
            p.setPen(QPen(QColor(255, 40, 40, 220), std::max(1.5, sy)));
            for (int fi = 0; fi < 2; ++fi) {
                const FieldPtr &field = fi == 0 ? m_frame->first : m_frame->second;
                if (!field)
                    continue;
                const bool isFirst = field->isFirstField;
                for (const DropoutSpan &d : field->dropouts) {
                    const int frameLine = (d.fieldLine - 1) * 2 + (isFirst ? 0 : 1);
                    int row = 0, rows = 1;
                    if (!rowsOfFrameLine(frameLine, &row, &rows))
                        continue;
                    const double y = row;
                    const double x0 = std::max(d.startx, src.left()) - src.left();
                    const double x1 = std::min(d.endx, src.right() + 1) - src.left();
                    if (x1 <= x0)
                        continue;
                    p.drawLine(QPointF(target.left() + x0 * sx, target.top() + (y + 0.5) * sy),
                               QPointF(target.left() + x1 * sx, target.top() + (y + 0.5) * sy));
                }
            }
        }
        // Active-area guides in full-frame range.
        if (m_guides && m_params.isValid() && m_range == Range::Full && m_picture == Picture::Frame) {
            int first, last;
            activeLines(m_params, &first, &last);
            p.setPen(QPen(QColor(80, 200, 255, 200), 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(target.left() + m_params.activeVideoStart * sx, target.top() + first * sy,
                              (m_params.activeVideoEnd - m_params.activeVideoStart) * sx, (last - first) * sy));
            p.setPen(QPen(QColor(255, 200, 80, 200), 1, Qt::DotLine));
            p.drawLine(QPointF(target.left() + m_params.colourBurstStart * sx, target.top()),
                       QPointF(target.left() + m_params.colourBurstStart * sx, target.bottom()));
            p.drawLine(QPointF(target.left() + m_params.colourBurstEnd * sx, target.top()),
                       QPointF(target.left() + m_params.colourBurstEnd * sx, target.bottom()));
        }
        int markRow = 0, markRows = 1;
        if (m_lineMarkerVisible && rowsOfFrameLine(m_hoverLine, &markRow, &markRows)) {
            const double y = markRow + (markRows - 1) / 2.0; // centre of the rows, as row y + 0.5 below
            if (y >= 0 && y < img.height()) {
                p.setPen(QPen(QColor(255, 255, 0, 120), 1));
                p.drawLine(QPointF(target.left(), target.top() + (y + 0.5) * sy),
                           QPointF(target.right(), target.top() + (y + 0.5) * sy));
            }
        }
    }

    m_actionRect = QRect();
    if (!m_message.isEmpty()) {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 1.2);
        p.setFont(f);
        const QRect area = rect().adjusted(40, 0, -40, 0);
        const QRect br = p.fontMetrics().boundingRect(area, Qt::AlignCenter | Qt::TextWordWrap, m_message);
        QFont lf = font();
        lf.setPointSizeF(lf.pointSizeF() * 1.1);
        lf.setUnderline(true);
        const QFontMetrics lfm(lf);
        const int linkH = m_messageAction.isEmpty() ? 0 : lfm.height() + 10;
        const int linkW = m_messageAction.isEmpty() ? 0 : lfm.horizontalAdvance(m_messageAction);
        QRect box = br.adjusted(-16, -12, 16, 12 + linkH);
        if (linkW + 32 > box.width())
            box.adjust(-(linkW + 32 - box.width()) / 2, 0, (linkW + 32 - box.width() + 1) / 2, 0);
        box.translate(0, -linkH / 2);
        p.fillRect(box, QColor(0, 0, 0, 190));
        p.setPen(QColor(255, 210, 120));
        p.drawText(QRect(box.left(), box.top(), box.width(), box.height() - linkH), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        if (!m_messageAction.isEmpty()) {
            p.setFont(lf);
            p.setPen(QColor(130, 190, 255));
            m_actionRect = QRect(box.center().x() - linkW / 2, box.bottom() - linkH - 2, linkW, lfm.height() + 4);
            p.drawText(m_actionRect, Qt::AlignCenter, m_messageAction);
        }
        p.setFont(font());
    }
}

int VideoView::frameLineOfRow(int row) const
{
    if (m_image.isNull() || row < 0)
        return -1;
    // As layout(): the first field (even frame lines) is fieldImage(parityFirst).
    const QRect src = sourceRect();
    const int h = src.height();
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int firstLines = std::max(1, (h - parityFirst + 1) / 2);
    auto line = [&](int parity, int fieldRow) {
        const int r = fieldRow * 2 + parity;
        return r < h ? src.top() + r : -1;
    };
    switch (m_picture) {
    case Picture::Frame:
        return row < h ? src.top() + row : -1;
    case Picture::SplitFields:
        if (row < firstLines)
            return line(parityFirst, row);
        if (row >= firstLines + 4)
            return line(1 - parityFirst, row - firstLines - 4);
        return -1; // the gap between the fields
    case Picture::FirstField:
        return line(parityFirst, row);
    case Picture::SecondField:
        return line(1 - parityFirst, row);
    case Picture::StretchedField:
        return line(parityFirst, row / 2);
    }
    return -1;
}

bool VideoView::rowsOfFrameLine(int frameLine, int *row, int *rows) const
{
    if (m_image.isNull() || frameLine < 0)
        return false;
    const QRect src = sourceRect();
    const int rel = frameLine - src.top();
    if (rel < 0 || rel >= src.height())
        return false;
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int firstLines = std::max(1, (src.height() - parityFirst + 1) / 2);
    const bool inFirst = rel % 2 == parityFirst;
    const int fieldRow = rel / 2;
    *rows = 1;
    switch (m_picture) {
    case Picture::Frame:
        *row = rel;
        return true;
    case Picture::SplitFields:
        *row = inFirst ? fieldRow : firstLines + 4 + fieldRow;
        return true;
    case Picture::FirstField:
        *row = fieldRow;
        return inFirst;
    case Picture::SecondField:
        *row = fieldRow;
        return !inFirst;
    case Picture::StretchedField:
        *row = fieldRow * 2;
        *rows = 2;
        return inFirst;
    }
    return false;
}

int VideoView::frameLineAt(const QPointF &pos) const
{
    if (m_image.isNull())
        return -1;
    const QImage img = layout();
    const QRectF target = targetRect(img.size());
    if (img.isNull() || !target.contains(pos))
        return -1;
    const int y = int((pos.y() - target.top()) / target.height() * img.height());
    return frameLineOfRow(std::clamp(y, 0, img.height() - 1));
}

void VideoView::setMarkedLine(int frameLine)
{
    frameLine = std::max(-1, frameLine);
    if (frameLine == m_hoverLine)
        return;
    m_hoverLine = frameLine;
    update();
}

void VideoView::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_actionRect.isNull()) {
        if (m_actionRect.contains(event->position().toPoint()))
            setCursor(Qt::PointingHandCursor);
        else
            unsetCursor();
    }
    const int line = frameLineAt(event->position());
    // Dragging picks the line under the cursor; off the picture (or over the
    // gap between split fields) the line scope and the marker keep theirs.
    if (line >= 0 && line != m_hoverLine && (event->buttons() & Qt::LeftButton)) {
        m_hoverLine = line;
        emit frameLineClicked(line);
        update();
    }
    if (line >= 0)
        emit frameLineHovered(line);
}

void VideoView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_actionRect.contains(event->position().toPoint())) {
        emit messageActionClicked();
        return;
    }
    if (m_image.isNull() && m_message.isEmpty() && event->button() == Qt::LeftButton) {
        emit emptyClicked();
        return;
    }
    const int line = frameLineAt(event->position());
    if (line >= 0) {
        m_hoverLine = line;
        emit frameLineClicked(line);
        update();
    }
}

void VideoView::wheelEvent(QWheelEvent *event)
{
    if (!(event->modifiers() & Qt::ControlModifier)) {
        event->ignore();
        return;
    }
    const QImage img = layout();
    const QRectF t = targetRect(img.size());
    double current = img.isNull() ? 1.0 : t.width() / std::max(1, img.width());
    current *= std::pow(1.15, event->angleDelta().y() / 120.0);
    m_zoom = std::clamp(current, 0.1, 8.0);
    update();
}
