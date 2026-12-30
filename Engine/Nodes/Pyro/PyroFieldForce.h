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

#ifndef Engine_Nodes_Pyro_PyroFieldForce_h
#define Engine_Nodes_Pyro_PyroFieldForce_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROFIELDFORCE "PyroFieldForce"

#define kPyroFieldForceParamMode "mode"
#define kPyroFieldForceParamScale "scale"
#define kPyroFieldForceParamDensityField "densityField"
#define kPyroFieldForceParamVolumes "volumes"
#define kPyroFieldForceParamTreatAsWind "treatAsWind"
#define kPyroFieldForceParamJoinSpeed "joinSpeed"

NATRON_NAMESPACE_ENTER

inline constexpr int kPyroFieldForceVolumesInput = 1;

inline constexpr InputSpec kPyroFieldForceInputs[] = {
    InputSpec { .label = "Input", .kind = eDataKindNetwork, .optional = true },
    InputSpec { .label = "Force Volumes", .kind = eDataKindGeometry, .optional = true },
};

constexpr NodeSpec
pyroFieldForceSpec()
{
    NodeSpec spec = PyroMicrosolverNode::makeSpec(PLUGINID_NATRON_PYROFIELDFORCE, "PyroFieldForce",
                                                  "Accelerates the smoke by the VDB volumes on its Force Volumes input, everywhere they reach or in "
                                                  "proportion to the density, or with Treat As Wind eases it toward them as a target "
                                                  "velocity. Chain it on the Forces input of a PyroSolver.");
    spec.inputs = kPyroFieldForceInputs;
    spec.icon = NATRON_IMAGES_PATH "NativeNodes/PyroFieldForce.png";

    return spec;
}

/** @brief Accelerates the smoke by the vector volumes of a geometry side input. */
class PyroFieldForce
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = pyroFieldForceSpec();

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroFieldForce(node);
    }

    explicit PyroFieldForce(NodePtr node);
    virtual ~PyroFieldForce();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<int> sideInputs() const OVERRIDE FINAL;

    /** @brief The settings the knobs hold at @p time. */
    PyroFieldForceSettings readSettings(double time,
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
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    void refreshEnabledKnobs();

    /** @brief Shows @p message as the node's warning, or with an empty one takes back the last one shown. */
    void postVolumesMessage(const std::string& message) const;

    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _scale;
    KnobStringWPtr _densityField;
    KnobStringWPtr _volumes;
    KnobBoolWPtr _treatAsWind;
    KnobDoubleWPtr _joinSpeed;

    mutable std::mutex _messageMutex;
    mutable std::string _message;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroFieldForce_h
