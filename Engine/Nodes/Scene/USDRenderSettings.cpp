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

#include "USDRenderSettings.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <vector>

#include <QMetaObject>

#include <pxr/imaging/hd/tokens.h>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

USDRenderSettings::USDRenderSettings(NodePtr node)
    : NativeEffectBase(node)
    , _cameraMenuRefreshPending(false)
{
    _cameraMenuRefresh.setRerun([this]() { return refreshCameraMenu(); });
}

USDRenderSettings::~USDRenderSettings()
{
}

void
USDRenderSettings::quitBackgroundWork(bool blocking)
{
    _cameraMenuRefresh.quit(blocking);
}

const NodeSpec*
USDRenderSettings::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDRenderSettings::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, kUSDRenderSettingsDefaultPrimPath, tr("The path of the RenderSettings prim the node authors."));

    KnobChoicePtr camera = createKnob<KnobChoice>(tr("Camera"));
    camera->setName(kUSDRenderSettingsParamCamera);
    camera->setHintToolTip(tr("The camera to render through, one of the input scene's cameras, authored as the prim's "
                              "camera relationship. Until you choose one, the menu picks the scene's first camera, and "
                              "picks the new first camera when the scene loses the one it picked. A camera you chose "
                              "stays chosen when the scene no longer has it, and a USDRender using the prim reports "
                              "an error naming it. With no camera chosen, a USDRender using the prim fails, its error "
                              "saying the prim names no camera to render through, until one is chosen. Reset to its "
                              "default, the menu picks again."));
    camera->setAnimationEnabled(false);
    // Choosing the camera already showing renders again, as an explicit pick.
    camera->setNotifiesOnReselect(true);
    page->addKnob(camera);
    _camera = camera;

    KnobBoolPtr cameraAutoPicked = createKnob<KnobBool>(tr("Camera Auto Picked"));
    cameraAutoPicked->setName(kUSDRenderSettingsParamCameraAutoPicked);
    cameraAutoPicked->setHintToolTip(tr("Whether the Camera menu picked the camera itself, so that it follows the scene's "
                                        "first camera, rather than you choosing it."));
    cameraAutoPicked->setDefaultValue(true);
    cameraAutoPicked->setAnimationEnabled(false);
    cameraAutoPicked->setEvaluateOnChange(false);
    cameraAutoPicked->setHashExempt(true);
    cameraAutoPicked->setSecret(true);
    page->addKnob(cameraAutoPicked);
    _cameraAutoPicked = cameraAutoPicked;

    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;

    KnobChoicePtr conformPolicy = createKnob<KnobChoice>(tr("Conform Policy"));
    conformPolicy->setName(kUSDRenderSettingsParamConformPolicy);
    conformPolicy->setHintToolTip(tr("How the camera's aperture is conformed to the format when their aspect ratios "
                                     "differ (aspectRatioConformPolicy)."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(PXR_NS::UsdRenderTokens->expandAperture.GetString(), tr("Expand Aperture").toStdString(),
                                       tr("The aperture grows in one direction to take the format's shape: everything the camera "
                                          "saw stays in view.")
                                           .toStdString()));
        options.push_back(ChoiceOption(PXR_NS::UsdRenderTokens->cropAperture.GetString(), tr("Crop Aperture").toStdString(),
                                       tr("The aperture shrinks in one direction to take the format's shape: what does not fit is "
                                          "cropped.")
                                           .toStdString()));
        options.push_back(ChoiceOption(PXR_NS::UsdRenderTokens->adjustApertureWidth.GetString(), tr("Adjust Aperture Width").toStdString(),
                                       tr("The aperture's height is kept and its width set to the format's shape.").toStdString()));
        options.push_back(ChoiceOption(PXR_NS::UsdRenderTokens->adjustApertureHeight.GetString(), tr("Adjust Aperture Height").toStdString(),
                                       tr("The aperture's width is kept and its height set to the format's shape.").toStdString()));
        options.push_back(ChoiceOption(PXR_NS::UsdRenderTokens->adjustPixelAspectRatio.GetString(), tr("Adjust Pixel Aspect Ratio").toStdString(),
                                       tr("The aperture is kept and the pixel aspect ratio changed so that it fills the "
                                          "resolution.")
                                           .toStdString()));
        conformPolicy->populateChoices(options);
    }
    conformPolicy->setDefaultValue(0);
    conformPolicy->setAnimationEnabled(false);
    page->addKnob(conformPolicy);
    _conformPolicy = conformPolicy;

    KnobDoublePtr dataWindow = createKnob<KnobDouble>(tr("Data Window"), 4);
    dataWindow->setName(kUSDRenderSettingsParamDataWindow);
    dataWindow->setHintToolTip(tr("The part of the image to render, as xmin, ymin, xmax and ymax in normalized device "
                                  "coordinates of the format: (0, 0) is its bottom left corner and (1, 1) its top right "
                                  "(dataWindowNDC). Values outside 0 to 1 render overscan."));
    dataWindow->setDefaultValue(0., 0);
    dataWindow->setDefaultValue(0., 1);
    dataWindow->setDefaultValue(1., 2);
    dataWindow->setDefaultValue(1., 3);
    dataWindow->setDisplayMinimum(0.);
    dataWindow->setDisplayMaximum(1.);
    dataWindow->setAnimationEnabled(false);
    page->addKnob(dataWindow);
    _dataWindow = dataWindow;

    KnobBoolPtr disableMotionBlur = createKnob<KnobBool>(tr("Disable Motion Blur"));
    disableMotionBlur->setName(kUSDRenderSettingsParamDisableMotionBlur);
    disableMotionBlur->setHintToolTip(tr("Renders without motion blur, as if every shutter were instantaneous "
                                         "(disableMotionBlur). The render camera's shutter is also closed at the frame, "
                                         "shutter:open and shutter:close both 0, which every renderer follows."));
    disableMotionBlur->setDefaultValue(false);
    disableMotionBlur->setAnimationEnabled(false);
    page->addKnob(disableMotionBlur);
    _disableMotionBlur = disableMotionBlur;

    KnobBoolPtr overrideShutter = createKnob<KnobBool>(tr("Override Shutter"));
    overrideShutter->setName(kUSDRenderSettingsParamOverrideShutter);
    overrideShutter->setHintToolTip(tr("Replaces the render camera's shutter with Shutter Open and Shutter Close, for every "
                                       "renderer. With Make Active on, the render camera is the Camera knob's, and with none nothing is "
                                       "overridden, since a USDRender then fails on the prim's missing camera. With Make Active off, it is a "
                                       "camera you chose in the Camera knob, else the camera of the settings prim the input scene makes "
                                       "active, else the input scene's first camera, which is what a USDRender renders through (a render "
                                       "product's own camera is not followed). A camera node after this one has the last word."));
    overrideShutter->setDefaultValue(false);
    overrideShutter->setAnimationEnabled(false);
    page->addKnob(overrideShutter);
    _overrideShutter = overrideShutter;

    KnobDoublePtr shutterOpen = createKnob<KnobDouble>(tr("Shutter Open"));
    shutterOpen->setName(kUSDRenderSettingsParamShutterOpen);
    shutterOpen->setHintToolTip(tr("When the render camera's shutter opens, in frames relative to the frame rendered, "
                                   "authored as its shutter:open."));
    shutterOpen->setDefaultValue(-0.25);
    shutterOpen->setAnimationEnabled(false);
    page->addKnob(shutterOpen);
    _shutterOpen = shutterOpen;

    KnobDoublePtr shutterClose = createKnob<KnobDouble>(tr("Shutter Close"));
    shutterClose->setName(kUSDRenderSettingsParamShutterClose);
    shutterClose->setHintToolTip(tr("When the render camera's shutter closes, in frames relative to the frame rendered, "
                                    "authored as its shutter:close. Not after Shutter Open, the camera renders without "
                                    "motion blur."));
    shutterClose->setDefaultValue(0.25);
    shutterClose->setAnimationEnabled(false);
    shutterOpen->setDisplayMinimum(-1.);
    shutterOpen->setDisplayMaximum(1.);
    shutterClose->setDisplayMinimum(-1.);
    shutterClose->setDisplayMaximum(1.);
    page->addKnob(shutterClose);
    _shutterClose = shutterClose;

    KnobBoolPtr disableDepthOfField = createKnob<KnobBool>(tr("Disable Depth Of Field"));
    disableDepthOfField->setName(kUSDRenderSettingsParamDisableDepthOfField);
    disableDepthOfField->setHintToolTip(tr("Renders every camera as a pinhole, everything in focus "
                                           "(disableDepthOfField)."));
    disableDepthOfField->setDefaultValue(false);
    disableDepthOfField->setAnimationEnabled(false);
    page->addKnob(disableDepthOfField);
    _disableDepthOfField = disableDepthOfField;

    KnobBoolPtr transparentBackground = createKnob<KnobBool>(tr("Transparent Background"));
    transparentBackground->setName(kUSDRenderSettingsParamTransparentBackground);
    transparentBackground->setHintToolTip(tr("Hides the dome light and the world background from the camera, so the "
                                             "background renders with zero alpha; the dome still lights the scene. "
                                             "Authored as cycles:background:transparent for Cycles and "
                                             "storm:domeLightCameraVisibility for Storm and "
                                             "natronUtility:domeLightCameraVisibility for Natron Utility. Off authors none "
                                             "of them, and each renderer keeps its own default."));
    transparentBackground->setDefaultValue(false);
    transparentBackground->setAnimationEnabled(false);
    page->addKnob(transparentBackground);
    _transparentBackground = transparentBackground;

    KnobChoicePtr defaultRenderer = createKnob<KnobChoice>(tr("Default Renderer"));
    defaultRenderer->setName(kUSDRenderSettingsParamDefaultRenderer);
    defaultRenderer->setHintToolTip(tr("The Hydra render delegate that renders the prim unless a USDRender or the viewer "
                                       "chooses another, authored as " kRenderSettingsPrimRendererAttribute ". A renderer "
                                       "that is not installed or cannot run here stays chosen."));
    {
        std::vector<ChoiceOption> options;
        int stormIndex = 0;
        for (const RenderDelegates::Delegate& delegate : RenderDelegates::list()) {
            if (RenderDelegates::isStorm(delegate.id)) {
                stormIndex = (int)options.size();
            }
            if (delegate.available) {
                options.push_back(ChoiceOption(delegate.id, delegate.displayName, ""));
            } else {
                options.push_back(ChoiceOption(delegate.id,
                                               tr("%1 (unavailable)").arg(QString::fromStdString(delegate.displayName)).toStdString(),
                                               delegate.error));
            }
        }
        defaultRenderer->populateChoices(options);
        defaultRenderer->setDefaultValue(stormIndex);
    }
    defaultRenderer->setAnimationEnabled(false);
    page->addKnob(defaultRenderer);
    _defaultRenderer = defaultRenderer;

    KnobBoolPtr makeActive = createKnob<KnobBool>(tr("Make Active"));
    makeActive->setName(kUSDRenderSettingsParamMakeActive);
    makeActive->setHintToolTip(tr("Makes the prim the scene's render settings (the stage's renderSettingsPrimPath), "
                                  "which USDRender renders with unless it is told otherwise. Off, the input scene's "
                                  "render settings stay active."));
    makeActive->setDefaultValue(true);
    makeActive->setAnimationEnabled(false);
    page->addKnob(makeActive);
    _makeActive = makeActive;

    KnobPagePtr aovPage = createKnob<KnobPage>(tr("AOVs"));
    bool firstGroup = true;
    for (const std::string& id : RenderSettingsKnobs::rendererIds()) {
        const std::vector<std::string> aovs = DelegateSupport::availableAovs(id);
        if (aovs.empty()) {
            continue;
        }
        RenderDelegates::Delegate delegate;
        const QString displayName = QString::fromStdString(RenderDelegates::find(id, &delegate) ? delegate.displayName : id);
        const std::string prefix = RenderSettingsKnobs::scriptPrefix(id);
        const std::string ns = RenderSettingsPrim::namespaces(id).front();
        KnobGroupPtr group = createKnob<KnobGroup>(tr("%1 AOVs").arg(displayName));
        group->setName(prefix + "AOVs");
        group->setHintToolTip(tr("The AOVs %1 renders. Each one ticked is a RenderVar of the prim's product, named in the %2 "
                                 "namespace so that other renderers leave it out.")
                                  .arg(displayName)
                                  .arg(QString::fromStdString(ns))
                                  .toStdString());
        group->setDefaultValue(firstGroup);
        aovPage->addKnob(group);
        firstGroup = false;
        for (const std::string& aov : aovs) {
            const std::string sourceName = (aov.find(':') == std::string::npos) ? ns + ":" + aov : aov;
            const std::string camel = RenderSettingsKnobs::scriptWord(RenderSettingsKnobs::camelCaseFromKey(RenderSettingsPrim::withoutOwnNamespace(aov, id), true));
            const std::string base = prefix + "AOVs" + camel;
            std::string scriptName = base;
            for (int n = 2; getKnobByName(scriptName); ++n) {
                scriptName = base + std::to_string(n);
            }
            KnobBoolPtr tick = createKnob<KnobBool>(RenderSettingsKnobs::labelFromScriptName(scriptName, prefix + "AOVs"));
            tick->setName(scriptName);
            tick->setHintToolTip(tr("Renders %1's %2 AOV to a layer of its own, authored as a RenderVar of sourceName %3.")
                                     .arg(displayName)
                                     .arg(QString::fromStdString(aov))
                                     .arg(QString::fromStdString(sourceName))
                                     .toStdString());
            tick->setDefaultValue(false);
            tick->setAnimationEnabled(false);
            tick->setHashNamespace(ns);
            // A tick changes the layers downstream renders produce, and the viewer menus listing them.
            tick->setIsMetadataSlave(true);
            group->addKnob(tick);
            _aovTicks.push_back({ tick, sourceName });
        }
    }

    KnobRenderVarsPtr customAovs = createKnob<KnobRenderVars>(tr("Custom AOVs"));
    customAovs->setName(kUSDRenderSettingsParamCustomAovs);
    customAovs->setHintToolTip(tr("AOVs the lists above do not name, each authored as a RenderVar. Name is its sourceName: a "
                                  "primvar's name, a light path expression, or an AOV in a renderer's namespace (moonray:albedo), "
                                  "which only that renderer renders. Source Type is raw, primvar or lpe; empty is raw. Data Type, "
                                  "such as color3f or float, sets the layer's channels until the renderer gives its own format; "
                                  "empty leaves it to the renderer. Layer names the layer, which is otherwise the name without "
                                  "its namespace."));
    customAovs->setHashNamespace("natron");
    customAovs->setIsMetadataSlave(true);
    aovPage->addKnob(customAovs);
    _customAovs = customAovs;

    _settings.reset(new RenderSettingsKnobs(this));
    for (const std::string& id : RenderSettingsKnobs::rendererIds()) {
        _settings->addRenderer(id, RenderSettingsKnobs::descriptors(id), RenderSettingsKnobs::curatedFor(id));
    }
    refreshShutterKnobs();
} // USDRenderSettings::initializeKnobs

void
USDRenderSettings::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    const NodePtr node = getNode();

    _unmatchedKnobs.clear();
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (!node->getKnobByName(NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(saved.name))) {
            _unmatchedKnobs.push_back(saved);
        }
    }
}

void
USDRenderSettings::appendUnmatchedKnobs(Serialization::NodeSerialization* serialization) const
{
    serialization->knobs.insert(serialization->knobs.end(), _unmatchedKnobs.begin(), _unmatchedKnobs.end());
}

void
USDRenderSettings::appendChosenCamera(Serialization::NodeSerialization* serialization) const
{
    KnobChoicePtr camera = _camera.lock();
    KnobBoolPtr autoPicked = _cameraAutoPicked.lock();
    if (!camera || !autoPicked || autoPicked->getValue()) {
        return;
    }
    const std::string path = camera->getActiveEntry().id;
    if (path.empty() || isSceneUnsearchedOption(path)) {
        return;
    }
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name == camera->getName()) {
            return;
        }
    }
    // A camera chosen at the default index is not saved, which would reload it as whichever camera
    // the scene lists first once the menu fills, and only once that asynchronous refresh lands.
    Serialization::KnobSerialization saved;
    (void)camera->toSerialization(&saved);
    saved.choiceOptionID = path;
    serialization->knobs.push_back(saved);
}

void
USDRenderSettings::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    if (_settings) {
        _settings->refreshEnabled();
    }
    refreshShutterKnobs();
    keepLoadedRenderer();
    scheduleCameraMenuRefresh();
}

bool
USDRenderSettings::knobChanged(KnobI* k,
                               ValueChangedReasonEnum reason,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    KnobChoicePtr camera = _camera.lock();
    if (camera && (k == camera.get())) {
        // applyCameraMenu() blocks the knob's value changes while it picks, so any change reaching
        // here other than a restore or a link refresh is somebody's choice.
        KnobBoolPtr autoPicked = _cameraAutoPicked.lock();
        const NodePtr node = getNode();
        if (autoPicked && !(node && node->isRestoringKnobs()) && (reason != eValueChangedReasonTimeChanged) && (reason != eValueChangedReasonSlaveRefresh)) {
            const bool restored = (reason == eValueChangedReasonRestoreDefault);
            autoPicked->setValue(restored);
            if (restored) {
                scheduleCameraMenuRefresh();
            }
        }

        return true;
    }
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    if (overrideShutter && (k == overrideShutter.get())) {
        refreshShutterKnobs();

        return true;
    }

    return _settings && _settings->knobChanged(k);
}

void
USDRenderSettings::refreshShutterKnobs()
{
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();

    if (!overrideShutter || !shutterOpen || !shutterClose) {
        return;
    }
    const bool on = overrideShutter->getValue();
    shutterOpen->setAllDimensionsEnabled(on);
    shutterClose->setAllDimensionsEnabled(on);
}

std::string
USDRenderSettings::getChosenCameraPath() const
{
    KnobChoicePtr camera = _camera.lock();

    if (!camera) {
        return std::string();
    }
    const std::string path = camera->getActiveEntry().id;

    return isSceneUnsearchedOption(path) ? std::string() : path;
}

bool
USDRenderSettings::authorsShutter() const
{
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    KnobBoolPtr disableMotionBlur = _disableMotionBlur.lock();

    return (overrideShutter && overrideShutter->getValue()) || (disableMotionBlur && disableMotionBlur->getValue());
}

void
USDRenderSettings::keepLoadedRenderer()
{
    KnobChoicePtr renderer = _defaultRenderer.lock();

    if (!renderer) {
        return;
    }
    // Loading an id the menu lacks leaves the index on the default; the menu gains the id so that
    // the knob, its hash and the next save all name it.
    const ChoiceOption active = renderer->getActiveEntry();
    if (active.id.empty() || renderer->isActiveEntryPresentInEntries()) {
        return;
    }
    renderer->appendChoice(ChoiceOption(active.id,
                                        tr("%1 (not installed)").arg(QString::fromStdString(active.id)).toStdString(),
                                        RenderDelegates::unavailableMessage(active.id)));
    renderer->setValue(renderer->getNumEntries() - 1);
}

void
USDRenderSettings::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleCameraMenuRefresh();
}

void
USDRenderSettings::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleCameraMenuRefresh();
}

void
USDRenderSettings::scheduleCameraMenuRefresh()
{
    if (_cameraMenuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _cameraMenuRefreshPending = false;
        refreshCameraMenu(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDRenderSettings::refreshCameraMenu()
{
    bool noViewer = false;
    const SceneEvaluationContext context = _cameraMenuRefresh.getContext(this, &noViewer);
    const EffectInstancePtr input = getInput(0);
    const double time = getCurrentTime();
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context](const SceneMenuJob& job,
                                                                                             SceneMenuJob::Result* result) {
        result->lists.resize(1);
        // The menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
            return;
        }
        for (const PXR_NS::UsdPrim& prim : lease.getStage()->Traverse()) {
            if (job.isCancelled()) {
                return;
            }
            if (prim.IsA<PXR_NS::UsdGeomCamera>()) {
                result->lists[0].push_back(prim.GetPath().GetString());
            }
        }
        result->unsearched = SceneNodeAuthoring::countMenuUnsearched(lease.getStage(), context);
    };

    return _cameraMenuRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyCameraMenu(job); });
}

bool
USDRenderSettings::applyCameraMenu(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_cameraMenuRefresh.take(job)) {
        return false;
    }
    KnobChoicePtr camera = _camera.lock();
    if (!camera) {
        return false;
    }

    KnobBoolPtr autoPicked = _cameraAutoPicked.lock();

    return SceneNodeAuthoring::applyMenuChoices(this, std::vector<KnobChoicePtr>(1, camera), [&job, &camera, &autoPicked]() {
        const SceneMenuJob::Result result = job->getResult();
        std::vector<ChoiceOption> options;
        if (!result.lists.empty()) {
            for (const std::string& path : result.lists[0]) {
                options.push_back(ChoiceOption(path, path, ""));
            }
        }
        if (result.unsearched > 0) {
            options.push_back(makeSceneUnsearchedOption(result.unsearched, job->hasNoViewer()));
        }
        // Repopulating an unchanged menu would move the hash and come back here.
        const std::vector<ChoiceOption> current = camera->getEntries_mt_safe();
        bool same = current.size() == options.size();
        for (std::size_t i = 0; same && (i < options.size()); ++i) {
            same = (current[i].id == options[i].id) && (current[i].label == options[i].label);
        }
        if (!same) {
            camera->populateChoices(options);
        }
        // A menu holding only the note lands on it; once cameras are listed the first is chosen, as
        // it is when nothing was chosen, and when the camera the menu picked itself is gone.
        const bool autoPick = !autoPicked || autoPicked->getValue();
        if (!options.empty() && !isSceneUnsearchedOption(options[0].id) && (isSceneUnsearchedOption(camera->getActiveEntry().id) || (autoPick && camera->isActiveEntryUnmatchedByEntries()))) {
            camera->blockValueChanges();
            (void)camera->setValueFromID(options[0].id, 0);
            camera->unblockValueChanges();
            if (autoPicked) {
                autoPicked->setValue(true);
            }
        }

        return true;
    });
}

namespace {
struct RenderVarPick {
    std::string sourceName;
    PXR_NS::TfToken sourceType;
    PXR_NS::TfToken dataType;
    std::string layer;
};

// One RenderVar per pick, ordered by a product the settings prim lists after any products it
// already has, which a render unions with them.
bool
authorRenderVars(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::UsdRenderSettings& settings,
                 const std::vector<RenderVarPick>& picks,
                 std::string* errorMessage)
{
    if (picks.empty()) {
        return true;
    }
    const PXR_NS::SdfPath productsPath(kUSDRenderSettingsProductsPath);
    const PXR_NS::SdfPath allVarsPath(kUSDRenderSettingsVarsPath);
    // Named after the settings prim so that two settings prims in one scene keep their own products.
    std::string productName = settings.GetPath().GetName();
    if (productName == allVarsPath.GetName()) {
        productName += "_product";
    }
    // Vars of their own too: a var another node authors for another prim would change this prim's
    // render without changing the hash of the renders of it, which folds this node's knobs only.
    const PXR_NS::SdfPath varsPath = allVarsPath.AppendChild(PXR_NS::TfToken(productName));
    if (!PXR_NS::UsdGeomScope::Define(stage, productsPath) || !PXR_NS::UsdGeomScope::Define(stage, allVarsPath) || !PXR_NS::UsdGeomScope::Define(stage, varsPath)) {
        *errorMessage = "USD could not define the scopes " + productsPath.GetString() + " and " + varsPath.GetString() + ".";

        return false;
    }
    const PXR_NS::SdfPath productPath = productsPath.AppendChild(PXR_NS::TfToken(productName));
    const PXR_NS::UsdRenderProduct product = PXR_NS::UsdRenderProduct::Define(stage, productPath);
    if (!product) {
        *errorMessage = "USD could not define a RenderProduct at " + productPath.GetString() + ".";

        return false;
    }
    PXR_NS::SdfPathVector vars;
    std::set<std::string> names;
    for (const RenderVarPick& pick : picks) {
        const std::string base = PXR_NS::TfMakeValidIdentifier(pick.sourceName);
        std::string name = base;
        for (int n = 2; !names.insert(name).second; ++n) {
            name = base + "_" + std::to_string(n);
        }
        const PXR_NS::SdfPath varPath = varsPath.AppendChild(PXR_NS::TfToken(name));
        const PXR_NS::UsdRenderVar var = PXR_NS::UsdRenderVar::Define(stage, varPath);
        bool ok = var && var.CreateSourceNameAttr().Set(pick.sourceName) && var.CreateSourceTypeAttr().Set(pick.sourceType);
        // A var at this path upstream must not lend this one a data type or layer the pick leaves unset.
        if (ok) {
            const PXR_NS::UsdAttribute dataType = var.CreateDataTypeAttr();
            ok = dataType && (pick.dataType.IsEmpty() ? dataType.Set(PXR_NS::SdfValueBlock()) : dataType.Set(pick.dataType));
        }
        if (ok) {
            const PXR_NS::UsdAttribute layer = var.GetPrim().CreateAttribute(PXR_NS::TfToken(kRenderVarLayerAttribute), PXR_NS::SdfValueTypeNames->String, true);
            ok = layer && (pick.layer.empty() ? layer.Set(PXR_NS::SdfValueBlock()) : layer.Set(pick.layer));
        }
        if (!ok) {
            *errorMessage = "USD could not author the RenderVar " + varPath.GetString() + ".";

            return false;
        }
        vars.push_back(varPath);
    }
    if (!product.CreateOrderedVarsRel().SetTargets(vars) || !settings.CreateProductsRel().AddTarget(productPath)) {
        *errorMessage = "USD could not list the RenderVars of " + productPath.GetString() + ".";

        return false;
    }

    return true;
}

std::string
trimmed(const std::string& text)
{
    return QString::fromStdString(text).trimmed().toStdString();
}
} // anon namespace

bool
USDRenderSettings::authorLayer(const SceneLayerEdit& edit,
                               const std::string& primPath,
                               const std::string& inputCamera,
                               std::string* errorMessage) const
{
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);

    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not open the node's layer.").toStdString();
        }

        return false;
    }
    const PXR_NS::SdfPath path(primPath);
    PXR_NS::UsdRenderSettings settings = PXR_NS::UsdRenderSettings::Define(stage, path);
    if (!settings) {
        *errorMessage = tr("USD could not define a RenderSettings prim at %1.").arg(QString::fromStdString(primPath)).toStdString();

        return false;
    }
    KnobChoicePtr camera = _camera.lock();
    KnobIntPtr size = _formatSize.lock();
    KnobDoublePtr par = _formatPar.lock();
    KnobChoicePtr conformPolicy = _conformPolicy.lock();
    KnobDoublePtr dataWindow = _dataWindow.lock();
    KnobBoolPtr disableMotionBlur = _disableMotionBlur.lock();
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();
    KnobBoolPtr disableDepthOfField = _disableDepthOfField.lock();
    KnobBoolPtr transparentBackground = _transparentBackground.lock();
    KnobChoicePtr renderer = _defaultRenderer.lock();
    KnobBoolPtr makeActive = _makeActive.lock();
    if (!camera || !size || !par || !conformPolicy || !dataWindow || !disableMotionBlur || !overrideShutter || !shutterOpen || !shutterClose || !disableDepthOfField || !transparentBackground || !renderer || !makeActive) {
        *errorMessage = tr("The node's knobs are gone.").toStdString();

        return false;
    }

    // Every UsdRenderSettingsBase attribute is uniform: a default value, never time samples.
    bool ok = true;
    const std::string cameraPath = getChosenCameraPath();
    if (!cameraPath.empty()) {
        if (!PXR_NS::SdfPath::IsValidPathString(cameraPath) || !PXR_NS::SdfPath(cameraPath).IsAbsolutePath()) {
            *errorMessage = tr("The camera %1 is not an absolute prim path.").arg(QString::fromStdString(cameraPath)).toStdString();

            return false;
        }
        ok = settings.CreateCameraRel().SetTargets(PXR_NS::SdfPathVector { PXR_NS::SdfPath(cameraPath) });
    }
    ok = ok && settings.CreateResolutionAttr().Set(PXR_NS::GfVec2i(size->getValue(0), size->getValue(1)));
    ok = ok && settings.CreatePixelAspectRatioAttr().Set((float)par->getValue());
    const std::string policy = conformPolicy->getActiveEntry().id;
    ok = ok && settings.CreateAspectRatioConformPolicyAttr().Set(policy.empty() ? PXR_NS::UsdRenderTokens->expandAperture : PXR_NS::TfToken(policy));
    ok = ok && settings.CreateDataWindowNDCAttr().Set(PXR_NS::GfVec4f((float)dataWindow->getValue(0), (float)dataWindow->getValue(1), (float)dataWindow->getValue(2), (float)dataWindow->getValue(3)));
    ok = ok && settings.CreateDisableMotionBlurAttr().Set(disableMotionBlur->getValue());
    ok = ok && settings.CreateDisableDepthOfFieldAttr().Set(disableDepthOfField->getValue());
    const std::string rendererId = renderer->getActiveEntry().id;
    if (ok && !rendererId.empty()) {
        const PXR_NS::UsdAttribute attribute = settings.GetPrim().CreateAttribute(PXR_NS::TfToken(kRenderSettingsPrimRendererAttribute),
                                                                                  PXR_NS::SdfValueTypeNames->Token, true,
                                                                                  PXR_NS::SdfVariabilityUniform);
        ok = attribute && attribute.Set(PXR_NS::TfToken(rendererId));
    }
    if (!ok) {
        *errorMessage = tr("USD could not author the RenderSettings prim at %1.").arg(QString::fromStdString(primPath)).toStdString();

        return false;
    }
    const std::string shutterCamera = inputCamera.empty() ? cameraPath : inputCamera;
    if (!shutterCamera.empty() && (overrideShutter->getValue() || disableMotionBlur->getValue())) {
        // Renderers read the camera's shutter, not the settings prim's switch, so the camera
        // carries it; an over leaves the rest of the camera to the input.
        double open = overrideShutter->getValue() ? shutterOpen->getValue() : 0.;
        double close = overrideShutter->getValue() ? shutterClose->getValue() : 0.;
        if (disableMotionBlur->getValue()) {
            open = 0.;
            close = 0.;
        }
        const PXR_NS::UsdPrim over = stage->OverridePrim(PXR_NS::SdfPath(shutterCamera));
        bool authored = bool(over);
        for (const std::pair<const char*, double>& shutter : { std::make_pair("shutter:open", open), std::make_pair("shutter:close", close) }) {
            const PXR_NS::UsdAttribute attribute = authored ? over.CreateAttribute(PXR_NS::TfToken(shutter.first), PXR_NS::SdfValueTypeNames->Double, false) : PXR_NS::UsdAttribute();
            authored = attribute && attribute.Set(shutter.second);
        }
        if (!authored) {
            *errorMessage = tr("USD could not author the shutter of the camera %1.").arg(QString::fromStdString(shutterCamera)).toStdString();

            return false;
        }
    }
    if (_settings && !_settings->author(settings.GetPrim(), errorMessage)) {
        return false;
    }
    std::vector<RenderVarPick> picks;
    for (const AovTick& tick : _aovTicks) {
        KnobBoolPtr knob = tick.knob.lock();
        if (knob && knob->getValue()) {
            picks.push_back({ tick.sourceName, PXR_NS::UsdRenderTokens->raw, PXR_NS::TfToken(), std::string() });
        }
    }
    if (KnobRenderVarsPtr customAovs = _customAovs.lock()) {
        std::list<std::vector<std::string>> rows;
        customAovs->getTable(&rows);
        int rowNumber = 0;
        for (const std::vector<std::string>& row : rows) {
            ++rowNumber;
            if (row.size() < (std::size_t)KnobRenderVars::eColumnCount) {
                continue;
            }
            RenderVarPick pick;
            pick.sourceName = trimmed(row[KnobRenderVars::eColumnName]);
            if (pick.sourceName.empty()) {
                continue;
            }
            const std::string sourceType = trimmed(row[KnobRenderVars::eColumnSourceType]);
            pick.sourceType = sourceType.empty() ? PXR_NS::UsdRenderTokens->raw : PXR_NS::TfToken(sourceType);
            if ((pick.sourceType != PXR_NS::UsdRenderTokens->raw) && (pick.sourceType != PXR_NS::UsdRenderTokens->primvar) && (pick.sourceType != PXR_NS::UsdRenderTokens->lpe)) {
                *errorMessage = tr("Row %1 of Custom AOVs has the source type %2, which is not raw, primvar or lpe.")
                                    .arg(rowNumber)
                                    .arg(QString::fromStdString(sourceType))
                                    .toStdString();

                return false;
            }
            pick.dataType = PXR_NS::TfToken(trimmed(row[KnobRenderVars::eColumnDataType]));
            pick.layer = trimmed(row[KnobRenderVars::eColumnLayer]);
            picks.push_back(pick);
        }
    }
    if (!authorRenderVars(stage, settings, picks, errorMessage)) {
        return false;
    }
    // After the renderer pages, so that the switch wins over a Cycles page that authors the same attribute.
    if (transparentBackground->getValue()) {
        for (const char* rendererId : { kRenderDelegateCyclesId, kRenderDelegateStormId, kRenderDelegateUtilityId }) {
            for (const auto& hidden : RenderSettingsPrim::transparentBackground(rendererId)) {
                const std::string name = RenderSettingsPrim::attributeName(rendererId, hidden.first);
                const PXR_NS::UsdAttribute attribute = settings.GetPrim().CreateAttribute(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Bool, true);
                if (!attribute || !attribute.Set(hidden.second)) {
                    *errorMessage = tr("USD could not author %1 on %2.").arg(QString::fromStdString(name), QString::fromStdString(primPath)).toStdString();

                    return false;
                }
            }
        }
    }
    if (makeActive->getValue()) {
        stage->GetRootLayer()->SetField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdRenderTokens->renderSettingsPrimPath, primPath);
    }

    return true;
} // USDRenderSettings::authorLayer

bool
USDRenderSettings::getHashNamespaceScope(std::string* path,
                                         std::string* defaultRenderer,
                                         bool* active) const
{
    KnobStringPtr primPath = _primPath.lock();
    KnobChoicePtr renderer = _defaultRenderer.lock();
    KnobBoolPtr makeActive = _makeActive.lock();
    NodePtr node = getNode();

    // A disabled node authors nothing: its scope would hide what upstream makes active.
    if (!primPath || !renderer || !makeActive || !node || node->isNodeDisabled()) {
        return false;
    }
    *path = primPath->getValue();
    if (!PXR_NS::SdfPath::IsValidPathString(*path)) {
        return false;
    }
    *path = PXR_NS::SdfPath(*path).GetString();
    *defaultRenderer = renderer->getActiveEntry().id;
    *active = makeActive->getValue();

    return true;
}

StatusEnum
USDRenderSettings::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const std::string primPath = path.GetString();
    // With Make Active off, USDRender renders through the active settings prim's camera, else the
    // input's first camera, so the shutter goes there unless the user chose a camera; the menu's
    // own pick is only the first camera, which need not be the one rendered. With Make Active on
    // and no camera, USDRender fails on the prim instead.
    std::string inputCamera;
    KnobBoolPtr makeActive = _makeActive.lock();
    KnobBoolPtr autoPicked = _cameraAutoPicked.lock();
    const bool cameraChosenByUser = !getChosenCameraPath().empty() && !(autoPicked && autoPicked->getValue());
    const bool readsInputCamera = authorsShutter() && !cameraChosenByUser && makeActive && !makeActive->getValue() && !upstream.isEmpty();
    if (readsInputCamera) {
        const U64 contentHash = upstream.getContentHash();
        bool remembered = false;
        {
            std::lock_guard<std::mutex> locker(_inputCameraMutex);
            const SceneLoadSetPtr& known = _inputCamera.loadSet;
            remembered = _inputCamera.valid && _inputCamera.contentHash == contentHash && (known ? (args.context.loadSet && *known == *args.context.loadSet) : !args.context.loadSet);
            if (remembered) {
                inputCamera = _inputCamera.path;
            }
        }
        if (!remembered) {
            {
                SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
                const PXR_NS::UsdStageRefPtr stage = lease.getStage();
                if (!stage) {
                    if (errorMessage->empty()) {
                        *errorMessage = tr("USD could not compose the input scene.").toStdString();
                    }
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
                const PXR_NS::SdfPath activeCamera = RenderSettingsPrim::primCamera(RenderSettingsPrim::activePrim(stage, std::string(), nullptr));
                if (!activeCamera.IsEmpty() && (std::find(cameras.begin(), cameras.end(), activeCamera) != cameras.end())) {
                    inputCamera = activeCamera.GetString();
                } else if (!cameras.empty()) {
                    inputCamera = cameras.front().GetString();
                }
            }
            std::lock_guard<std::mutex> locker(_inputCameraMutex);
            _inputCamera.valid = true;
            _inputCamera.contentHash = contentHash;
            _inputCamera.loadSet = args.context.loadSet;
            _inputCamera.path = inputCamera;
        }
    }
    SceneLayerMemo::AuthorFunc author = [this, primPath, inputCamera](const SceneLayerEdit& edit,
                                                                      std::string* error) {
        return authorLayer(edit, primPath, inputCamera, error);
    };

    // Of the input, the layer reads only the stage metadata and, for the shutter, the camera it
    // resolved, and no frame: nothing is sampled.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    if (readsInputCamera) {
        facts.appendString(inputCamera);
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    KnobBoolPtr disableMotionBlur = _disableMotionBlur.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();
    if (overrideShutter && overrideShutter->getValue() && disableMotionBlur && !disableMotionBlur->getValue() && shutterOpen && shutterClose && !(shutterClose->getValue() > shutterOpen->getValue())) {
        setPersistentMessage(eMessageTypeWarning, tr("Shutter Close is not after Shutter Open: the camera renders without motion blur.").toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRenderSettings::renderScene

NATRON_NAMESPACE_EXIT
