/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QDir>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QTemporaryDir>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/KnobFile.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<std::string>
galleryPaths(const SettingsPtr& settings)
{
    std::list<std::string> paths;
    settings->getAssetGalleryPaths(&paths);

    return std::vector<std::string>(paths.begin(), paths.end());
}

void
clearGalleryPaths(const SettingsPtr& settings)
{
    for (const std::string& path : galleryPaths(settings)) {
        settings->removeAssetGalleryPath(path);
    }
}

std::string
storedValue(const SettingsPtr& settings)
{
    QSettings stored(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));

    return stored.value(QString::fromUtf8(settings->getAssetGalleryPathsKnob()->getName().c_str())).toString().toStdString();
}

class AssetGallerySettings
    : public BaseTest {
};

} // anon namespace

TEST_F(AssetGallerySettings, KnobIsAMultiPathNamedAfterItsScriptName)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobPathPtr knob = settings->getKnobByNameAndType<KnobPath>("assetGalleryPaths");
    ASSERT_TRUE(bool(knob));
    EXPECT_TRUE(knob == settings->getAssetGalleryPathsKnob());
    EXPECT_EQ(std::string("Asset Gallery Paths"), knob->getLabel());
    EXPECT_TRUE(knob->isMultiPath());
}

TEST_F(AssetGallerySettings, AppendRemoveRoundTrip)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    clearGalleryPaths(settings);
    QTemporaryDir first;
    QTemporaryDir second;
    ASSERT_TRUE(first.isValid());
    ASSERT_TRUE(second.isValid());
    const std::string firstPath = first.path().toStdString();
    const std::string secondPath = QDir(second.path()).filePath(QString::fromUtf8("möbel")).toStdString();
    ASSERT_TRUE(QDir().mkpath(QString::fromStdString(secondPath)));

    EXPECT_TRUE(settings->appendAssetGalleryPath(firstPath));
    EXPECT_TRUE(settings->appendAssetGalleryPath(secondPath));
    const std::vector<std::string> both = { firstPath, secondPath };
    EXPECT_EQ(both, galleryPaths(settings));
    EXPECT_EQ(settings->getAssetGalleryPathsKnob()->getValue(0), storedValue(settings));

    EXPECT_TRUE(settings->removeAssetGalleryPath(firstPath));
    const std::vector<std::string> remaining = { secondPath };
    EXPECT_EQ(remaining, galleryPaths(settings));
    EXPECT_EQ(settings->getAssetGalleryPathsKnob()->getValue(0), storedValue(settings));
    EXPECT_FALSE(settings->removeAssetGalleryPath(firstPath));

    EXPECT_TRUE(settings->removeAssetGalleryPath(secondPath + "/"));
    EXPECT_TRUE(galleryPaths(settings).empty());
}

TEST_F(AssetGallerySettings, DuplicateRootNotAppended)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    clearGalleryPaths(settings);
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const std::string path = root.path().toStdString();
    ASSERT_TRUE(QDir(root.path()).mkdir(QString::fromUtf8("sub")));

    EXPECT_TRUE(settings->appendAssetGalleryPath(path));
    EXPECT_FALSE(settings->appendAssetGalleryPath(path));
    EXPECT_FALSE(settings->appendAssetGalleryPath(path + "/"));
    EXPECT_FALSE(settings->appendAssetGalleryPath(path + "/sub/.."));
    EXPECT_FALSE(settings->appendAssetGalleryPath(""));
    const std::vector<std::string> once = { path };
    EXPECT_EQ(once, galleryPaths(settings));

    clearGalleryPaths(settings);
}

TEST_F(AssetGallerySettings, SettingChangedEmitted)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    clearGalleryPaths(settings);
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const std::string path = root.path().toStdString();

    int changes = 0;
    const KnobI* galleryKnob = settings->getAssetGalleryPathsKnob().get();
    QMetaObject::Connection connection = QObject::connect(settings.get(), &Settings::settingChanged, settings.get(), [&](KnobI* knob) {
        if (knob == galleryKnob) {
            ++changes;
        }
    });

    EXPECT_TRUE(settings->appendAssetGalleryPath(path));
    EXPECT_EQ(1, changes);
    EXPECT_FALSE(settings->appendAssetGalleryPath(path));
    EXPECT_EQ(1, changes);
    EXPECT_TRUE(settings->removeAssetGalleryPath(path));
    EXPECT_EQ(2, changes);
    EXPECT_FALSE(settings->removeAssetGalleryPath(path));
    EXPECT_EQ(2, changes);

    QObject::disconnect(connection);
}
