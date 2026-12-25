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

#ifndef Engine_Nodes_Scene_USDRenderSettings_h
#define Engine_Nodes_Scene_USDRenderSettings_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

#include "Serialization/SerializationFwd.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDRENDERSETTINGS "USDRenderSettings"

#define kUSDRenderSettingsParamCamera "camera"
#define kUSDRenderSettingsParamConformPolicy "conformPolicy"
#define kUSDRenderSettingsParamDataWindow "dataWindow"
#define kUSDRenderSettingsParamDisableMotionBlur "disableMotionBlur"
#define kUSDRenderSettingsParamOverrideShutter "overrideShutter"
#define kUSDRenderSettingsParamShutterOpen "shutterOpen"
#define kUSDRenderSettingsParamShutterClose "shutterClose"
#define kUSDRenderSettingsParamDisableDepthOfField "disableDepthOfField"
#define kUSDRenderSettingsParamTransparentBackground "transparentBackground"
#define kUSDRenderSettingsParamMakeActive "makeActive"
#define kUSDRenderSettingsParamDefaultRenderer "defaultRenderer"
#define kUSDRenderSettingsParamCustomAovs "customAOVs"
// Appended to a renderer's AOV group name: the Light Groups sub-list, the hidden knob holding its
// ticked groups one per line, and the prefix of each group's tick, whose underscore keeps every
// tick's name apart from the other two.
#define kUSDRenderSettingsLightGroupsSuffix "LightGroups"
#define kUSDRenderSettingsLightGroupsTickedSuffix "LightGroupsTicked"
#define kUSDRenderSettingsLightGroupTickSuffix "LightGroup_"
// The AOV checklist authors its RenderProduct under the first and its RenderVars in a scope under
// the second, both named after the settings prim.
#define kUSDRenderSettingsProductsPath "/Render/Products"
#define kUSDRenderSettingsVarsPath "/Render/Products/Vars"

// The prim path the node authors unless told otherwise.
#define kUSDRenderSettingsDefaultPrimPath "/Render/rendersettings"

NATRON_NAMESPACE_ENTER

class RenderSettingsKnobs;
struct SceneLayerEdit;

/**
 * @brief Authors a UsdRenderSettings prim over its input scene: the camera, resolution and the
 * other standard attributes, the renderer that renders it by default (natron:renderer), and on a
 * page per installed renderer that renderer's settings, as attributes in its namespace. Make
 * Active makes it the stage's renderSettingsPrimPath, the prim a USDRender uses unless told
 * otherwise. Every attribute of the schema is uniform, so each is authored as a default value.
 * Override Shutter, and Disable Motion Blur, author the shutter onto the camera a USDRender renders
 * through: the Camera knob's; with none chosen and Make Active off, the input's first camera, the
 * one USDRender falls back to; with none chosen and Make Active on, no camera, since USDRender then
 * fails on the prim's missing camera.
 * The AOVs page lists each renderer's AOVs, the light groups the input stage gives the renderer,
 * and a table of custom ones; the picks are authored as RenderVars of a RenderProduct under the prim.
 **/
class USDRenderSettings
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDRENDERSETTINGS,
        .label = "USDRenderSettings",
        .description = "Author a RenderSettings prim on the input scene: the camera, resolution, pixel aspect ratio, "
                       "how the camera's aperture is conformed to the resolution, the data window, motion blur and "
                       "depth of field switches, a shutter overriding the render camera's, whether the background is transparent, the renderer that renders it by default, and each installed "
                       "renderer's own settings on a page of its own. Make Active makes it the scene's render settings, "
                       "which USDRender renders with unless it is told otherwise. The AOVs page picks the AOVs each renderer "
                       "renders, authored as RenderVars of a RenderProduct.",
        .grouping = PLUGIN_GROUP_USD_RENDER,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDRenderSettings.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRenderSettings(node);
    }

    explicit USDRenderSettings(NodePtr node);
    virtual ~USDRenderSettings();

    /**
     * @brief Starts listing every camera of the input scene at the current frame for the camera
     * menu, which keeps the chosen one even when the scene no longer has it, and the light groups
     * of its lights and geometry for each renderer's Light Groups list, which keeps the ticked ones.
     * The menu keeps its entries until applyCameraMenu() fills it with the job's result, which
     * the job queues to the main thread when it ends; a later refresh supersedes it. The search
     * runs on a worker, on the load set of the viewer showing the node (nothing loaded when none
     * does), and the menu ends with a row counting the unloaded branches not searched, when
     * there are some. Returns at once. Main thread only; the node calls it itself, queued,
     * whenever an input or anything upstream changes.
     **/
    std::shared_ptr<SceneMenuJob> refreshCameraMenu();

    /**
     * @brief Fills the camera menu and the Light Groups lists from job, unless a later refresh
     * superseded it or it is not done. Returns whether it did. Main thread.
     **/
    bool applyCameraMenu(const std::shared_ptr<SceneMenuJob>& job);

    // The renderer's light group ticks, in list order, with whether the last listing lacked the group.
    struct LightGroupTickInfo {
        std::string group;
        bool missing = false;
        KnobBoolPtr knob;
    };
    std::vector<LightGroupTickInfo> lightGroupTicks(const std::string& rendererId) const;

    /**
     * @brief The script name of the tick of the renderer's light group group, which the group's
     * name alone sets: cyclesAOVsLightGroup_key for Cycles' key, cyclesAOVsLightGroup_Key for its Key.
     **/
    static std::string lightGroupTickName(const std::string& rendererId,
                                          const std::string& group);

    // Adds to serialization, as Node::toSerialization() ends, the saved knobs this node has no knob for.
    void appendUnmatchedKnobs(Serialization::NodeSerialization* serialization) const;

    // The knobs of every renderer's settings; null before the knobs are made.
    const RenderSettingsKnobs* renderSettings() const
    {
        return _settings.get();
    }

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    // The renderer tabs' knobs are hashed under their namespaces, scoped to the prim path.
    virtual bool getHashNamespaceScope(std::string* path,
                                       std::string* defaultRenderer,
                                       bool* active) const OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void scheduleCameraMenuRefresh();
    void scheduleGuiRefresh();
    // Rebuilds the ticks of the list at index in _lightGroupLists once the main thread is idle.
    void scheduleLightGroupRebuild(std::size_t index);
    struct LightGroupList;
    // Remakes list's ticks, unless they already show its listed and ticked groups, and sets each from the ticked knob.
    void rebuildLightGroupTicks(LightGroupList* list);
    // The ticked knob's groups, after a tick of list changed.
    void storeTickedLightGroups(LightGroupList* list);
    // A warning naming every ticked light group whose layer or AOV name its group cannot be part of; empty when none.
    std::string lightGroupWarning() const;
    // The Camera knob's path, empty when it names none.
    std::string getChosenCameraPath() const;
    // Whether the node authors a shutter onto the render camera.
    bool authorsShutter() const;
    void refreshShutterKnobs();
    // Keeps a loaded default renderer that is not installed as an entry of its own, so the project keeps it.
    void keepLoadedRenderer();
    // Authors the prim at primPath on edit's layer from the knobs, and the shutter onto the Camera
    // knob's camera, else onto inputCamera, when there is one.
    bool authorLayer(const SceneLayerEdit& edit, const std::string& primPath, const std::string& inputCamera, std::string* errorMessage) const;

    // A renderer's page exists only where its delegate loads: a project opened elsewhere must keep
    // that renderer's settings when saved again. Set before the node can be saved, and not after.
    std::list<Serialization::KnobSerialization> _unmatchedKnobs;
    KnobStringWPtr _primPath;
    KnobChoiceWPtr _camera;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobChoiceWPtr _conformPolicy;
    KnobDoubleWPtr _dataWindow;
    KnobBoolWPtr _disableMotionBlur;
    KnobBoolWPtr _overrideShutter;
    KnobDoubleWPtr _shutterOpen;
    KnobDoubleWPtr _shutterClose;
    KnobBoolWPtr _disableDepthOfField;
    KnobBoolWPtr _transparentBackground;
    KnobBoolWPtr _makeActive;
    KnobChoiceWPtr _defaultRenderer;
    // A checklist tick and the RenderVar sourceName it authors.
    struct AovTick {
        KnobBoolWPtr knob;
        std::string sourceName;
    };
    std::vector<AovTick> _aovTicks;
    KnobRenderVarsWPtr _customAovs;
    // A renderer's Light Groups list. The ticked knob, hidden, is what is saved, hashed and authored;
    // the ticks only show it, since the groups they name come and go with the input stage.
    struct LightGroupTick {
        KnobBoolWPtr knob;
        std::string group;
        bool missing = false;
    };
    struct LightGroupList {
        std::string rendererId;
        std::string prefix;
        // What the renderer reads a group from: light attributes, and primvars on any prim.
        std::vector<std::string> lightAttributes;
        std::vector<std::string> primvars;
        KnobGroupWPtr group;
        KnobStringWPtr ticked;
        std::vector<LightGroupTick> ticks;
        std::vector<std::string> listed;
        bool everListed = false;
    };
    std::vector<LightGroupList> _lightGroupLists;
    bool _rebuildingLightGroupTicks = false;
    std::atomic<bool> _guiRefreshPending;
    std::atomic<bool> _cameraMenuRefreshPending;
    SceneMenuRefresh _cameraMenuRefresh;
    std::unique_ptr<RenderSettingsKnobs> _settings;
    // The input's first camera, kept for the content hash and load set it was found on, so the
    // stage is composed and walked only when one of them changes.
    struct InputCameraMemo {
        bool valid = false;
        U64 contentHash = 0;
        SceneLoadSetPtr loadSet;
        std::string path;
    };
    mutable std::mutex _inputCameraMutex;
    InputCameraMemo _inputCamera;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRenderSettings_h
