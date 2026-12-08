// A small indeterminate-progress spinner: a rotating arc in the palette's
// text colour, sized to the font height. The timer only runs while visible.
#pragma once

#include <QPainter>
#include <QTimer>
#include <QWidget>

#include <algorithm>

class BusySpinner : public QWidget
{
public:
    explicit BusySpinner(QWidget *parent = nullptr) : QWidget(parent)
    {
        const int s = fontMetrics().height();
        setFixedSize(s, s);
        m_timer.setInterval(40);
        QObject::connect(&m_timer, &QTimer::timeout, this, [this] {
            m_angle = (m_angle + 30) % 360;
            update();
        });
    }

protected:
    void showEvent(QShowEvent *) override { m_timer.start(); }
    void hideEvent(QHideEvent *) override { m_timer.stop(); }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal w = std::max<qreal>(1.5, width() / 8.0);
        const QRectF r = QRectF(rect()).adjusted(w, w, -w, -w);
        const QColor c = palette().color(QPalette::WindowText);
        QColor track = c;
        track.setAlphaF(0.2f);
        QPen pen(track, w, Qt::SolidLine, Qt::RoundCap);
        p.setPen(pen);
        p.drawEllipse(r);
        pen.setColor(c);
        p.setPen(pen);
        p.drawArc(r, -m_angle * 16, -100 * 16); // clockwise sweep
    }

private:
    QTimer m_timer;
    int m_angle = 0;
};
