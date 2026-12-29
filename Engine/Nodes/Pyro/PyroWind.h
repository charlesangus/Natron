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

#ifndef Engine_Nodes_Pyro_PyroWind_h
#define Engine_Nodes_Pyro_PyroWind_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROWIND "PyroWind"

#define kPyroWindParamWindSpeed "windSpeed"
#define kPyroWindParamWindDirection "windDirection"
#define kPyroWindParamTurnSpeed "turnSpeed"
#define kPyroWindParamJoinSpeed "joinSpeed"

NATRON_NAMESPACE_ENTER

/** @brief Eases the smoke's velocity toward a wind, which also moves the air outside the simulated tiles. */
class PyroWind
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYROWIND,
        "PyroWind",
        "Blows the smoke along a wind: the velocity across the wind dies away at Turn Speed and the velocity along it "
        "closes on Wind Speed at Join Speed, and the air outside the simulated tiles moves with the wind. A control field "
        "and a bound control limit where it blows. Chain it on the Forces input of a PyroSolver.",
        NATRON_IMAGES_PATH "NativeNodes/PyroWind.png");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroWind(node);
    }

    explicit PyroWind(NodePtr node);
    virtual ~PyroWind();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time. */
    PyroWindSettings readSettings(double time,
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

    KnobDoubleWPtr _windSpeed;
    KnobDoubleWPtr _windDirection;
    KnobDoubleWPtr _turnSpeed;
    KnobDoubleWPtr _joinSpeed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroWind_h
