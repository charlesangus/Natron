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

#ifndef Engine_Nodes_Scene_USDLightMixer_h
#define Engine_Nodes_Scene_USDLightMixer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/SceneLoadSet.h"
#include "Serialization/SerializationFwd.h"

#define PLUGINID_NATRON_USDLIGHTMIXER "USDLightMixer"

#define kUSDLightMixerParamLightPattern "lightPattern"
#define kUSDLightMixerParamShowDiffuse "showDiffuse"
#define kUSDLightMixerParamShowSpecular "showSpecular"
#define kUSDLightMixerParamShowNormalize "showNormalize"
#define kUSDLightMixerParamMixerTable "mixerTable"
#define kUSDLightMixerParamAddGroup "addGroup"
#define kUSDLightMixerParamGroupList "groupList"

// A light's override knobs are named light<N>_<attribute>, inside the group knob light<N>.
#define kUSDLightMixerLightPrefix "light"
#define kUSDLightMixerLightPath "lightPath"
#define kUSDLightMixerEnable "enable"
#define kUSDLightMixerMute "mute"
#define kUSDLightMixerSolo "solo"
#define kUSDLightMixerIntensity "intensity"
#define kUSDLightMixerExposure "exposure"
#define kUSDLightMixerColor "color"
#define kUSDLightMixerEnableColorTemperature "enableColorTemperature"
#define kUSDLightMixerColorTemperature "colorTemperature"
#define kUSDLightMixerDiffuse "diffuse"
#define kUSDLightMixerSpecular "specular"
#define kUSDLightMixerNormalize "normalize"

// A light group's knobs are named group<N>_<attribute>, inside the group knob group<N>.
#define kUSDLightMixerGroupPrefix "group"
#define kUSDLightMixerGroupName "groupName"
#define kUSDLightMixerIncludes "includes"
#define kUSDLightMixerExcludes "excludes"
#define kUSDLightMixerMasterIntensity "masterIntensity"
#define kUSDLightMixerMasterExposure "masterExposure"
#define kUSDLightMixerTint "tint"

// The prim the groups' collections are authored on.
#define kUSDLightMixerCollectionsPrim "/collections"

NATRON_NAMESPACE_ENTER

// A light's values in the mixer's columns.
struct LightMixerValues {
    bool active = true;
    // The light's visibility token: inherited or invisible.
    std::string visibility = "inherited";
    double intensity = 1.;
    double exposure = 0.;
    double color[3] = { 1., 1., 1. };
    bool enableColorTemperature = false;
    double colorTemperature = 6500.;
    double diffuse = 1.;
    double specular = 1.;
    bool normalize = false;
};

// A light of the input scene, with its input values.
struct LightMixerRow {
    std::string path;
    std::string typeName;
    // Inside a native instance, where no override can reach it.
    bool instanceProxy = false;
    /**
     * False for an overridden light the input has that Light Pattern does not select: listed only
     * so that its override is not taken for a missing one, and not shown in the table.
     **/
    bool matched = true;
    LightMixerValues values;
    // The indices of the node's groups holding the light (USDLightMixer::listLights()).
    std::vector<int> groups;
};

// The override knobs of one light. Each value knob has an authored companion (USDLightMixer::getAuthoredCompanion()).
struct LightMixerOverrides {
    int index = 0;
    std::string path;
    KnobGroupPtr group;
    KnobStringPtr lightPath;
    KnobBoolPtr enable;
    KnobBoolPtr mute;
    KnobBoolPtr solo;
    KnobDoublePtr intensity;
    KnobDoublePtr exposure;
    KnobColorPtr color;
    KnobBoolPtr enableColorTemperature;
    KnobDoublePtr colorTemperature;
    KnobDoublePtr diffuse;
    KnobDoublePtr specular;
    KnobBoolPtr normalize;
};

// The knobs of one light group.
struct LightMixerGroup {
    int index = 0;
    KnobGroupPtr group;
    KnobStringPtr groupName;
    KnobStringPtr includes;
    KnobStringPtr excludes;
    KnobDoublePtr masterIntensity;
    KnobDoublePtr masterExposure;
    KnobColorPtr tint;
};

// What USDLightMixer::listLights() lists, taken on the main thread by makeListing().
struct LightMixerListing {
    EffectInstanceWPtr input;
    SceneEvaluationContext context;
    std::string pattern;
    double time = 0.;
    double framesPerSecond = 0.;
    // The paths of the node's light overrides, looked up on the input whether the pattern selects them or not.
    std::vector<std::string> overridePaths;
    struct GroupPatterns {
        int index = 0;
        std::string includes;
        std::string excludes;
    };
    std::vector<GroupPatterns> groups;
};

/**
 * @brief Edits the lights of its input scene in its own layer. Each light the Light Pattern
 * matches can get override knobs (ensureLightOverrides()), one group of them per light, each
 * value knob behind an authored toggle so that only the values the user touched author. Enable
 * authors active; Mute, and Solo on any light, hide lights. Light groups author collections on
 * /collections and scale, offset and tint their members' intensity, exposure and colour.
 **/
class USDLightMixer
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDLIGHTMIXER,
        .label = "USDLightMixer",
        .description = "Adjust the lights of the input scene from one table: enable, mute or solo lights, and set their "
                       "intensity, exposure, colour and colour temperature. Only the values edited are written; the "
                       "others are left as the input scene has them. Light groups gather lights into collections, "
                       "with master controls for their members.",
        .grouping = PLUGIN_GROUP_USD_LIGHTS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDLightMixer.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDLightMixer(node);
    }

    explicit USDLightMixer(NodePtr node);

    virtual ~USDLightMixer();

    std::string getLightPattern() const;

    /**
     * @brief The overrides of the light at path, created on first use with their values taken
     * from seed, when given, without marking them authored. Main thread only.
     **/
    LightMixerOverrides ensureLightOverrides(const std::string& path,
                                             const LightMixerValues* seed = nullptr);

    // Deletes the overrides of the light at path. Returns false when it has none. Main thread only.
    bool removeLightOverrides(const std::string& path);

    // Every light's overrides, in creation order.
    std::vector<LightMixerOverrides> getLightOverrides() const;

    bool findLightOverrides(const std::string& path,
                            LightMixerOverrides* overrides) const;

    // The authored toggle of an override value knob, null for any other knob.
    KnobBoolPtr getAuthoredCompanion(const KnobIPtr& knob) const;

    /**
     * @brief A new group named name (group<N> when empty) including the lights includes
     * selects. Main thread only.
     **/
    LightMixerGroup addLightGroup(const std::string& name,
                                  const std::string& includes);

    // Deletes the group of that index. Returns false when there is none. Main thread only.
    bool removeLightGroup(int index);

    // Every group, in creation order.
    std::vector<LightMixerGroup> getLightGroups() const;

    /**
     * @brief Fills *listing with the input, the showing viewer's evaluation context, the Light
     * Pattern, the current time, the overrides' paths and the groups' patterns. Returns false when nothing is
     * connected or no viewer shows the node, whose load set the listing would otherwise lack.
     * Main thread only.
     **/
    bool makeListing(LightMixerListing* listing);

    /**
     * @brief The lights listing's input scene holds that its pattern matches, sorted by path, with
     * their values at its time and the groups holding them, followed by the overridden lights the
     * input holds that the pattern does not match, with matched false (USDLightMixerLights::isOnStage()). Evaluates the input: call it off the
     * main thread. Returns false with *errorMessage set when the input fails to evaluate or a
     * pattern does not parse.
     **/
    static bool listLights(const LightMixerListing& listing,
                           std::vector<LightMixerRow>* rows,
                           std::string* errorMessage);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void createLightOverrides(int index,
                              const std::string& path,
                              const LightMixerValues* seed);
    void createLightGroup(int index);
    void writeGroupList();
    void afterKnobsRebuilt();
    void scheduleGuiRefresh();

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLightMixer_h
