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

#ifndef Engine_Nodes_Pyro_PyroBuoyancy_h
#define Engine_Nodes_Pyro_PyroBuoyancy_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROBUOYANCY "PyroBuoyancy"

#define kPyroBuoyancyParamBuoyancyScale "buoyancyScale"
#define kPyroBuoyancyParamAmbientTemp "ambientTemp"
#define kPyroBuoyancyParamReferenceTemp "referenceTemp"
#define kPyroBuoyancyParamGravityAcceleration "gravityAcceleration"
#define kPyroBuoyancyParamGravityDirection "gravityDirection"
#define kPyroBuoyancyParamEnableDensityInfluencesGravity "enableDensityInfluencesGravity"
#define kPyroBuoyancyParamGravityScale "gravityScale"
#define kPyroBuoyancyParamDensityField "densityField"
#define kPyroBuoyancyParamDensityRange "densityRange"
#define kPyroBuoyancyParamComputeRange "computeRange"
#define kPyroBuoyancyParamDensityRamp "densityRamp"
#define kPyroBuoyancyParamTerminalVelocity "terminalVelocity"

NATRON_NAMESPACE_ENTER

/** @brief Lifts hot smoke against gravity and, optionally, pulls dense smoke down. */
class PyroBuoyancy
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYROBUOYANCY,
        "PyroBuoyancy",
        "Lifts hot smoke against gravity, by how much hotter than the surrounding air its temperature field says it is, "
        "and can make dense smoke fall. Chain it on the Forces input of a PyroSolver.");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroBuoyancy(node);
    }

    explicit PyroBuoyancy(NodePtr node);
    virtual ~PyroBuoyancy();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time. */
    PyroBuoyancySettings readSettings(double time,
                                      ViewIdx view) const WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    void refreshEnabledKnobs();
    void computeDensityRange();

    KnobDoubleWPtr _buoyancyScale;
    KnobDoubleWPtr _ambientTemp;
    KnobDoubleWPtr _referenceTemp;
    KnobDoubleWPtr _gravityAcceleration;
    KnobDoubleWPtr _gravityDirection;
    KnobBoolWPtr _enableDensityInfluencesGravity;
    KnobDoubleWPtr _gravityScale;
    KnobStringWPtr _densityField;
    KnobDoubleWPtr _densityRange;
    KnobButtonWPtr _computeRange;
    KnobParametricWPtr _densityRamp;
    KnobDoubleWPtr _terminalVelocity;
    // The message this node last posted itself; main thread only.
    std::string _posted;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroBuoyancy_h
