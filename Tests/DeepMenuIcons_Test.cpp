/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QColor>
#include <QFile>
#include <QImage>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"
#include "Engine/Plugin.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/ThemedIcon.h"

// The test binary runs a plain AppManager, which never registers the GUI's resources.
static void
initGuiResources()
{
    Q_INIT_RESOURCE(GuiResources);
}

NATRON_NAMESPACE_USING

namespace {

const char* const kDeepSubmenus[] = {
    PLUGIN_GROUP_DEEP_COLOR,
    PLUGIN_GROUP_DEEP_MATTE,
    PLUGIN_GROUP_DEEP_MERGE,
    PLUGIN_GROUP_DEEP_FILTER,
    PLUGIN_GROUP_DEEP_TRANSFORM,
    PLUGIN_GROUP_DEEP_CHANNEL,
    PLUGIN_GROUP_DEEP_UTILITY,
};

bool
rendersSomething(const QString& svgPath)
{
    const QImage image = ThemedIcon::renderPixmap(svgPath, 18, QColor(255, 255, 255), 1.).toImage();

    if (image.isNull()) {
        return false;
    }
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(image.pixel(x, y)) > 0) {
                return true;
            }
        }
    }

    return false;
}

class DeepMenuIconsTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        initGuiResources();
    }
};

} // anon namespace

TEST_F(DeepMenuIconsTest, EverySubmenuHasAnIconThatRenders)
{
    for (const char* submenu : kDeepSubmenus) {
        const QString iconPath = pluginSubmenuIconPath(QString::fromUtf8(submenu));
        ASSERT_FALSE(iconPath.isEmpty()) << submenu;
        EXPECT_TRUE(QFile::exists(iconPath)) << submenu << " " << iconPath.toStdString();
        EXPECT_TRUE(rendersSomething(iconPath)) << submenu << " " << iconPath.toStdString();
    }
}

TEST_F(DeepMenuIconsTest, EveryDeepPluginSitsInASubmenuAndHasAnIconThatRenders)
{
    QStringList submenus;
    for (const char* submenu : kDeepSubmenus) {
        submenus << QString::fromUtf8(submenu);
    }

    int deepPlugins = 0;
    for (const auto& versions : AppManager::instance()->getPluginsList()) {
        for (const Plugin* plugin : versions.second) {
            const QStringList grouping = plugin->getGrouping();
            if (grouping.isEmpty() || (grouping.front() != QString::fromUtf8(PLUGIN_GROUP_DEEP))) {
                continue;
            }
            ++deepPlugins;
            const std::string id = versions.first;
            EXPECT_TRUE(submenus.contains(grouping.join(QLatin1Char('/')))) << id;
            const QString iconPath = plugin->getIconFilePath();
            ASSERT_FALSE(iconPath.isEmpty()) << id;
            EXPECT_TRUE(QFile::exists(iconPath)) << id << " " << iconPath.toStdString();
            EXPECT_TRUE(rendersSomething(iconPath)) << id << " " << iconPath.toStdString();
        }
    }
    EXPECT_GT(deepPlugins, 0);
}
