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

#ifndef Engine_Nodes_Transform_LensModelParams_h
#define Engine_Nodes_Transform_LensModelParams_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>

#include "Engine/Nodes/Transform/LensModels.h"

// Nuke
#define kLensDistortionParamK1 "k1"
#define kLensDistortionParamK2 "k2"
#define kLensDistortionParamCenter "center"
#define kLensDistortionParamSqueeze "anamorphicSqueeze"
#define kLensDistortionParamAsymmetric "asymmetricDistortion"

// PFBarrel
#define kLensDistortionParamPFFile "pfFile"
#define kLensDistortionParamPFC3 "pfC3"
#define kLensDistortionParamPFC5 "pfC5"
#define kLensDistortionParamPFP "pfP"
#define kLensDistortionParamPFSqueeze "pfSqueeze"

// The 3DE4 camera, shared by every 3DE model.
#define kLensDistortionParam3DEFovXA "tde4_field_of_view_xa_unit"
#define kLensDistortionParam3DEFovYA "tde4_field_of_view_ya_unit"
#define kLensDistortionParam3DEFovXB "tde4_field_of_view_xb_unit"
#define kLensDistortionParam3DEFovYB "tde4_field_of_view_yb_unit"
#define kLensDistortionParam3DEFocalLength "tde4_focal_length_cm"
#define kLensDistortionParam3DEFocusDistance "tde4_custom_focus_distance_cm"
#define kLensDistortionParam3DEFilmbackWidth "tde4_filmback_width_cm"
#define kLensDistortionParam3DEFilmbackHeight "tde4_filmback_height_cm"
#define kLensDistortionParam3DELensCenterOffsetX "tde4_lens_center_offset_x_cm"
#define kLensDistortionParam3DELensCenterOffsetY "tde4_lens_center_offset_y_cm"
#define kLensDistortionParam3DEPixelAspect "tde4_pixel_aspect"

// 3DE Classic
#define kLensDistortionParam3DEDistortion "tde4_Distortion"
#define kLensDistortionParam3DEAnamorphicSqueeze "tde4_Anamorphic_Squeeze"
#define kLensDistortionParam3DECurvatureX "tde4_Curvature_X"
#define kLensDistortionParam3DECurvatureY "tde4_Curvature_Y"
#define kLensDistortionParam3DEQuarticDistortion "tde4_Quartic_Distortion"

// 3DE4 Radial Standard Degree 4 and Radial Fisheye Degree 8
#define kLensDistortionParam3DEDistortionDegree2 "tde4_Distortion_Degree_2"
#define kLensDistortionParam3DEUDegree2 "tde4_U_Degree_2"
#define kLensDistortionParam3DEVDegree2 "tde4_V_Degree_2"
#define kLensDistortionParam3DEQuarticDistortionDegree4 "tde4_Quartic_Distortion_Degree_4"
#define kLensDistortionParam3DEUDegree4 "tde4_U_Degree_4"
#define kLensDistortionParam3DEVDegree4 "tde4_V_Degree_4"
#define kLensDistortionParam3DEPhiCylindricDirection "tde4_Phi_Cylindric_Direction"
#define kLensDistortionParam3DEBCylindricBending "tde4_B_Cylindric_Bending"
#define kLensDistortionParam3DEDegree6 "tde4_Degree_6"
#define kLensDistortionParam3DEDegree8 "tde4_Degree_8"

// 3DE4 Anamorphic Degree 6 and Anamorphic Standard Degree 4
#define kLensDistortionParam3DECx02 "tde4_Cx02_Degree_2"
#define kLensDistortionParam3DECy02 "tde4_Cy02_Degree_2"
#define kLensDistortionParam3DECx22 "tde4_Cx22_Degree_2"
#define kLensDistortionParam3DECy22 "tde4_Cy22_Degree_2"
#define kLensDistortionParam3DECx04 "tde4_Cx04_Degree_4"
#define kLensDistortionParam3DECy04 "tde4_Cy04_Degree_4"
#define kLensDistortionParam3DECx24 "tde4_Cx24_Degree_4"
#define kLensDistortionParam3DECy24 "tde4_Cy24_Degree_4"
#define kLensDistortionParam3DECx44 "tde4_Cx44_Degree_4"
#define kLensDistortionParam3DECy44 "tde4_Cy44_Degree_4"
#define kLensDistortionParam3DELensRotation "tde4_Lens_Rotation"
#define kLensDistortionParam3DESqueezeX "tde4_Squeeze_X"
#define kLensDistortionParam3DESqueezeY "tde4_Squeeze_Y"
#define kLensDistortionParam3DECx06 "tde4_Cx06_Degree_6"
#define kLensDistortionParam3DECy06 "tde4_Cy06_Degree_6"
#define kLensDistortionParam3DECx26 "tde4_Cx26_Degree_6"
#define kLensDistortionParam3DECy26 "tde4_Cy26_Degree_6"
#define kLensDistortionParam3DECx46 "tde4_Cx46_Degree_6"
#define kLensDistortionParam3DECy46 "tde4_Cy46_Degree_6"
#define kLensDistortionParam3DECx66 "tde4_Cx66_Degree_6"
#define kLensDistortionParam3DECy66 "tde4_Cy66_Degree_6"

// PanoTools
#define kLensDistortionParamPanoToolsA "pt_a"
#define kLensDistortionParamPanoToolsB "pt_b"
#define kLensDistortionParamPanoToolsC "pt_c"
#define kLensDistortionParamPanoToolsD "pt_d"
#define kLensDistortionParamPanoToolsE "pt_e"
#define kLensDistortionParamPanoToolsG "pt_g"
#define kLensDistortionParamPanoToolsT "pt_t"

// Option IDs of the model choice, in LensModels::ModelType order.
#define kLensDistortionModelNuke "nuke"
#define kLensDistortionModelPFBarrel "pfbarrel"
#define kLensDistortionModel3DEClassic "3declassic"
#define kLensDistortionModel3DEAnamorphic6 "3deanamorphic6"
#define kLensDistortionModel3DEFisheye8 "3defisheye8"
#define kLensDistortionModel3DEStandard "3deradial4"
#define kLensDistortionModel3DEAnamorphic4 "3deanamorphic4"
#define kLensDistortionModelPanoTools "panotools"

NATRON_NAMESPACE_ENTER

/**
 * @brief The knob table of the lens models, shared by every node that exposes them. It is Engine-free:
 * a node builds its knobs from paramDefs() and gets a LensModels::Model from buildModel() by
 * handing it a function that reads the knob values.
 **/
namespace LensModelParams {
enum Param {
    eParamK1 = 0,
    eParamK2,
    eParamCenter,
    eParamSqueeze,
    eParamAsymmetric,
    eParamPFC3,
    eParamPFC5,
    eParamPFP,
    eParamPFSqueeze,
    eParam3DEFovXA,
    eParam3DEFovYA,
    eParam3DEFovXB,
    eParam3DEFovYB,
    eParam3DEFocalLength,
    eParam3DEFocusDistance,
    eParam3DEFilmbackWidth,
    eParam3DEFilmbackHeight,
    eParam3DELensCenterOffsetX,
    eParam3DELensCenterOffsetY,
    eParam3DEPixelAspect,
    eParam3DEDistortion,
    eParam3DEAnamorphicSqueeze,
    eParam3DECurvatureX,
    eParam3DECurvatureY,
    eParam3DEQuarticDistortion,
    eParam3DEDistortionDegree2,
    eParam3DEUDegree2,
    eParam3DEVDegree2,
    eParam3DEQuarticDistortionDegree4,
    eParam3DEUDegree4,
    eParam3DEVDegree4,
    eParam3DEPhiCylindricDirection,
    eParam3DEBCylindricBending,
    eParam3DECx02,
    eParam3DECy02,
    eParam3DECx22,
    eParam3DECy22,
    eParam3DECx04,
    eParam3DECy04,
    eParam3DECx24,
    eParam3DECy24,
    eParam3DECx44,
    eParam3DECy44,
    eParam3DECx06,
    eParam3DECy06,
    eParam3DECx26,
    eParam3DECy26,
    eParam3DECx46,
    eParam3DECy46,
    eParam3DECx66,
    eParam3DECy66,
    eParam3DELensRotation,
    eParam3DESqueezeX,
    eParam3DESqueezeY,
    eParam3DEDegree6,
    eParam3DEDegree8,
    eParamPanoToolsA,
    eParamPanoToolsB,
    eParamPanoToolsC,
    eParamPanoToolsD,
    eParamPanoToolsE,
    eParamPanoToolsG,
    eParamPanoToolsT,
    eParamCount
};

/// Which models a knob belongs to, one bit per LensModels::ModelType.
constexpr unsigned
modelBit(LensModels::ModelType type)
{
    return 1u << (unsigned)type;
}

constexpr unsigned kNuke = modelBit(LensModels::eModelNuke);
constexpr unsigned kPFBarrel = modelBit(LensModels::eModelPFBarrel);
constexpr unsigned kClassic = modelBit(LensModels::eModel3DEClassic);
constexpr unsigned kAnamorphic6 = modelBit(LensModels::eModel3DEAnamorphic6);
constexpr unsigned kFisheye8 = modelBit(LensModels::eModel3DEFisheye8);
constexpr unsigned kStandard = modelBit(LensModels::eModel3DEStandard);
constexpr unsigned kAnamorphic4 = modelBit(LensModels::eModel3DEAnamorphic4);
constexpr unsigned kPanoTools = modelBit(LensModels::eModelPanoTools);
constexpr unsigned k3DE = kClassic | kAnamorphic6 | kFisheye8 | kStandard | kAnamorphic4;
constexpr unsigned kAnamorphic = kAnamorphic4 | kAnamorphic6;

/// The number of entries of LensModels::ModelType.
constexpr int kModelCount = 8;

struct ParamDef {
    Param param;
    const char* name;
    const char* label;
    const char* hint;
    int dimensions;
    double defaultValue[2];
    double displayMin;
    double displayMax;
    unsigned models;
};

/// One value per Param and dimension.
using ParamValues = std::array<std::array<double, 2>, eParamCount>;

/// One definition per Param, indexed by it.
const std::array<ParamDef, eParamCount>& paramDefs();

const ParamDef& paramDef(Param param);

/// The models a knob belongs to, as modelBit() flags; 0 for a value outside Param.
unsigned paramModels(int param);

/// True when `param` is a knob of `type`.
bool paramUsedBy(Param param, LensModels::ModelType type);

/// An entry of the model choice: its option id, label and untranslated hint.
struct ModelOption {
    LensModels::ModelType type;
    const char* id;
    const char* label;
    const char* hint;
};

/// The options of the model choice, indexed by LensModels::ModelType.
const std::array<ModelOption, kModelCount>& modelOptions();

/// The option id of a model, the kLensDistortionModel* strings; null for a value outside ModelType.
const char* modelToken(LensModels::ModelType type);

/// False, with *type untouched, when `token` is no option id.
bool modelFromToken(const std::string& token, LensModels::ModelType* type);

/// Reads the value of a Param at a dimension.
typedef std::function<double(Param, int)> ParamValueFn;

/// The model `type` gives over `frame` with the values `value` returns. A type outside
/// LensModels::ModelType builds the Radial model.
LensModels::Model buildModel(LensModels::ModelType type, const LensModels::Frame& frame, const ParamValueFn& value);
} // namespace LensModelParams

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_LensModelParams_h
