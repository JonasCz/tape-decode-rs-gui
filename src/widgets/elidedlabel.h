// A one-line label for crowded bars: elides its text to the width it gets
// instead of growing, and asks for at most `maximumTextWidth` pixels.
#pragma once

#include <QPainter>
#include <QWidget>

class ElidedLabel : public QWidget
{
public:
    explicit ElidedLabel(QWidget *parent = nullptr) : QWidget(parent) { setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); }

    void setText(const QString &text)
    {
        if (text == m_text)
            return;
        m_text = text;
        updateGeometry();
        update();
    }
    QString text() const { return m_text; }
    // Elide only below this width (default: a few characters).
    void setMinimumTextWidth(int px)
    {
        m_minWidth = px;
        updateGeometry();
    }
    void setMaximumTextWidth(int px)
    {
        m_maxWidth = px;
        updateGeometry();
    }
    void setElideMode(Qt::TextElideMode mode) { m_mode = mode; }
    void setAlignment(Qt::Alignment a) { m_align = a; }

    QSize sizeHint() const override
    {
        const QFontMetrics fm(font());
        return {std::min(fm.horizontalAdvance(m_text) + 10, m_maxWidth), fm.height() + 2};
    }
    QSize minimumSizeHint() const override
    {
        const QFontMetrics fm(font());
        return {std::min(sizeHint().width(), m_minWidth >= 0 ? m_minWidth : fm.averageCharWidth() * 6), fm.height() + 2};
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, foregroundRole()));
        const QRect r = rect().adjusted(3, 0, -3, 0);
        p.drawText(r, int(m_align | Qt::AlignVCenter), fontMetrics().elidedText(m_text, m_mode, r.width()));
    }

private:
    QString m_text;
    int m_maxWidth = QWIDGETSIZE_MAX;
    int m_minWidth = -1;
    Qt::TextElideMode m_mode = Qt::ElideRight;
    Qt::Alignment m_align = Qt::AlignLeft;
};
