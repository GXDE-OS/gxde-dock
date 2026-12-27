// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QLocale>
#include <QVariantMap>

namespace BatteryHealth {

// Use energy (Wh) throughout so packs with different voltages can be combined.
// Never show one pack's health as the health of the entire computer.
inline QString percentage(const QList<QVariantMap> &batteries)
{
    double full = 0;
    double design = 0;
    for (const auto &battery : batteries) {
        if (!battery.contains("IsPresent"))
            return {};
        if (!battery.value("IsPresent").toBool())
            continue;

        const double packFull = battery.value("EnergyFull").toDouble();
        const double packDesign = battery.value("EnergyFullDesign").toDouble();
        if (!(packFull > 0 && packDesign > 0) || !qIsFinite(packFull) || !qIsFinite(packDesign))
            return {};
        full += packFull;
        design += packDesign;
    }
    if (!(design > 0) || !qIsFinite(full) || !qIsFinite(design))
        return {};

    const double value = qMin(1.0, full / design) * 100;
    return QLocale().toString(value, 'f', value == qRound(value) ? 0 : 2);
}

} // namespace BatteryHealth
