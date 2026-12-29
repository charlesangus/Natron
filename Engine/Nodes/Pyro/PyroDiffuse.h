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

#ifndef Engine_Nodes_Pyro_PyroDiffuse_h
#define Engine_Nodes_Pyro_PyroDiffuse_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroDiffuse.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYRODIFFUSE "PyroDiffuse"

#define kPyroDiffuseParamFieldsToDiffuse "fieldsToDiffuse"
#define kPyroDiffuseFieldGroup "diffuse"
#define kPyroDiffuseFieldName "field"
#define kPyroDiffuseFieldRate "rate"
#define kPyroDiffuseParamTolerance "tolerance"
#define kPyroDiffuseParamMaxIterations "maxIterations"

NATRON_NAMESPACE_ENTER

/** @brief Spreads listed fields to their neighbours: heat conducting, colour blurring. */
class PyroDiffuse
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYRODIFFUSE,
        "PyroDiffuse",
        "Spreads each listed field of the smoke to the neighbouring voxels at its own rate, so heat conducts and "
        "colour blurs while the total stays the same. Chain it on the Forces input of a PyroSolver.",
        NATRON_IMAGES_PATH "NativeNodes/PyroDiffuse.png");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroDiffuse(node);
    }

    explicit PyroDiffuse(NodePtr node);

    virtual ~PyroDiffuse();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time; rows without a field name or with a rate of 0 are left out. */
    PyroDiffuseSettings readSettings(double time,
                                     ViewIdx view) const WARN_UNUSED_RETURN;

private:
    static RepeatedBlockSpec rowSpec();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    NativeKnobRepeat _rows;
    KnobDoubleWPtr _tolerance;
    KnobIntWPtr _maxIterations;
    // Shared by every step the node makes, so the diffusion hierarchy outlives a substep and a frame.
    std::shared_ptr<PyroDiffuseCache> _cache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroDiffuse_h
