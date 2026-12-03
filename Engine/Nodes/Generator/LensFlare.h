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

#ifndef Engine_Nodes_Generator_LensFlare_h
#define Engine_Nodes_Generator_LensFlare_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/NativeGenerator.h"
#include "Engine/Optics/ApertureKnobs.h"
#include "Engine/Optics/LensKnobs.h"

#define PLUGINID_NATRON_LENSFLARE "LensFlare"
#define PLUGIN_MAJOR_NATRON_LENSFLARE 1

#define kLensFlareInputGhostAperture 0

#define kLensFlareParamSensorSize "sensorSize"
#define kLensFlareParamFStop "fStop"

#define kLensFlareParamWavelengths "wavelengths"
#define kLensFlareParamSubWavelengths "subWavelengths"
#define kLensFlareParamMinDivisions "minDivisions"
#define kLensFlareParamMaxDivisions "maxDivisions"
#define kLensFlareParamMinArea "minArea"
#define kLensFlareParamMinSliver "minSliver"
#define kLensFlareParamCullPercentage "cullPercentage"
#define kLensFlareParamSupersampling "supersampling"
#define kLensFlareSupersamplingNone "none"
#define kLensFlareSupersampling2x "2x"

#define kLensFlareParamIsolateGhost "isolateGhost"
#define kLensFlareParamGhost "ghost"
#define kLensFlareParamWireframe "wireframe"

#define kLensFlareGhostAperturePrefix "ghostAperture"
#define kLensFlareParamGhostDistance "ghostDistance"
#define kLensFlareParamGhostVignette "ghostVignette"
#define kLensFlareParamGhostResolution "ghostResolution"

#define kLensFlareDefaultLens "Nikon/Nikon AF Zoom-Nikkor 28-85mm f3.5-4.5"
#define kLensFlareDefaultGhostBlades 64
#define kLensFlareDefaultGhostResolution 1024

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kLensFlareInputs[] = {
    InputSpec { .label = "Ghost Aperture", .role = InputRole::Aux, .optional = true },
};

/**
 * @brief LensFlare: ghosts of lights traced through a lens prescription, emitted as light with
 * alpha 0. It has no Source input; the optional Ghost Aperture input feeds the ghost aperture's
 * image layer.
 **/
struct LensFlareOp {
    struct Params {
        double sensorWidth;
        double sensorHeight;
        double fStop;
        int wavelengths;
        int subWavelengths;
        int minDivisions;
        int maxDivisions;
        double minArea;
        double minSliver;
        double cullPercentage;
        bool supersample;
        bool isolateGhost;
        int ghost;
        bool wireframe;
        double ghostDistance;
        double ghostVignette;
        int ghostResolution;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_LENSFLARE,
        .label = "LensFlare",
        .description = "Traces the ghosts of lights through a lens and renders them as emitted light with alpha 0.",
        .grouping = PLUGIN_GROUP_IMAGE,
        .majorVersion = PLUGIN_MAJOR_NATRON_LENSFLARE,
        .minorVersion = 0,
        .inputs = kLensFlareInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = {},
        .layers = LayerPolicy::targetSelect(),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    bool isIdentity(const Params& params) const;

    void row(const Params& params,
             const RowIO& io) const;

    GpuOpRef gpu(const Params& params) const;

    bool knobChanged(KnobI* k) const;

    Optics::LensKnobs lensKnobs;
    Optics::ApertureKnobs ghostAperture;
    KnobDoubleWPtr sensorSize;
    KnobDoubleWPtr fStop;
    KnobIntWPtr wavelengths;
    KnobIntWPtr subWavelengths;
    KnobIntWPtr minDivisions;
    KnobIntWPtr maxDivisions;
    KnobDoubleWPtr minArea;
    KnobDoubleWPtr minSliver;
    KnobDoubleWPtr cullPercentage;
    KnobChoiceWPtr supersampling;
    KnobBoolWPtr isolateGhost;
    KnobIntWPtr ghost;
    KnobBoolWPtr wireframe;
    KnobDoubleWPtr ghostDistance;
    KnobDoubleWPtr ghostVignette;
    KnobChoiceWPtr ghostResolution;
};

static_assert(PointOp<LensFlareOp>);

using LensFlare = GeneratorNode<LensFlareOp>;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlare_h
