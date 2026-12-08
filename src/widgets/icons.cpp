#include "widgets/icons.h"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>

#include <cmath>
#include <functional>

namespace icons {
namespace {

constexpr QColor kAccent(80, 140, 230);   // in/out colour on the timeline
constexpr QColor kMarker(220, 200, 60);   // marker colour on the timeline

// paint() draws into a 16x16 logical box.
QIcon make(const std::function<void(QPainter &, const QColor &)> &paint)
{
    QIcon icon;
    for (const QIcon::Mode mode : {QIcon::Normal, QIcon::Disabled}) {
        QColor fg = QApplication::palette().color(mode == QIcon::Disabled ? QPalette::Disabled : QPalette::Active,
                                                  QPalette::WindowText);
        for (const int scale : {1, 2}) {
            QPixmap pm(16 * scale, 16 * scale);
            pm.setDevicePixelRatio(scale);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            if (mode == QIcon::Disabled)
                p.setOpacity(0.45);
            paint(p, fg);
            p.end();
            icon.addPixmap(pm, mode);
        }
    }
    return icon;
}

void bracket(QPainter &p, bool in, const QColor &fg)
{
    QPen pen(kAccent, 2.2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin);
    p.setPen(pen);
    const double x = in ? 4 : 12, dx = in ? 3.5 : -3.5;
    p.drawPolyline(QPolygonF({QPointF(x + dx, 2.5), QPointF(x, 2.5), QPointF(x, 13.5), QPointF(x + dx, 13.5)}));
    // a small play-direction triangle inside the bracket
    p.setPen(Qt::NoPen);
    p.setBrush(fg);
    if (in)
        p.drawPolygon(QPolygonF({QPointF(8, 5), QPointF(13, 8), QPointF(8, 11)}));
    else
        p.drawPolygon(QPolygonF({QPointF(3, 5), QPointF(8, 8), QPointF(3, 11)}));
}

void pin(QPainter &p, double cx)
{
    p.setPen(QPen(kMarker.darker(140), 1));
    p.setBrush(kMarker);
    p.drawPolygon(QPolygonF({QPointF(cx - 4, 2), QPointF(cx + 4, 2), QPointF(cx + 4, 8), QPointF(cx, 12), QPointF(cx - 4, 8)}));
    p.setPen(QPen(kMarker, 1.4));
    p.drawLine(QPointF(cx, 12), QPointF(cx, 15));
}

} // namespace

namespace {
void tri(QPainter &p, const QColor &fg, double x0, double x1)
{
    p.setPen(Qt::NoPen);
    p.setBrush(fg);
    p.drawPolygon(QPolygonF({QPointF(x0, 3), QPointF(x1, 8), QPointF(x0, 13)}));
}
void bar(QPainter &p, const QColor &fg, double x)
{
    p.setPen(Qt::NoPen);
    p.setBrush(fg);
    p.drawRect(QRectF(x, 3, 2, 10));
}
} // namespace

QIcon stepBack()
{
    return make([](QPainter &p, const QColor &fg) {
        tri(p, fg, 11, 4);
        bar(p, fg, 12);
    });
}

QIcon stepForward()
{
    return make([](QPainter &p, const QColor &fg) {
        bar(p, fg, 2);
        tri(p, fg, 5, 12);
    });
}

QIcon goToStart()
{
    return make([](QPainter &p, const QColor &fg) {
        bar(p, fg, 1.5);
        tri(p, fg, 9, 3.5);
        tri(p, fg, 15, 9.5);
    });
}

QIcon goToEnd()
{
    return make([](QPainter &p, const QColor &fg) {
        tri(p, fg, 1, 6.5);
        tri(p, fg, 7, 12.5);
        bar(p, fg, 12.5);
    });
}

QIcon inPoint()
{
    return make([](QPainter &p, const QColor &fg) { bracket(p, true, fg); });
}

QIcon outPoint()
{
    return make([](QPainter &p, const QColor &fg) { bracket(p, false, fg); });
}

QIcon clearInOut()
{
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(kAccent, 1.8, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.drawPolyline(QPolygonF({QPointF(4, 3), QPointF(2, 3), QPointF(2, 13), QPointF(4, 13)}));
        p.drawPolyline(QPolygonF({QPointF(12, 3), QPointF(14, 3), QPointF(14, 13), QPointF(12, 13)}));
        p.setPen(QPen(fg, 1.8, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(5.5, 5.5), QPointF(10.5, 10.5));
        p.drawLine(QPointF(10.5, 5.5), QPointF(5.5, 10.5));
    });
}

QIcon addMarker()
{
    return make([](QPainter &p, const QColor &fg) {
        pin(p, 6);
        p.setPen(QPen(fg, 1.6, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(12.5, 8), QPointF(12.5, 14));
        p.drawLine(QPointF(9.5, 11), QPointF(15.5, 11));
    });
}

QIcon removeMarker()
{
    return make([](QPainter &p, const QColor &fg) {
        pin(p, 6);
        p.setPen(QPen(fg, 1.6, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(9.5, 11), QPointF(15.5, 11));
    });
}

QIcon previousMarker()
{
    return make([](QPainter &p, const QColor &fg) {
        pin(p, 11);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(6, 4), QPointF(1, 8), QPointF(6, 12)}));
    });
}

QIcon nextMarker()
{
    return make([](QPainter &p, const QColor &fg) {
        pin(p, 5);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(10, 4), QPointF(15, 8), QPointF(10, 12)}));
    });
}

QIcon loop()
{
    // two arrows chasing each other round a rounded rectangle
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(fg, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        QPainterPath top;
        top.moveTo(3, 9);
        top.lineTo(3, 6.5);
        top.quadTo(3, 4, 5.5, 4);
        top.lineTo(12, 4);
        p.drawPath(top);
        QPainterPath bottom;
        bottom.moveTo(13, 7);
        bottom.lineTo(13, 9.5);
        bottom.quadTo(13, 12, 10.5, 12);
        bottom.lineTo(4, 12);
        p.drawPath(bottom);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(11, 1.5), QPointF(14.5, 4), QPointF(11, 6.5)}));
        p.drawPolygon(QPolygonF({QPointF(5, 9.5), QPointF(1.5, 12), QPointF(5, 14.5)}));
    });
}

QIcon reset()
{
    // an open circle with an arrow head at its upper left end (counter-clockwise)
    return make([](QPainter &p, const QColor &fg) {
        const QPointF c(8, 8.3);
        const double r = 4.6;
        p.setPen(QPen(fg, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r), 225 * 16, 255 * 16);
        // the head sits at the end of the arc (120 degrees), pointing along the travel direction
        const double a = 120.0 * M_PI / 180.0;
        const QPointF end(c.x() + r * std::cos(a), c.y() - r * std::sin(a));
        const QPointF tan(-std::sin(a), -std::cos(a)); // counter-clockwise on screen (y down)
        const QPointF perp(-tan.y(), tan.x());
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({end + tan * 3.0, end - tan * 0.8 + perp * 2.6, end - tan * 0.8 - perp * 2.6}));
    });
}

QIcon warning()
{
    return make([](QPainter &p, const QColor &) {
        p.setPen(QPen(QColor(150, 95, 0), 1));
        p.setBrush(QColor(245, 180, 50));
        p.drawPolygon(QPolygonF({QPointF(8, 1.5), QPointF(15, 14.5), QPointF(1, 14.5)}));
        p.setPen(QPen(QColor(40, 25, 0), 1.8, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(8, 6), QPointF(8, 10));
        p.drawPoint(QPointF(8, 12.6));
    });
}

QIcon play()
{
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(4, 2), QPointF(14, 8), QPointF(4, 14)}));
    });
}

QIcon pause()
{
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawRect(QRectF(4, 2.5, 3, 11));
        p.drawRect(QRectF(9, 2.5, 3, 11));
    });
}

namespace {
void speaker(QPainter &p, const QColor &fg)
{
    p.setPen(Qt::NoPen);
    p.setBrush(fg);
    p.drawPolygon(QPolygonF({QPointF(1.5, 6), QPointF(4.5, 6), QPointF(8.5, 2.5), QPointF(8.5, 13.5), QPointF(4.5, 10),
                             QPointF(1.5, 10)}));
}
void framedWindow(QPainter &p, const QColor &fg)
{
    p.setPen(QPen(fg, 1.3));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(1.5, 2.5, 13, 11), 1.5, 1.5);
}
} // namespace

QIcon volume()
{
    return make([](QPainter &p, const QColor &fg) {
        speaker(p, fg);
        p.setPen(QPen(fg, 1.4, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(7, 5, 5, 6), -60 * 16, 120 * 16);
        p.drawArc(QRectF(6, 2.5, 9, 11), -60 * 16, 120 * 16);
    });
}

QIcon muted()
{
    return make([](QPainter &p, const QColor &fg) {
        speaker(p, fg);
        p.setPen(QPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(10.5, 5.5), QPointF(15, 10.5));
        p.drawLine(QPointF(15, 5.5), QPointF(10.5, 10.5));
    });
}

QIcon sidebarLeft()
{
    return make([](QPainter &p, const QColor &fg) {
        framedWindow(p, fg);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawRect(QRectF(2, 3, 4.5, 10));
    });
}

QIcon sidebarRight()
{
    return make([](QPainter &p, const QColor &fg) {
        framedWindow(p, fg);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawRect(QRectF(9.5, 3, 4.5, 10));
    });
}

QIcon panelBottom()
{
    return make([](QPainter &p, const QColor &fg) {
        framedWindow(p, fg);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawRect(QRectF(2, 9, 12, 4));
    });
}

QIcon legend()
{
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(fg, 1.3));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(1.5, 1.5, 13, 13));
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawEllipse(QRectF(7.1, 4, 1.8, 1.8));
        p.drawRect(QRectF(7.2, 6.8, 1.6, 5.4));
    });
}

QIcon exportOut()
{
    // an open-top box with an arrow rising out of it
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(fg, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(QPolygonF({QPointF(5, 7), QPointF(2.5, 7), QPointF(2.5, 14), QPointF(13.5, 14), QPointF(13.5, 7),
                                  QPointF(11, 7)}));
        p.drawLine(QPointF(8, 10.5), QPointF(8, 2.8));
        p.drawPolyline(QPolygonF({QPointF(5, 5.6), QPointF(8, 2.6), QPointF(11, 5.6)}));
    });
}

// --- Decode Settings dock ---

QIcon revert()
{
    // an undo arrow: a half loop over the top, its head at the lower left
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(fg, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        QPainterPath path(QPointF(12.5, 12.5));
        path.cubicTo(QPointF(14.5, 7.5), QPointF(11, 4.5), QPointF(8, 4.5));
        path.lineTo(QPointF(5.5, 4.5));
        p.drawPath(path);
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(2, 4.5), QPointF(6.2, 1.6), QPointF(6.2, 7.4)}));
    });
}

QIcon copy()
{
    // two overlapping sheets
    return make([](QPainter &p, const QColor &fg) {
        p.setPen(QPen(fg, 1.3));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(2.5, 2.5, 8, 9), 1.2, 1.2);
        p.setBrush(QApplication::palette().color(QPalette::Base));
        p.drawRoundedRect(QRectF(5.5, 5, 8, 9), 1.2, 1.2);
    });
}

} // namespace icons
