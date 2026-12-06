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

#ifndef Engine_Nodes_Particles_ParticleKill_h
#define Engine_Nodes_Particles_ParticleKill_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"

#define PLUGINID_NATRON_PARTICLEKILL "ParticleKill"

#define kParticleKillParamMode "mode"
#define kParticleKillParamGroup "group"
#define kParticleKillParamShape "shape"
#define kParticleKillParamCenter "center"
#define kParticleKillParamPixelCenter "pixelCenter"
#define kParticleKillParamSize "size"
#define kParticleKillParamPixelSize "pixelSize"
#define kParticleKillParamRadius "radius"
#define kParticleKillParamPixelRadius "pixelRadius"
#define kParticleKillParamAttribute "attribute"
#define kParticleKillParamOperator "operator"
#define kParticleKillParamValue "value"
#define kParticleKillParamInvert "invert"

NATRON_NAMESPACE_ENTER

enum ParticleKillModeEnum {
    eParticleKillModeGroup = 0,
    eParticleKillModeRegion,
    eParticleKillModeAttribute,
};

enum ParticleKillShapeEnum {
    eParticleKillShapeBox = 0,
    eParticleKillShapeSphere,
};

/** @brief What ParticleKill marks; the defaults are the knobs' defaults. */
struct ParticleKillParams {
    ParticleKillModeEnum mode = eParticleKillModeGroup;
    // A point group pattern (see geoSelectElements()); blank kills nothing, so a default ParticleKill is inert.
    std::string group;
    ParticleKillShapeEnum shape = eParticleKillShapeBox;
    std::array<double, 3> center = { 0., 0., 0. };
    // The same in pixels, for a solver in 2D space.
    std::array<double, 3> pixelCenter = { 0., 0., 0. };
    // The extent of the box along each axis, so it reaches size / 2 either side of the center. In
    // scene units, for a solver in 3D space.
    std::array<double, 3> size = { 1., 1., 1. };
    // The same in pixels, for a solver in 2D space.
    std::array<double, 3> pixelSize = { 100., 100., 1. };
    // Scene units, for a solver in 3D space.
    double radius = 1.;
    // Pixels, for a solver in 2D space.
    double pixelRadius = 100.;
    // Whether the enclosing solver's Space is 2D, which takes the pixel center, size and radius in
    // place of those in scene units.
    bool planar = false;
    // An attribute name, with an optional component as in P.y.
    std::string attribute = "age";
    GeoCompareOpEnum op = eGeoCompareGreaterEqual;
    double value = 1.;
    // Kills the points the mode does not select instead.
    bool invert = false;
};

/**
 * @brief Marks particles dead: sets the point attribute dead to 1 on the points the chosen mode
 * selects, or on every other point with invert. A particle solver removes the marked points
 * after the substep. Points already marked stay marked.
 **/
class ParticleKill
    : public NativeEffectBase,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEKILL,
        .label = "ParticleKill",
        .description = "Marks particles dead, by group, by a box or sphere region or by comparing an attribute such as "
                       "age. A particle solver removes the marked particles at the end of the substep.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-kill.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleKillParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleKill(node);
    }

    explicit ParticleKill(NodePtr node);
    virtual ~ParticleKill();

    /**
     * @brief Marks the points. False with @p error set for a malformed group pattern, an
     * attribute that is absent or a dead attribute that is not an int. Returns through
     * @p killed how many points are newly marked when it is not null.
     **/
    static bool kill(GeoDetailBuilder& builder,
                     const ParticleKillParams& params,
                     GeoIndex* killed,
                     std::string* error);

    /**
     * @brief kill() on the particles resident on the device, which must carry an int dead
     * column, as gpuResidentAttributes() asks for.
     **/
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleKillParams& params,
                                           std::string* error);

    virtual void gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const OVERRIDE FINAL;
    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    ParticleKillParams readParams(double time,
                                  ViewSpec view) const WARN_UNUSED_RETURN;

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
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    bool solverPlanar() const WARN_UNUSED_RETURN;
    void updateVisibility();

    KnobChoiceWPtr _mode;
    KnobStringWPtr _group;
    KnobChoiceWPtr _shape;
    KnobDoubleWPtr _center;
    KnobDoubleWPtr _pixelCenter;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _pixelSize;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _pixelRadius;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _operator;
    KnobDoubleWPtr _value;
    KnobBoolWPtr _invert;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleKill_h
