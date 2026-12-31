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

#ifndef Engine_Nodes_Pyro_PyroSharpen_h
#define Engine_Nodes_Pyro_PyroSharpen_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroSharpen.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROSHARPEN "PyroSharpen"

#define kPyroSharpenParamFields "fields"
#define kPyroSharpenParamAmount "amount"
#define kPyroSharpenParamRadius "radius"
#define kPyroSharpenParamThreshold "threshold"
#define kPyroSharpenParamColorThreshold "colorThreshold"
#define kPyroSharpenParamUseControlField "useControlField"
#define kPyroSharpenParamControlField "controlField"
#define kPyroSharpenParamControlRange "controlRange"
#define kPyroSharpenParamComputeControlRange "computeControlRange"
#define kPyroSharpenParamRemapControlField "remapControlField"
#define kPyroSharpenParamControlRamp "controlRamp"

NATRON_NAMESPACE_ENTER

/** @brief Raises the contrast of the smoke's fields against their blur on every substep. */
class PyroSharpen
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYROSHARPEN,
        "PyroSharpen",
        "Sharpens the fields of the smoke as it solves, pushing each voxel away from the blur of its "
        "neighbourhood to keep the detail the solve smooths away. Chain it on the Forces input of a PyroSolver.",
        NATRON_IMAGES_PATH "NativeNodes/PyroSharpen.svg");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroSharpen(node);
    }

    explicit PyroSharpen(NodePtr node);

    virtual ~PyroSharpen();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time. */
    PyroSharpenSettings readSettings(double time,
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

    void computeControlRange();

    KnobStringWPtr _fields;
    KnobDoubleWPtr _amount;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _threshold;
    KnobDoubleWPtr _colorThreshold;
    KnobBoolWPtr _useControlField;
    KnobStringWPtr _controlField;
    KnobDoubleWPtr _controlRange;
    KnobButtonWPtr _computeControlRange;
    KnobBoolWPtr _remapControlField;
    KnobParametricWPtr _controlRamp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSharpen_h
