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

#ifndef Engine_Nodes_Particles_PopDrag_h
#define Engine_Nodes_Particles_PopDrag_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Particles/PopForceCommon.h"

#define PLUGINID_NATRON_POPDRAG "PopDrag"

#define kPopDragParamDrag "drag"

NATRON_NAMESPACE_ENTER

/** @brief PopDrag's own controls; the defaults are the knobs' defaults. */
struct PopDragParams {
    // The force per unit of velocity that opposes the motion.
    double drag = 1.;
};

/** @brief Slows the particles down: force -= scale * drag * v. */
class PopDrag
    : public PopForceNode,
      public PopGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_POPDRAG,
        .label = "PopDrag",
        .description = "Slows the particles down inside a particle solver. Each particle takes a force of Drag "
                       "times its velocity, against its motion, so it slows until it stops; heavier particles "
                       "take longer. To slow particles toward a moving air instead, use PopWind.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kPopForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PopDrag(node);
    }

    explicit PopDrag(NodePtr node);
    virtual ~PopDrag();

    /** @brief Adds the drag force; false with @p error set as popForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const PopForceCommonParams& common,
                      const PopDragParams& params,
                      PopForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as PopGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const PopForceCommonParams& common,
                                           const PopDragParams& params,
                                           std::string* error);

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
    PopDragParams readParams(double time,
                             ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _drag;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopDrag_h
