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

#ifndef Engine_Nodes_Geometry_GeoMountain_h
#define Engine_Nodes_Geometry_GeoMountain_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOMOUNTAIN "GeoMountain"

#define kGeoMountainParamGroup "group"
#define kGeoMountainParamNoiseType "noiseType"
#define kGeoMountainParamFractal "fractal"
#define kGeoMountainParamHeight "height"
#define kGeoMountainParamElementSize "elementSize"
#define kGeoMountainParamOffset "offset"
#define kGeoMountainParamOctaves "octaves"
#define kGeoMountainParamLacunarity "lacunarity"
#define kGeoMountainParamRoughness "roughness"
#define kGeoMountainParamSeed "seed"
#define kGeoMountainParamDirection "direction"
#define kGeoMountainParamDirectionVector "directionVector"
#define kGeoMountainParamCenterNoise "centerNoise"
#define kGeoMountainParamAnimationSpeed "animationSpeed"

NATRON_NAMESPACE_ENTER

enum GeoMountainDirectionEnum {
    eGeoMountainAlongNormal = 0,
    eGeoMountainFixed,
};

struct GeoMountainParams {
    // A point group pattern (see geoSelectGroupAs()); empty selects every point.
    std::string group;
    // A NoiseCore::kNoiseType* value.
    int noiseType = 0;
    // A NoiseCore::kNoiseFractal* value.
    int fractal = 1;
    double height = 1.;
    // The size of one noise cell, in the units of the position.
    double elementSize = 1.;
    std::array<double, 3> offset = { 0., 0., 0. };
    int octaves = 4;
    double lacunarity = 2.;
    double roughness = 0.5;
    int seed = 0;
    GeoMountainDirectionEnum direction = eGeoMountainAlongNormal;
    std::array<double, 3> directionVector = { 0., 1., 0. };
    // True keeps the noise between -1 and 1, so points move both ways; false moves them only along the direction (0 to 1).
    bool centerNoise = true;
    // Noise-space distance the pattern moves along its fourth axis per unit of time.
    double animationSpeed = 0.;
    double time = 0.;
};

/**
 * @brief Moves the selected points along a direction by fractal noise sampled at their
 * position, the same for the same inputs whatever the thread count. Along the normal uses the
 * point N when there is one and otherwise the area weighted normal of the polygons around the
 * point, which is not added to the geometry.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, a non-positive element size, a
 * zero fixed direction, or normals wanted from geometry without polygons.
 **/
bool geoMountain(GeoDetailBuilder& detail,
                 const GeoMountainParams& params,
                 std::string* errorMessage);

/**
 * @brief Displaces points with fractal noise to make terrain.
 **/
class GeoMountain
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMOUNTAIN,
        .label = "GeoMountain",
        .description = "Displace points along their normals or a fixed direction with fractal "
                       "noise, for terrain and rough surfaces.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMountain.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMountainParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMountain(node);
    }

    explicit GeoMountain(NodePtr node);

    virtual ~GeoMountain();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoMountainParams readParams(double time,
                                 ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _noiseType;
    KnobChoiceWPtr _fractal;
    KnobDoubleWPtr _height;
    KnobDoubleWPtr _elementSize;
    KnobDoubleWPtr _offset;
    KnobIntWPtr _octaves;
    KnobDoubleWPtr _lacunarity;
    KnobDoubleWPtr _roughness;
    KnobIntWPtr _seed;
    KnobChoiceWPtr _direction;
    KnobDoubleWPtr _directionVector;
    KnobBoolWPtr _centerNoise;
    KnobDoubleWPtr _animationSpeed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMountain_h
