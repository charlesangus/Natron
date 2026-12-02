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

#ifndef Engine_Nodes_Geometry_USDToGeo_h
#define Engine_Nodes_Geometry_USDToGeo_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

#define PLUGINID_NATRON_USDTOGEO "USDToGeo"
#define kUSDToGeoParamPrimPattern "primPattern"
#define kUSDToGeoParamUnpack "unpack"
#define kUSDToGeoParamFlattenTransforms "flattenTransforms"
#define kUSDToGeoParamPathAttribute "pathAttribute"
#define kUSDToGeoParamNameAttribute "nameAttribute"
#define kUSDToGeoParamTraversal "traversal"
#define kUSDToGeoParamPurpose "purpose"
#define kUSDToGeoParamExcludeInactivePrimitives "excludeInactivePrimitives"
#define kUSDToGeoParamImportPointInstances "importPointInstances"
#define kUSDToGeoParamTimeSample "timeSample"
#define kUSDToGeoParamImportFrame "importFrame"
#define kUSDToGeoParamPivotLocation "pivotLocation"
#define kUSDToGeoParamImportPrimvars "importPrimvars"
#define kUSDToGeoParamImportInheritedPrimvars "importInheritedPrimvars"
#define kUSDToGeoParamImportAttributes "importAttributes"
#define kUSDToGeoParamNonTransformingPrimvars "nonTransformingPrimvars"
#define kUSDToGeoParamWriteUsdXform "writeUsdXform"
#define kUSDToGeoParamApplyInverseUsdTransform "applyInverseUsdTransform"
#define kUSDToGeoParamTranslateStToUv "translateStToUv"
#define kUSDToGeoParamImportMaterialPath "importMaterialPath"
#define kUSDToGeoParamWriteSourcePath "writeSourcePath"
#define kUSDToGeoParamReadInstanceProxies "readInstanceProxies"
#define kUSDToGeoParamPromoteConstants "promoteConstants"

NATRON_NAMESPACE_ENTER

/** @brief Where the constant primvars and attributes of the prims read go. */
enum USDToGeoPromoteConstantsEnum {
    // The detail when every prim read holds the same value, else each prim's primitives.
    eUSDToGeoPromoteConstantsPrimitiveIfDifferent = 0,
    eUSDToGeoPromoteConstantsPrimitive,
    eUSDToGeoPromoteConstantsPoint,
    eUSDToGeoPromoteConstantsVertex,
    eUSDToGeoPromoteConstantsDetail,
};

/** @brief Which prims at or below each matched prim become geometry. */
enum USDToGeoTraversalEnum {
    eUSDToGeoTraversalNone = 0,
    // The outermost prims of kind component.
    eUSDToGeoTraversalComponents,
    // The outermost gprims, and point instancers.
    eUSDToGeoTraversalGprims,
    // The outermost prims of kind group, assemblies included.
    eUSDToGeoTraversalGroups,
};

enum USDToGeoTimeSampleEnum {
    eUSDToGeoTimeSampleAnimated = 0,
    eUSDToGeoTimeSampleStatic,
};

/** @brief Where a packed primitive's point goes. */
enum USDToGeoPivotLocationEnum {
    eUSDToGeoPivotLocationCentroid = 0,
    eUSDToGeoPivotLocationOrigin,
};

/**
 * @brief Turns the prims a pattern matches in the input scene into geometry at the current frame.
 * Packed, each imageable prim becomes one packed USD primitive and no point array is read;
 * unpacked, meshes, points and curves become polygons, points and curves in one point pool.
 * The controls follow a USD import: which prims (traversal, purpose, activation, point instances),
 * at which time, and what an unpacked prim carries besides its points (primvars, custom
 * attributes, its world transform and its bound material).
 **/
class USDToGeo
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDTOGEO,
        .label = "USDToGeo",
        .description = "Turn the prims a pattern matches in a scene into geometry. By default each prim becomes one "
                       "packed primitive carrying its path, transforms and bounds, so moving prims stays cheap; "
                       "Unpack reads meshes, points and curves as editable geometry. Each primitive's path "
                       "attribute names the prim it came from.",
        .grouping = PLUGIN_GROUP_GEOMETRY,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .primPathKnob = kUSDToGeoParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDToGeo(node);
    }

    explicit USDToGeo(NodePtr node);

    virtual ~USDToGeo();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isOutputTimeInvariantWhateverInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateEnabled();
    bool isStatic() const;
    void setFrameVarying(U64 hash,
                         bool varying);

    PrimSelector _primPattern;
    KnobBoolWPtr _unpack;
    KnobBoolWPtr _flatten;
    KnobStringWPtr _pathAttribute;
    KnobStringWPtr _nameAttribute;
    KnobChoiceWPtr _traversal;
    KnobStringWPtr _purpose;
    KnobBoolWPtr _excludeInactive;
    KnobBoolWPtr _importPointInstances;
    KnobChoiceWPtr _timeSample;
    KnobDoubleWPtr _importFrame;
    KnobChoiceWPtr _pivotLocation;
    KnobStringWPtr _importPrimvars;
    KnobBoolWPtr _importInheritedPrimvars;
    KnobStringWPtr _importAttributes;
    KnobStringWPtr _nonTransformingPrimvars;
    KnobBoolWPtr _writeUsdXform;
    KnobBoolWPtr _applyInverseUsdTransform;
    KnobBoolWPtr _translateStToUv;
    KnobBoolWPtr _importMaterialPath;
    KnobBoolWPtr _writeSourcePath;
    KnobBoolWPtr _readInstanceProxies;
    KnobChoiceWPtr _promoteConstants;

    // Whether the geometry read at the node hash _varyingHash may differ between frames, learnt
    // by a render: metadata cannot compose the input scene to ask.
    std::mutex _varyingMutex;
    U64 _varyingHash = 0;
    bool _varyingKnown = false;
    bool _varying = true;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_USDToGeo_h
