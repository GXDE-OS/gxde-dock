/*
 * Copyright (C) 2011 ~ 2018 Deepin Technology Co., Ltd.
 *
 * Author:     sbw <sbw@sbw.so>
 *
 * Maintainer: sbw <sbw@sbw.so>
 *             listenerri <listenerri@gmail.com>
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

#include "appitem.h"

#include "util/themeappicon.h"
#include "util/imagefactory.h"
#include "xcb/xcb_misc.h"
#include "components/appswingeffectbuilder.h"
#include "components/appspreviewprovider.h"
#include "dbus/dockdbusnames.h"

#include <X11/X.h>
#include <X11/Xlib.h>

#include <QPainter>
#include <QDrag>
#include <QMouseEvent>
#include <QApplication>
#include <QHBoxLayout>
#include <QGraphicsScene>
#include <QDBusInterface>
#include <QDBusReply>
#include <QTimeLine>
#include <QDateTime>
#include <QCursor>
#include <QFileInfo>

// QX11Info is NOT avaliable in Qt6, using own helper...
#include "../util/x11helper.h"
#include "../util/waylandhelper.h"
#include "../wayland/layershellhelper.h"
#include "../wayland/ukuiwindowmanagement.h"

#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

#define APP_DRAG_THRESHOLD      20

int AppItem::IconBaseSize;
qreal AppItem::IconBaseRatio = 1.0;
QPoint AppItem::MousePressPos;

AppItem::AppItem(const QDBusObjectPath &entry, QWidget *parent,
                 const quint32 windowId, const bool windowSplit)
    : DockItem(parent),
      m_appNameTips(new TipsWidget(this)),
      m_appPreviewTips(nullptr),
      m_itemEntryInter(new DockEntryInter(dockDBusService(), entry.path(), QDBusConnection::sessionBus(), this)),
      m_entryPath(entry.path()),

      m_swingEffectView(nullptr),
      m_itemAnimation(nullptr),

      m_wmHelper(DWindowManagerHelper::instance()),

      m_drag(nullptr),

      m_dragging(false),
      m_v23IconScaleAnimation(nullptr),
      m_v23IconScale(1.0),

      m_retryTimes(0),

      m_appIcon(QPixmap()),

      m_horizontalIndicator(QPixmap(":/indicator/resources/indicator.png")),
      m_verticalIndicator(QPixmap(":/indicator/resources/indicator_ver.png")),
      m_activeHorizontalIndicator(QPixmap(":/indicator/resources/indicator_active.png")),
      m_activeVerticalIndicator(QPixmap(":/indicator/resources/indicator_active_ver.png")),
      m_updateIconGeometryTimer(new QTimer(this)),
      m_retryObtainIconTimer(new QTimer(this)),

      m_smallWatcher(new QFutureWatcher<QPixmap>(this)),
      m_largeWatcher(new QFutureWatcher<QPixmap>(this)),

      m_windowSplit(windowSplit),
      m_windowId(windowId)
{
    QHBoxLayout *centralLayout = new QHBoxLayout;
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    setStyleSheet("background-color: rgba(255, 255, 255, 0);");  // 任务栏启动程序时不会出现阴影

    setAccessibleName(m_itemEntryInter->name());
    setAcceptDrops(true);
    setLayout(centralLayout);

    m_id = m_itemEntryInter->id();
    m_active = m_itemEntryInter->isActive();
    if (m_windowId != 0)
        m_active = m_active && m_itemEntryInter->currentWindow() == m_windowId;

    m_appNameTips->setObjectName("AppItemTips");
    m_appNameTips->setAccessibleName(m_itemEntryInter->name() + "-tips");
    m_appNameTips->setVisible(false);
    m_appNameTips->installEventFilter(this);

    m_updateIconGeometryTimer->setInterval(500);
    m_updateIconGeometryTimer->setSingleShot(true);

    m_retryObtainIconTimer->setInterval(500);
    m_retryObtainIconTimer->setSingleShot(true);

    connect(m_itemEntryInter, &DockEntryInter::IsActiveChanged, this, &AppItem::activeChanged);
    connect(m_itemEntryInter, &DockEntryInter::IsActiveChanged, this, static_cast<void (AppItem::*)()>(&AppItem::update));
    connect(m_itemEntryInter, &DockEntryInter::WindowInfosChanged, this, &AppItem::updateWindowInfos, Qt::QueuedConnection);
    // 不合并图标时按当前窗口判断高亮
    connect(m_itemEntryInter, &DockEntryInter::CurrentWindowChanged, this, &AppItem::activeChanged);
    connect(m_itemEntryInter, &DockEntryInter::CurrentWindowChanged, this, static_cast<void (AppItem::*)()>(&AppItem::update));
    // desktop file 可能晚于首次几何上报到达，到达后重新下发最小化几何
    connect(m_itemEntryInter, &DockEntryInter::DesktopFileChanged, this,
            [this] { m_updateIconGeometryTimer->start(); });
    connect(m_itemEntryInter, &DockEntryInter::IconChanged, this, &AppItem::refershIcon);

    connect(m_updateIconGeometryTimer, &QTimer::timeout, this, &AppItem::updateWindowIconGeometries, Qt::QueuedConnection);
    connect(m_retryObtainIconTimer, &QTimer::timeout, this, &AppItem::refershIcon, Qt::QueuedConnection);

    updateWindowInfos(m_itemEntryInter->windowInfos());

    refershIcon();
}

AppItem::~AppItem()
{
    stopSwingEffect();

    // 移除该图标在合成器侧记录的最小化几何，避免动画落点残留
    if (Wayland::LayerShellHelper::isWayland()) {
        UkuiWindowManagement::instance()->unsetMinimizedGeometry(animationAppId());
    }

    m_appNameTips->deleteLater();
}

const QString AppItem::appId() const
{
    return m_id;
}

QString AppItem::animationAppId() const
{
    const QString df = m_itemEntryInter->desktopFile();
    if (df.isEmpty()) {
        return QString();
    }
    return QFileInfo(df).baseName();
}

const bool AppItem::isValid() const
{
    return m_itemEntryInter->isValid() && !m_itemEntryInter->id().isEmpty();
}

// Update _NET_WM_ICON_GEOMETRY property for windows that every item
// that manages, so that WM can do proper animations for specific
// window behaviors like minimization.
void AppItem::updateWindowIconGeometries()
{
    const QRect r(mapToGlobal(QPoint(0, 0)),
                  mapToGlobal(QPoint(width(), height())));
    // wayland 下走合成器协议
    if (Wayland::LayerShellHelper::isWayland()) {
        if (auto *surf = panelSurface()) {
            const QString aid = animationAppId();
            const QRect rel(mapTo(window(), QPoint(0, 0)), size());
            if (!aid.isEmpty()) {
                UkuiWindowManagement::instance()->setMinimizedGeometry(
                    aid, surf, rel.x(), rel.y(), rel.width(), rel.height());
            }
        }
    } else {
        auto *xcb_misc = XcbMisc::instance();
        for (auto it(m_windowInfos.cbegin()); it != m_windowInfos.cend(); ++it)
            xcb_misc->set_window_icon_geometry(it.key(), r);
    }
}

wl_surface *AppItem::panelSurface() const
{
    QWidget *top = window();
    if (!top) {
        return nullptr;
    }
    QWindow *wh = top->windowHandle();
    if (!wh) {
        return nullptr;
    }
    auto *native = QGuiApplication::platformNativeInterface();
    if (!native) {
        return nullptr;
    }
    return static_cast<wl_surface *>(native->nativeResourceForWindow("surface", wh));
}

void AppItem::setIconBaseSize(const int size, const qreal ratio)
{
    IconBaseSize = size;
    // 记录设置 IconBaseSize 时使用的缩放比，供 adjustItemSize() 除以同一个
    // ratio 使用。双屏不同缩放下 DockSettings::dockRatio() 可能在不同调用
    // 时机返回不同屏幕的 DPR，导致 IconBaseSize 与 adjustItemSize 的 ratio
    // 不一致，从而把图标尺寸算错（主屏程序图标被拉长）。两者同源即可消除该问题。
    if (ratio > 0)
        IconBaseRatio = ratio;
}

int AppItem::iconBaseSize()
{
    return IconBaseSize;
}

qreal AppItem::iconBaseRatio()
{
    return IconBaseRatio;
}

int AppItem::itemBaseWidth()
{
    // V23 taskbar items are square
    if (DockDisplayMode == Dock::V23)
        return itemBaseHeight();
    else if (DockDisplayMode == Dock::Fashion || DockDisplayMode == Dock::Classic)
        return itemBaseHeight() * 1.1;
    else
        return itemBaseHeight() * 1.4;
}

void AppItem::undock()
{
    m_itemEntryInter->RequestUndock();
}

QWidget *AppItem::appDragWidget()
{
    if (m_drag) {
        return m_drag->appDragWidget();
    }

    return nullptr;
}

void AppItem::setDockInfo(Dock::Position dockPosition, const QRect &dockGeometry)
{
    if (m_drag) {
        m_drag->appDragWidget()->setDockInfo(dockPosition, dockGeometry);
    }
}

void AppItem::moveEvent(QMoveEvent *e)
{
    DockItem::moveEvent(e);

    if (m_drag) {
        m_drag->appDragWidget()->setOriginPos(mapToGlobal(appIconPosition()));
    }

    m_updateIconGeometryTimer->start();
}

int AppItem::itemBaseHeight() {
    if (DockDisplayMode == Efficient || DockDisplayMode == Classic || DockDisplayMode == V23) {
        return IconBaseSize * 1.2;
    } else {
        return IconBaseSize * 1.5;
    }
}

void AppItem::paintEvent(QPaintEvent *e)
{
    DockItem::paintEvent(e);

    const bool v23Shrinking = m_dragging && m_v23IconScaleAnimation
        && m_v23IconScaleAnimation->state() == QAbstractAnimation::Running;
    if ((m_dragging && !v23Shrinking) || (m_swingEffectView != nullptr && DockDisplayMode != Fashion))
        return;

    QPainter painter(this);
    if (!painter.isActive())
        return;
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (DockDisplayMode == V23 && m_v23IconScale < 1.0) {
        if (m_appIcon.isNull()) {
            return;
        }

        const QRectF iconRect(appIconPosition(), m_appIcon.size() / m_appIcon.devicePixelRatioF());
        painter.setOpacity(m_v23IconScale);
        painter.translate(iconRect.center());
        painter.scale(m_v23IconScale, m_v23IconScale);
        painter.translate(-iconRect.center());
        painter.drawPixmap(iconRect.topLeft(), m_appIcon);
        return;
    }

    const QRectF itemRect = rect();

    // draw background
    QRectF backgroundRect = itemRect;

    if (DockDisplayMode == V23) {
        paintV23Indicator(painter);
    }
    else if (DockDisplayMode == Efficient) {
        backgroundRect = itemRect.marginsRemoved(QMargins(1, 1, 1, 1));

        if (m_active) {
            painter.fillRect(backgroundRect, QColor(44, 167, 248, 255 * 0.3));

            const int activeLineWidth = itemRect.height() > 50 ? 4 : 2;
            QRectF activeRect = backgroundRect;
            switch (DockPosition)
            {
            case Top:       activeRect.setBottom(activeRect.top() + activeLineWidth);   break;
            case Bottom:    activeRect.setTop(activeRect.bottom() - activeLineWidth);   break;
            case Left:      activeRect.setRight(activeRect.left() + activeLineWidth);   break;
            case Right:     activeRect.setLeft(activeRect.right() - activeLineWidth);   break;
            }

            painter.fillRect(activeRect, QColor(44, 167, 248, 255));
        } else if (!m_windowInfos.isEmpty()) {
            if (hasAttention())
                painter.fillRect(backgroundRect, QColor(241, 138, 46, 255 * .8));
            else
                painter.fillRect(backgroundRect, QColor(255, 255, 255, 255 * 0.2));
        }
    }
    else
    {
        if (m_active || !m_windowInfos.isEmpty())
        {
            QPoint p;
            QPixmap pixmap;
            QPixmap activePixmap;
            switch (DockPosition)
            {
            case Top:
                pixmap = m_horizontalIndicator;
                activePixmap = m_activeHorizontalIndicator;
                p.setX((itemRect.width() - pixmap.width()) / 2);
                p.setY(1);
                break;
            case Bottom:
                pixmap = m_horizontalIndicator;
                activePixmap = m_activeHorizontalIndicator;
                p.setX((itemRect.width() - pixmap.width()) / 2);
                p.setY(itemRect.height() - pixmap.height() - 1);
                break;
            case Left:
                pixmap = m_verticalIndicator;
                activePixmap = m_activeVerticalIndicator;
                p.setX(1);
                p.setY((itemRect.height() - pixmap.height()) / 2);
                break;
            case Right:
                pixmap = m_verticalIndicator;
                activePixmap = m_activeVerticalIndicator;
                p.setX(itemRect.width() - pixmap.width() - 1);
                p.setY((itemRect.height() - pixmap.height()) / 2);
                break;
            }

            if (m_active)
                painter.drawPixmap(p, activePixmap);
            else
                painter.drawPixmap(p, pixmap);
        }
    }

    if (m_swingEffectView != nullptr)
        return;

    // icon
    if (m_appIcon.isNull())
        return;

    painter.drawPixmap(appIconPosition(), m_appIcon);
}

void AppItem::paintV23Indicator(QPainter &painter)
{
    const qreal dpr = m_appIcon.devicePixelRatioF();
    const QRectF plate = v23IconPlateRect(QRectF(appIconPosition(), m_appIcon.size() / dpr));
    const qreal plateRadius = plate.height() / 5;

    const bool running = !m_windowInfos.isEmpty();
    if (running && hasAttention()) {
        QPainterPath path;
        path.addRoundedRect(plate, plateRadius, plateRadius);
        painter.fillPath(path, QColor(241, 138, 46, 255 * .8));
    } else if (m_hover || m_pressed) {
        paintV23Plate(painter, plate, plateRadius, m_pressed);
    }

    if (!running)
        return;

    const bool light = Dock::isV23Light();
    QColor color;
    if (m_active)
        color = QColor(0x1f, 0x6e, 0xe7);
    else
        color = light ? QColor(0, 0, 0) : QColor(255, 255, 255);

    const int length = 12;
    const int thickness = 3;
    const int edgeGap = 2;
    const QPointF center = plate.center();
    QRectF pill;
    switch (DockPosition) {
    case Top:
        pill = QRectF(qRound(center.x() - length / 2.0), edgeGap, length, thickness);
        break;
    case Bottom:
        pill = QRectF(qRound(center.x() - length / 2.0), height() - edgeGap - thickness, length, thickness);
        break;
    case Left:
        pill = QRectF(edgeGap, qRound(center.y() - length / 2.0), thickness, length);
        break;
    case Right:
        pill = QRectF(width() - edgeGap - thickness, qRound(center.y() - length / 2.0), thickness, length);
        break;
    }

    const QRectF halo = pill.adjusted(-1, -1, 1, 1);
    const qreal haloRadius = qMin(halo.width(), halo.height()) / 2.0;
    QPainterPath haloPath;
    haloPath.addRoundedRect(halo, haloRadius, haloRadius);
    painter.fillPath(haloPath, light ? QColor(255, 255, 255, 46) : QColor(0, 0, 0, 46));

    const qreal radius = qMin(pill.width(), pill.height()) / 2.0;
    QPainterPath pillPath;
    pillPath.addRoundedRect(pill, radius, radius);
    painter.fillPath(pillPath, color);
}

void AppItem::mouseReleaseEvent(QMouseEvent *e)
{
    if (e->button() == Qt::MiddleButton) {
        m_itemEntryInter->NewInstance(e->timestamp());

        // play launch effect
        if (m_windowInfos.isEmpty())
            playSwingEffect();

    } else if (e->button() == Qt::LeftButton) {
        if (checkAndResetTapHoldGestureState() && e->source() == Qt::MouseEventSynthesizedByQt) {
            qDebug() << "tap and hold gesture detected, ignore the synthesized mouse release event";
            return;
        }

        qDebug() << "app item clicked, name:" << m_itemEntryInter->name()
            << "id:" << m_itemEntryInter->id() << "my-id:" << m_id << "icon:" << m_itemEntryInter->icon();

        // 不合并图标时，点击只作用于该图标对应的窗口：
        // 窗口已是焦点窗口则最小化（与合并图标时 daemon Activate 的行为一致），
        // 否则激活该窗口
        if (m_windowId != 0) {
            if (m_active)
                emit requestMinimizeWindow(m_windowId);
            else
                emit requestActivateWindow(m_windowId);
        } else {
            m_itemEntryInter->Activate(e->timestamp());
        }

        // play launch effect
        if (m_windowInfos.isEmpty())
            playSwingEffect();
    }
}

void AppItem::mousePressEvent(QMouseEvent *e)
{
    m_updateIconGeometryTimer->stop();
    hidePopup();

    if (e->button() == Qt::LeftButton)
        MousePressPos = e->pos();

    // context menu will handle in DockItem
    DockItem::mousePressEvent(e);
}

void AppItem::mouseMoveEvent(QMouseEvent *e)
{
    e->accept();

    // handle preview
//    if (e->buttons() == Qt::NoButton)
//        return showPreview();

    // handle drag
    if (e->buttons() != Qt::LeftButton)
        return;

    const QPoint pos = e->pos();
    if (!rect().contains(pos))
        return;

    const QPoint distance = pos - MousePressPos;
    if (distance.manhattanLength() > APP_DRAG_THRESHOLD && m_windowId == 0)
        return startDrag();
}

void AppItem::wheelEvent(QWheelEvent *e)
{
    QWidget::wheelEvent(e);

    if (qAbs(e->angleDelta().y()) > 20) {
        m_itemEntryInter->PresentWindows();
    }
}

void AppItem::resizeEvent(QResizeEvent *e)
{
    DockItem::resizeEvent(e);

    refershIcon();
}

void AppItem::dragEnterEvent(QDragEnterEvent *e)
{
    // ignore drag from panel
    if (e->source()) {
        return e->ignore();
    }

    // ignore request dock event
    QString draggingMimeKey = e->mimeData()->formats().contains("RequestDock") ? "RequestDock" : "text/plain";
    if (QMimeDatabase().mimeTypeForFile(e->mimeData()->data(draggingMimeKey)).name() == "application/x-desktop") {
        return e->ignore();
    }

    e->accept();
}

void AppItem::dragMoveEvent(QDragMoveEvent *e)
{
    DockItem::dragMoveEvent(e);

    if (m_windowInfos.isEmpty())
        return;

    if (!PopupWindow->isVisible() || !m_appPreviewTips)
        showPreview();
}

void AppItem::dropEvent(QDropEvent *e)
{
    QStringList uriList;
    for (auto uri : e->mimeData()->urls()) {
        uriList << uri.toEncoded();
    }

    qDebug() << "accept drop event with URIs: " << uriList;
    m_itemEntryInter->HandleDragDrop(QDateTime::currentMSecsSinceEpoch(),
        uriList);
}

void AppItem::leaveEvent(QEvent *e)
{
    DockItem::leaveEvent(e);

    if (m_appPreviewTips) {
        if (m_appPreviewTips->isVisible()) {
            // Creating an overlay layer surface can make Treeland send a
            // synthetic leave to the dock surface even while the pointer is
            // still over this icon. Do not start the preview's hide timer for
            // that transition.
            if (Wayland::isWaylandSession()
                    && QRect(topleftPoint(), size()).contains(QCursor::pos())) {
                return;
            }
            m_appPreviewTips->prepareHide();
        }
    }
}

void AppItem::showEvent(QShowEvent *e)
{
    DockItem::showEvent(e);

    refershIcon();
}

void AppItem::showHoverTips()
{
    if (!m_windowInfos.isEmpty())
        return showPreview();

    DockItem::showHoverTips();
}

void AppItem::invokedMenuItem(const QString &itemId, const bool checked)
{
    Q_UNUSED(checked);

    m_itemEntryInter->HandleMenuItem(QDateTime::currentMSecsSinceEpoch(),
        itemId);
}

const QString AppItem::contextMenu() const
{
    return m_itemEntryInter->menu();
}

QWidget *AppItem::popupTips()
{
    if (m_dragging)
        return nullptr;

    // 不合并图标时提示对应窗口的标题
    if (m_windowId != 0)
    {
        const QString title = m_windowInfos.value(m_windowId).title;
        m_appNameTips->setText(title.isEmpty() ? m_itemEntryInter->name() : title);
        return m_appNameTips;
    }

    if (!m_windowInfos.isEmpty())
    {
        const quint32 currentWindow = m_itemEntryInter->currentWindow();
        Q_ASSERT(m_windowInfos.contains(currentWindow));
        m_appNameTips->setText(m_windowInfos[currentWindow].title);
    } else {
        m_appNameTips->setText(m_itemEntryInter->name());
    }

    return m_appNameTips;
}

void AppItem::animateV23IconScale(const qreal to)
{
    if (DockDisplayMode != V23) {
        m_v23IconScale = 1.0;
        return;
    }

    if (!m_v23IconScaleAnimation) {
        m_v23IconScaleAnimation = new QVariantAnimation(this);
        m_v23IconScaleAnimation->setDuration(200);
        m_v23IconScaleAnimation->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_v23IconScaleAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            m_v23IconScale = value.toReal();
            update();
        });
    }

    m_v23IconScaleAnimation->stop();
    m_v23IconScaleAnimation->setStartValue(m_v23IconScale);
    m_v23IconScaleAnimation->setEndValue(to);
    m_v23IconScaleAnimation->start();
}

QPixmap AppItem::v23DragPixmap() const
{
    const qreal dpr = m_appIcon.devicePixelRatioF();
    const QRectF iconRect(QPointF(0, 0), m_appIcon.size() / dpr);
    const QRectF plate = v23IconPlateRect(iconRect);
    const QRectF bounds = plate.adjusted(-1, -1, 1, 1);

    QPixmap pix((bounds.size() * dpr).toSize());
    pix.setDevicePixelRatio(dpr);
    pix.fill(Qt::transparent);

    QPainter painter(&pix);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.translate(-bounds.topLeft());
    paintV23Plate(painter, plate, plate.height() / 5, true);
    painter.drawPixmap(iconRect.topLeft(), m_appIcon);

    return pix;
}

void AppItem::startDrag()
{
    m_dragging = true;
    animateV23IconScale(0.0);
    update();

    const QPixmap dragPix = DockDisplayMode == V23 ? v23DragPixmap() : m_appIcon;

    m_drag = new AppDrag(this);
    m_drag->setMimeData(new QMimeData);

    // handle drag finished here
    connect(m_drag->appDragWidget(), &AppDragWidget::destroyed, this, [=] {
        m_dragging = false;
        m_drag.clear();
        setVisible(true);
        animateV23IconScale(1.0);
        update();
    });

    if (m_wmHelper->hasComposite()) {
        m_drag->setPixmap(dragPix);
        m_drag->appDragWidget()->setOriginPos(mapToGlobal(appIconPosition()));
        emit dragStarted();
        m_drag->exec(Qt::MoveAction);
    } else {
        m_drag->QDrag::setPixmap(dragPix);
        m_drag->setHotSpot(dragPix.rect().center() / dragPix.devicePixelRatioF());
        emit dragStarted();
        m_drag->QDrag::exec(Qt::MoveAction);
    }

    // MainPanel will put this item to Item-Container when received this signal(MainPanel::itemDropped)
    //emit itemDropped(m_drag->target());

    if (!m_wmHelper->hasComposite()) {
        if (!m_drag->target()) {
            m_itemEntryInter->RequestUndock();
        }
    }
}

bool AppItem::hasAttention() const
{
    for (const auto &info : m_windowInfos)
        if (info.attention)
            return true;
    return false;
}

QPoint AppItem::appIconPosition() const
{
    const QRectF itemRect = rect();
    const QRectF iconRect = m_appIcon.rect();
    // 居中偏移必须用 pixmap 自身的 DPR（修复 HDPI 下图标偏左上）
    const qreal iconX = itemRect.center().x() - iconRect.center().x() / m_appIcon.devicePixelRatioF();
    const qreal iconY = itemRect.center().y() - iconRect.center().y() / m_appIcon.devicePixelRatioF();

    return QPoint(iconX, iconY);
}

void AppItem::clearWindowState()
{
    // daemon 已消失，不能再同步调用它的 D-Bus 接口（会阻塞 UI）；
    // 只清理本地窗口状态，让运行指示与高亮立即消失。
    m_active = false;
    m_windowInfos.clear();
    if (m_windowSplit) {
        for (auto it = m_knownWindows.begin(); it != m_knownWindows.end(); ) {
            const quint32 closedId = *it;
            it = m_knownWindows.erase(it);
            emit windowClosed(closedId);
        }
    }
    update();
}

void AppItem::updateWindowInfos(const WindowInfoMap &info)
{
    if (m_windowSplit)
    {
        // 记录已知窗口，向控制器报告新增/关闭的窗口
        for (auto it(info.cbegin()); it != info.cend(); ++it)
        {
            if (!m_knownWindows.contains(it.key()))
            {
                m_knownWindows.insert(it.key());
                emit windowAppeared(it.key());
            }
        }
        for (auto it(m_knownWindows.begin()); it != m_knownWindows.end(); )
        {
            if (!info.contains(*it))
            {
                const quint32 closedId = *it;
                it = m_knownWindows.erase(it);
                emit windowClosed(closedId);
            }
            else
            {
                ++it;
            }
        }

        // 拆分图标只关心自己窗口的信息（指示点、注意力效果等）
        if (m_windowId != 0)
        {
            m_windowInfos.clear();
            if (info.contains(m_windowId))
                m_windowInfos.insert(m_windowId, info.value(m_windowId));
        }
        else
        {
            m_windowInfos = info;
        }
    }
    else
    {
        m_windowInfos = info;
    }

    if (m_appPreviewTips) m_appPreviewTips->setWindowInfos(m_windowInfos, m_itemEntryInter->GetAllowedCloseWindows().value());
    m_updateIconGeometryTimer->start();

    // process attention effect
    if (hasAttention())
    {
        if (DockDisplayMode == DisplayMode::Fashion || DockDisplayMode == DisplayMode::Classic)
            playSwingEffect();
    } else {
        stopSwingEffect();
    }

    update();
}

QSize AppItem::sizeHint() const {
    const int size_gen = iconBaseSize();
    return QSize(size_gen, size_gen);
}

void AppItem::refershIcon()
{
    if (!isVisible())
        return;

    const QString icon = m_itemEntryInter->icon();
    const int iconSize = qMin(width(), height());

    if (DockDisplayMode == V23)
        m_appIcon = ThemeAppIcon::getIcon(icon, iconSize * V23IconScale, devicePixelRatioF());
    else if (DockDisplayMode == Efficient)
        m_appIcon = ThemeAppIcon::getIcon(icon, iconSize * 0.7, devicePixelRatioF());
    else
        m_appIcon = ThemeAppIcon::getIcon(icon, iconSize * 0.8, devicePixelRatioF());

    if (m_appIcon.isNull()) {
        if (m_retryTimes < 5) {
            m_retryTimes++;
            ThemeAppIcon::refreshThemeCache();
            qDebug() << m_itemEntryInter->name() << "obtain app icon(" << icon << ")failed, retry times:" << m_retryTimes;
            m_retryObtainIconTimer->start();
        }
        return;
    } else if (m_retryTimes > 0) {
        // reset times
        m_retryTimes = 0;
    }

    update();

    m_updateIconGeometryTimer->start();
}

void AppItem::activeChanged()
{
    m_active = m_itemEntryInter->isActive();
    // 不合并图标时，只有当前窗口对应的图标高亮
    if (m_windowId != 0)
        m_active = m_active && m_itemEntryInter->currentWindow() == m_windowId;
}

void AppItem::showPreview()
{
    if (m_windowInfos.isEmpty())
        return;

    m_appPreviewTips = PreviewWindow(m_windowInfos, m_itemEntryInter->GetAllowedCloseWindows().value(),
                                     DockPosition, appId());
    if (DockDisplayMode == V23) {
        m_appPreviewTips->setAppIcon(ThemeAppIcon::getIcon(m_itemEntryInter->icon(), 24, devicePixelRatioF()));
    }

    connect(m_appPreviewTips, &PreviewContainer::requestActivateWindow, this, &AppItem::requestActivateWindow, Qt::QueuedConnection);
    connect(m_appPreviewTips, &PreviewContainer::requestPreviewWindow, this, &AppItem::requestPreviewWindow, Qt::QueuedConnection);
    connect(m_appPreviewTips, &PreviewContainer::requestCancelPreviewWindow, this, &AppItem::requestCancelPreview);
    connect(m_appPreviewTips, &PreviewContainer::requestHidePopup, this, &AppItem::hidePopup);
    connect(m_appPreviewTips, &PreviewContainer::requestCheckWindows, m_itemEntryInter, &DockEntryInter::Check);

    connect(m_appPreviewTips, &PreviewContainer::requestActivateWindow, [=]() { m_appPreviewTips = nullptr; });
    connect(m_appPreviewTips, &PreviewContainer::requestCancelPreviewWindow, [=]() { m_appPreviewTips = nullptr; });
    connect(m_appPreviewTips, &PreviewContainer::requestHidePopup, [=]() { m_appPreviewTips = nullptr; });

    showPopupWindow(m_appPreviewTips, true);
}

void AppItem::playSwingEffect()
{
    // NOTE(sbw): return if animation view already playing
    if (m_swingEffectView != nullptr)
        return;

    stopSwingEffect();

    QPair<QGraphicsView *, QGraphicsItemAnimation *> pair =  SwingEffect(
            this, m_appIcon, rect(), devicePixelRatioF());

    m_swingEffectView = pair.first;
    m_itemAnimation = pair.second;

    QTimeLine *tl = m_itemAnimation->timeLine();
    connect(tl, &QTimeLine::stateChanged, [=](QTimeLine::State newState) {
        if (newState == QTimeLine::NotRunning) {
            m_swingEffectView->hide();
            layout()->removeWidget(m_swingEffectView);
            m_swingEffectView = nullptr;
            m_itemAnimation = nullptr;
            checkAttentionEffect();
        }
    });

    layout()->addWidget(m_swingEffectView);
    tl->start();
}

void AppItem::stopSwingEffect()
{
    if (m_swingEffectView == nullptr || m_itemAnimation == nullptr)
        return;

    // stop swing effect
    m_swingEffectView->setVisible(false);

    if (m_itemAnimation->timeLine() && m_itemAnimation->timeLine()->state() != QTimeLine::NotRunning)
        m_itemAnimation->timeLine()->stop();
}

void AppItem::checkAttentionEffect()
{
    QTimer::singleShot(1000, this, [=] {
        if ((DockDisplayMode == DisplayMode::Fashion || DockDisplayMode == DisplayMode::Classic) && hasAttention())
            playSwingEffect();
    });
}
