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

#ifndef Engine_Nodes_Particles_PopSource_h
#define Engine_Nodes_Particles_PopSource_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/PopGpuForm.h"

#define PLUGINID_NATRON_POPSOURCE "PopSource"

#define kPopSourceParamEmissionType "emissionType"
#define kPopSourceParamGroup "group"
#define kPopSourceParamBirthRate "birthRate"
#define kPopSourceParamImpulseCount "impulseCount"
#define kPopSourceParamDensityAttribute "densityAttribute"
#define kPopSourceParamSeed "seed"
#define kPopSourceParamLife "life"
#define kPopSourceParamLifeVariance "lifeVariance"
#define kPopSourceParamInitialVelocity "initialVelocity"
#define kPopSourceParamVelocityVariance "velocityVariance"
#define kPopSourceParamInheritVelocity "inheritVelocity"
#define kPopSourceParamPscale "pscale"
#define kPopSourceParamPixelPscale "pixelPscale"
#define kPopSourceParamInheritAttributes "inheritAttributes"

#define kPopSourceDetailNextId kGeoParticleDetailNextId
#define kPopSourceDetailCarryPrefix kGeoParticleDetailCarryPrefix

NATRON_NAMESPACE_ENTER

enum PopSourceEmissionEnum {
    ePopSourceEmissionPoints = 0,
    ePopSourceEmissionSurface,
    ePopSourceEmissionCurves,
};

struct PopSourceParams {
    PopSourceEmissionEnum emission = ePopSourceEmissionSurface;
    // Points of the source in Points mode, primitives otherwise; empty for all.
    std::string group;
    // Particles per second.
    double birthRate = 5000.;
    // Particles born at once on the first substep of every frame.
    int impulseCount = 0;
    std::string densityAttribute;
    int seed = 0;
    // Seconds.
    double life = 100.;
    double lifeVariance = 0.;
    std::array<double, 3> initialVelocity { 0., 2., 0. };
    std::array<double, 3> velocityVariance { 0., 0., 0. };
    double inheritVelocity = 1.;
    // Scene units, for a solver in 3D space.
    double pscale = 0.05;
    // Pixels, for a solver in 2D space, where pscale is a radius in pixels.
    double pixelPscale = 2.;
    std::string inheritAttributes = "Cd";
};

typedef GeoParticleBirthStep PopSourceStep;

struct PopSourceResult {
    GeoIndex born = 0;
    // Why nothing could be born, when the source offers nowhere to place particles.
    std::string info;
};

/**
 * @brief Appends to particles the particles born over one substep from source. Births are
 * birthRate times the substep's seconds plus what the substep before left over, which is kept
 * in the detail attribute step.carryAttribute, so the count over many substeps is exact; plus
 * impulseCount on substep 0 (see GeoParticleBirth). Each new particle gets a unique id from the
 * detail attribute kPopSourceDetailNextId (or one past the largest id), age 0, life with its
 * variance, v from the initial velocity, its variance and the source's v times inheritVelocity,
 * and the source attributes inheritAttributes names, interpolated where it is born; mass and pscale as float.
 * pscale is params.pixelPscale with step.planar, params.pscale otherwise, unless pscale is inherited.
 * With step.planar, P and v are born with z 0.
 * Random numbers depend only on (seed, frame, substep, emitter) and the particle's place among
 * those born. The particles already there get neutral values in every attribute this adds:
 * life +infinity, mass 1, pscale 1 (what a missing pscale means) and zero otherwise.
 *
 * Fails with *errorMessage set for a bad group, a density attribute the source lacks or that
 * is not numeric, a particle attribute of the wrong type, or when aborted returns true.
 **/
bool popSourceBirth(GeoDetailBuilder& particles,
                    const GeoDetail& source,
                    const PopSourceParams& params,
                    const PopSourceStep& step,
                    PopSourceResult* result,
                    std::string* errorMessage,
                    const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The source at fraction t from a to b: the nearer of the two, with its positions and its
 * float point attributes other than normals and quaternions interpolated from a's to b's when
 * both have the same points.
 **/
GeoDetailConstPtr popSourceInterpolate(const GeoDetailConstPtr& a,
                                       const GeoDetailConstPtr& b,
                                       double t);

/**
 * @brief Gives birth to particles from the points, surface or curves of its Source input, for
 * use between a ParticleSolverBegin and a ParticleSolverEnd.
 **/
class PopSource
    : public NativeEffectBase,
      public PopGpuEmitter {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry },
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_POPSOURCE,
        .label = "PopSource",
        .description = "Gives birth to particles inside a particle solver. Particles takes the particles, "
                       "usually from a ParticleSolverBegin set to Prev Frame; Source is the geometry they "
                       "are born from: its points, its polygons (more where the surface is larger) or its "
                       "polylines (more where they are longer). Birth Rate is per second and the count "
                       "over a simulation is exact whatever the substeps. Each new particle gets a unique "
                       "id that is never reused, age 0, a life, a velocity, a pscale and the source attributes "
                       "listed, taken where it is born. A moving source is interpolated between frames "
                       "at each substep. The same seed always gives the same particles.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PopSource(node);
    }

    explicit PopSource(NodePtr node);
    virtual ~PopSource();

    PopSourceParams readParams(double time,
                               ViewIdx view) const WARN_UNUSED_RETURN;

    virtual bool gpuEmit(GeoDetailBuilder& particles,
                         const PopGpuEmitArgs& args,
                         std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobChoiceWPtr _emissionType;
    KnobStringWPtr _group;
    KnobDoubleWPtr _birthRate;
    KnobIntWPtr _impulseCount;
    KnobStringWPtr _densityAttribute;
    KnobIntWPtr _seed;
    KnobDoubleWPtr _life;
    KnobDoubleWPtr _lifeVariance;
    KnobDoubleWPtr _initialVelocity;
    KnobDoubleWPtr _velocityVariance;
    KnobDoubleWPtr _inheritVelocity;
    KnobStringWPtr _inheritAttributes;
    KnobDoubleWPtr _pscale;
    KnobDoubleWPtr _pixelPscale;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopSource_h
