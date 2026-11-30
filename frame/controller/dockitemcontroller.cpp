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

#include "dockitemcontroller.h"
#include "item/appitem.h"
#include "item/stretchitem.h"
#include "item/launcheritem.h"
#include "item/pluginsitem.h"
#include "item/traypluginitem.h"
#include "util/docksettings.h"
#include "dbus/dockdbusnames.h"
#include "dbus/dockentryinterface.h"

#include <QDebug>
#include <QApplication>
#include <QDir>
#include <QGSettings>
#include <QGuiApplication>
#include <QScreen>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusObjectPath>
#include <QDBusServiceWatcher>
#include <QSet>
#include <QSettings>
#include <QTimer>

QHash<QScreen *, DockItemController *> DockItemController::INSTANCES;

DockItemController *DockItemController::instanceForScreen(QScreen *screen, QObject *parent)
{
    if (!screen) {
        screen = qGuiApp->primaryScreen();
    }

    DockItemController *controller = INSTANCES.value(screen, nullptr);
    if (!controller) {
        controller = new DockItemController(screen, parent);
        INSTANCES.insert(screen, controller);

        // 屏幕被移除后，对应的 controller 一并销毁
        QObject::connect(screen, &QScreen::destroyed, controller, [controller, screen]() {
            INSTANCES.remove(screen);
            controller->deleteLater();
        });
        // A mirrored output can remove its MainWindow while QScreen itself stays
        // alive. Since the controller is a child of that window, also clear the
        // registry when the controller dies or a later extended-mode transition
        // would retrieve a dangling pointer.
        QObject::connect(controller, &QObject::destroyed, qApp,
                         [controller, screen] {
            if (INSTANCES.value(screen) == controller) {
                INSTANCES.remove(screen);
            }
        });
    }

    return controller;
}

DockItemController *DockItemController::instance(QObject *parent)
{
    return instanceForScreen(qGuiApp->primaryScreen(), parent);
}

QList<DockItemController *> DockItemController::instances()
{
    return INSTANCES.values();
}

QScreen *DockItemController::screen() const
{
    return m_screen;
}

const QList<QPointer<DockItem>> DockItemController::itemList() const
{
    return m_itemList;
}

const QList<PluginsItemInterface *> DockItemController::pluginList() const
{
    QList<PluginsItemInterface *> plugins;
    for (PluginsItemInterface *inter : m_pluginsInter->pluginsMap().keys()) {
        if (m_pluginsInter->isPluginActive(inter)) {
            plugins << inter;
        }
    }
    return plugins;
}

QObject *DockItemController::pluginObject(PluginsItemInterface *plugin) const {
    return m_pluginsInter->pluginObject(plugin);
}

bool DockItemController::appIsOnDock(const QString &appDesktop) const
{
    return m_appInter->IsOnDock(appDesktop);
}

bool DockItemController::itemIsInContainer(DockItem * const item) const
{
    return m_containerItem->contains(item);
}

void DockItemController::setDropping(const bool dropping)
{
    m_containerItem->setDropping(dropping);
}

static QString v23TraySettingsPath() {
    return QDir::homePath() + "/.config/GXDE/gxde-dock/v23-tray.conf";
}

bool DockItemController::v23ItemHidden(DockItem * const item) const {
    if (!Dock::isV23Mode() || !item) {
        return false;
    }

    if (item == m_containerItem) {
        return true;
    }

    if (item == m_searchItem) {
        return m_searchHidden;
    }

    const int start = v23TrayStart();
    const int collapse = m_itemList.indexOf(m_collapseItem);
    if (item == m_collapseItem) {
        return collapse <= start;
    }

    if (!m_v23Collapsed || collapse < 0) {
        return false;
    }

    const int index = m_itemList.indexOf(item);
    return index >= start && index < collapse;
}

void DockItemController::setSearchHidden(const bool hidden) {
    if (m_searchHidden == hidden) {
        return;
    }

    m_searchHidden = hidden;
    QSettings settings(v23TraySettingsPath(), QSettings::IniFormat);
    settings.setValue("searchHidden", hidden);
    emit v23TrayChanged(true);
}

bool DockItemController::searchHidden() const {
    return m_searchHidden;
}

void DockItemController::toggleV23Collapsed() {
    m_v23Collapsed = !m_v23Collapsed;
    m_collapseItem->setCollapsed(m_v23Collapsed);
    saveV23TraySettings();
    emit v23TrayChanged(true);
}

bool DockItemController::isV23FixedItem(DockItem * const item) const {
    const PluginsItem *pluginsItem = qobject_cast<PluginsItem *>(item);
    return pluginsItem && pluginsItem->isV23Fixed();
}

qreal DockItemController::v23SortKey(DockItem * const item) const {
    const qreal collapseKey = m_v23CollapseKey > 0 ? m_v23CollapseKey : 1e9;
    if (item == m_collapseItem) {
        return collapseKey;
    }

    const PluginsItem *pluginsItem = qobject_cast<PluginsItem *>(item);
    if (!pluginsItem) {
        return -1;
    }

    const int key = pluginsItem->itemSortKey();
    return key > 0 ? key : collapseKey - 0.5;
}

int DockItemController::v23TrayStart() const {
    return m_itemList.indexOf(m_containerItem) + 1;
}

int DockItemController::v23InsertIndex(DockItem * const item) const {
    const int start = v23TrayStart();

    if (isV23FixedItem(item)) {
        if (static_cast<PluginsItem *>(item)->pluginName() == "datetime")
            return m_itemList.size();
        for (int i = start; i < m_itemList.size(); ++i) {
            if (isV23FixedItem(m_itemList[i]) &&
                    static_cast<PluginsItem *>(
                        m_itemList[i].data())->pluginName() == "datetime") {
                return i;
            }
        }
        return m_itemList.size();
    }

    const qreal key = v23SortKey(item);
    for (int i = start; i < m_itemList.size(); ++i) {
        DockItem *other = m_itemList[i];
        if (other == item) {
            continue;
        }

        if (isV23FixedItem(other) || v23SortKey(other) > key) {
            return i;
        }
    }

    return m_itemList.size();
}

void DockItemController::ensureV23CollapseItem() {
    if (m_itemList.contains(m_collapseItem)) {
        return;
    }

    const int index = v23InsertIndex(m_collapseItem);
    m_itemList.insert(index, m_collapseItem);
    emit itemInserted(index, m_collapseItem);
}

void DockItemController::updateV23SearchItem() {
    const int index = m_itemList.indexOf(m_searchItem);
    if (Dock::isV23Mode() && index < 0) {
        m_itemList.insert(1, m_searchItem);
        emit itemInserted(1, m_searchItem);
    } else if (!Dock::isV23Mode() && index >= 0) {
        emit itemRemoved(m_searchItem);
        m_itemList.removeAt(index);
        m_searchItem->setVisible(false);
    }
}

int DockItemController::appAreaStart() const {
    return m_itemList.contains(m_searchItem) ? 2 : 1;
}

void DockItemController::removeV23CollapseItem() {
    const int index = m_itemList.indexOf(m_collapseItem);
    if (index < 0) {
        return;
    }

    emit itemRemoved(m_collapseItem);
    m_itemList.removeAt(index);
    m_collapseItem->setVisible(false);
}

void DockItemController::sortV23TrayItems() {
    const int start = v23TrayStart();

    QList<DockItem *> ordered;
    QList<DockItem *> fixed;
    for (int i = start; i < m_itemList.size(); ++i) {
        DockItem *item = m_itemList[i];
        if (!item || item == m_collapseItem) {
            continue;
        }

        (isV23FixedItem(item) ? fixed : ordered) << item;
    }
    ordered << m_collapseItem;

    std::stable_sort(ordered.begin(), ordered.end(), [this](DockItem *a, DockItem *b) {
        return v23SortKey(a) < v23SortKey(b);
    });
    std::stable_sort(fixed.begin(), fixed.end(), [](DockItem *a, DockItem *b) {
        return static_cast<PluginsItem *>(a)->pluginName() != "datetime"
            && static_cast<PluginsItem *>(b)->pluginName() == "datetime";
    });
    ordered << fixed;

    for (int i = 0; i < ordered.size(); ++i) {
        DockItem *item = ordered.at(i);
        const int current = m_itemList.indexOf(item);
        if (current == start + i)
            continue;

        if (current < 0) {
            m_itemList.insert(start + i, item);
            emit itemInserted(start + i, item);
        } else {
            m_itemList.move(current, start + i);
            emit itemMoved(item, start + i);
        }
    }
}

void DockItemController::refreshContainerItems() {
    const auto mode = qApp->property(PROP_DISPLAY_MODE).value<Dock::DisplayMode>();
    if (mode == Dock::Fashion || mode == Dock::Classic) {
        return;
    }

    for (const auto &items : m_pluginsInter->pluginsMap()) {
        for (QObject *object : items) {
            PluginsItem *pluginsItem = qobject_cast<PluginsItem *>(object);
            if (pluginsItem && m_containerItem->contains(pluginsItem)
                    && !(pluginsItem->allowContainer() && pluginsItem->isInContainer())) {
                itemDragOutFromContainer(pluginsItem);
            }
        }
    }

    const auto items = m_itemList;
    for (const QPointer<DockItem> &item : items) {
        PluginsItem *pluginsItem = qobject_cast<PluginsItem *>(item.data());
        if (pluginsItem && pluginsItem->allowContainer() && pluginsItem->isInContainer()) {
            itemDroppedIntoContainer(pluginsItem);
        }
    }
}

void DockItemController::saveV23TraySettings() const {
    QSettings settings(v23TraySettingsPath(), QSettings::IniFormat);
    settings.setValue("collapsed", m_v23Collapsed);
    settings.setValue("collapseKey", m_v23CollapseKey);
}

void DockItemController::startLoadPlugins() const
{
    QGSettings gsetting("com.deepin.dde.dock", "/com/deepin/dde/dock/");

    QTimer::singleShot(gsetting.get("delay-plugins-time").toUInt(), m_pluginsInter, &DockPluginsController::startLoader);
}

void DockItemController::refershItemsIcon()
{
    for (auto item : m_itemList)
    {
        item->refershIcon();
        item->update();
    }
}

void DockItemController::updatePluginsItemOrderKey() {
    Q_ASSERT(sender() == m_updatePluginsOrderTimer);

    int index = 0;
    for (auto item : m_itemList) {
        if (item == m_collapseItem) {
            m_v23CollapseKey = ++index;
            saveV23TraySettings();
            continue;
        }

        DockItem::ItemType tyep = item->itemType();
        if (item.isNull() || (tyep != DockItem::Plugins && tyep != DockItem::TrayPlugin))
            continue;
        static_cast<PluginsItem *>(item.data())->setItemSortKey(++index);
    }
}

void DockItemController::itemMove(DockItem * const moveItem, DockItem * const replaceItem)
{
    Q_ASSERT(moveItem != replaceItem);

    const DockItem::ItemType moveType = moveItem->itemType();
    const DockItem::ItemType replaceType = replaceItem->itemType();

    // app move
    if (moveType == DockItem::App || moveType == DockItem::Placeholder)
        if (replaceType != DockItem::App && replaceType != DockItem::Stretch)
            return;

    const bool v23 = Dock::isV23Mode();
    if (v23 && (moveItem == m_collapseItem || isV23FixedItem(moveItem) || isV23FixedItem(replaceItem)))
        return;
    if (moveItem == m_searchItem || replaceItem == m_searchItem)
        return;

    // plugins move
    if (moveType == DockItem::Plugins || moveType == DockItem::TrayPlugin)
        if (replaceType != DockItem::Plugins && replaceType != DockItem::TrayPlugin
                && !(v23 && replaceType == DockItem::TrayAction))
            return;

    const int moveIndex = m_itemList.indexOf(moveItem);
    const int replaceIndex = replaceType == DockItem::Stretch ?
                                // disable insert after placeholder item
                                m_itemList.indexOf(replaceItem) - 1 :
                                m_itemList.indexOf(replaceItem);

    m_itemList.removeAt(moveIndex);
    m_itemList.insert(replaceIndex, moveItem);
    emit itemMoved(moveItem, replaceIndex);

    // update plugins sort key if order changed
    if (moveType == DockItem::Plugins || replaceType == DockItem::Plugins
            || moveType == DockItem::TrayPlugin || replaceType == DockItem::TrayPlugin)
        m_updatePluginsOrderTimer->start();

    // for app move, index 0 is launcher item, need to pass it.
    // 不合并图标时一个条目对应多个图标，图标下标与条目下标不再一一对应，
    // 此时不调整 daemon 侧条目顺序，仅做界面移动
    AppItem *moveApp = qobject_cast<AppItem *>(moveItem);
    AppItem *replaceApp = qobject_cast<AppItem *>(replaceItem);
    const bool moveSplit = moveApp && moveApp->isSplitWindow();
    const bool replaceSplit = replaceApp && replaceApp->isSplitWindow();
    if (moveType == DockItem::App && replaceType == DockItem::App
            && !moveSplit && !replaceSplit)
        m_appInter->MoveEntry(moveIndex - appAreaStart(), replaceIndex - appAreaStart());

    refreshFSTItemSpliterVisible();
}

void DockItemController::onSplitWindowAppeared(const quint32 winId)
{
    AppItem *from = qobject_cast<AppItem *>(sender());
    if (!from || winId == 0)
        return;

    const QString entryPath = from->getEntryPath();

    // A short-lived X11 window may disappear before its queued signal is
    // handled. Do not replace the docked app placeholder with a stale window.
    if (!entryWindowInfos(entryPath).contains(winId))
        return;

    // 同一窗口的图标可能已被其它图标抢先创建
    if (findSplitItem(entryPath, winId))
        return;

    // 插入位置：紧跟在上报图标之后；若上报者是占位图标则占用其位置
    int insertIndex = m_itemList.indexOf(from);
    if (insertIndex < 0)
        return;
    if (from->windowId() != 0)
        ++insertIndex;

    // 条目从“无窗口”转为“有窗口”时移除占位图标
    removeEntryPlaceholder(entryPath);
    if (from->windowId() == 0)
        appItemRemoved(from);

    AppItem *item = createAppItem(QDBusObjectPath(entryPath), winId);
    insertIndex = qBound(appAreaStart(), insertIndex, m_itemList.size());
    m_itemList.insert(insertIndex, item);
    emit itemInserted(insertIndex, item);
}

void DockItemController::onSplitWindowClosed(const quint32 winId)
{
    AppItem *from = qobject_cast<AppItem *>(sender());
    if (!from || winId == 0)
        return;

    const QString entryPath = from->getEntryPath();
    int insertIndex = m_itemList.indexOf(from);
    if (insertIndex < 0)
        return;

    // 自己的窗口被关闭时移除该图标
    if (from->windowId() == winId)
        appItemRemoved(from);

    // 条目已没有任何窗口时补充一个占位图标（驻留但未启动的应用）
    if (findSplitItem(entryPath, 0))
        return;
    for (const QPointer<DockItem> &item : m_itemList) {
        if (item.isNull() || item->itemType() != DockItem::App)
            continue;
        if (static_cast<AppItem *>(item.data())->getEntryPath() == entryPath)
            return;
    }

    AppItem *placeholder = createAppItem(QDBusObjectPath(entryPath));
    insertIndex = qBound(appAreaStart(), insertIndex, m_itemList.size());
    m_itemList.insert(insertIndex, placeholder);
    emit itemInserted(insertIndex, placeholder);
}

void DockItemController::itemDroppedIntoContainer(DockItem * const item)
{
    Q_ASSERT(item->itemType() == DockItem::Plugins || item->itemType() == DockItem::TrayPlugin);

    PluginsItem *pi = static_cast<PluginsItem *>(item);

    if (!pi->allowContainer())
        return;
    if (m_containerItem->contains(item))
        return;

//    qDebug() << "drag into container" << item;

    // remove from main panel
    emit itemRemoved(item);
    m_itemList.removeOne(item);

    // add to container
    pi->setInContainer(true);
    m_containerItem->addItem(item);
}

void DockItemController::itemDragOutFromContainer(DockItem * const item)
{
//    qDebug() << "drag out from container" << item;

    // remove from container
    m_containerItem->removeItem(item);

    // insert to panel
    switch (item->itemType())
    {
    case DockItem::Plugins:
    case DockItem::TrayPlugin:
        static_cast<PluginsItem *>(item)->setInContainer(false);
        pluginItemInserted(static_cast<PluginsItem *>(item));
        break;
    default:                  Q_UNREACHABLE();
    }
}

void DockItemController::placeholderItemAdded(PlaceholderItem *item, DockItem *position)
{
    const int pos = m_itemList.indexOf(position);

    m_itemList.insert(pos, item);

    emit itemInserted(pos, item);
}

void DockItemController::placeholderItemDocked(const QString &appDesktop, DockItem *position)
{
    m_appInter->RequestDock(appDesktop, m_itemList.indexOf(position) - appAreaStart()).waitForFinished();
}

void DockItemController::placeholderItemRemoved(PlaceholderItem *item)
{
    emit itemRemoved(item);

    m_itemList.removeOne(item);
}

// refresh right spliter visible of fashion tray plugin item
void DockItemController::refreshFSTItemSpliterVisible()
{
    if (DockSettings::Instance().displayMode() != Dock::DisplayMode::Fashion &&
        DockSettings::Instance().displayMode() != Dock::DisplayMode::Classic) {
        return;
    }

    for (int i = 0; i < m_itemList.size(); ++i) {
        if (m_itemList.at(i)->itemType() == DockItem::ItemType::TrayPlugin) {
            static_cast<TrayPluginItem *>(m_itemList.at(i).data())
                    ->setRightSplitVisible(i != (m_itemList.size() - 1));
            break;
        }
    }
}

DockItemController::DockItemController(QScreen *screen, QObject *parent)
    : QObject(parent),
      m_screen(screen),
      m_updatePluginsOrderTimer(new QTimer(this)),
      m_appInter(new DBusDock(dockDBusService(), dockDBusManagerPath(),
QDBusConnection::sessionBus(), this)),
      m_pluginsInter(new DockPluginsController(this)),
      m_placeholderItem(new StretchItem),
      m_containerItem(new ContainerItem),
      m_collapseItem(new V23CollapseItem),
      m_searchItem(new V23SearchItem),
      m_v23Collapsed(false),
      m_v23CollapseKey(0)
{
//    m_placeholderItem->hide();

    m_updatePluginsOrderTimer->setSingleShot(true);
    m_updatePluginsOrderTimer->setInterval(1000);

    m_itemList.append(new LauncherItem);
    if (Dock::isV23Mode()) {
        m_itemList.append(m_searchItem);
    } else {
        m_searchItem->setVisible(false);
    }
    m_itemList.append(m_placeholderItem);
    m_itemList.append(m_containerItem);

    {
        QSettings settings(v23TraySettingsPath(), QSettings::IniFormat);
        m_v23Collapsed = settings.value("collapsed", false).toBool();
        m_v23CollapseKey = settings.value("collapseKey", 0).toInt();
        m_searchHidden = settings.value("searchHidden", false).toBool();
    }
    m_collapseItem->setCollapsed(m_v23Collapsed);
    connect(m_collapseItem, &V23CollapseItem::clicked, this, &DockItemController::toggleV23Collapsed);

    if (Dock::isV23Mode()) {
        m_itemList.append(m_collapseItem);
    } else {
        m_collapseItem->setVisible(false);
    }

    connect(m_updatePluginsOrderTimer, &QTimer::timeout, this, &DockItemController::updatePluginsItemOrderKey);

    connect(m_appInter, &DBusDock::EntryAdded, this, &DockItemController::appItemAdded);
    connect(m_appInter, &DBusDock::EntryRemoved, this, static_cast<void (DockItemController::*)(const QString &)>(&DockItemController::appItemRemoved), Qt::QueuedConnection);
    connect(m_appInter, &DBusDock::EntriesChanged, this, &DockItemController::syncAppItems, Qt::QueuedConnection);
    connect(m_appInter, &DBusDock::ServiceRestarted, this, &DockItemController::reloadAppItems);

    // dock daemon 是 D-Bus 按需启动、也可能被 daemon-manager 重启。
    // 它一旦消失，接口对象不会再收到任何窗口更新，图标会一直停留在
    // 旧状态（看起来“已打开”，点击却无法激活）。这里监听服务 owner
    // 变化：消失时清空窗口状态，重新出现时刷新属性并重建条目。
    m_daemonWatcher = new QDBusServiceWatcher(dockDBusService(),
        QDBusConnection::sessionBus(),
        QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(m_daemonWatcher, &QDBusServiceWatcher::serviceUnregistered,
        this, &DockItemController::onDaemonUnregistered);
    connect(m_daemonWatcher, &QDBusServiceWatcher::serviceRegistered,
        this, &DockItemController::onDaemonRegistered);

    m_daemonResyncTimer = new QTimer(this);
    m_daemonResyncTimer->setSingleShot(true);
    m_daemonResyncTimer->setInterval(500);
    connect(m_daemonResyncTimer, &QTimer::timeout, this, [this] {
        if (m_appInter)
            m_appInter->getAllProperties();
        reloadAppItems();
    });
    // daemon 完成初始化后会发该信号；与 owner 变化触发的事件去重
    connect(m_appInter, &DBusDock::ServiceStarted,
        this, &DockItemController::onDaemonRegistered);
    // 不合并图标开关变更后立即重建图标，无需重启任务栏
    connect(m_appInter, &DBusDock::WindowSplitChanged, this, [this](bool split) {
        qInfo() << "(Dock) WindowSplit changed to" << split << ", reloading app items...";
        reloadAppItems();
    });

    // Sync signal on initialization!!
    syncAppItems(m_appInter->entries());

    // 监听系统休眠/唤醒，唤醒后主动重新同步窗口与条目，
    // 修复休眠后点击图标错配、新窗口跑到右侧等问题（重启 dock 才恢复的根因）
    connectToLoginManager();

    connect(m_pluginsInter, &DockPluginsController::pluginItemInserted, this, &DockItemController::pluginItemInserted, Qt::QueuedConnection);
    connect(m_pluginsInter, &DockPluginsController::pluginItemRemoved, this, &DockItemController::pluginItemRemoved, Qt::QueuedConnection);
    connect(m_pluginsInter, &DockPluginsController::pluginItemUpdated, this, &DockItemController::itemUpdated, Qt::QueuedConnection);
    connect(m_pluginsInter, &DockPluginsController::fashionTraySizeChanged, this, &DockItemController::fashionTraySizeChanged, Qt::QueuedConnection);

    QMetaObject::invokeMethod(this, "refershItemsIcon", Qt::QueuedConnection);
}

AppItem* DockItemController::createAppItem(const QDBusObjectPath& path,
        const quint32 windowId) {
    AppItem *item = new AppItem(path, nullptr, windowId, windowSplitEnabled());

    connect(item, &AppItem::requestActivateWindow, m_appInter,
        &DBusDock::ActivateWindow, Qt::QueuedConnection);
    connect(item, &AppItem::requestMinimizeWindow, m_appInter,
        &DBusDock::MinimizeWindow, Qt::QueuedConnection);
    connect(item, &AppItem::requestPreviewWindow, m_appInter,
        &DBusDock::PreviewWindow);
    connect(item, &AppItem::requestCancelPreview, m_appInter,
        &DBusDock::CancelPreviewWindow);

    if (windowSplitEnabled()) {
        // 拆分模式下由控制器统一处理窗口的新增与关闭
        connect(item, &AppItem::windowAppeared, this,
                &DockItemController::onSplitWindowAppeared, Qt::QueuedConnection);
        connect(item, &AppItem::windowClosed, this,
                &DockItemController::onSplitWindowClosed, Qt::QueuedConnection);
    }

    return item;
}

bool DockItemController::windowSplitEnabled() const
{
    // 没有 daemon 时没有任何条目，拆分无意义
    return m_appInter->windowSplit();
}

WindowInfoMap DockItemController::entryWindowInfos(const QString &entryPath) const
{
    DockEntryInter entryInter(dockDBusService(), entryPath,
            QDBusConnection::sessionBus());
    return entryInter.windowInfos();
}

// 计算新条目图标应插入的位置（appAreaStart() 为启动器图标之后）
int DockItemController::appAreaInsertIndex(const int entryIndex) const
{
    if (entryIndex < 0) {
        int index = appAreaStart();
        for (const QPointer<DockItem> &item : m_itemList)
            if (!item.isNull() && item->itemType() == DockItem::App)
                ++index;
        return index;
    }

    // 不合并图标时同一条目可能对应多个图标，
    // 需要按条目在 daemon 中的序号换算成图标位置
    const QList<QDBusObjectPath> entries = m_appInter->entries();
    QSet<QString> entriesBefore;
    for (int i = 0; i < entryIndex && i < entries.size(); ++i)
        entriesBefore.insert(entries.at(i).path());

    int index = appAreaStart();
    for (const QPointer<DockItem> &item : m_itemList) {
        if (item.isNull() || item->itemType() != DockItem::App)
            continue;
        if (entriesBefore.contains(static_cast<AppItem *>(item.data())->getEntryPath()))
            ++index;
    }
    return index;
}

// 为一个条目创建图标（拆分模式下每个窗口一个），返回插入的图标数量
int DockItemController::insertAppItemsForEntry(const QDBusObjectPath &path,
        const int insertIndex)
{
    QList<AppItem *> items;
    if (windowSplitEnabled()) {
        const WindowInfoMap infos = entryWindowInfos(path.path());
        for (auto it(infos.cbegin()); it != infos.cend(); ++it)
            items << createAppItem(path, it.key());
    }
    // 没有窗口（仅驻留）或未开启拆分时，整个条目一个图标
    if (items.isEmpty())
        items << createAppItem(path);

    int index = insertIndex;
    for (AppItem *item : items) {
        m_itemList.insert(index, item);
        emit itemInserted(index, item);
        ++index;
    }
    return items.size();
}

AppItem *DockItemController::findSplitItem(const QString &entryPath,
        const quint32 windowId) const
{
    for (const QPointer<DockItem> &item : m_itemList) {
        if (item.isNull() || item->itemType() != DockItem::App)
            continue;
        AppItem *app = static_cast<AppItem *>(item.data());
        if (app->getEntryPath() == entryPath && app->windowId() == windowId)
            return app;
    }
    return nullptr;
}

void DockItemController::removeEntryPlaceholder(const QString &entryPath)
{
    for (int i = 0; i < m_itemList.size(); ) {
        const QPointer<DockItem> item = m_itemList.at(i);
        if (!item.isNull() && item->itemType() == DockItem::App) {
            AppItem *app = static_cast<AppItem *>(item.data());
            if (app->getEntryPath() == entryPath && app->windowId() == 0) {
                appItemRemoved(app);
                continue;
            }
        }
        ++i;
    }
}

void DockItemController::appItemAdded(const QDBusObjectPath& path,
        const int index) {
    // Ensure the object added is indntical on dock.
    for (const QPointer<DockItem>& item : m_itemList) {
        if (!item.isNull() && item->itemType() == DockItem::App
                && static_cast<AppItem *>(item.data())
                    ->getEntryPath() == path.path()) {
            return;
        }
    }

    // 不合并图标时同一条目的多个图标共享名称，无法按名称替换失效条目，
    // 失效条目交由 EntryRemoved / reloadAppItems 清理
    if (windowSplitEnabled()) {
        insertAppItemsForEntry(path, appAreaInsertIndex(index));
        return;
    }

    AppItem* newItem = createAppItem(path);
    const QString newName = newItem->accessibleName();

    // Replace slate entry w/ same name
    // DDE-Daemon restart will reassign those IDs, and old ones shall be invalid.
    // Only do this if old entry is dead.
    // But if I don't do this, users will see a lot of garbage entries
    // on task bar if they toggle window split right between launcher icon and
    // the first docked app.
    for (int i = 0; i < m_itemList.size(); ++i) {
        auto item = m_itemList[i];

        // Only check app items
        if (item->itemType() != DockItem::App) {
            continue;
        }

        // Now we can ensure it is an AppItem, now casting is good2go.
        auto* app = static_cast<AppItem *>(item.data());

        // How do we ensure that this is a dead entry?
        //   1. If the app name is same (while NOT empty)
        //   2. If the app is invalid, indicating dameon restarted & entry removed
        if (app->accessibleName() == newName && !newName.isEmpty() && !app->isValid()) {
            // A hit! Remove the trash item.
            emit itemRemoved(item.data());

            // Create a new item to replace the slate one.
            // So new item will be cared by the daemon.
            m_itemList[i] = newItem;
            item->deleteLater();

            // Apply new item.
            emit itemInserted(i, newItem);
            return;
        }
    }

    // New entry: Just append
    int insertIndex = appAreaStart();
    
    // -1 for append to app list end
    if (index != -1) {
        insertIndex += index;
    } else {
        for (auto item : m_itemList)
            if (item->itemType() == DockItem::App)
                ++insertIndex;
    }

    m_itemList.insert(insertIndex, newItem);
    emit itemInserted(insertIndex, newItem);
}

void DockItemController::appItemRemoved(const QString& appId) {
    for (int i = m_itemList.size() - 1; i >= 0; --i) {
        if (m_itemList[i]->itemType() != DockItem::App)
            continue;

        AppItem *app = static_cast<AppItem *>(m_itemList[i].data());
        if (!app) {
            continue;
        }
        if (!app->isValid() || app->appId() == appId) {
            appItemRemoved(app);
        }
    }
}

void DockItemController::appItemRemoved(AppItem *appItem)
{
    emit itemRemoved(appItem);
    m_itemList.removeOne(appItem);
    appItem->deleteLater();
}

void DockItemController::pluginItemInserted(PluginsItem *item)
{
    // check item is in container
    if (item->allowContainer() && item->isInContainer())
    {
        emit itemManaged(item);
        return itemDroppedIntoContainer(item);
    }

    updateV23SearchItem();
    if (Dock::isV23Mode()) {
        ensureV23CollapseItem();
        const int index = v23InsertIndex(item);
        m_itemList.insert(index, item);
        emit itemInserted(index, item);
        return;
    }
    removeV23CollapseItem();

    // find first plugins item position
    int firstPluginPosition = -1;
    for (int i(0); i != m_itemList.size(); ++i)
    {
        DockItem::ItemType type = m_itemList[i]->itemType();
        if (type != DockItem::Plugins && type != DockItem::TrayPlugin)
            continue;

        firstPluginPosition = i;
        break;
    }
    if (firstPluginPosition == -1)
        firstPluginPosition = m_itemList.size();

    // find insert position
    int insertIndex = 0;
    const int itemSortKey = item->itemSortKey();
    if (itemSortKey == -1 || firstPluginPosition == -1)
    {
        insertIndex = m_itemList.size();
    }
    else if (itemSortKey == 0)
    {
        insertIndex = firstPluginPosition;
    }
    else
    {
        insertIndex = m_itemList.size();
        for (int i(firstPluginPosition + 1); i != m_itemList.size() + 1; ++i)
        {
            PluginsItem *pItem = qobject_cast<PluginsItem *>(m_itemList[i - 1].data());
            if (!pItem) {
                continue;
            }

            const int sortKey = pItem->itemSortKey();
            if (sortKey != -1 && itemSortKey > sortKey)
                continue;
            insertIndex = i - 1;
            break;
        }
    }

    m_itemList.insert(insertIndex, item);
    emit itemInserted(insertIndex, item);

    refreshFSTItemSpliterVisible();
}

void DockItemController::pluginItemRemoved(PluginsItem *item)
{
    item->hidePopup();

    if (m_containerItem->contains(item))
        m_containerItem->removeItem(item);
    else
        emit itemRemoved(item);

    m_itemList.removeOne(item);
}

void DockItemController::reloadAppItems()
{
    // remove old obselete items
    // Iterate backward is on purpose: to avoid possible index shift.
    for (int i = m_itemList.size() - 1; i >= 0; --i) {
        auto item = m_itemList.at(i);
        if (item->itemType() == DockItem::App)
            appItemRemoved(static_cast<AppItem *>(item.data()));
    }

    // append new item
    for (auto path : m_appInter->entries())
        appItemAdded(path, -1);
}

void DockItemController::syncAppItems(const QList<QDBusObjectPath>& entries) {
    QSet<AppItem *> retainedItems;
    int targetIndex = appAreaStart();

    for (const QDBusObjectPath &path : entries) {
        // 同一条目在拆分模式下可能已有多个图标，按整组处理
        QList<AppItem *> group;
        for (const QPointer<DockItem> &item : m_itemList) {
            if (item.isNull() || item->itemType() != DockItem::App)
                continue;
            AppItem *appItem = static_cast<AppItem *>(item.data());
            if (appItem->getEntryPath() == path.path())
                group << appItem;
        }

        if (group.isEmpty()) {
            const int inserted = insertAppItemsForEntry(path, targetIndex);
            for (int i = 0; i < inserted; ++i) {
                DockItem *item = m_itemList.at(targetIndex + i).data();
                if (item && item->itemType() == DockItem::App)
                    retainedItems.insert(static_cast<AppItem *>(item));
            }
            targetIndex += inserted;
            continue;
        }

        // 整组已就位则无需移动
        bool inPlace = true;
        for (int i = 0; i < group.size(); ++i) {
            const int idx = targetIndex + i;
            if (idx >= m_itemList.size()
                    || m_itemList.at(idx).data() != group.at(i)) {
                inPlace = false;
                break;
            }
        }

        if (!inPlace) {
            // 先移除整组，再按目标位置重新插入
            for (int i = m_itemList.size() - 1; i >= 0; --i) {
                AppItem *app = qobject_cast<AppItem *>(m_itemList.at(i).data());
                if (app && group.contains(app))
                    m_itemList.removeAt(i);
            }
            int insertAt = qBound(appAreaStart(), targetIndex, m_itemList.size());
            for (AppItem *app : group) {
                m_itemList.insert(insertAt, app);
                emit itemMoved(app, insertAt);
                ++insertAt;
            }
        }

        for (AppItem *app : group)
            retainedItems.insert(app);
        targetIndex += group.size();
    }

    for (int i = m_itemList.size() - 1; i >= 0; --i) {
        const QPointer<DockItem> item = m_itemList.at(i);
        if (item.isNull() || item->itemType() != DockItem::App) {
            continue;
        }

        AppItem* appItem = static_cast<AppItem *>(item.data());
        if (!retainedItems.contains(appItem)) {
            appItemRemoved(appItem);
        }
    }
}

void DockItemController::connectToLoginManager()
{
    QDBusConnection systemBus = QDBusConnection::systemBus();
    if (!systemBus.isConnected())
        return;

    // org.freedesktop.login1.Manager.PrepareForSleep(bool active)
    // active == true  : 即将进入休眠/挂起
    // active == false : 已从休眠/挂起恢复
    systemBus.connect("org.freedesktop.login1",
                      "/org/freedesktop/login1",
                      "org.freedesktop.login1.Manager",
                      "PrepareForSleep",
                      this,
                      SLOT(onPrepareForSleep(bool)));
}

void DockItemController::onPrepareForSleep(bool active)
{
    // 仅处理唤醒（active == false）；休眠时无需动作
    if (active)
        return;

    // 唤醒后窗口/条目需要重新枚举。延迟一段时间等待后端 daemon
    // 完成窗口重枚举后再重载，避免拉到休眠前的快照。
    QTimer::singleShot(2000, this, &DockItemController::reloadAppItems);
}

void DockItemController::onDaemonUnregistered()
{
    qWarning() << "(Dock) dock daemon disappeared, clearing stale window state";
    for (const QPointer<DockItem> &item : m_itemList) {
        AppItem *app = qobject_cast<AppItem *>(item.data());
        if (app)
            app->clearWindowState();
    }
}

void DockItemController::onDaemonRegistered()
{
    qInfo() << "(Dock) dock daemon available, resyncing app items";
    // 名字出现时 daemon 可能还没导出 entry；防抖后统一刷新一次。
    if (m_daemonResyncTimer)
        m_daemonResyncTimer->start();
}

void DockItemController::sortPluginItems() {
    updateV23SearchItem();

    if (Dock::isV23Mode()) {
        refreshContainerItems();
        sortV23TrayItems();
        emit v23TrayChanged(false);
        return;
    }

    removeV23CollapseItem();
    refreshContainerItems();

    int firstPluginIndex = -1;
    for (int i(0); i != m_itemList.size(); ++i)
    {
        DockItem::ItemType type = m_itemList[i]->itemType();
        if (type == DockItem::Plugins || type == DockItem::TrayPlugin)
        {
            firstPluginIndex = i;
            break;
        }
    }

    if (firstPluginIndex == -1)
        return;

    std::sort(m_itemList.begin() + firstPluginIndex, m_itemList.end(), [](DockItem *a, DockItem *b) -> bool {
        PluginsItem *pa = static_cast<PluginsItem *>(a);
        PluginsItem *pb = static_cast<PluginsItem *>(b);

        const int aKey = pa->itemSortKey();
        const int bKey = pb->itemSortKey();

        if (bKey == -1)
            return true;
        if (aKey == -1)
            return false;

        return aKey < bKey;
    });

    // reset order
    for (int i(firstPluginIndex); i != m_itemList.size(); ++i)
        emit itemMoved(m_itemList[i], i);
}
