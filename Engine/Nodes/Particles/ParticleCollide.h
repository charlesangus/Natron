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

#ifndef Engine_Nodes_Particles_ParticleCollide_h
#define Engine_Nodes_Particles_ParticleCollide_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"

#define PLUGINID_NATRON_PARTICLECOLLIDE "ParticleCollide"

#define kParticleCollideParamResponse "response"
#define kParticleCollideParamRestitution "restitution"
#define kParticleCollideParamFriction "friction"
#define kParticleCollideParamVoxelSize "voxelSize"
#define kParticleCollideParamGroundPlane "groundPlane"
#define kParticleCollideParamGroundPosition "groundPosition"
#define kParticleCollideParamGroundNormal "groundNormal"

NATRON_NAMESPACE_ENTER

class NanoVdbDeviceGridCache;
class ParticleLoopEnd;

class ParticleCollide
    : public NativeEffectBase,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Collision Geometry", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLECOLLIDE,
        .label = "ParticleCollide",
        .description = "Collides particles with geometry inside a particle solver. The Collision Geometry's "
                       "polygons become a distance field at Voxel Size, or its distance VDB is used as it is; "
                       "a ground plane can be added or used alone. Each particle's path over the substep is "
                       "tested against the collider, so fast particles do not pass through thin walls. On a "
                       "hit the particle bounces, slides, sticks or dies, and the hit attributes hitnum, "
                       "hittime, hitpos, hitN and hitv are set for that substep. A moving or deforming "
                       "collider is followed between frames and its motion carries the particles it touches.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-collide.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleCollide(node);
    }

    explicit ParticleCollide(NodePtr node);
    virtual ~ParticleCollide();

    GeoSdfCollideParams readParams(double time,
                                   ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The collision of the substep ending at @p time on the particles resident on the
     * device, as renderGeometry() collides them inside a solver. @p firstInStep says that no
     * collision ran before it in the substep: it then clears the hit attributes and the shift, as
     * geoSdfCollide() does when kGeoParticleAttrCollideShift is absent. @p grids keeps the
     * collider's device grids from one call to the next, reused while they are the same. Null
     * keeps them only for @p context's work. The Collision Geometry evaluates with @p byPassCache, and the node shows the notes
     * renderGeometry() shows.
     **/
    ParticleGpuStatusEnum recordGpuCollide(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           double time,
                                           ViewSpec view,
                                           bool byPassCache,
                                           bool firstInStep,
                                           NanoVdbDeviceGridCache* grids,
                                           std::string* error) const WARN_UNUSED_RETURN;

    /**
     * @brief geoSdfCollide() of @p params over @p step on the particles resident on the device,
     * with @p firstInStep and @p grids as recordGpuCollide() takes them. Fails with @p error set
     * when a collision attribute is missing from the device or has the wrong type, or a collider
     * grid has no NanoVDB copy.
     **/
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const GeoSdfCollideParams& params,
                                           const GeoSdfCollideStep& step,
                                           bool firstInStep,
                                           NanoVdbDeviceGridCache* grids,
                                           std::string* error) WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const OVERRIDE FINAL;
    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool gpuReadsSideInputs(double time,
                                    ViewSpec view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();
    std::shared_ptr<ParticleLoopEnd> enclosingSolver() const WARN_UNUSED_RETURN;
    GeoParticleIntegratorEnum solverIntegrator() const WARN_UNUSED_RETURN;
    GeoParticleSpaceEnum solverSpace() const WARN_UNUSED_RETURN;
    bool insideSolver() const WARN_UNUSED_RETURN;
    std::int32_t colliderId() const WARN_UNUSED_RETURN;
    std::shared_ptr<const GeoSdfField> field(const GeoDetail& collider,
                                             double voxelSize,
                                             const std::function<bool()>& aborted,
                                             std::string* info,
                                             std::string* error) const;
    std::shared_ptr<const GeoSdfVelocity> velocity(const GeoDetail& collider,
                                                   const GeoDetail* other,
                                                   double secondsToOther,
                                                   const GeoSdfField& field,
                                                   const std::function<bool()>& aborted) const;
    /**
     * The step of the substep ending at @p time, @p frames long, against the Collision Geometry at
     * the frames either side of it. False with @p error set when a field cannot be built.
     **/
    bool buildStep(double time,
                   double frames,
                   double voxelSize,
                   const GeoDetailConstPtr& colliderBefore,
                   const GeoDetailConstPtr& colliderAfter,
                   const std::function<bool()>& aborted,
                   GeoSdfCollideStep* step,
                   std::string* info,
                   std::string* error) const;
    /**
     * @brief The notes on @p step and the @p info buildStep() gave, and on there being nothing to
     * collide with when @p collider is false and @p params has no ground plane.
     **/
    std::vector<std::string> stepNotes(const GeoSdfCollideStep& step,
                                       const std::string& info,
                                       bool collider,
                                       const GeoSdfCollideParams& params) const WARN_UNUSED_RETURN;
    /**
     * @brief The note on voxels of @p sdf much larger than the spacing of @p particles, blank for
     * none. The spacing is measured at the frame's first @p substep and its note kept for the
     * later ones.
     **/
    std::string spacingNote(const GeoDetail& particles,
                            const std::shared_ptr<const GeoSdfField>& sdf,
                            std::int64_t substep) const WARN_UNUSED_RETURN;
    /** @brief Shows @p notes as the node's info, or clears its message when there are none. */
    void showNotes(const std::vector<std::string>& notes) const;

    KnobChoiceWPtr _response;
    KnobDoubleWPtr _restitution;
    KnobDoubleWPtr _friction;
    KnobDoubleWPtr _voxelSize;
    KnobBoolWPtr _groundPlane;
    KnobDoubleWPtr _groundPosition;
    KnobDoubleWPtr _groundNormal;

    // Every substep of a frame reads the same collider frames: their fields and velocities are
    // built once, by content hash and voxel size, however many renders ask for them at a time.
    struct BuildCaches;
    std::unique_ptr<BuildCaches> _caches;

    // The note on the particle spacing, worked out at the first substep of a frame.
    mutable std::mutex _spacingMutex;
    mutable std::string _spacingNote;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleCollide_h
