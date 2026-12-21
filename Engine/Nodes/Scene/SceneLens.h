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

#ifndef Engine_Nodes_Scene_SceneLens_h
#define Engine_Nodes_Scene_SceneLens_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"

#define kSceneLensTypeName "NatronLens"
#define kSceneLensRelationship "natron:lenses"
#define kSceneLensAttrModel "model"
#define kSceneLensAttrParametersPrefix "parameters:"
#define kSceneLensAttrUseCameraIntrinsics "useCameraIntrinsics"
#define kSceneLensAttrReferenceSize "referenceSize"
#define kSceneLensAttrPixelAspectRatio "pixelAspectRatio"
#define kSceneLensAttrMapType "mapType"
#define kSceneLensAttrUndistortMap "undistortMap"
#define kSceneLensAttrRedistortMap "redistortMap"
#define kSceneLensAttrIDistortScale "idistortScale"
#define kSceneLensModelNone "none"
#define kSceneLensMapTypeSTMap "stmap"
#define kSceneLensMapTypeIDistort "idistort"

// Menu ids of the Default and None entries. A prim name holds no ':', so no lens name equals them.
#define kSceneLensChoiceDefault ":default"
#define kSceneLensChoiceNone ":none"

NATRON_NAMESPACE_ENTER

/**
 * @brief A camera's lens distortion, read from the NatronLens prims of a composed stage. Nothing
 * here touches knobs or Qt, so a render thread may call any of it; the caller fills its Lens menu
 * on the main thread from menuEntries().
 *
 * Lookup: when the camera authors natron:lenses, its candidates are the targets that are
 * NatronLens prims, in target order; otherwise they are the camera's NatronLens children, in
 * namespace order. Default is the first candidate.
 **/
namespace SceneLens {
struct LensChoice {
    enum Kind {
        eKindDefault = 0,
        eKindNone,
        eKindNamed
    };

    Kind kind = eKindDefault;
    // The lens prim's name, for eKindNamed.
    std::string name;
};

struct MenuEntry {
    LensChoice choice;
    // kSceneLensChoiceDefault, kSceneLensChoiceNone, or the lens prim's name.
    std::string id;
    std::string label;
};

/// The choice a menu id names; an id that is neither special id is a lens name.
LensChoice choiceFromId(const std::string& id);

std::string choiceId(const LensChoice& choice);

/// True when the prim is a NatronLens.
bool isLens(const PXR_NS::UsdPrim& prim);

/// The camera's lenses by the lookup rule. An invalid prim has none.
std::vector<PXR_NS::UsdPrim> candidates(const PXR_NS::UsdPrim& camera);

/// The lens paths Append keeps first: the authored natron:lenses targets, or, when it authors
/// none, the paths of candidates() so child lenses stay ahead of the one added.
std::vector<PXR_NS::SdfPath> appendBaseTargets(const PXR_NS::UsdPrim& camera);

/**
 * @brief Default, None, then each candidate's name, once: a name two candidates share selects
 * the first. Only Default and None when the camera is not on the stage.
 **/
std::vector<MenuEntry> menuEntries(const PXR_NS::UsdStageRefPtr& stage,
                                   const PXR_NS::SdfPath& camera);

/// How a lens's maps hold positions.
enum MapType {
    // Red and green hold positions normalised over the reference format.
    eMapTypeSTMap = 0,
    // Red and green hold displacements from the pixel's centre in reference pixels, times idistortScale.
    eMapTypeIDistort
};

/// The schema token of type.
const char* mapTypeToken(MapType type);

/// False, leaving *type untouched, for a token that names no map type.
bool mapTypeFromToken(const std::string& token, MapType* type) WARN_UNUSED_RETURN;

/// A lens read at one time.
struct LensSample {
    // True when the lens has a model to apply. False for None, no lens, a lens that is gone, or a
    // model of "none"; a lens with the model "none" may still have maps (hasMap()).
    bool active = false;
    PXR_NS::SdfPath lens;
    LensModels::ModelType model = LensModels::eModelNuke;
    // Per LensModelParams::Param, both dimensions; a one-dimensional parameter repeats its value.
    std::array<std::array<double, 2>, LensModelParams::eParamCount> params {};
    bool useCameraIntrinsics = false;
    // The pixels of the camera's full aperture; 0 when unauthored, which skips the aspect check.
    int referenceWidth = 0;
    int referenceHeight = 0;
    double pixelAspectRatio = 1.;
    // The maps' asset paths at the time read, empty when unauthored: a natron:// URI as authored,
    // a file as the stage resolves it, or as authored when it does not resolve, so a missing file
    // fails where the map is loaded. Assets are not interpolated: a time between two samples
    // reads the earlier one. When active is true too, consumers use the model.
    std::string undistortMap;
    std::string redistortMap;
    MapType mapType = eMapTypeSTMap;
    double idistortScale = 1.;

    bool hasMap() const
    {
        return !undistortMap.empty() || !redistortMap.empty();
    }
};

/**
 * @brief The lens @p choice picks for the camera at @p camera, read at @p time. Returns false,
 * with *error set, when the camera is not a UsdGeomCamera, the lens's model token is unknown, or
 * the lens has a map and its mapType token is unknown or its idistortScale is not finite.
 * A dangling first target under Default, or a named lens that is gone, leaves the sample
 * inactive with *warning set. A reference size whose aspect (width x pixelAspectRatio over
 * height) is off the aperture's by more than 0.1% sets *warning too: the lens then fits the
 * aperture horizontally, its reference width spanning the aperture's width, which consumers
 * also do when the aspects agree.
 **/
bool resolve(const PXR_NS::UsdStageRefPtr& stage,
             const PXR_NS::SdfPath& camera,
             const LensChoice& choice,
             PXR_NS::UsdTimeCode time,
             LensSample* sample,
             std::string* warning,
             std::string* error) WARN_UNUSED_RETURN;

/// One value per LensModelParams::Param and dimension, as LensSample::params holds them.
using ParamValues = std::array<std::array<double, 2>, LensModelParams::eParamCount>;

/**
 * @brief The parameters buildModel() builds an active sample's model from over @p frame. With
 * useCameraIntrinsics, a 3DE model takes its focal length, filmback, lens-centre offset and
 * focus distance from @p camera at @p time, in the stage's metersPerUnit; when the reference
 * aspect is off the aperture's, the filmback height follows the reference aspect, so the lens
 * fits the aperture horizontally as resolve() warns. With a reference size, the pixel-unit
 * PanoTools parameters (d, e, g, t) are rescaled from the reference size's pixels to the
 * frame's, the frame fitting the reference horizontally: x scales by the width ratio, y by the
 * width ratio times the ratio of the pixel aspect ratios. Returns false, with *error set, when
 * the sample is inactive or the camera is needed but invalid.
 **/
bool modelParams(const LensSample& sample,
                 const PXR_NS::UsdGeomCamera& camera,
                 PXR_NS::UsdTimeCode time,
                 const LensModels::Frame& frame,
                 ParamValues* params,
                 std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief The model of an active sample over @p frame, through LensModelParams::buildModel, from
 * modelParams(), which it also stores in @p params when that is not null. Returns false, with
 * *error set, when modelParams() does or the model is not valid.
 **/
bool buildModel(const LensSample& sample,
                const PXR_NS::UsdGeomCamera& camera,
                PXR_NS::UsdTimeCode time,
                const LensModels::Frame& frame,
                LensModels::Model* model,
                std::string* error,
                ParamValues* params = nullptr) WARN_UNUSED_RETURN;

/// A rectangle in the lens pixels of a LensModels::Frame: x is not scaled by the pixel aspect.
struct Bounds {
    double x1 = 0.;
    double y1 = 0.;
    double x2 = 0.;
    double y2 = 0.;
};

/**
 * @brief The rectangle enclosing the undistorted positions of every pixel-edge sample along the
 * border of @p format, in the same pixel space as @p format. The size is not capped. Returns
 * false, with *error set, when the format is empty or a sample has no finite undistorted position.
 **/
bool undistortedBounds(const LensModels::Model& model,
                       const LensModels::Frame& format,
                       Bounds* bounds,
                       std::string* error) WARN_UNUSED_RETURN;

/// One lens parameter's values. Empty values leave the parameter unauthored, so the schema
/// fallback applies; empty times author values[0] as the default; otherwise times and values
/// pair up as time samples. A one-dimensional parameter reads value[0] only.
struct ParamKeys {
    std::vector<double> times;
    std::vector<std::array<double, 2>> values;
};

/// One map attribute's asset paths. Empty paths leave the map unauthored; empty times author
/// paths[0] as the default; otherwise times and paths pair up as time samples.
struct MapKeys {
    std::vector<double> times;
    std::vector<std::string> paths;
};

/// What authorLens writes. Parameters the model does not use are ignored.
struct LensValues {
    // False authors the model "none" and no parameters, for a lens that only has maps.
    bool hasModel = true;
    LensModels::ModelType model = LensModels::eModelNuke;
    std::array<ParamKeys, LensModelParams::eParamCount> params;
    bool useCameraIntrinsics = false;
    // 0 by 0 is the schema's unauthored size, which skips the aspect check.
    int referenceWidth = 0;
    int referenceHeight = 0;
    double pixelAspectRatio = 1.;
    // mapType and idistortScale are authored only with a map.
    MapType mapType = eMapTypeSTMap;
    MapKeys undistortMap;
    MapKeys redistortMap;
    double idistortScale = 1.;
};

enum AddMode {
    // Adds the lens to natron:lenses unless it is a target already; existing targets stay first.
    eAddModeAppend = 0,
    // Makes the lens the only target of natron:lenses.
    eAddModeReplace
};

/**
 * @brief Defines <camera>/<name> as a NatronLens and writes the model, the uniforms, the
 * parameters @p values.model uses and the maps, into the stage's edit target. A lens already at
 * that path is rewritten: the attributes it authors in the edit target are cleared first.
 * Returns false, with *error set, when the camera is not a UsdGeomCamera, @p name is no prim
 * name, the path holds another type, or @p values is not valid.
 **/
bool authorLens(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::SdfPath& camera,
                const std::string& name,
                const LensValues& values,
                AddMode mode,
                std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief authorLens() for a stage that may lack the camera, such as one holding only a node's
 * layer over an input scene: the camera is authored as an over when the stage has no prim there,
 * and natron:lenses is set to @p existingTargets (the camera's composed targets, which Append
 * keeps first; Replace ignores them) plus the lens. The lens is checked against what this stage
 * holds only, so a caller authoring over an input checks the input for another type at the lens
 * path. Returns false, with *error set, when the stage is null, @p camera is no prim path, or as
 * authorLens() does for the name, the lens path and @p values.
 **/
bool authorLensOver(const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& camera,
                    const std::string& name,
                    const LensValues& values,
                    AddMode mode,
                    const std::vector<PXR_NS::SdfPath>& existingTargets,
                    std::string* error) WARN_UNUSED_RETURN;
} // namespace SceneLens

namespace SceneLensSource {
struct Resolved;

/**
 * @brief The lens of the camera at cameraPath (the stage's first camera when empty) by the
 * menu id lensId, on a stage already composed, at time: built over format as fitMode
 * (HydraRender::FitModeEnum) conforms the camera's aperture to it, or over format itself when
 * fitMode is negative. resolveScene() is this on the stage a scene composes.
 **/
void resolveOnStage(const PXR_NS::UsdStageRefPtr& stage,
                    const std::string& cameraPath,
                    const std::string& lensId,
                    PXR_NS::UsdTimeCode time,
                    const LensModels::Frame& format,
                    int fitMode,
                    Resolved* resolved);
} // namespace SceneLensSource

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLens_h
