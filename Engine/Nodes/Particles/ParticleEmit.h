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

#ifndef Engine_Nodes_Particles_ParticleEmit_h
#define Engine_Nodes_Particles_ParticleEmit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"

#define PLUGINID_NATRON_PARTICLEEMIT "ParticleEmit"

#define kParticleEmitParamEmissionType "emissionType"
#define kParticleEmitParamGroup "group"
#define kParticleEmitParamBirthRate "birthRate"
#define kParticleEmitParamImpulseCount "impulseCount"
#define kParticleEmitParamDensityAttribute "densityAttribute"
#define kParticleEmitParamSeed "seed"
#define kParticleEmitParamLife "life"
#define kParticleEmitParamLifeVariance "lifeVariance"
#define kParticleEmitParamInitialVelocity "initialVelocity"
#define kParticleEmitParamVelocityVariance "velocityVariance"
#define kParticleEmitParamPixelInitialVelocity "pixelInitialVelocity"
#define kParticleEmitParamPixelVelocityVariance "pixelVelocityVariance"
#define kParticleEmitParamInheritVelocity "inheritVelocity"
#define kParticleEmitParamPscale "pscale"
#define kParticleEmitParamPixelPscale "pixelPscale"
#define kParticleEmitParamInheritAttributes "inheritAttributes"
#define kParticleEmitParamVolumeMode "volumeMode"
#define kParticleEmitParamVolumeGrid "volumeGrid"
#define kParticleEmitParamDensityScale "densityScale"
#define kParticleEmitParamRateMode "rateMode"

#define kParticleEmitDetailNextId kGeoParticleDetailNextId
#define kParticleEmitDetailCarryPrefix kGeoParticleDetailCarryPrefix

NATRON_NAMESPACE_ENTER

enum ParticleEmitEmissionEnum {
    eParticleEmitEmissionPoints = 0,
    eParticleEmitEmissionSurface,
    eParticleEmitEmissionCurves,
    eParticleEmitEmissionVolume,
};

enum ParticleEmitVolumeModeEnum {
    // Inside SDF for a grid whose class is level set, Fog Density for any other.
    eParticleEmitVolumeAuto = 0,
    eParticleEmitVolumeInsideSdf,
    eParticleEmitVolumeFogDensity,
};

enum ParticleEmitRateModeEnum {
    eParticleEmitRateTotal = 0,
    // Birth Rate per world unit cubed of the volumes, density-weighted for fog.
    eParticleEmitRatePerUnitVolume,
};

struct ParticleEmitParams {
    ParticleEmitEmissionEnum emission = eParticleEmitEmissionSurface;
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
    // Scene units per second, for a solver in 3D space.
    std::array<double, 3> initialVelocity { 0., 2., 0. };
    std::array<double, 3> velocityVariance { 0., 0., 0. };
    // Pixels per second, for a solver in 2D space.
    std::array<double, 3> pixelInitialVelocity { 0., 300., 0. };
    std::array<double, 3> pixelVelocityVariance { 0., 0., 0. };
    double inheritVelocity = 1.;
    // Scene units, for a solver in 3D space.
    double pscale = 0.05;
    // Pixels, for a solver in 2D space, where pscale is a radius in pixels.
    double pixelPscale = 2.;
    std::string inheritAttributes = "Cd";
    ParticleEmitVolumeModeEnum volumeMode = eParticleEmitVolumeAuto;
    // Names or globs of the VDB grids of the source; empty for every float grid of the mode's kind.
    std::string volumeGrid;
    double densityScale = 1.;
    ParticleEmitRateModeEnum rateMode = eParticleEmitRateTotal;
};

typedef GeoParticleBirthStep ParticleEmitStep;

struct ParticleEmitResult {
    GeoIndex born = 0;
    // Why nothing could be born, when the source offers nowhere to place particles.
    std::string info;
    // What the source holds that the emitter passed over, such as grids that are not float.
    std::string warning;
};

/**
 * @brief Appends to particles the particles born over one substep from source. Births are
 * birthRate times the substep's seconds plus what the substep before left over, which is kept
 * in the detail attribute step.carryAttribute, so the count over many substeps is exact; plus
 * impulseCount on substep 0 (see GeoParticleBirth). Each new particle gets a unique id from the
 * detail attribute kParticleEmitDetailNextId (or one past the largest id), age 0, life with its
 * variance, v from the initial velocity, its variance and the source's v times inheritVelocity,
 * and the source attributes inheritAttributes names, interpolated where it is born; mass and pscale as float.
 * pscale is params.pixelPscale with step.planar, params.pscale otherwise, unless pscale is inherited;
 * the initial velocity and its variance are likewise the pixel ones with step.planar.
 * With step.planar, P and v are born with z 0.
 * Random numbers depend only on (seed, frame, substep, emitter) and the particle's place among
 * those born. The particles already there get neutral values in every attribute this adds:
 * life +infinity, mass 1, pscale 1 (what a missing pscale means) and zero otherwise.
 *
 * Volume emission gives birth in the source's float VDB grids, picked by params.volumeGrid and
 * params.volumeMode, split between them by their volume, uniformly in an SDF's interior and
 * following a fog's density (see GeoParticleVolume). Grids that are not float are passed over
 * with result->warning naming them.
 *
 * Fails with *errorMessage set for a bad group, a density attribute the source lacks or that
 * is not numeric, a particle attribute of the wrong type, or when aborted returns true.
 **/
bool particleEmitBirth(GeoDetailBuilder& particles,
                       const GeoDetail& source,
                       const ParticleEmitParams& params,
                       const ParticleEmitStep& step,
                       ParticleEmitResult* result,
                       std::string* errorMessage,
                       const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The source at fraction t from a to b: the nearer of the two, with its positions and its
 * float point attributes other than normals and quaternions interpolated from a's to b's when
 * both have the same points.
 **/
GeoDetailConstPtr particleEmitInterpolate(const GeoDetailConstPtr& a,
                                          const GeoDetailConstPtr& b,
                                          double t);

/**
 * @brief Gives birth to particles from the points, surface, curves or volumes of its Source input, for
 * use between a ParticleSolverBegin and a ParticleSolverEnd.
 **/
class ParticleEmit
    : public NativeEffectBase,
      public ParticleGpuEmitter {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry },
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEEMIT,
        .label = "ParticleEmit",
        .description = "Gives birth to particles inside a particle solver. Particles takes the particles, "
                       "usually from a ParticleSolverBegin; Source is the geometry they "
                       "are born from, connected directly rather than through the ParticleSolverBegin: its points, its polygons (more where the surface is larger) or its "
                       "polylines (more where they are longer) or its VDB volumes (inside a level set, or more where a "
                       "fog is denser). Birth Rate is per second and the count "
                       "over a simulation is exact whatever the substeps. Each new particle gets a unique "
                       "id that is never reused, age 0, a life, a velocity, a pscale and the source attributes "
                       "listed, taken where it is born. A moving source is interpolated between frames "
                       "at each substep. The same seed always gives the same particles.",
        .grouping = PLUGIN_GROUP_PARTICLES,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-emit.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        // Source is the geometry particles are born from; the particles flow through Particles.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleEmit(node);
    }

    explicit ParticleEmit(NodePtr node);
    virtual ~ParticleEmit();

    ParticleEmitParams readParams(double time,
                                  ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The script name of the first GeoSolverBegin found walking up from Source, through
     * Groups, or empty for none. A solver closed above Source is passed over for what feeds its
     * Begins. The name is read when asked, so a renamed Begin is named as it is now.
     **/
    std::string beginOnSource() const WARN_UNUSED_RETURN;

    virtual bool gpuEmit(GeoDetailBuilder& particles,
                         const ParticleGpuEmitArgs& args,
                         std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool gpuBirths(const ParticleGpuEmitArgs& args,
                           std::unique_ptr<ParticleGpuBirths>* births,
                           std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    friend class ParticleEmitGpuBirths;

    // Source at time, as gpuEmit() evaluates it: null when nothing on Source gives geometry.
    bool evaluateSource(double time,
                        const ParticleGpuEmitArgs& args,
                        GeoDetailConstPtr* detail,
                        std::string* error) const WARN_UNUSED_RETURN;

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

    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();

    void postMessage(bool born,
                     const ParticleEmitResult& result);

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
    KnobDoubleWPtr _pixelInitialVelocity;
    KnobDoubleWPtr _pixelVelocityVariance;
    KnobDoubleWPtr _inheritVelocity;
    KnobStringWPtr _inheritAttributes;
    KnobDoubleWPtr _pscale;
    KnobDoubleWPtr _pixelPscale;
    KnobChoiceWPtr _volumeMode;
    KnobStringWPtr _volumeGrid;
    KnobDoubleWPtr _densityScale;
    KnobChoiceWPtr _rateMode;

    // Every substep posts the message, so the walk up from Source is kept until the graph changes.
    mutable std::mutex _beginWalkMutex;
    mutable bool _beginWalkDone = false;
    mutable std::uint64_t _beginWalkGeneration = 0;
    mutable NodeWPtr _beginOnSource;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleEmit_h
