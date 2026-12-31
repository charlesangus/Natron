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

#ifndef Engine_Nodes_Pyro_PyroSpeedLimit_h
#define Engine_Nodes_Pyro_PyroSpeedLimit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroLimit.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROSPEEDLIMIT "PyroSpeedLimit"

#define kPyroSpeedLimitParamMaxSpeed "maxSpeed"
#define kPyroSpeedLimitParamMode "mode"
#define kPyroSpeedLimitParamUseControlField "useControlField"
#define kPyroSpeedLimitParamControlField "controlField"
#define kPyroSpeedLimitParamControlRange "controlRange"
#define kPyroSpeedLimitParamComputeControlRange "computeControlRange"
#define kPyroSpeedLimitParamRemapControlField "remapControlField"
#define kPyroSpeedLimitParamControlRamp "controlRamp"

NATRON_NAMESPACE_ENTER

/** @brief Keeps the smoke's velocity under a maximum speed. */
class PyroSpeedLimit
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYROSPEEDLIMIT,
        "PyroSpeedLimit",
        "Slows the smoke down wherever it moves faster than Max Speed, by clamping the speed or easing it towards the "
        "limit. Chain it on the Forces input of a PyroSolver.",
        NATRON_IMAGES_PATH "NativeNodes/PyroSpeedLimit.svg");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroSpeedLimit(node);
    }

    explicit PyroSpeedLimit(NodePtr node);

    virtual ~PyroSpeedLimit();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time. */
    PyroSpeedLimitSettings readSettings(double time,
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

    KnobDoubleWPtr _maxSpeed;
    KnobChoiceWPtr _mode;
    KnobBoolWPtr _useControlField;
    KnobStringWPtr _controlField;
    KnobDoubleWPtr _controlRange;
    KnobButtonWPtr _computeControlRange;
    KnobBoolWPtr _remapControlField;
    KnobParametricWPtr _controlRamp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSpeedLimit_h
