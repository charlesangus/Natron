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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

CLANG_DIAG_OFF(deprecated)
#include <QByteArray>
#include <QSettings>
#include <QString>
CLANG_DIAG_ON(deprecated)

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/OrtLoader.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kAiKnobNames[] = { "aiEnabled", "aiDevice", "aiGpuIndex", "aiThreads", "aiOrtLibraryPath" };
const char* const kDeviceEnv = "NATRON_AI_DEVICE";

KnobPagePtr
findSettingsPage(const std::string& label)
{
    const KnobsVec& knobs = appPTR->getCurrentSettings()->getKnobs();
    for (const KnobIPtr& k : knobs) {
        KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(k);
        if (page && (page->getLabel() == label)) {
            return page;
        }
    }

    return KnobPagePtr();
}

// Puts NATRON_AI_DEVICE, the AI knobs and their saved values back as they were, however the test exits.
class AiSettingsRestorer {
public:
    AiSettingsRestorer()
        : _envWasSet(qEnvironmentVariableIsSet(kDeviceEnv))
        , _env(qgetenv(kDeviceEnv))
        , _saveSettings(appPTR->getCurrentSettings()->getSaveSettings())
    {
        qunsetenv(kDeviceEnv);
    }

    ~AiSettingsRestorer()
    {
        if (_envWasSet) {
            qputenv(kDeviceEnv, _env);
        } else {
            qunsetenv(kDeviceEnv);
        }
        SettingsPtr settings = appPTR->getCurrentSettings();
        {
            QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
            for (const char* name : kAiKnobNames) {
                saved.remove(QString::fromUtf8(name));
            }
        }
        settings->getKnobByNameAndType<KnobBool>("aiEnabled")->setValue(false);
        settings->getKnobByNameAndType<KnobChoice>("aiDevice")->setValue(0);
        settings->getKnobByNameAndType<KnobInt>("aiGpuIndex")->setValue(0);
        settings->getKnobByNameAndType<KnobInt>("aiThreads")->setValue(0);
        settings->getKnobByNameAndType<KnobPath>("aiOrtLibraryPath")->setValue(std::string());
        settings->setSaveSettings(_saveSettings);
    }

    AiSettingsRestorer(const AiSettingsRestorer&) = delete;
    AiSettingsRestorer& operator=(const AiSettingsRestorer&) = delete;

private:
    bool _envWasSet;
    QByteArray _env;
    bool _saveSettings;
};

} // namespace

TEST(AiSettings, AiPageHoldsTheAiKnobs)
{
    const KnobPagePtr page = findSettingsPage("AI");
    ASSERT_NE(page, nullptr) << "no Preferences page labelled \"AI\"";

    std::vector<std::string> children;
    for (const KnobIPtr& child : page->getChildren()) {
        children.push_back(child->getName());
    }
    const std::vector<std::string> expected { "aiEnabled", "aiDevice", "aiGpuIndex", "aiThreads", "aiOrtLibraryPath", "aiDetectedProviders", "aiDefaultModels" };
    EXPECT_EQ(expected, children);

    KnobStringPtr detected = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobString>("aiDetectedProviders");
    ASSERT_NE(detected, nullptr);
    EXPECT_TRUE(detected->isLabel());
    EXPECT_FALSE(detected->getIsPersistent());
}

TEST(AiSettings, DefaultsAreOffAutoAndZero)
{
    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();

    EXPECT_FALSE(settings->isAiEnabled());
    EXPECT_EQ(eAiDeviceAuto, settings->getAiDevice());
    EXPECT_EQ(0, settings->getAiGpuIndex());
    EXPECT_EQ(0, settings->getAiThreads());
    EXPECT_EQ(std::string(), settings->getAiOrtLibraryPath());

    KnobChoicePtr device = settings->getKnobByNameAndType<KnobChoice>("aiDevice");
    ASSERT_NE(device, nullptr);
    std::vector<std::string> ids;
    for (const ChoiceOption& entry : device->getEntries_mt_safe()) {
        ids.push_back(entry.id);
    }
    const std::vector<std::string> expected { "auto", "cpu", "cuda", "migraphx", "rocm", "vulkan" };
    EXPECT_EQ(expected, ids);
}

TEST(AiSettings, DisabledAiLoadsNothingAndSaysSo)
{
    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();

    ASSERT_FALSE(settings->isAiEnabled());
    const std::shared_ptr<const InferenceBackend> backend = InferenceBackend::process();
    EXPECT_FALSE(backend->available());
    EXPECT_EQ(std::string(), backend->name());
    EXPECT_TRUE(backend->detectedProviders().empty());

    settings->refreshAiDetectedProviders();
    EXPECT_EQ(std::string(InferenceBackend::disabledReason()), settings->getKnobByNameAndType<KnobString>("aiDetectedProviders")->getValue());
}

TEST(AiSettings, EnabledAiListsEveryProviderTheLibraryReports)
{
    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();
    const std::shared_ptr<const OrtLoader>& ort = AiTest::loader();
    ASSERT_TRUE(ort->available()) << ort->unavailableReason();

    settings->getKnobByNameAndType<KnobPath>("aiOrtLibraryPath")->setValue(AiTest::ortDir());
    settings->getKnobByNameAndType<KnobBool>("aiEnabled")->setValue(true);
    const std::shared_ptr<const InferenceBackend> backend = InferenceBackend::process();
    ASSERT_TRUE(backend->available()) << backend->unavailableReason();
    EXPECT_EQ(ort->providers(), backend->detectedProviders());

    std::string expected = "ONNX Runtime " + ort->versionString() + ": ";
    for (std::size_t i = 0; i < ort->providers().size(); ++i) {
        expected += (i == 0 ? "" : ", ") + ort->providers()[i];
    }
    const std::shared_ptr<const InferenceBackend> ncnn = InferenceBackend::ncnn();
    ASSERT_TRUE(ncnn->available()) << ncnn->unavailableReason();
    expected += "\n" + ncnn->name() + ": ";
    const std::vector<std::string> ncnnProviders = ncnn->detectedProviders();
    for (std::size_t i = 0; i < ncnnProviders.size(); ++i) {
        expected += (i == 0 ? "" : ", ") + ncnnProviders[i];
    }
    const std::shared_ptr<const InferenceBackend> openvino = InferenceBackend::openvino();
    ASSERT_TRUE(openvino->available()) << openvino->unavailableReason();
    expected += "\n" + openvino->name() + ": ";
    const std::vector<std::string> openvinoProviders = openvino->detectedProviders();
    for (std::size_t i = 0; i < openvinoProviders.size(); ++i) {
        expected += (i == 0 ? "" : ", ") + openvinoProviders[i];
    }
    settings->refreshAiDetectedProviders();
    EXPECT_EQ(expected, settings->getKnobByNameAndType<KnobString>("aiDetectedProviders")->getValue());
}

TEST(AiSettings, DisabledAiMakesTheBackendUnavailable)
{
    AiSettingsRestorer restore;

    ASSERT_FALSE(appPTR->getCurrentSettings()->isAiEnabled());
    const std::shared_ptr<const InferenceBackend> backend = InferenceBackend::process();
    ASSERT_TRUE(backend != nullptr);
    EXPECT_FALSE(backend->available());
    EXPECT_EQ(std::string(InferenceBackend::disabledReason()), backend->unavailableReason());
    EXPECT_TRUE(backend->devices().empty());
    try {
        InferenceSession::open("no-such-model.onnx", AiSessionOptions());
        FAIL() << "open() succeeded with AI disabled";
    } catch (const AiError& e) {
        EXPECT_EQ(std::string(InferenceBackend::disabledReason()), e.what());
    }
}

TEST(AiSettings, EnvironmentOverridesTheDeviceChoice)
{
    EXPECT_EQ(eAiDeviceCuda, Settings::resolveAiDevice(eAiDeviceAuto, "cuda"));
    EXPECT_EQ(eAiDeviceMigraphx, Settings::resolveAiDevice(eAiDeviceCpu, "MIGraphX"));
    EXPECT_EQ(eAiDeviceAuto, Settings::resolveAiDevice(eAiDeviceRocm, "auto"));
    EXPECT_EQ(eAiDeviceAuto, Settings::resolveAiDevice(eAiDeviceAuto, "OPENVINO"));
    EXPECT_EQ(eAiDeviceAuto, Settings::resolveAiDevice(eAiDeviceAuto, "openvino"));
    EXPECT_EQ(eAiDeviceRocm, Settings::resolveAiDevice(eAiDeviceRocm, nullptr));
    // A value that names no entry leaves the setting in force.
    EXPECT_EQ(eAiDeviceCpu, Settings::resolveAiDevice(eAiDeviceCpu, "tensorrt"));
    EXPECT_EQ(eAiDeviceCpu, Settings::resolveAiDevice(eAiDeviceCpu, ""));

    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();
    settings->getKnobByNameAndType<KnobChoice>("aiDevice")->setValue((int)eAiDeviceCuda);
    EXPECT_EQ(eAiDeviceCuda, settings->getAiDevice());
    qputenv(kDeviceEnv, QByteArray("cpu"));
    EXPECT_EQ(eAiDeviceCpu, settings->getAiDevice());
    qputenv(kDeviceEnv, QByteArray("bogus"));
    EXPECT_EQ(eAiDeviceCuda, settings->getAiDevice());
}

TEST(AiSettings, AnOpenvinoDeviceReadsAsAuto)
{
    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr device = settings->getKnobByNameAndType<KnobChoice>("aiDevice");
    ASSERT_NE(device, nullptr);

    {
        QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
        saved.setValue(QString::fromUtf8("aiDevice"), QString::fromUtf8("openvino"));
    }
    device->setValue((int)eAiDeviceAuto);
    settings->restoreKnobsFromSettings(std::vector<KnobI*> { device.get() });
    EXPECT_EQ(eAiDeviceAuto, settings->getAiDevice());

    qputenv(kDeviceEnv, QByteArray("openvino"));
    EXPECT_EQ(eAiDeviceAuto, settings->getAiDevice());
}

TEST(AiSettings, ValuesSurviveASaveAndRestore)
{
    AiSettingsRestorer restore;
    SettingsPtr settings = appPTR->getCurrentSettings();
    settings->setSaveSettings(true);

    KnobBoolPtr enabled = settings->getKnobByNameAndType<KnobBool>("aiEnabled");
    KnobChoicePtr device = settings->getKnobByNameAndType<KnobChoice>("aiDevice");
    KnobIntPtr gpuIndex = settings->getKnobByNameAndType<KnobInt>("aiGpuIndex");
    KnobIntPtr threads = settings->getKnobByNameAndType<KnobInt>("aiThreads");
    KnobPathPtr libraryPath = settings->getKnobByNameAndType<KnobPath>("aiOrtLibraryPath");
    ASSERT_NE(enabled, nullptr);
    ASSERT_NE(device, nullptr);
    ASSERT_NE(gpuIndex, nullptr);
    ASSERT_NE(threads, nullptr);
    ASSERT_NE(libraryPath, nullptr);
    const std::vector<KnobI*> knobs { enabled.get(), device.get(), gpuIndex.get(), threads.get(), libraryPath.get() };

    // A library path that does not exist, so enabling AI here loads nothing.
    const std::string bogus = "/nonexistent/natron-ai-settings-test/onnxruntime";
    libraryPath->setValue(bogus);
    enabled->setValue(true);
    device->setValue((int)eAiDeviceMigraphx);
    gpuIndex->setValue(2);
    threads->setValue(6);
    settings->saveSettings(knobs, false, false);
    {
        QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
        EXPECT_EQ(QString::fromUtf8("migraphx"), saved.value(QString::fromUtf8("aiDevice")).toString()) << "choices save by id";
    }

    enabled->setValue(false);
    device->setValue(0);
    gpuIndex->setValue(0);
    threads->setValue(0);
    libraryPath->setValue(std::string());
    settings->restoreKnobsFromSettings(knobs);

    EXPECT_TRUE(settings->isAiEnabled());
    EXPECT_EQ(eAiDeviceMigraphx, settings->getAiDevice());
    EXPECT_EQ(2, settings->getAiGpuIndex());
    EXPECT_EQ(6, settings->getAiThreads());
    EXPECT_EQ(bogus, settings->getAiOrtLibraryPath());
}
