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

#ifndef Engine_Nodes_Pyro_PyroDissipate_h
#define Engine_Nodes_Pyro_PyroDissipate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroDissipate.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYRODISSIPATE "PyroDissipate"

#define kPyroDissipateParamFieldsToDissipate "fieldsToDissipate"
#define kPyroDissipateFieldGroup "dissipate"
#define kPyroDissipateFieldName "field"
#define kPyroDissipateFieldMode "mode"
#define kPyroDissipateFieldDissipationRate "dissipationRate"
#define kPyroDissipateFieldSubtractionRate "subtractionRate"
#define kPyroDissipateFieldLifespan "lifespan"
#define kPyroDissipateFieldHalfLife "halfLife"
#define kPyroDissipateFieldGoalValue "goalValue"
#define kPyroDissipateFieldGoalColor "goalColor"
#define kPyroDissipateFieldUseGoalTolerance "useGoalTolerance"
#define kPyroDissipateFieldGoalTolerance "goalTolerance"
#define kPyroDissipateFieldUseMaximumLimit "useMaximumLimit"
#define kPyroDissipateFieldMaximumLimit "maximumLimit"
#define kPyroDissipateFieldUseControlField "useControlField"
#define kPyroDissipateFieldControlField "controlField"
#define kPyroDissipateFieldControlRange "controlRange"
#define kPyroDissipateFieldComputeControlRange "computeControlRange"
#define kPyroDissipateFieldRemapControlField "remapControlField"
#define kPyroDissipateFieldControlRamp "controlRamp"

#define kPyroDissipateParamClampBelow "clampBelow"
#define kPyroDissipateParamClampThreshold "clampThreshold"

#define kPyroDissipateParamDefaultColor "defaultColor"
#define kPyroDissipateParamDefaultAlpha "defaultAlpha"
#define kPyroDissipateParamColorDissipation "colorDissipation"
#define kPyroDissipateParamOnlyDissipateAlpha "onlyDissipateAlpha"
#define kPyroDissipateParamColorControlField "colorControlField"
#define kPyroDissipateParamColorControlRange "colorControlRange"
#define kPyroDissipateParamComputeColorControlRange "computeColorControlRange"
#define kPyroDissipateParamRemapColorControlField "remapColorControlField"
#define kPyroDissipateParamColorControlFieldRamp "colorControlFieldRamp"

NATRON_NAMESPACE_ENTER

/** @brief The colour and alpha fields Color Dissipation fades. */
inline constexpr const char* kPyroDissipateColorField = "Cd";
inline constexpr const char* kPyroDissipateAlphaField = "alpha";

/**
 * @brief What a PyroDissipate runs. The fields are listed as scalars; the step gives each the kind
 * the solve holds it as, and leaves out the ones the solve does not hold.
 **/
struct PyroDissipateNodeSettings {
    // The Fields To Dissipate list, with Clamp Below. Each target is the row's Goal Value.
    PyroDissipateSettings fields;
    // The Goal Color of each entry of fields, its target when the solve holds it as a vector field.
    std::vector<SparseTileVec3f> vectorGoals;
    // Cd toward Default Color and alpha toward Default Alpha, never clamped.
    PyroDissipateSettings color;
};

/** @brief Moves listed fields toward a target at a rate per second: smoke thinning, cooling, colour fading. */
class PyroDissipate
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(
        PLUGINID_NATRON_PYRODISSIPATE,
        "PyroDissipate",
        "Moves each listed field of the smoke toward its goal, 0 by default, at its own rate, so density thins out and "
        "temperature cools, and fades Cd and alpha toward a default colour. Chain it on the Forces input of a "
        "PyroSolver.",
        NATRON_IMAGES_PATH "NativeNodes/PyroDissipate.png");

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroDissipate(node);
    }

    explicit PyroDissipate(NodePtr node);

    virtual ~PyroDissipate();

    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The settings the knobs hold at @p time; rows without a field name are left out. */
    PyroDissipateNodeSettings readSettings(double time,
                                           ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The step running @p settings, null when it has nothing to do. Throws
     * std::invalid_argument as pyroValidateDissipate().
     **/
    static PyroMicrosolverStepConstPtr makeDissipateStep(const PyroDissipateNodeSettings& settings) WARN_UNUSED_RETURN;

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

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    void refreshEnabledKnobs();

    void refreshRowKnobs(int block);

    // The row's Mode choice, an index into the modes in their menu order.
    int rowMode(int block,
                double time,
                ViewIdx view) const;

    NativeKnobRepeat _rows;
    KnobBoolWPtr _clampBelow;
    KnobDoubleWPtr _clampThreshold;
    KnobColorWPtr _defaultColor;
    KnobDoubleWPtr _defaultAlpha;
    KnobDoubleWPtr _colorDissipation;
    KnobBoolWPtr _onlyDissipateAlpha;
    KnobStringWPtr _colorControlField;
    KnobDoubleWPtr _colorControlRange;
    KnobButtonWPtr _computeColorControlRange;
    KnobBoolWPtr _remapColorControlField;
    KnobParametricWPtr _colorControlFieldRamp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroDissipate_h
