#include "settings/rowlayout.h"

#include <QEvent>
#include <QGridLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QPainter>
#include <QStyle>
#include <QToolTip>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace rowlayout {

namespace {
const char *kGridProperty = "tdgui_rowgrid";
constexpr int kIndent = 14; // rows sit under the header text, past its arrow
constexpr int kAccessory = 22;

// A one-line row label that elides (…) instead of wrapping or widening the
// dock; the full text is its tooltip then.
class RowLabel : public QLabel
{
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {fontMetrics().averageCharWidth() * 4, QLabel::minimumSizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent *e) override
    {
        if (!elided()) {
            QLabel::paintEvent(e);
            return;
        }
        QPainter p(this);
        const QRect r = contentsRect();
        style()->drawItemText(&p, r, int(alignment()), palette(), isEnabled(),
                              fontMetrics().elidedText(text(), Qt::ElideRight, r.width()), foregroundRole());
    }
    bool event(QEvent *e) override
    {
        if (e->type() == QEvent::ToolTip && toolTip().isEmpty() && elided()) {
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), text(), this);
            return true;
        }
        return QLabel::event(e);
    }

private:
    bool elided() const { return fontMetrics().horizontalAdvance(text()) > contentsRect().width(); }
};
} // namespace

Section makeSection(const QString &title, const QString &stateKey, bool defaultExpanded)
{
    Section s;
    s.box = new QWidget;
    auto *bl = new QVBoxLayout(s.box);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(1);
    s.header = new QToolButton(s.box);
    s.header->setText(QString(title).replace(QLatin1Char('&'), QStringLiteral("&&"))); // not a mnemonic
    s.header->setCheckable(true);
    s.header->setChecked(stateKey.isEmpty() ? defaultExpanded : QSettings().value(stateKey, defaultExpanded).toBool());
    s.header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    s.header->setArrowType(s.header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
    s.header->setAutoRaise(true);
    s.header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    s.header->setAccessibleName(title);
    QFont f = s.header->font();
    f.setBold(true);
    s.header->setFont(f);
    s.body = new QWidget(s.box); // parented before setVisible: a parentless widget shown is a window of its own
    s.grid = makeGrid(s.body);
    s.body->setVisible(s.header->isChecked());
    QToolButton *header = s.header;
    QWidget *body = s.body;
    QObject::connect(header, &QToolButton::toggled, body, [header, body, stateKey](bool on) {
        if (!stateKey.isEmpty())
            QSettings().setValue(stateKey, on);
        body->setVisible(on);
        header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    bl->addWidget(s.header);
    bl->addWidget(s.body);
    return s;
}

void setExpanded(const Section &s, bool on)
{
    s.header->setChecked(on);
}

QGridLayout *makeGrid(QWidget *body, bool topLevel)
{
    auto *g = new QGridLayout(body);
    g->setContentsMargins(topLevel ? 4 : kIndent, 0, 0, topLevel ? 2 : 6);
    if (topLevel)
        body->setProperty("tdgui_rowgrid_toplevel", true);
    g->setHorizontalSpacing(6);
    g->setVerticalSpacing(3);
    g->setColumnStretch(1, 1);
    body->setProperty(kGridProperty, true);
    return g;
}

int addRow(QGridLayout *grid, QWidget *label, QWidget *field, QWidget *accessory)
{
    const int row = grid->rowCount();
    if (label)
        grid->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    if (field)
        grid->addWidget(field, row, 1);
    if (accessory)
        grid->addWidget(accessory, row, 2, Qt::AlignCenter);
    grid->setColumnMinimumWidth(2, kAccessory);
    return row;
}

QLabel *makeLabel(const QString &text, QWidget *buddy)
{
    auto *l = new RowLabel(text);
    l->setWordWrap(false);
    l->setTextFormat(Qt::PlainText);
    if (buddy) {
        l->setBuddy(buddy);
        // Screen readers: the field is named by its label (Qt does this for
        // buddies on some platforms only).
        QString name = text;
        name.remove(QLatin1Char('&'));
        if (buddy->accessibleName().isEmpty())
            buddy->setAccessibleName(name);
    }
    return l;
}

QToolButton *accessoryButton()
{
    auto *b = new QToolButton;
    b->setAutoRaise(true);
    b->setIconSize(QSize(16, 16));
    b->setFocusPolicy(Qt::TabFocus);
    b->setFixedSize(kAccessory, kAccessory);
    return b;
}

void align(QWidget *root, int width)
{
    QList<QGridLayout *> grids;
    if (root->property(kGridProperty).toBool())
        if (auto *g = qobject_cast<QGridLayout *>(root->layout()))
            grids << g;
    for (QWidget *w : root->findChildren<QWidget *>())
        if (w->property(kGridProperty).toBool())
            if (auto *g = qobject_cast<QGridLayout *>(w->layout()))
                grids << g;
    QList<QLabel *> labels;
    int labelW = 0, fieldMin = 0;
    for (QGridLayout *g : std::as_const(grids))
        for (int r = 0; r < g->rowCount(); ++r)
            if (QLayoutItem *it = g->itemAtPosition(r, 0))
                if (auto *l = qobject_cast<QLabel *>(it->widget()); l && g->itemAtPosition(r, 1) != it) {
                    // Changed rows have bold labels: room for that, so nothing shifts.
                    QFont bold = l->font();
                    bold.setBold(true);
                    labelW = std::max(labelW, QFontMetrics(bold).horizontalAdvance(l->text()) + 4);
                    labels << l;
                    // The narrowest the field next to it can be.
                    if (QLayoutItem *f = g->itemAtPosition(r, 1); f && f != it && f->widget()) {
                        QWidget *w = f->widget();
                        fieldMin = std::max(fieldMin, w->minimumWidth() > 0 ? w->minimumWidth() : w->minimumSizeHint().width());
                    }
                }
    if (width > 0 && !labels.isEmpty()) {
        // Narrow dock: the labels give way (elide) before the fields do.
        const int ch = labels.first()->fontMetrics().averageCharWidth();
        const int room = std::min(width - kIndent - 2 * 6 - kAccessory - fieldMin, (width - kIndent - kAccessory) * 52 / 100);
        labelW = std::clamp(room, ch * 7, std::max(labelW, ch * 7));
    }
    for (QLabel *l : std::as_const(labels)) {
        const bool top = l->parentWidget() && l->parentWidget()->property("tdgui_rowgrid_toplevel").toBool();
        l->setFixedWidth(top ? labelW + kIndent - 4 : labelW);
    }
}

} // namespace rowlayout
