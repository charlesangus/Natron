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

#include <cctype>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>

#include <pxr/imaging/hd/tokens.h>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
// How a renderer names a light group's AOV, and so whether it has a Light Groups list.
enum LightGroupAovForm {
    eLightGroupAovNone,
    eLightGroupAovCycles,
    eLightGroupAovUtility,
    eLightGroupAovMoonRay,
};

LightGroupAovForm
lightGroupAovForm(const std::string& rendererId)
{
    if (CyclesAovs::isCycles(rendererId)) {
        return eLightGroupAovCycles;
    }
    if (MoonRayAovs::isMoonRay(rendererId)) {
        return eLightGroupAovMoonRay;
    }
    if (rendererId == kRenderDelegateUtilityId) {
        return eLightGroupAovUtility;
    }

    return eLightGroupAovNone;
}

// The ticked knob holds one group a line, so that a group name may hold any other character.
std::set<std::string>
tickedLightGroups(const KnobStringPtr& ticked)
{
    std::set<std::string> groups;

    if (!ticked) {
        return groups;
    }
    std::istringstream lines(ticked->getValue());
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty()) {
            groups.insert(line);
        }
    }

    return groups;
}

std::string
joinedLightGroups(const std::set<std::string>& groups)
{
    std::string text;

    for (const std::string& group : groups) {
        text += (text.empty() ? std::string() : std::string("\n")) + group;
    }

    return text;
}

void
collectLightGroup(const PXR_NS::UsdPrim& prim,
                  const PXR_NS::TfToken& name,
                  PXR_NS::UsdTimeCode time,
                  std::set<std::string>* groups)
{
    const PXR_NS::UsdAttribute attribute = prim.GetAttribute(name);
    PXR_NS::VtValue value;

    if (!attribute || !attribute.Get(&value, time)) {
        return;
    }
    std::string group;
    if (value.IsHolding<std::string>()) {
        group = value.UncheckedGet<std::string>();
    } else if (value.IsHolding<PXR_NS::TfToken>()) {
        group = value.UncheckedGet<PXR_NS::TfToken>().GetString();
    }
    if (!group.empty() && (group.find('\n') == std::string::npos)) {
        groups->insert(group);
    }
}
} // anon namespace

USDRenderSettings::USDRenderSettings(NodePtr node)
    : NativeEffectBase(node)
    , _guiRefreshPending(false)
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
                              "camera relationship. A chosen camera the scene no longer has stays chosen. With no camera "
                              "chosen, a USDRender using the prim fails, its error saying the prim names no camera to "
                              "render through, until one is chosen."));
    camera->setAnimationEnabled(false);
    page->addKnob(camera);
    _camera = camera;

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
                                  "(dataWindowNDC). USDRender renders only this part, as a crop inside the full format. Values "
                                  "outside 0 to 1 render overscan. Fractional edges round outward to whole pixels."));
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
                                       "renderer. The render camera is the Camera knob's; with none chosen and Make Active off, it is the "
                                       "input scene's first camera, which a USDRender then renders through; with none chosen and "
                                       "Make Active on, nothing is overridden, since a USDRender then fails on the prim's missing "
                                       "camera. A camera node after this one has the last word."));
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
        const LightGroupAovForm form = lightGroupAovForm(id);
        if (form == eLightGroupAovNone) {
            continue;
        }
        LightGroupList list;
        list.rendererId = id;
        list.prefix = prefix;
        if (form == eLightGroupAovCycles) {
            list.lightAttributes.push_back(kUSDLightCyclesGroupAttribute);
            list.primvars.push_back(kUSDLightCyclesGeometryGroupPrimvar);
        } else if (form == eLightGroupAovUtility) {
            list.lightAttributes.push_back(kUSDLightGroupAttribute);
            list.lightAttributes.push_back(kUSDLightCyclesGroupAttribute);
            // The Utility renderer also takes a light's group from these, as the light's own attributes.
            list.lightAttributes.push_back("lightgroup");
            list.lightAttributes.push_back("cycles:lightgroup");
        } else {
            list.lightAttributes.push_back(kUSDLightMoonRayGroupAttribute);
        }
        QString sources;
        for (const std::string& name : list.lightAttributes) {
            sources += (sources.isEmpty() ? QString() : QString::fromUtf8(", ")) + QString::fromStdString(name);
        }
        for (const std::string& name : list.primvars) {
            sources += tr(", and geometry's %1").arg(QString::fromStdString(name));
        }
        KnobGroupPtr lightGroups = createKnob<KnobGroup>(tr("Light Groups"));
        lightGroups->setName(prefix + "AOVs" + kUSDRenderSettingsLightGroupsSuffix);
        lightGroups->setHintToolTip(tr("The light groups %1 renders apart, one tick for every group the loaded part of the input stage "
                                       "gives it (%2). Each one ticked renders the lighting of that group to a layer of its own. A "
                                       "ticked group the stage no longer has stays listed, marked missing, and is still rendered.")
                                        .arg(displayName)
                                        .arg(sources)
                                        .toStdString());
        lightGroups->setDefaultValue(true);
        group->addKnob(lightGroups);
        list.group = lightGroups;
        const std::string tickedName = prefix + "AOVs" + kUSDRenderSettingsLightGroupsTickedSuffix;
        KnobStringPtr ticked = createKnob<KnobString>(RenderSettingsKnobs::labelFromScriptName(tickedName, prefix + "AOVs"));
        ticked->setName(tickedName);
        ticked->setHintToolTip(tr("The ticked light groups of %1, one a line.").arg(displayName).toStdString());
        ticked->setAnimationEnabled(false);
        ticked->setSecret(true);
        ticked->setHashNamespace(ns);
        ticked->setIsMetadataSlave(true);
        lightGroups->addKnob(ticked);
        list.ticked = ticked;
        _lightGroupLists.push_back(list);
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
USDRenderSettings::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    if (_settings) {
        _settings->refreshEnabled();
    }
    refreshShutterKnobs();
    keepLoadedRenderer();
    for (LightGroupList& list : _lightGroupLists) {
        rebuildLightGroupTicks(&list);
    }
    scheduleCameraMenuRefresh();
}

bool
USDRenderSettings::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    KnobChoicePtr camera = _camera.lock();
    if (camera && (k == camera.get())) {
        return true;
    }
    KnobBoolPtr overrideShutter = _overrideShutter.lock();
    if (overrideShutter && (k == overrideShutter.get())) {
        refreshShutterKnobs();

        return true;
    }
    if (!_rebuildingLightGroupTicks) {
        for (LightGroupList& list : _lightGroupLists) {
            KnobStringPtr ticked = list.ticked.lock();
            if (ticked && (k == ticked.get())) {
                rebuildLightGroupTicks(&list);

                return true;
            }
            for (const LightGroupTick& tick : list.ticks) {
                KnobBoolPtr knob = tick.knob.lock();
                if (knob && (k == knob.get())) {
                    storeTickedLightGroups(&list);
                    // Nothing keeps an unticked missing group listed; the rebuild waits since it deletes k.
                    if (tick.missing && !knob->getValue()) {
                        scheduleLightGroupRebuild((std::size_t)(&list - &_lightGroupLists[0]));
                    }

                    return true;
                }
            }
        }
    }

    return _settings && _settings->knobChanged(k);
}

void
USDRenderSettings::rebuildLightGroupTicks(LightGroupList* list)
{
    KnobGroupPtr group = list->group.lock();
    KnobStringPtr ticked = list->ticked.lock();

    if (!group || !ticked) {
        return;
    }
    const std::set<std::string> on = tickedLightGroups(ticked);
    const std::set<std::string> listed(list->listed.begin(), list->listed.end());
    std::set<std::string> shown = listed;
    shown.insert(on.begin(), on.end());
    std::vector<LightGroupTick> ticks;
    for (const std::string& name : shown) {
        LightGroupTick tick;
        tick.group = name;
        // Before the first listing nothing is known to be missing.
        tick.missing = list->everListed && (listed.count(name) == 0);
        ticks.push_back(tick);
    }
    bool same = ticks.size() == list->ticks.size();
    for (std::size_t i = 0; same && (i < ticks.size()); ++i) {
        same = (ticks[i].group == list->ticks[i].group) && (ticks[i].missing == list->ticks[i].missing) && list->ticks[i].knob.lock();
    }
    _rebuildingLightGroupTicks = true;
    if (same) {
        for (const LightGroupTick& tick : list->ticks) {
            KnobBoolPtr knob = tick.knob.lock();
            const bool value = on.count(tick.group) != 0;
            if (knob->getValue() != value) {
                knob->setValue(value);
            }
        }
        _rebuildingLightGroupTicks = false;

        return;
    }
    for (const LightGroupTick& tick : list->ticks) {
        if (KnobBoolPtr knob = tick.knob.lock()) {
            deleteKnob(knob.get(), false);
        }
    }
    const QString displayName = [list]() {
        RenderDelegates::Delegate delegate;
        return QString::fromStdString(RenderDelegates::find(list->rendererId, &delegate) ? delegate.displayName : list->rendererId);
    }();
    for (LightGroupTick& tick : ticks) {
        const std::string scriptName = lightGroupTickName(list->rendererId, tick.group);
        // The label is the group's own name: two groups differing only in case or punctuation must stay told apart.
        const QString label = QString::fromStdString(tick.group);
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(this, tick.missing ? tr("%1 (missing)").arg(label) : label);
        knob->setName(scriptName);
        if (tick.missing) {
            knob->setHintToolTip(tr("The light group %1 is ticked, but no loaded light or geometry of the input stage is in it "
                                    "any more. Its RenderVar is still authored; untick it to drop it.")
                                     .arg(label)
                                     .toStdString());
        } else {
            knob->setHintToolTip(tr("Renders the lighting of %1's light group %2 to a layer of its own.").arg(displayName).arg(label).toStdString());
        }
        knob->setAnimationEnabled(false);
        // The ticked knob is what is saved and hashed: a tick lives only as long as its group is shown.
        knob->setIsPersistent(false);
        knob->setEvaluateOnChange(false);
        knob->setDefaultValue(false);
        knob->setValue(on.count(tick.group) != 0);
        group->addKnob(knob);
        tick.knob = knob;
    }
    list->ticks = ticks;
    _rebuildingLightGroupTicks = false;
    scheduleGuiRefresh();
} // USDRenderSettings::rebuildLightGroupTicks

void
USDRenderSettings::storeTickedLightGroups(LightGroupList* list)
{
    KnobStringPtr ticked = list->ticked.lock();

    if (!ticked) {
        return;
    }
    std::set<std::string> on;
    for (const LightGroupTick& tick : list->ticks) {
        KnobBoolPtr knob = tick.knob.lock();
        if (knob && knob->getValue()) {
            on.insert(tick.group);
        }
    }
    const std::string text = joinedLightGroups(on);
    if (ticked->getValue() != text) {
        _rebuildingLightGroupTicks = true;
        ticked->setValue(text);
        _rebuildingLightGroupTicks = false;
    }
}

void
USDRenderSettings::scheduleLightGroupRebuild(std::size_t index)
{
    if (!qApp) {
        return;
    }
    NodeWPtr weakNode = getNode();
    QMetaObject::invokeMethod(qApp, [weakNode, index]() {
        NodePtr node = weakNode.lock();
        USDRenderSettings* effect = node ? dynamic_cast<USDRenderSettings*>(node->getEffectInstance().get()) : NULL;
        if (effect && (index < effect->_lightGroupLists.size())) {
            effect->rebuildLightGroupTicks(&effect->_lightGroupLists[index]);
        } }, Qt::QueuedConnection);
}

std::string
USDRenderSettings::lightGroupTickName(const std::string& rendererId,
                                      const std::string& group)
{
    // Letters and digits stay as they are, so that groups differing only in case keep apart; an
    // underscore doubles and any other byte becomes _ and two hex digits, so that no two groups share
    // a name and a group's name does not hang on which other groups the stage has.
    static const char hex[] = "0123456789abcdef";
    std::string word;

    for (char c : group) {
        const unsigned char byte = (unsigned char)c;
        if ((byte < 0x80) && std::isalnum(byte)) {
            word += c;
        } else if (c == '_') {
            word += "__";
        } else {
            word += '_';
            word += hex[byte >> 4];
            word += hex[byte & 0xf];
        }
    }

    return RenderSettingsKnobs::scriptPrefix(rendererId) + "AOVs" + kUSDRenderSettingsLightGroupTickSuffix + word;
}

void
USDRenderSettings::scheduleGuiRefresh()
{
    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (!qApp || _guiRefreshPending.exchange(true)) {
        return;
    }
    NodeWPtr weakNode = getNode();
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        NodePtr node = weakNode.lock();
        USDRenderSettings* effect = node ? dynamic_cast<USDRenderSettings*>(node->getEffectInstance().get()) : NULL;
        if (!effect) {
            return;
        }
        effect->_guiRefreshPending.store(false);
        effect->recreateKnobs(true); }, Qt::QueuedConnection);
}

std::vector<USDRenderSettings::LightGroupTickInfo>
USDRenderSettings::lightGroupTicks(const std::string& rendererId) const
{
    std::vector<LightGroupTickInfo> out;

    for (const LightGroupList& list : _lightGroupLists) {
        if (list.rendererId != rendererId) {
            continue;
        }
        for (const LightGroupTick& tick : list.ticks) {
            LightGroupTickInfo info;
            info.group = tick.group;
            info.missing = tick.missing;
            info.knob = tick.knob.lock();
            out.push_back(info);
        }
    }

    return out;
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
    // A light group list per renderer after the cameras: the light attributes and the primvars it reads groups from.
    std::vector<std::pair<std::vector<PXR_NS::TfToken>, std::vector<PXR_NS::TfToken>>> groupSources;
    for (const LightGroupList& list : _lightGroupLists) {
        groupSources.emplace_back(std::vector<PXR_NS::TfToken>(list.lightAttributes.begin(), list.lightAttributes.end()),
                                  std::vector<PXR_NS::TfToken>(list.primvars.begin(), list.primvars.end()));
    }
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context, groupSources](const SceneMenuJob& job,
                                                                                                           SceneMenuJob::Result* result) {
        result->lists.resize(1 + groupSources.size());
        // The menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
            return;
        }
        const PXR_NS::UsdTimeCode at(time);
        std::vector<std::set<std::string>> groups(groupSources.size());
        for (const PXR_NS::UsdPrim& prim : lease.getStage()->Traverse()) {
            if (job.isCancelled()) {
                return;
            }
            if (prim.IsA<PXR_NS::UsdGeomCamera>()) {
                result->lists[0].push_back(prim.GetPath().GetString());
            }
            const bool light = prim.HasAPI<PXR_NS::UsdLuxLightAPI>();
            for (std::size_t i = 0; i < groupSources.size(); ++i) {
                if (light) {
                    for (const PXR_NS::TfToken& name : groupSources[i].first) {
                        collectLightGroup(prim, name, at, &groups[i]);
                    }
                }
                for (const PXR_NS::TfToken& name : groupSources[i].second) {
                    collectLightGroup(prim, name, at, &groups[i]);
                }
            }
        }
        for (std::size_t i = 0; i < groups.size(); ++i) {
            result->lists[1 + i].assign(groups[i].begin(), groups[i].end());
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
    const SceneMenuJob::Result result = job->getResult();
    for (std::size_t i = 0; i < _lightGroupLists.size(); ++i) {
        LightGroupList& list = _lightGroupLists[i];
        list.listed = (1 + i < result.lists.size()) ? result.lists[1 + i] : std::vector<std::string>();
        list.everListed = true;
        rebuildLightGroupTicks(&list);
    }
    KnobChoicePtr camera = _camera.lock();
    if (!camera) {
        return false;
    }
    std::vector<ChoiceOption> options;
    if (!result.lists.empty()) {
        for (const std::string& path : result.lists[0]) {
            options.push_back(ChoiceOption(path, path, ""));
        }
    }
    if (result.unsearched > 0) {
        options.push_back(makeSceneUnsearchedOption(result.unsearched, job->hasNoViewer()));
    }
    const std::string chosenBefore = getChosenCameraPath();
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
    // it is when nothing was chosen.
    if (!options.empty() && !isSceneUnsearchedOption(options[0].id) && isSceneUnsearchedOption(camera->getActiveEntry().id)) {
        camera->setValue(0);
    } else if (getChosenCameraPath() != chosenBefore) {
        // An unchosen menu's active entry follows the index onto the first camera listed, which
        // changes no value: without a value change the scene already shown keeps the prim
        // authored with no camera.
        camera->setActiveEntryAndNotify(camera->getActiveEntry(), eValueChangedReasonPluginEdited);
    }

    return true;
}

namespace {
struct RenderVarPick {
    std::string sourceName;
    PXR_NS::TfToken sourceType;
    PXR_NS::TfToken dataType;
    std::string layer;
};

// Each renderer's form is in its own namespace, as a checklist tick's is, so that no other renderer
// is asked for it: the forms share the layer lightgroup_<group>, which one render gives only once.
RenderVarPick
lightGroupPick(const std::string& rendererId,
               const std::string& group)
{
    RenderVarPick pick;

    pick.sourceType = PXR_NS::UsdRenderTokens->raw;
    const std::string ns = RenderSettingsPrim::namespaces(rendererId).front();
    switch (lightGroupAovForm(rendererId)) {
    case eLightGroupAovCycles:
        pick.sourceName = "cycles:lightgroup:" + group;
        break;
    case eLightGroupAovUtility:
        pick.sourceName = ns + ":lightgroup:" + group;
        break;
    case eLightGroupAovMoonRay:
        pick.sourceName = ns + ":lpe:C<RD>[<L.'" + group + "'>]";
        // The layer an expression names by default is the expression, whose dot would split it into layer and channel.
        pick.layer = "lightgroup_" + group;
        break;
    case eLightGroupAovNone:
        break;
    }

    return pick;
}

// The AOV a render by rendererId asks its delegate for when the settings prim authors pick, as
// RenderSettingsPrim::aovRequests and USDRender name it; empty when the render leaves pick out.
std::string
deliveredAovName(const RenderVarPick& pick,
                 const std::string& rendererId)
{
    std::string name = pick.sourceName;

    if ((pick.sourceType == PXR_NS::UsdRenderTokens->primvar) && (name.compare(0, 9, "primvars:") != 0)) {
        name = "primvars:" + name;
    } else if ((pick.sourceType == PXR_NS::UsdRenderTokens->lpe) && (name.compare(0, 4, "lpe:") != 0)) {
        name = "lpe:" + name;
    }
    if (RenderSettingsPrim::isForAnotherDelegate(name, rendererId)) {
        return std::string();
    }

    return RenderSettingsPrim::delegateAovName(name, rendererId);
}

// Why the renderer cannot render group to a layer of its own; empty when it can.
std::string
lightGroupProblem(const std::string& rendererId,
                  const std::string& group)
{
    const RenderVarPick pick = lightGroupPick(rendererId, group);
    const std::string layer = AovLayers::layerName(deliveredAovName(pick, rendererId), pick.layer);

    if ((lightGroupAovForm(rendererId) == eLightGroupAovMoonRay) && (group.find('\'') != std::string::npos)) {
        return QCoreApplication::translate("USDRenderSettings", "a light path expression cannot quote a name holding '").toStdString();
    }
    for (char c : layer) {
        if ((c == '.') || std::isspace((unsigned char)c) || std::iscntrl((unsigned char)c)) {
            return QCoreApplication::translate("USDRenderSettings", "its layer, %1, would hold a dot or a space, which a layer name cannot")
                .arg(QString::fromStdString(layer))
                .toStdString();
        }
    }

    return std::string();
}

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
    const std::string shutterCamera = cameraPath.empty() ? inputCamera : cameraPath;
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
    std::vector<RenderVarPick> custom;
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
            custom.push_back(pick);
        }
    }
    // A Custom AOVs row that already asks the renderer for a ticked group's AOV keeps it, rather
    // than the render refusing one of two vars for the same AOV.
    for (const LightGroupList& list : _lightGroupLists) {
        for (const std::string& group : tickedLightGroups(list.ticked.lock())) {
            const RenderVarPick pick = lightGroupPick(list.rendererId, group);
            const std::string aov = deliveredAovName(pick, list.rendererId);
            bool asked = false;
            for (const RenderVarPick& row : custom) {
                asked = asked || (deliveredAovName(row, list.rendererId) == aov);
            }
            if (!asked) {
                picks.push_back(pick);
            }
        }
    }
    picks.insert(picks.end(), custom.begin(), custom.end());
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

std::string
USDRenderSettings::lightGroupWarning() const
{
    QString text;

    for (const LightGroupList& list : _lightGroupLists) {
        RenderDelegates::Delegate delegate;
        const QString displayName = QString::fromStdString(RenderDelegates::find(list.rendererId, &delegate) ? delegate.displayName : list.rendererId);
        for (const std::string& group : tickedLightGroups(list.ticked.lock())) {
            const std::string problem = lightGroupProblem(list.rendererId, group);
            if (problem.empty()) {
                continue;
            }
            text += (text.isEmpty() ? QString() : QString::fromUtf8("\n"))
                + tr("%1 cannot render the light group %2 to a layer: %3. Rename the group.")
                      .arg(displayName)
                      .arg(QString::fromStdString(group))
                      .arg(QString::fromStdString(problem));
        }
    }

    return text.toStdString();
}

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
    // With no camera chosen and Make Active off, USDRender renders through the input's first
    // camera, so the shutter goes there; with Make Active on it fails on the prim instead.
    std::string inputCamera;
    KnobBoolPtr makeActive = _makeActive.lock();
    const bool readsInputCamera = authorsShutter() && getChosenCameraPath().empty() && makeActive && !makeActive->getValue() && !upstream.isEmpty();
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
                if (!cameras.empty()) {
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

    // Of the input, the layer reads only the stage metadata and, for the shutter, its first
    // camera, and no frame: nothing is sampled.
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
    std::string warning = lightGroupWarning();
    if (overrideShutter && overrideShutter->getValue() && disableMotionBlur && !disableMotionBlur->getValue() && shutterOpen && shutterClose && !(shutterClose->getValue() > shutterOpen->getValue())) {
        const std::string shutter = tr("Shutter Close is not after Shutter Open: the camera renders without motion blur.").toStdString();
        warning = warning.empty() ? shutter : shutter + "\n" + warning;
    }
    if (!warning.empty()) {
        setPersistentMessage(eMessageTypeWarning, warning);
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRenderSettings::renderScene

NATRON_NAMESPACE_EXIT
