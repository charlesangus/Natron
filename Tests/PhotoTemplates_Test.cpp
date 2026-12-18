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

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QString>
#include <QTemporaryDir>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Photo/PhotoTemplates.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_USING

namespace {
// Points HOME at a temporary folder for the test's duration, so the templates folder is never
// the user's own.
class TemporaryHome {
public:
    TemporaryHome()
        : _wasSet(qEnvironmentVariableIsSet("HOME"))
        , _previous(qgetenv("HOME"))
    {
        qputenv("HOME", _dir.path().toUtf8());
    }

    ~TemporaryHome()
    {
        if (_wasSet) {
            qputenv("HOME", _previous);
        } else {
            qunsetenv("HOME");
        }
    }

    TemporaryHome(const TemporaryHome&) = delete;
    TemporaryHome& operator=(const TemporaryHome&) = delete;

    bool isValid() const
    {
        return _dir.isValid();
    }

    std::string path() const
    {
        return _dir.path().toStdString();
    }

private:
    QTemporaryDir _dir;
    bool _wasSet;
    QByteArray _previous;
};

// An empty zip archive, which classifyOpenTarget takes for a project bundle.
void
writeBundle(const std::string& path)
{
    std::ofstream out(path.c_str(), std::ios::binary);
    out.write("PK\x05\x06", 4);
    for (int i = 0; i < 18; ++i) {
        out.put('\0');
    }
}

void
writeBundleFolder(const std::string& path)
{
    std::filesystem::create_directories(path);
    std::ofstream((path + "/project.yaml").c_str()) << "{}\n";
}

std::vector<std::string>
idsOf(const std::vector<PhotoTemplate>& templates)
{
    std::vector<std::string> ids;
    for (const PhotoTemplate& t : templates) {
        ids.push_back(t.id);
    }

    return ids;
}

// Leaves the Photo Default Template preference on the built-in take. It does not refresh the
// listing, which would read the real home.
class PhotoDefaultTemplateRestorer {
public:
    PhotoDefaultTemplateRestorer()
        : _saveSettings(appPTR->getCurrentSettings()->getSaveSettings())
    {
        appPTR->getCurrentSettings()->setSaveSettings(false);
    }

    ~PhotoDefaultTemplateRestorer()
    {
        SettingsPtr settings = appPTR->getCurrentSettings();
        settings->getKnobByNameAndType<KnobChoice>("photoDefaultTemplate")->setValue(0);
        settings->setSaveSettings(_saveSettings);
    }

    PhotoDefaultTemplateRestorer(const PhotoDefaultTemplateRestorer&) = delete;
    PhotoDefaultTemplateRestorer& operator=(const PhotoDefaultTemplateRestorer&) = delete;

private:
    bool _saveSettings;
};
} // namespace

TEST(PhotoTemplates, MissingFolderListsNothingAndIsCreated)
{
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = home.path() + "/.Natron/PhotoTemplates";
    ASSERT_FALSE(std::filesystem::exists(folder));

    EXPECT_TRUE(listPhotoTemplates().empty());
    EXPECT_EQ(folder, photoTemplatesFolder());
    EXPECT_TRUE(std::filesystem::is_directory(folder));
    EXPECT_TRUE(listPhotoTemplates().empty());
}

TEST(PhotoTemplates, ListsBundlesAndBundleFoldersSorted)
{
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = photoTemplatesFolder();
    writeBundle(folder + "/warm.ntpz");
    writeBundle(folder + "/Black and White.ntpz");
    writeBundleFolder(folder + "/cool");
    std::ofstream((folder + "/notes.txt").c_str()) << "not a project\n";
    std::filesystem::create_directories(folder + "/drafts");
    std::ofstream((folder + "/drafts/readme.txt").c_str()) << "no project.yaml here\n";

    const std::vector<PhotoTemplate> templates = listPhotoTemplates();
    ASSERT_EQ(3u, templates.size());
    EXPECT_EQ("Black and White.ntpz", templates[0].id);
    EXPECT_EQ("Black and White", templates[0].name);
    EXPECT_EQ("cool", templates[1].id);
    EXPECT_EQ("cool", templates[1].name);
    EXPECT_EQ("warm.ntpz", templates[2].id);
    EXPECT_EQ("warm", templates[2].name);
    EXPECT_EQ(folder + "/warm.ntpz", templates[2].path);
    EXPECT_EQ(folder + "/cool", templates[1].path);
}

TEST(PhotoTemplates, NamesThatClashShowTheirExtension)
{
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = photoTemplatesFolder();
    writeBundle(folder + "/a.ntpz");
    writeBundleFolder(folder + "/a");
    writeBundle(folder + "/b.ntpz");

    const std::vector<PhotoTemplate> templates = listPhotoTemplates();
    ASSERT_EQ(3u, templates.size());
    EXPECT_EQ("a", templates[0].id);
    EXPECT_EQ("a", templates[0].name);
    EXPECT_EQ("a.ntpz", templates[1].id);
    EXPECT_EQ("a.ntpz", templates[1].name);
    EXPECT_EQ("b", templates[2].name);
}

TEST(PhotoTemplates, PathOfAnId)
{
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = photoTemplatesFolder();
    writeBundle(folder + "/warm.ntpz");

    const std::string path = photoTemplatePath("warm.ntpz");
    EXPECT_EQ(folder + "/warm.ntpz", path);
    EXPECT_TRUE(QDir::isAbsolutePath(QString::fromStdString(path)));
    EXPECT_EQ(std::string(), photoTemplatePath("cold.ntpz"));
    EXPECT_EQ(std::string(), photoTemplatePath(kPhotoBuiltinTemplateId));
    EXPECT_EQ(std::string(), photoTemplatePath(std::string()));
}

TEST(PhotoTemplates, DefaultTemplatePreferenceIsAChoice)
{
    PhotoDefaultTemplateRestorer restorer;
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = photoTemplatesFolder();
    writeBundle(folder + "/warm.ntpz");
    writeBundle(folder + "/bw.ntpz");

    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr knob = settings->getKnobByNameAndType<KnobChoice>("photoDefaultTemplate");
    ASSERT_TRUE(knob != nullptr);
    EXPECT_EQ("Photo Default Template", knob->getLabel());
    EXPECT_EQ(0, knob->getDefaultValue(0));
    settings->refreshPhotoTemplates();

    const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ(std::string(kPhotoBuiltinTemplateId), entries[0].id);
    EXPECT_EQ("Built-in Take", entries[0].label);
    EXPECT_EQ("bw.ntpz", entries[1].id);
    EXPECT_EQ("warm.ntpz", entries[2].id);

    knob->setValue(0);
    EXPECT_EQ(std::string(), settings->getPhotoDefaultTemplate());

    const int warm = knob->findEntry("warm.ntpz", nullptr);
    ASSERT_EQ(2, warm);
    knob->setValue(warm);
    EXPECT_EQ(folder + "/warm.ntpz", settings->getPhotoDefaultTemplate());

    writeBundle(folder + "/amber.ntpz");
    settings->refreshPhotoTemplates();
    EXPECT_EQ("warm.ntpz", knob->getActiveEntry().id);
    EXPECT_EQ(3, knob->getValue());
    EXPECT_EQ(folder + "/warm.ntpz", settings->getPhotoDefaultTemplate());
}

TEST(PhotoTemplates, BackgroundThumbnailsPreferenceDefaultsOnAndFollowsTheKnob)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    const bool saved = settings->getSaveSettings();
    settings->setSaveSettings(false);
    KnobBoolPtr knob = settings->getKnobByNameAndType<KnobBool>("photoBackgroundThumbnails");
    ASSERT_TRUE(knob != nullptr);
    EXPECT_EQ("Photo Background Thumbnails", knob->getLabel());
    EXPECT_TRUE(knob->getDefaultValue(0));

    settings->setPhotoBackgroundThumbnails(false);
    EXPECT_FALSE(settings->getPhotoBackgroundThumbnails());
    EXPECT_FALSE(knob->getValue());
    settings->setPhotoBackgroundThumbnails(true);
    EXPECT_TRUE(settings->getPhotoBackgroundThumbnails());

    settings->setSaveSettings(saved);
}

TEST(PhotoTemplates, AMissingDefaultTemplateFallsBackAndKeepsItsId)
{
    PhotoDefaultTemplateRestorer restorer;
    TemporaryHome home;
    ASSERT_TRUE(home.isValid());
    const std::string folder = photoTemplatesFolder();
    writeBundle(folder + "/warm.ntpz");
    writeBundle(folder + "/zebra.ntpz");

    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr knob = settings->getKnobByNameAndType<KnobChoice>("photoDefaultTemplate");
    ASSERT_TRUE(knob != nullptr);
    settings->refreshPhotoTemplates();
    knob->setValue(knob->findEntry("warm.ntpz", nullptr));
    ASSERT_EQ(folder + "/warm.ntpz", settings->getPhotoDefaultTemplate());

    std::error_code ec;
    ASSERT_TRUE(std::filesystem::remove(folder + "/warm.ntpz", ec));
    EXPECT_EQ(std::string(), settings->getPhotoDefaultTemplate());
    EXPECT_EQ("warm.ntpz", knob->getActiveEntry().id);

    settings->refreshPhotoTemplates();
    EXPECT_EQ("warm.ntpz", knob->getActiveEntry().id);
    const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ("zebra.ntpz", entries[1].id);
    EXPECT_EQ("warm.ntpz", entries[2].id);
    EXPECT_EQ("warm (missing)", entries[2].label);
    EXPECT_EQ(2, knob->getValue());
    EXPECT_EQ(std::string(), settings->getPhotoDefaultTemplate());

    writeBundle(folder + "/warm.ntpz");
    EXPECT_EQ(folder + "/warm.ntpz", settings->getPhotoDefaultTemplate());
    settings->refreshPhotoTemplates();
    EXPECT_EQ("warm.ntpz", knob->getActiveEntry().id);
    EXPECT_EQ(1, knob->getValue());
    EXPECT_EQ("warm", knob->getEntries_mt_safe()[1].label);
}
