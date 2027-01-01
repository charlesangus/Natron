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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Icc/IccBakeService.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/Icc/IccTransform.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"

#include "Gui/MonitorProfileManager.h"

#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef MonitorProfileManager Manager;

Manager::Candidate
candidateOf(Manager::SourceEnum source,
            const IccProfile::Bytes& bytes,
            const char* origin)
{
    Manager::Candidate candidate;
    candidate.source = source;
    candidate.bytes = bytes;
    candidate.origin = QString::fromLatin1(origin);

    return candidate;
}

Manager::Sources
automaticSources()
{
    Manager::Sources sources;
    sources.mode = Settings::eMonitorProfileModeAutomatic;
    sources.colord = candidateOf(Manager::eSourceColord, IccTestProfiles::monitorRgb(), "/var/lib/colord/icc/monitor.icc");
    sources.x11 = candidateOf(Manager::eSourceX11, IccTestProfiles::displayLutVersion2(), "_ICC_PROFILE");

    return sources;
}

bool
writeFile(const QString& path,
          const IccProfile::Bytes& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }

    return file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size())) == static_cast<qint64>(bytes.size());
}

template <typename Done>
bool
spinUntil(Done done,
          int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return true;
}

Manager::Options
isolatedOptions(const QTemporaryDir& cache,
                IccBakeService* bake)
{
    Manager::Options options;
    options.useX11 = false;
    options.useColord = false;
    options.followSettings = false;
    options.followScreens = false;
    options.wayland = 0;
    options.cacheDirectory = cache.filePath(QString::fromLatin1("MonitorProfiles"));
    options.bakeService = bake;

    return options;
}

const QString kScreen = QString::fromLatin1("DP-1");
const QString kDisplay = QString::fromLatin1("sRGB - Display");

} // anon namespace

TEST(MonitorProfileSettings, KnobsAndTheirDefaults)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr mode = settings->getKnobByNameAndType<KnobChoice>("monitorProfile");
    KnobFilePtr file = settings->getKnobByNameAndType<KnobFile>("monitorProfileFile");
    ASSERT_TRUE(bool(mode));
    ASSERT_TRUE(bool(file));

    EXPECT_EQ(std::string("Monitor Profile"), mode->getLabel());
    EXPECT_EQ(std::string("Monitor Profile File"), file->getLabel());
    const std::vector<ChoiceOption> entries = mode->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ(std::string("automatic"), entries[Settings::eMonitorProfileModeAutomatic].id);
    EXPECT_EQ(std::string("Automatic"), entries[Settings::eMonitorProfileModeAutomatic].label);
    EXPECT_EQ(std::string("file"), entries[Settings::eMonitorProfileModeChooseFile].id);
    EXPECT_EQ(std::string("Choose File"), entries[Settings::eMonitorProfileModeChooseFile].label);
    EXPECT_EQ(std::string("none"), entries[Settings::eMonitorProfileModeNone].id);
    EXPECT_EQ(std::string("None"), entries[Settings::eMonitorProfileModeNone].label);
    EXPECT_EQ((int)Settings::eMonitorProfileModeAutomatic, mode->getDefaultValue(0));
    EXPECT_EQ(Settings::eMonitorProfileModeAutomatic, settings->getMonitorProfileMode());
    EXPECT_FALSE(file->isEnabled(0));

    mode->setValue((int)Settings::eMonitorProfileModeChooseFile);
    EXPECT_TRUE(file->isEnabled(0));
    mode->setValue((int)Settings::eMonitorProfileModeNone);
    EXPECT_FALSE(file->isEnabled(0));
    mode->setValue((int)Settings::eMonitorProfileModeAutomatic);
    EXPECT_FALSE(file->isEnabled(0));
}

TEST(MonitorProfileSelect, AutomaticPrefersColordThenTheProperty)
{
    Manager::Sources sources = automaticSources();
    Manager::Selection selection = Manager::select(sources);
    ASSERT_TRUE(bool(selection.profile));
    EXPECT_EQ(Manager::eSourceColord, selection.source);
    EXPECT_TRUE(selection.warnings.isEmpty());

    sources.colord = Manager::Candidate();
    selection = Manager::select(sources);
    ASSERT_TRUE(bool(selection.profile));
    EXPECT_EQ(Manager::eSourceX11, selection.source);
    EXPECT_EQ(QString::fromLatin1("_ICC_PROFILE"), selection.origin);

    sources.x11 = Manager::Candidate();
    selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    EXPECT_EQ(Manager::eNoneReasonNotFound, selection.noneReason);
}

TEST(MonitorProfileSelect, AutomaticWaitsForColordAndStepsAsideForWayland)
{
    Manager::Sources sources = automaticSources();
    sources.colordPending = true;
    Manager::Selection selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    EXPECT_EQ(Manager::eNoneReasonSearching, selection.noneReason);

    sources.colordPending = false;
    sources.wayland = true;
    selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    EXPECT_EQ(Manager::eNoneReasonWayland, selection.noneReason);
}

TEST(MonitorProfileSelect, PrinterAndBrokenProfilesAreIgnoredWithAWarning)
{
    Manager::Sources sources = automaticSources();
    sources.colord = candidateOf(Manager::eSourceColord, IccTestProfiles::cmykOutput(), "/var/lib/colord/icc/printer.icc");
    Manager::Selection selection = Manager::select(sources);
    ASSERT_TRUE(bool(selection.profile));
    EXPECT_EQ(Manager::eSourceX11, selection.source);
    ASSERT_EQ(1, selection.warnings.size());
    EXPECT_TRUE(selection.warnings.front().contains(QString::fromLatin1("printer.icc")));

    sources.colord = candidateOf(Manager::eSourceColord, IccTestProfiles::printerRgbLut(), "/var/lib/colord/icc/rgb-printer.icc");
    sources.x11 = candidateOf(Manager::eSourceX11, IccProfile::Bytes(64, 7), "_ICC_PROFILE");
    selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    EXPECT_EQ(Manager::eNoneReasonNotFound, selection.noneReason);
    EXPECT_EQ(2, selection.warnings.size());

    QString reason;
    const IccProfile::Ptr grey = IccProfile::fromBytes(IccTestProfiles::grey(), QString::fromLatin1("grey.icc"), &reason);
    ASSERT_TRUE(bool(grey));
    EXPECT_FALSE(Manager::isUsableMonitorProfile(*grey, &reason));
    EXPECT_FALSE(reason.isEmpty());
}

TEST(MonitorProfileSelect, ChooseFileAndNoneIgnoreTheDesktop)
{
    Manager::Sources sources = automaticSources();
    sources.mode = Settings::eMonitorProfileModeNone;
    Manager::Selection selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    EXPECT_EQ(Manager::eNoneReasonModeNone, selection.noneReason);

    sources.mode = Settings::eMonitorProfileModeChooseFile;
    sources.wayland = true;
    selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));

    sources.file = candidateOf(Manager::eSourceFile, IccTestProfiles::monitorRgb(), "/home/user/monitor.icc");
    selection = Manager::select(sources);
    ASSERT_TRUE(bool(selection.profile));
    EXPECT_EQ(Manager::eSourceFile, selection.source);

    sources.file = Manager::Candidate();
    sources.file.source = Manager::eSourceFile;
    sources.file.error = QString::fromLatin1("No Monitor Profile File is set");
    selection = Manager::select(sources);
    EXPECT_FALSE(bool(selection.profile));
    ASSERT_EQ(1, selection.warnings.size());
    EXPECT_EQ(sources.file.error, selection.warnings.front());
}

TEST(MonitorProfileManager, StatusNamesTheAssumedDisplay)
{
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    IccBakeService bake;
    Manager manager(isolatedOptions(cache, &bake));

    const Manager::Resolved automatic = manager.resolved(kScreen);
    EXPECT_EQ(Manager::eStateNone, automatic.state);
    EXPECT_FALSE(bool(automatic.tail));
    EXPECT_TRUE(automatic.statusText(kDisplay).contains(kDisplay));

    manager.setPreferences(Settings::eMonitorProfileModeNone, QString());
    EXPECT_EQ(Manager::eNoneReasonModeNone, manager.resolved(kScreen).noneReason);
    EXPECT_TRUE(manager.resolved(kScreen).statusText(kDisplay).contains(kDisplay));

    Manager::Options options = isolatedOptions(cache, &bake);
    options.wayland = 1;
    Manager wayland(options);
    const Manager::Resolved& resolved = wayland.resolved(kScreen);
    EXPECT_EQ(Manager::eNoneReasonWayland, resolved.noneReason);
    EXPECT_TRUE(resolved.statusText(kDisplay).contains(kDisplay));
    EXPECT_NE(automatic.statusText(kDisplay), resolved.statusText(kDisplay));
}

TEST(MonitorProfileManager, AMatrixFileIsReadyAtOnceAndReadAgainOnlyOnReload)
{
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    const QString path = cache.filePath(QString::fromLatin1("chosen.icc"));
    ASSERT_TRUE(writeFile(path, IccTestProfiles::monitorRgb()));

    IccBakeService bake;
    Manager manager(isolatedOptions(cache, &bake));
    QStringList changed;
    QObject::connect(&manager, &Manager::monitorProfileChanged, [&changed](const QString& screen) { changed.push_back(screen); });
    EXPECT_EQ(Manager::eStateNone, manager.resolved(kScreen).state);

    manager.setPreferences(Settings::eMonitorProfileModeChooseFile, path);
    const Manager::Resolved first = manager.resolved(kScreen);
    ASSERT_EQ(Manager::eStateReady, first.state);
    ASSERT_TRUE(bool(first.tail));
    EXPECT_EQ(Manager::eSourceFile, first.source);
    EXPECT_EQ(path, first.origin);
    EXPECT_TRUE(changed.contains(kScreen));
    EXPECT_TRUE(QFileInfo::exists(QDir(cache.filePath(QString::fromLatin1("MonitorProfiles"))).filePath(first.profile->sha256Hex() + QString::fromLatin1(".icc"))));
    EXPECT_FALSE(first.statusText(kDisplay).isEmpty());
    EXPECT_FALSE(first.toolTip().isEmpty());

    ASSERT_TRUE(writeFile(path, IccTestProfiles::monitorWithDescription(40)));
    changed.clear();
    manager.setPreferences(Settings::eMonitorProfileModeChooseFile, path);
    EXPECT_EQ(first.tailKey(), manager.resolved(kScreen).tailKey());
    EXPECT_TRUE(changed.isEmpty());

    manager.reload();
    const Manager::Resolved second = manager.resolved(kScreen);
    ASSERT_EQ(Manager::eStateReady, second.state);
    EXPECT_NE(first.tailKey(), second.tailKey());
    EXPECT_NE(first.profile->sha256(), second.profile->sha256());
    EXPECT_TRUE(changed.contains(kScreen));
}

// A matrix profile becomes a tail through OpenColorIO's own ICC reader, not through a cube: what the
// viewer then shows must still be the display's value converted to the monitor as lcms2 converts it.
TEST(MonitorProfileManager, AMatrixFileTailMatchesADirectIccConversion)
{
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    const QString path = cache.filePath(QString::fromLatin1("chosen.icc"));
    ASSERT_TRUE(writeFile(path, IccTestProfiles::monitorRgb()));
    IccBakeService bake;
    Manager manager(isolatedOptions(cache, &bake));
    manager.setPreferences(Settings::eMonitorProfileModeChooseFile, path);
    const Manager::Resolved resolved = manager.resolved(kScreen);
    ASSERT_EQ(Manager::eStateReady, resolved.state);
    ASSERT_TRUE(bool(resolved.tail));
    ASSERT_EQ(IccProfile::eKindMatrix, resolved.profile->kind());

    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load("ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5", std::string(), &error)) << error;
    const std::string display = kDisplay.toStdString();
    const std::string view = "Un-tone-mapped";
    const ProjectColorManagement::DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", display, view, std::string(), &error);
    ASSERT_TRUE(plain && plain->cpu) << error;
    const ProjectColorManagement::DisplayProcessorPtr tailed = cm.getDisplayProcessor("ACEScg", display, view, std::string(), resolved.tail, &error);
    ASSERT_TRUE(tailed && tailed->cpu) << error;
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(tailed->tailKey == resolved.tail->key());

    std::vector<float> scene;
    for (int i = 0; i <= 20; ++i) {
        const float v = 0.05f * i;
        const float pixels[8] = { v, v, v, 1.f, 0.4f * v + 0.2f, 0.3f, 0.5f - 0.4f * v, 1.f };
        scene.insert(scene.end(), pixels, pixels + 8);
    }
    const long width = static_cast<long>(scene.size() / 4);
    std::vector<float> shown = scene;
    OCIO_NAMESPACE::PackedImageDesc shownImage(shown.data(), width, 1, 4);
    plain->cpu->apply(shownImage);
    std::vector<float> exact = scene;
    OCIO_NAMESPACE::PackedImageDesc exactImage(exact.data(), width, 1, 4);
    tailed->cpu->apply(exactImage);

    IccTransform::Step step;
    step.profile = resolved.profile;
    QString iccError;
    const IccTransform::Ptr direct = IccTransform::toMonitor(IccProfile::builtin(IccProfile::eBuiltinSRGB), step, &iccError);
    ASSERT_TRUE(direct != nullptr) << iccError.toStdString();
    float worst = 0.f;
    float moved = 0.f;
    for (std::size_t i = 0; i < shown.size(); i += 4) {
        float rgb[3];
        for (int c = 0; c < 3; ++c) {
            rgb[c] = std::min(std::max(shown[i + c], 0.f), 1.f);
        }
        direct->apply(rgb, rgb, 1);
        for (int c = 0; c < 3; ++c) {
            worst = std::max(worst, std::abs(rgb[c] - exact[i + c]));
            moved = std::max(moved, std::abs(shown[i + c] - exact[i + c]));
        }
    }
    EXPECT_LT(worst, 0.01f);
    // Otherwise the check above could not tell the monitor, or its inverse, from its absence.
    EXPECT_GT(moved, 0.02f);
}

TEST(MonitorProfileManager, AMissingFileWarnsAndAppliesNothing)
{
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    IccBakeService bake;
    Manager manager(isolatedOptions(cache, &bake));
    manager.setPreferences(Settings::eMonitorProfileModeChooseFile, cache.filePath(QString::fromLatin1("missing.icc")));

    const Manager::Resolved& resolved = manager.resolved(kScreen);
    EXPECT_EQ(Manager::eStateNone, resolved.state);
    EXPECT_FALSE(bool(resolved.tail));
    ASSERT_EQ(1, resolved.warnings.size());
    EXPECT_TRUE(resolved.toolTip().contains(resolved.warnings.front()));
}

TEST(MonitorProfileManager, ALutFileIsPreparedThenReady)
{
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    const QString path = cache.filePath(QString::fromLatin1("lut.icc"));
    ASSERT_TRUE(writeFile(path, IccTestProfiles::displayLutVersion2()));

    IccBakeService bake;
    Manager manager(isolatedOptions(cache, &bake));
    EXPECT_EQ(Manager::eStateNone, manager.resolved(kScreen).state);

    manager.setPreferences(Settings::eMonitorProfileModeChooseFile, path);
    EXPECT_EQ(Manager::eStatePreparing, manager.resolved(kScreen).state);
    EXPECT_FALSE(bool(manager.resolved(kScreen).tail));
    EXPECT_TRUE(bool(manager.resolved(kScreen).profile));

    ASSERT_TRUE(spinUntil([&manager]() { return manager.resolved(kScreen).state != Manager::eStatePreparing; }, 30000));
    const Manager::Resolved& resolved = manager.resolved(kScreen);
    EXPECT_EQ(Manager::eStateReady, resolved.state);
    EXPECT_TRUE(bool(resolved.tail));
    EXPECT_TRUE(resolved.warnings.isEmpty());

    manager.setPreferences(Settings::eMonitorProfileModeNone, QString());
    EXPECT_EQ(Manager::eStateNone, manager.resolved(kScreen).state);
}
