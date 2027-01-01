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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetSpring_h
#define Engine_Nodes_Network_CurveNet_CurveNetSpring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_SPRING "curve_Spring"

#define kCurveNetSpringParamSpringConstant "springConstant"
#define kCurveNetSpringParamMass "mass"
#define kCurveNetSpringParamDampingConstant "dampingConstant"
#define kCurveNetSpringParamInputEffect "inputEffect"
#define kCurveNetSpringParamInitialFromCurve "initialConditionsFromCurve"
#define kCurveNetSpringParamInitialPosition "initialPosition"
#define kCurveNetSpringParamInitialSpeed "initialSpeed"

NATRON_NAMESPACE_ENTER

// The choices of inputEffect, in order.
enum class CurveNetSpringInputEffect {
    Position,
    Force,
};

/**
 * @brief Moves the scoped curves of its input like a mass m on a spring of stiffness k with
 * damping c, in seconds: m x'' = k (u - x) - c x' when the input u is the position the spring is
 * anchored at, m x'' = u - k x - c x' when it is a force.
 *
 * Each sample step holds u at the step's ending sample and advances the state (x, x') by the
 * exact matrix exponential of the system over the step, so a step input matches the closed form
 * whatever the sample rate. Spring Constant, Mass and Damping Constant may be animated, read at
 * each curve's own sample frames; the mass must stay above 0.
 *
 * The mass starts at Initial Position with Initial Speed (value per second), or, with Initial
 * Conditions From Curve, at the input's first sample moving at the input's first slope; for a
 * force input it starts at rest at u[0] / k (0 when k is 0). The other knobs are one value for
 * the cook.
 **/
class CurveNetSpring
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetSpring(NodePtr node);

    virtual ~CurveNetSpring();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshSpringEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetSpringPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetSpring_h
