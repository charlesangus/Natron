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

#include "Settings.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <stdexcept>

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QSettings>
#include <QTextStream>
#include <QThread>
#include <QThreadPool>

#ifdef WINDOWS
#include <tchar.h>
#endif

#include <OpenColorIO/OpenColorIO.h>

#include "Global/StrUtils.h"

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/AssetGalleryScan.h"
#include "Engine/CacheRetention.h"
#include "Engine/ContentHasher.h"
#include "Engine/GpuDeviceList.h"
#include "Engine/KnobFactory.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/MemoryInfo.h" // getSystemTotalRAM, isApplication32Bits, printAsRAM
#include "Engine/Node.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Raw/RawDemosaic.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/OSGLContext.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Photo/PhotoTemplates.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/StandardPaths.h"
#include "Engine/Utils.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/GuiDefines.h"

#ifdef WINDOWS
#include <ofxhPluginCache.h>
#endif

// The three versions in this name are independent and do not increment together:
// v4.0.0 is the colorspace set, aces-v2.0 the ACES spec, ocio-v2.5 the library.
#define NATRON_DEFAULT_OCIO_CONFIG_NAME "ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5"

#define NATRON_OCIO_BUILTIN_CONFIG_PREFIX "ocio://"

#define NATRON_CUSTOM_OCIO_CONFIG_NAME "Custom config"

#define NATRON_OCIO_ENV_IS_PREFERENCE_VAR_NAME "NATRON_OCIO_ENV_IS_PREFERENCE"

#define NATRON_CUSTOM_HOST_NAME_ENTRY "Custom..."

#define kGpuDeviceAutoID "auto"

NATRON_NAMESPACE_ENTER

Settings::Settings()
    : KnobHolder(AppInstancePtr()) // < Settings are process wide and do not belong to a single AppInstance
    , _restoringSettings(false)
{
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

QMutex ocioEnvOverrideMutex;
bool ocioEnvOverrideCaptured = false;
std::string ocioEnvOverride;

void
captureOCIOEnvOverride(bool force)
{
    QMutexLocker k(&ocioEnvOverrideMutex);

    if (ocioEnvOverrideCaptured && !force) {
        return;
    }
    ocioEnvOverrideCaptured = true;
    // A parent Natron exports its preference into OCIO for plug-ins and OIIO; the marker tells
    // the child processes that inherit it that this is no user override.
    if (qgetenv(NATRON_OCIO_ENV_IS_PREFERENCE_VAR_NAME) == QByteArray("1")) {
        ocioEnvOverride.clear();
    } else {
        ocioEnvOverride = QFile::decodeName(qgetenv(NATRON_OCIO_ENV_VAR_NAME)).toStdString();
    }
}

QString
ocioEnvOverrideToolTip(const std::string& value)
{
    return Settings::tr("Overridden by the OCIO environment variable (%1)").arg(QString::fromUtf8(value.c_str()));
}

QString
ocioConfigPreferenceToolTip()
{
    return Settings::tr("The OpenColorIO config new projects start with. Each project then keeps its own config, "
                        "set on the Color page of the project settings. "
                        "When \"%1\" is selected, the \"Default OCIO Custom Config File\" parameter is used. "
                        "The %2 environment variable, when set, overrides the config of every project.")
        .arg(QString::fromUtf8(NATRON_CUSTOM_OCIO_CONFIG_NAME))
        .arg(QString::fromUtf8(NATRON_OCIO_ENV_VAR_NAME));
}

QString
customOcioConfigFilePreferenceToolTip()
{
    return Settings::tr("The OpenColorIO config file (config.ocio) new projects start with when \"%1\" "
                        "is selected as the default OpenColorIO config.")
        .arg(QString::fromUtf8(NATRON_CUSTOM_OCIO_CONFIG_NAME));
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

static bool
isBuiltinOcioConfig(const QString& config)
{
    return config.startsWith(QString::fromUtf8(NATRON_OCIO_BUILTIN_CONFIG_PREFIX));
}

static bool
loadBuiltinOcioConfig(const QString& config,
                      QString* error)
{
    try {
        OCIO_NAMESPACE::ConstConfigRcPtr ocioConfig = OCIO_NAMESPACE::Config::CreateFromFile(config.toStdString().c_str());
        if (!ocioConfig) {
            *error = Settings::tr("OpenColorIO returned no configuration.");

            return false;
        }
    } catch (const std::exception& e) {
        *error = QString::fromUtf8(e.what());

        return false;
    } catch (...) {
        *error = Settings::tr("Unknown OpenColorIO error.");

        return false;
    }

    return true;
}

void
Settings::initializeKnobs()
{
    initializeKnobsGeneral();
    initializeKnobsThreading();
    initializeKnobsRendering();
    initializeKnobsGPU();
    initializeKnobsAi();
    initializeKnobsProjectSetup();
    initializeKnobsDocumentation();
    initializeKnobsUserInterface();
    initializeKnobsColorManagement();
    initializeKnobsCaching();
    initializeKnobsViewers();
    initializeKnobsNodeGraph();
    initializeKnobsPlugins();
    initializeKnobsPython();
    initializeKnobsAppearance();
    initializeKnobsGuiColors();
    initializeKnobsCurveEditorColors();
    initializeKnobsDopeSheetColors();
    initializeKnobsNodeGraphColors();
    initializeKnobsScriptEditorColors();

    setDefaultValues();
}

void
Settings::initializeKnobsGeneral()
{
    _generalTab = AppManager::createKnob<KnobPage>( this, tr("General") );

    _saveSettings = AppManager::createKnob<KnobBool>(this, tr("Save Settings"));
    _saveSettings->setName("saveSettings");
    _saveSettings->setDefaultValue(true);
    _saveSettings->setSecretByDefault(true);
    _generalTab->addKnob(_saveSettings);

    _checkForUpdates = AppManager::createKnob<KnobBool>(this, tr("Check For Updates"));
    _checkForUpdates->setName("checkForUpdates");
    _checkForUpdates->setHintToolTip( tr("When checked, %1 will check for new updates on start-up of the application.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _generalTab->addKnob(_checkForUpdates);

    _autoSaveDelay = AppManager::createKnob<KnobInt>(this, tr("Auto Save Delay"));
    _autoSaveDelay->setName("autoSaveDelay");
    _autoSaveDelay->disableSlider();
    _autoSaveDelay->setMinimum(0);
    _autoSaveDelay->setMaximum(60);
    _autoSaveDelay->setHintToolTip( tr("The number of seconds after an event that %1 should wait before "
                                       " auto-saving. Note that if a render is in progress, %1 will "
                                       " wait until it is done to actually auto-save.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _generalTab->addKnob(_autoSaveDelay);

    _autoSaveUnSavedProjects = AppManager::createKnob<KnobBool>(this, tr("Enable Auto Save For Unsaved Projects"));
    _autoSaveUnSavedProjects->setName("enableAutoSaveForUnsavedProjects");
    _autoSaveUnSavedProjects->setHintToolTip( tr("When activated %1 will auto-save projects that have never been "
                                                 "saved and will prompt you on startup if an auto-save of that unsaved project was found. "
                                                 "Disabling this will no longer save un-saved project.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _generalTab->addKnob(_autoSaveUnSavedProjects);

    _saveVersions = AppManager::createKnob<KnobInt>(this, tr("Save Versions"));
    _saveVersions->setName("saveVersions");
    _saveVersions->disableSlider();
    _saveVersions->setMinimum(0);
    _saveVersions->setMaximum(32);
    _saveVersions->setHintToolTip(tr("Number of versions created (for backup) when saving newer versions of a file.\n"
                                     "This option keeps saved versions of your file in the same directory, adding "
                                     ".~1~, .~2~, etc., with the number increasing to the number of versions you specify.\n"
                                     "Older files will be named with a higher number. E.g. with the default setting of 2, "
                                     "you will have three versions of your file: *.ntpz (last saved), *.ntpz.~1~ (second "
                                     "last saved), *.~2~ (third last saved)."));
    _generalTab->addKnob(_saveVersions);

    _hostName = AppManager::createKnob<KnobChoice>(this, tr("Plugin Host Name"));
    _hostName->setName("pluginHostName");
    _hostName->setHintToolTip( tr("%1 will appear with the name of the selected application to the OpenFX plug-ins. "
                                  "Changing it to the name of another application can help loading plugins which "
                                  "restrict their usage to specific OpenFX host(s). "
                                  "If a Host is not listed here, use the \"Custom\" entry to enter a custom host name. Changing this requires "
                                  "a restart of the application and requires clearing "
                                  "the OpenFX plugins cache from the Cache menu.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _knownHostNames.clear();
    std::vector<ChoiceOption> visibleHostEntries;
    assert(visibleHostEntries.size() == (int)eKnownHostNameNatron);
    visibleHostEntries.push_back(ChoiceOption(NATRON_ORGANIZATION_DOMAIN_TOPLEVEL "." NATRON_ORGANIZATION_DOMAIN_SUB "." NATRON_APPLICATION_NAME, NATRON_APPLICATION_NAME, ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameNuke);
    visibleHostEntries.push_back(ChoiceOption("uk.co.thefoundry.nuke", "Nuke", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameFusion);
    visibleHostEntries.push_back(ChoiceOption("com.eyeonline.Fusion", "Fusion", "")); // or com.blackmagicdesign.Fusion
    assert(visibleHostEntries.size() == (int)eKnownHostNameCatalyst);
    visibleHostEntries.push_back(ChoiceOption("com.sony.Catalyst.Edit", "Sony Catalyst Edit", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameVegas);
    visibleHostEntries.push_back(ChoiceOption("com.sonycreativesoftware.vegas", "Sony Vegas", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameToxik);
    visibleHostEntries.push_back(ChoiceOption("Autodesk Toxik", "Toxik", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameScratch);
    visibleHostEntries.push_back(ChoiceOption("Assimilator", "Scratch", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameDustBuster);
    visibleHostEntries.push_back(ChoiceOption("Dustbuster", "DustBuster", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameResolve);
    visibleHostEntries.push_back(ChoiceOption("DaVinciResolve", "Da Vinci Resolve", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameResolveLite);
    visibleHostEntries.push_back(ChoiceOption("DaVinciResolveLite", "Da Vinci Resolve Lite", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameMistika);
    visibleHostEntries.push_back(ChoiceOption("Mistika", "SGO Mistika", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNamePablo);
    visibleHostEntries.push_back(ChoiceOption("com.quantel.genq", "Quantel Pablo Rio", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameMotionStudio);
    visibleHostEntries.push_back(ChoiceOption("com.idtvision.MotionStudio", "IDT Motion Studio", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameShake);
    visibleHostEntries.push_back(ChoiceOption("com.apple.shake", "Shake", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameBaselight);
    visibleHostEntries.push_back(ChoiceOption("Baselight", "Baselight", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameFrameCycler);
    visibleHostEntries.push_back(ChoiceOption("IRIDAS Framecycler", "FrameCycler", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameNucoda);
    visibleHostEntries.push_back(ChoiceOption("Nucoda", "Nucoda Film Master", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameAvidDS);
    visibleHostEntries.push_back(ChoiceOption("DS OFX HOST", "Avid DS", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameDX);
    visibleHostEntries.push_back(ChoiceOption("com.chinadigitalvideo.dx", "China Digital Video DX", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameTitlerPro);
    visibleHostEntries.push_back(ChoiceOption("com.newblue.titlerpro", "NewBlueFX Titler Pro", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameNewBlueOFXBridge);
    visibleHostEntries.push_back(ChoiceOption("com.newblue.ofxbridge", "NewBlueFX OFX Bridge", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameRamen);
    visibleHostEntries.push_back(ChoiceOption("Ramen", "Ramen", ""));
    assert(visibleHostEntries.size() == (int)eKnownHostNameTuttleOfx);
    visibleHostEntries.push_back(ChoiceOption("TuttleOfx", "TuttleOFX", ""));

    _knownHostNames = visibleHostEntries;

    visibleHostEntries.push_back(ChoiceOption(NATRON_CUSTOM_HOST_NAME_ENTRY, "Custom host name", ""));

    _hostName->populateChoices(visibleHostEntries);
    _hostName->setAddNewLine(false);
    _generalTab->addKnob(_hostName);

    _customHostName = AppManager::createKnob<KnobString>(this, tr("Custom Host Name"));
    _customHostName->setName("customHostName");
    _customHostName->setHintToolTip( tr("This is the name of the OpenFX host (application) as it appears to the OpenFX plugins. "
                                        "Changing it to the name of another application can help loading some plugins which "
                                        "restrict their usage to specific OpenFX hosts. You should leave "
                                        "this to its default value, unless a specific plugin refuses to load or run. "
                                        "Changing this takes effect upon the next application launch, and requires clearing "
                                        "the OpenFX plugins cache from the Cache menu. "
                                        "The default host name is: \n%1").arg( QString::fromUtf8(NATRON_ORGANIZATION_DOMAIN_TOPLEVEL "." NATRON_ORGANIZATION_DOMAIN_SUB "." NATRON_APPLICATION_NAME) ) );
    _customHostName->setSecretByDefault(true);
    _generalTab->addKnob(_customHostName);
} // Settings::initializeKnobsGeneral

void
Settings::initializeKnobsThreading()
{
    _threadingPage = AppManager::createKnob<KnobPage>( this, tr("Threading") );

    _numberOfThreads = AppManager::createKnob<KnobInt>(this, tr("Render Threads"));
    _numberOfThreads->setName("renderThreads");

    QString numberOfThreadsToolTip = tr("Controls how many threads %1 should use to render. \n"
                                        "-1: Disable multithreading totally (useful for debugging) \n"
                                        "0: Guess the thread count from the number of cores and the available memory (min(num_cores,memory/3.5Gb)). The ideal threads count for this hardware is %2.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ).arg( QThread::idealThreadCount() );
    _numberOfThreads->setHintToolTip( numberOfThreadsToolTip.toStdString() );
    _numberOfThreads->disableSlider();
    _numberOfThreads->setMinimum(-1);
    _numberOfThreads->setDisplayMinimum(-1);
    _threadingPage->addKnob(_numberOfThreads);

    _numberOfParallelRenders = AppManager::createKnob<KnobInt>(this, tr("Parallel Renders"));
    _numberOfParallelRenders->setHintToolTip( tr("Controls the number of parallel frame that will be rendered at the same time by the renderer. "
                                                 "A value of 0 indicate that %1 should automatically determine "
                                                 "the best number of parallel renders to launch given your CPU activity. "
                                                 "Setting a value different than 0 should be done only if you know what you're doing and can lead "
                                                 "in some situations to worse performances. Overall to get the best performances you should have your "
                                                 "CPU at 100% activity without idle times.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _numberOfParallelRenders->setName("parallelRenders");
    _numberOfParallelRenders->setMinimum(0);
    _numberOfParallelRenders->disableSlider();
    _threadingPage->addKnob(_numberOfParallelRenders);

    _useThreadPool = AppManager::createKnob<KnobBool>(this, tr("Use Thread Pool"));
    _useThreadPool->setName("useThreadPool");
    _useThreadPool->setHintToolTip( tr("When checked, all effects will use a global thread-pool to do their processing instead of launching "
                                       "their own threads. "
                                       "This suppresses the overhead created by the operating system creating new threads on demand for "
                                       "each rendering of a special effect. As a result of this, the rendering might be faster on systems "
                                       "with a lot of cores (>= 8). \n"
                                       "WARNING: This is known not to work when using The Foundry's Furnace plug-ins (and potentially "
                                       "some other plug-ins that the dev team hasn't not tested against it). When using these plug-ins, "
                                       "make sure to uncheck this option first otherwise it will crash %1.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _threadingPage->addKnob(_useThreadPool);

    _nThreadsPerEffect = AppManager::createKnob<KnobInt>(this, tr("Threads Per Effect"));
    _nThreadsPerEffect->setName("threadsPerEffect");
    _nThreadsPerEffect->setHintToolTip( tr("Controls how many threads a specific effect can use at most to do its processing. "
                                           "A high value will allow 1 effect to spawn lots of thread and might not be efficient because "
                                           "the time spent to launch all the threads might exceed the time spent actually processing. "
                                           "By default (0) the renderer applies an heuristic to determine what's the best number of threads "
                                           "for an effect.") );

    _nThreadsPerEffect->setMinimum(0);
    _nThreadsPerEffect->disableSlider();
    _threadingPage->addKnob(_nThreadsPerEffect);

    _queueRenders = AppManager::createKnob<KnobBool>(this, tr("Queue Renders"));
    _queueRenders->setHintToolTip( tr("When checked, renders will be queued in the Progress Panel and will start only when all "
                                      "other prior tasks are done.") );
    _queueRenders->setName("queueRenders");
    _threadingPage->addKnob(_queueRenders);
} // Settings::initializeKnobsThreading

void
Settings::initializeKnobsRendering()
{
    _renderingPage = AppManager::createKnob<KnobPage>( this, tr("Rendering") );

    _pluginUseImageCopyForSource = AppManager::createKnob<KnobBool>(this, tr("Copy Input Image"));
    _pluginUseImageCopyForSource->setName("copyInputImage");
    _pluginUseImageCopyForSource->setHintToolTip( tr("If checked, when before rendering any node, %1 will copy "
                                                     "the input image to a local temporary image. This is to work-around some plug-ins "
                                                     "that write to the source image, thus modifying the output of the node upstream in "
                                                     "the cache. This is a known bug of an old version of RevisionFX REMap for instance. "
                                                     "By default, this parameter should be leaved unchecked, as this will require an extra "
                                                     "image allocation and copy before rendering any plug-in.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _renderingPage->addKnob(_pluginUseImageCopyForSource);

    _activateRGBSupport = AppManager::createKnob<KnobBool>(this, tr("RGB Support"));
    _activateRGBSupport->setHintToolTip( tr("When checked %1 is able to process images with only RGB components "
                                            "(support for images with RGBA and Alpha components is always enabled). "
                                            "Un-checking this option may prevent plugins that do not well support RGB components from crashing %1. "
                                            "Changing this option requires a restart of the application.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _activateRGBSupport->setName("RGBSupport");
    _renderingPage->addKnob(_activateRGBSupport);

    _activateTransformConcatenationSupport = AppManager::createKnob<KnobBool>(this, tr("Transform Cat Support"));
    _activateTransformConcatenationSupport->setHintToolTip( tr("When checked %1 is able to concatenate transform effects "
                                                               "when they are chained in the compositing tree. This yields better results and faster "
                                                               "render times because the image is only filtered once instead of as many times as there are "
                                                               "transformations.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _activateTransformConcatenationSupport->setName("transformCatSupport");
    _renderingPage->addKnob(_activateTransformConcatenationSupport);
    _renderAffectingKnobs.push_back(_activateTransformConcatenationSupport);
}

void
Settings::initializeKnobsGPU()
{
    _gpuPage = AppManager::createKnob<KnobPage>(this, tr("GPU"));

    _gpuComputeMode = AppManager::createKnob<KnobChoice>(this, tr("GPU Compute Mode"));
    _gpuComputeMode->setName("GPUComputeMode");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("off",
                                       tr("Off").toStdString(),
                                       tr("Never use the GPU for compute.").toStdString()));
        assert(entries.size() == (int)eGpuComputeModeAuto);
        entries.push_back(ChoiceOption("auto",
                                       tr("Auto").toStdString(),
                                       tr("Use the GPU for compute when a suitable one is found.").toStdString()));
        _gpuComputeMode->populateChoices(entries);
    }
    _gpuComputeMode->setHintToolTip(tr("Whether the GPU is used for compute. Auto uses a hardware Vulkan device when one is found and "
                                       "never a software one. The NATRON_GPU environment variable (off, auto or force) takes precedence "
                                       "over this setting; force also accepts software devices. Changing this takes effect upon the next application launch."));
    _gpuPage->addKnob(_gpuComputeMode);

    _gpuDevice = AppManager::createKnob<KnobChoice>(this, tr("GPU Device"));
    _gpuDevice->setName("GPUDevice");
    _gpuDevice->setHintToolTip(tr("The Vulkan device used for compute, and the device whose OpenGL renderer is used for GPU rendering. "
                                  "Automatic lets %1 choose. Changing this takes effect upon the next application launch.")
                                   .arg(QString::fromUtf8(NATRON_APPLICATION_NAME)));
    populateGpuDevices(std::vector<GpuDeviceSummary>());
    _gpuPage->addKnob(_gpuDevice);

    _gpuMemoryBudgetMB = AppManager::createKnob<KnobInt>(this, tr("GPU Memory Budget MB"));
    _gpuMemoryBudgetMB->setName("GPUMemoryBudgetMB");
    _gpuMemoryBudgetMB->setHintToolTip(tr("The most device memory, in megabytes, that compute may hold on the GPU. "
                                          "0 chooses automatically from what the device offers. Changing this takes effect upon the next application launch."));
    _gpuMemoryBudgetMB->setMinimum(0);
    _gpuMemoryBudgetMB->disableSlider();
    _gpuPage->addKnob(_gpuMemoryBudgetMB);

    _gpuTextureBudget = AppManager::createKnob<KnobInt>(this, tr("GPU Texture Budget"));
    _gpuTextureBudget->setName("GPUTextureBudget");
    _gpuTextureBudget->setHintToolTip(tr("How much GPU memory the textures of the 3D viewers and renders may take together. "
                                         "A texture that does not fit is not loaded, and its material uses the texture's fallback value.\n"
                                         "0 is automatic: textures load while the graphics card keeps a sixteenth of its memory free, and never more than 1024 MB, "
                                         "whatever else takes up the rest. "
                                         "Where the driver does not tell how much is free, the textures are kept within half the card's memory. "
                                         "A software renderer gets 512 MB.\n"
                                         "Any other value is a fixed budget in megabytes for the textures alone: it does not look at what else is on the card.\n"
                                         "Changing this applies to the textures loaded from then on."));
    _gpuTextureBudget->setMinimum(0);
    _gpuTextureBudget->disableSlider();
    _gpuPage->addKnob(_gpuTextureBudget);

    _gpuStatus = AppManager::createKnob<KnobString>(this, tr("GPU Status"));
    _gpuStatus->setName("GPUStatus");
    _gpuStatus->setHintToolTip(tr("The OpenGL renderer chosen at launch for GPU rendering, or why GPU rendering is disabled. "
                                  "It reflects the settings above as they were at launch; a change to them takes effect upon the next application launch."));
    _gpuStatus->setIsPersistent(false);
    _gpuStatus->setAsLabel();
    _gpuPage->addKnob(_gpuStatus);
}

static const char*
gpuDeviceTypeLabel(GpuDeviceType type)
{
    switch (type) {
    case GpuDeviceType::Discrete:
        return "discrete";
    case GpuDeviceType::Integrated:
        return "integrated";
    case GpuDeviceType::Virtual:
        return "virtual";
    case GpuDeviceType::Cpu:
        return "CPU";
    case GpuDeviceType::Other:
        break;
    }

    return "other";
}

void
Settings::populateGpuDevices(const std::vector<GpuDeviceSummary>& devices)
{
    std::vector<ChoiceOption> entries;
    entries.push_back(ChoiceOption(kGpuDeviceAutoID,
                                   tr("Automatic").toStdString(),
                                   tr("Let %1 choose the device.").arg(QString::fromUtf8(NATRON_APPLICATION_NAME)).toStdString()));
    for (const GpuDeviceSummary& d : devices) {
        entries.push_back(ChoiceOption(uuidHex(d.uuid),
                                       d.name + " (" + gpuDeviceTypeLabel(d.type) + ")",
                                       std::string()));
    }
    _gpuDevice->populateChoices(entries);
}

void
Settings::setGpuStatus(const std::string& status)
{
    _gpuStatus->setValue(status);
}

namespace {
// Indexed by AiDeviceEnum.
const char* const kAiDeviceIDs[] = { "auto", "cpu", "vulkan" };
}

void
Settings::initializeKnobsAi()
{
    _aiPage = AppManager::createKnob<KnobPage>(this, tr("AI"));
    _aiPage->setName("AI");

    _aiEnabled = AppManager::createKnob<KnobBool>(this, tr("AI Enabled"));
    _aiEnabled->setName("AIEnabled");
    _aiEnabled->setHintToolTip(tr("Whether the AI nodes may run. While this is off, no inference engine is loaded and the AI "
                                  "nodes report that AI is disabled in Preferences."));
    _aiPage->addKnob(_aiEnabled);

    _aiDevice = AppManager::createKnob<KnobChoice>(this, tr("AI Device"));
    _aiDevice->setName("AIDevice");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption(kAiDeviceIDs[eAiDeviceAuto], tr("Auto").toStdString(),
                                       tr("A model that comes in the ncnn format runs with ncnn and Vulkan on the GPU %1 computes "
                                          "on, unless that is a software device such as lavapipe or GPU compute is off. Every other "
                                          "model, and every model without such a GPU, runs on the CPU with OpenVINO.")
                                           .arg(QString::fromUtf8(NATRON_APPLICATION_NAME))
                                           .toStdString()));
        entries.push_back(ChoiceOption(kAiDeviceIDs[eAiDeviceCpu], tr("CPU").toStdString(),
                                       tr("Every model runs on the CPU with OpenVINO.").toStdString()));
        entries.push_back(ChoiceOption(kAiDeviceIDs[eAiDeviceVulkan], tr("Vulkan").toStdString(),
                                       tr("Any Vulkan GPU, software devices such as lavapipe included. A model in the ncnn format "
                                          "runs with ncnn on the GPU AI Gpu Index counts to; every other model runs on the CPU "
                                          "with OpenVINO.")
                                           .toStdString()));
        assert(entries.size() == sizeof(kAiDeviceIDs) / sizeof(kAiDeviceIDs[0]));
        _aiDevice->populateChoices(entries);
    }
    _aiDevice->setHintToolTip(tr("The device the AI nodes run on. A model in the ncnn format runs with ncnn and Vulkan when "
                                 "the choice finds a Vulkan GPU, and in the ONNX format on the CPU with OpenVINO otherwise. A "
                                 "model that fails to open with Vulkan, or runs out of GPU memory, runs on the CPU with "
                                 "OpenVINO. The NATRON_AI_DEVICE environment variable (auto, cpu or vulkan) takes precedence "
                                 "over this setting."));
    _aiPage->addKnob(_aiDevice);

    _aiGpuIndex = AppManager::createKnob<KnobInt>(this, tr("AI Gpu Index"));
    _aiGpuIndex->setName("AIGpuIndex");
    _aiGpuIndex->setHintToolTip(tr("The Vulkan device the AI nodes run on under Vulkan, counting every Vulkan device in the "
                                   "order of the GPU device menu. Auto ignores it."));
    _aiGpuIndex->setMinimum(0);
    _aiGpuIndex->disableSlider();
    _aiPage->addKnob(_aiGpuIndex);

    _aiThreads = AppManager::createKnob<KnobInt>(this, tr("AI Threads"));
    _aiThreads->setName("AIThreads");
    _aiThreads->setHintToolTip(tr("The number of CPU threads each inference on the CPU uses. 0 lets the inference engine "
                                  "choose."));
    _aiThreads->setMinimum(0);
    _aiThreads->disableSlider();
    _aiPage->addKnob(_aiThreads);

    _aiDetectedProviders = AppManager::createKnob<KnobString>(this, tr("AI Detected Providers"));
    _aiDetectedProviders->setName("AIDetectedProviders");
    _aiDetectedProviders->setHintToolTip(tr("ncnn and the devices it runs on, then OpenVINO and the devices it reports, or why "
                                            "each cannot run."));
    _aiDetectedProviders->setIsPersistent(false);
    _aiDetectedProviders->setAsLabel();
    _aiPage->addKnob(_aiDetectedProviders);

    // Edited from the AI Models page, as a JSON object from task name to model id.
    _aiDefaultModels = AppManager::createKnob<KnobString>(this, tr("AI Default Models"));
    _aiDefaultModels->setName("AIDefaultModels");
    _aiDefaultModels->setSecretByDefault(true);
    _aiPage->addKnob(_aiDefaultModels);
}

void
Settings::refreshAiDetectedProviders()
{
    std::string text;
    std::vector<std::string> lines;

    for (const std::shared_ptr<const InferenceBackend>& backend : { InferenceBackend::ncnn(), InferenceBackend::openvino() }) {
        std::string line;
        if (backend->available()) {
            line = backend->name() + ": ";
            const std::vector<std::string> providers = backend->detectedProviders();
            for (std::size_t i = 0; i < providers.size(); ++i) {
                line += (i == 0 ? "" : ", ") + providers[i];
            }
        } else {
            line = backend->unavailableReason();
        }
        // While AI is disabled every backend gives the same reason.
        if (std::find(lines.begin(), lines.end(), line) == lines.end()) {
            text += (text.empty() ? "" : "\n") + line;
            lines.push_back(line);
        }
    }
    // A Settings knob change invalidates every node's hash, so an unchanged line is not rewritten.
    if (_aiDetectedProviders->getValue() != text) {
        _aiDetectedProviders->setValue(text);
    }
}

void
Settings::refreshPhotoTemplates()
{
    populatePhotoTemplates(_photoDefaultTemplate->getActiveEntry().id);
}

void
Settings::populatePhotoTemplates(const std::string& keepId)
{
    std::vector<ChoiceOption> entries;
    entries.push_back(ChoiceOption(kPhotoBuiltinTemplateId,
                                   tr("Built-in Take").toStdString(),
                                   tr("Camera raw files get the Develop RAW chain and a bake Write; other images are read as they are.").toStdString()));
    bool kept = keepId.empty() || (keepId == kPhotoBuiltinTemplateId);
    for (const PhotoTemplate& t : listPhotoTemplates()) {
        entries.push_back(ChoiceOption(t.id, t.name, t.path));
        kept = kept || (t.id == keepId);
    }
    if (!kept) {
        QString name = QString::fromStdString(keepId);
        const QString extension = QString::fromUtf8("." NATRON_PROJECT_FILE_EXT);
        if (name.endsWith(extension)) {
            name.chop(extension.size());
        }
        entries.push_back(ChoiceOption(keepId,
                                       tr("%1 (missing)").arg(name).toStdString(),
                                       tr("%1 is no longer in the templates folder; new takes start from the built-in take until it is back.")
                                           .arg(QString::fromStdString(photoTemplatesFolderPath() + "/" + keepId))
                                           .toStdString()));
    }
    _photoDefaultTemplate->populateChoices(entries);
}

void
Settings::initializeKnobsProjectSetup()
{
    _projectsPage = AppManager::createKnob<KnobPage>( this, tr("Project Setup") );

    _firstReadSetProjectFormat = AppManager::createKnob<KnobBool>(this, tr("Auto Project Format"));
    _firstReadSetProjectFormat->setName("autoProjectFormat");
    _firstReadSetProjectFormat->setHintToolTip( tr("If checked, the project size is set to this of the first image or video read within the project.") );
    _projectsPage->addKnob(_firstReadSetProjectFormat);

    _developRawOnRead = AppManager::createKnob<KnobBool>(this, tr("Develop RAW On Read"));
    _developRawOnRead->setName("developRAWOnRead");
    _developRawOnRead->setHintToolTip(tr("If checked, creating a Read of a camera raw file in the interface (from the node menu, by "
                                         "dropping a file or opening one) also creates RawPrepare, RawTemperature, RawHighlights, "
                                         "RawDemosaic (or RawNeuralDenoise, see Develop RAW Demosaic), RawInputColor and RawColorCalibration below it, in a backdrop titled \"Develop RAW\". Loading a project "
                                         "or creating a Read from Python never does."));
    _projectsPage->addKnob(_developRawOnRead);

    _developRawDemosaic = AppManager::createKnob<KnobChoice>(this, tr("Develop RAW Demosaic"));
    _developRawDemosaic->setName("developRAWDemosaic");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("classic",
                                       tr("Classic (RawDemosaic)").toStdString(),
                                       tr("RawDemosaic, with its default method.").toStdString()));
        entries.push_back(ChoiceOption("neural",
                                       tr("Neural (RawNIND)").toStdString(),
                                       tr("RawNeuralDenoise, which denoises and demosaics in one pass, when the raw file has a Bayer "
                                          "sensor and its default model is installed. Otherwise RawDemosaic.")
                                           .toStdString()));
        _developRawDemosaic->populateChoices(entries);
    }
    _developRawDemosaic->setHintToolTip(tr("Which node demosaics in the Develop RAW chain created on reading a camera raw file. Neural "
                                           "needs AI enabled and the RawNIND Bayer model installed (Preferences > AI Models), and a "
                                           "Bayer sensor; X-Trans files always get RawDemosaic."));
    _projectsPage->addKnob(_developRawDemosaic);
    _developRawDenoise = AppManager::createKnob<KnobBool>(this, tr("Develop RAW Denoise"));
    _developRawDenoise->setName("developRAWDenoise");
    _developRawDenoise->setHintToolTip(tr("If checked, the Develop RAW chain also has DenoiseProfiled between RawDemosaic and "
                                          "RawInputColor, where darktable runs its denoise (profiled), with the camera's noise "
                                          "profile found from the file. It is left out when Develop RAW Demosaic uses the neural "
                                          "denoise, which already denoises."));
    _projectsPage->addKnob(_developRawDenoise);

    _photoDefaultTemplate = AppManager::createKnob<KnobChoice>(this, tr("Photo Default Template"));
    _photoDefaultTemplate->setName("photoDefaultTemplate");
    _photoDefaultTemplate->setMatchesExactID(true);
    _photoDefaultTemplate->setHintToolTip(tr("The take a photo starts from when it gets one without being asked: a double-click on a photo "
                                             "with no take, export of images that have no take, and Copy Develop from a photo with no take. "
                                             "Built-in Take is the take %1 builds itself; the other entries are the projects saved in "
                                             "~/.%1/PhotoTemplates, which New Take also offers. A "
                                             "template's Read node whose file is empty or {image} is pointed at the photo, or its only Read "
                                             "node when none is.")
                                              .arg(QString::fromUtf8(NATRON_APPLICATION_NAME)));
    refreshPhotoTemplates();
    _projectsPage->addKnob(_photoDefaultTemplate);
    _photoBackgroundThumbnails = AppManager::createKnob<KnobBool>(this, tr("Photo Background Thumbnails"));
    _photoBackgroundThumbnails->setName("photoBackgroundThumbnails");
    _photoBackgroundThumbnails->setHintToolTip(tr("If checked, the Stills Library renders the thumbnails of takes that have none in the "
                                                  "background, on one low-priority process, and pauses while a viewer renders. "
                                                  "Otherwise only the tiles on screen are rendered."));
    _projectsPage->addKnob(_photoBackgroundThumbnails);

    _autoPreviewEnabledForNewProjects = AppManager::createKnob<KnobBool>(this, tr("Enable Auto Preview New Projects"));
    _autoPreviewEnabledForNewProjects->setName("enableAutoPreviewNewProjects");
    _autoPreviewEnabledForNewProjects->setHintToolTip( tr("If checked, then when creating a new project, the Auto-preview option"
                                                          " is enabled.") );
    _projectsPage->addKnob(_autoPreviewEnabledForNewProjects);

    _fixPathsOnProjectPathChanged = AppManager::createKnob<KnobBool>(this, tr("Auto Fix Relative Paths"));
    _fixPathsOnProjectPathChanged->setHintToolTip( tr("If checked, when a project-path changes (either the name or the value pointed to), %1 checks all file-path parameters in the project and tries to fix them.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _fixPathsOnProjectPathChanged->setName("autoFixRelativePaths");

    _projectsPage->addKnob(_fixPathsOnProjectPathChanged);

    _assetGalleryPaths = AppManager::createKnob<KnobPath>(this, tr("Asset Gallery Paths"));
    _assetGalleryPaths->setName("assetGalleryPaths");
    _assetGalleryPaths->setHintToolTip(tr("The library folders the Asset Gallery lists USD assets from. Each folder is searched "
                                          "with its subfolders; a folder inside another listed folder is listed on its own. "
                                          "Paths are absolute or start with ~."));
    _assetGalleryPaths->setMultiPath(true);
    _projectsPage->addKnob(_assetGalleryPaths);
}

void
Settings::initializeKnobsDocumentation()
{
    _documentationPage = AppManager::createKnob<KnobPage>( this, tr("Documentation") );

#ifdef NATRON_DOCUMENTATION_ONLINE
    _documentationSource = AppManager::createKnob<KnobChoice>( this, tr("Documentation Source") );
    _documentationSource->setName("documentationSource");
    _documentationSource->setHintToolTip( tr("Documentation source.") );
    _documentationSource->appendChoice(ChoiceOption("local",
                                                    tr("Local").toStdString(),
                                                    tr("Use the documentation distributed with the software.").toStdString()));
    _documentationSource->appendChoice(ChoiceOption("online",
                                                    tr("Online").toStdString(),
                                                    tr("Use the online version of the documentation (requires an internet connection).").toStdString()));
    _documentationSource->appendChoice(ChoiceOption("none",
                                                    tr("None").toStdString(),
                                                    tr("Disable documentation").toStdString()));
    _documentationPage->addKnob(_documentationSource);
#endif

    /// used to store temp port for local webserver
    _wwwServerPort = AppManager::createKnob<KnobInt>(this, tr("Webserver Port"));
    _wwwServerPort->setName("webserverPort");
    _wwwServerPort->setHintToolTip( tr("The port onto which the documentation server will listen to. A value of 0 indicate that the documentation should automatically find a port by itself.") );
    _documentationPage->addKnob(_wwwServerPort);
}

void
Settings::initializeKnobsUserInterface()
{
    _uiPage = AppManager::createKnob<KnobPage>( this, tr("User Interface") );
    _uiPage->setName("userInterface");

    _filedialogForWriters = AppManager::createKnob<KnobBool>(this, tr("Write Use Dialog"));
    _filedialogForWriters->setName("writeUseDialog");
    _filedialogForWriters->setDefaultValue(true);
    _filedialogForWriters->setHintToolTip( tr("When checked, opens-up a file dialog when creating a Write node") );
    _uiPage->addKnob(_filedialogForWriters);

    _renderOnEditingFinished = AppManager::createKnob<KnobBool>(this, tr("Render On Editing Finished"));
    _renderOnEditingFinished->setName("renderOnEditingFinished");
    _renderOnEditingFinished->setHintToolTip(tr("When checked, the viewer triggers a new render only when mouse is released when editing parameters, curves "
                                                " or the timeline. This setting doesn't apply to roto splines editing. "
                                                "The Interactive Updates action in the Render menu toggles it."));
    _uiPage->addKnob(_renderOnEditingFinished);

    _maxPanelsOpened = AppManager::createKnob<KnobInt>(this, tr("Max Panels"));
    _maxPanelsOpened->setName("maxPanels");
    _maxPanelsOpened->setHintToolTip( tr("This property holds the maximum number of settings panels that can be "
                                         "held by the properties dock at the same time. "
                                         "The special value of 0 indicates there can be an unlimited number of panels opened.") );
    _maxPanelsOpened->disableSlider();
    _maxPanelsOpened->setMinimum(0);
    _maxPanelsOpened->setMaximum(99);
    _uiPage->addKnob(_maxPanelsOpened);

    _useCursorPositionIncrements = AppManager::createKnob<KnobBool>(this, tr("Cursor Position Aware Fields"));
    _useCursorPositionIncrements->setName("cursorPositionAwareFields");
    _useCursorPositionIncrements->setHintToolTip( tr("When enabled, incrementing the value fields of parameters with the "
                                                     "mouse wheel or with arrow keys will increment the digits on the right "
                                                     "of the cursor. \n"
                                                     "When disabled, the value fields are incremented given what the plug-in "
                                                     "decided it should be. You can alter this increment by holding "
                                                     "Shift (x10) or Control (/10) while incrementing.") );
    _uiPage->addKnob(_useCursorPositionIncrements);

    _editModeFeedback = AppManager::createKnob<KnobChoice>(this, tr("Edit Mode Feedback"));
    _editModeFeedback->setName("editModeFeedback");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)eEditModeFeedbackCrosshairReveal);
        entries.push_back(ChoiceOption("crosshairReveal",
                                       tr("Crosshair + reveal").toStdString(),
                                       tr("Show a crosshair cursor with a following HUD, and reveal the mode's graphic at the press point.").toStdString()));
        assert(entries.size() == (int)eEditModeFeedbackWidgetCursor);
        entries.push_back(ChoiceOption("widgetCursor",
                                       tr("Widget cursor").toStdString(),
                                       tr("Replace the cursor with the mode's widget, which follows the pointer and freezes on press.").toStdString()));
        assert(entries.size() == (int)eEditModeFeedbackCrosshairOnly);
        entries.push_back(ChoiceOption("crosshairOnly",
                                       tr("Crosshair only").toStdString(),
                                       tr("Show a crosshair cursor with a following HUD and never show the mode's graphic, not even during a stroke.").toStdString()));
        _editModeFeedback->populateChoices(entries);
    }
    _editModeFeedback->setHintToolTip(tr("How the color trackball and Edit Mode (on color and value knobs) show what a drag will do. \n"
                                         "Crosshair + reveal shows a crosshair cursor with a following HUD and reveals the "
                                         "mode's graphic at the press point. \n"
                                         "Widget cursor replaces the cursor with the mode's widget, which follows the pointer "
                                         "and freezes on press. \n"
                                         "Crosshair only shows the crosshair cursor and following HUD and never shows the "
                                         "mode's graphic, on engage, on press or during a stroke."));
    _uiPage->addKnob(_editModeFeedback);

    _editModeHintDisplay = AppManager::createKnob<KnobChoice>(this, tr("Edit Mode Hint Display"));
    _editModeHintDisplay->setName("editModeHintDisplay");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)eEditModeHintDisplayBasic);
        entries.push_back(ChoiceOption("basic",
                                       tr("Basic").toStdString(),
                                       tr("Show the knob's name, its keys, the rate, the gear keys and the accept and knob-switch keys.").toStdString()));
        assert(entries.size() == (int)eEditModeHintDisplayAdvanced);
        entries.push_back(ChoiceOption("advanced",
                                       tr("Advanced").toStdString(),
                                       tr("Show the knob's name, its keys and the rate.").toStdString()));
        assert(entries.size() == (int)eEditModeHintDisplayExpert);
        entries.push_back(ChoiceOption("expert",
                                       tr("Expert").toStdString(),
                                       tr("Show only the knob's name, with no direction labels round the graphic.").toStdString()));
        _editModeHintDisplay->populateChoices(entries);
    }
    _editModeHintDisplay->setHintToolTip(tr("How much the Edit Mode's hint block explains. The live value always shows. \n"
                                            "Basic shows the knob's name, its keys, the rate, the gear keys and the accept and "
                                            "knob-switch keys. \n"
                                            "Advanced shows the knob's name, its keys and the rate. \n"
                                            "Expert shows only the knob's name, and drops the direction labels round the "
                                            "graphic."));
    _uiPage->addKnob(_editModeHintDisplay);

    _editModeRotateClockwise = AppManager::createKnob<KnobBool>(this, tr("Edit Mode Rotate Clockwise"));
    _editModeRotateClockwise->setName("editModeRotateClockwise");
    _editModeRotateClockwise->setHintToolTip(tr("When checked, dragging right or up in Edit Mode turns the image clockwise. \n"
                                                "When unchecked, dragging right or up turns it counter-clockwise."));
    _uiPage->addKnob(_editModeRotateClockwise);

    _colorTrackballWheelWidth = AppManager::createKnob<KnobChoice>(this, tr("Color Trackball Wheel Width"));
    _colorTrackballWheelWidth->setName("colorTrackballWheelWidth");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)eColorTrackballWheelWidthHalf);
        entries.push_back(ChoiceOption("half", "1/2", tr("The wheel takes half of the panel's width.").toStdString()));
        assert(entries.size() == (int)eColorTrackballWheelWidthThird);
        entries.push_back(ChoiceOption("third", "1/3", tr("The wheel takes a third of the panel's width.").toStdString()));
        assert(entries.size() == (int)eColorTrackballWheelWidthQuarter);
        entries.push_back(ChoiceOption("quarter", "1/4", tr("The wheel takes a quarter of the panel's width.").toStdString()));
        assert(entries.size() == (int)eColorTrackballWheelWidthFifth);
        entries.push_back(ChoiceOption("fifth", "1/5", tr("The wheel takes a fifth of the panel's width.").toStdString()));
        _colorTrackballWheelWidth->populateChoices(entries);
    }
    _colorTrackballWheelWidth->setHintToolTip(tr("Width of the colour wheel in a colour knob's adjustment panel, as a "
                                                 "fraction of the panel's width. \n"
                                                 "The wheel sits at the left and the sliders take the rest of the width. "
                                                 "The wheel is never shorter than the column of sliders beside it."));
    _uiPage->addKnob(_colorTrackballWheelWidth);

    _defaultLayoutFile = AppManager::createKnob<KnobFile>(this, tr("Default Layout"));
    _defaultLayoutFile->setName("defaultLayout");
    _defaultLayoutFile->setHintToolTip( tr("When set, %1 uses the given layout file "
                                           "as default layout for new projects. You can export/import a layout to/from a file "
                                           "from the Layout menu. If empty, the default application layout is used.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _uiPage->addKnob(_defaultLayoutFile);

#ifdef Q_OS_WIN
    _enableConsoleWindow = AppManager::createKnob<KnobBool>( this, tr("Enable console window") );
    _enableConsoleWindow->setName("enableConsoleWindow");
    _enableConsoleWindow->setHintToolTip( tr("When checked show console window on Windows.") );
    _uiPage->addKnob(_enableConsoleWindow);
#endif
} // Settings::initializeKnobsUserInterface

void
Settings::initializeKnobsColorManagement()
{
    _ocioTab = AppManager::createKnob<KnobPage>( this, tr("Color Management") );
    _ocioConfigKnob = AppManager::createKnob<KnobChoice>(this, tr("Default OCIO Config"));
    _ocioConfigKnob->setName("defaultOCIOConfig");
    _ocioConfigKnob->populateChoices(ProjectColorManagement::builtinConfigOptions());
    _ocioConfigKnob->setDefaultValueFromID(NATRON_DEFAULT_OCIO_CONFIG_NAME, 0);
    _ocioConfigKnob->setHintToolTip(ocioConfigPreferenceToolTip());
    _ocioTab->addKnob(_ocioConfigKnob);

    _customOcioConfigFile = AppManager::createKnob<KnobFile>(this, tr("Default OCIO Custom Config File"));
    _customOcioConfigFile->setName("defaultOCIOCustomConfigFile");
    _customOcioConfigFile->setDefaultAllDimensionsEnabled(false);
    _customOcioConfigFile->setHintToolTip(customOcioConfigFilePreferenceToolTip());
    _ocioTab->addKnob(_customOcioConfigFile);

    _recipeFolders = AppManager::createKnob<KnobPath>(this, tr("Recipe Folders"));
    _recipeFolders->setName("recipeFolders");
    _recipeFolders->setHintToolTip(tr("Shared folders of output recipes, searched in order after your own. Each folder holds "
                                      "one .json file per recipe and its ICC profiles in a Profiles folder. A recipe in your "
                                      "own folder wins over a shared one with the same ID; a folder you cannot write to gives "
                                      "read-only recipes. Paths are absolute or start with ~; any other path is ignored."));
    _recipeFolders->setMultiPath(true);
    _ocioTab->addKnob(_recipeFolders);

    _monitorProfile = AppManager::createKnob<KnobChoice>(this, tr("Monitor Profile"));
    _monitorProfile->setName("monitorProfile");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)eMonitorProfileModeAutomatic);
        entries.push_back(ChoiceOption("automatic", "Automatic", tr("Uses the profile the desktop gives each screen, through colord or the "
                                                                    "screen's _ICC_PROFILE property. A screen without one is shown "
                                                                    "uncorrected.")
                                                                     .toStdString()));
        assert(entries.size() == (int)eMonitorProfileModeChooseFile);
        entries.push_back(ChoiceOption("file", "Choose File", tr("Uses the Monitor Profile File on every screen.").toStdString()));
        assert(entries.size() == (int)eMonitorProfileModeNone);
        entries.push_back(ChoiceOption("none", "None", tr("Corrects no screen: the viewers assume the screen matches their "
                                                          "display. Choose this for a monitor calibrated in its own hardware.")
                                                           .toStdString()));
        _monitorProfile->populateChoices(entries);
    }
    _monitorProfile->setHintToolTip(tr("The ICC profile of the monitor, applied as the last step of the viewers, after the "
                                       "display and view. It corrects only how this screen shows the picture: renders, exports "
                                       "and the picture's display and view are unchanged."));
    _ocioTab->addKnob(_monitorProfile);

    _monitorProfileFile = AppManager::createKnob<KnobFile>(this, tr("Monitor Profile File"));
    _monitorProfileFile->setName("monitorProfileFile");
    _monitorProfileFile->setDefaultAllDimensionsEnabled(false);
    _monitorProfileFile->setHintToolTip(tr("The ICC profile used on every screen when Monitor Profile is Choose File. A changed "
                                           "file is read again on a reload or the next launch."));
    _ocioTab->addKnob(_monitorProfileFile);
} // Settings::initializeKnobsColorManagement

void
Settings::initializeKnobsAppearance()
{
    //////////////APPEARANCE TAB/////////////////
    _appearanceTab = AppManager::createKnob<KnobPage>( this, tr("Appearance") );

    _systemFontChoice = AppManager::createKnob<KnobChoice>(this, tr("System Font"));
    _systemFontChoice->setHintToolTip( tr("List of all fonts available on your system") );
    _systemFontChoice->setName("systemFont");
    _systemFontChoice->setAddNewLine(false);
    _appearanceTab->addKnob(_systemFontChoice);

    _fontSize = AppManager::createKnob<KnobInt>(this, tr("Font Size"));
    _fontSize->setName("fontSize");
    _appearanceTab->addKnob(_fontSize);

    _qssFile = AppManager::createKnob<KnobFile>(this, tr("Stylesheet File"));
    _qssFile->setName("stylesheetFile");
    _qssFile->setHintToolTip( tr("When pointing to a valid .qss file, the stylesheet of the application will be set according to this file instead of the default "
                                 "stylesheet. You can adapt the default stylesheet that can be found in your distribution of %1.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _appearanceTab->addKnob(_qssFile);
} // Settings::initializeKnobsAppearance

void
Settings::initializeKnobsGuiColors()
{
    _guiColorsTab = AppManager::createKnob<KnobPage>( this, tr("Main Window") );
    _appearanceTab->addKnob(_guiColorsTab);

    _sunkenColor =  AppManager::createKnob<KnobColor>(this, tr("Sunken"), 3);
    _sunkenColor->setName("sunken");
    _sunkenColor->setSimplified(true);
    _guiColorsTab->addKnob(_sunkenColor);

    _baseColor =  AppManager::createKnob<KnobColor>(this, tr("Base"), 3);
    _baseColor->setName("base");
    _baseColor->setSimplified(true);
    _guiColorsTab->addKnob(_baseColor);

    _raisedColor =  AppManager::createKnob<KnobColor>(this, tr("Raised"), 3);
    _raisedColor->setName("raised");
    _raisedColor->setSimplified(true);
    _guiColorsTab->addKnob(_raisedColor);

    _selectionColor =  AppManager::createKnob<KnobColor>(this, tr("Selection"), 3);
    _selectionColor->setName("selection");
    _selectionColor->setSimplified(true);
    _guiColorsTab->addKnob(_selectionColor);

    _textColor =  AppManager::createKnob<KnobColor>(this, tr("Text"), 3);
    _textColor->setName("text");
    _textColor->setSimplified(true);
    _guiColorsTab->addKnob(_textColor);

    _altTextColor = AppManager::createKnob<KnobColor>(this, tr("Unmodified Text"), 3);
    _altTextColor->setName("unmodifiedText");
    _altTextColor->setSimplified(true);
    _guiColorsTab->addKnob(_altTextColor);

    _timelinePlayheadColor = AppManager::createKnob<KnobColor>(this, tr("Timeline Playhead"), 3);
    _timelinePlayheadColor->setName("timelinePlayhead");
    _timelinePlayheadColor->setSimplified(true);
    _guiColorsTab->addKnob(_timelinePlayheadColor);

    _timelineBGColor = AppManager::createKnob<KnobColor>(this, tr("Timeline Background"), 3);
    _timelineBGColor->setName("timelineBackground");
    _timelineBGColor->setSimplified(true);
    _guiColorsTab->addKnob(_timelineBGColor);

    _timelineBoundsColor = AppManager::createKnob<KnobColor>(this, tr("Timeline Bound"), 3);
    _timelineBoundsColor->setName("timelineBound");
    _timelineBoundsColor->setSimplified(true);
    _guiColorsTab->addKnob(_timelineBoundsColor);

    _cachedFrameColor = AppManager::createKnob<KnobColor>(this, tr("Cached Frame"), 3);
    _cachedFrameColor->setName("cachedFrame");
    _cachedFrameColor->setSimplified(true);
    _guiColorsTab->addKnob(_cachedFrameColor);

    _diskCachedFrameColor = AppManager::createKnob<KnobColor>(this, tr("Disk Cached Frame"), 3);
    _diskCachedFrameColor->setName("diskCachedFrame");
    _diskCachedFrameColor->setSimplified(true);
    _guiColorsTab->addKnob(_diskCachedFrameColor);

    _interpolatedColor = AppManager::createKnob<KnobColor>(this, tr("Interpolated Value"), 3);
    _interpolatedColor->setName("interpolatedValue");
    _interpolatedColor->setSimplified(true);
    _guiColorsTab->addKnob(_interpolatedColor);

    _keyframeColor =  AppManager::createKnob<KnobColor>(this, tr("Keyframe"), 3);
    _keyframeColor->setName("keyframe");
    _keyframeColor->setSimplified(true);
    _guiColorsTab->addKnob(_keyframeColor);

    _trackerKeyframeColor =  AppManager::createKnob<KnobColor>(this, tr("Track User Keyframes"), 3);
    _trackerKeyframeColor->setName("trackUserKeyframes");
    _trackerKeyframeColor->setSimplified(true);
    _guiColorsTab->addKnob(_trackerKeyframeColor);

    _exprColor = AppManager::createKnob<KnobColor>(this, tr("Expression Color"), 3);
    _exprColor->setName("expressionColor");
    _exprColor->setSimplified(true);
    _guiColorsTab->addKnob(_exprColor);

    _drivenColor = AppManager::createKnob<KnobColor>(this, tr("Driven Color"), 3);
    _drivenColor->setName("drivenColor");
    _drivenColor->setHintToolTip(tr("The colour of parameters whose value a curve network's export gives."));
    _drivenColor->setSimplified(true);
    _guiColorsTab->addKnob(_drivenColor);

    _sliderColor =  AppManager::createKnob<KnobColor>(this, tr("Slider"), 3);
    _sliderColor->setName("slider");
    _sliderColor->setSimplified(true);
    _guiColorsTab->addKnob(_sliderColor);
} // Settings::initializeKnobsGuiColors

void
Settings::initializeKnobsCurveEditorColors()
{
    _curveEditorColorsTab = AppManager::createKnob<KnobPage>( this, tr("Curve Editor") );
    _appearanceTab->addKnob(_curveEditorColorsTab);

    _curveEditorBGColor = AppManager::createKnob<KnobColor>(this, tr("Curve Editor Background"), 3);
    _curveEditorBGColor->setName("curveEditorBackground");
    _curveEditorBGColor->setSimplified(true);
    _curveEditorColorsTab->addKnob(_curveEditorBGColor);

    _gridColor = AppManager::createKnob<KnobColor>(this, tr("Curve Editor Grid"), 3);
    _gridColor->setName("curveEditorGrid");
    _gridColor->setSimplified(true);
    _curveEditorColorsTab->addKnob(_gridColor);

    _curveEditorScaleColor = AppManager::createKnob<KnobColor>(this, tr("Curve Editor Scale"), 3);
    _curveEditorScaleColor->setName("curveEditorScale");
    _curveEditorScaleColor->setSimplified(true);
    _curveEditorColorsTab->addKnob(_curveEditorScaleColor);
}

void
Settings::initializeKnobsDopeSheetColors()
{
    _dopeSheetEditorColorsTab = AppManager::createKnob<KnobPage>( this, tr("Dope Sheet") );
    _appearanceTab->addKnob(_dopeSheetEditorColorsTab);

    _dopeSheetEditorBackgroundColor = AppManager::createKnob<KnobColor>(this, tr("Dopesheet Background"), 3);
    _dopeSheetEditorBackgroundColor->setName("dopesheetBackground");
    _dopeSheetEditorBackgroundColor->setSimplified(true);
    _dopeSheetEditorColorsTab->addKnob(_dopeSheetEditorBackgroundColor);

    _dopeSheetEditorRootSectionBackgroundColor = AppManager::createKnob<KnobColor>(this, tr("Dopesheet Root Section Background"), 4);
    _dopeSheetEditorRootSectionBackgroundColor->setName("dopesheetRootSectionBackground");
    _dopeSheetEditorRootSectionBackgroundColor->setSimplified(true);
    _dopeSheetEditorColorsTab->addKnob(_dopeSheetEditorRootSectionBackgroundColor);

    _dopeSheetEditorKnobSectionBackgroundColor = AppManager::createKnob<KnobColor>(this, tr("Dopesheet Knob Section Background"), 4);
    _dopeSheetEditorKnobSectionBackgroundColor->setName("dopesheetKnobSectionBackground");
    _dopeSheetEditorKnobSectionBackgroundColor->setSimplified(true);
    _dopeSheetEditorColorsTab->addKnob(_dopeSheetEditorKnobSectionBackgroundColor);

    _dopeSheetEditorScaleColor = AppManager::createKnob<KnobColor>(this, tr("Dopesheet Scale"), 3);
    _dopeSheetEditorScaleColor->setName("dopesheetScale");
    _dopeSheetEditorScaleColor->setSimplified(true);
    _dopeSheetEditorColorsTab->addKnob(_dopeSheetEditorScaleColor);

    _dopeSheetEditorGridColor = AppManager::createKnob<KnobColor>(this, tr("Dopesheet Grid"), 3);
    _dopeSheetEditorGridColor->setName("dopesheetGrid");
    _dopeSheetEditorGridColor->setSimplified(true);
    _dopeSheetEditorColorsTab->addKnob(_dopeSheetEditorGridColor);
}

void
Settings::initializeKnobsNodeGraphColors()
{
    _nodegraphColorsTab = AppManager::createKnob<KnobPage>( this, tr("Node Graph") );
    _appearanceTab->addKnob(_nodegraphColorsTab);

    _usePluginIconsInNodeGraph = AppManager::createKnob<KnobBool>(this, tr("Use Plugin Icons"));
    _usePluginIconsInNodeGraph->setName("usePluginIcons");
    _usePluginIconsInNodeGraph->setHintToolTip( tr("When checked, each node that has a plug-in icon will display it in the node-graph. "
                                                   "Changing this option will not affect already existing nodes, unless a restart of Natron is made.") );
    _usePluginIconsInNodeGraph->setAddNewLine(false);
    _nodegraphColorsTab->addKnob(_usePluginIconsInNodeGraph);

    _useAntiAliasing = AppManager::createKnob<KnobBool>(this, tr("Anti Aliasing"));
    _useAntiAliasing->setName("antiAliasing");
    _useAntiAliasing->setHintToolTip( tr("When checked, the node graph will be painted using anti-aliasing. Unchecking it may increase performance. "
                                         " Changing this requires a restart of Natron") );
    _nodegraphColorsTab->addKnob(_useAntiAliasing);

    _defaultNodeColor = AppManager::createKnob<KnobColor>(this, tr("Default Node Color"), 3);
    _defaultNodeColor->setName("defaultNodeColor");
    _defaultNodeColor->setSimplified(true);
    _defaultNodeColor->setHintToolTip( tr("The default color used for newly created nodes.") );

    _nodegraphColorsTab->addKnob(_defaultNodeColor);

    _defaultBackdropColor = AppManager::createKnob<KnobColor>(this, tr("Backdrop Color"), 3);
    _defaultBackdropColor->setName("backdropColor");
    _defaultBackdropColor->setSimplified(true);
    _defaultBackdropColor->setHintToolTip( tr("The default color used for newly created backdrop nodes.") );
    _nodegraphColorsTab->addKnob(_defaultBackdropColor);

    _defaultReaderColor = AppManager::createKnob<KnobColor>(this, tr("Reader Color"), 3);
    _defaultReaderColor->setName("readerColor");
    _defaultReaderColor->setSimplified(true);
    _defaultReaderColor->setHintToolTip( tr("The color used for newly created Reader nodes.") );
    _nodegraphColorsTab->addKnob(_defaultReaderColor);

    _defaultWriterColor = AppManager::createKnob<KnobColor>(this, tr("Writer Color"), 3);
    _defaultWriterColor->setName("writerColor");
    _defaultWriterColor->setSimplified(true);
    _defaultWriterColor->setHintToolTip( tr("The color used for newly created Writer nodes.") );
    _nodegraphColorsTab->addKnob(_defaultWriterColor);

    _defaultGeneratorColor = AppManager::createKnob<KnobColor>(this, tr("Generator Color"), 3);
    _defaultGeneratorColor->setName("generatorColor");
    _defaultGeneratorColor->setSimplified(true);
    _defaultGeneratorColor->setHintToolTip( tr("The color used for newly created Generator nodes.") );
    _nodegraphColorsTab->addKnob(_defaultGeneratorColor);

    _defaultColorGroupColor = AppManager::createKnob<KnobColor>(this, tr("Color Nodes Color"), 3);
    _defaultColorGroupColor->setName("colorNodesColor");
    _defaultColorGroupColor->setSimplified(true);
    _defaultColorGroupColor->setHintToolTip( tr("The color used for newly created Color nodes.") );
    _nodegraphColorsTab->addKnob(_defaultColorGroupColor);

    _defaultFilterGroupColor = AppManager::createKnob<KnobColor>(this, tr("Filter Nodes Color"), 3);
    _defaultFilterGroupColor->setName("filterNodesColor");
    _defaultFilterGroupColor->setSimplified(true);
    _defaultFilterGroupColor->setHintToolTip( tr("The color used for newly created Filter nodes.") );
    _nodegraphColorsTab->addKnob(_defaultFilterGroupColor);

    _defaultTransformGroupColor = AppManager::createKnob<KnobColor>(this, tr("Transform Nodes Color"), 3);
    _defaultTransformGroupColor->setName("transformNodesColor");
    _defaultTransformGroupColor->setSimplified(true);
    _defaultTransformGroupColor->setHintToolTip( tr("The color used for newly created Transform nodes.") );
    _nodegraphColorsTab->addKnob(_defaultTransformGroupColor);

    _defaultTimeGroupColor = AppManager::createKnob<KnobColor>(this, tr("Time Nodes Color"), 3);
    _defaultTimeGroupColor->setName("timeNodesColor");
    _defaultTimeGroupColor->setSimplified(true);
    _defaultTimeGroupColor->setHintToolTip( tr("The color used for newly created Time nodes.") );
    _nodegraphColorsTab->addKnob(_defaultTimeGroupColor);

    _defaultDrawGroupColor = AppManager::createKnob<KnobColor>(this, tr("Draw Nodes Color"), 3);
    _defaultDrawGroupColor->setName("drawNodesColor");
    _defaultDrawGroupColor->setSimplified(true);
    _defaultDrawGroupColor->setHintToolTip( tr("The color used for newly created Draw nodes.") );
    _nodegraphColorsTab->addKnob(_defaultDrawGroupColor);

    _defaultKeyerGroupColor = AppManager::createKnob<KnobColor>(this, tr("Keyer Nodes Color"), 3);
    _defaultKeyerGroupColor->setName("keyerNodesColor");
    _defaultKeyerGroupColor->setSimplified(true);
    _defaultKeyerGroupColor->setHintToolTip( tr("The color used for newly created Keyer nodes.") );
    _nodegraphColorsTab->addKnob(_defaultKeyerGroupColor);

    _defaultChannelGroupColor = AppManager::createKnob<KnobColor>(this, tr("Channel Nodes Color"), 3);
    _defaultChannelGroupColor->setName("channelNodesColor");
    _defaultChannelGroupColor->setSimplified(true);
    _defaultChannelGroupColor->setHintToolTip( tr("The color used for newly created Channel nodes.") );
    _nodegraphColorsTab->addKnob(_defaultChannelGroupColor);

    _defaultMergeGroupColor = AppManager::createKnob<KnobColor>(this, tr("Default Merge Color"), 3);
    _defaultMergeGroupColor->setName("defaultMergeColor");
    _defaultMergeGroupColor->setSimplified(true);
    _defaultMergeGroupColor->setHintToolTip( tr("The color used for newly created Merge nodes.") );
    _nodegraphColorsTab->addKnob(_defaultMergeGroupColor);

    _defaultViewsGroupColor = AppManager::createKnob<KnobColor>(this, tr("Default Views Color"), 3);
    _defaultViewsGroupColor->setName("defaultViewsColor");
    _defaultViewsGroupColor->setSimplified(true);
    _defaultViewsGroupColor->setHintToolTip( tr("The color used for newly created Views nodes.") );
    _nodegraphColorsTab->addKnob(_defaultViewsGroupColor);

    _defaultDeepGroupColor = AppManager::createKnob<KnobColor>(this, tr("Default Deep Color"), 3);
    _defaultDeepGroupColor->setName("defaultDeepColor");
    _defaultDeepGroupColor->setSimplified(true);
    _defaultDeepGroupColor->setHintToolTip( tr("The color used for newly created Deep nodes.") );
    _nodegraphColorsTab->addKnob(_defaultDeepGroupColor);

    _defaultNative3DGroupColor = AppManager::createKnob<KnobColor>(this, tr("Native 3D Nodes Color"), 3);
    _defaultNative3DGroupColor->setName("native3DNodesColor");
    _defaultNative3DGroupColor->setSimplified(true);
    _defaultNative3DGroupColor->setHintToolTip(tr("The color used for newly created Native 3D nodes."));
    _nodegraphColorsTab->addKnob(_defaultNative3DGroupColor);

    _defaultUsd3DGroupColor = AppManager::createKnob<KnobColor>(this, tr("USD 3D Nodes Color"), 3);
    _defaultUsd3DGroupColor->setName("USD3DNodesColor");
    _defaultUsd3DGroupColor->setSimplified(true);
    _defaultUsd3DGroupColor->setHintToolTip(tr("The color used for newly created USD 3D nodes."));
    _nodegraphColorsTab->addKnob(_defaultUsd3DGroupColor);

    _defaultVDBGroupColor = AppManager::createKnob<KnobColor>(this, tr("Vdb Nodes Color"), 3);
    _defaultVDBGroupColor->setName("vdbNodesColor");
    _defaultVDBGroupColor->setSimplified(true);
    _defaultVDBGroupColor->setHintToolTip(tr("The color used for newly created VDB nodes."));
    _nodegraphColorsTab->addKnob(_defaultVDBGroupColor);

    _edgeDeepColor = AppManager::createKnob<KnobColor>(this, tr("Deep Edges"), 3);
    _edgeDeepColor->setName("deepEdges");
    _edgeDeepColor->setSimplified(true);
    _edgeDeepColor->setHintToolTip(tr("The color used to tint node graph edges carrying Deep data, connected or not."));
    _nodegraphColorsTab->addKnob(_edgeDeepColor);

    _edgeSceneColor = AppManager::createKnob<KnobColor>(this, tr("Scene Edges"), 3);
    _edgeSceneColor->setName("sceneEdges");
    _edgeSceneColor->setSimplified(true);
    _edgeSceneColor->setHintToolTip(tr("The color used to tint node graph edges carrying Scene data, connected or not."));
    _nodegraphColorsTab->addKnob(_edgeSceneColor);

    _edgeRawColor = AppManager::createKnob<KnobColor>(this, tr("Raw Edges"), 3);
    _edgeRawColor->setName("rawEdges");
    _edgeRawColor->setSimplified(true);
    _edgeRawColor->setHintToolTip(tr("The color used to tint node graph edges carrying camera Raw data, connected or not."));
    _nodegraphColorsTab->addKnob(_edgeRawColor);

    _edgeVDBColor = AppManager::createKnob<KnobColor>(this, tr("VDB Edges"), 3);
    _edgeVDBColor->setName("VDBEdges");
    _edgeVDBColor->setSimplified(true);
    _edgeVDBColor->setHintToolTip(tr("The color used to tint node graph edges leaving a VDB node."));
    _nodegraphColorsTab->addKnob(_edgeVDBColor);

    _edgeNetworkColor = AppManager::createKnob<KnobColor>(this, tr("Network Edges"), 3);
    _edgeNetworkColor->setName("networkEdges");
    _edgeNetworkColor->setSimplified(true);
    _edgeNetworkColor->setHintToolTip(tr("The color used to tint node graph edges joining network nodes, such as Pyro microsolvers, connected or not."));
    _nodegraphColorsTab->addKnob(_edgeNetworkColor);

    _linkLineColor = AppManager::createKnob<KnobColor>(this, tr("Link Line Color"), 3);
    _linkLineColor->setName("linkLineColor");
    _linkLineColor->setSimplified(true);
    _linkLineColor->setHintToolTip(tr("The color of the node graph lines between nodes whose parameters are linked, "
                                      "including the solid lines between Linked Nodes. Linked parameter names in settings panels take it too."));
    _nodegraphColorsTab->addKnob(_linkLineColor);

    _expressionLineColor = AppManager::createKnob<KnobColor>(this, tr("Expression Line Color"), 3);
    _expressionLineColor->setName("expressionLineColor");
    _expressionLineColor->setSimplified(true);
    _expressionLineColor->setHintToolTip(tr("The color of the node graph arrows from a node to the node whose parameters "
                                            "its expressions read."));
    _nodegraphColorsTab->addKnob(_expressionLineColor);
} // Settings::initializeKnobsNodeGraphColors

void
Settings::initializeKnobsScriptEditorColors()
{
    _scriptEditorColorsTab = AppManager::createKnob<KnobPage>( this, tr("Script Editor") );
    _scriptEditorColorsTab->setParentKnob(_appearanceTab);

    _scriptEditorFontChoice = AppManager::createKnob<KnobChoice>( this, tr("Font") );
    _scriptEditorFontChoice->setHintToolTip( tr("List of all fonts available on your system") );
    _scriptEditorFontChoice->setName("scriptEditorFont");
    _scriptEditorColorsTab->addKnob(_scriptEditorFontChoice);

    _scriptEditorFontSize = AppManager::createKnob<KnobInt>( this, tr("Font Size") );
    _scriptEditorFontSize->setHintToolTip( tr("The font size") );
    _scriptEditorFontSize->setName("scriptEditorFontSize");
    _scriptEditorColorsTab->addKnob(_scriptEditorFontSize);

    _curLineColor = AppManager::createKnob<KnobColor>(this, tr("Current Line Color"), 3);
    _curLineColor->setName("currentLineColor");
    _curLineColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_curLineColor);

    _keywordColor = AppManager::createKnob<KnobColor>(this, tr("Keyword Color"), 3);
    _keywordColor->setName("keywordColor");
    _keywordColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_keywordColor);

    _operatorColor = AppManager::createKnob<KnobColor>(this, tr("Operator Color"), 3);
    _operatorColor->setName("operatorColor");
    _operatorColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_operatorColor);

    _braceColor = AppManager::createKnob<KnobColor>(this, tr("Brace Color"), 3);
    _braceColor->setName("braceColor");
    _braceColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_braceColor);

    _defClassColor = AppManager::createKnob<KnobColor>(this, tr("Class Def Color"), 3);
    _defClassColor->setName("classDefColor");
    _defClassColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_defClassColor);

    _stringsColor = AppManager::createKnob<KnobColor>(this, tr("Strings Color"), 3);
    _stringsColor->setName("stringsColor");
    _stringsColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_stringsColor);

    _commentsColor = AppManager::createKnob<KnobColor>(this, tr("Comments Color"), 3);
    _commentsColor->setName("commentsColor");
    _commentsColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_commentsColor);

    _selfColor = AppManager::createKnob<KnobColor>(this, tr("Self Color"), 3);
    _selfColor->setName("selfColor");
    _selfColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_selfColor);

    _numbersColor = AppManager::createKnob<KnobColor>(this, tr("Numbers Color"), 3);
    _numbersColor->setName("numbersColor");
    _numbersColor->setSimplified(true);
    _scriptEditorColorsTab->addKnob(_numbersColor);
} // Settings::initializeKnobsScriptEditorColors

void
Settings::initializeKnobsViewers()
{
    _viewersTab = AppManager::createKnob<KnobPage>( this, tr("Viewer") );

    _texturesMode = AppManager::createKnob<KnobChoice>(this, tr("Textures Bit Depth"));
    _texturesMode->setName("texturesBitDepth");
    std::vector<ChoiceOption> textureModes;
    textureModes.push_back(ChoiceOption("8u",
                                        tr("8-bit").toStdString(),
                                        tr("Post-processing done by the viewer (such as colorspace conversion) is done "
                                           "by the CPU. The size of cached textures is thus smaller.").toStdString() ));

    //textureModes.push_back("16bits half-float");
    //helpStringsTextureModes.push_back("Not available yet. Similar to 32bits fp.");
    textureModes.push_back(ChoiceOption("32f",
                                        tr("32-bit floating-point").toStdString(),
                                        tr("Post-processing done by the viewer (such as colorspace conversion) is done "
                                           "by the GPU, using GLSL. The size of cached textures is thus larger.").toStdString()));
    _texturesMode->populateChoices(textureModes);


    _texturesMode->setHintToolTip( tr("Bit depth of the viewer textures used for rendering. "
                                      "Hover each option with the mouse for a detailed description.") );
    _viewersTab->addKnob(_texturesMode);

    _powerOf2Tiling = AppManager::createKnob<KnobInt>(this, tr("Viewer Tiling"));
    _powerOf2Tiling->setName("viewerTiling");
    _powerOf2Tiling->setHintToolTip( tr("The dimension of the viewer tiles is 2^n by 2^n (i.e. 256 by 256 pixels for n=8). "
                                        "A high value means that the viewer renders large tiles, so that "
                                        "rendering is done less often, but on larger areas.") );
    _powerOf2Tiling->disableSlider();
    _powerOf2Tiling->setMinimum(4);
    _powerOf2Tiling->setDisplayMinimum(4);
    _powerOf2Tiling->setMaximum(9);
    _powerOf2Tiling->setDisplayMaximum(9);

    _viewersTab->addKnob(_powerOf2Tiling);

    _checkerboardTileSize = AppManager::createKnob<KnobInt>(this, tr("Checkerboard Tile Size"));
    _checkerboardTileSize->setName("checkerboardTileSize");
    _checkerboardTileSize->setMinimum(1);
    _checkerboardTileSize->setHintToolTip( tr("The size (in screen pixels) of one tile of the checkerboard.") );
    _viewersTab->addKnob(_checkerboardTileSize);

    _checkerboardColor1 = AppManager::createKnob<KnobColor>(this, tr("Checkerboard Color1"), 4);
    _checkerboardColor1->setName("checkerboardColor1");
    _checkerboardColor1->setHintToolTip(tr("The first color used by the checkerboard."));
    _viewersTab->addKnob(_checkerboardColor1);

    _checkerboardColor2 = AppManager::createKnob<KnobColor>(this, tr("Checkerboard Color2"), 4);
    _checkerboardColor2->setName("checkerboardColor2");
    _checkerboardColor2->setHintToolTip(tr("The second color used by the checkerboard."));
    _viewersTab->addKnob(_checkerboardColor2);

    _staleCueStyle = AppManager::createKnob<KnobChoice>(this, tr("Stale Cue Style"));
    _staleCueStyle->setName("staleCueStyle");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("off", "Off", tr("Nothing marks an out-of-date image.").toStdString()));
        entries.push_back(ChoiceOption("subtleOutline", "Subtle Outline", tr("A 1 pixel faint amber outline around the whole viewer.").toStdString()));
        entries.push_back(ChoiceOption("cornerDot", "Corner Dot", tr("A small amber dot in the viewer's top-right corner.").toStdString()));
        _staleCueStyle->populateChoices(entries);
    }
    _staleCueStyle->setHintToolTip(tr("How a viewer marks an image that is out of date, while a newer one is rendering. "
                                      "The cue shows once the image has been out of date for Stale Cue Delay, stays up for "
                                      "at least Stale Cue Hold, and is never drawn during playback."));
    _viewersTab->addKnob(_staleCueStyle);

    _staleCueDelay = AppManager::createKnob<KnobInt>(this, tr("Stale Cue Delay"));
    _staleCueDelay->setName("staleCueDelay");
    _staleCueDelay->setMinimum(0);
    _staleCueDelay->disableSlider();
    _staleCueDelay->setHintToolTip(tr("How long, in milliseconds, the viewer image must be out of date before the stale cue shows. "
                                      "Renders shorter than this show no cue. Nothing is drawn during playback."));
    _viewersTab->addKnob(_staleCueDelay);

    _staleCueHold = AppManager::createKnob<KnobInt>(this, tr("Stale Cue Hold"));
    _staleCueHold->setName("staleCueHold");
    _staleCueHold->setMinimum(0);
    _staleCueHold->disableSlider();
    _staleCueHold->setHintToolTip(tr("The shortest time, in milliseconds, the stale cue stays up once shown, so a render that "
                                     "finishes just after the cue appears does not make it flicker. Nothing is drawn during playback."));
    _viewersTab->addKnob(_staleCueHold);

    _viewerMessagesCollapsed = AppManager::createKnob<KnobBool>(this, tr("Viewer Messages Collapsed"));
    _viewerMessagesCollapsed->setName("viewerMessagesCollapsed");
    _viewerMessagesCollapsed->setHintToolTip(tr("New viewers show node warnings and errors as one summary line; click it to expand."));
    _viewersTab->addKnob(_viewerMessagesCollapsed);

    _autoProxyWhenScrubbingTimeline = AppManager::createKnob<KnobBool>(this, tr("Auto Proxy Scrubbing"));
    _autoProxyWhenScrubbingTimeline->setName("autoProxyScrubbing");
    _autoProxyWhenScrubbingTimeline->setHintToolTip(tr("When checked, the viewer drafts while the timeline is scrubbed or a "
                                                       "control is dragged: it renders at least at the level indicated by the "
                                                       "auto-proxy parameter. Dragging a control of a colour node that works "
                                                       "pixel by pixel never drafts, and draft turns off on its own when the "
                                                       "viewer's full resolution keeps up with the drag."));
    _autoProxyWhenScrubbingTimeline->setAddNewLine(false);
    _viewersTab->addKnob(_autoProxyWhenScrubbingTimeline);

    _autoProxyLevel = AppManager::createKnob<KnobChoice>(this, tr("Auto Proxy Level"));
    _autoProxyLevel->setName("autoProxyLevel");
    std::vector<ChoiceOption> autoProxyChoices;
    autoProxyChoices.push_back(ChoiceOption("2", "",""));
    autoProxyChoices.push_back(ChoiceOption("4", "",""));
    autoProxyChoices.push_back(ChoiceOption("8", "",""));
    autoProxyChoices.push_back(ChoiceOption("16", "",""));
    autoProxyChoices.push_back(ChoiceOption("32", "",""));
    _autoProxyLevel->populateChoices(autoProxyChoices);

    _viewersTab->addKnob(_autoProxyLevel);

    _viewerMipRounding = AppManager::createKnob<KnobChoice>(this, tr("Viewer Mip Rounding"));
    _viewerMipRounding->setName("viewerMipRounding");
    {
        std::vector<ChoiceOption> roundings;
        roundings.push_back(ChoiceOption("finer", tr("Finer").toStdString(), tr("The viewer renders at the nearest resolution at or above its zoom: 33% renders at 50%.").toStdString()));
        roundings.push_back(ChoiceOption("nearest", tr("Nearest").toStdString(), tr("The viewer renders at the power of two nearest its zoom: 33% renders at 25%, which is faster and softer.").toStdString()));
        _viewerMipRounding->populateChoices(roundings);
    }
    _viewerMipRounding->setHintToolTip(tr("How the viewer picks the resolution it renders at when zoomed below 100%. "
                                          "Renders are at a power of two of the full resolution."));
    _viewersTab->addKnob(_viewerMipRounding);

    _zoomedOutDemosaic = AppManager::createKnob<KnobChoice>(this, tr("Zoomed Out Demosaic"));
    _zoomedOutDemosaic->setName("zoomedOutDemosaic");
    {
        std::vector<ChoiceOption> methods;
        methods.push_back(ChoiceOption("fast", tr("Fast").toStdString(), tr("Below 100% the Raw Demosaic node averages each colour's photosites under every output pixel, without demosaicing at full resolution.").toStdString()));
        methods.push_back(ChoiceOption("full", tr("Full").toStdString(), tr("Below 100% the Raw Demosaic node demosaics at full resolution with its own method, then downscales: slower, and the same pixels as the full-resolution render.").toStdString()));
        _zoomedOutDemosaic->populateChoices(methods);
    }
    _zoomedOutDemosaic->setHintToolTip(tr("How the Raw Demosaic node renders when the viewer is zoomed below 100%. "
                                          "Fast skips the demosaic method, green equilibration, capture sharpening, the dual blend and colour smoothing."));
    _viewersTab->addKnob(_zoomedOutDemosaic);

    _maximumNodeViewerUIOpened = AppManager::createKnob<KnobInt>(this, tr("Max Node Ui Opened"));
    _maximumNodeViewerUIOpened->setName("maxNodeUiOpened");
    _maximumNodeViewerUIOpened->setMinimum(1);
    _maximumNodeViewerUIOpened->disableSlider();
    _maximumNodeViewerUIOpened->setHintToolTip( tr("Controls the maximum amount of nodes that can have their interface showing up at the same time in the viewer") );
    _viewersTab->addKnob(_maximumNodeViewerUIOpened);

    _viewerNumberKeys = AppManager::createKnob<KnobBool>(this, tr("Viewer Number Keys"));
    _viewerNumberKeys->setName("viewerNumberKeys");
    _viewerNumberKeys->setHintToolTip( tr("When enabled, the row of number keys on the keyboard "
                                    "is used for switching input (<key> connects input to A side, "
                                    "<shift-key> connects input to B side), even if the corresponding "
                                    "character in the current keyboard layout is not a number.\n"
                                    "This may have to be disabled when using a remote display connection "
                                    "to Linux from a different OS.") );
    _viewersTab->addKnob(_viewerNumberKeys);

    _rotoShapeDragRender = AppManager::createKnob<KnobChoice>(this, tr("Roto Shape Drag Render"));
    _rotoShapeDragRender->setName("rotoShapeDragRender");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)eRotoShapeDragRenderAdaptive);
        entries.push_back(ChoiceOption("adaptive",
                                       tr("Adaptive").toStdString(),
                                       tr("Render while dragging, and wait for the release once a render takes longer than 100 ms.").toStdString()));
        assert(entries.size() == (int)eRotoShapeDragRenderAlwaysLive);
        entries.push_back(ChoiceOption("live",
                                       tr("Always Live").toStdString(),
                                       tr("Render while dragging however long each render takes.").toStdString()));
        assert(entries.size() == (int)eRotoShapeDragRenderOnRelease);
        entries.push_back(ChoiceOption("onRelease",
                                       tr("On Release").toStdString(),
                                       tr("Render only when the drag ends.").toStdString()));
        _rotoShapeDragRender->populateChoices(entries);
    }
    _rotoShapeDragRender->setHintToolTip(tr("When the viewer renders a Roto or RotoPaint shape while its points, tangents, "
                                            "feather or transform box are dragged.\n"
                                            "Adaptive renders while dragging, one render at a time with the latest edit, and "
                                            "waits for the release for the rest of the drag once a render takes longer than "
                                            "100 ms.\n"
                                            "Always Live renders while dragging however long each render takes.\n"
                                            "On Release renders only when the drag ends."));
    _viewersTab->addKnob(_rotoShapeDragRender);

    _viewer3DNavigation = AppManager::createKnob<KnobChoice>(this, tr("Viewer 3D Navigation"));
    _viewer3DNavigation->setName("viewer3DNavigation");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("nuke", "Nuke", tr("Ctrl+Left drag tumbles, Alt+Left or Middle drag pans, Alt+Middle drag dollies.").toStdString()));
        entries.push_back(ChoiceOption("maya", "Maya", tr("Alt+Left drag tumbles, Alt+Middle drag pans, Alt+Right drag dollies.").toStdString()));
        entries.push_back(ChoiceOption("blender", "Blender", tr("Middle drag tumbles, Shift+Middle drag pans, Ctrl+Middle drag dollies.").toStdString()));
        entries.push_back(ChoiceOption("houdini", "Houdini", tr("Space or Alt held: Left drag tumbles, Middle drag pans, Right drag dollies.").toStdString()));
        entries.push_back(ChoiceOption("custom", "Custom", tr("The bindings set in the shortcut editor's 3DViewer group.").toStdString()));
        _viewer3DNavigation->populateChoices(entries);
    }
    _viewer3DNavigation->setHintToolTip(tr("The mouse bindings of the viewer's 3D view. In every preset the wheel dollies, "
                                           "a left click selects, Shift adds and Ctrl toggles, and a left drag from empty space "
                                           "draws a selection marquee. Choosing a preset rewrites the bindings in the shortcut "
                                           "editor's 3DViewer group; editing one there switches this to Custom."));
    _viewersTab->addKnob(_viewer3DNavigation);

    _viewer3DGuideSize = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Guide Size"));
    _viewer3DGuideSize->setName("viewer3DGuideSize");
    _viewer3DGuideSize->setHintToolTip(tr("How long camera frustums reach and how big light icons are in the viewer's 3D view, "
                                          "in scene units. Only the guides change: the scene's cameras and lights are not "
                                          "edited."));
    _viewer3DGuideSize->setMinimum(1e-3);
    _viewer3DGuideSize->setDisplayMinimum(0.1);
    _viewer3DGuideSize->setDisplayMaximum(100.);
    _viewersTab->addKnob(_viewer3DGuideSize);
    _viewer3DHandleSize = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Handle Size"));
    _viewer3DHandleSize->setName("viewer3DHandleSize");
    _viewer3DHandleSize->setHintToolTip(tr("How many times their usual size the transform handles are drawn in the viewer's 3D view. "
                                           "The 3D view's Bigger and Smaller Transform Handle shortcuts change it."));
    _viewer3DHandleSize->setMinimum(0.1);
    _viewer3DHandleSize->setDisplayMinimum(0.25);
    _viewer3DHandleSize->setDisplayMaximum(4.);
    _viewersTab->addKnob(_viewer3DHandleSize);
    _viewer3DSnap = AppManager::createKnob<KnobBool>(this, tr("Viewer 3D Snap"));
    _viewer3DSnap->setName("viewer3DSnap");
    _viewer3DSnap->setHintToolTip(tr("Whether drags of the transform handles in the viewer's 3D view snap, as the Viewer 3D Snap Mode says. "
                                     "Holding the 3D view's Snap (Hold) key turns it the other way while held; holding Ctrl during a drag "
                                     "snaps to increments either way."));
    _viewersTab->addKnob(_viewer3DSnap);
    _viewer3DSnapMode = AppManager::createKnob<KnobChoice>(this, tr("Viewer 3D Snap Mode"));
    _viewer3DSnapMode->setName("viewer3DSnapMode");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("grid", "Grid", tr("A move lands the handle on the 3D view's grid, at the spacing it is drawn with. "
                                                          "Turns and scales are free.")
                                                           .toStdString()));
        entries.push_back(ChoiceOption("increments", "Increments", tr("Moves, turns and scales go in steps of the translate, rotate and scale steps.").toStdString()));
        _viewer3DSnapMode->populateChoices(entries);
    }
    _viewer3DSnapMode->setHintToolTip(tr("What drags of the 3D view's transform handles snap to while snapping is on."));
    _viewersTab->addKnob(_viewer3DSnapMode);
    _viewer3DSnapTranslateStep = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Snap Translate Step"));
    _viewer3DSnapTranslateStep->setName("viewer3DSnapTranslateStep");
    _viewer3DSnapTranslateStep->setHintToolTip(tr("How far an increment snapped move steps, in the translate units of the value it changes."));
    _viewer3DSnapTranslateStep->setMinimum(1e-6);
    _viewer3DSnapTranslateStep->setDisplayMinimum(0.01);
    _viewer3DSnapTranslateStep->setDisplayMaximum(100.);
    _viewersTab->addKnob(_viewer3DSnapTranslateStep);
    _viewer3DSnapRotateStep = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Snap Rotate Step"));
    _viewer3DSnapRotateStep->setName("viewer3DSnapRotateStep");
    _viewer3DSnapRotateStep->setHintToolTip(tr("How far an increment snapped turn steps, in degrees."));
    _viewer3DSnapRotateStep->setMinimum(1e-3);
    _viewer3DSnapRotateStep->setDisplayMinimum(1.);
    _viewer3DSnapRotateStep->setDisplayMaximum(90.);
    _viewersTab->addKnob(_viewer3DSnapRotateStep);
    _viewer3DSnapScaleStep = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Snap Scale Step"));
    _viewer3DSnapScaleStep->setName("viewer3DSnapScaleStep");
    _viewer3DSnapScaleStep->setHintToolTip(tr("How far an increment snapped scale steps the factor the scale is multiplied by."));
    _viewer3DSnapScaleStep->setMinimum(1e-6);
    _viewer3DSnapScaleStep->setDisplayMinimum(0.01);
    _viewer3DSnapScaleStep->setDisplayMaximum(1.);
    _viewersTab->addKnob(_viewer3DSnapScaleStep);
    _viewerUVSnapGrid = AppManager::createKnob<KnobBool>(this, tr("Viewer UV Snap Grid"));
    _viewerUVSnapGrid->setName("viewerUVSnapGrid");
    _viewerUVSnapGrid->setHintToolTip(tr("Whether handle and pin drags in the viewer's UV view, while snapping is on, land on the uv grid "
                                         "spaced as the Viewer UV Snap Grid Spacing says."));
    _viewersTab->addKnob(_viewerUVSnapGrid);
    _viewerUVSnapPixel = AppManager::createKnob<KnobBool>(this, tr("Viewer UV Snap Pixel"));
    _viewerUVSnapPixel->setName("viewerUVSnapPixel");
    _viewerUVSnapPixel->setHintToolTip(tr("Whether handle and pin drags in the UV view, while snapping is on, land on the pixel corners of the texture: "
                                          "the Viewer UV Snap Pixel Width and Height when set, else the image the UV view shows. "
                                          "With neither, drags land on the grid instead."));
    _viewersTab->addKnob(_viewerUVSnapPixel);
    _viewerUVSnapTileEdge = AppManager::createKnob<KnobBool>(this, tr("Viewer UV Snap Tile Edge"));
    _viewerUVSnapTileEdge->setName("viewerUVSnapTileEdge");
    _viewerUVSnapTileEdge->setHintToolTip(tr("Whether handle and pin drags in the UV view, while snapping is on, land on a UDIM tile edge "
                                             "they come within a few screen pixels of."));
    _viewersTab->addKnob(_viewerUVSnapTileEdge);
    _viewerUVSnapPoint = AppManager::createKnob<KnobBool>(this, tr("Viewer UV Snap Point"));
    _viewerUVSnapPoint->setName("viewerUVSnapPoint");
    _viewerUVSnapPoint->setHintToolTip(tr("Whether GeoUVEdit handle drags in the UV view, while snapping is on, land on a uv the drag does not move "
                                          "when they come within a few screen pixels of it. It wins over the other targets. GeoUVFlatten "
                                          "pin drags do not snap to uvs."));
    _viewersTab->addKnob(_viewerUVSnapPoint);
    _viewerUVSnapGridSpacing = AppManager::createKnob<KnobDouble>(this, tr("Viewer UV Snap Grid Spacing"));
    _viewerUVSnapGridSpacing->setName("viewerUVSnapGridSpacing");
    _viewerUVSnapGridSpacing->setHintToolTip(tr("The spacing, in uv units, of the grid UV view drags snap to."));
    _viewerUVSnapGridSpacing->setMinimum(1e-6);
    _viewerUVSnapGridSpacing->setDisplayMinimum(0.001);
    _viewerUVSnapGridSpacing->setDisplayMaximum(1.);
    _viewersTab->addKnob(_viewerUVSnapGridSpacing);
    _viewerUVSnapPixelWidth = AppManager::createKnob<KnobInt>(this, tr("Viewer UV Snap Pixel Width"));
    _viewerUVSnapPixelWidth->setName("viewerUVSnapPixelWidth");
    _viewerUVSnapPixelWidth->setHintToolTip(tr("The texture width in pixels that UV view drags snap to the pixels of. "
                                               "0, with Viewer UV Snap Pixel Height 0, takes the image the UV view shows; 0 with the height set takes the height."));
    _viewerUVSnapPixelWidth->setMinimum(0);
    _viewerUVSnapPixelWidth->setDisplayMaximum(8192);
    _viewersTab->addKnob(_viewerUVSnapPixelWidth);
    _viewerUVSnapPixelHeight = AppManager::createKnob<KnobInt>(this, tr("Viewer UV Snap Pixel Height"));
    _viewerUVSnapPixelHeight->setName("viewerUVSnapPixelHeight");
    _viewerUVSnapPixelHeight->setHintToolTip(tr("The texture height in pixels that UV view drags snap to the pixels of. "
                                                "0, with Viewer UV Snap Pixel Width 0, takes the image the UV view shows; 0 with the width set takes the width."));
    _viewerUVSnapPixelHeight->setMinimum(0);
    _viewerUVSnapPixelHeight->setDisplayMaximum(8192);
    _viewersTab->addKnob(_viewerUVSnapPixelHeight);

    _viewer3DPolygonBudget = AppManager::createKnob<KnobBool>(this, tr("Viewer 3D Polygon Budget"));
    _viewer3DPolygonBudget->setName("viewer3DPolygonBudget");
    _viewer3DPolygonBudget->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamPolygonBudget) + tr(" A new Viewer starts from this.").toStdString());
    _viewersTab->addKnob(_viewer3DPolygonBudget);
    _viewer3DPolygonLimit = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Polygon Limit"));
    _viewer3DPolygonLimit->setName("viewer3DPolygonLimit");
    _viewer3DPolygonLimit->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamPolygonLimit) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DPolygonLimit->setMinimum(0);
    _viewer3DPolygonLimit->setDecimals(0);
    _viewer3DPolygonLimit->setIncrement(1.);
    _viewer3DPolygonLimit->setDisplayMinimum(0);
    _viewer3DPolygonLimit->setDisplayMaximum(100000000);
    _viewersTab->addKnob(_viewer3DPolygonLimit);
    _viewer3DLoadBudget = AppManager::createKnob<KnobBool>(this, tr("Viewer 3D Load Budget"));
    _viewer3DLoadBudget->setName("viewer3DLoadBudget");
    _viewer3DLoadBudget->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamLoadBudget) + tr(" A new Viewer starts from this.").toStdString());
    _viewersTab->addKnob(_viewer3DLoadBudget);
    _viewer3DLoadLimit = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Load Limit"));
    _viewer3DLoadLimit->setName("viewer3DLoadLimit");
    _viewer3DLoadLimit->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamLoadLimit) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DLoadLimit->setMinimum(0);
    _viewer3DLoadLimit->setDecimals(0);
    _viewer3DLoadLimit->setIncrement(1.);
    _viewer3DLoadLimit->setDisplayMinimum(0);
    _viewer3DLoadLimit->setDisplayMaximum(1000000000);
    _viewersTab->addKnob(_viewer3DLoadLimit);
    _viewer3DCountWholeScene = AppManager::createKnob<KnobBool>(this, tr("Viewer 3D Count Whole Scene"));
    _viewer3DCountWholeScene->setName("viewer3DCountWholeScene");
    _viewer3DCountWholeScene->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamCountWholeScene) + tr(" A new Viewer starts from this.").toStdString());
    _viewersTab->addKnob(_viewer3DCountWholeScene);
    _viewer3DCullDistance = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Cull Distance"));
    _viewer3DCullDistance->setName("viewer3DCullDistance");
    _viewer3DCullDistance->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamCullDistance) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DCullDistance->setMinimum(0.);
    _viewer3DCullDistance->setDisplayMinimum(0.);
    _viewer3DCullDistance->setDisplayMaximum(10000.);
    _viewersTab->addKnob(_viewer3DCullDistance);
    _viewer3DFractionDistance = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Fraction Distance"));
    _viewer3DFractionDistance->setName("viewer3DFractionDistance");
    _viewer3DFractionDistance->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamFractionDistance) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DFractionDistance->setMinimum(0.);
    _viewer3DFractionDistance->setDisplayMinimum(0.);
    _viewer3DFractionDistance->setDisplayMaximum(10000.);
    _viewersTab->addKnob(_viewer3DFractionDistance);
    _viewer3DFractionPercent = AppManager::createKnob<KnobDouble>(this, tr("Viewer 3D Fraction Percent"));
    _viewer3DFractionPercent->setName("viewer3DFractionPercent");
    _viewer3DFractionPercent->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamFractionPercent) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DFractionPercent->setMinimum(0.);
    _viewer3DFractionPercent->setMaximum(100.);
    _viewer3DFractionPercent->setDisplayMinimum(0.);
    _viewer3DFractionPercent->setDisplayMaximum(100.);
    _viewersTab->addKnob(_viewer3DFractionPercent);
    _viewer3DBudgetBoxes = AppManager::createKnob<KnobChoice>(this, tr("Viewer 3D Budget Boxes"));
    _viewer3DBudgetBoxes->setName("viewer3DBudgetBoxes");
    _viewer3DBudgetBoxes->setHintToolTip(ViewerInstance::getPolygonBudgetHint(kViewerParamBudgetBoxes) + tr(" A new Viewer starts from this.").toStdString());
    _viewer3DBudgetBoxes->populateChoices(ViewerInstance::getBudgetBoxesChoices());
    _viewersTab->addKnob(_viewer3DBudgetBoxes);
    _viewer3DTransformTarget = AppManager::createKnob<KnobChoice>(this, tr("Viewer 3D Transform Target"));
    _viewer3DTransformTarget->setName("viewer3DTransformTarget");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("owner", "Owner, Else Edit Node", tr("On a stage: the translate, rotate and scale of the node that made the prim, when it is in the "
                                                                            "viewed branch; otherwise the USDEditTransform whose panel is open and that targets the prim, "
                                                                            "or a new one. On geometry: the nearest enabled GeoTransform above the viewed node whose "
                                                                            "group is exactly the selection (an empty group moves everything). The search follows "
                                                                            "single geometry inputs only and stops at a node fed by several, such as a merge. "
                                                                            "Geometry has no fallback: when no GeoTransform matches, nothing moves.")
                                                                             .toStdString()));
        entries.push_back(ChoiceOption("openEdit", "Open Edit Node", tr("On a stage: the USDEditTransform whose panel is open, its pattern extended to the selection; "
                                                                        "a new one when no panel is open. On geometry: the handle of the GeoTransform, GeoUVProject "
                                                                        "or GeoPrimitive whose panel is open; nothing moves when no such panel is open.")
                                                                         .toStdString()));
        entries.push_back(ChoiceOption("alwaysEdit", "Always Edit Node", tr("On a stage: a USDEditTransform after the viewed node, reused while the selection stays the "
                                                                            "same. On geometry: the viewed GeoTransform when it is enabled and its group is exactly "
                                                                            "the selection; otherwise a new GeoTransform after the viewed node, grouping the "
                                                                            "selection, with its pivot at the centre of what it moves.")
                                                                             .toStdString()));
        _viewer3DTransformTarget->populateChoices(entries);
    }
    _viewer3DTransformTarget->setHintToolTip(tr("Where a drag of the viewer's 3D transform handles writes the change. A node the drag creates "
                                                "is inserted after the viewed node: on a stage a USDEditTransform whose pattern names the "
                                                "dragged prims, on geometry a GeoTransform whose group selects the dragged components. "
                                                "Each drag is one undo step."));
    _viewersTab->addKnob(_viewer3DTransformTarget);

    _viewer3DLighting = AppManager::createKnob<KnobChoice>(this, tr("Viewer 3D Lighting"));
    _viewer3DLighting->setName("viewer3DLighting");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("auto", "Auto", tr("The scene's lights when it has any, else a light at the camera.").toStdString()));
        entries.push_back(ChoiceOption("scene", "Scene Lights", tr("Only the scene's lights: a scene with none shows as USDRender renders it, its lit surfaces black in Storm and lit by the renderer's own world in Cycles and MoonRay.").toStdString()));
        entries.push_back(ChoiceOption("headlight", "Headlight", tr("Only a light at the camera.").toStdString()));
        _viewer3DLighting->populateChoices(entries);
    }
    _viewer3DLighting->setHintToolTip(tr("What lights the shaded mode of the viewer's 3D views, all of them alike. Also chosen from "
                                         "the 3D view's Display > Lighting menu."));
    _viewersTab->addKnob(_viewer3DLighting);

    _sceneStandInMode = AppManager::createKnob<KnobChoice>(this, tr("Scene Stand In Mode"));
    _sceneStandInMode->setName("sceneStandInMode");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("off", "Off", tr("The last full frame stays up while the view moves, and a new one starts as soon as the last ends.").toStdString()));
        entries.push_back(ChoiceOption("interaction", "During Interaction", tr("While the view tumbles, pans, zooms or resizes, and the last full frame took longer "
                                                                               "than the Scene Stand-In Budget, the view is cleared and shows the stand-in boxes "
                                                                               "instead, and no full frame starts. Once the view has been still for the Scene "
                                                                               "Stand-In Refill Delay, one full frame starts, and it replaces the boxes, all at "
                                                                               "once, when it is finished.")
                                                                                .toStdString()));
        entries.push_back(ChoiceOption("always", "Always", tr("The view only ever shows the stand-in boxes, moving or not, and never renders a full "
                                                              "frame, whatever its cost. Edits to the scene and to draw states update the boxes. "
                                                              "Switching back to another mode renders a full frame again.")
                                                               .toStdString()));
        _sceneStandInMode->populateChoices(entries);
    }
    _sceneStandInMode->setHintToolTip(tr("When the Storm view of a 3D viewer shows wireframe boxes in place of the scene, so that a scene "
                                         "too heavy to render at an interactive rate can still be moved around smoothly. The grid, "
                                         "guides, BBox rows and transform handles are drawn as usual over the boxes. A full frame "
                                         "already rendering when the view starts moving cannot be stopped: it finishes, and is not "
                                         "shown if the view has moved since."));
    _viewersTab->addKnob(_sceneStandInMode);

    _sceneStandInBudget = AppManager::createKnob<KnobInt>(this, tr("Scene Stand In Budget"));
    _sceneStandInBudget->setName("sceneStandInBudget");
    _sceneStandInBudget->setHintToolTip(tr("In milliseconds, how long a full frame of the 3D viewer may take before the During Interaction "
                                           "stand-in mode shows boxes while the view moves. A frame's time is from its start to the "
                                           "graphics card finishing it. Once over, the frames have to come in under four fifths of "
                                           "it to go back, so the view does not switch at every frame."));
    _sceneStandInBudget->setMinimum(1);
    _sceneStandInBudget->disableSlider();
    _viewersTab->addKnob(_sceneStandInBudget);

    _sceneStandInBoxes = AppManager::createKnob<KnobChoice>(this, tr("Scene Stand In Boxes"));
    _sceneStandInBoxes->setName("sceneStandInBoxes");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("models", "Per Model", tr("One box per model prim, whose kind is component, assembly or group. Models nest, and so "
                                                                 "do their boxes. A stage without models gets one per draw state row instead.")
                                                                  .toStdString()));
        entries.push_back(ChoiceOption("rows", "Per Draw State Row", tr("One box per row that has a draw state, and per row a Pass Through row boxes; with no draw "
                                                                        "state set, one per top-level prim.")
                                                                         .toStdString()));
        _sceneStandInBoxes->populateChoices(entries);
    }
    _sceneStandInBoxes->setHintToolTip(tr("What the 3D viewer's stand-in draws a box around. The boxes are measured in the background, "
                                          "an unloaded payload's from its authored extents hint, and drawn all at once however many "
                                          "there are. A row hidden by its draw state has no box."));
    _viewersTab->addKnob(_sceneStandInBoxes);

    _sceneStandInRefillDelay = AppManager::createKnob<KnobInt>(this, tr("Scene Stand In Refill Delay"));
    _sceneStandInRefillDelay->setName("sceneStandInRefillDelay");
    _sceneStandInRefillDelay->setHintToolTip(tr("In milliseconds, how long the 3D viewer's view has to stay still after a move before the full "
                                                "frame that replaces the stand-in boxes starts."));
    _sceneStandInRefillDelay->setMinimum(0);
    _sceneStandInRefillDelay->disableSlider();
    _viewersTab->addKnob(_sceneStandInRefillDelay);
} // Settings::initializeKnobsViewers

void
Settings::initializeKnobsNodeGraph()
{
    /////////// Nodegraph tab
    _nodegraphTab = AppManager::createKnob<KnobPage>( this, tr("Nodegraph") );

    _autoScroll = AppManager::createKnob<KnobBool>( this, tr("Auto Scroll") );
    _autoScroll->setName("autoScroll");
    _autoScroll->setHintToolTip( tr("When checked the node graph will auto scroll if you move a node outside the current graph view.") );
    _nodegraphTab->addKnob(_autoScroll);

    _autoTurbo = AppManager::createKnob<KnobBool>(this, tr("Auto Turbo"));
    _autoTurbo->setName("autoTurbo");
    _autoTurbo->setHintToolTip( tr("When checked the Turbo-mode will be enabled automatically when playback is started and disabled "
                                   "when finished.") );
    _nodegraphTab->addKnob(_autoTurbo);

    _snapNodesToConnections = AppManager::createKnob<KnobBool>(this, tr("Enable Snap To Node"));
    _snapNodesToConnections->setName("enableSnapToNode");
    _snapNodesToConnections->setHintToolTip( tr("When moving nodes on the node graph, snap to positions where they are lined up "
                                                "with the inputs and output nodes.") );
    _nodegraphTab->addKnob(_snapNodesToConnections);

    _createLinkWithAnchor = AppManager::createKnob<KnobBool>(this, tr("Create Link With Anchor"));
    _createLinkWithAnchor->setName("createLinkWithAnchor");
    _createLinkWithAnchor->setHintToolTip(tr("When checked, creating an anchor also creates one link under it."));
    _nodegraphTab->addKnob(_createLinkWithAnchor);

    _maxUndoSteps = AppManager::createKnob<KnobInt>(this, tr("Max Undo Steps"));
    _maxUndoSteps->setName("maxUndoSteps");
    _maxUndoSteps->disableSlider();
    _maxUndoSteps->setMinimum(0);
    _maxUndoSteps->setHintToolTip(tr("Number of edits kept in the project window's undo history. "
                                     "Past this limit, the oldest edits are dropped, "
                                     "allowing to re-use the RAM for other purposes."));
    _nodegraphTab->addKnob(_maxUndoSteps);

    _pipeWidth = AppManager::createKnob<KnobInt>(this, tr("Pipe Width"));
    _pipeWidth->setName("pipeWidth");
    _pipeWidth->setHintToolTip(tr("The width in pixels of the pipes between nodes, connected or not. Arrowheads are sized "
                                  "in multiples of it, and the distance from which a pipe can be grabbed grows with it."));
    _pipeWidth->disableSlider();
    _pipeWidth->setMinimum(1);
    _nodegraphTab->addKnob(_pipeWidth);

    _arrowheadWidth = AppManager::createKnob<KnobDouble>(this, tr("Arrowhead Width"));
    _arrowheadWidth->setName("arrowheadWidth");
    _arrowheadWidth->setHintToolTip(tr("How wide the arrowhead at the end of a pipe is across its base, as a multiple of the "
                                       "Pipe Width. A pipe can be grabbed from anywhere on its arrowhead."));
    _arrowheadWidth->disableSlider();
    _arrowheadWidth->setMinimum(1.);
    _nodegraphTab->addKnob(_arrowheadWidth);

    _arrowheadLength = AppManager::createKnob<KnobDouble>(this, tr("Arrowhead Length"));
    _arrowheadLength->setName("arrowheadLength");
    _arrowheadLength->setHintToolTip(tr("How long the arrowhead at the end of a pipe is from its tip to its base, as a multiple "
                                        "of the Pipe Width."));
    _arrowheadLength->disableSlider();
    _arrowheadLength->setMinimum(1.);
    _nodegraphTab->addKnob(_arrowheadLength);

    _disconnectedArrowLength = AppManager::createKnob<KnobInt>(this, tr("Disconnected Arrow Length"));
    _disconnectedArrowLength->setName("disconnectedArrowLength");
    _disconnectedArrowLength->setHintToolTip(tr("The length in pixels of a disconnected node input arrow."));
    _disconnectedArrowLength->disableSlider();
    _disconnectedArrowLength->setMinimum(0);
    _nodegraphTab->addKnob(_disconnectedArrowLength);

    _outputStubLength = AppManager::createKnob<KnobInt>(this, tr("Output Stub Length"));
    _outputStubLength->setName("outputStubLength");
    _outputStubLength->setHintToolTip(tr("How far in pixels the output stub of the Arrow output style reaches below the node. The "
                                         "nub of the Nub style is sized from it too."));
    _outputStubLength->disableSlider();
    _outputStubLength->setMinimum(1);
    _nodegraphTab->addKnob(_outputStubLength);

    _outputStyle = AppManager::createKnob<KnobChoice>(this, tr("Output Style"));
    _outputStyle->setName("outputStyle");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("arrow", "Arrow", tr("A short pipe with an arrow head, Output Stub Length long, shown "
                                                            "while the node feeds nothing.")
                                                             .toStdString()));
        entries.push_back(ChoiceOption("nub", "Nub", tr("A filled half circle under the node's bottom edge, sized from the "
                                                        "Output Stub Length, shown whether or not the node feeds anything.")
                                                         .toStdString()));
        _outputStyle->populateChoices(entries);
    }
    _outputStyle->setHintToolTip(tr("How the output of a node is drawn. Either one is grabbed to drag a new connection from the "
                                    "node; the nub also adds a connection to a node that already feeds others."));
    _nodegraphTab->addKnob(_outputStyle);

    _useInputAForMergeAutoConnect = AppManager::createKnob<KnobBool>(this, tr("Merge Connect To A"));
    _useInputAForMergeAutoConnect->setName("mergeConnectToA");
    _useInputAForMergeAutoConnect->setHintToolTip(tr("If checked, upon creation of a new Merge node, or any other node with inputs named "
                                                     "A and B, input A is be preferred "
                                                     "for auto-connection. When the node is disabled, B is always output, whether this is checked or not."));
    _nodegraphTab->addKnob(_useInputAForMergeAutoConnect);

    _showLinkLines = AppManager::createKnob<KnobBool>(this, tr("Show Link Lines"));
    _showLinkLines->setName("showLinkLines");
    _showLinkLines->setHintToolTip(tr("When checked, the node graph draws a dashed line between nodes whose parameters are linked, "
                                      "and a solid line between Linked Nodes. The \"Show Link Lines\" action of the node graph "
                                      "can still hide them for the session."));
    _nodegraphTab->addKnob(_showLinkLines);

    _showExpressionLines = AppManager::createKnob<KnobBool>(this, tr("Show Expression Lines"));
    _showExpressionLines->setName("showExpressionLines");
    _showExpressionLines->setHintToolTip(tr("When checked, the node graph draws an arrow from a node to each node whose parameters "
                                            "its expressions read. The \"Show Link Lines\" action of the node graph can still "
                                            "hide them for the session."));
    _nodegraphTab->addKnob(_showExpressionLines);

    _showGpuRegions = AppManager::createKnob<KnobBool>(this, tr("Show GPU Regions"));
    _showGpuRegions->setName("showGPURegions");
    _showGpuRegions->setHintToolTip(tr("When checked, the node graph outlines the regions of the active viewer's last render "
                                       "that stay resident on the GPU, marks each pipe where a region ends with a red X and "
                                       "the reason, and fades nodes that computed no pixels in that render because their "
                                       "image came from the cache or they passed their input through. With GPU compute off "
                                       "or no GPU, it draws nothing. The \"Show GPU Regions\" action of the node graph "
                                       "toggles the same setting."));
    _nodegraphTab->addKnob(_showGpuRegions);

    _nodeStylesSeparator = AppManager::createKnob<KnobSeparator>(this, tr("Node Styles"));
    _nodeStylesSeparator->setName("nodeStylesSeparator");
    _nodegraphTab->addKnob(_nodeStylesSeparator);

    _pipeShape = AppManager::createKnob<KnobChoice>(this, tr("Pipe Shape"));
    _pipeShape->setName("pipeShape");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("straight", "Straight", tr("A straight line between the two connectors.").toStdString()));
        entries.push_back(ChoiceOption("bezier", "Bezier", tr("A curve that leaves and enters each connector along its direction.").toStdString()));
        _pipeShape->populateChoices(entries);
    }
    _pipeShape->setHintToolTip(tr("How a pipe is drawn when either of its nodes is drawn in the Flow style, or shows its "
                                  "ports inside a shader or material network. Pipes between two Classic nodes are always "
                                  "straight."));
    _nodegraphTab->addKnob(_pipeShape);

    {
        std::vector<ChoiceOption> styles;
        styles.push_back(ChoiceOption("classic", "Classic", tr("A box holding the name, with inputs arriving from around it and the "
                                                               "output leaving from below.")
                                                                .toStdString()));
        styles.push_back(ChoiceOption("vertical", "Flow", tr("A compact body with the name beside it, inputs entering from the "
                                                             "top, masks from the right and the output leaving from the bottom.")
                                                              .toStdString()));
        const struct {
            KnobChoicePtr* knob;
            const char* name;
            QString label;
            QString family;
        } families[] = {
            { &_imageNodeStyle, "imageNodeStyle", tr("Image Node Style"), tr("image nodes, and every node that is neither a USD nor a geometry node") },
            { &_usdNodeStyle, "usdNodeStyle", tr("USD Node Style"), tr("USD nodes") },
            { &_geometryNodeStyle, "geometryNodeStyle", tr("Geometry Node Style"), tr("geometry nodes: meshes, curves, points, volumes, particles and the loops and solvers that work on them") },
        };
        for (const auto& family : families) {
            *family.knob = AppManager::createKnob<KnobChoice>(this, family.label);
            (*family.knob)->setName(family.name);
            (*family.knob)->populateChoices(styles);
            (*family.knob)->setHintToolTip(tr("How the node graph draws %1. Dots and Backdrops keep their own look, and the "
                                              "nodes inside a shader or material network always show their ports. Changing it "
                                              "redraws the open graphs; node positions are kept.")
                                               .arg(family.family));
            _nodegraphTab->addKnob(*family.knob);
        }
    }

    _verticalInputNames = AppManager::createKnob<KnobChoice>(this, tr("Vertical Input Names"));
    _verticalInputNames->setName("verticalInputNames");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("always", "Always", tr("The names of the unconnected inputs are always shown, past their connectors.").toStdString()));
        entries.push_back(ChoiceOption("hover", "Hover", tr("The name of a connector is shown while the pointer is over it.").toStdString()));
        _verticalInputNames->populateChoices(entries);
    }
    _verticalInputNames->setHintToolTip(tr("When the nodes drawn in the Flow (vertical) style show the names of their unconnected inputs. "
                                           "The Ports style always shows the names of its ports."));
    _nodegraphTab->addKnob(_verticalInputNames);
    _shapedNodeIconPlacement = AppManager::createKnob<KnobChoice>(this, tr("Shaped Node Icon Placement"));
    _shapedNodeIconPlacement->setName("shapedNodeIconPlacement");
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("centred", "Centred", tr("The icon in the middle of the body, the name beside it on the right.").toStdString()));
        entries.push_back(ChoiceOption("beside", "Beside", tr("The icon beside the body on the left, the name inside it.").toStdString()));
        entries.push_back(ChoiceOption("none", "None", tr("No icon, the name inside the body.").toStdString()));
        _shapedNodeIconPlacement->populateChoices(entries);
    }
    _shapedNodeIconPlacement->setHintToolTip(tr("Where a node whose body is not a box, such as the diamond of a Switch, shows its "
                                                "plug-in icon. Other nodes keep the icon in a column down the left of the body. "
                                                "Changing it redraws the open graphs; node positions are kept."));
    _nodegraphTab->addKnob(_shapedNodeIconPlacement);

    _tabMenuSeparator = AppManager::createKnob<KnobSeparator>(this, tr("Tab menu"));
    _tabMenuSeparator->setName("tabMenuSeparator");
    _nodegraphTab->addKnob(_tabMenuSeparator);

    _tabMenuSearchModes = AppManager::createKnob<KnobChoice>(this, tr("Tab Menu Search Modes"));
    _tabMenuSearchModes->setName("tabMenuSearchModes");
    {
        // Each option ID is a list of tabtabtab mode names that the tab menu's Python adapter splits on ","
        // and passes to tabtabtab as its space-mode order, so the IDs must match tabtabtab's names exactly.
        const QString anchored = tr("Anchored fuzzy");
        const QString nonAnchored = tr("Non-anchored fuzzy");
        const QString consecutive = tr("Consecutive");
        const QString separator = QString::fromUtf8(" / ");
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("anchored_fuzzy,non_anchored_fuzzy,consecutive",
                                       (anchored + separator + nonAnchored + separator + consecutive).toStdString(), ""));
        entries.push_back(ChoiceOption("anchored_fuzzy,consecutive,non_anchored_fuzzy",
                                       (anchored + separator + consecutive + separator + nonAnchored).toStdString(), ""));
        entries.push_back(ChoiceOption("non_anchored_fuzzy,anchored_fuzzy,consecutive",
                                       (nonAnchored + separator + anchored + separator + consecutive).toStdString(), ""));
        entries.push_back(ChoiceOption("non_anchored_fuzzy,consecutive,anchored_fuzzy",
                                       (nonAnchored + separator + consecutive + separator + anchored).toStdString(), ""));
        entries.push_back(ChoiceOption("consecutive,anchored_fuzzy,non_anchored_fuzzy",
                                       (consecutive + separator + anchored + separator + nonAnchored).toStdString(), ""));
        entries.push_back(ChoiceOption("consecutive,non_anchored_fuzzy,anchored_fuzzy",
                                       (consecutive + separator + nonAnchored + separator + anchored).toStdString(), ""));
        _tabMenuSearchModes->populateChoices(entries);
    }
    _tabMenuSearchModes->setHintToolTip(tr("The search mode the tab menu uses for a query with no leading space, one leading space "
                                           "and two leading spaces, in that order. A query that starts with [ also searches the "
                                           "category.\n\n"
                                           "Anchored fuzzy: the letters you type must appear in order, starting from the first "
                                           "letter of the node name. \"blr\" finds \"Blur\" but not \"DirBlur\".\n\n"
                                           "Non-anchored fuzzy: the letters you type must appear in order, but can start anywhere "
                                           "in the node name. \"blr\" finds both \"Blur\" and \"DirBlur\".\n\n"
                                           "Consecutive: the letters you type must appear as one unbroken run anywhere in the "
                                           "node name. \"blur\" finds both \"Blur\" and \"DirBlur\", while \"blr\" finds neither, "
                                           "because its letters are not adjacent."));
    _nodegraphTab->addKnob(_tabMenuSearchModes);

    _tabMenuScroll = AppManager::createKnob<KnobBool>(this, tr("Tab Menu Scroll"));
    _tabMenuScroll->setName("tabMenuScroll");
    _tabMenuScroll->setHintToolTip(tr("When checked, the tab menu keeps more matches than fit in its window, and you can scroll "
                                      "or use the arrow keys to reach the rest. When unchecked, only the first screenful of "
                                      "matches is kept. Takes effect the next time the tab menu opens."));
    _nodegraphTab->addKnob(_tabMenuScroll);
} // Settings::initializeKnobsNodeGraph

void
Settings::initializeKnobsCaching()
{
    /////////// Caching tab
    _cachingTab = AppManager::createKnob<KnobPage>( this, tr("Caching") );

    _cacheAdmissionPolicy = AppManager::createKnob<KnobChoice>(this, tr("Cache Admission Policy"));
    _cacheAdmissionPolicy->setName("cacheAdmissionPolicy");
    {
        std::vector<ChoiceOption> entries;
        assert(entries.size() == (int)CacheRetention::eAdmissionPolicyAll);
        entries.push_back(ChoiceOption("all",
                                       tr("All").toStdString(),
                                       tr("Store the output of every node. Nothing is evicted until the cache needs room.").toStdString()));
        assert(entries.size() == (int)CacheRetention::eAdmissionPolicyPriorityFloor);
        entries.push_back(ChoiceOption("priorityFloor",
                                       tr("Priority Floor").toStdString(),
                                       tr("Store an output only when something asks for it: the node is on the active viewer's branch, feeds a recently edited node or an open panel, "
                                          "was slow to render, has \"Force caching\" checked, or its output is read more than once.")
                                           .toStdString()));
        _cacheAdmissionPolicy->populateChoices(entries);
    }
    _cacheAdmissionPolicy->setHintToolTip(tr("Advanced. Which node outputs may enter the cache; the default is All. An output stored earlier serves a render under either policy. "
                                             "The NATRON_CACHE_ADMISSION environment variable (all or priorityFloor) takes precedence over this setting."));
    _cachingTab->addKnob(_cacheAdmissionPolicy);

    _maxRAMPercent = AppManager::createKnob<KnobInt>(this, tr("Max RAM Percent"));
    _maxRAMPercent->setName("maxRAMPercent");
    _maxRAMPercent->disableSlider();
    _maxRAMPercent->setMinimum(0);
    _maxRAMPercent->setMaximum(100);
    QString ramHint(tr("This setting indicates the percentage of the total RAM which can be used by the memory caches, images and deep images alike. "
                       "This system has %1 of RAM.")
                        .arg(printAsRAM(getSystemTotalRAM())));
    if ( isApplication32Bits() && (getSystemTotalRAM() > 4ULL * 1024ULL * 1024ULL * 1024ULL) ) {
        ramHint.append( QString::fromUtf8("\n") );
        ramHint.append( tr("The version of %1 you are running is 32 bits, which means the available RAM "
                           "is limited to 4GiB. The amount of RAM used for caching is 4GiB * MaxRamPercent.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    }

    _maxRAMPercent->setHintToolTip(ramHint);
    _maxRAMPercent->setAddNewLine(false);
    _cachingTab->addKnob(_maxRAMPercent);

    _maxRAMLabel = AppManager::createKnob<KnobString>( this, std::string() );
    _maxRAMLabel->setName("maxRamLabel");
    _maxRAMLabel->setIsPersistent(false);
    _maxRAMLabel->setAsLabel();
    _cachingTab->addKnob(_maxRAMLabel);

    _unreachableRAMPercent = AppManager::createKnob<KnobInt>(this, tr("Unreachable RAM Percent"));
    _unreachableRAMPercent->setName("unreachableRAMPercent");
    _unreachableRAMPercent->disableSlider();
    _unreachableRAMPercent->setMinimum(0);
    _unreachableRAMPercent->setMaximum(90);
    _unreachableRAMPercent->setHintToolTip(tr("This determines how much RAM should be kept free for other applications "
                                              "running on the same system, as a percentage of the total RAM. "
                                              "When this limit is reached, the caches start recycling memory instead of growing. "
                                              //"A reasonable value should be set for it allowing the caches to stay in physical RAM " // users don't understand what swap is
                                              //"and avoid being swapped-out on disk. "
                                              "This value should reflect the amount of memory "
                                              "you want to keep available on your computer for other usage. "
                                              "A low value may result in a massive slowdown and high disk usage."));
    _unreachableRAMPercent->setAddNewLine(false);
    _cachingTab->addKnob(_unreachableRAMPercent);
    _unreachableRAMLabel = AppManager::createKnob<KnobString>( this, std::string() );
    _unreachableRAMLabel->setName("unreachableRAMLabel");
    _unreachableRAMLabel->setIsPersistent(false);
    _unreachableRAMLabel->setAsLabel();
    _cachingTab->addKnob(_unreachableRAMLabel);

    _maxViewerDiskCacheGB = AppManager::createKnob<KnobInt>(this, tr("Max Viewer Disk Cache"));
    _maxViewerDiskCacheGB->setName("maxViewerDiskCache");
    _maxViewerDiskCacheGB->disableSlider();
    _maxViewerDiskCacheGB->setMinimum(0);
    _maxViewerDiskCacheGB->setMaximum(100);
    _maxViewerDiskCacheGB->setHintToolTip( tr("The maximum size that may be used by the playback cache on disk (in GiB)") );
    _cachingTab->addKnob(_maxViewerDiskCacheGB);

    _maxDiskCacheNodeGB = AppManager::createKnob<KnobInt>(this, tr("Max Disk Cache Node"));
    _maxDiskCacheNodeGB->setName("maxDiskCacheNode");
    _maxDiskCacheNodeGB->disableSlider();
    _maxDiskCacheNodeGB->setMinimum(0);
    _maxDiskCacheNodeGB->setMaximum(100);
    _maxDiskCacheNodeGB->setHintToolTip(tr("The space that the outputs of DiskCache nodes may take in the disk tier (in GiB), apart from the disk tier's own size. "
                                           "Past it, an output is not kept on disk and a warning is logged once."));
    _cachingTab->addKnob(_maxDiskCacheNodeGB);

    _maxGeometryCacheGB = AppManager::createKnob<KnobInt>(this, tr("Max Geometry Cache"));
    _maxGeometryCacheGB->setName("maxGeometryCache");
    _maxGeometryCacheGB->disableSlider();
    _maxGeometryCacheGB->setMinimum(0);
    _maxGeometryCacheGB->setMaximum(100);
    _maxGeometryCacheGB->setHintToolTip(tr("The maximum size that may be used in RAM by the geometry cache (in GiB). "
                                           "This is a separate budget from the image caches above, "
                                           "so that large geometry cannot evict them."));
    _cachingTab->addKnob(_maxGeometryCacheGB);

    _diskCachePath = AppManager::createKnob<KnobPath>(this, tr("Disk Cache Path"));
    _diskCachePath->setName("diskCachePath");
    _diskCachePath->setMultiPath(false);

    QString defaultLocation = StandardPaths::writableLocation(StandardPaths::eStandardLocationCache);
    QString diskCacheTt( tr("WARNING: Changing this parameter requires a restart of the application. \n"
                            "This points to the location where %1 on-disk caches will be. "
                            "This variable should point to your fastest disk. This parameter can be "
                            "overridden by the value of the environment variable %2.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ).arg( QString::fromUtf8(NATRON_DISK_CACHE_PATH_ENV_VAR) ) );

    QString diskCacheTt2( tr("If the parameter is left empty or the location set is invalid, "
                             "the default location will be used. The default location is: %1").arg(defaultLocation) );

    _diskCachePath->setHintToolTip( diskCacheTt + QLatin1Char('\n') + diskCacheTt2 );
    _cachingTab->addKnob(_diskCachePath);

    _diskTierLocation = AppManager::createKnob<KnobPath>(this, tr("Disk Tier Location"));
    _diskTierLocation->setName("diskTierLocation");
    _diskTierLocation->setMultiPath(false);
    _diskTierLocation->setHintToolTip(tr("WARNING: Changing this parameter requires a restart of the application.\n"
                                         "The directory holding rendered images that left RAM, shared with every "
                                         "other %1 session pointing at it, on this machine or on a network filesystem. "
                                         "If the parameter is left empty or the location cannot be used, the default "
                                         "location is used: %2")
                                          .arg(QString::fromUtf8(NATRON_APPLICATION_NAME))
                                          .arg(QString::fromUtf8(defaultDiskTierLocation().c_str())));
    _cachingTab->addKnob(_diskTierLocation);

    _diskTierSize = AppManager::createKnob<KnobInt>(this, tr("Disk Tier Size"));
    _diskTierSize->setName("diskTierSize");
    _diskTierSize->disableSlider();
    _diskTierSize->setMinimum(0);
    _diskTierSize->setHintToolTip(tr("The maximum size of the disk tier, in GiB. It never takes more than a quarter of "
                                     "the free space of its filesystem. Setting 0 turns the tier off; turning it back "
                                     "on requires a restart of the application."));
    _cachingTab->addKnob(_diskTierSize);

    _wipeDiskCache = AppManager::createKnob<KnobButton>( this, tr("Wipe Disk Cache") );
    _wipeDiskCache->setHintToolTip( tr("Cleans-up all caches, deleting all folders that may contain cached data. "
                                       "This is provided in case %1 lost track of cached images "
                                       "for some reason.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _cachingTab->addKnob(_wipeDiskCache);
} // Settings::initializeKnobsCaching

void
Settings::initializeKnobsPlugins()
{
    _pluginsTab = AppManager::createKnob<KnobPage>(this, tr("Plugins"));
    _pluginsTab->setName("plugins");

#if defined(__linux__) || defined(__FreeBSD__)
    std::string searchPath("/usr/OFX/Plugins");
#elif defined(__APPLE__)
    std::string searchPath("/Library/OFX/Plugins");
#elif defined(WINDOWS)

    std::wstring basePath = std::wstring( OFX::Host::PluginCache::getStdOFXPluginPath() );
    basePath.append( std::wstring(L" and C:\\Program Files\\Common Files\\OFX\\Plugins") );
    std::string searchPath = StrUtils::utf16_to_utf8(basePath);

#endif

    _loadBundledPlugins = AppManager::createKnob<KnobBool>(this, tr("Use Bundled Plugins"));
    _loadBundledPlugins->setName("useBundledPlugins");
    _loadBundledPlugins->setHintToolTip( tr("When checked, %1 also uses the plug-ins bundled "
                                            "with the binary distribution.\n"
                                            "When unchecked, only system-wide plug-ins found in are loaded (more information can be "
                                            "found in the help for the \"Extra plug-ins search paths\" setting).").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _pluginsTab->addKnob(_loadBundledPlugins);

    _preferBundledPlugins = AppManager::createKnob<KnobBool>(this, tr("Prefer Bundled Plugins"));
    _preferBundledPlugins->setName("preferBundledPlugins");
    _preferBundledPlugins->setHintToolTip(tr("When checked, and if \"Use Bundled Plugins\" is also checked, plug-ins bundled with the %1 binary distribution will take precedence over system-wide plug-ins "
                                             "if they have the same internal ID.")
                                              .arg(QString::fromUtf8(NATRON_APPLICATION_NAME)));
    _pluginsTab->addKnob(_preferBundledPlugins);

    _useStdOFXPluginsLocation = AppManager::createKnob<KnobBool>(this, tr("Use Standard OFX Plugins Location"));
    _useStdOFXPluginsLocation->setName("useStandardOFXPluginsLocation");
    _useStdOFXPluginsLocation->setHintToolTip( tr("When checked, %1 also uses the OpenFX plug-ins found in the default location (%2).").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ).arg( QString::fromUtf8( searchPath.c_str() ) ) );
    _pluginsTab->addKnob(_useStdOFXPluginsLocation);

    _extraPluginPaths = AppManager::createKnob<KnobPath>(this, tr("Extra Plugins Search Paths"));
    _extraPluginPaths->setName("extraPluginsSearchPaths");
    _extraPluginPaths->setHintToolTip(tr("Extra search paths where %1 should scan for OpenFX plug-ins. "
                                         "Extra plug-ins search paths can also be specified using the OFX_PLUGIN_PATH environment variable.\n"
                                         "The priority order for system-wide plug-ins, from high to low, is:\n"
                                         "- plugins bundled with the binary distribution of %1 (if \"Prefer Bundled Plugins\" "
                                         "is checked)\n"
                                         "- plug-ins found in OFX_PLUGIN_PATH\n"
                                         "- plug-ins found in %2 (if \"Use Standard OFX Plugins Location\" is checked)\n"
                                         "- plugins bundled with the binary distribution of %1 (if \"Prefer Bundled Plugins\" "
                                         "is not checked)\n"
                                         "Any change will take effect on the next launch of %1.")
                                          .arg(QString::fromUtf8(NATRON_APPLICATION_NAME))
                                          .arg(QString::fromUtf8(searchPath.c_str())));
    _extraPluginPaths->setMultiPath(true);
    _pluginsTab->addKnob(_extraPluginPaths);

    _templatesPluginPaths = AppManager::createKnob<KnobPath>(this, tr("Group Plugins Search Path"));
    _templatesPluginPaths->setName("groupPluginsSearchPath");
    _templatesPluginPaths->setHintToolTip( tr("Search path where %1 should scan for Python group scripts (PyPlugs). "
                                              "The search paths for groups can also be specified using the "
                                              "NATRON_PLUGIN_PATH environment variable.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _templatesPluginPaths->setMultiPath(true);
    _pluginsTab->addKnob(_templatesPluginPaths);

} // Settings::initializeKnobsPlugins

void
Settings::initializeKnobsPython()
{
    _pythonPage = AppManager::createKnob<KnobPage>( this, tr("Python") );

    _onProjectCreated = AppManager::createKnob<KnobString>(this, tr("After Project Created"));
    _onProjectCreated->setName("afterProjectCreated");
    _onProjectCreated->setHintToolTip( tr("Callback called once a new project is created (this is never called "
                                          "when \"After project loaded\" is called.)\n"
                                          "The signature of the callback is: callback(app) where:\n"
                                          "- app: points to the current application instance\n") );
    _pythonPage->addKnob(_onProjectCreated);

    _defaultOnProjectLoaded = AppManager::createKnob<KnobString>(this, tr("Default After Project Loaded"));
    _defaultOnProjectLoaded->setName("defaultAfterProjectLoaded");
    _defaultOnProjectLoaded->setHintToolTip( tr("The default afterProjectLoad callback that will be set for new projects.") );
    _pythonPage->addKnob(_defaultOnProjectLoaded);

    _defaultOnProjectSave = AppManager::createKnob<KnobString>(this, tr("Default Before Project Save"));
    _defaultOnProjectSave->setName("defaultBeforeProjectSave");
    _defaultOnProjectSave->setHintToolTip( tr("The default beforeProjectSave callback that will be set for new projects.") );
    _pythonPage->addKnob(_defaultOnProjectSave);

    _defaultOnProjectClose = AppManager::createKnob<KnobString>(this, tr("Default Before Project Close"));
    _defaultOnProjectClose->setName("defaultBeforeProjectClose");
    _defaultOnProjectClose->setHintToolTip( tr("The default beforeProjectClose callback that will be set for new projects.") );
    _pythonPage->addKnob(_defaultOnProjectClose);

    _defaultOnNodeCreated = AppManager::createKnob<KnobString>(this, tr("Default After Node Created"));
    _defaultOnNodeCreated->setName("defaultAfterNodeCreated");
    _defaultOnNodeCreated->setHintToolTip( tr("The default afterNodeCreated callback that will be set for new projects.") );
    _pythonPage->addKnob(_defaultOnNodeCreated);

    _defaultOnNodeDelete = AppManager::createKnob<KnobString>(this, tr("Default Before Node Removal"));
    _defaultOnNodeDelete->setName("defaultBeforeNodeRemoval");
    _defaultOnNodeDelete->setHintToolTip( tr("The default beforeNodeRemoval callback that will be set for new projects.") );
    _pythonPage->addKnob(_defaultOnNodeDelete);

    _loadPyPlugsFromPythonScript = AppManager::createKnob<KnobBool>(this, tr("Load From Py File"));
    _loadPyPlugsFromPythonScript->setName("loadFromPyFile");
    _loadPyPlugsFromPythonScript->setHintToolTip( tr("When checked, if a project contains a PyPlug, it will try to first load the PyPlug "
                                                     "from the .py file. If the version of the PyPlug has changed Natron will ask you "
                                                     "whether you want to upgrade to the new version of the PyPlug in your project. "
                                                     "If the .py file is not found, it will fallback to the same behavior "
                                                     "as when this option is unchecked. When unchecked the PyPlug will load as a regular group "
                                                     "with the information embedded in the project file.") );
    _loadPyPlugsFromPythonScript->setDefaultValue(true);
    _pythonPage->addKnob(_loadPyPlugsFromPythonScript);

    _echoVariableDeclarationToPython = AppManager::createKnob<KnobBool>(this, tr("Print Auto Declared Vars"));
    _echoVariableDeclarationToPython->setName("printAutoDeclaredVars");
    _echoVariableDeclarationToPython->setHintToolTip( tr("When checked, %1 will print in the Script Editor all variables that are "
                                                         "automatically declared, such as the app variable or node attributes.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
    _pythonPage->addKnob(_echoVariableDeclarationToPython);
} // initializeKnobs

void
Settings::setCachingLabels()
{
    int maxTotalRam = _maxRAMPercent->getValue();
    U64 systemTotalRam = getSystemTotalRAM();
    U64 maxRAM = (U64)( ( (double)maxTotalRam / 100. ) * systemTotalRam );

    _maxRAMLabel->setValue( printAsRAM(maxRAM).toStdString() );
    _unreachableRAMLabel->setValue( printAsRAM( (double)systemTotalRam * ( (double)_unreachableRAMPercent->getValue() / 100. ) ).toStdString() );
}

void
Settings::setDefaultValues()
{
    beginChanges();

    // General
    _checkForUpdates->setDefaultValue(false);
    _autoSaveUnSavedProjects->setDefaultValue(true);
    _autoSaveDelay->setDefaultValue(5, 0);
    _saveVersions->setDefaultValue(1);
    _hostName->setDefaultValue(0);
    _customHostName->setDefaultValue(NATRON_ORGANIZATION_DOMAIN_TOPLEVEL "." NATRON_ORGANIZATION_DOMAIN_SUB "." NATRON_APPLICATION_NAME);

    // General/Threading
    _numberOfThreads->setDefaultValue(0, 0);
    _numberOfParallelRenders->setDefaultValue(0, 0);
    _useThreadPool->setDefaultValue(true);
    _nThreadsPerEffect->setDefaultValue(0);
    _queueRenders->setDefaultValue(false);

    // General/Rendering
    _pluginUseImageCopyForSource->setDefaultValue(false);
    _activateRGBSupport->setDefaultValue(true);
    _activateTransformConcatenationSupport->setDefaultValue(true);

    // General/GPU
    _gpuComputeMode->setDefaultValue((int)eGpuComputeModeAuto);
    _gpuDevice->setDefaultValue(0);
    _gpuMemoryBudgetMB->setDefaultValue(0);
    _gpuTextureBudget->setDefaultValue(0);

    // General/Projects setup
    _firstReadSetProjectFormat->setDefaultValue(true);
    _developRawOnRead->setDefaultValue(true);
    _developRawDemosaic->setDefaultValue(0);
    _developRawDenoise->setDefaultValue(false);
    _photoDefaultTemplate->setDefaultValue(0);
    _photoBackgroundThumbnails->setDefaultValue(true);
    _autoPreviewEnabledForNewProjects->setDefaultValue(true, 0);
    _fixPathsOnProjectPathChanged->setDefaultValue(true);

    // General/Documentation
    _wwwServerPort->setDefaultValue(0);
#ifdef NATRON_DOCUMENTATION_ONLINE
    _documentationSource->setDefaultValue(0);
#endif

    // General/User Interface
    _renderOnEditingFinished->setDefaultValue(false);
    _maxPanelsOpened->setDefaultValue(10, 0);
    _useCursorPositionIncrements->setDefaultValue(true);
    _editModeFeedback->setDefaultValue((int)eEditModeFeedbackCrosshairReveal);
    _editModeHintDisplay->setDefaultValue((int)eEditModeHintDisplayBasic);
    _editModeRotateClockwise->setDefaultValue(true);
    _colorTrackballWheelWidth->setDefaultValue((int)eColorTrackballWheelWidthThird);
    //_defaultLayoutFile
#ifdef Q_OS_WIN
    _enableConsoleWindow->setDefaultValue(false);
#endif

    // Color Management
    _monitorProfile->setDefaultValue((int)eMonitorProfileModeAutomatic);

    // Caching
    _cacheAdmissionPolicy->setDefaultValue((int)CacheRetention::kDefaultAdmissionPolicy);
    _maxRAMPercent->setDefaultValue(50, 0);
    _unreachableRAMPercent->setDefaultValue(20); // see https://github.com/NatronGitHub/Natron/issues/486
    _maxViewerDiskCacheGB->setDefaultValue(5, 0);
    _maxDiskCacheNodeGB->setDefaultValue(10, 0);
    _maxGeometryCacheGB->setDefaultValue(2, 0);
    _diskTierSize->setDefaultValue(20, 0);
    //_diskCachePath
    setCachingLabels();

    // Viewer
    _texturesMode->setDefaultValue(0, 0);
    _powerOf2Tiling->setDefaultValue(8, 0);
    _checkerboardTileSize->setDefaultValue(5);
    _checkerboardColor1->setDefaultValue(0.5, 0);
    _checkerboardColor1->setDefaultValue(0.5, 1);
    _checkerboardColor1->setDefaultValue(0.5, 2);
    _checkerboardColor1->setDefaultValue(0.5, 3);
    _checkerboardColor2->setDefaultValue(0., 0);
    _checkerboardColor2->setDefaultValue(0., 1);
    _checkerboardColor2->setDefaultValue(0., 2);
    _checkerboardColor2->setDefaultValue(0., 3);
    _staleCueStyle->setDefaultValue((int)eStaleCueStyleCornerDot);
    _staleCueDelay->setDefaultValue(400);
    _staleCueHold->setDefaultValue(500);
    _viewerMessagesCollapsed->setDefaultValue(false);
    _autoProxyWhenScrubbingTimeline->setDefaultValue(true);
    _autoProxyLevel->setDefaultValue(1);
    _viewerMipRounding->setDefaultValue(0);
    _zoomedOutDemosaic->setDefaultValue(0);
    _maximumNodeViewerUIOpened->setDefaultValue(2);
    _viewerNumberKeys->setDefaultValue(true);
    _rotoShapeDragRender->setDefaultValue((int)eRotoShapeDragRenderAdaptive);
    _viewer3DNavigation->setDefaultValue((int)eViewer3DNavigationNuke);
    _viewer3DGuideSize->setDefaultValue(3.);
    _viewer3DHandleSize->setDefaultValue(1.);
    _viewer3DSnap->setDefaultValue(false);
    _viewer3DSnapMode->setDefaultValue((int)eViewer3DSnapModeIncrements);
    _viewer3DSnapTranslateStep->setDefaultValue(0.1);
    _viewer3DSnapRotateStep->setDefaultValue(15.);
    _viewer3DSnapScaleStep->setDefaultValue(0.1);
    _viewerUVSnapGrid->setDefaultValue(true);
    _viewerUVSnapPixel->setDefaultValue(false);
    _viewerUVSnapTileEdge->setDefaultValue(false);
    _viewerUVSnapPoint->setDefaultValue(false);
    _viewerUVSnapGridSpacing->setDefaultValue(0.125);
    _viewerUVSnapPixelWidth->setDefaultValue(0);
    _viewerUVSnapPixelHeight->setDefaultValue(0);
    _viewer3DPolygonBudget->setDefaultValue(true);
    _viewer3DPolygonLimit->setDefaultValue(20000000);
    _viewer3DLoadBudget->setDefaultValue(false);
    _viewer3DLoadLimit->setDefaultValue(200000000);
    _viewer3DCountWholeScene->setDefaultValue(false);
    _viewer3DCullDistance->setDefaultValue(0.);
    _viewer3DFractionDistance->setDefaultValue(0.);
    _viewer3DFractionPercent->setDefaultValue(25.);
    _viewer3DBudgetBoxes->setDefaultValue((int)ViewerInstance::eBudgetBoxesBoxWire);
    _viewer3DTransformTarget->setDefaultValue((int)eViewer3DTransformTargetOwner);
    _viewer3DLighting->setDefaultValue((int)eViewer3DLightingAuto);
    _sceneStandInMode->setDefaultValue((int)eSceneStandInModeInteraction);
    _sceneStandInBudget->setDefaultValue(33);
    _sceneStandInBoxes->setDefaultValue((int)eSceneStandInBoxesModels);
    _sceneStandInRefillDelay->setDefaultValue(250);

    // Nodegraph
    _autoScroll->setDefaultValue(false);
    _autoTurbo->setDefaultValue(false);
    _snapNodesToConnections->setDefaultValue(true);
    _createLinkWithAnchor->setDefaultValue(true);
    _maxUndoSteps->setDefaultValue(200, 0);
    _pipeWidth->setDefaultValue(4);
    _arrowheadWidth->setDefaultValue(5.5);
    _arrowheadLength->setDefaultValue(5.);
    _disconnectedArrowLength->setDefaultValue(35);
    _outputStubLength->setDefaultValue(20);
    _outputStyle->setDefaultValue((int)eOutputStyleNub);
    _pipeShape->setDefaultValue((int)ePipeShapeBezier);
    _imageNodeStyle->setDefaultValue((int)eNodeStyleClassic);
    _usdNodeStyle->setDefaultValue((int)eNodeStyleVertical);
    _geometryNodeStyle->setDefaultValue((int)eNodeStyleVertical);
    _verticalInputNames->setDefaultValue((int)eVerticalInputNamesHover);
    _shapedNodeIconPlacement->setDefaultValue((int)eShapedNodeIconPlacementCentred);
    _useInputAForMergeAutoConnect->setDefaultValue(true);
    _showLinkLines->setDefaultValue(true);
    _showExpressionLines->setDefaultValue(true);
    _showGpuRegions->setDefaultValue(false);
    _usePluginIconsInNodeGraph->setDefaultValue(true);
    _useAntiAliasing->setDefaultValue(true);

    // Tab menu
    _tabMenuSearchModes->setDefaultValue(0);
    _tabMenuScroll->setDefaultValue(true);

    // Plugins
    _extraPluginPaths->setDefaultValue("", 0);
    _useStdOFXPluginsLocation->setDefaultValue(true);
    //_templatesPluginPaths
    _preferBundledPlugins->setDefaultValue(true);
    _loadBundledPlugins->setDefaultValue(true);

    // Python
    //_onProjectCreated;
    //_defaultOnProjectLoaded;
    //_defaultOnProjectSave;
    //_defaultOnProjectClose;
    //_defaultOnNodeCreated;
    //_defaultOnNodeDelete;
    //_loadPyPlugsFromPythonScript;
    _echoVariableDeclarationToPython->setDefaultValue(false);

    // Appearance
    _systemFontChoice->setDefaultValue(0);
    _fontSize->setDefaultValue(NATRON_FONT_SIZE_DEFAULT);
    //_qssFile

    // Appearance/Main Window
    _sunkenColor->setDefaultValue(0.12, 0);
    _sunkenColor->setDefaultValue(0.12, 1);
    _sunkenColor->setDefaultValue(0.12, 2);
    _baseColor->setDefaultValue(0.19, 0);
    _baseColor->setDefaultValue(0.19, 1);
    _baseColor->setDefaultValue(0.19, 2);
    _raisedColor->setDefaultValue(0.28, 0);
    _raisedColor->setDefaultValue(0.28, 1);
    _raisedColor->setDefaultValue(0.28, 2);
    _selectionColor->setDefaultValue(0.95, 0);
    _selectionColor->setDefaultValue(0.54, 1);
    _selectionColor->setDefaultValue(0., 2);
    _textColor->setDefaultValue(0.78, 0);
    _textColor->setDefaultValue(0.78, 1);
    _textColor->setDefaultValue(0.78, 2);
    _altTextColor->setDefaultValue(0.6, 0);
    _altTextColor->setDefaultValue(0.6, 1);
    _altTextColor->setDefaultValue(0.6, 2);
    _timelinePlayheadColor->setDefaultValue(0.95, 0);
    _timelinePlayheadColor->setDefaultValue(0.54, 1);
    _timelinePlayheadColor->setDefaultValue(0., 2);
    _timelineBGColor->setDefaultValue(0, 0);
    _timelineBGColor->setDefaultValue(0, 1);
    _timelineBGColor->setDefaultValue(0., 2);
    _timelineBoundsColor->setDefaultValue(0.81, 0);
    _timelineBoundsColor->setDefaultValue(0.27, 1);
    _timelineBoundsColor->setDefaultValue(0.02, 2);
    _interpolatedColor->setDefaultValue(0.34, 0);
    _interpolatedColor->setDefaultValue(0.46, 1);
    _interpolatedColor->setDefaultValue(0.6, 2);
    _keyframeColor->setDefaultValue(0.08, 0);
    _keyframeColor->setDefaultValue(0.38, 1);
    _keyframeColor->setDefaultValue(0.97, 2);
    _trackerKeyframeColor->setDefaultValue(0.7, 0);
    _trackerKeyframeColor->setDefaultValue(0.78, 1);
    _trackerKeyframeColor->setDefaultValue(0.39, 2);
    _exprColor->setDefaultValue(0.7, 0);
    _exprColor->setDefaultValue(0.78, 1);
    _exprColor->setDefaultValue(0.39, 2);
    _drivenColor->setDefaultValue(0.82, 0);
    _drivenColor->setDefaultValue(0.5, 1);
    _drivenColor->setDefaultValue(0.9, 2);
    _cachedFrameColor->setDefaultValue(0.56, 0);
    _cachedFrameColor->setDefaultValue(0.79, 1);
    _cachedFrameColor->setDefaultValue(0.4, 2);
    _diskCachedFrameColor->setDefaultValue(0.27, 0);
    _diskCachedFrameColor->setDefaultValue(0.38, 1);
    _diskCachedFrameColor->setDefaultValue(0.25, 2);
    _sliderColor->setDefaultValue(0.33, 0);
    _sliderColor->setDefaultValue(0.45, 1);
    _sliderColor->setDefaultValue(0.44, 2);

    // Apprance/Curve Editor
    _curveEditorBGColor->setDefaultValue(0.12, 0);
    _curveEditorBGColor->setDefaultValue(0.12, 1);
    _curveEditorBGColor->setDefaultValue(0.12, 2);
    _gridColor->setDefaultValue(0.32, 0);
    _gridColor->setDefaultValue(0.32, 1);
    _gridColor->setDefaultValue(0.32, 2);
    _curveEditorScaleColor->setDefaultValue(0.6, 0);
    _curveEditorScaleColor->setDefaultValue(0.6, 1);
    _curveEditorScaleColor->setDefaultValue(0.6, 2);

    // Appearance/Dope Sheet
    _dopeSheetEditorBackgroundColor->setDefaultValue(0.208, 0);
    _dopeSheetEditorBackgroundColor->setDefaultValue(0.208, 1);
    _dopeSheetEditorBackgroundColor->setDefaultValue(0.208, 2);
    _dopeSheetEditorRootSectionBackgroundColor->setDefaultValue(0.204, 0);
    _dopeSheetEditorRootSectionBackgroundColor->setDefaultValue(0.204, 1);
    _dopeSheetEditorRootSectionBackgroundColor->setDefaultValue(0.204, 2);
    _dopeSheetEditorRootSectionBackgroundColor->setDefaultValue(0.2, 3);
    _dopeSheetEditorKnobSectionBackgroundColor->setDefaultValue(0.443, 0);
    _dopeSheetEditorKnobSectionBackgroundColor->setDefaultValue(0.443, 1);
    _dopeSheetEditorKnobSectionBackgroundColor->setDefaultValue(0.443, 2);
    _dopeSheetEditorKnobSectionBackgroundColor->setDefaultValue(0.2, 3);
    _dopeSheetEditorScaleColor->setDefaultValue(0.714, 0);
    _dopeSheetEditorScaleColor->setDefaultValue(0.718, 1);
    _dopeSheetEditorScaleColor->setDefaultValue(0.714, 2);
    _dopeSheetEditorGridColor->setDefaultValue(0.714, 0);
    _dopeSheetEditorGridColor->setDefaultValue(0.714, 1);
    _dopeSheetEditorGridColor->setDefaultValue(0.714, 2);

    // Appearance/Script Editor
    _curLineColor->setDefaultValue(0.35, 0);
    _curLineColor->setDefaultValue(0.35, 1);
    _curLineColor->setDefaultValue(0.35, 2);
    _keywordColor->setDefaultValue(0.7, 0);
    _keywordColor->setDefaultValue(0.7, 1);
    _keywordColor->setDefaultValue(0., 2);
    _operatorColor->setDefaultValue(0.78, 0);
    _operatorColor->setDefaultValue(0.78, 1);
    _operatorColor->setDefaultValue(0.78, 2);
    _braceColor->setDefaultValue(0.85, 0);
    _braceColor->setDefaultValue(0.85, 1);
    _braceColor->setDefaultValue(0.85, 2);
    _defClassColor->setDefaultValue(0.7, 0);
    _defClassColor->setDefaultValue(0.7, 1);
    _defClassColor->setDefaultValue(0., 2);
    _stringsColor->setDefaultValue(0.8, 0);
    _stringsColor->setDefaultValue(0.2, 1);
    _stringsColor->setDefaultValue(0., 2);
    _commentsColor->setDefaultValue(0.25, 0);
    _commentsColor->setDefaultValue(0.6, 1);
    _commentsColor->setDefaultValue(0.25, 2);
    _selfColor->setDefaultValue(0.7, 0);
    _selfColor->setDefaultValue(0.7, 1);
    _selfColor->setDefaultValue(0., 2);
    _numbersColor->setDefaultValue(0.25, 0);
    _numbersColor->setDefaultValue(0.8, 1);
    _numbersColor->setDefaultValue(0.9, 2);
    _scriptEditorFontChoice->setDefaultValue(0);
    _scriptEditorFontSize->setDefaultValue(NATRON_FONT_SIZE_DEFAULT);


    // Appearance/Node Graph
    _defaultNodeColor->setDefaultValue(0.7, 0);
    _defaultNodeColor->setDefaultValue(0.7, 1);
    _defaultNodeColor->setDefaultValue(0.7, 2);
    _defaultBackdropColor->setDefaultValue(0.45, 0);
    _defaultBackdropColor->setDefaultValue(0.45, 1);
    _defaultBackdropColor->setDefaultValue(0.45, 2);
    _defaultGeneratorColor->setDefaultValue(0.3, 0);
    _defaultGeneratorColor->setDefaultValue(0.5, 1);
    _defaultGeneratorColor->setDefaultValue(0.2, 2);
    _defaultReaderColor->setDefaultValue(0.7, 0);
    _defaultReaderColor->setDefaultValue(0.7, 1);
    _defaultReaderColor->setDefaultValue(0.7, 2);
    _defaultWriterColor->setDefaultValue(0.75, 0);
    _defaultWriterColor->setDefaultValue(0.75, 1);
    _defaultWriterColor->setDefaultValue(0., 2);
    _defaultColorGroupColor->setDefaultValue(0.48, 0);
    _defaultColorGroupColor->setDefaultValue(0.66, 1);
    _defaultColorGroupColor->setDefaultValue(1., 2);
    _defaultFilterGroupColor->setDefaultValue(0.8, 0);
    _defaultFilterGroupColor->setDefaultValue(0.5, 1);
    _defaultFilterGroupColor->setDefaultValue(0.3, 2);
    _defaultTransformGroupColor->setDefaultValue(0.7, 0);
    _defaultTransformGroupColor->setDefaultValue(0.3, 1);
    _defaultTransformGroupColor->setDefaultValue(0.1, 2);
    _defaultTimeGroupColor->setDefaultValue(0.7, 0);
    _defaultTimeGroupColor->setDefaultValue(0.65, 1);
    _defaultTimeGroupColor->setDefaultValue(0.35, 2);
    _defaultDrawGroupColor->setDefaultValue(0.75, 0);
    _defaultDrawGroupColor->setDefaultValue(0.75, 1);
    _defaultDrawGroupColor->setDefaultValue(0.75, 2);
    _defaultKeyerGroupColor->setDefaultValue(0., 0);
    _defaultKeyerGroupColor->setDefaultValue(1, 1);
    _defaultKeyerGroupColor->setDefaultValue(0., 2);
    _defaultChannelGroupColor->setDefaultValue(0.6, 0);
    _defaultChannelGroupColor->setDefaultValue(0.24, 1);
    _defaultChannelGroupColor->setDefaultValue(0.39, 2);
    _defaultMergeGroupColor->setDefaultValue(0.3, 0);
    _defaultMergeGroupColor->setDefaultValue(0.37, 1);
    _defaultMergeGroupColor->setDefaultValue(0.776, 2);
    _defaultViewsGroupColor->setDefaultValue(0.5, 0);
    _defaultViewsGroupColor->setDefaultValue(0.9, 1);
    _defaultViewsGroupColor->setDefaultValue(0.7, 2);
    _defaultDeepGroupColor->setDefaultValue(0., 0);
    _defaultDeepGroupColor->setDefaultValue(0., 1);
    _defaultDeepGroupColor->setDefaultValue(0.38, 2);
    _defaultNative3DGroupColor->setDefaultValue(0.50, 0);
    _defaultNative3DGroupColor->setDefaultValue(0.20, 1);
    _defaultNative3DGroupColor->setDefaultValue(0.60, 2);
    _defaultUsd3DGroupColor->setDefaultValue(0.20, 0);
    _defaultUsd3DGroupColor->setDefaultValue(0.55, 1);
    _defaultUsd3DGroupColor->setDefaultValue(0.55, 2);
    _defaultVDBGroupColor->setDefaultValue(0.42, 0); // slate smoke grey
    _defaultVDBGroupColor->setDefaultValue(0.49, 1);
    _defaultVDBGroupColor->setDefaultValue(0.56, 2);
    _edgeDeepColor->setDefaultValue(0. / 255., 0); // Okabe-Ito blue
    _edgeDeepColor->setDefaultValue(114. / 255., 1);
    _edgeDeepColor->setDefaultValue(178. / 255., 2);
    // The USD 3D node colour (hue 180) made lighter and more saturated, with the hue pulled
    // slightly towards green so it stays apart from the deep pipes' blue.
    _edgeSceneColor->setDefaultValue(32. / 255., 0);
    _edgeSceneColor->setDefaultValue(190. / 255., 1);
    _edgeSceneColor->setDefaultValue(172. / 255., 2);
    _edgeRawColor->setDefaultValue(204. / 255., 0); // Okabe-Ito reddish purple
    _edgeRawColor->setDefaultValue(121. / 255., 1);
    _edgeRawColor->setDefaultValue(167. / 255., 2);
    // The VDB node colour made lighter, so it reads against the graph background.
    _edgeVDBColor->setDefaultValue(158. / 255., 0);
    _edgeVDBColor->setDefaultValue(178. / 255., 1);
    _edgeVDBColor->setDefaultValue(198. / 255., 2);
    _edgeNetworkColor->setDefaultValue(230. / 255., 0); // Okabe-Ito orange
    _edgeNetworkColor->setDefaultValue(159. / 255., 1);
    _edgeNetworkColor->setDefaultValue(0. / 255., 2);
    _linkLineColor->setDefaultValue(70. / 255., 0); // also the colour of linked parameter names
    _linkLineColor->setDefaultValue(140. / 255., 1);
    _linkLineColor->setDefaultValue(255. / 255., 2);
    _expressionLineColor->setDefaultValue(143. / 255., 0);
    _expressionLineColor->setDefaultValue(201. / 255., 1);
    _expressionLineColor->setDefaultValue(103. / 255., 2);

    endChanges();
} // setDefaultValues

void
Settings::warnChangedKnobs(const std::vector<KnobI*>& knobs)
{
    bool didFontWarn = false;
    bool didOFXCacheWarn = false;

    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( ( ( knobs[i] == _fontSize.get() ) ||
               ( knobs[i] == _systemFontChoice.get() ) )
             && !didFontWarn ) {
            didFontWarn = true;
            Notifications::warning(tr("Font change").toStdString(),
                                   tr("Changing the font requires a restart of %1.").arg(QString::fromUtf8(NATRON_APPLICATION_NAME)).toStdString());
        } else if ( knobs[i] == _texturesMode.get() ) {
            AppInstanceVec apps = appPTR->getAppInstances();
            for (AppInstanceVec::iterator it = apps.begin(); it != apps.end(); ++it) {
                std::list<ViewerInstance*> allViewers;
                (*it)->getProject()->getViewers(&allViewers);
                for (std::list<ViewerInstance*>::iterator it = allViewers.begin(); it != allViewers.end(); ++it) {
                    (*it)->renderCurrentFrame(true);
                }
            }
        } else if ( ( ( knobs[i] == _loadBundledPlugins.get() ) ||
                      ( knobs[i] == _preferBundledPlugins.get() ) ||
                      ( knobs[i] == _useStdOFXPluginsLocation.get() ) ||
                      ( knobs[i] == _extraPluginPaths.get() ) )
                    && !didOFXCacheWarn ) {
            didOFXCacheWarn = true;
            appPTR->clearPluginsLoadedCache(); // clear the cache for next restart
            Notifications::warning(tr("OpenFX plugins path changed").toStdString(),
                                   tr("The OpenFX plugins path change requires a restart of %1 to be effective.").arg(QString::fromUtf8(NATRON_APPLICATION_NAME)).toStdString());
        }
    }
} // Settings::warnChangedKnobs

void
Settings::saveAllSettings()
{
    if ( !_saveSettings->getValue() ) {
        return;
    }
    const KnobsVec &knobs = getKnobs();
    std::vector<KnobI*> k( knobs.size() );

    for (U32 i = 0; i < knobs.size(); ++i) {
        k[i] = knobs[i].get();
    }
    saveSettings(k, false, true);
}

void
Settings::restorePluginSettings()
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    for (PluginsMap::const_iterator it = plugins.begin(); it != plugins.end(); ++it) {
        if ( it->first.empty() ) {
            continue;
        }
        assert(it->second.size() > 0);

        for (PluginVersionsOrdered::const_reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            Plugin* plugin  = *itver;
            assert(plugin);

            if ( plugin->getIsForInternalUseOnly() ) {
                continue;
            }


            {
                QString pluginIDKey = plugin->getPluginID() + QString::fromUtf8("_") + QString::number( plugin->getMajorVersion() ) + QString::fromUtf8("_") + QString::number( plugin->getMinorVersion() );
                QString enabledKey = pluginIDKey + QString::fromUtf8("_enabled");
                if ( settings.contains(enabledKey) ) {
                    bool enabled = settings.value(enabledKey).toBool();
                    plugin->setActivated(enabled);
                } else {
                    settings.setValue( enabledKey, plugin->isActivated() );
                }

                QString rsKey = pluginIDKey + QString::fromUtf8("_rs");
                if ( settings.contains(rsKey) ) {
                    bool renderScaleEnabled = settings.value(rsKey).toBool();
                    plugin->setRenderScaleEnabled(renderScaleEnabled);
                } else {
                    settings.setValue( rsKey, plugin->isRenderScaleEnabled() );
                }

                QString mtKey = pluginIDKey + QString::fromUtf8("_mt");
                if ( settings.contains(mtKey) ) {
                    bool multiThreadingEnabled = settings.value(mtKey).toBool();
                    plugin->setMultiThreadingEnabled(multiThreadingEnabled);
                } else {
                    settings.setValue( mtKey, plugin->isMultiThreadingEnabled() );
                }

                QString glKey = pluginIDKey + QString::fromUtf8("_gl");
                if (settings.contains(glKey)) {
                    bool openglEnabled = settings.value(glKey).toBool();
                    plugin->setOpenGLEnabled(openglEnabled);
                } else {
                    settings.setValue(glKey, plugin->isOpenGLEnabled());
                }

            }
        }
    }
} // Settings::restorePluginSettings

void
Settings::savePluginsSettings()
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    for (PluginsMap::const_iterator it = plugins.begin(); it != plugins.end(); ++it) {
        assert(it->second.size() > 0);

        for (PluginVersionsOrdered::const_reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            Plugin* plugin  = *itver;
            assert(plugin);

            QString pluginID = plugin->getPluginID() + QString::fromUtf8("_") + QString::number( plugin->getMajorVersion() ) + QString::fromUtf8("_") + QString::number( plugin->getMinorVersion() );
            QString enabledKey = pluginID + QString::fromUtf8("_enabled");
            settings.setValue( enabledKey, plugin->isActivated() );

            QString rsKey = pluginID + QString::fromUtf8("_rs");
            settings.setValue( rsKey, plugin->isRenderScaleEnabled() );

            QString mtKey = pluginID + QString::fromUtf8("_mt");
            settings.setValue(mtKey, plugin->isMultiThreadingEnabled());

            QString glKey = pluginID + QString::fromUtf8("_gl");
            settings.setValue(glKey, plugin->isOpenGLEnabled());

        }
    }
}

void
Settings::setSaveSettings(bool v)
{
    _saveSettings->setValue(v);
}

bool
Settings::getSaveSettings() const
{
    return _saveSettings->getValue();
}

void
Settings::saveSettings(const std::vector<KnobI*>& knobs,
                       bool doWarnings,
                       bool pluginSettings)
{
    if ( !_saveSettings->getValue() ) {
        // The in-memory values are still committed, so listeners must refresh as on a real save.
        Q_EMIT settingsSaved();

        return;
    }
    if (pluginSettings) {
        savePluginsSettings();
    }
    std::vector<KnobI*> changedKnobs;
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    settings.setValue(QString::fromUtf8(kQSettingsSoftwareMajorVersionSettingName), NATRON_VERSION_MAJOR);
    for (U32 i = 0; i < knobs.size(); ++i) {
        KnobStringBase* isString = dynamic_cast<KnobStringBase*>(knobs[i]);
        KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knobs[i]);
        KnobChoice* isChoice = dynamic_cast<KnobChoice*>(knobs[i]);
        KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knobs[i]);
        KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knobs[i]);

        const std::string& name = knobs[i]->getName();
        for (int j = 0; j < knobs[i]->getDimension(); ++j) {
            QString dimensionName;
            if (knobs[i]->getDimension() > 1) {
                dimensionName =  QString::fromUtf8( name.c_str() ) + QLatin1Char('.') + QString::fromUtf8( knobs[i]->getDimensionName(j).c_str() );
            } else {
                dimensionName = QString::fromUtf8( name.c_str() );
            }
            try {
                if (isString) {
                    QString old = settings.value(dimensionName).toString();
                    QString newValue = QString::fromUtf8( isString->getValue(j).c_str() );
                    if (old != newValue) {
                        changedKnobs.push_back(knobs[i]);
                    }
                    settings.setValue( dimensionName, QVariant(newValue) );
                } else if (isInt) {
                    if (isChoice) {
                        ///For choices,serialize the choice name instead
                        int newIndex = isChoice->getValue(j);
                        const std::vector<ChoiceOption> entries = isChoice->getEntries_mt_safe();
                        if ( newIndex < (int)entries.size() ) {
                            QString oldValue = settings.value(dimensionName).toString();
                            QString newValue = QString::fromUtf8( entries[newIndex].id.c_str());
                            if (oldValue != newValue) {
                                changedKnobs.push_back(knobs[i]);
                            }
                            settings.setValue( dimensionName, QVariant(newValue) );
                        }
                    } else {
                        int newValue = isInt->getValue(j);
                        int oldValue = settings.value( dimensionName, QVariant(std::numeric_limits<int>::min()) ).toInt();
                        if (newValue != oldValue) {
                            changedKnobs.push_back(knobs[i]);
                        }
                        settings.setValue( dimensionName, QVariant(newValue) );
                    }
                } else if (isDouble) {
                    double newValue = isDouble->getValue(j);
                    double oldValue = settings.value( dimensionName, QVariant(std::numeric_limits<int>::min()) ).toDouble();
                    if (newValue != oldValue) {
                        changedKnobs.push_back(knobs[i]);
                    }
                    settings.setValue( dimensionName, QVariant(newValue) );
                } else if (isBool) {
                    bool newValue = isBool->getValue(j);
                    bool oldValue = settings.value(dimensionName).toBool();
                    if (newValue != oldValue) {
                        changedKnobs.push_back(knobs[i]);
                    }
                    settings.setValue( dimensionName, QVariant(newValue) );
                } else {
                    assert(false);
                }
            } catch (std::logic_error&) {
                // ignore
            }
        } // for (int j = 0; j < knobs[i]->getDimension(); ++j) {
    } // for (U32 i = 0; i < knobs.size(); ++i) {

    if (doWarnings) {
        warnChangedKnobs(changedKnobs);
    }

    Q_EMIT settingsSaved();
} // saveSettings

void
Settings::restoreKnobsFromSettings(const std::vector<KnobI*>& knobs)
{
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    for (U32 i = 0; i < knobs.size(); ++i) {
        KnobStringBase* isString = dynamic_cast<KnobStringBase*>(knobs[i]);
        KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knobs[i]);
        KnobChoice* isChoice = dynamic_cast<KnobChoice*>(knobs[i]);
        KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knobs[i]);
        KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knobs[i]);

        const std::string& name = knobs[i]->getName();

        for (int j = 0; j < knobs[i]->getDimension(); ++j) {
            std::string dimensionName = knobs[i]->getDimension() > 1 ? name + '.' + knobs[i]->getDimensionName(j) : name;
            QString qDimName = QString::fromUtf8( dimensionName.c_str() );

            if ( settings.contains(qDimName) ) {
                if (isString) {
                    isString->setValue(settings.value(qDimName).toString().toStdString(), ViewSpec::all(), j);
                } else if (isInt) {
                    if (isChoice) {
                        ///For choices,serialize the choice name instead
                        std::string value = settings.value(qDimName).toString().toStdString();
                        const std::vector<ChoiceOption> entries = isChoice->getEntries_mt_safe();
                        int found = -1;

                        for (U32 k = 0; k < entries.size(); ++k) {
                            if (entries[k].id == value) {
                                found = (int)k;
                                break;
                            }
                        }

                        if (found >= 0) {
                            isChoice->setValue(found, ViewSpec::all(), j);
                        } else if (!_restoringSettings && knobs[i]->getIsPersistent()) {
                            // A stored entry this version no longer offers reads as the default, like one never saved.
                            knobs[i]->resetToDefaultValueWithoutSecretNessAndEnabledNess(j);
                        }
                    } else {
                        isInt->setValue(settings.value(qDimName).toInt(), ViewSpec::all(), j);
                    }
                } else if (isDouble) {
                    isDouble->setValue(settings.value(qDimName).toDouble(), ViewSpec::all(), j);
                } else if (isBool) {
                    isBool->setValue(settings.value(qDimName).toBool(), ViewSpec::all(), j);
                } else {
                    assert(false);
                }
            } else if (!_restoringSettings && knobs[i]->getIsPersistent()) {
                // Never saved means the stored value is the default, so a discarded edit reverts to it.
                knobs[i]->resetToDefaultValueWithoutSecretNessAndEnabledNess(j);
            }
        }
    }
} // Settings::restoreKnobsFromSettings

void
Settings::restoreKnobsFromSettings(const KnobsVec& knobs)
{
    std::vector<KnobI*> k( knobs.size() );

    for (U32 i = 0; i < knobs.size(); ++i) {
        k[i] = knobs[i].get();
    }
    restoreKnobsFromSettings(k);
}

void
Settings::restoreSettings(bool useDefault)
{
    _restoringSettings = true;

    // call restoreKnobsFromSettings only if --no-settings is not part of the command-line arguments
    if (!useDefault) {
        // A saved template whose file is gone needs its entry before the restore, or the restore
        // finds nothing to match and the choice falls back to the built-in take.
        {
            QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
            populatePhotoTemplates(saved.value(QString::fromUtf8("photoDefaultTemplate")).toString().toStdString());
        }
        const KnobsVec& knobs = getKnobs();
        restoreKnobsFromSettings(knobs);
    }

    tryLoadOpenColorIOConfig();
    _monitorProfileFile->setAllDimensionsEnabled(getMonitorProfileMode() == eMonitorProfileModeChooseFile);

    if (!appPTR->isTextureFloatSupported()) {
        if (_texturesMode) {
            _texturesMode->setSecret(true);
        }
    }

    try {
        appPTR->setNThreadsPerEffect( getNumberOfThreadsPerEffect() );
        appPTR->setNThreadsToRender( getNumberOfThreads() );
        appPTR->setUseThreadPool( _useThreadPool->getValue() );
        CacheRetention::setAdmissionPolicySetting((CacheRetention::AdmissionPolicyEnum)_cacheAdmissionPolicy->getValue());
        appPTR->setPluginsUseInputImageCopyToRender( _pluginUseImageCopyForSource->getValue() );
        ViewerInstance::setGpuPlacementOverlayEnabled(_showGpuRegions->getValue());
    } catch (std::logic_error&) {
        // ignore
    }

    _restoringSettings = false;
} // restoreSettings

bool
Settings::tryLoadOpenColorIOConfig()
{
    captureOCIOEnvOverride(false);
    const std::string envOverride = getOCIOEnvOverride();

    if (envOverride.empty()) {
        _ocioConfigKnob->setAllDimensionsEnabled(true);
        _ocioConfigKnob->setHintToolTip(ocioConfigPreferenceToolTip());
        _customOcioConfigFile->setAllDimensionsEnabled(_ocioConfigKnob->getActiveEntry().id == NATRON_CUSTOM_OCIO_CONFIG_NAME);
        _customOcioConfigFile->setHintToolTip(customOcioConfigFilePreferenceToolTip());
    } else {
        const QString toolTip = ocioEnvOverrideToolTip(envOverride);
        _ocioConfigKnob->setAllDimensionsEnabled(false);
        _ocioConfigKnob->setHintToolTip(toolTip);
        _customOcioConfigFile->setAllDimensionsEnabled(false);
        _customOcioConfigFile->setHintToolTip(toolTip);
    }

    const QString configFile = QString::fromUtf8((envOverride.empty() ? getDefaultOCIOConfigSourceForNewProjects() : envOverride).c_str());
    if (isBuiltinOcioConfig(configFile)) {
        QString error;
        if (!loadBuiltinOcioConfig(configFile, &error)) {
            Notifications::error("OpenColorIO", tr("%1: %2").arg(configFile).arg(error).toStdString());

            return false;
        }
    } else if (!QFile::exists(configFile)) {
        Notifications::error("OpenColorIO", tr("%1: No such file.").arg(configFile).toStdString());

        return false;
    }
#ifdef DEBUG
    qDebug() << "setting OCIO=" << configFile;
#endif
    // Plug-in describe-time defaults and OIIO read the process-wide config from OCIO.
    qputenv(NATRON_OCIO_ENV_VAR_NAME, QFile::encodeName(configFile));
    if (envOverride.empty()) {
        qputenv(NATRON_OCIO_ENV_IS_PREFERENCE_VAR_NAME, QByteArray("1"));
    }

    return true;
} // tryLoadOpenColorIOConfig

std::string
Settings::getOCIOEnvOverride() const
{
    captureOCIOEnvOverride(false);
    QMutexLocker k(&ocioEnvOverrideMutex);

    return ocioEnvOverride;
}

void
Settings::recaptureOCIOEnvOverrideForTests()
{
    captureOCIOEnvOverride(true);
}

std::string
Settings::getDefaultOCIOConfigSourceForNewProjects() const
{
    const std::string id = _ocioConfigKnob->getActiveEntry().id;

    if (id == NATRON_CUSTOM_OCIO_CONFIG_NAME) {
        const std::string path = _customOcioConfigFile->getValue();
        if (!path.empty()) {
            return path;
        }
    } else if (isBuiltinOcioConfig(QString::fromUtf8(id.c_str()))) {
        return id;
    }

    return NATRON_DEFAULT_OCIO_CONFIG_NAME;
}

void
Settings::onKnobContentChanged(const KnobI* knob)
{
    Node::invalidateAllHashes("a Settings knob changed", knob);
}

bool
Settings::onKnobValueChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             double /*time*/,
                             ViewSpec /*view*/,
                             bool /*originatedFromMainThread*/)
{
    // Rewritten before settingChanged, so the shortcut editor shows the preset's bindings.
    if ((k == _viewer3DNavigation.get()) && !_restoringSettings) {
        appPTR->onViewer3DNavigationChanged((int)getViewer3DNavigation());
    }
    Q_EMIT settingChanged(k);
    bool ret = true;

    if (k == _gpuTextureBudget.get()) {
        StormTextureBudget::setConfiguredBudgetMB(getGpuTextureBudgetMB());
    } else if (k == _maxViewerDiskCacheGB.get()) {
        if (!_restoringSettings) {
            appPTR->setApplicationsCachesMaximumViewerDiskSpace( getMaximumViewerDiskCacheSize() );
        }
    } else if (k == _maxDiskCacheNodeGB.get()) {
        if (!_restoringSettings) {
            appPTR->setNodeCachePinBudget(getMaximumDiskCacheNodeSize());
        }
    } else if (k == _diskTierSize.get()) {
        if (!_restoringSettings) {
            appPTR->setNodeCacheDiskTierSize(getDiskTierSizeBytes());
        }
    } else if (k == _maxGeometryCacheGB.get()) {
        if (!_restoringSettings) {
            appPTR->setApplicationsCachesMaximumGeoDetailCacheSize(getMaximumGeoDetailCacheSize());
        }
    } else if (k == _maxRAMPercent.get()) {
        if (!_restoringSettings) {
            appPTR->setApplicationsCachesMaximumMemoryPercent( getRamMaximumPercent() );
        }
        LoopFrameBudget::refreshShared();
        for (const AppInstancePtr& app : appPTR->getAppInstances()) {
            app->getCurveNetCookScheduler()->cache().refreshBudget();
        }
        setCachingLabels();
    } else if (k == _diskCachePath.get()) {
        QString path = QString::fromUtf8(_diskCachePath->getValue().c_str());
        qputenv(NATRON_DISK_CACHE_PATH_ENV_VAR, path.toUtf8());
        appPTR->refreshDiskCacheLocation();
    } else if (k == _aiEnabled.get()) {
        if (!_restoringSettings) {
            InferenceSession::prepareFormatChoice();
            refreshAiDetectedProviders();
        }
    } else if ((k == _aiDevice.get()) || (k == _aiGpuIndex.get())) {
        if (!_restoringSettings) {
            InferenceSession::prepareFormatChoice();
        }
    } else if (k == _wipeDiskCache.get()) {
        appPTR->wipeAndCreateDiskCacheStructure();
    } else if (k == _numberOfThreads.get()) {
        int nbThreads = getNumberOfThreads();
        appPTR->setNThreadsToRender(nbThreads);
        if (nbThreads == -1) {
            QThreadPool::globalInstance()->setMaxThreadCount(1);
            appPTR->abortAnyProcessing();
        } else if (nbThreads == 0) {
            // See https://github.com/NatronGitHub/Natron/issues/554
            // min(num_cores, RAM/3.5Gb)
            int maxThread = getSystemTotalRAM() / ( (3ULL * 1024ULL + 512ULL) * 1024ULL * 1024ULL );
            maxThread = std::min( std::max(1, maxThread), QThread::idealThreadCount() );
            QThreadPool::globalInstance()->setMaxThreadCount(maxThread);
        } else {
            QThreadPool::globalInstance()->setMaxThreadCount(nbThreads);
        }
    } else if (k == _nThreadsPerEffect.get()) {
        appPTR->setNThreadsPerEffect( getNumberOfThreadsPerEffect() );
    } else if (k == _showGpuRegions.get()) {
        ViewerInstance::setGpuPlacementOverlayEnabled(_showGpuRegions->getValue());
    } else if (k == _renderOnEditingFinished.get()) {
        const AppInstanceVec& apps = appPTR->getAppInstances();
        for (AppInstanceVec::const_iterator it = apps.begin(); it != apps.end(); ++it) {
            NodesList nodes;
            (*it)->getProject()->getNodes_recursive(nodes, false);
            for (NodesList::const_iterator node = nodes.begin(); node != nodes.end(); ++node) {
                (*node)->refreshHostDrivenOverlayParams();
            }
        }
    } else if (k == _zoomedOutDemosaic.get()) {
        const AppInstanceVec& apps = appPTR->getAppInstances();
        for (AppInstanceVec::const_iterator it = apps.begin(); it != apps.end(); ++it) {
            NodesList nodes;
            (*it)->getProject()->getNodes_recursive(nodes, false);
            for (NodesList::const_iterator node = nodes.begin(); node != nodes.end(); ++node) {
                if (RawDemosaic* demosaic = dynamic_cast<RawDemosaic*>((*node)->getEffectInstance().get())) {
                    demosaic->refreshZoomedOutDemosaic();
                }
            }
        }
        // The nodes fold the trait into their hash, which must not be read back from before it changed.
        Node::invalidateAllHashes("the Zoomed-Out Demosaic preference changed", k);
    } else if (k == _cacheAdmissionPolicy.get()) {
        CacheRetention::setAdmissionPolicySetting((CacheRetention::AdmissionPolicyEnum)_cacheAdmissionPolicy->getValue());
    } else if (k == _monitorProfile.get()) {
        _monitorProfileFile->setAllDimensionsEnabled(getMonitorProfileMode() == eMonitorProfileModeChooseFile);
    } else if ((k == _ocioConfigKnob.get()) || (k == _customOcioConfigFile.get())) {
        if (!_restoringSettings) {
            tryLoadOpenColorIOConfig();
        }
    } else if (k == _useThreadPool.get()) {
        bool useTP = _useThreadPool->getValue();
        appPTR->setUseThreadPool(useTP);
    } else if (k == _maxUndoSteps.get()) {
        appPTR->setUndoRedoStackLimit(_maxUndoSteps->getValue());
    } else if (k == _maxPanelsOpened.get()) {
        appPTR->onMaxPanelsOpenedChanged( _maxPanelsOpened->getValue() );
    } else if (k == _queueRenders.get()) {
        appPTR->onQueueRendersChanged( _queueRenders->getValue() );
    } else if ((k == _checkerboardTileSize.get()) || (k == _checkerboardColor1.get()) || (k == _checkerboardColor2.get())) {
        appPTR->onCheckerboardSettingsChanged();
    } else if (k == _powerOf2Tiling.get() && !_restoringSettings) {
        appPTR->onViewerTileCacheSizeChanged();
    } else if (k == _texturesMode.get() && !_restoringSettings) {
        appPTR->onViewerTileCacheSizeChanged();
    } else if (k == _autoProxyWhenScrubbingTimeline.get()) {
        _autoProxyLevel->setSecret( !_autoProxyWhenScrubbingTimeline->getValue() );
    } else if (!_restoringSettings && ((k == _sunkenColor.get()) || (k == _baseColor.get()) || (k == _raisedColor.get()) || (k == _selectionColor.get()) || (k == _textColor.get()) || (k == _altTextColor.get()) || (k == _linkLineColor.get()) || (k == _timelinePlayheadColor.get()) || (k == _timelineBoundsColor.get()) || (k == _timelineBGColor.get()) || (k == _interpolatedColor.get()) || (k == _keyframeColor.get()) || (k == _trackerKeyframeColor.get()) || (k == _drivenColor.get()) || (k == _cachedFrameColor.get()) || (k == _diskCachedFrameColor.get()) || (k == _curveEditorBGColor.get()) || (k == _gridColor.get()) || (k == _curveEditorScaleColor.get()) || (k == _dopeSheetEditorBackgroundColor.get()) || (k == _dopeSheetEditorRootSectionBackgroundColor.get()) || (k == _dopeSheetEditorKnobSectionBackgroundColor.get()) || (k == _dopeSheetEditorScaleColor.get()) || (k == _dopeSheetEditorGridColor.get()) || (k == _keywordColor.get()) || (k == _operatorColor.get()) || (k == _curLineColor.get()) || (k == _braceColor.get()) || (k == _defClassColor.get()) || (k == _stringsColor.get()) || (k == _commentsColor.get()) || (k == _selfColor.get()) || (k == _sliderColor.get()) || (k == _numbersColor.get()))) {
        appPTR->reloadStylesheets();
    } else if (k == _qssFile.get()) {
        appPTR->reloadStylesheets();
    } else if (k == _hostName.get()) {
        std::string hostName = _hostName->getActiveEntry().id;
        bool isCustom = hostName == NATRON_CUSTOM_HOST_NAME_ENTRY;
        _customHostName->setSecret(!isCustom);
    } else if ((k == _scriptEditorFontChoice.get()) || (k == _scriptEditorFontSize.get())) {
        appPTR->reloadScriptEditorFonts();
    } else if (k == _pluginUseImageCopyForSource.get()) {
        appPTR->setPluginsUseInputImageCopyToRender(_pluginUseImageCopyForSource->getValue());
    } else {
        ret = false;
    }
    if (ret) {
        if ( ( ( k == _hostName.get() ) || ( k == _customHostName.get() ) ) && !_restoringSettings ) {
            Notifications::warning(tr("Host-name change").toStdString(), tr("Changing this requires a restart of %1 and clearing the OpenFX plug-ins load cache from the Cache menu.").arg(QString::fromUtf8(NATRON_APPLICATION_NAME)).toStdString());
        }
    }

    return ret;
} // onKnobValueChanged

U64
Settings::getMaximumGeoDetailCacheSize() const
{
    return (U64)(_maxGeometryCacheGB->getValue()) * 1024 * 1024 * 1024;
}

////////////////////////////////////////////////////////
// "Viewers" pane

ImageBitDepthEnum
Settings::getViewersBitDepth() const
{
    if (!appPTR->isTextureFloatSupported()) {
        return eImageBitDepthByte;
    }
    int v = _texturesMode->getValue();

    if (v == 0) {
        return eImageBitDepthByte;
    } else if (v == 1) {
        return eImageBitDepthFloat;
    } else {
        return eImageBitDepthByte;
    }
}

int
Settings::getViewerTilesPowerOf2() const
{
    return _powerOf2Tiling->getValue();
}

int
Settings::getCheckerboardTileSize() const
{
    return _checkerboardTileSize->getValue();
}

StaleCueStyleEnum
Settings::getStaleCueStyle() const
{
    return (StaleCueStyleEnum)_staleCueStyle->getValue();
}

bool
Settings::isViewerMessagesCollapsed() const
{
    return _viewerMessagesCollapsed->getValue();
}

int
Settings::getStaleCueDelayMs() const
{
    return _staleCueDelay->getValue();
}

int
Settings::getStaleCueHoldMs() const
{
    return _staleCueHold->getValue();
}

void
Settings::getCheckerboardColor1(double* r,
                                double* g,
                                double* b,
                                double* a) const
{
    *r = _checkerboardColor1->getValue(0);
    *g = _checkerboardColor1->getValue(1);
    *b = _checkerboardColor1->getValue(2);
    *a = _checkerboardColor1->getValue(3);
}

void
Settings::getCheckerboardColor2(double* r,
                                double* g,
                                double* b,
                                double* a) const
{
    *r = _checkerboardColor2->getValue(0);
    *g = _checkerboardColor2->getValue(1);
    *b = _checkerboardColor2->getValue(2);
    *a = _checkerboardColor2->getValue(3);
}

bool
Settings::isAutoProxyEnabled() const
{
    return _autoProxyWhenScrubbingTimeline->getValue();
}

void
Settings::setAutoProxyEnabled(bool enabled)
{
    _autoProxyWhenScrubbingTimeline->setValue(enabled);
    saveSetting(_autoProxyWhenScrubbingTimeline.get());
}

bool
Settings::isViewerMipRoundingNearest() const
{
    return _viewerMipRounding->getValue() == 1;
}

bool
Settings::isZoomedOutDemosaicFull() const
{
    return _zoomedOutDemosaic->getValue() == 1;
}

unsigned int
Settings::getAutoProxyMipmapLevel() const
{
    return (unsigned int)_autoProxyLevel->getValue() + 1;
}

int
Settings::getMaxOpenedNodesViewerContext() const
{
    return _maximumNodeViewerUIOpened->getValue();
}

Settings::Viewer3DNavigationEnum
Settings::getViewer3DNavigation() const
{
    return (Viewer3DNavigationEnum)_viewer3DNavigation->getValue();
}

double
Settings::getViewer3DGuideSize() const
{
    return _viewer3DGuideSize->getValue();
}

double
Settings::getViewer3DHandleSize() const
{
    return _viewer3DHandleSize->getValue();
}

void
Settings::setViewer3DHandleSize(double size)
{
    _viewer3DHandleSize->setValue(size);
    saveSetting(_viewer3DHandleSize.get());
}

bool
Settings::getViewer3DSnap() const
{
    return _viewer3DSnap->getValue();
}

void
Settings::setViewer3DSnap(bool snap)
{
    _viewer3DSnap->setValue(snap);
    saveSetting(_viewer3DSnap.get());
}

Settings::Viewer3DSnapModeEnum
Settings::getViewer3DSnapMode() const
{
    return (Viewer3DSnapModeEnum)_viewer3DSnapMode->getValue();
}

void
Settings::setViewer3DSnapMode(Viewer3DSnapModeEnum mode)
{
    _viewer3DSnapMode->setValue((int)mode);
    saveSetting(_viewer3DSnapMode.get());
}

double
Settings::getViewer3DSnapTranslateStep() const
{
    return _viewer3DSnapTranslateStep->getValue();
}

void
Settings::setViewer3DSnapTranslateStep(double step)
{
    _viewer3DSnapTranslateStep->setValue(step);
    saveSetting(_viewer3DSnapTranslateStep.get());
}

double
Settings::getViewer3DSnapRotateStep() const
{
    return _viewer3DSnapRotateStep->getValue();
}

void
Settings::setViewer3DSnapRotateStep(double step)
{
    _viewer3DSnapRotateStep->setValue(step);
    saveSetting(_viewer3DSnapRotateStep.get());
}

double
Settings::getViewer3DSnapScaleStep() const
{
    return _viewer3DSnapScaleStep->getValue();
}

void
Settings::setViewer3DSnapScaleStep(double step)
{
    _viewer3DSnapScaleStep->setValue(step);
    saveSetting(_viewer3DSnapScaleStep.get());
}

bool
Settings::getViewerUVSnapTarget(ViewerUVSnapTargetEnum target) const
{
    switch (target) {
    case eViewerUVSnapTargetGrid:
        return _viewerUVSnapGrid->getValue();
    case eViewerUVSnapTargetPixel:
        return _viewerUVSnapPixel->getValue();
    case eViewerUVSnapTargetTileEdge:
        return _viewerUVSnapTileEdge->getValue();
    case eViewerUVSnapTargetPoint:
        return _viewerUVSnapPoint->getValue();
    case eViewerUVSnapTargetCount:
        break;
    }

    return false;
}

void
Settings::setViewerUVSnapTarget(ViewerUVSnapTargetEnum target,
                                bool on)
{
    KnobBoolPtr knob;
    switch (target) {
    case eViewerUVSnapTargetGrid:
        knob = _viewerUVSnapGrid;
        break;
    case eViewerUVSnapTargetPixel:
        knob = _viewerUVSnapPixel;
        break;
    case eViewerUVSnapTargetTileEdge:
        knob = _viewerUVSnapTileEdge;
        break;
    case eViewerUVSnapTargetPoint:
        knob = _viewerUVSnapPoint;
        break;
    case eViewerUVSnapTargetCount:
        return;
    }
    knob->setValue(on);
    saveSetting(knob.get());
}

double
Settings::getViewerUVSnapGridSpacing() const
{
    return _viewerUVSnapGridSpacing->getValue();
}

void
Settings::setViewerUVSnapGridSpacing(double spacing)
{
    _viewerUVSnapGridSpacing->setValue(spacing);
    saveSetting(_viewerUVSnapGridSpacing.get());
}

int
Settings::getViewerUVSnapPixelWidth() const
{
    return _viewerUVSnapPixelWidth->getValue();
}

int
Settings::getViewerUVSnapPixelHeight() const
{
    return _viewerUVSnapPixelHeight->getValue();
}

void
Settings::setViewerUVSnapPixelResolution(int width,
                                         int height)
{
    _viewerUVSnapPixelWidth->setValue(width);
    saveSetting(_viewerUVSnapPixelWidth.get());
    _viewerUVSnapPixelHeight->setValue(height);
    saveSetting(_viewerUVSnapPixelHeight.get());
}

bool
Settings::getViewer3DPolygonBudget() const
{
    return _viewer3DPolygonBudget->getValue();
}

double
Settings::getViewer3DPolygonLimit() const
{
    return _viewer3DPolygonLimit->getValue();
}

bool
Settings::getViewer3DLoadBudget() const
{
    return _viewer3DLoadBudget->getValue();
}

double
Settings::getViewer3DLoadLimit() const
{
    return _viewer3DLoadLimit->getValue();
}

bool
Settings::getViewer3DCountWholeScene() const
{
    return _viewer3DCountWholeScene->getValue();
}

double
Settings::getViewer3DCullDistance() const
{
    return _viewer3DCullDistance->getValue();
}

double
Settings::getViewer3DFractionDistance() const
{
    return _viewer3DFractionDistance->getValue();
}

double
Settings::getViewer3DFractionPercent() const
{
    return _viewer3DFractionPercent->getValue();
}

int
Settings::getViewer3DBudgetBoxes() const
{
    return _viewer3DBudgetBoxes->getValue();
}

void
Settings::setViewer3DNavigation(Viewer3DNavigationEnum navigation)
{
    _viewer3DNavigation->setValue((int)navigation);
}

bool
Settings::isViewer3DNavigationKnob(const KnobI* knob) const
{
    return knob == _viewer3DNavigation.get();
}

Settings::Viewer3DTransformTargetEnum
Settings::getViewer3DTransformTarget() const
{
    return (Viewer3DTransformTargetEnum)_viewer3DTransformTarget->getValue();
}

bool
Settings::viewerNumberKeys() const
{
    return _viewerNumberKeys->getValue();
}

Settings::RotoShapeDragRenderEnum
Settings::getRotoShapeDragRender() const
{
    return (RotoShapeDragRenderEnum)_rotoShapeDragRender->getValue();
}

Settings::Viewer3DLightingEnum
Settings::getViewer3DLighting() const
{
    return (Viewer3DLightingEnum)_viewer3DLighting->getValue();
}

void
Settings::setViewer3DLighting(Viewer3DLightingEnum lighting)
{
    _viewer3DLighting->setValue((int)lighting);
    saveSetting(_viewer3DLighting.get());
}

Settings::SceneStandInModeEnum
Settings::getSceneStandInMode() const
{
    return (SceneStandInModeEnum)_sceneStandInMode->getValue();
}

int
Settings::getSceneStandInBudgetMs() const
{
    return std::max(1, _sceneStandInBudget->getValue());
}

Settings::SceneStandInBoxesEnum
Settings::getSceneStandInBoxes() const
{
    return (SceneStandInBoxesEnum)_sceneStandInBoxes->getValue();
}

int
Settings::getSceneStandInRefillDelayMs() const
{
    return std::max(0, _sceneStandInRefillDelay->getValue());
}

GpuComputeModeEnum
Settings::getGpuComputeMode() const
{
    return (GpuComputeModeEnum)_gpuComputeMode->getValue();
}

std::string
Settings::getGpuDevice() const
{
    const std::string id = _gpuDevice->getActiveEntry().id;

    return id == kGpuDeviceAutoID ? std::string() : id;
}

std::uint64_t
Settings::getGpuMemoryBudgetMB() const
{
    return (std::uint64_t)std::max(0, _gpuMemoryBudgetMB->getValue());
}

std::uint64_t
Settings::getGpuTextureBudgetMB() const
{
    return (std::uint64_t)std::max(0, _gpuTextureBudget->getValue());
}

///////////////////////////////////////////////////////
// "Caching" pane

double
Settings::getRamMaximumPercent() const
{
    return (double)_maxRAMPercent->getValue() / 100.;
}

U64
Settings::getMaximumViewerDiskCacheSize() const
{
    return (U64)( _maxViewerDiskCacheGB->getValue() ) * 1024 * 1024 * 1024;
}

U64
Settings::getMaximumDiskCacheNodeSize() const
{
    return (U64)( _maxDiskCacheNodeGB->getValue() ) * 1024 * 1024 * 1024;
}

U64
Settings::getDiskTierSizeBytes() const
{
    return (U64)(_diskTierSize->getValue()) * 1024 * 1024 * 1024;
}

std::string
Settings::getDiskTierLocation() const
{
    const std::string location = _diskTierLocation->getValue();

    return location.empty() ? defaultDiskTierLocation() : location;
}

std::string
Settings::defaultDiskTierLocation()
{
    return (QDir::homePath() + QString::fromUtf8("/.cache/Natron/tier")).toStdString();
}

///////////////////////////////////////////////////

double
Settings::getUnreachableRamPercent() const
{
    return (double)_unreachableRAMPercent->getValue() / 100.;
}

int
Settings::getNumberOfThreadsPerEffect() const
{
    return _nThreadsPerEffect->getValue();
}

int
Settings::getNumberOfThreads() const
{
    return _numberOfThreads->getValue();
}

void
Settings::setNumberOfThreads(int threadsNb)
{
    _numberOfThreads->setValue(threadsNb);
}

bool
Settings::isAutoPreviewOnForNewProjects() const
{
    return _autoPreviewEnabledForNewProjects->getValue();
}

#ifdef NATRON_DOCUMENTATION_ONLINE
int
Settings::getDocumentationSource() const
{
    return _documentationSource->getValue();
}
#endif

int
Settings::getServerPort() const
{
    return _wwwServerPort->getValue();
}

void
Settings::setServerPort(int port) const
{
    _wwwServerPort->setValue(port);
}

bool
Settings::isAutoScrollEnabled() const
{
    return _autoScroll->getValue();
}

QString
Settings::makeHTMLDocumentation(bool genHTML) const
{
    QString ret;
    QString markdown;
    QTextStream ts(&ret);
    QTextStream ms(&markdown);

    ms << ( QString::fromUtf8("<!--") + tr("Do not edit this file! It is generated automatically by %1 itself.").arg ( QString::fromUtf8( NATRON_APPLICATION_NAME) ) + QString::fromUtf8(" -->\n\n") );
    ms << tr("Preferences") << "\n==========\n\n";

    const KnobsVec& knobs = getKnobs_mt_safe();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ( (*it)->getDefaultIsSecret() ) {
            continue;
        }
        //QString knobScriptName = QString::fromUtf8( (*it)->getName().c_str() );
        QString knobLabel = convertFromPlainTextToMarkdown( QString::fromStdString( (*it)->getLabel() ), genHTML, false );
        QString knobHint = convertFromPlainTextToMarkdown( QString::fromStdString( (*it)->getHintToolTip() ), genHTML, false );
        KnobPage* isPage = dynamic_cast<KnobPage*>( it->get() );
        KnobSeparator* isSep = dynamic_cast<KnobSeparator*>( it->get() );
        if (isPage) {
            if (isPage->getParentKnob()) {
                ms << "### " << knobLabel << "\n\n";
            } else {
                ms << knobLabel << "\n----------\n\n";
            }
        } else if (isSep) {
            ms << "**" << knobLabel << "**\n\n";
        } else if ( !knobLabel.isEmpty() && !knobHint.isEmpty() ) {
            if ( ( knobLabel != QString::fromUtf8("Enabled") ) && ( knobLabel != QString::fromUtf8("Zoom support") ) ) {
                ms << "**" << knobLabel << "**\n\n";
                ms << knobHint << "\n\n";
            }
        }
    }

    if (genHTML) {
        QString prefs_head = QString::fromUtf8(
            "<!DOCTYPE html>\n"
            "<!--[if IE 8]><html class=\"no-js lt-ie9\" lang=\"en\" > <![endif]-->\n"
            "<!--[if gt IE 8]><!--> <html class=\"no-js\" lang=\"en\" > <!--<![endif]-->\n"
            "<head>\n"
            "<meta charset=\"utf-8\">\n"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
            "<title>Preferences &mdash; NATRON_DOCUMENTATION</title>\n"
            "<script type=\"text/javascript\" src=\"_static/js/modernizr.min.js\"></script>\n"
            "<script type=\"text/javascript\" id=\"documentation_options\" data-url_root=\"./\" src=\"_static/documentation_options.js\"></script>\n"
            "<script src=\"_static/jquery.js\"></script>\n"
            "<script src=\"_static/underscore.js\"></script>\n"
            "<script src=\"_static/doctools.js\"></script>\n"
            "<script src=\"_static/language_data.js\"></script>\n"
            "<script async=\"async\" src=\"https://cdnjs.cloudflare.com/ajax/libs/mathjax/2.7.5/latest.js?config=TeX-AMS-MML_HTMLorMML\"></script>\n"
            "<script type=\"text/javascript\" src=\"_static/js/theme.js\"></script>\n"
            "<link rel=\"stylesheet\" href=\"_static/css/theme.css\" type=\"text/css\" />\n"
            "<link rel=\"stylesheet\" href=\"_static/pygments.css\" type=\"text/css\" />\n"
            "<link rel=\"stylesheet\" href=\"_static/theme_overrides.css\" type=\"text/css\" />\n"
            "<link rel=\"index\" title=\"Index\" href=\"genindex.html\" />\n"
            "<link rel=\"search\" title=\"Search\" href=\"search.html\" />\n"
            "<link rel=\"next\" title=\"Environment Variables\" href=\"_environment.html\" />\n"
            "<link rel=\"prev\" title=\"Reference Guide\" href=\"_group.html\" />\n"
            "</head>\n"
            "<body class=\"wy-body-for-nav\">\n"
            "<div class=\"wy-grid-for-nav\">\n"
            "<nav data-toggle=\"wy-nav-shift\" class=\"wy-nav-side\">\n"
            "<div class=\"wy-side-scroll\">\n"
            "<div class=\"wy-side-nav-search\" >\n"
            "<a href=\"index.html\" class=\"icon icon-home\"> Natron\n"
            "<img src=\"_static/logo.png\" class=\"logo\" alt=\"Logo\"/>\n"
            "</a>\n"
            "<div class=\"version\">\n"
            "2.3\n"
            "</div>\n"
            "<div role=\"search\">\n"
            "<form id=\"rtd-search-form\" class=\"wy-form\" action=\"search.html\" method=\"get\">\n"
            "<input type=\"text\" name=\"q\" placeholder=\"Search docs\" />\n"
            "<input type=\"hidden\" name=\"check_keywords\" value=\"yes\" />\n"
            "<input type=\"hidden\" name=\"area\" value=\"default\" />\n"
            "</form>\n"
            "</div>\n"
            "</div>\n"
            "<div class=\"wy-menu wy-menu-vertical\" data-spy=\"affix\" role=\"navigation\" aria-label=\"main navigation\">\n"
            "<ul class=\"current\">\n"
            "<li class=\"toctree-l1\"><a class=\"reference internal\" href=\"guide/index.html\">User Guide</a></li>\n"
            "<li class=\"toctree-l1 current\"><a class=\"reference internal\" href=\"_group.html\">Reference Guide</a><ul class=\"current\">\n"
            "<li class=\"toctree-l2 current\"><a class=\"current reference internal\" href=\"#\">Preferences</a><ul>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#general\">General</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#threading\">Threading</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#rendering\">Rendering</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#gpu-rendering\">GPU Rendering</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#project-setup\">Project Setup</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#documentation\">Documentation</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#user-interface\">User Interface</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#color-management\">Color Management</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#caching\">Caching</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#viewer\">Viewer</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#nodegraph\">Nodegraph</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#plug-ins\">Plug-ins</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#python\">Python</a></li>\n"
            "<li class=\"toctree-l3\"><a class=\"reference internal\" href=\"#appearance\">Appearance</a><ul>\n"
            "<li class=\"toctree-l4\"><a class=\"reference internal\" href=\"#main-window\">Main Window</a></li>\n"
            "<li class=\"toctree-l4\"><a class=\"reference internal\" href=\"#curve-editor\">Curve Editor</a></li>\n"
            "<li class=\"toctree-l4\"><a class=\"reference internal\" href=\"#dope-sheet\">Dope Sheet</a></li>\n"
            "<li class=\"toctree-l4\"><a class=\"reference internal\" href=\"#node-graph\">Node Graph</a></li>\n"
            "<li class=\"toctree-l4\"><a class=\"reference internal\" href=\"#script-editor\">Script Editor</a></li>\n"
            "</ul>\n"
            "</li>\n"
            "</ul>\n"
            "</li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_environment.html\">Environment Variables</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupImage.html\">Image nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupDraw.html\">Draw nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupTime.html\">Time nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupChannel.html\">Channel nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupColor.html\">Color nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupFilter.html\">Filter nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupKeyer.html\">Keyer nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupMerge.html\">Merge nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupTransform.html\">Transform nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupViews.html\">Views nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupOther.html\">Other nodes</a></li>\n"
            "<li class=\"toctree-l2\"><a class=\"reference internal\" href=\"_groupExtra.html\">Extra nodes</a></li>\n"
            "</ul>\n"
            "</li>\n"
            "<li class=\"toctree-l1\"><a class=\"reference internal\" href=\"devel/index.html\">Developers Guide</a></li>\n"
            "</ul>\n"
            "</div>\n"
            "</div>\n"
            "</nav>\n"
            "<section data-toggle=\"wy-nav-shift\" class=\"wy-nav-content-wrap\">\n"
            "<nav class=\"wy-nav-top\" aria-label=\"top navigation\">\n"
            "<i data-toggle=\"wy-nav-top\" class=\"fa fa-bars\"></i>\n"
            "<a href=\"index.html\">Natron</a>\n"
            "</nav>\n"
            "<div class=\"wy-nav-content\">\n"
            "<div class=\"rst-content\">\n"
            "<div role=\"navigation\" aria-label=\"breadcrumbs navigation\">\n"
            "<ul class=\"wy-breadcrumbs\">\n"
            "<li><a href=\"index.html\">Docs</a> &raquo;</li>\n"
            "<li><a href=\"_group.html\">Reference Guide</a> &raquo;</li>\n"
            "<li>Preferences</li>\n"
            "<li class=\"wy-breadcrumbs-aside\">\n"
            "<a href=\"_sources/_prefs.rst.txt\" rel=\"nofollow\"> View page source</a>\n"
            "</li>\n"
            "</ul>\n"
            "<hr/>\n"
            "</div>\n"
            "<div role=\"main\" class=\"document\" itemscope=\"itemscope\" itemtype=\"http://schema.org/Article\">\n"
            "<div itemprop=\"articleBody\">\n"
            "<div class=\"section\" id=\"preferences\">\n");

        QString prefs_foot =
        QString::fromUtf8(
        "</div>\n"
        "</div>\n"
        "</div>\n"
        "<footer>\n"
        "<div class=\"rst-footer-buttons\" role=\"navigation\" aria-label=\"footer navigation\">\n"
        "<a href=\"_environment.html\" class=\"btn btn-neutral float-right\" title=\"Environment Variables\" accesskey=\"n\" rel=\"next\">Next <span class=\"fa fa-arrow-circle-right\"></span></a>\n"
        "<a href=\"_group.html\" class=\"btn btn-neutral float-left\" title=\"Reference Guide\" accesskey=\"p\" rel=\"prev\"><span class=\"fa fa-arrow-circle-left\"></span> Previous</a>\n"
        "</div>\n"
        "<hr/>\n"
        "<div role=\"contentinfo\">\n"
        "<p>\n"
        "&copy; Copyright 2013-2023 The Natron documentation authors, licensed under CC BY-SA 4.0\n"
        "</p>\n"
        "</div>\n"
        "Built with <a href=\"http://sphinx-doc.org/\">Sphinx</a> using a <a href=\"https://github.com/rtfd/sphinx_rtd_theme\">theme</a> provided by <a href=\"https://readthedocs.org\">Read the Docs</a>.\n"
        "</footer>\n"
        "</div>\n"
        "</div>\n"
        "</section>\n"
        "</div>\n"
        "<script type=\"text/javascript\">\n"
        "jQuery(function () {\n"
        "SphinxRtdTheme.Navigation.enable(true);\n"
        "});\n"
        "</script>\n"
        "</body>\n"
        "</html>\n");

        ts << prefs_head;
        QString html = Markdown::convert2html(markdown);
        ts << Markdown::fixSettingsHTML(html);
        ts << prefs_foot;
    } else {
        ts << markdown;
    }

    return ret;
} // Settings::makeHTMLDocumentation

void
Settings::populateSystemFonts(const QSettings& settings,
                              const std::vector<std::string>& fonts)
{
    std::vector<ChoiceOption> options(fonts.size());
    for (std::size_t i = 0; i < fonts.size(); ++i) {
        options[i].id = fonts[i];
    }
    _systemFontChoice->populateChoices(options);
    _scriptEditorFontChoice->populateChoices(options);

    for (U32 i = 0; i < fonts.size(); ++i) {
        if (fonts[i] == NATRON_FONT) {
            _systemFontChoice->setDefaultValue(i);
        }
        if (fonts[i] == NATRON_SCRIPT_FONT) {
            _scriptEditorFontChoice->setDefaultValue(i);
        }
    }
    ///Now restore properly the system font choice
    {
        QString name = QString::fromUtf8( _systemFontChoice->getName().c_str() );
        if ( settings.contains(name) ) {
            std::string value = settings.value(name).toString().toStdString();
            for (U32 i = 0; i < fonts.size(); ++i) {
                if (fonts[i] == value) {
                    _systemFontChoice->setValue(i);
                    break;
                }
            }
        }
    }
    {
        QString name = QString::fromUtf8( _scriptEditorFontChoice->getName().c_str() );
        if ( settings.contains(name) ) {
            std::string value = settings.value(name).toString().toStdString();
            for (U32 i = 0; i < fonts.size(); ++i) {
                if (fonts[i] == value) {
                    _scriptEditorFontChoice->setValue(i);
                    break;
                }
            }
        }
    }
}

void
Settings::getOpenFXPluginsSearchPaths(std::list<std::string>* paths) const
{
    assert(paths);
    try {
        _extraPluginPaths->getPaths(paths);
    } catch (std::logic_error&) {
        paths->clear();
    }
}

bool
Settings::getUseStdOFXPluginsLocation() const
{
    return _useStdOFXPluginsLocation->getValue();
}

void
Settings::restoreDefault()
{
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    if ( !QFile::remove( settings.fileName() ) ) {
        qDebug() << "Failed to remove settings ( " << settings.fileName() << " ).";
    }

    beginChanges();
    const KnobsVec & knobs = getKnobs();
    for (U32 i = 0; i < knobs.size(); ++i) {
        for (int j = 0; j < knobs[i]->getDimension(); ++j) {
            knobs[i]->resetToDefaultValue(j);
        }
    }
    setCachingLabels();
    endChanges();
}

int
Settings::getMaximumUndoSteps() const
{
    return _maxUndoSteps->getValue();
}

int
Settings::getAutoSaveDelayMS() const
{
    return _autoSaveDelay->getValue() * 1000;
}

bool
Settings::isAutoSaveEnabledForUnsavedProjects() const
{
    return _autoSaveUnSavedProjects->getValue();
}

int
Settings::saveVersions() const
{
    return _saveVersions->getValue();
}


bool
Settings::isSnapToNodeEnabled() const
{
    return _snapNodesToConnections->getValue();
}

bool
Settings::isCreateLinkWithAnchorEnabled() const
{
    return _createLinkWithAnchor->getValue();
}

bool
Settings::isCheckForUpdatesEnabled() const
{
    return _checkForUpdates->getValue();
}

void
Settings::setCheckUpdatesEnabled(bool enabled)
{
    _checkForUpdates->setValue(enabled);
    saveSetting( _checkForUpdates.get() );
}

int
Settings::getMaxPanelsOpened() const
{
    return _maxPanelsOpened->getValue();
}

void
Settings::setMaxPanelsOpened(int maxPanels)
{
    _maxPanelsOpened->setValue(maxPanels);
    saveSetting( _maxPanelsOpened.get() );
}

bool
Settings::loadBundledPlugins() const
{
    return _loadBundledPlugins->getValue();
}

bool
Settings::preferBundledPlugins() const
{
    return _preferBundledPlugins->getValue();
}

void
Settings::getDefaultNodeColor(float *r,
                              float *g,
                              float *b) const
{
    *r = _defaultNodeColor->getValue(0);
    *g = _defaultNodeColor->getValue(1);
    *b = _defaultNodeColor->getValue(2);
}

void
Settings::getDefaultBackdropColor(float *r,
                                  float *g,
                                  float *b) const
{
    *r = _defaultBackdropColor->getValue(0);
    *g = _defaultBackdropColor->getValue(1);
    *b = _defaultBackdropColor->getValue(2);
}

void
Settings::getGeneratorColor(float *r,
                            float *g,
                            float *b) const
{
    *r = _defaultGeneratorColor->getValue(0);
    *g = _defaultGeneratorColor->getValue(1);
    *b = _defaultGeneratorColor->getValue(2);
}

void
Settings::getReaderColor(float *r,
                         float *g,
                         float *b) const
{
    *r = _defaultReaderColor->getValue(0);
    *g = _defaultReaderColor->getValue(1);
    *b = _defaultReaderColor->getValue(2);
}

void
Settings::getWriterColor(float *r,
                         float *g,
                         float *b) const
{
    *r = _defaultWriterColor->getValue(0);
    *g = _defaultWriterColor->getValue(1);
    *b = _defaultWriterColor->getValue(2);
}

void
Settings::getColorGroupColor(float *r,
                             float *g,
                             float *b) const
{
    *r = _defaultColorGroupColor->getValue(0);
    *g = _defaultColorGroupColor->getValue(1);
    *b = _defaultColorGroupColor->getValue(2);
}

void
Settings::getFilterGroupColor(float *r,
                              float *g,
                              float *b) const
{
    *r = _defaultFilterGroupColor->getValue(0);
    *g = _defaultFilterGroupColor->getValue(1);
    *b = _defaultFilterGroupColor->getValue(2);
}

void
Settings::getTransformGroupColor(float *r,
                                 float *g,
                                 float *b) const
{
    *r = _defaultTransformGroupColor->getValue(0);
    *g = _defaultTransformGroupColor->getValue(1);
    *b = _defaultTransformGroupColor->getValue(2);
}

void
Settings::getTimeGroupColor(float *r,
                            float *g,
                            float *b) const
{
    *r = _defaultTimeGroupColor->getValue(0);
    *g = _defaultTimeGroupColor->getValue(1);
    *b = _defaultTimeGroupColor->getValue(2);
}

void
Settings::getDrawGroupColor(float *r,
                            float *g,
                            float *b) const
{
    *r = _defaultDrawGroupColor->getValue(0);
    *g = _defaultDrawGroupColor->getValue(1);
    *b = _defaultDrawGroupColor->getValue(2);
}

void
Settings::getKeyerGroupColor(float *r,
                             float *g,
                             float *b) const
{
    *r = _defaultKeyerGroupColor->getValue(0);
    *g = _defaultKeyerGroupColor->getValue(1);
    *b = _defaultKeyerGroupColor->getValue(2);
}

void
Settings::getChannelGroupColor(float *r,
                               float *g,
                               float *b) const
{
    *r = _defaultChannelGroupColor->getValue(0);
    *g = _defaultChannelGroupColor->getValue(1);
    *b = _defaultChannelGroupColor->getValue(2);
}

void
Settings::getMergeGroupColor(float *r,
                             float *g,
                             float *b) const
{
    *r = _defaultMergeGroupColor->getValue(0);
    *g = _defaultMergeGroupColor->getValue(1);
    *b = _defaultMergeGroupColor->getValue(2);
}

void
Settings::getViewsGroupColor(float *r,
                             float *g,
                             float *b) const
{
    *r = _defaultViewsGroupColor->getValue(0);
    *g = _defaultViewsGroupColor->getValue(1);
    *b = _defaultViewsGroupColor->getValue(2);
}

void
Settings::getDeepGroupColor(float *r,
                            float *g,
                            float *b) const
{
    *r = _defaultDeepGroupColor->getValue(0);
    *g = _defaultDeepGroupColor->getValue(1);
    *b = _defaultDeepGroupColor->getValue(2);
}

void
Settings::getNative3DGroupColor(float* r,
                                float* g,
                                float* b) const
{
    *r = _defaultNative3DGroupColor->getValue(0);
    *g = _defaultNative3DGroupColor->getValue(1);
    *b = _defaultNative3DGroupColor->getValue(2);
}

void
Settings::getUsd3DGroupColor(float* r,
                             float* g,
                             float* b) const
{
    *r = _defaultUsd3DGroupColor->getValue(0);
    *g = _defaultUsd3DGroupColor->getValue(1);
    *b = _defaultUsd3DGroupColor->getValue(2);
}

void
Settings::getVDBGroupColor(float* r,
                           float* g,
                           float* b) const
{
    *r = _defaultVDBGroupColor->getValue(0);
    *g = _defaultVDBGroupColor->getValue(1);
    *b = _defaultVDBGroupColor->getValue(2);
}

void
Settings::getNodeCategoryColor(NodeCategoryEnum category,
                               float* r,
                               float* g,
                               float* b) const
{
    switch (category) {
    case eNodeCategoryRead:
        getReaderColor(r, g, b);
        break;
    case eNodeCategoryWrite:
        getWriterColor(r, g, b);
        break;
    case eNodeCategoryGenerator:
        getGeneratorColor(r, g, b);
        break;
    case eNodeCategoryColor:
        getColorGroupColor(r, g, b);
        break;
    case eNodeCategoryFilter:
        getFilterGroupColor(r, g, b);
        break;
    case eNodeCategoryChannel:
        getChannelGroupColor(r, g, b);
        break;
    case eNodeCategoryKeyer:
        getKeyerGroupColor(r, g, b);
        break;
    case eNodeCategoryMerge:
        getMergeGroupColor(r, g, b);
        break;
    case eNodeCategoryDraw:
        getDrawGroupColor(r, g, b);
        break;
    case eNodeCategoryTime:
        getTimeGroupColor(r, g, b);
        break;
    case eNodeCategoryTransform:
        getTransformGroupColor(r, g, b);
        break;
    case eNodeCategoryViews:
        getViewsGroupColor(r, g, b);
        break;
    case eNodeCategoryDeep:
        getDeepGroupColor(r, g, b);
        break;
    case eNodeCategoryNative3D:
        getNative3DGroupColor(r, g, b);
        break;
    case eNodeCategoryUsd3D:
        getUsd3DGroupColor(r, g, b);
        break;
    case eNodeCategoryVDB:
        getVDBGroupColor(r, g, b);
        break;
    case eNodeCategoryOther:
    default:
        getDefaultNodeColor(r, g, b);
        break;
    }
}

void
Settings::getEdgeDeepColor(float* r,
                           float* g,
                           float* b) const
{
    *r = _edgeDeepColor->getValue(0);
    *g = _edgeDeepColor->getValue(1);
    *b = _edgeDeepColor->getValue(2);
}

void
Settings::getEdgeSceneColor(float* r,
                            float* g,
                            float* b) const
{
    *r = _edgeSceneColor->getValue(0);
    *g = _edgeSceneColor->getValue(1);
    *b = _edgeSceneColor->getValue(2);
}

void
Settings::getEdgeRawColor(float* r,
                          float* g,
                          float* b) const
{
    *r = _edgeRawColor->getValue(0);
    *g = _edgeRawColor->getValue(1);
    *b = _edgeRawColor->getValue(2);
}

void
Settings::getEdgeVDBColor(float* r,
                          float* g,
                          float* b) const
{
    *r = _edgeVDBColor->getValue(0);
    *g = _edgeVDBColor->getValue(1);
    *b = _edgeVDBColor->getValue(2);
}

void
Settings::getEdgeNetworkColor(float* r,
                              float* g,
                              float* b) const
{
    *r = _edgeNetworkColor->getValue(0);
    *g = _edgeNetworkColor->getValue(1);
    *b = _edgeNetworkColor->getValue(2);
}

void
Settings::getLinkLineColor(float* r,
                           float* g,
                           float* b) const
{
    *r = _linkLineColor->getValue(0);
    *g = _linkLineColor->getValue(1);
    *b = _linkLineColor->getValue(2);
}

void
Settings::getExpressionLineColor(float* r,
                                 float* g,
                                 float* b) const
{
    *r = _expressionLineColor->getValue(0);
    *g = _expressionLineColor->getValue(1);
    *b = _expressionLineColor->getValue(2);
}

bool
Settings::isLinkLinesVisible() const
{
    return _showLinkLines->getValue();
}

bool
Settings::isExpressionLinesVisible() const
{
    return _showExpressionLines->getValue();
}

bool
Settings::isGpuRegionOverlayEnabled() const
{
    return _showGpuRegions->getValue();
}

void
Settings::setGpuRegionOverlayEnabled(bool enabled)
{
    _showGpuRegions->setValue(enabled);
}

bool
Settings::getEdgeKindColor(DataKindEnum kind,
                           float* r,
                           float* g,
                           float* b) const
{
    switch (kind) {
    case eDataKindDeep:
        getEdgeDeepColor(r, g, b);
        return true;
    case eDataKindScene:
        getEdgeSceneColor(r, g, b);
        return true;
    case eDataKindRaw:
        getEdgeRawColor(r, g, b);
        return true;
    case eDataKindGeometry:
        getNative3DGroupColor(r, g, b);
        return true;
    case eDataKindNetwork:
        getEdgeNetworkColor(r, g, b);
        return true;
    case eDataKindImage:
    case eDataKindPolymorphic:
    default:
        return false;
    }
}

bool
Settings::getEdgeColor(DataKindEnum kind,
                       NodeCategoryEnum sourceCategory,
                       float* r,
                       float* g,
                       float* b) const
{
    if ((sourceCategory == eNodeCategoryVDB) && (kind != eDataKindNetwork)) {
        getEdgeVDBColor(r, g, b);
        return true;
    }

    return getEdgeKindColor(kind, r, g, b);
}

int
Settings::getDisconnectedArrowLength() const
{
    return _disconnectedArrowLength->getValue();
}

int
Settings::getPipeWidth() const
{
    return _pipeWidth->getValue();
}

double
Settings::getArrowheadWidth() const
{
    return _arrowheadWidth->getValue();
}

double
Settings::getArrowheadLength() const
{
    return _arrowheadLength->getValue();
}

int
Settings::getOutputStubLength() const
{
    return _outputStubLength->getValue();
}

Settings::OutputStyleEnum
Settings::getOutputStyle() const
{
    return (OutputStyleEnum)_outputStyle->getValue();
}

Settings::PipeShapeEnum
Settings::getPipeShape() const
{
    return (PipeShapeEnum)_pipeShape->getValue();
}

Settings::VerticalInputNamesEnum
Settings::getVerticalInputNames() const
{
    return (VerticalInputNamesEnum)_verticalInputNames->getValue();
}

Settings::NodeStyleEnum
Settings::getNodeStyle(NodeFamilyEnum family) const
{
    switch (family) {
    case eNodeFamilyUsd:
        return (NodeStyleEnum)_usdNodeStyle->getValue();
    case eNodeFamilyGeometry:
        return (NodeStyleEnum)_geometryNodeStyle->getValue();
    case eNodeFamilyImage:
    default:
        return (NodeStyleEnum)_imageNodeStyle->getValue();
    }
}

Settings::ShapedNodeIconPlacementEnum
Settings::getShapedNodeIconPlacement() const
{
    return (ShapedNodeIconPlacementEnum)_shapedNodeIconPlacement->getValue();
}

std::string
Settings::getHostName() const
{
    int entry_i =  _hostName->getValue();
    std::vector<ChoiceOption> entries = _hostName->getEntries_mt_safe();

    if ( (entry_i >= 0) && ( entry_i < (int)entries.size() ) && (entries[entry_i].id == NATRON_CUSTOM_HOST_NAME_ENTRY) ) {
        return _customHostName->getValue();
    } else {
        if ( (entry_i >= 0) && ( entry_i < (int)_knownHostNames.size() ) ) {
            return _knownHostNames[entry_i].id;
        }

        return std::string();
    }
}

bool
Settings::getRenderOnEditingFinishedOnly() const
{
    return _renderOnEditingFinished->getValue();
}

void
Settings::setRenderOnEditingFinishedOnly(bool render)
{
    _renderOnEditingFinished->setValue(render);
    saveSetting(_renderOnEditingFinished.get());
}

bool
Settings::getPhotoBackgroundThumbnails() const
{
    return _photoBackgroundThumbnails->getValue();
}

void
Settings::setPhotoBackgroundThumbnails(bool enabled)
{
    _photoBackgroundThumbnails->setValue(enabled);
    saveSetting(_photoBackgroundThumbnails.get());
}

std::string
Settings::getPhotoDefaultTemplate() const
{
    const std::string id = _photoDefaultTemplate->getActiveEntry().id;
    const std::string path = photoTemplatePath(id);
    if (path.empty() && !id.empty() && (id != kPhotoBuiltinTemplateId)) {
        std::lock_guard<std::mutex> lock(_photoTemplatesLoggedMissingMutex);
        if (_photoTemplatesLoggedMissing.insert(id).second) {
            appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("Photo Default Template"),
                                            QDateTime::currentDateTime(),
                                            tr("The photo template %1 is missing; new takes start from the built-in take.")
                                                .arg(QString::fromStdString(photoTemplatesFolderPath() + "/" + id)));
        }
    }

    return path;
}

std::string
Settings::getDefaultLayoutFile() const
{
    return _defaultLayoutFile->getValue();
}

#ifdef Q_OS_WIN
bool
Settings::getEnableConsoleWindow() const
{
    return _enableConsoleWindow->getValue();
}
#endif

bool
Settings::useCursorPositionIncrements() const
{
    return _useCursorPositionIncrements->getValue();
}

Settings::EditModeFeedbackEnum
Settings::getEditModeFeedback() const
{
    return (EditModeFeedbackEnum)_editModeFeedback->getValue();
}

Settings::EditModeHintDisplayEnum
Settings::getEditModeHintDisplay() const
{
    return (EditModeHintDisplayEnum)_editModeHintDisplay->getValue();
}

bool
Settings::getEditModeRotateClockwise() const
{
    return _editModeRotateClockwise->getValue();
}

Settings::ColorTrackballWheelWidthEnum
Settings::getColorTrackballWheelWidth() const
{
    return (ColorTrackballWheelWidthEnum)_colorTrackballWheelWidth->getValue();
}

double
Settings::getColorTrackballWheelFraction() const
{
    switch (getColorTrackballWheelWidth()) {
    case eColorTrackballWheelWidthHalf:
        return 1. / 2.;
    case eColorTrackballWheelWidthQuarter:
        return 1. / 4.;
    case eColorTrackballWheelWidthFifth:
        return 1. / 5.;
    case eColorTrackballWheelWidthThird:
    default:
        return 1. / 3.;
    }
}

bool
Settings::isAutoProjectFormatEnabled() const
{
    return _firstReadSetProjectFormat->getValue();
}

bool
Settings::isDevelopRawOnReadEnabled() const
{
    return _developRawOnRead->getValue();
}

bool
Settings::isDevelopRawNeuralDemosaic() const
{
    return _developRawDemosaic->getValue() == 1;
}

bool
Settings::isDevelopRawDenoiseEnabled() const
{
    return _developRawDenoise->getValue();
}

bool
Settings::isAiEnabled() const
{
    return _aiEnabled->getValue();
}

AiDeviceEnum
Settings::resolveAiDevice(AiDeviceEnum setting,
                          const char* env)
{
    if (env) {
        std::string v(env);
        for (char& c : v) {
            c = (char)std::tolower((unsigned char)c);
        }
        for (std::size_t i = 0; i < sizeof(kAiDeviceIDs) / sizeof(kAiDeviceIDs[0]); ++i) {
            if (v == kAiDeviceIDs[i]) {
                return (AiDeviceEnum)i;
            }
        }
    }
    switch (setting) {
    case eAiDeviceAuto:
    case eAiDeviceCpu:
    case eAiDeviceVulkan:
        return setting;
    }

    return eAiDeviceAuto;
}

AiDeviceEnum
Settings::getAiDevice() const
{
    return resolveAiDevice((AiDeviceEnum)_aiDevice->getValue(), std::getenv("NATRON_AI_DEVICE"));
}

int
Settings::getAiGpuIndex() const
{
    return std::max(0, _aiGpuIndex->getValue());
}

int
Settings::getAiThreads() const
{
    return std::max(0, _aiThreads->getValue());
}

std::string
Settings::getAiDefaultModel(AiModelTask task) const
{
    const QJsonObject defaults = QJsonDocument::fromJson(QByteArray::fromStdString(_aiDefaultModels->getValue())).object();

    return defaults.value(QString::fromUtf8(aiModelTaskName(task).data(), (int)aiModelTaskName(task).size())).toString().toStdString();
}

void
Settings::setAiDefaultModel(AiModelTask task,
                            const std::string& id)
{
    QJsonObject defaults = QJsonDocument::fromJson(QByteArray::fromStdString(_aiDefaultModels->getValue())).object();
    const QString key = QString::fromUtf8(aiModelTaskName(task).data(), (int)aiModelTaskName(task).size());

    if (id.empty()) {
        defaults.remove(key);
    } else {
        defaults.insert(key, QString::fromStdString(id));
    }
    _aiDefaultModels->setValue(QJsonDocument(defaults).toJson(QJsonDocument::Compact).toStdString());
}

bool
Settings::isAutoFixRelativeFilePathEnabled() const
{
    return _fixPathsOnProjectPathChanged->getValue();
}

int
Settings::getNumberOfParallelRenders() const
{
    return _numberOfParallelRenders->getValue();
}

void
Settings::setNumberOfParallelRenders(int nb)
{
    _numberOfParallelRenders->setValue(nb);
}

bool
Settings::areRGBPixelComponentsSupported() const
{
    return _activateRGBSupport->getValue();
}

U64
Settings::getRenderAffectingDigest() const
{
    ContentHasher h;

    h.appendU64(_renderAffectingKnobs.size());
    for (std::size_t i = 0; i < _renderAffectingKnobs.size(); ++i) {
        h.appendString(_renderAffectingKnobs[i]->getName());
        h.appendU64(_renderAffectingKnobs[i]->getContentHash());
    }

    return h.finalize();
}

bool
Settings::isRenderAffecting(const KnobI* knob) const
{
    for (std::size_t i = 0; i < _renderAffectingKnobs.size(); ++i) {
        if (_renderAffectingKnobs[i].get() == knob) {
            return true;
        }
    }

    return false;
}

bool
Settings::isTransformConcatenationEnabled() const
{
    return _activateTransformConcatenationSupport->getValue();
}

bool
Settings::useGlobalThreadPool() const
{
    return _useThreadPool->getValue();
}

void
Settings::setUseGlobalThreadPool(bool use)
{
    _useThreadPool->setValue(use);
}

bool
Settings::useInputAForMergeAutoConnect() const
{
    return _useInputAForMergeAutoConnect->getValue();
}

bool
Settings::isAutoTurboEnabled() const
{
    return _autoTurbo->getValue();
}

void
Settings::setAutoTurboModeEnabled(bool e)
{
    _autoTurbo->setValue(e);
}

void
Settings::getPythonGroupsSearchPaths(std::list<std::string>* templates) const
{
    _templatesPluginPaths->getPaths(templates);
}

void
Settings::appendPythonGroupsPath(const std::string& path)
{
    _templatesPluginPaths->appendPath(path);
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );
    settings.setValue( QString::fromUtf8( _templatesPluginPaths->getName().c_str() ), QVariant( QString::fromUtf8( _templatesPluginPaths->getValue(0).c_str() ) ) );
}

namespace {

QString
canonicalAssetGalleryPath(const std::string& path)
{
    const QStringList canonical = AssetGalleryScan::canonicalRoots(QStringList(QString::fromUtf8(path.c_str())));

    return canonical.isEmpty() ? QString() : canonical.front();
}

void
persistPathKnob(const KnobPathPtr& knob)
{
    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
    settings.setValue(QString::fromUtf8(knob->getName().c_str()), QVariant(QString::fromUtf8(knob->getValue(0).c_str())));
}

} // anon namespace

void
Settings::getAssetGalleryPaths(std::list<std::string>* paths) const
{
    _assetGalleryPaths->getPaths(paths);
}

bool
Settings::appendAssetGalleryPath(const std::string& path)
{
    const QString canonical = canonicalAssetGalleryPath(path);
    if (canonical.isEmpty()) {
        return false;
    }
    std::list<std::string> existing;
    _assetGalleryPaths->getPaths(&existing);
    for (const std::string& other : existing) {
        if (canonicalAssetGalleryPath(other) == canonical) {
            return false;
        }
    }
    _assetGalleryPaths->appendPath(QString::fromUtf8(path.c_str()).trimmed().toStdString());
    persistPathKnob(_assetGalleryPaths);

    return true;
}

bool
Settings::removeAssetGalleryPath(const std::string& path)
{
    const QString canonical = canonicalAssetGalleryPath(path);
    std::list<std::vector<std::string>> table;
    _assetGalleryPaths->getTable(&table);
    const std::size_t before = table.size();
    table.remove_if([&](const std::vector<std::string>& row) {
        return (row.size() == 2) && ((row[1] == path) || (!canonical.isEmpty() && (canonicalAssetGalleryPath(row[1]) == canonical)));
    });
    if (table.size() == before) {
        return false;
    }
    _assetGalleryPaths->setTable(table);
    persistPathKnob(_assetGalleryPaths);

    return true;
}

KnobPathPtr
Settings::getAssetGalleryPathsKnob() const
{
    return _assetGalleryPaths;
}

void
Settings::getRecipeFolders(std::list<std::string>* paths) const
{
    _recipeFolders->getPaths(paths);
}

KnobPathPtr
Settings::getRecipeFoldersKnob() const
{
    return _recipeFolders;
}

Settings::MonitorProfileModeEnum
Settings::getMonitorProfileMode() const
{
    return (MonitorProfileModeEnum)_monitorProfile->getValue();
}

std::string
Settings::getMonitorProfileFile() const
{
    return _monitorProfileFile->getValue();
}

KnobChoicePtr
Settings::getMonitorProfileModeKnob() const
{
    return _monitorProfile;
}

KnobFilePtr
Settings::getMonitorProfileFileKnob() const
{
    return _monitorProfileFile;
}

std::string
Settings::getDefaultOnProjectLoadedCB()
{
    return _defaultOnProjectLoaded->getValue();
}

std::string
Settings::getDefaultOnProjectSaveCB()
{
    return _defaultOnProjectSave->getValue();
}

std::string
Settings::getDefaultOnProjectCloseCB()
{
    return _defaultOnProjectClose->getValue();
}

std::string
Settings::getDefaultOnNodeCreatedCB()
{
    return _defaultOnNodeCreated->getValue();
}

std::string
Settings::getDefaultOnNodeDeleteCB()
{
    return _defaultOnNodeDelete->getValue();
}

std::string
Settings::getOnProjectCreatedCB()
{
    return _onProjectCreated->getValue();
}

bool
Settings::isLoadFromPyPlugsEnabled() const
{
    return _loadPyPlugsFromPythonScript->getValue();
}

bool
Settings::isAutoDeclaredVariablePrintActivated() const
{
    return _echoVariableDeclarationToPython->getValue();
}

void
Settings::setAutoDeclaredVariablePrintEnabled(bool enabled)
{
    _echoVariableDeclarationToPython->setValue(enabled);
    saveSetting( _echoVariableDeclarationToPython.get() );
}

bool
Settings::isPluginIconActivatedOnNodeGraph() const
{
    return _usePluginIconsInNodeGraph->getValue();
}

bool
Settings::isNodeGraphAntiAliasingEnabled() const
{
    return _useAntiAliasing->getValue();
}

void
Settings::getSunkenColor(double* r,
                         double* g,
                         double* b) const
{
    *r = _sunkenColor->getValue(0);
    *g = _sunkenColor->getValue(1);
    *b = _sunkenColor->getValue(2);
}

void
Settings::getBaseColor(double* r,
                       double* g,
                       double* b) const
{
    *r = _baseColor->getValue(0);
    *g = _baseColor->getValue(1);
    *b = _baseColor->getValue(2);
}

void
Settings::getRaisedColor(double* r,
                         double* g,
                         double* b) const
{
    *r = _raisedColor->getValue(0);
    *g = _raisedColor->getValue(1);
    *b = _raisedColor->getValue(2);
}

void
Settings::getSelectionColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _selectionColor->getValue(0);
    *g = _selectionColor->getValue(1);
    *b = _selectionColor->getValue(2);
}

void
Settings::getInterpolatedColor(double* r,
                               double* g,
                               double* b) const
{
    *r = _interpolatedColor->getValue(0);
    *g = _interpolatedColor->getValue(1);
    *b = _interpolatedColor->getValue(2);
}

void
Settings::getKeyframeColor(double* r,
                           double* g,
                           double* b) const
{
    *r = _keyframeColor->getValue(0);
    *g = _keyframeColor->getValue(1);
    *b = _keyframeColor->getValue(2);
}

void
Settings::getTrackerKeyframeColor(double* r,
                                  double* g,
                                  double* b) const
{
    *r = _trackerKeyframeColor->getValue(0);
    *g = _trackerKeyframeColor->getValue(1);
    *b = _trackerKeyframeColor->getValue(2);
}

void
Settings::getExprColor(double* r,
                       double* g,
                       double* b) const
{
    *r = _exprColor->getValue(0);
    *g = _exprColor->getValue(1);
    *b = _exprColor->getValue(2);
}

void
Settings::getDrivenColor(double* r,
                         double* g,
                         double* b) const
{
    *r = _drivenColor->getValue(0);
    *g = _drivenColor->getValue(1);
    *b = _drivenColor->getValue(2);
}

void
Settings::getTextColor(double* r,
                       double* g,
                       double* b) const
{
    *r = _textColor->getValue(0);
    *g = _textColor->getValue(1);
    *b = _textColor->getValue(2);
}

void
Settings::getAltTextColor(double* r,
                          double* g,
                          double* b) const
{
    *r = _altTextColor->getValue(0);
    *g = _altTextColor->getValue(1);
    *b = _altTextColor->getValue(2);
}

void
Settings::getTimelinePlayheadColor(double* r,
                                   double* g,
                                   double* b) const
{
    *r = _timelinePlayheadColor->getValue(0);
    *g = _timelinePlayheadColor->getValue(1);
    *b = _timelinePlayheadColor->getValue(2);
}

void
Settings::getTimelineBoundsColor(double* r,
                                 double* g,
                                 double* b) const
{
    *r = _timelineBoundsColor->getValue(0);
    *g = _timelineBoundsColor->getValue(1);
    *b = _timelineBoundsColor->getValue(2);
}

void
Settings::getTimelineBGColor(double* r,
                             double* g,
                             double* b) const
{
    *r = _timelineBGColor->getValue(0);
    *g = _timelineBGColor->getValue(1);
    *b = _timelineBGColor->getValue(2);
}

void
Settings::getCachedFrameColor(double* r,
                              double* g,
                              double* b) const
{
    *r = _cachedFrameColor->getValue(0);
    *g = _cachedFrameColor->getValue(1);
    *b = _cachedFrameColor->getValue(2);
}

void
Settings::getDiskCachedColor(double* r,
                             double* g,
                             double* b) const
{
    *r = _diskCachedFrameColor->getValue(0);
    *g = _diskCachedFrameColor->getValue(1);
    *b = _diskCachedFrameColor->getValue(2);
}

void
Settings::getCurveEditorBGColor(double* r,
                                double* g,
                                double* b) const
{
    *r = _curveEditorBGColor->getValue(0);
    *g = _curveEditorBGColor->getValue(1);
    *b = _curveEditorBGColor->getValue(2);
}

void
Settings::getCurveEditorGridColor(double* r,
                                  double* g,
                                  double* b) const
{
    *r = _gridColor->getValue(0);
    *g = _gridColor->getValue(1);
    *b = _gridColor->getValue(2);
}

void
Settings::getCurveEditorScaleColor(double* r,
                                   double* g,
                                   double* b) const
{
    *r = _curveEditorScaleColor->getValue(0);
    *g = _curveEditorScaleColor->getValue(1);
    *b = _curveEditorScaleColor->getValue(2);
}

void
Settings::getDopeSheetEditorBackgroundColor(double *r,
                                            double *g,
                                            double *b) const
{
    *r = _dopeSheetEditorBackgroundColor->getValue(0);
    *g = _dopeSheetEditorBackgroundColor->getValue(1);
    *b = _dopeSheetEditorBackgroundColor->getValue(2);
}

void
Settings::getDopeSheetEditorRootRowBackgroundColor(double *r,
                                                   double *g,
                                                   double *b,
                                                   double *a) const
{
    *r = _dopeSheetEditorRootSectionBackgroundColor->getValue(0);
    *g = _dopeSheetEditorRootSectionBackgroundColor->getValue(1);
    *b = _dopeSheetEditorRootSectionBackgroundColor->getValue(2);
    *a = _dopeSheetEditorRootSectionBackgroundColor->getValue(3);
}

void
Settings::getDopeSheetEditorKnobRowBackgroundColor(double *r,
                                                   double *g,
                                                   double *b,
                                                   double *a) const
{
    *r = _dopeSheetEditorKnobSectionBackgroundColor->getValue(0);
    *g = _dopeSheetEditorKnobSectionBackgroundColor->getValue(1);
    *b = _dopeSheetEditorKnobSectionBackgroundColor->getValue(2);
    *a = _dopeSheetEditorKnobSectionBackgroundColor->getValue(3);
}

void
Settings::getDopeSheetEditorScaleColor(double *r,
                                       double *g,
                                       double *b) const
{
    *r = _dopeSheetEditorScaleColor->getValue(0);
    *g = _dopeSheetEditorScaleColor->getValue(1);
    *b = _dopeSheetEditorScaleColor->getValue(2);
}

void
Settings::getDopeSheetEditorGridColor(double *r,
                                      double *g,
                                      double *b) const
{
    *r = _dopeSheetEditorGridColor->getValue(0);
    *g = _dopeSheetEditorGridColor->getValue(1);
    *b = _dopeSheetEditorGridColor->getValue(2);
}

void
Settings::getSEKeywordColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _keywordColor->getValue(0);
    *g = _keywordColor->getValue(1);
    *b = _keywordColor->getValue(2);
}

void
Settings::getSEOperatorColor(double* r,
                             double* g,
                             double* b) const
{
    *r = _operatorColor->getValue(0);
    *g = _operatorColor->getValue(1);
    *b = _operatorColor->getValue(2);
}

void
Settings::getSEBraceColor(double* r,
                          double* g,
                          double* b) const
{
    *r = _braceColor->getValue(0);
    *g = _braceColor->getValue(1);
    *b = _braceColor->getValue(2);
}

void
Settings::getSEDefClassColor(double* r,
                             double* g,
                             double* b) const
{
    *r = _defClassColor->getValue(0);
    *g = _defClassColor->getValue(1);
    *b = _defClassColor->getValue(2);
}

void
Settings::getSEStringsColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _stringsColor->getValue(0);
    *g = _stringsColor->getValue(1);
    *b = _stringsColor->getValue(2);
}

void
Settings::getSECommentsColor(double* r,
                             double* g,
                             double* b) const
{
    *r = _commentsColor->getValue(0);
    *g = _commentsColor->getValue(1);
    *b = _commentsColor->getValue(2);
}

void
Settings::getSESelfColor(double* r,
                         double* g,
                         double* b) const
{
    *r = _selfColor->getValue(0);
    *g = _selfColor->getValue(1);
    *b = _selfColor->getValue(2);
}

void
Settings::getSENumbersColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _numbersColor->getValue(0);
    *g = _numbersColor->getValue(1);
    *b = _numbersColor->getValue(2);
}

void
Settings::getSECurLineColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _curLineColor->getValue(0);
    *g = _curLineColor->getValue(1);
    *b = _curLineColor->getValue(2);
}

void
Settings::getSliderColor(double* r,
                            double* g,
                            double* b) const
{
    *r = _sliderColor->getValue(0);
    *g = _sliderColor->getValue(1);
    *b = _sliderColor->getValue(2);
}

int
Settings::getSEFontSize() const
{
    return _scriptEditorFontSize->getValue();
}

std::string
Settings::getSEFontFamily() const
{
    return _scriptEditorFontChoice->getActiveEntry().id;
}

void
Settings::getPluginIconFrameColor(int *r,
                                  int *g,
                                  int *b) const
{
    *r = 50;
    *g = 50;
    *b = 50;
}

int
Settings::getDopeSheetEditorNodeSeparationWith() const
{
    return 4;
}

bool
Settings::isCopyInputImageForPluginRenderEnabled() const
{
    return _pluginUseImageCopyForSource->getValue();
}

void
Settings::setOnProjectCreatedCB(const std::string& func)
{
    _onProjectCreated->setValue(func);
}

void
Settings::setOnProjectLoadedCB(const std::string& func)
{
    _defaultOnProjectLoaded->setValue(func);
}

std::string
Settings::getUserStyleSheetFilePath() const
{
    return _qssFile->getValue();
}

void
Settings::setRenderQueuingEnabled(bool enabled)
{
    _queueRenders->setValue(enabled);
    saveSetting( _queueRenders.get() );
}

bool
Settings::isRenderQueuingEnabled() const
{
    return _queueRenders->getValue();
}

bool
Settings::isFileDialogEnabledForNewWriters() const
{
    return _filedialogForWriters->getValue();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Settings.cpp"
