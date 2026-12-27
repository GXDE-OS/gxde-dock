// SPDX-License-Identifier: GPL-3.0-or-later
#include "batteryhealth.h"

#include <QDebug>
#include <limits>

int main()
{
    const auto pack = [](double full, double design) {
        return QVariantMap{{"IsPresent", true}, {"EnergyFull", full}, {"EnergyFullDesign", design}};
    };
    bool passed = true;
    const auto check = [&passed](const QList<QVariantMap> &batteries, const QString &expected) {
        const auto actual = BatteryHealth::percentage(batteries);
        if (actual != expected) {
            qWarning() << batteries << "expected" << expected << "got" << actual;
            passed = false;
        }
    };
    QLocale::setDefault(QLocale::c());
    check({pack(45.93525, 71.175)}, "64.54");
    check({pack(45, 50)}, "90");
    check({pack(51, 50)}, "100");
    check({pack(10, 20), pack(70, 80)}, "80");
    check({pack(70, 80), pack(10, 20)}, "80");
    check({pack(45, 50), {{"IsPresent", false}}}, "90");
    check({}, {});
    check({{{"IsPresent", false}}}, {});
    check({pack(25, 50), QVariantMap{}}, {});
    check({pack(25, 50), pack(10, 0)}, {});
    check({pack(0, 50)}, {});
    check({pack(-1, 50)}, {});
    check({pack(std::numeric_limits<double>::infinity(), 50)}, {});
    check({pack(50, std::numeric_limits<double>::quiet_NaN())}, {});
    QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));
    check({pack(45.93525, 71.175)}, "64,54");
    return passed ? 0 : 1;
}
