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

#include "LensModelParams.h"

#include "Engine/Nodes/Transform/LensModels3DE.h"

#include <algorithm>

NATRON_NAMESPACE_ENTER

namespace LensModelParams {
namespace {

    const std::array<ParamDef, eParamCount> kParamDefs = { {
        { eParamK1, kLensDistortionParamK1, "K1", "Radial model: First radial distortion coefficient (coefficient for r^2).", 1, { 0., 0. }, -0.3, 0.3, kNuke },
        { eParamK2, kLensDistortionParamK2, "K2", "Radial model: Second radial distortion coefficient (coefficient for r^4).", 1, { 0., 0. }, -0.1, 0.1, kNuke },
        { eParamCenter, kLensDistortionParamCenter, "Center", "Radial model: Offset of the distortion center from the image center.", 2, { 0., 0. }, -1., 1., kNuke },
        { eParamSqueeze, kLensDistortionParamSqueeze, "Anamorphic Squeeze", "Radial model: Anamorphic squeeze (only for anamorphic lens). Values below 0.001 count as 0.001.", 1, { 1., 1. }, 0., 1., kNuke },
        { eParamAsymmetric, kLensDistortionParamAsymmetric, "Asymmetric Distortion", "Radial model: Asymmetric distortion (only for anamorphic lens).", 2, { 0., 0. }, -0.5, 0.5, kNuke },
        { eParamPFC3, kLensDistortionParamPFC3, "C3", "PFBarrel: Low order radial distortion coefficient.", 1, { 0., 0. }, -0.5, 0.5, kPFBarrel },
        { eParamPFC5, kLensDistortionParamPFC5, "C5", "PFBarrel: High order radial distortion coefficient.", 1, { 0., 0. }, -0.5, 0.5, kPFBarrel },
        { eParamPFP, kLensDistortionParamPFP, "Center", "PFBarrel: The distortion center of the lens (specified as a factor rather than a pixel value).", 2, { 0.5, 0.5 }, 0., 1., kPFBarrel },
        { eParamPFSqueeze, kLensDistortionParamPFSqueeze, "Squeeze", "PFBarrel: Anamorphic squeeze (only for anamorphic lens).", 1, { 1., 1. }, 0.1, 3., kPFBarrel },
        { eParam3DEFovXA, kLensDistortionParam3DEFovXA, "fov left [unit coord]", "3DE4: Field of view.", 1, { 0., 0. }, 0., 1., k3DE },
        { eParam3DEFovYA, kLensDistortionParam3DEFovYA, "fov bottom [unit coord]", "3DE4: Field of view.", 1, { 0., 0. }, 0., 1., k3DE },
        { eParam3DEFovXB, kLensDistortionParam3DEFovXB, "fov right [unit coord]", "3DE4: Field of view.", 1, { 1., 1. }, 0., 1., k3DE },
        { eParam3DEFovYB, kLensDistortionParam3DEFovYB, "fov top [unit coord]", "3DE4: Field of view.", 1, { 1., 1. }, 0., 1., k3DE },
        { eParam3DEFocalLength, kLensDistortionParam3DEFocalLength, "tde4 focal length [cm]", "3DE4: Focal length.", 1, { 1., 1. }, 0.5, 50., k3DE },
        { eParam3DEFocusDistance, kLensDistortionParam3DEFocusDistance, "tde4 focus distance [cm]", "3DE4: Focus distance.", 1, { 100., 100. }, 10., 1000., k3DE },
        { eParam3DEFilmbackWidth, kLensDistortionParam3DEFilmbackWidth, "tde4 filmback width [cm]", "3DE4: Filmback width.", 1, { 0.8, 0.8 }, 0.1, 10., k3DE },
        { eParam3DEFilmbackHeight, kLensDistortionParam3DEFilmbackHeight, "tde4 filmback height [cm]", "3DE4: Filmback height.", 1, { 0.6, 0.6 }, 0.1, 10., k3DE },
        { eParam3DELensCenterOffsetX, kLensDistortionParam3DELensCenterOffsetX, "tde4 lens center offset x [cm]", "3DE4: Lens center horizontal offset.", 1, { 0., 0. }, -5., 5., k3DE },
        { eParam3DELensCenterOffsetY, kLensDistortionParam3DELensCenterOffsetY, "tde4 lens center offset y [cm]", "3DE4: Lens center vertical offset.", 1, { 0., 0. }, -5., 5., k3DE },
        { eParam3DEPixelAspect, kLensDistortionParam3DEPixelAspect, "tde4 pixel aspect", "3DE4: Pixel aspect ratio.", 1, { 1., 1. }, 0.25, 4., k3DE },
        { eParam3DEDistortion, kLensDistortionParam3DEDistortion, "Distortion", "3DE Classic: Distortion.", 1, { 0., 0. }, -0.5, 0.5, kClassic },
        { eParam3DEAnamorphicSqueeze, kLensDistortionParam3DEAnamorphicSqueeze, "Anamorphic Squeeze", "3DE Classic: Anamorphic Squeeze.", 1, { 1., 1. }, 0.25, 4., kClassic },
        { eParam3DECurvatureX, kLensDistortionParam3DECurvatureX, "Curvature X", "3DE Classic: Curvature X.", 1, { 0., 0. }, -0.5, 0.5, kClassic },
        { eParam3DECurvatureY, kLensDistortionParam3DECurvatureY, "Curvature Y", "3DE Classic: Curvature Y.", 1, { 0., 0. }, -0.5, 0.5, kClassic },
        { eParam3DEQuarticDistortion, kLensDistortionParam3DEQuarticDistortion, "Quartic Distortion", "3DE Classic: Quartic Distortion.", 1, { 0., 0. }, -0.5, 0.5, kClassic },
        { eParam3DEDistortionDegree2, kLensDistortionParam3DEDistortionDegree2, "Distortion - Degree 2", "3DE Standard and Fisheye: Distortion.", 1, { 0., 0. }, -0.5, 0.5, kStandard | kFisheye8 },
        { eParam3DEUDegree2, kLensDistortionParam3DEUDegree2, "U - Degree 2", "3DE Standard: U - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kStandard },
        { eParam3DEVDegree2, kLensDistortionParam3DEVDegree2, "V - Degree 2", "3DE Standard: V - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kStandard },
        { eParam3DEQuarticDistortionDegree4, kLensDistortionParam3DEQuarticDistortionDegree4, "Quartic Distortion - Degree 4", "3DE Standard and Fisheye: Quartic Distortion - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kStandard | kFisheye8 },
        { eParam3DEUDegree4, kLensDistortionParam3DEUDegree4, "U - Degree 4", "3DE Standard: U - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kStandard },
        { eParam3DEVDegree4, kLensDistortionParam3DEVDegree4, "V - Degree 4", "3DE Standard: V - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kStandard },
        { eParam3DEPhiCylindricDirection, kLensDistortionParam3DEPhiCylindricDirection, "Phi - Cylindric Direction", "3DE Standard: Phi - Cylindric Direction.", 1, { 0., 0. }, -90., 90., kStandard },
        { eParam3DEBCylindricBending, kLensDistortionParam3DEBCylindricBending, "B - Cylindric Bending", "3DE Standard: B - Cylindric Bending.", 1, { 0., 0. }, -0.1, 0.1, kStandard },
        { eParam3DECx02, kLensDistortionParam3DECx02, "Cx02 - Degree 2", "3DE Anamorphic 4 and 6: Cx02 - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECy02, kLensDistortionParam3DECy02, "Cy02 - Degree 2", "3DE Anamorphic 4 and 6: Cy02 - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECx22, kLensDistortionParam3DECx22, "Cx22 - Degree 2", "3DE Anamorphic 4 and 6: Cx22 - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECy22, kLensDistortionParam3DECy22, "Cy22 - Degree 2", "3DE Anamorphic 4 and 6: Cy22 - Degree 2.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECx04, kLensDistortionParam3DECx04, "Cx04 - Degree 4", "3DE Anamorphic 4 and 6: Cx04 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECy04, kLensDistortionParam3DECy04, "Cy04 - Degree 4", "3DE Anamorphic 4 and 6: Cy04 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECx24, kLensDistortionParam3DECx24, "Cx24 - Degree 4", "3DE Anamorphic 4 and 6: Cx24 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECy24, kLensDistortionParam3DECy24, "Cy24 - Degree 4", "3DE Anamorphic 4 and 6: Cy24 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECx44, kLensDistortionParam3DECx44, "Cx44 - Degree 4", "3DE Anamorphic 4 and 6: Cx44 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECy44, kLensDistortionParam3DECy44, "Cy44 - Degree 4", "3DE Anamorphic 4 and 6: Cy44 - Degree 4.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic },
        { eParam3DECx06, kLensDistortionParam3DECx06, "Cx06 - Degree 6", "3DE Anamorphic 6: Cx06 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECy06, kLensDistortionParam3DECy06, "Cy06 - Degree 6", "3DE Anamorphic 6: Cy06 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECx26, kLensDistortionParam3DECx26, "Cx26 - Degree 6", "3DE Anamorphic 6: Cx26 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECy26, kLensDistortionParam3DECy26, "Cy26 - Degree 6", "3DE Anamorphic 6: Cy26 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECx46, kLensDistortionParam3DECx46, "Cx46 - Degree 6", "3DE Anamorphic 6: Cx46 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECy46, kLensDistortionParam3DECy46, "Cy46 - Degree 6", "3DE Anamorphic 6: Cy46 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECx66, kLensDistortionParam3DECx66, "Cx66 - Degree 6", "3DE Anamorphic 6: Cx66 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DECy66, kLensDistortionParam3DECy66, "Cy66 - Degree 6", "3DE Anamorphic 6: Cy66 - Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kAnamorphic6 },
        { eParam3DELensRotation, kLensDistortionParam3DELensRotation, "Lens Rotation 4", "3DE Anamorphic 4: Lens Rotation 4.", 1, { 0., 0. }, -2., 2., kAnamorphic4 },
        { eParam3DESqueezeX, kLensDistortionParam3DESqueezeX, "Squeeze-X", "3DE Anamorphic 4: Squeeze-X.", 1, { 1., 1. }, 0.9, 1.1, kAnamorphic4 },
        { eParam3DESqueezeY, kLensDistortionParam3DESqueezeY, "Squeeze-Y", "3DE Anamorphic 4: Squeeze-Y.", 1, { 1., 1. }, 0.9, 1.1, kAnamorphic4 },
        { eParam3DEDegree6, kLensDistortionParam3DEDegree6, "Degree 6", "3DE Fisheye: Degree 6.", 1, { 0., 0. }, -0.5, 0.5, kFisheye8 },
        { eParam3DEDegree8, kLensDistortionParam3DEDegree8, "Degree 8", "3DE Fisheye: Degree 8.", 1, { 0., 0. }, -0.5, 0.5, kFisheye8 },
        { eParamPanoToolsA, kLensDistortionParamPanoToolsA, "a", "PanoTools: Radial lens distortion 3rd degree coefficient a.", 1, { 0., 0. }, -0.2, 0.2, kPanoTools },
        { eParamPanoToolsB, kLensDistortionParamPanoToolsB, "b", "PanoTools: Radial lens distortion 2nd degree coefficient b.", 1, { 0., 0. }, -0.2, 0.2, kPanoTools },
        { eParamPanoToolsC, kLensDistortionParamPanoToolsC, "c", "PanoTools: Radial lens distortion 1st degree coefficient c.", 1, { 0., 0. }, -0.2, 0.2, kPanoTools },
        { eParamPanoToolsD, kLensDistortionParamPanoToolsD, "d", "PanoTools: Horizontal lens shift (in pixels).", 1, { 0., 0. }, -1000., 1000., kPanoTools },
        { eParamPanoToolsE, kLensDistortionParamPanoToolsE, "e", "PanoTools: Vertical lens shift (in pixels).", 1, { 0., 0. }, -1000., 1000., kPanoTools },
        { eParamPanoToolsG, kLensDistortionParamPanoToolsG, "g", "PanoTools: Vertical lens shear (in pixels). Use to remove slight misalignment of the line scanner relative to the film transport.", 1, { 0., 0. }, -1000., 1000., kPanoTools },
        { eParamPanoToolsT, kLensDistortionParamPanoToolsT, "t", "PanoTools: Horizontal lens shear (in pixels).", 1, { 0., 0. }, -1000., 1000., kPanoTools },
    } };

    const std::array<ModelOption, kModelCount> kModelOptions = { {
        { LensModels::eModelNuke, kLensDistortionModelNuke, "Radial", "Two-coefficient radial model with an optional anamorphic squeeze and asymmetric term." },
        { LensModels::eModelPFBarrel, kLensDistortionModelPFBarrel, "PFBarrel", "The PFBarrel model used in PFTrack by PixelFarm." },
        { LensModels::eModel3DEClassic, kLensDistortionModel3DEClassic, "3DE Classic", "Degree-2 anamorphic and degree-4 radial mixed model, used in 3DEqualizer by Science-D-Visions. Works, but it is recommended to use 3DE4 Radial Standard Degree 4 or 3DE4 Anamorphic Standard Degree 4 instead." },
        { LensModels::eModel3DEAnamorphic6, kLensDistortionModel3DEAnamorphic6, "3DE4 Anamorphic Degree 6", "Degree-6 anamorphic model, used in 3DEqualizer by Science-D-Visions." },
        { LensModels::eModel3DEFisheye8, kLensDistortionModel3DEFisheye8, "3DE4 Radial Fisheye Degree 8", "Radial lens distortion model with equisolid-angle fisheye projection, used in 3DEqualizer by Science-D-Visions. Rays at 90 degrees or more from the axis have no image." },
        { LensModels::eModel3DEStandard, kLensDistortionModel3DEStandard, "3DE4 Radial Standard Degree 4", "Radial lens distortion model, a.k.a. radial decentered cylindric degree 4, which compensates for decentered lenses (and beam splitter artefacts in stereo rigs), used in 3DEqualizer by Science-D-Visions." },
        { LensModels::eModel3DEAnamorphic4, kLensDistortionModel3DEAnamorphic4, "3DE4 Anamorphic Standard Degree 4", "Degree-4 anamorphic model with anamorphic lens rotation, which handles 'human-touched' mounted anamorphic lenses, used in 3DEqualizer by Science-D-Visions." },
        { LensModels::eModelPanoTools, kLensDistortionModelPanoTools, "PanoTools", "The model used in PanoTools, PTGui, PTAssembler, Hugin. See http://wiki.panotools.org/Lens_correction_model" },
    } };

} // namespace

const std::array<ParamDef, eParamCount>&
paramDefs()
{
    return kParamDefs;
}

const ParamDef&
paramDef(Param param)
{
    return kParamDefs[param];
}

unsigned
paramModels(int param)
{
    for (const ParamDef& def : kParamDefs) {
        if ((int)def.param == param) {
            return def.models;
        }
    }

    return 0;
}

bool
paramUsedBy(Param param,
            LensModels::ModelType type)
{
    return (paramModels((int)param) & modelBit(type)) != 0;
}

const std::array<ModelOption, kModelCount>&
modelOptions()
{
    return kModelOptions;
}

const char*
modelToken(LensModels::ModelType type)
{
    return ((int)type >= 0 && (int)type < kModelCount) ? kModelOptions[(int)type].id : nullptr;
}

bool
modelFromToken(const std::string& token,
               LensModels::ModelType* type)
{
    for (int i = 0; i < kModelCount; ++i) {
        if (token == kModelOptions[i].id) {
            *type = (LensModels::ModelType)i;

            return true;
        }
    }

    return false;
}

LensModels::Model
buildModel(LensModels::ModelType type,
           const LensModels::Frame& frame,
           const ParamValueFn& valueFn)
{
    const auto value = [&](Param param, int dimension = 0) {
        return valueFn(param, dimension);
    };
    const auto camera = [&]() {
        LensModels::Camera3DE c;
        c.xa_fov_unit = value(eParam3DEFovXA);
        c.ya_fov_unit = value(eParam3DEFovYA);
        c.xb_fov_unit = value(eParam3DEFovXB);
        c.yb_fov_unit = value(eParam3DEFovYB);
        c.fl_cm = value(eParam3DEFocalLength);
        c.fd_cm = value(eParam3DEFocusDistance);
        c.w_fb_cm = value(eParam3DEFilmbackWidth);
        c.h_fb_cm = value(eParam3DEFilmbackHeight);
        c.x_lco_cm = value(eParam3DELensCenterOffsetX);
        c.y_lco_cm = value(eParam3DELensCenterOffsetY);
        c.pa = value(eParam3DEPixelAspect);

        return c;
    };

    switch (type) {
    case LensModels::eModelPFBarrel: {
        LensModels::PFBarrelParams p;
        p.c3 = value(eParamPFC3);
        p.c5 = value(eParamPFC5);
        p.centerX = value(eParamPFP, 0);
        p.centerY = value(eParamPFP, 1);
        p.squeeze = value(eParamPFSqueeze);

        return LensModels::makePFBarrel(frame, p);
    }
    case LensModels::eModel3DEClassic: {
        LensModels::Classic3DEParams p;
        p.ld = value(eParam3DEDistortion);
        p.sq = value(eParam3DEAnamorphicSqueeze);
        p.cx = value(eParam3DECurvatureX);
        p.cy = value(eParam3DECurvatureY);
        p.qu = value(eParam3DEQuarticDistortion);

        return LensModels::make3DEClassic(frame, camera(), p);
    }
    case LensModels::eModel3DEAnamorphic6: {
        LensModels::Anamorphic6Params p;
        p.cx02 = value(eParam3DECx02);
        p.cy02 = value(eParam3DECy02);
        p.cx22 = value(eParam3DECx22);
        p.cy22 = value(eParam3DECy22);
        p.cx04 = value(eParam3DECx04);
        p.cy04 = value(eParam3DECy04);
        p.cx24 = value(eParam3DECx24);
        p.cy24 = value(eParam3DECy24);
        p.cx44 = value(eParam3DECx44);
        p.cy44 = value(eParam3DECy44);
        p.cx06 = value(eParam3DECx06);
        p.cy06 = value(eParam3DECy06);
        p.cx26 = value(eParam3DECx26);
        p.cy26 = value(eParam3DECy26);
        p.cx46 = value(eParam3DECx46);
        p.cy46 = value(eParam3DECy46);
        p.cx66 = value(eParam3DECx66);
        p.cy66 = value(eParam3DECy66);

        return LensModels::make3DEAnamorphic6(frame, camera(), p);
    }
    case LensModels::eModel3DEFisheye8: {
        LensModels::Fisheye8Params p;
        p.c2 = value(eParam3DEDistortionDegree2);
        p.c4 = value(eParam3DEQuarticDistortionDegree4);
        p.c6 = value(eParam3DEDegree6);
        p.c8 = value(eParam3DEDegree8);

        return LensModels::make3DEFisheye8(frame, camera(), p);
    }
    case LensModels::eModel3DEStandard: {
        LensModels::Standard3DEParams p;
        p.c2 = value(eParam3DEDistortionDegree2);
        p.u1 = value(eParam3DEUDegree2);
        p.v1 = value(eParam3DEVDegree2);
        p.c4 = value(eParam3DEQuarticDistortionDegree4);
        p.u3 = value(eParam3DEUDegree4);
        p.v3 = value(eParam3DEVDegree4);
        p.phi = value(eParam3DEPhiCylindricDirection);
        p.b = value(eParam3DEBCylindricBending);

        return LensModels::make3DEStandard(frame, camera(), p);
    }
    case LensModels::eModel3DEAnamorphic4: {
        LensModels::Anamorphic4Params p;
        p.cx02 = value(eParam3DECx02);
        p.cy02 = value(eParam3DECy02);
        p.cx22 = value(eParam3DECx22);
        p.cy22 = value(eParam3DECy22);
        p.cx04 = value(eParam3DECx04);
        p.cy04 = value(eParam3DECy04);
        p.cx24 = value(eParam3DECx24);
        p.cy24 = value(eParam3DECy24);
        p.cx44 = value(eParam3DECx44);
        p.cy44 = value(eParam3DECy44);
        p.phi = value(eParam3DELensRotation);
        p.sqx = value(eParam3DESqueezeX);
        p.sqy = value(eParam3DESqueezeY);

        return LensModels::make3DEAnamorphic4(frame, camera(), p);
    }
    case LensModels::eModelPanoTools: {
        LensModels::PanoToolsParams p;
        p.a = value(eParamPanoToolsA);
        p.b = value(eParamPanoToolsB);
        p.c = value(eParamPanoToolsC);
        p.d = value(eParamPanoToolsD);
        p.e = value(eParamPanoToolsE);
        p.g = value(eParamPanoToolsG);
        p.t = value(eParamPanoToolsT);

        return LensModels::makePanoTools(frame, p);
    }
    case LensModels::eModelNuke:
    default: {
        LensModels::NukeParams p;
        p.k1 = value(eParamK1);
        p.k2 = value(eParamK2);
        p.centerX = value(eParamCenter, 0);
        p.centerY = value(eParamCenter, 1);
        p.anamorphicSqueeze = std::max(0.001, value(eParamSqueeze));
        p.asymmetricX = value(eParamAsymmetric, 0);
        p.asymmetricY = value(eParamAsymmetric, 1);

        return LensModels::makeNuke(frame, p);
    }
    }
} // buildModel
} // namespace LensModelParams

NATRON_NAMESPACE_EXIT
