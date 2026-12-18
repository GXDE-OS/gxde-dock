/*
 * Copyright (C) 2011 ~ 2018 Deepin Technology Co., Ltd.
 *
 * Author:     sbw <sbw@sbw.so>
 *
 * Maintainer: sbw <sbw@sbw.so>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef DOCKSETTINGS_H
#define DOCKSETTINGS_H

#include "constants.h"
#include "dbus/dbusmenumanager.h"
#include "dbus/dbusdisplay.h"
#include "controller/dockitemcontroller.h"
#include "util/styledmenu.h"

#include "dbus/dockdaemoninterface.h"

#include <QAction>
#include <QMenu>

#include <QObject>
#include <QSize>

#include <QStyleFactory>

#include <dregionmonitor.h>

#define V20_CAPSULE_MARGIN 10
#define V20_CAPSULE_THIN_MARGIN 2

DWIDGET_USE_NAMESPACE

class QGSettings;
class QDBusServiceWatcher;
class QTimer;
class QScreen;
class QWidget;

using namespace Dock;
using DBusDock = DockDaemonInterface;

class WhiteMenu : public StyledMenu
{
    Q_OBJECT
public:
    WhiteMenu(QWidget * parent = nullptr)
        : StyledMenu(QStringLiteral("dlight2"), parent)
    {
    }

    virtual ~WhiteMenu() {}
};

class DockSettings : public QObject
{
    Q_OBJECT

public:
    static DockSettings& Instance();

    inline DisplayMode displayMode() const { return m_displayMode; }
    inline HideMode hideMode() const { return m_hideMode; }
    inline HideState hideState() const { return m_hideState; }
    inline Position position() const { return m_position; }
    inline V23Theme v23Theme() const { return m_v23Theme; }
    inline bool v23LightTheme() const { return m_v23Light; }
    inline bool v23Centered() const { return m_v23Centered; }
    inline V20Capsule v20Capsule() const { return m_displayMode == V23 ? m_v20Capsule : V20CapsuleNone; }
    int v20CapsuleRadius(const QRect &capsule) const;
    int v20Margin() const;
    inline int screenRawHeight() const { return m_screenRawHeight; }
    inline int screenRawWidth() const { return m_screenRawWidth; }
    inline int expandTimeout() const { return m_dockInter->showTimeout(); }
    inline int narrowTimeout() const { return 100; }
    inline bool autoHide() const { return m_autoHide; }
    inline bool isMaxSize() const { return m_isMaxSize; }
    const QRect primaryRect() const;
    inline const QRect primaryRawRect() const { return m_primaryRawRect; }
    inline const QRect frontendWindowRect() const { return m_frontendRect; }
    const QRect frontendWindowRect(QScreen *screen) const;
    inline const QSize windowSize() const { return m_mainWindowSize; }
    inline const quint8 Opacity() const { return m_opacity * 255; }
    inline const QSize fashionTraySize() const { return m_fashionTraySize; }

    const QSize panelSize() const;
    const QRect windowRect(const Position position, const bool hide = false) const;
    // 多屏: 按屏幕计算窗口矩形/尺寸
    const QRect windowRect(const Position position, const bool hide, QScreen *screen) const;
    const QSize windowSize(QScreen *screen) const;
    qreal dockRatio() const;

    QPoint adjustMenuPos(const QSize &menuSize, QScreen *screen,
                         const QPoint &anchor) const;
    QPoint popupMenuPosition(QWidget *sourceWindow, const QSize &menuSize,
                             const QPoint &localAnchor,
                             const QWidget *menu = nullptr) const;

    void showDockSettingsMenu(QWidget *sourceWindow, const QPoint &localPos);

signals:
    void dataChanged() const;
    void positionChanged(const Position prevPosition) const;
    void autoHideChanged(const bool autoHide) const;
    void displayModeChanegd() const;
    void windowVisibleChanged() const;
    void windowHideModeChanged() const;
    void windowGeometryChanged() const;
    void opacityChanged(const quint8 value) const;
    void v23ThemeChanged() const;
    void v23AlignmentChanged() const;
    void v20CapsuleChanged() const;

public slots:
    void updateGeometry();
    void setAutoHide(const bool autoHide);

private slots:
    void menuActionClicked(QAction *action);
    void onPositionChanged();
    void iconSizeChanged();
    void onDisplayModeChanged();
    void hideModeChanged();
    void hideStateChanged();
    void dockItemCountChanged();
    void primaryScreenChanged();
    void resetFrontendGeometry();
    void updateForbidPostions();
    void onOpacityChanged(const double value);
    void onFashionTraySizeChanged(const QSize &traySize);
    void resyncFromDaemon();

private:
    DockSettings(QWidget *parent = 0);
    DockSettings(DockSettings const &) = delete;
    DockSettings operator =(DockSettings const &) = delete;

    bool test(const Position pos, const QList<QRect> &otherScreens) const;
    QRect effectiveScreenRect(QScreen *screen) const;
    void calculateWindowConfig();
    void updateScreenSize();
    void gtkIconThemeChanged();

    Position currentPosition() const;
    DisplayMode currentDisplayMode() const;
    HideMode currentHideMode() const;
    int currentIconSize() const;
    double currentOpacity() const;
    void writePosition(const Position position);
    void writeDisplayMode(const DisplayMode mode);
    void applyDisplayMode(const DisplayMode mode);
    V23Theme currentV23Theme() const;
    void writeV23Theme(const V23Theme theme);
    void applyV23Theme();
    void writeV23Centered(const bool centered);
    void writeV20Capsule(const V20Capsule capsule);
    void applyV20Capsule(const V20Capsule capsule);
    void writeV20Radius(const V20Radius radius);
    void writeV20NoMargin(const bool noMargin);
    void writeHideMode(const HideMode mode);
    void writeIconSize(const int size);
    void onGsettingsChanged();

    void openSystemMonitor();

private:
    int m_iconSize;
    bool m_autoHide;
    bool m_isMaxSize;
    int m_screenRawHeight;
    int m_screenRawWidth;
    double m_opacity;
    QSet<Position> m_forbidPositions;
    Position m_position;
    HideMode m_hideMode;
    HideState m_hideState;
    DisplayMode m_displayMode;
    V23Theme m_v23Theme;
    bool m_v23Light = false;
    bool m_v23Centered = false;
    V20Capsule m_v20Capsule = V20CapsuleNone;
    V20Capsule m_v20Style = V20CapsuleSingle;
    V20Radius m_v20Radius = V20RadiusLarge;
    bool m_v20NoMargin = false;
    QRect m_primaryRawRect;
    QRect m_frontendRect;
    QSize m_mainWindowSize;
    QSize m_fashionTraySize;

    WhiteMenu m_settingsMenu;
    WhiteMenu *m_hideSubMenu;
    QWidget *m_menuMask = nullptr;
    QAction m_fashionModeAct;
    QAction m_efficientModeAct;
    QAction m_v23ModeAct;
    QAction m_themeFollowAct;
    QAction m_themeDarkAct;
    QAction m_themeLightAct;
    QAction *m_themeSubMenuAct = nullptr;
    QAction m_v23AlignLeftAct;
    QAction m_v23AlignCenterAct;
    QAction *m_v23AlignSubMenuAct = nullptr;
    QAction m_v20ModeAct;
    QAction m_v20SingleAct;
    QAction m_v20MultiAct;
    QAction m_v20NoMarginAct;
    QAction *m_v20CapsuleSubMenuAct = nullptr;
    QAction m_v20RadiusLargeAct;
    QAction m_v20RadiusMediumAct;
    QAction m_v20RadiusSmallAct;
    QAction *m_v20RadiusSubMenuAct = nullptr;
    QAction m_topPosAct;
    QAction m_bottomPosAct;
    QAction m_leftPosAct;
    QAction m_rightPosAct;
    QAction m_largeSizeAct;
    QAction m_mediumSizeAct;
    QAction m_smallSizeAct;
    QAction m_keepShownAct;
    QAction m_keepHiddenAct;
    QAction m_smartHideAct;
    QAction m_systemMonitor;
    QAction m_windowSplit;
    QAction m_searchAct;

    DBusDisplay *m_displayInter;
    DBusDock *m_dockInter;
    DockItemController *m_itemController;
    QPointer<DockItemController> m_menuItemController;

    QGSettings *m_dockGsettings;
    QGSettings *m_appearanceGsettings;
    bool m_daemonAvailable;
    QDBusServiceWatcher *m_daemonWatcher = nullptr;
    QTimer *m_daemonResyncTimer = nullptr;
    DRegionMonitor *m_menuRegionMonitor = nullptr;
};

#endif // DOCKSETTINGS_H
