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

#ifndef Engine_Nodes_Geometry_GeoMaskBuilder_h
#define Engine_Nodes_Geometry_GeoMaskBuilder_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoMaskNoise.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoMaskPresets.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_GEOMASKBUILDER "GeoMaskBuilder"
#define kGeoMaskBuilderParamScale "scale"
#define kGeoMaskBuilderParamOffset "offset"
#define kGeoMaskBuilderParamPreset "preset"
#define kGeoMaskBuilderParamPresetName "presetName"
#define kGeoMaskBuilderParamSavePreset "savePreset"
#define kGeoMaskBuilderParamDeletePreset "deletePreset"
#define kGeoMaskBuilderParamReloadPresets "reloadPresets"
#define kGeoMaskBuilderParamNoiseCount "noiseCount"
#define kGeoMaskBuilderNoiseGroup "noise"
#define kGeoMaskBuilderNoiseEnable "enable"
#define kGeoMaskBuilderNoiseType "noiseType"
#define kGeoMaskBuilderNoiseOperation "operation"
#define kGeoMaskBuilderNoiseScale "scale"
#define kGeoMaskBuilderNoiseRoughness "roughness"
#define kGeoMaskBuilderNoiseRemap "remap"
#define kGeoMaskBuilderPresetCustom "custom"

NATRON_NAMESPACE_ENTER

// Each layer samples the noise this far from the one before, so layers of one type differ.
constexpr double kGeoMaskBuilderLayerOffset = 1234.;

struct GeoMaskBuilderLayer {
    bool enable = true;
    GeoMaskNoiseTypeEnum noiseType = eGeoMaskNoisePerlin;
    GeoMaskOperationEnum operation = eGeoMaskOperationSet;
    std::array<double, 3> scale = { 1., 1., 1. };
    double roughness = 0.5;
    // Empty is the identity.
    std::function<double(double)> remap;
};

struct GeoMaskBuilderParams {
    std::array<double, 3> scale = { 1., 1., 1. };
    std::array<double, 3> offset = { 0., 0., 0. };
    std::vector<GeoMaskBuilderLayer> layers;
};

/**
 * @brief The noise layers' value at @p position: from 0, layer i (from 0) combines
 * remap(noise((position / scale - offset) / layerScale + i * kGeoMaskBuilderLayerOffset)) by its
 * operation. Disabled layers keep their index, so turning one off leaves the others alone. A zero
 * scale component divides as a tiny one.
 **/
double geoMaskBuilderValue(const GeoMaskBuilderParams& params,
                           const std::array<double, 3>& position);

/**
 * @brief Builds a mask from layers of 3D noise sampled at each point's position, combined in
 * order and written through the shared mask output stage.
 **/
class GeoMaskBuilder
    : public NativeEffectBase,
      public GeoMaskDisplayNode {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMASKBUILDER,
        .label = "GeoMaskBuilder",
        .description = "Writes a 0 to 1 point mask built from layers of Perlin, Alligator and Worley "
                       "noise, each remapped by its own ramp and combined in order, with built-in "
                       "and user presets.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMaskBuilder.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMaskParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMaskBuilder(node);
    }

    explicit GeoMaskBuilder(NodePtr node);

    virtual ~GeoMaskBuilder();

    virtual void setMaskDisplayActive(bool active) OVERRIDE FINAL;
    virtual bool isMaskDisplayActive() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Sets the layers and the Preset menu as a preset command's undo or redo does. Main
     * thread.
     **/
    void restorePresetState(const NativeKnobRepeat::State& layers,
                            const std::string& presetId);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getViewerDisplayRevision() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    static RepeatedBlockSpec noiseSpec();

    GeoMaskBuilderParams readParams(double time,
                                    ViewSpec view) const;
    void updateEnabled();

    // Re-reads the user preset file and rebuilds the Preset menu, keeping its choice when it still exists.
    void reloadPresets();
    void applySelectedPreset();
    void applyLayers(const std::vector<GeoMaskPresetLayer>& layers);
    void selectCustom();
    void savePreset();
    void deletePreset();
    // A Save or Delete Preset failure, shown until the next success or a Preset or Preset Name edit.
    void presetWarning(const std::string& text);
    void clearPresetWarning();
    std::string selectedPresetId() const;
    void selectPresetId(const std::string& id);
    // The preset with menu id @p id, or null for Custom or an unknown id.
    const GeoMaskPreset* findPreset(const std::string& id) const;

    GeoGroupKnobs _group;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _offset;
    KnobChoiceWPtr _preset;
    KnobStringWPtr _presetName;
    KnobButtonWPtr _savePreset;
    KnobButtonWPtr _deletePreset;
    KnobButtonWPtr _reloadPresets;
    NativeKnobRepeat _noises;
    GeoMaskOutputKnobs _output;
    GeoMaskDisplayState _display;
    std::vector<GeoMaskPreset> _userPresets;
    // Which preset problem the node's warning shows, so clearing one leaves the other.
    enum PresetMessageEnum {
        ePresetMessageNone = 0,
        ePresetMessageRead,
        ePresetMessageAction,
    };
    PresetMessageEnum _presetMessage;
    // The preset the layers came from, for the undo record of the next preset load.
    std::string _lastPresetId;
    // Set while the node itself edits the layers or the menu, which must not select Custom.
    bool _editingPreset;
    bool _loading;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskBuilder_h
