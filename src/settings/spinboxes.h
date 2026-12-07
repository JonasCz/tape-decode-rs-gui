// A QDoubleSpinBox that shows its value without trailing zeros ("20 MHz",
// "1.4 MHz", not "20.0000 MHz"); typing keeps the full precision.
#pragma once

#include <QDoubleSpinBox>
#include <QLocale>

#include <cmath>

class TrimmedDoubleSpinBox : public QDoubleSpinBox
{
public:
    using QDoubleSpinBox::QDoubleSpinBox;

    // Decimals that a step needs (0.05 -> 2, 0.5 -> 1, 1 -> 0), at least `min`.
    static int decimalsFor(double step, int min = 0)
    {
        int d = 0;
        while (d < 6 && std::abs(step * std::pow(10.0, d) - std::round(step * std::pow(10.0, d))) > 1e-9)
            ++d;
        return std::max(d, min);
    }

    QString textFromValue(double value) const override
    {
        QString s = locale().toString(value, 'f', decimals());
        const QChar dp = locale().decimalPoint().at(0);
        if (s.contains(dp)) {
            while (s.endsWith(QLatin1Char('0')))
                s.chop(1);
            if (s.endsWith(dp))
                s.chop(1);
        }
        s.remove(locale().groupSeparator());
        return s;
    }
};
