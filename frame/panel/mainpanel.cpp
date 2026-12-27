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

#include "mainpanel.h"
#include "item/appitem.h"
#include "wayland/layershellhelper.h"

#include <QBoxLayout>
#include <QDragEnterEvent>
#include <QApplication>
#include <QScreen>
#include <QGraphicsView>
#include <QPainter>
#include <QPropertyAnimation>
#include <QVariantAnimation>

#include <window/mainwindow.h>

#include <item/traypluginitem.h>

namespace {
class V23TrayItemFade : public QWidget {
public:
    V23TrayItemFade(QWidget *parent, const QPixmap &pixmap, const QRect &geometry, const QPoint &hiddenPos,
                const bool in, QWidget *stackUnder, const std::function<void()> &finished = nullptr)
            : QWidget(parent)
            , m_pixmap(pixmap)
            , m_in(in)
            , m_shownPos(geometry.topLeft())
            , m_hiddenPos(hiddenPos)
            , m_animation(new QVariantAnimation(this)) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setGeometry(geometry);
        move(in ? hiddenPos : geometry.topLeft());

        m_animation->setDuration(200);
        m_animation->setStartValue(0.0);
        m_animation->setEndValue(1.0);
        m_animation->setEasingCurve(in ? QEasingCurve::InQuad : QEasingCurve::OutQuad);
        connect(m_animation, &QVariantAnimation::valueChanged, this, [this] {
            const qreal shown = this->shown();
            move(m_hiddenPos + (m_shownPos - m_hiddenPos) * shown);
            update();
        });

        connect(m_animation, &QVariantAnimation::finished, this, [this, finished] {
            if (finished) {
                finished();
            }
            deleteLater();
        });

        if (stackUnder) {
            this->stackUnder(stackUnder);
        } else {
            raise();
        }

        show();
        m_animation->start();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const qreal shown = this->shown();
        const qreal scale = 0.2 + 0.8 * shown;

        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setOpacity(shown);
        painter.translate(rect().center());
        painter.scale(scale, scale);
        painter.translate(-rect().center());
        painter.drawPixmap(0, 0, m_pixmap);
    }

private:
    qreal shown() const {
        const qreal progress = m_animation->currentValue().toReal();
        return m_in ? progress : 1.0 - progress;
    }

private:
    QPixmap m_pixmap;
    bool m_in;
    QPoint m_shownPos;
    QPoint m_hiddenPos;
    QVariantAnimation *m_animation;
};

}

static QPointer<DockItem> DraggingItem = nullptr;
static PlaceholderItem *RequestDockItem = nullptr;

const char *RequestDockKey = "RequestDock";
const char *RequestDockKeyFallback = "text/plain";

const char *DesktopMimeType = "application/x-desktop";

// V23 efficient-mode panel tint, painted over the compositor blur
static QColor v23PanelColor()
{
    const bool light = DockSettings::Instance().v23LightTheme();
    QColor color = light ? QColor(255, 255, 255) : QColor(20, 20, 20);
    // the user opacity is respected, but never so low that the bar turns into
    // a bare blur strip
    color.setAlpha(qMax<int>(DockSettings::Instance().Opacity(), light ? 128 : 102));
    return color;
}

MainPanel::MainPanel(DockItemController *controller, QWidget *parent)
    : DBlurEffectWidget(parent),
      m_position(Dock::Top),
      m_displayMode(Dock::Fashion),
      m_itemLayout(new QBoxLayout(QBoxLayout::LeftToRight)),
      m_itemAdjustTimer(new QTimer(this)),
      m_checkMouseLeaveTimer(new QTimer(this)),
      m_appDragWidget(nullptr),
      m_sizeChangeAni(new QVariantAnimation(this)),
      m_showDesktopItem(new ShowDesktopItem(this)),
      m_itemController(controller),
      m_v20CapsuleTimer(new QTimer(this))
{
    m_v20CapsuleTimer->setSingleShot(true);
    m_v20CapsuleTimer->setInterval(0);
    connect(m_v20CapsuleTimer, &QTimer::timeout, this, &MainPanel::updateV20Capsules);
    connect(&DockSettings::Instance(), &DockSettings::v20CapsuleChanged,
            m_itemAdjustTimer, static_cast<void (QTimer::*)()>(&QTimer::start));
    connect(&DockSettings::Instance(), &DockSettings::v20CapsuleChanged, this, [this] {
        m_v20CapsuleTimer->start();
    });

    m_itemLayout->setSpacing(0);
    m_itemLayout->setContentsMargins(0, 0, 0, 0);

    setBlurRectXRadius(0);
    setBlurRectYRadius(0);

    if (Wayland::LayerShellHelper::isWayland()) {
        // LayerShellStyler owns the org_kde_kwin_blur object for the dock.
        // Newer DTK also submits KDE blur for BehindWindowBlend; enabling both
        // creates two blur objects for the same wl_surface.  The compositor can
        // then render an over-blurred frame until a pointer-triggered repaint.
        // InWindowBlend keeps DBlurEffectWidget out of the native blur path;
        // paintEvent() below still draws the translucent panel mask.
        setBlendMode(InWindowBlend);
        const int blurRadius =
            DockSettings::Instance().displayMode() == Dock::Fashion ? 5 : 0;
        setBlurRectXRadius(blurRadius);
        setBlurRectYRadius(blurRadius);
    } else {
        setBlendMode(BehindWindowBlend);
    }

    setAcceptDrops(true);
    setAccessibleName("dock-mainpanel");
    setObjectName("MainPanel");
    setMouseTracking(true);

    QFile qssFile(":/qss/frame.qss");

    qssFile.open(QFile::ReadOnly);
    if(qssFile.isOpen()) {
        setStyleSheet(qssFile.readAll());
        qssFile.close();
    }

    connect(m_itemAdjustTimer, &QTimer::timeout, this, &MainPanel::adjustItemSize, Qt::QueuedConnection);
    connect(m_itemAdjustTimer, &QTimer::timeout, this, &MainPanel::updateV23Alignment, Qt::QueuedConnection);
    connect(m_itemController, &DockItemController::itemInserted, this, &MainPanel::itemInserted, Qt::DirectConnection);
    connect(m_itemController, &DockItemController::itemRemoved, this, &MainPanel::itemRemoved, Qt::DirectConnection);
    connect(m_itemController, &DockItemController::itemMoved, this, &MainPanel::itemMoved);
    connect(m_itemController, &DockItemController::itemManaged, this, &MainPanel::manageItem);
    connect(m_itemController, &DockItemController::itemUpdated, m_itemAdjustTimer, static_cast<void (QTimer::*)()>(&QTimer::start));
    connect(m_itemController, &DockItemController::v23TrayChanged, this, &MainPanel::updateV23TrayVisibility);
    connect(m_checkMouseLeaveTimer, &QTimer::timeout, this, &MainPanel::checkMouseReallyLeave, Qt::QueuedConnection);
    connect(&DockSettings::Instance(), &DockSettings::opacityChanged, this, [this] {
        setEffectEnabled(m_hasComposite);
        update();
    });
    connect(&DockSettings::Instance(), &DockSettings::v23AlignmentChanged,
            m_itemAdjustTimer, static_cast<void (QTimer::*)()>(&QTimer::start));
    connect(&DockSettings::Instance(), &DockSettings::v23ThemeChanged, this, [this] {
        setEffectEnabled(m_hasComposite);
        update();
    });

    m_sizeChangeAni->setEasingCurve(QEasingCurve::InOutCubic);
    connect(m_sizeChangeAni, &QPropertyAnimation::finished, m_itemAdjustTimer, static_cast<void (QTimer::*)()>(&QTimer::start));
    // to fix qt animation bug, sometimes widget size not change
    connect(m_sizeChangeAni, &QPropertyAnimation::valueChanged, [=](const QVariant &value) {
        QWidget::setFixedSize(value.toSize());
    });

    m_itemAdjustTimer->setSingleShot(true);
    m_itemAdjustTimer->setInterval(100);

    m_checkMouseLeaveTimer->setSingleShot(true);
    m_checkMouseLeaveTimer->setInterval(300);

    const auto &itemList = m_itemController->itemList();

    bool isApp = false;
    for (auto item : itemList)
    {
        manageItem(item);
        qDebug() << item->itemType() << isApp;
        m_itemLayout->addWidget(item);
    }

    updateShowDesktopItemSize();
    m_itemLayout->addSpacing(1);
    m_itemLayout->addWidget(m_showDesktopItem);


    setLayout(m_itemLayout);
}

MainPanel::~MainPanel() { }

///
/// \brief MainPanel::updateDockPosition change panel layout with spec position.
/// \param dockPosition
///
void MainPanel::updateDockPosition(const Position dockPosition)
{
    m_position = dockPosition;

    switch (m_position)
    {
    case Position::Top:
    case Position::Bottom:
        m_itemLayout->setDirection(QBoxLayout::LeftToRight);
        m_itemLayout->setDirection(QBoxLayout::LeftToRight);
        break;
    case Position::Left:
    case Position::Right:
        m_itemLayout->setDirection(QBoxLayout::TopToBottom);
        m_itemLayout->setDirection(QBoxLayout::TopToBottom);
        break;
    }

    updateShowDesktopItemSize();
}

void MainPanel::updateShowDesktopItemSize()
{
    const int thickness = 10;

    if (m_position == Top || m_position == Bottom)
        m_showDesktopItem->setFixedSize(thickness, height());
    else
        m_showDesktopItem->setFixedSize(width(), thickness);
}

///
/// \brief MainPanel::updateDockDisplayMode change panel style with spec mode.
/// \param displayMode
///
void MainPanel::updateDockDisplayMode(const DisplayMode displayMode)
{
    m_displayMode = displayMode;

    if (!Wayland::LayerShellHelper::isWayland()) {
        if (displayMode == Dock::V23) {
            setBlendMode(InWindowBlend);
        } else {
            setMaskPath(QPainterPath());
            setBlendMode(BehindWindowBlend);
        }
    }

    const auto &itemList = m_itemController->itemList();

    m_showDesktopItem->setVisible(displayMode == Dock::Efficient || displayMode == Dock::Classic
        || displayMode == Dock::V23);
    updateShowDesktopItemSize();

    for (auto item : itemList)
    {
        // we need to hide container item at fashion mode.
        switch (item->itemType())
        {
        case DockItem::Container:
            item->setVisible(displayMode == Dock::Efficient || displayMode == Dock::Classic
                || displayMode == Dock::V23);
            break;
        default:;
        }
    }

    // reload qss
    setStyleSheet(styleSheet());

    if (Wayland::LayerShellHelper::isWayland()) {
        const int blurRadius = displayMode == Dock::Fashion ? 5 : 0;
        setBlurRectXRadius(blurRadius);
        setBlurRectYRadius(blurRadius);
    }

    setEffectEnabled(m_hasComposite);

    update();
}

///
/// \brief MainPanel::displayMode interface for Q_PROPERTY, never use this func.
/// \return
///
int MainPanel::displayMode() const
{
    return int(m_displayMode);
}

///
/// \brief MainPanel::position interface for Q_PROPERTY, never use this func.
/// \return
///
int MainPanel::position() const
{
    return int(m_position);
}

void MainPanel::setEffectEnabled(const bool enabled)
{
    if (enabled) {
        setMaskColor(DarkColor);
        if (Wayland::LayerShellHelper::isWayland()) {
            // Set blur mask color
            setMaskColor(QColor(0, 0, 0, DockSettings::Instance().Opacity()));
        }
    } else {
        setMaskColor(QColor(55, 63, 71));
    }

    setMaskAlpha(DockSettings::Instance().Opacity());

    if (m_displayMode == Dock::V23) {
        const QColor color = v23PanelColor();
        if (enabled) {
            setMaskColor(color);
            setMaskAlpha(color.alpha());
        } else {
            // no compositor: an opaque bar in the theme color
            setMaskColor(DockSettings::Instance().v23LightTheme() ? QColor(240, 240, 240) : QColor(40, 40, 40));
            setMaskAlpha(255);
        }
    }

    m_itemAdjustTimer->start();
}

void MainPanel::paintEvent(QPaintEvent *e)
{
    if (Wayland::LayerShellHelper::isWayland()) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        if (m_displayMode == Dock::V23 && Dock::isV20Mode()) {
            const bool light = DockSettings::Instance().v23LightTheme();
            for (const QRect &capsule : m_v20Capsules) {
                const QRectF r = QRectF(capsule).adjusted(.5, .5, -.5, -.5);
                const qreal radius = DockSettings::Instance().v20CapsuleRadius(capsule) - .5;
                QPainterPath path;
                path.addRoundedRect(r, radius, radius);
                p.fillPath(path, v23PanelColor());
                p.setPen(QPen(light ? QColor(0, 0, 0, 255 * .1) : QColor(255, 255, 255, 255 * .1), 1));
                p.drawPath(path);
            }
            return;
        }

        if (m_displayMode == Dock::V23) {
            p.fillRect(rect(), v23PanelColor());
            return;
        }

        const int r = m_displayMode == Dock::Fashion ? 5 : 0;
        if (r > 0) {
            QPainterPath path;
            path.moveTo(rect().bottomLeft());
            path.lineTo(rect().topLeft().x(), rect().topLeft().y() + r);
            path.quadTo(rect().topLeft(), rect().topLeft() + QPoint(r, 0));
            path.lineTo(rect().topRight() - QPoint(r, 0));
            path.quadTo(rect().topRight(), rect().topRight() + QPoint(0, r));
            path.lineTo(rect().bottomRight());
            path.closeSubpath();
            p.setClipPath(path);
        }

        p.fillRect(rect(), QColor(0, 0, 0, DockSettings::Instance().Opacity()));
        return;
    }

    if (m_displayMode == Dock::V23) {
        // DBlurEffectWidget 5 clips maskPath without enabling antialiasing.
        // On X11 that turns the V20 capsule curve into whole-pixel steps even
        // when the top-level window itself has a translucent ARGB surface.
        // Keep DTK's native blur area, but paint its mask color through an
        // antialiased path here.
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect(), Qt::transparent);

        if (Dock::isV20Mode()) {
            p.setCompositionMode(QPainter::CompositionMode_SourceOver);
            constexpr int shadowSize = 10;
            const int peakAlpha = DockSettings::Instance().v23LightTheme() ? 18 : 40;
            for (int spread = shadowSize; spread > 0; --spread) {
                const qreal inner = qreal(spread - 1) / shadowSize;
                const qreal outer = qreal(spread) / shadowSize;
                const int alpha = qMax(1, qRound(peakAlpha
                    * ((1.0 - inner) * (1.0 - inner)
                       - (1.0 - outer) * (1.0 - outer))));

                QPainterPath shadowPath;
                for (const QRect &capsule : m_v20Capsules) {
                    const qreal radius = DockSettings::Instance().v20CapsuleRadius(capsule);
                    QRectF r = capsule;
                    r.adjust(-spread, -spread, spread, spread);
                    shadowPath.addRoundedRect(r, radius + spread, radius + spread);
                }
                p.fillPath(shadowPath, QColor(0, 0, 0, alpha));
            }

            QPainterPath path;
            for (const QRect &capsule : m_v20Capsules) {
                const qreal radius = DockSettings::Instance().v20CapsuleRadius(capsule);
                path.addRoundedRect(capsule, radius, radius);
            }
            p.setCompositionMode(QPainter::CompositionMode_Source);
            p.fillPath(path, maskColor());
        } else {
            p.fillRect(rect(), maskColor());
        }
        return;
    }

    DBlurEffectWidget::paintEvent(e);
}

void MainPanel::showEvent(QShowEvent *e)
{
    DBlurEffectWidget::showEvent(e);
}

bool MainPanel::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::Hide:
        if (watched->parent() == this && Dock::isV20Mode()) {
            m_v20CapsuleTimer->start();
        }
        break;
    default:
        break;
    }

    if (event->type() != QEvent::DragMove && event->type() != QEvent::Drop) {
        return DBlurEffectWidget::eventFilter(watched, event);
    }

    auto *dragView = qobject_cast<QGraphicsView *>(m_appDragWidget.data());
    if (!dragView || watched != dragView->viewport()) {
        return DBlurEffectWidget::eventFilter(watched, event);
    }

    auto *dropEvent = static_cast<QDropEvent *>(event);
    const QPoint globalPos = dragView->viewport()->mapToGlobal(
        dropEvent->position().toPoint());
    if (rect().contains(mapFromGlobal(globalPos))) {
        if (event->type() == QEvent::DragMove) {
            handleDragMove(static_cast<QDragMoveEvent *>(event), true);
        } else {
            dragView->hide();
            return true;
        }
    }

    return DBlurEffectWidget::eventFilter(watched, event);
}

void MainPanel::setFixedSize(const QSize &size)
{
    m_destSize = size;
    // in order to make the panel resizing animation work better, resize the icon first here
    adjustItemSize();

    const QPropertyAnimation::State state = m_sizeChangeAni->state();

    if (state == QPropertyAnimation::Stopped && this->size() == size)
        return;

    if (state == QPropertyAnimation::Running)
        return m_sizeChangeAni->setEndValue(size);

    m_sizeChangeAni->setStartValue(this->size());
    m_sizeChangeAni->setEndValue(size);
    m_sizeChangeAni->start();
}

void MainPanel::setComposite(const bool hasComposite)
{
    m_hasComposite = hasComposite;
    setEffectEnabled(hasComposite);

    m_sizeChangeAni->setDuration(hasComposite ? 300 : 0);
}

void MainPanel::moveEvent(QMoveEvent* e)
{
    DBlurEffectWidget::moveEvent(e);

    QTimer::singleShot(500, this, &MainPanel::geometryChanged);
}

void MainPanel::resizeEvent(QResizeEvent *e)
{
    DBlurEffectWidget::resizeEvent(e);

    updateShowDesktopItemSize();
    m_v20CapsuleTimer->start();

    QTimer::singleShot(500, this, &MainPanel::geometryChanged);
}

void MainPanel::dragEnterEvent(QDragEnterEvent *e)
{
    // 不知道为什么有可能会收不到dragLeaveEvent，因此使用timer来检测鼠标是否已经离开dock
    m_checkMouseLeaveTimer->start();

    // call dragEnterEvent of MainWindow to show dock when dock is hidden
    static_cast<MainWindow *>(window())->dragEnterEvent(e);

    DockItem *item = itemAt(e->pos());
    if (item && item->itemType() == DockItem::Container)
        return;

    DockItem *dragSourceItem = qobject_cast<DockItem *>(e->source());
    if (dragSourceItem)
    {
        e->accept();
        if (DraggingItem)
            DraggingItem->show();
        return;
    } else {
        DraggingItem = nullptr;
    }

    m_draggingMimeKey = e->mimeData()->formats().contains(RequestDockKey) ? RequestDockKey : RequestDockKeyFallback;

    // dragging item is NOT a desktop file
    if (QMimeDatabase().mimeTypeForFile(e->mimeData()->data(m_draggingMimeKey)).name() != DesktopMimeType) {
        m_draggingMimeKey.clear();
        return;
    }

    // dragging item has been docked
    if (m_itemController->appIsOnDock(e->mimeData()->data(m_draggingMimeKey))) {
        m_draggingMimeKey.clear();
        return;
    }

    e->accept();
}

void MainPanel::dragMoveEvent(QDragMoveEvent *e)
{
    handleDragMove(e, false);
}

void MainPanel::dragLeaveEvent(QDragLeaveEvent *e)
{
    Q_UNUSED(e)

    if (RequestDockItem)
    {
        const QRect r(static_cast<QWidget *>(parent())->pos(), size());
        const QPoint p(QCursor::pos());

        // remove margins to fix a touch screen bug:
        // the mouse point position will stay on this rect's margins after
        // drag move to the edge of screen
        if (r.marginsRemoved(QMargins(1,1,1,1)).contains(p))
            return;

        m_itemController->placeholderItemRemoved(RequestDockItem);
        RequestDockItem->deleteLater();
        RequestDockItem = nullptr;
    }

//    if (DraggingItem) {
//        DockItem::ItemType type = DraggingItem->itemType();
//        if (type != DockItem::Plugins && type != DockItem::TrayPlugin) {
//            DraggingItem->hide();
//        }
//    }
}

void MainPanel::dropEvent(QDropEvent *e)
{
    DraggingItem = nullptr;

    if (RequestDockItem)
    {
        m_itemController->placeholderItemDocked(e->mimeData()->data(m_draggingMimeKey), RequestDockItem);
        m_itemController->placeholderItemRemoved(RequestDockItem);
        RequestDockItem->deleteLater();
        RequestDockItem = nullptr;
    }
}

///
/// \brief MainPanel::manageItem manage a dock item, all dock item should be managed after construct.
/// \param item
///
void MainPanel::manageItem(DockItem *item)
{
    connect(item, &DockItem::dragStarted, this, &MainPanel::itemDragStarted, Qt::UniqueConnection);
    connect(item, &DockItem::itemDropped, this, &MainPanel::itemDropped, Qt::UniqueConnection);
    connect(item, &DockItem::requestRefreshWindowVisible, this, &MainPanel::requestRefershWindowVisible, Qt::UniqueConnection);
    connect(item, &DockItem::requestWindowAutoHide, this, &MainPanel::requestWindowAutoHide, Qt::UniqueConnection);

    if (qobject_cast<V23SearchItem *>(item)) {
        m_v23SearchItem = item;
    }

    item->installEventFilter(this);
}

///
/// \brief MainPanel::itemAt get a dock item which placed at spec point,
/// \param point
/// \return if no item at spec point, return nullptr
///
DockItem *MainPanel::itemAt(const QPoint &point)
{
    const auto &itemList = m_itemController->itemList();

    for (auto item : itemList)
    {
        if (!item->isVisible())
            continue;

        QRect rect;
        rect.setTopLeft(item->pos());
        rect.setSize(item->size());

        if (rect.contains(point))
            return item;
    }

    return nullptr;
}

QSize MainPanel::resizeDockPlugins(QSize oldSize, Dock::Position dockPlace, QSize suggestSize)
{
    // 计算缩放比
    double widthProportion = suggestSize.width() * 1.0 / oldSize.width();
    double heightProportion = suggestSize.height() * 1.0 / oldSize.height();
    if (m_position == Dock::Top || m_position == Dock::Bottom) {
        // 需要保证 height 统一
        return QSize(oldSize.width() * heightProportion,
                     oldSize.height() * heightProportion);
    }
    else {
        // 需要保证 width 统一
        return QSize(oldSize.width() * widthProportion,
                     oldSize.height() * widthProportion);
    }
}

///
/// \brief MainPanel::adjustItemSize adjust all dock item size to fit panel size,
/// for optimize cpu usage, DO NOT call this func immediately, you should use m_itemAdjustTimer
/// to delay do this operate.
///
void MainPanel::adjustItemSize()
{
    // ensure all item is update, whatever layout is changed
    QTimer::singleShot(1, this, static_cast<void (MainPanel::*)()>(&MainPanel::update));

    // 使用与设置 IconBaseSize 时同源的 ratio，避免双屏不同缩放下
    // DockSettings::dockRatio() 在不同调用时机返回不同屏幕 DPR，导致
    // IconBaseSize / ratio 不一致、主屏程序图标被算长的问题。
    const auto ratio = AppItem::iconBaseRatio();

    const QMargins v20Inset = v20Margins();
    if (m_itemLayout->contentsMargins() != v20Inset) {
        m_itemLayout->setContentsMargins(v20Inset);
    }

    QSize itemSize;
    switch (m_position)
    {
    case Top:
    case Bottom:
        itemSize.setHeight(m_destSize.height() - PANEL_BORDER - v20Inset.top() - v20Inset.bottom());
        itemSize.setWidth(std::round(qreal(AppItem::itemBaseWidth()) / ratio));
        break;

    case Left:
    case Right:
        itemSize.setHeight(std::round(qreal(AppItem::itemBaseHeight()) / ratio));
        itemSize.setWidth(m_destSize.width() - PANEL_BORDER - v20Inset.left() - v20Inset.right());
        break;

    default:
        Q_ASSERT(false);
    }

    if (itemSize.height() < 0 || itemSize.width() < 0)
        return;

    int totalAppItemCount = 0;
    int totalWidth = 0;
    int totalHeight = 0;
    const auto &itemList = m_itemController->itemList();

    // FTray: FashionTray
    const QSize &FSTrayTotalSize = DockSettings::Instance().fashionTraySize(); // the total size of FSTray
    TrayPluginItem *FSTrayItem = nullptr; // the FSTray item object
    QSize FSTraySuggestIconSize = itemSize; // the suggested size of FStray icons

    for (auto item : itemList)
    {
        const auto itemType = item->itemType();
        if (m_itemController->itemIsInContainer(item))
            continue;
        if (m_displayMode == Fashion &&
            itemType == DockItem::Container)
            continue;
        if (m_displayMode == Dock::V23 && m_itemController->v23ItemHidden(item)) {
            QMetaObject::invokeMethod(item, "setVisible", Qt::QueuedConnection, Q_ARG(bool, false));
            continue;
        }

        if (!m_v23ShowingItems.contains(item))
            QMetaObject::invokeMethod(item, "setVisible", Qt::QueuedConnection, Q_ARG(bool, true));

        switch (item->itemType())
        {
        case DockItem::Placeholder:
        case DockItem::App:
        case DockItem::Launcher:
            item->setFixedSize(itemSize);
            ++totalAppItemCount;
            totalWidth += itemSize.width();
            totalHeight += itemSize.height();
            break;
        case DockItem::Plugins:
        case DockItem::TrayPlugin:
            if (m_displayMode == Fashion) {
                auto pluginItem = static_cast<PluginsItem *>(item.data());
                // 特殊处理时尚模式下的托盘插件
                if (item->itemType() == DockItem::TrayPlugin) {
                    FSTrayItem = static_cast<TrayPluginItem *>(item.data());
                    if (m_position == Dock::Top || m_position == Dock::Bottom) {
//                        item->setFixedWidth(FSTrayTotalSize.width());
//                        item->setFixedHeight(itemSize.height());
                        totalWidth += FSTrayTotalSize.width();
                        totalHeight += itemSize.height();
                    } else {
//                        item->setFixedWidth(itemSize.width());
//                        item->setFixedHeight(FSTrayTotalSize.height());
                        totalWidth += itemSize.width();
                        totalHeight += FSTrayTotalSize.height();
                    }
                } else if (pluginItem->pluginSizePolicy() ==
                           PluginsItemInterface::PluginSizePolicy::Custom) {
                    QSize size = item->sizeHint();
                    const bool horizontal = m_position == Dock::Top || m_position == Dock::Bottom;
                    if (!size.isValid()) {
                        // A plugin may leave an empty wrapper item behind when
                        // its content is unavailable. Never feed an invalid
                        // size into setFixedSize().
                        size = QSize(0, 0);
                    } else if (horizontal) {
                        size.setWidth(size.width() + 5);  // 避免显示不全
                    } else {
                        size.setHeight(size.height() + 5);  // 避免显示不全
                    }
                    // Apply the final size directly: an intermediate resize
                    // can trigger resize-driven plugin updates and repeated
                    // panel layout passes.
                    item->setFixedSize(size);
                    totalWidth += size.width();
                    totalHeight += size.height();
                    ++totalAppItemCount;
                }
                else {
                    item->setFixedSize(itemSize);
                    totalWidth += itemSize.width();
                    totalHeight += itemSize.height();
                    ++totalAppItemCount;
                }
            }
            else
            {
                QSize size = item->sizeHint();
                if (!size.isValid())
                    size = QSize(0, 0);
                const bool horizontal = m_position == Dock::Top || m_position == Dock::Bottom;
                const QSize finalSize(horizontal ? size.width() : itemSize.width(),
                                      horizontal ? itemSize.height() : size.height());
                // Set the final cross-axis size in the same call. The previous
                // code called setFixedSize(sizeHint()) and then forced the
                // height/width. For a top/bottom dock that briefly resized
                // DatetimeWidget below its 40px "small panel" threshold; its
                // resizeEvent() then flipped the line count and emitted
                // requestUpdateGeometry(), re-arming the 100ms item-adjust
                // timer for the same transient resize again and again.
                item->setFixedSize(finalSize);
                totalWidth += size.width();
                totalHeight += size.height();
            }
            break;
        case DockItem::Container:
        case DockItem::TrayAction:
            {
                QSize size = item->sizeHint();
                if (qobject_cast<V23SearchItem *>(item)) {
                    if (m_position == Dock::Top || m_position == Dock::Bottom)
                        size.setWidth(std::round(itemSize.width() * 0.8));
                    else
                        size.setHeight(std::round(itemSize.height() * 0.8));
                }
                item->setFixedSize(size);
                if (m_position == Dock::Top || m_position == Dock::Bottom)
                    item->setFixedHeight(itemSize.height());
                else
                    item->setFixedWidth(itemSize.width());
                totalWidth += size.width();
                totalHeight += size.height();
            }
            break;
        case DockItem::Stretch:
            break;
        default:
            Q_UNREACHABLE();
        }
    }

    const int w = m_destSize.width() - PANEL_BORDER * 2 - PANEL_PADDING * 2 - PANEL_MARGIN * 2
        - v20Inset.left() - v20Inset.right();
    const int h = m_destSize.height() - PANEL_BORDER * 2 - PANEL_PADDING * 2 - PANEL_MARGIN * 2
        - v20Inset.top() - v20Inset.bottom();

    // test if panel can display all items completely
    bool containsCompletely = false;
    switch (m_position)
    {
    case Dock::Top:
    case Dock::Bottom:
        containsCompletely = totalWidth <= w;   break;

    case Dock::Left:
    case Dock::Right:
        containsCompletely = totalHeight <= h;  break;

    default:
        Q_ASSERT(false);
    }

    // abort adjust.
    if (containsCompletely) {
        if (FSTrayItem) {
            FSTrayItem->setSuggestIconSize(FSTraySuggestIconSize);
        }
        return;
    }

    // now, we need to decrease item size to fit panel size
    int overflow;
    int base;
    if (m_position == Dock::Top || m_position == Dock::Bottom)
    {
        overflow = totalWidth;
        base = w;
    }
    else
    {
        overflow = totalHeight;
        base = h;
    }

    // FIXME:
    // 时尚模式下使用整形否则会出现图标大小计算不正确的问题
    // 高校模式下使用浮点数否则会出现图标背景色连到一起的问题
    const double decrease = (m_displayMode == Dock::Fashion || m_displayMode == Dock::Classic) ?
                int(overflow - base) / totalAppItemCount :
                double(overflow - base) / totalAppItemCount;

    int extraDecrease = overflow - base - decrease * totalAppItemCount;

    for (auto item : itemList) {
        const DockItem::ItemType itemType = item->itemType();
        if (itemType == DockItem::Stretch || itemType == DockItem::Container
                || itemType == DockItem::TrayAction) {
            continue;
        }

        if (itemType == DockItem::Plugins)
        {
            if (m_displayMode != Dock::Fashion && m_displayMode != Dock::Classic)
                continue;
            if (m_itemController->itemIsInContainer(item))
                continue;
        }
        if (itemType == DockItem::TrayPlugin) {
            if (m_displayMode == Dock::Fashion || m_displayMode == Dock::Classic) {
                switch (m_position) {
                case Dock::Top:
                case Dock::Bottom:
                    FSTraySuggestIconSize.setWidth(itemSize.width() - decrease);
                    break;

                case Dock::Left:
                case Dock::Right:
                    FSTraySuggestIconSize.setHeight(itemSize.height() - decrease);
                    break;
                }
            }
            continue;
        }

        switch (m_position) {
        case Dock::Top:
        case Dock::Bottom:
            item->setFixedWidth(qMax(1, item->width() - int(decrease) - bool(extraDecrease)));
            break;

        case Dock::Left:
        case Dock::Right:
            item->setFixedHeight(qMax(1, item->height() - int(decrease) - bool(extraDecrease)));
            break;
        }

        if (extraDecrease)
            --extraDecrease;
    }

    // 如果dock的大小已经是最大的则不再调整时尚模式托盘图标的大小,以避免递归调整dock与托盘的大小
    if (!DockSettings::Instance().isMaxSize() && FSTrayItem) {
        FSTrayItem->setSuggestIconSize(FSTraySuggestIconSize);
    }

    // ensure all extra space assigned
    Q_ASSERT(extraDecrease == 0);
}

void MainPanel::updateV23Alignment() {
    m_v20CapsuleTimer->start();

    const bool horizontal = m_position == Dock::Top || m_position == Dock::Bottom;
    const int searchIndex = m_v23SearchItem ? m_itemLayout->indexOf(m_v23SearchItem) : -1;

    if (m_displayMode != Dock::V23 || searchIndex < 0
            || m_itemController->v23ItemHidden(m_v23SearchItem)) {
        if (m_v23CenterSpacer) {
            m_itemLayout->removeItem(m_v23CenterSpacer);
            delete m_v23CenterSpacer;
            m_v23CenterSpacer = nullptr;
        }
        return;
    }

    if (!m_v23CenterSpacer) {
        m_v23CenterSpacer = new QSpacerItem(0, 0, QSizePolicy::Fixed, QSizePolicy::Fixed);
        m_itemLayout->insertSpacerItem(searchIndex + 1, m_v23CenterSpacer);
    } else if (m_itemLayout->indexOf(m_v23CenterSpacer) != searchIndex + 1) {
        m_itemLayout->removeItem(m_v23CenterSpacer);
        m_itemLayout->insertSpacerItem(m_itemLayout->indexOf(m_v23SearchItem) + 1, m_v23CenterSpacer);
    }

    m_showDesktopItem->setVisible(!Dock::isV20Mode());
    const QMargins inset = m_itemLayout->contentsMargins();
    const int insetStart = horizontal ? inset.left() : inset.top();
    const int insetEnd = horizontal ? inset.right() : inset.bottom();
    const bool multi = Dock::v20Capsule() == V20CapsuleMulti;
    const int capsuleGap = V20_CAPSULE_MARGIN + v20CapsulePadding() * 2;

    int margin = 0;
    if (DockSettings::Instance().v23Centered()) {
        auto length = [horizontal](QWidget *w) {
            return horizontal ? w->minimumWidth() : w->minimumHeight();
        };

        int lengths[3] = { 0, 0, (m_showDesktopItem->isHidden() ? 0 : length(m_showDesktopItem)) + 1 };
        int part = 0;
        for (const QPointer<DockItem> &item : m_itemController->itemList()) {
            if (!item || m_itemController->itemIsInContainer(item)
                    || m_itemController->v23ItemHidden(item)) {
                continue;
            }
            if (item->itemType() == DockItem::Stretch) {
                part = 2;
                continue;
            }
            lengths[part] += length(item);
            if (item == m_v23SearchItem) {
                part = 1;
            }
        }

        const int total = horizontal ? m_destSize.width() : m_destSize.height();
        const int gap = multi ? capsuleGap : 20;
        margin = qMax(multi ? capsuleGap : 0,
                      qMin((total - lengths[1]) / 2 - insetStart - lengths[0],
                           total - insetStart - insetEnd - lengths[0] - lengths[1] - lengths[2] - gap));
    }

    const QSize size = horizontal ? QSize(margin, 0) : QSize(0, margin);
    if (m_v23CenterSpacer->sizeHint() == size) {
        return;
    }

    animateItemMoves([this, size] {
        m_v23CenterSpacer->changeSize(size.width(), size.height(), QSizePolicy::Fixed, QSizePolicy::Fixed);
        m_itemLayout->invalidate();
    });
}

int MainPanel::layoutIndex(const int index) const {
    const int spacer = m_v23CenterSpacer ? m_itemLayout->indexOf(m_v23CenterSpacer) : -1;
    return spacer >= 0 && index >= spacer ? index + 1 : index;
}

QMargins MainPanel::v20Margins() const {
    if (!Dock::isV20Mode()) {
        return QMargins();
    }

    const int edge = DockSettings::Instance().v20Margin();
    const int end = V20_CAPSULE_MARGIN + v20CapsulePadding();
    switch (m_position) {
    case Dock::Top:     return QMargins(end, edge, end, 0);
    case Dock::Left:    return QMargins(edge, end, 0, end);
    case Dock::Right:   return QMargins(0, end, edge, end);
    default:            return QMargins(end, 0, end, edge);
    }
}

int MainPanel::v20CapsulePadding() const {
    const bool horizontal = m_position == Dock::Top || m_position == Dock::Bottom;
    const int thickness = (horizontal ? m_destSize.height() : m_destSize.width())
        - DockSettings::Instance().v20Margin();
    return qMax(4, qRound(thickness / 6.0));
}

void MainPanel::updateV20Capsules() {
    QList<QRect> capsules;

    if (m_displayMode == Dock::V23 && Dock::isV20Mode()) {
        const bool horizontal = m_position == Dock::Top || m_position == Dock::Bottom;
        const int pad = v20CapsulePadding();
        const QMargins ends = horizontal ? QMargins(pad, 0, pad, 0) : QMargins(0, pad, 0, pad);
        const QRect inner = rect().marginsRemoved(m_itemLayout->contentsMargins()).marginsAdded(ends);

        if (Dock::v20Capsule() == V20CapsuleSingle) {
            capsules << inner;
        } else {
            QRect group;
            auto closeGroup = [&] {
                if (group.isEmpty()) {
                    return;
                }
                QRect capsule = group.marginsAdded(ends);
                if (horizontal) {
                    capsule.setTop(inner.top());
                    capsule.setBottom(inner.bottom());
                } else {
                    capsule.setLeft(inner.left());
                    capsule.setRight(inner.right());
                }
                capsules << capsule;
                group = QRect();
            };

            for (int i = 0; i < m_itemLayout->count(); ++i) {
                QLayoutItem *layoutItem = m_itemLayout->itemAt(i);
                if (layoutItem == m_v23CenterSpacer) {
                    const QSize gap = m_v23CenterSpacer->sizeHint();
                    if ((horizontal ? gap.width() : gap.height()) > 0) {
                        closeGroup();
                    }
                    continue;
                }

                QWidget *w = layoutItem->widget();
                if (!w || w->isHidden()) {
                    continue;
                }

                DockItem *item = qobject_cast<DockItem *>(w);
                if (item && item->itemType() == DockItem::Stretch) {
                    closeGroup();
                    continue;
                }

                group |= w->geometry();
            }
            closeGroup();
        }
    }

    if (capsules == m_v20Capsules) {
        return;
    }

    m_v20Capsules = capsules;

    if (!Wayland::LayerShellHelper::isWayland()) {
        QPainterPath path;
        for (const QRect &capsule : capsules) {
            const qreal radius = DockSettings::Instance().v20CapsuleRadius(capsule);
            path.addRoundedRect(capsule, radius, radius);
        }
        setMaskPath(path);
    }

    update();
    emit v20CapsulesChanged();
}

///
/// \brief MainPanel::itemInserted insert dock item into index position.
/// the new inserted item will be hideen first, and then shown after size
/// adjust finished.
/// \param index
/// \param item
///
void MainPanel::itemInserted(const int index, DockItem *item)
{
    // hide new item, display it after size adjust finished
    item->setVisible(false);
    item->setParent(this);

    manageItem(item);
    m_itemLayout->insertWidget(layoutIndex(index), item);

    m_itemAdjustTimer->start();
}

///
/// \brief MainPanel::itemRemoved take out spec item from panel, this function
/// will NOT delete item, and NOT disconnect any signals between item and panel.
/// \param item
///
void MainPanel::itemRemoved(DockItem *item)
{
    m_itemLayout->removeWidget(item);

    m_itemAdjustTimer->start();
}

///
/// \brief MainPanel::itemMoved move item to spec index.
/// the index is start from 0 and counted before remove spec item.
/// \param item
/// \param index
///
void MainPanel::itemMoved(DockItem *item, const int index)
{
    animateItemMoves([=] {
        // remove old item
        m_itemLayout->removeWidget(item);
        // insert new position
        m_itemLayout->insertWidget(layoutIndex(index), item);
    });
}

void MainPanel::animateItemMoves(const std::function<void()> &change)
{
    if (m_displayMode != Dock::V23 || !isVisible()) {
        change();
        return;
    }

    static const char *animationName = "_v23_move_animation";

    QHash<QWidget *, QPoint> before;
    for (int i = 0; i < m_itemLayout->count(); ++i) {
        QWidget *w = m_itemLayout->itemAt(i)->widget();
        if (!w || !w->isVisible()) {
            continue;
        }

        if (auto *animation = w->findChild<QPropertyAnimation *>(animationName, Qt::FindDirectChildrenOnly)) {
            animation->stop();
        }
        before.insert(w, w->pos());
    }

    change();
    m_itemLayout->activate();

    for (int i = 0; i < m_itemLayout->count(); ++i) {
        QWidget *w = m_itemLayout->itemAt(i)->widget();
        if (!w || !before.contains(w) || before.value(w) == w->pos()) {
            continue;
        }
        
        if (w == DraggingItem || w == RequestDockItem) {
            continue;
        }

        auto *animation = w->findChild<QPropertyAnimation *>(animationName, Qt::FindDirectChildrenOnly);
        if (!animation) {
            animation = new QPropertyAnimation(w, "pos", w);
            animation->setObjectName(animationName);
            animation->setDuration(200);
            animation->setEasingCurve(QEasingCurve::OutCubic);
        }

        animation->setStartValue(before.value(w));
        animation->setEndValue(w->pos());
        w->move(before.value(w));
        animation->start();
    }
}

void MainPanel::updateV23TrayVisibility(const bool animate) {
    if (m_displayMode != Dock::V23) {
        return;
    }

    QList<DockItem *> hiding;
    QList<DockItem *> showing;
    for (const QPointer<DockItem> &item : m_itemController->itemList()) {
        if (!item || item == DraggingItem || m_itemController->itemIsInContainer(item)) {
            continue;
        }

        if (m_v23ShowingItems.contains(item)) {
            continue;
        }

        const bool hidden = m_itemController->v23ItemHidden(item);
        if (hidden && !item->isHidden()) {
            hiding << item;
        } else if (!hidden && item->isHidden()) {
            showing << item;
        }
    }

    if (hiding.isEmpty() && showing.isEmpty()) {
        return;
    }

    if (!animate || !isVisible()) {
        for (DockItem *item : hiding) {
            item->setVisible(false);
        }

        for (DockItem *item : showing) {
            item->setVisible(true);
        }

        m_itemAdjustTimer->start();
        return;
    }

    DockItem *collapseItem = nullptr;
    for (const QPointer<DockItem> &item : m_itemController->itemList()) {
        if (qobject_cast<V23CollapseItem *>(item)) {
            collapseItem = item;
        }
    }

    auto hiddenPos = [this, collapseItem](DockItem *item) {
        if (!collapseItem || collapseItem->isHidden()) {
            return item->pos();
        }

        if (m_position == Dock::Top || m_position == Dock::Bottom) {
            return QPoint(collapseItem->x(), item->y());
        }

        return QPoint(item->x(), collapseItem->y());
    };

    for (DockItem *item : hiding) {
        new V23TrayItemFade(this, item->grab(), item->geometry(), hiddenPos(item), false, collapseItem);
    }

    animateItemMoves([&] {
        for (DockItem *item : hiding) {
            item->setVisible(false);
        }

        for (DockItem *item : showing) {
            QSizePolicy policy = item->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            item->setSizePolicy(policy);
            m_v23ShowingItems.insert(item);
        }
    });

    for (DockItem *item : showing) {
        QPointer<DockItem> guard(item);
        new V23TrayItemFade(this, item->grab(), item->geometry(), hiddenPos(item), true, collapseItem,
                [this, item, guard] {
            m_v23ShowingItems.remove(item);
            if (!guard) {
                return;
            }

            QSizePolicy policy = guard->sizePolicy();
            policy.setRetainSizeWhenHidden(false);
            guard->setSizePolicy(policy);
            if (!m_itemController->v23ItemHidden(guard)) {
                guard->setVisible(true);
            }
        });
    }
}

///
/// \brief MainPanel::itemDragStarted handle managed item dragging
///
void MainPanel::itemDragStarted()
{
    DraggingItem = qobject_cast<DockItem *>(sender());
    if (!DraggingItem) {
        return;
    }

    DockItem::ItemType draggingTyep = DraggingItem->itemType();
    if (draggingTyep == DockItem::App)
    {
        AppItem *appItem = qobject_cast<AppItem *>(DraggingItem);
        if (!appItem) {
            return;
        }
        m_appDragWidget = appItem->appDragWidget();
        appItem->setDockInfo(m_position, QRect(mapToGlobal(pos()), size()));
        if (auto *dragView = qobject_cast<QGraphicsView *>(m_appDragWidget.data())) {
            dragView->viewport()->installEventFilter(this);
        }
    }

    if (draggingTyep == DockItem::Plugins || draggingTyep == DockItem::TrayPlugin)
    {
        PluginsItem *pluginItem = qobject_cast<PluginsItem *>(DraggingItem);
        if (pluginItem && pluginItem->allowContainer())
        {
            pluginItem->hidePopup();
            m_itemController->setDropping(true);
        }
    }

    QRect rect;
    rect.setTopLeft(mapToGlobal(pos()));
    rect.setSize(size());

    DraggingItem->setVisible(rect.contains(QCursor::pos()));
}

///
/// \brief MainPanel::itemDropped handle managed item dropped.
/// \param destnation
///
void MainPanel::itemDropped(QObject *destnation, const QPoint &dropPoint) {
    DockItem *src = qobject_cast<DockItem *>(sender());

    m_itemController->setDropping(false);

    if (m_displayMode == Dock::V23) {
        updateV23TrayVisibility(true);
        m_itemAdjustTimer->start();
        return;
    }

    if (m_displayMode == Dock::Fashion || m_displayMode == Dock::Classic)
        return;

    if (!src)
        return;

    // 忽略拖拽到了容器item上, 也就是拖拽时出现的箭头
    if (qobject_cast<ContainerItem *>(destnation))
        return;

    const bool itemIsInContainer = m_itemController->itemIsInContainer(src);
    const bool dropInDock = rect().contains(mapFromGlobal(dropPoint));

    // drag from container
    if (itemIsInContainer
            && (src->itemType() == DockItem::Plugins || src->itemType() == DockItem::TrayPlugin)
            && dropInDock)
        m_itemController->itemDragOutFromContainer(src);

    // drop to container
    if (!itemIsInContainer && src->parent() == this && !dropInDock)
        m_itemController->itemDroppedIntoContainer(src);

    m_itemAdjustTimer->start();
}

void MainPanel::handleDragMove(QDragMoveEvent *e, bool isFilter)
{
    e->accept();

    QPoint panelPos = e->position().toPoint();
    if (isFilter) {
        auto *dragView = qobject_cast<QGraphicsView *>(m_appDragWidget.data());
        if (!dragView) {
            return;
        }
        panelPos = mapFromGlobal(dragView->viewport()->mapToGlobal(panelPos));
    }

    DockItem *dst = itemAt(panelPos);

    if (!dst)
        return;

    // internal drag swap
    if (e->source())
    {
        if (dst == DraggingItem)
            return;
        if (!DraggingItem)
            return;
        if (m_itemController->itemIsInContainer(DraggingItem))
            return;

        m_itemController->itemMove(DraggingItem, dst);
    } else {
        DraggingItem = nullptr;

        if (!RequestDockItem)
        {
            DockItem *insertPositionItem = itemAt(e->pos());
            if (!insertPositionItem)
                return;
            const auto type = insertPositionItem->itemType();
            if (type != DockItem::App && type != DockItem::Stretch)
                return;
            RequestDockItem = new PlaceholderItem;
            m_itemController->placeholderItemAdded(RequestDockItem, insertPositionItem);
        } else {
            if (dst == RequestDockItem)
                return;

            m_itemController->itemMove(RequestDockItem, dst);
        }
    }
}

void MainPanel::checkMouseReallyLeave()
{
    if (window()->geometry().contains(QCursor::pos())) {
        return m_checkMouseLeaveTimer->start();
    }

    m_checkMouseLeaveTimer->stop();

    dragLeaveEvent(new QDragLeaveEvent);
}
