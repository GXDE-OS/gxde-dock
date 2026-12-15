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

#include "window/mainwindow.h"
#include "controller/dockitemcontroller.h"
#include "util/servicerestarttracker.h"
#include "util/themeappicon.h"
#include "wayland/layershellhelper.h"
#include "wayland/xsettings.h"

#include <DApplication>
#include <DLog>
#include <DDBusSender>

#include <QDir>
#include <QDebug>
#include <QCursor>
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QIcon>
#include <QScreen>
#include <QSettings>
#include <QSet>
#include <QApplication>
#include <QDBusServiceWatcher>
#include <QWidget>
#include <QWindow>
#include <QFileInfo>
#include <QProcess>
#include <QPointer>
#include <QStringList>
#include <QStandardPaths>
#include <QTimer>
#include <QThread>
#include <xcb/xcb.h>

#include <LayerShellQt/Shell>

#include <unistd.h>
#include <algorithm>
#include <vector>

#include "dbus/dbusdockadaptors.h"
DWIDGET_USE_NAMESPACE
#ifdef DCORE_NAMESPACE
DCORE_USE_NAMESPACE
#else
DUTIL_USE_NAMESPACE
#endif

// let startdde know that we've already started.
void RegisterDdeSession()
{
    QString envName("DDE_SESSION_PROCESS_COOKIE_ID");

    QByteArray cookie = qgetenv(envName.toUtf8().data());
    qunsetenv(envName.toUtf8().data());

    if (!cookie.isEmpty())
    {
        QDBusPendingReply<bool> r = DDBusSender()
                .interface("com.deepin.SessionManager")
                .path("/com/deepin/SessionManager")
                .service("com.deepin.SessionManager")
                .method("Register")
                .arg(QString(cookie))
                .call();

        qDebug() << Q_FUNC_INFO << r.value();
    }
}

void launchSNIServer()
{
    std::vector<QString> serverPossilbleELF = {
        "/usr/bin/gxde-sni-server",
        "/usr/local/bin/gxde-sni-server"
    };
    QString serverELF = serverPossilbleELF.at(0);
    bool found = false;

    for (const auto& cur : serverPossilbleELF) {
        QFileInfo curInfo(cur);
        if (curInfo.exists() && curInfo.isFile()) {
            if (curInfo.isExecutable()) {
                serverELF = cur;
                found = true;
                QString serverFound = "(Wayland SNI) Init: Found GXDE SNI Server at: ";
                serverFound.append(serverELF);
                serverFound.append(".");
                qInfo() << serverELF << Qt::endl;
                break;
            }
        }
    }

    if (!found) {
        qWarning() << "(Wayland SNI) Init: Failed to find GXDE SNI Server."
            << Qt::endl;
        qWarning() << "                    Tray icons may be NOT working..."
            << Qt::endl;
        return;
    }

    try {
        // No need to check if already running. GXDE-SNI server itself quits when another
        // instance occupied the D-Bus interface. Hence this is harmless.
        QStringList argvGen;
        argvGen << serverELF;
        qint64 pid;
        QString wkDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        bool res = QProcess::startDetached(serverELF, argvGen, wkDir, &pid);

        if (res) {
            QString finalLog = "(Wayland SNI) Init: GXDE SNI Server has been launched w/ PID #";
            finalLog.append(QString::number(pid));
            finalLog.append(".");
            qInfo() << finalLog << Qt::endl;
        }
    } catch (...) {
        qWarning() << "(Wayland SNI) Init: Failed to start GXDE SNI Server."
            << Qt::endl;
        return;
    }
}

void launchDeepinMenu()
{
    std::vector<QString> menuPossilbleELF = {
        "/usr/bin/deepin-menu",
        "/usr/local/bin/deepin-menu"
    };
    QString menuELF = menuPossilbleELF.at(0);
    bool found = false;

    for (const auto& cur : menuPossilbleELF) {
        QFileInfo curInfo(cur);
        if (curInfo.exists() && curInfo.isFile()) {
            if (curInfo.isExecutable()) {
                menuELF = cur;
                found = true;
                QString serverFound = "(Deepin Menu) Init: Found Deepin Menu Server at: ";
                serverFound.append(menuELF);
                serverFound.append(".");
                qInfo() << menuELF << Qt::endl;
                break;
            }
        }
    }

    if (!found) {
        qWarning() << "(Deepin Menu) Init: Failed to find Deepin Menu Server."
            << Qt::endl;
        qWarning() << "                    Blurred menu may be NOT working..."
            << Qt::endl;
        return;
    }

    try {
        // No need to check if already running. GXDE-SNI server itself quits when another
        // instance occupied the D-Bus interface. Hence this is harmless.
        QStringList argvGen;
        argvGen << menuELF;
        qint64 pid;
        QString wkDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        bool res = QProcess::startDetached(menuELF, argvGen, wkDir, &pid);

        if (res) {
            QString finalLog = "(Deepin Menu) Init: Deepin Menu has been launched w/ PID #";
            finalLog.append(QString::number(pid));
            finalLog.append(".");
            qInfo() << finalLog << Qt::endl;
        }
    } catch (...) {
        qWarning() << "(Deepin Menu) Init: Failed to start Deepin Menu."
            << Qt::endl;
        return;
    }
}

// DXcb chooses its backing-store path when QApplication is constructed.
// During X11 login KWin may have started without owning the compositing
// selection yet. Give it a bounded opportunity to finish before loading DXcb;
// desktops with compositing disabled must still be able to start the dock.
static void waitForX11Compositor() {
    int screenNumber = 0;
    xcb_connection_t *connection = xcb_connect(nullptr, &screenNumber);
    if (xcb_connection_has_error(connection)) {
        xcb_disconnect(connection);
        return;
    }
    const QByteArray selection = QByteArray("_NET_WM_CM_S")
        + QByteArray::number(screenNumber);
    auto *atom = xcb_intern_atom_reply(connection,
        xcb_intern_atom(connection, false, selection.size(), selection.constData()), nullptr);
    if (atom) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (elapsed.elapsed() < 2000) {
            auto *owner = xcb_get_selection_owner_reply(connection,
                xcb_get_selection_owner(connection, atom->atom), nullptr);
            const bool ready = owner && owner->owner != XCB_WINDOW_NONE;
            free(owner);
            if (ready || xcb_connection_has_error(connection)) {
                break;
            }
            QThread::msleep(25);
        }
        qInfo() << "(Dock) X11 compositor startup wait:" << elapsed.elapsed() << "ms";
        free(atom);
    }
    xcb_disconnect(connection);
}

int main(int argc, char *argv[])
{
    // 以前dock不支持原生Wayland所以在Wayland下加D-XCB
    // 现在我们支持原生Wayland以后，启动时就不需要D-XCB了
    // 等layershell设置好后再把D-XCB弄回来，这样不支持Wayland的子进程就吃D-XCB了
    const QByteArray savedDtk2XWayland = qgetenv("DTK2_XWAYLAND");
    const bool waylandSession = !qgetenv("WAYLAND_DISPLAY").isEmpty();

    if (waylandSession) {
        qDebug() << "Detected Wayland session (WAYLAND_DISPLAY=" << qgetenv("WAYLAND_DISPLAY") << ")";
        qunsetenv("DTK2_XWAYLAND");
        qputenv("QT_QPA_PLATFORM", "wayland");
        launchSNIServer();
        launchDeepinMenu();
        LayerShellQt::Shell::useLayerShell();
    } else {
        waitForX11Compositor();
        DApplication::loadDXcbPlugin();
    }

    DApplication app(argc, argv);
    // The dock is a session service, not a document-style application.  During
    // output hotplug Qt can temporarily have no real screen/window; that must
    // not make QApplication quit before the replacement output appears.
    app.setQuitOnLastWindowClosed(false);

    if (waylandSession) {
        // 默认情况下，图标是从XSETTINGS的Net/IconThemeName读出来的
        // 拿不到的话从qt-theme读取图标主题，拿这个兜底
        QString iconTheme = Wayland::xsettingsString(QStringLiteral(
            "Net/IconThemeName"));

        // 如果没成功从XSETTINGS拿到...
        if (iconTheme.isEmpty()) {
            QSettings qtSettings(QSettings::IniFormat, QSettings::UserScope,
                "deepin", "qt-theme");
            qtSettings.beginGroup("Theme");
            iconTheme = qtSettings.value("IconThemeName").toString();
        }

        if (!iconTheme.isEmpty()) {
            QIcon::setThemeName(iconTheme);
        }

        // useLayerShell会把所有窗体变成layer-shell surface
        // 这下弹出菜单什么的都得糊满屏幕了
        // 为了防止这种情况发生弄一个小助手单独为菜单之类的设置锚点
        //
        // (仅 Treeland): 带子菜单的项(位置/大小/状态/插件)hover 出子菜单后继续下滑,
        // 整条菜单会消失。注意到子菜单关闭时, QtWayland 会在同一同步批次给父菜单误发一个
        // QEvent::Close,把整条菜单关掉(全程没有 FocusOut)
        // 处理方案: 当「刚有子菜单关闭」且「鼠标仍在父菜单矩形内」时,吞掉父菜单
        // Close; 如果是点外部→鼠标在菜单外或者直接选项→没有刚关的子菜单则视为关闭意图
        class PopupLayerShellPatcher : public QObject {
        public:
            using QObject::QObject;

        protected:
            bool eventFilter(QObject* object, QEvent* event) override {
                QWidget* target = qobject_cast<QWidget*>(object);
                const bool isDockPopup = target
                    && target->property("_d_dock_popup").toBool();
                const bool dockPopupPositionChanged = isDockPopup
                    && event->type() == QEvent::DynamicPropertyChange
                    && static_cast<QDynamicPropertyChangeEvent*>(event)
                           ->propertyName() == "_d_dock_popup_position";

                if (isDockPopup && (event->type() == QEvent::Show
                                    || (dockPopupPositionChanged
                                        && target->isVisible()))) {
                    // DockPopupWindow is a plain Qt::Window, layershell MUST handle manually.
                    Wayland::LayerShellHelper::fixDockPopupLayerShell(target);

                    if (event->type() == QEvent::Show) {
                        QPointer<QWidget> popup(target);
                        QTimer::singleShot(30, target, [popup] {
                            if (popup && popup->isVisible()) {
                                Wayland::LayerShellHelper::styleDockPopupLayerShell(
                                    popup.data());
                            }
                        });
                    }
                } else if (target && target->windowType() == Qt::Popup) {
                    QWidget *popupParent = target->parentWidget();
                    const bool isSubMenu = popupParent
                        && popupParent->windowType() == Qt::Popup;

                    if ((event->type() == QEvent::Close
                                || event->type() == QEvent::Hide)
                               && isSubMenu) {
                        // 记下子菜单刚关闭的时刻, 用于识别误发Close
                        m_subMenuClosedTimer.restart();
                    } else if (event->type() == QEvent::Close && !isSubMenu
                               && Wayland::LayerShellHelper::isTreeland()) {
                        const bool subMenuJustClosed =
                            m_subMenuClosedTimer.isValid()
                            && m_subMenuClosedTimer.elapsed() < 50;
                        const bool cursorInsideMenu =
                            target->geometry().contains(QCursor::pos());
                        if (subMenuJustClosed && cursorInsideMenu) {
                            // 必须使用ignore()把QCloseEvent标为未接受, 这样
                            // QWidget::close() 才会放弃隐藏
                            event->ignore();
                            return true;
                        }  // 如果是false positive
                    }
                }
                return QObject::eventFilter(object, event);
            }

        private:
            QElapsedTimer m_subMenuClosedTimer;
        };

        app.installEventFilter(new PopupLayerShellPatcher(&app));
    }

    app.setOrganizationName("deepin");
    app.setApplicationName("gxde-dock");
    app.setApplicationDisplayName("DDE Dock");
    app.setApplicationVersion("2.0");
    app.setTheme("dark");
    app.loadTranslator();
    app.setAttribute(Qt::AA_EnableHighDpiScaling, true);
    app.setAttribute(Qt::AA_UseHighDpiPixmaps, false);

    // load gxde-network-utils translator
    QTranslator translator;
    translator.load("/usr/share/gxde-network-utils-qt6/translations/gxde-network-utils_" + QLocale::system().name());
    app.installTranslator(&translator);

    DLogManager::registerConsoleAppender();
    DLogManager::registerFileAppender();

    QCommandLineOption disablePlugOption(QStringList() << "x" << "disable-plugins", "do not load plugins.");
    QCommandLineParser parser;
    parser.setApplicationDescription("DDE Dock");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption(disablePlugOption);
    parser.process(app);

    // If relogined w/ X11 while dock alive, simply restart to reset Wayland settings
    // ... and re-create windows!!
    auto* sessionWatcher = new QDBusServiceWatcher(
        QStringLiteral("com.deepin.SessionManager"),
        QDBusConnection::sessionBus(),
        QDBusServiceWatcher::WatchForUnregistration,
        &app);

    QObject::connect(sessionWatcher, &QDBusServiceWatcher::serviceUnregistered,
        &app, &QCoreApplication::quit);

    if (!waylandSession) {
        const QDBusReply<bool> kwinRegistered =
            QDBusConnection::sessionBus().interface()->isServiceRegistered(
                QStringLiteral("org.kde.KWin"));
        ServiceRestartTracker kwinRestartTracker(
            kwinRegistered.isValid() && kwinRegistered.value());

        auto* windowManagerWatcher = new QDBusServiceWatcher(
            QStringLiteral("org.kde.KWin"),
            QDBusConnection::sessionBus(),
            QDBusServiceWatcher::WatchForOwnerChange,
            &app);
        
        QObject::connect(
            windowManagerWatcher,
            &QDBusServiceWatcher::serviceOwnerChanged,
            &app,
            [&app, kwinRestartTracker](const QString &, const QString &oldOwner,
                                       const QString &newOwner) mutable {
                // KWin commonly registers after dock on X11 login.
                // This caused approximately 10s wait.
                // Only register the dock after KWin is ready.
                if (kwinRestartTracker.ownerChanged(!oldOwner.isEmpty(),
                                                    !newOwner.isEmpty())) {
                    QTimer::singleShot(500, &app, &QCoreApplication::quit);
                }
            });
    }

    if (!app.setSingleInstance(QString("gxde-dock_%1").arg(getuid()))) {
        qDebug() << "set single instance failed!!!!";
        return -1;
    }

    qDBusRegisterMetaType<QMap<QString, QString>>();
    qDBusRegisterMetaType<QMap<QString, QString>>();
    qDebug() << "\n\ngxde-dock startup";
    RegisterDdeSession();

#ifndef QT_DEBUG
    QDir::setCurrent(QApplication::applicationDirPath());
#endif

    QHash<QScreen *, MainWindow *> dockWindows;
    MainWindow *primaryWindow = nullptr;

    const bool dockHidden = QFile::exists(QDir::homePath() + "/.config/GXDE/gxde-dock/dock-hide");
    const bool macMode = QFile::exists(QDir::homePath() + "/.config/GXDE/gxde-dock/mac-mode");

    const auto isUsableScreen = [waylandSession](QScreen *screen) {
        if (!screen || !screen->geometry().isValid()
                || screen->geometry().isEmpty()) {
            return false;
        }

        // QtWayland creates an unnamed 0-output placeholder QScreen while the
        // compositor rebuilds its outputs.  Creating a layer surface for that
        // placeholder produces a protocol error and disconnects the whole
        // dock from Wayland.
        return !waylandSession || !screen->name().isEmpty();
    };

    auto createDockForScreen = [&](QScreen *screen) {
        if (dockHidden || !isUsableScreen(screen)) {
            return;
        }

        MainWindow *mw = new MainWindow(screen);
        dockWindows.insert(screen, mw);

        if (screen == qApp->primaryScreen()) {
            primaryWindow = mw;
        }

        QTimer::singleShot(1, mw, &MainWindow::launch);

        if (!parser.isSet(disablePlugOption) && !macMode) {
            DockItemController::instanceForScreen(screen)->startLoadPlugins();
        }
    };

    auto reconcileDocks = [&]() {
        if (dockHidden) {
            return;
        }

        const QList<QScreen *> allScreens = qApp->screens();
        QList<QScreen *> screens = allScreens;
        screens.erase(std::remove_if(screens.begin(), screens.end(),
                                     [&](QScreen *screen) {
            if (isUsableScreen(screen)) {
                return false;
            }
            qInfo() << "(Dock) ignore transient placeholder screen"
                    << (screen ? screen->name() : QString())
                    << (screen ? screen->geometry() : QRect());
            return true;
        }), screens.end());

        std::sort(screens.begin(), screens.end(), [](QScreen *a, QScreen *b) {
            if (a == b) {
                return false;
            }
            QScreen *primary = qApp->primaryScreen();
            if (a == primary) {
                return true;
            }
            if (b == primary) {
                return false;
            }
            return a->name() < b->name();
        });

        QSet<QRect> coveredGeometries;

        QList<QScreen *> stale;
        for (auto it = dockWindows.cbegin(); it != dockWindows.cend(); ++it) {
            // An existing output may report an empty geometry for a moment.
            // Keep its window/controller alive until screenRemoved arrives so
            // a rapid invalid -> valid transition cannot reuse a controller
            // whose old MainWindow is only queued for deletion.
            if (!allScreens.contains(it.key())) {
                stale.append(it.key());
            }
        }
        for (QScreen *s : screens) {
            if (!dockWindows.contains(s)) {
                continue;
            }
            const QRect g = s->geometry();
            if (coveredGeometries.contains(g)) {
                qInfo() << "(Dock) screen" << s->name() << "mirrors another screen, remove its dock";
                stale.append(s);
            } else {
                coveredGeometries.insert(g);
            }
        }
        for (QScreen *s : stale) {
            MainWindow *mw = dockWindows.take(s);
            if (mw) {
                mw->hide();
                mw->deleteLater();
            }
        }

        for (QScreen *s : screens) {
            if (dockWindows.contains(s)) {
                continue;
            }
            if (coveredGeometries.contains(s->geometry())) {
                qInfo() << "(Dock) screen" << s->name() << "mirrors an existing dock, skip";
                continue;
            }
            qInfo() << "(Dock) create dock for screen" << s->name() << s->geometry();
            createDockForScreen(s);
            coveredGeometries.insert(s->geometry());
        }
    };

    reconcileDocks();

    QObject::connect(qGuiApp, &QGuiApplication::screenAdded, qApp, [&](QScreen *screen) {
        qInfo() << "(Dock) screen added:" << screen->name() << screen->geometry();
        reconcileDocks();
        // 镜像 <-> 扩展切换时 geometry 会变化，需要重新核对
        QObject::connect(screen, &QScreen::geometryChanged, qApp, [&]() {
            reconcileDocks();
        });
    });

    QObject::connect(qGuiApp, &QGuiApplication::screenRemoved, qApp, [&](QScreen *screen) {
        qInfo() << "(Dock) screen removed:" << screen->name();
        MainWindow *mw = dockWindows.take(screen);
        if (mw) {
            mw->hide();
            mw->deleteLater();
        }
        reconcileDocks();
    });

    for (QScreen *screen : qApp->screens()) {
        QObject::connect(screen, &QScreen::geometryChanged, qApp, [&]() {
            reconcileDocks();
        });
    }

    if (waylandSession) {
        // 等layershell设置好后再把D-XCB弄回来，这样不支持Wayland的子进程就吃D-XCB了
        if (!savedDtk2XWayland.isEmpty()) {
            qputenv("DTK2_XWAYLAND", savedDtk2XWayland);
        }

        // 取消layer-shell集成，不然子进程自带layer-shell集成照样糊满屏幕
        qunsetenv("QT_WAYLAND_SHELL_INTEGRATION");
        qunsetenv("QT_QPA_PLATFORM");
    }

    if (dockHidden) {
        return app.exec();
    }

    MainWindow *dbusWindow = primaryWindow ? primaryWindow : dockWindows.value(qApp->primaryScreen());
    if (dbusWindow) {
        new DBusDockAdaptors(dbusWindow);
        QDBusConnection::sessionBus().registerService("com.deepin.dde.Dock");
        QDBusConnection::sessionBus().registerObject("/com/deepin/dde/Dock", "com.deepin.dde.Dock", dbusWindow);
    }

    if (macMode) {
        // Mac 模式下强制开启时尚模式
        QProcess process;
        process.start("gsettings set com.deepin.dde.dock display-mode 'fashion'");
        process.waitForStarted();
        process.waitForFinished();
        process.close();
    }

    return app.exec();
}
