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

#include "themeappicon.h"

#include <QIcon>
#include <QFile>
#include <QDebug>
#include <QApplication>
#include <QPixmapCache>
#include <QCryptographicHash>

ThemeAppIcon::ThemeAppIcon(QObject *parent) : QObject(parent)
{

}

ThemeAppIcon::~ThemeAppIcon()
{

}

void ThemeAppIcon::refreshThemeCache()
{
    // QIconLoader 把解析好的主题（包括 icon-theme.cache 的内容）缓存在进程全局的
    // themeList 里。重新设置一次搜索路径会清空 themeList，下次查询才会重新读取，
    // 否则只新建 QIconEngine 仍会复用旧的解析结果。
    QIcon::setThemeSearchPaths(QIcon::themeSearchPaths());
}

const QPixmap ThemeAppIcon::getIcon(const QString iconName, const int size, const qreal ratio)
{
    QPixmap pixmap;
    QString key;

    // 把size改为小于size的最大偶数 :)
    const int s = int(size * ratio) & ~1;

    do {

        // load pixmap from our Cache
        if (iconName.startsWith("data:image/")) {
            key = QCryptographicHash::hash(iconName.toUtf8(), QCryptographicHash::Md5).toHex();

            // FIXME(hualet): The cache can reduce memory usage,
            // that is ~2M on HiDPI enabled machine with 9 icons loaded,
            // but I don't know why since QIcon has its own cache and all of the
            // icons loaded are loaded by QIcon::fromTheme, really strange here.
            if (QPixmapCache::find(key, &pixmap))
                break;
        }

        // load pixmap from Byte-Data
        if (iconName.startsWith("data:image/"))
        {
            const QStringList strs = iconName.split("base64,");
            if (strs.size() == 2)
                pixmap.loadFromData(QByteArray::fromBase64(strs.at(1).toLatin1()));

            if (!pixmap.isNull())
                break;
        }

        // load pixmap from File
        if (QFile::exists(iconName))
        {
            pixmap = QPixmap(iconName);
            if (!pixmap.isNull())
                break;
        }

        // load pixmap from Icon-Theme
        QIcon icon = QIcon::fromTheme(iconName, QIcon::fromTheme("application-x-desktop"));
        // 图标在主题中找不到时，QIconLoader 可能仍持有旧的 icon-theme.cache 解析结果；
        // 清掉缓存后重试一次，让后安装的图标或更新过的主题缓存能够生效。
        if (!iconName.isEmpty() && !iconName.contains('/') && !QIcon::hasThemeIcon(iconName)) {
            refreshThemeCache();
            icon = QIcon::fromTheme(iconName, QIcon::fromTheme("application-x-desktop"));
        }
        const int fakeSize = std::max(48, s); // cannot use 16x16, cause 16x16 is label icon
        
        int srcSize = fakeSize;
        int best = -1;
        const QList<QSize> available = icon.availableSizes();
        for (const QSize &sz : available) {
            if (sz.width() < fakeSize) {
                continue;
            }

            if (best == -1 || sz.width() < best) {
                best = sz.width();
            }
        }
        if (best == -1) {
            for (const QSize &sz : available) {
                best = qMax(best, sz.width());
            }
        }
        if (best > 0) {
            srcSize = best;
        }

        pixmap = icon.pixmap(QSize(srcSize, srcSize));
        if (!pixmap.isNull())
            break;

        // fallback to a Default pixmap
        pixmap = QPixmap(":/icons/resources/application-x-desktop.svg");
        if (!pixmap.isNull())
            break;

        Q_UNREACHABLE();

    } while (false);

    if (!key.isEmpty()) {
        QPixmapCache::insert(key, pixmap);
    }

    if (pixmap.size().width() != s) {
        pixmap = pixmap.scaled(s, s, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    pixmap.setDevicePixelRatio(ratio);

    return pixmap;
}
