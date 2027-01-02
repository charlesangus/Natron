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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "USDConstraint.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneConstraintMath.h"
#include "Engine/Nodes/Scene/SceneCurvePath.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kOpPrefix = "xformOp:transform:";

struct Option {
    const char* id;
    const char* label;
    const char* tooltip;
};

std::vector<ChoiceOption>
makeOptions(const std::vector<Option>& options)
{
    std::vector<ChoiceOption> result;

    for (const Option& option : options) {
        result.push_back(ChoiceOption(option.id,
                                      EffectInstance::tr(option.label).toStdString(),
                                      EffectInstance::tr(option.tooltip).toStdString()));
    }

    return result;
}

// In the order of SceneConstraintMath::AxisEnum.
std::vector<Option>
axisOptions()
{
    return {
        { "positiveX", "+X", "The prim's positive X axis." },
        { "negativeX", "-X", "The prim's negative X axis." },
        { "positiveY", "+Y", "The prim's positive Y axis." },
        { "negativeY", "-Y", "The prim's negative Y axis." },
        { "positiveZ", "+Z", "The prim's positive Z axis." },
        { "negativeZ", "-Z", "The prim's negative Z axis, the one cameras and lights look down." },
    };
}

std::vector<Option>
inputSourceOptions()
{
    return {
        { "firstInput", "First Input", "The prim is read from the Scene input." },
        { "secondInput", "Second Input", "The prim is read from the Target input, whose world space is taken to be the "
                                         "Scene input's." },
    };
}

/**
 * Whether the world transform of prim may change over time: USD's answer for prim and each
 * ancestor its transform inherits.
 **/
bool
worldMightVary(PXR_NS::UsdGeomXformCache* cache,
               const PXR_NS::UsdPrim& prim)
{
    for (PXR_NS::UsdPrim at = prim; at && !at.IsPseudoRoot(); at = at.GetParent()) {
        if (cache->TransformMightBeTimeVarying(at)) {
            return true;
        }
        if (cache->GetResetXformStack(at)) {
            return false;
        }
    }

    return false;
}

// Whether any attribute of the prim, primvars included, may differ between frames.
bool
attributesMightVary(const PXR_NS::UsdPrim& prim)
{
    for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
        if (attribute.ValueMightBeTimeVarying()) {
            return true;
        }
    }

    return false;
}

// Whether the prim at path is absent from stage because a payload above it is unloaded.
bool
mayBeInUnloadedPayload(const PXR_NS::UsdStageRefPtr& stage,
                       const PXR_NS::SdfPath& path)
{
    for (PXR_NS::SdfPath at = path.GetParentPath(); !at.IsEmpty() && (at != PXR_NS::SdfPath::AbsoluteRootPath()); at = at.GetParentPath()) {
        const PXR_NS::UsdPrim ancestor = stage->GetPrimAtPath(at);
        if (ancestor) {
            return ancestor.HasPayload() && !ancestor.IsLoaded();
        }
    }

    return false;
}

/**
 * Why the prim at path on stage cannot be the prim a knob named label points at, or empty when it can. Never loads a payload to
 * find it.
 **/
std::string
describeUnusableTarget(const PXR_NS::UsdStageRefPtr& stage,
                       const PXR_NS::SdfPath& path,
                       const QString& label)
{
    const QString name = QString::fromStdString(path.GetString());
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
    QString reason;

    if (!prim) {
        if (stage && mayBeInUnloadedPayload(stage, path)) {
            reason = EffectInstance::tr("%1 %2 is not in the scene; it may be inside an unloaded payload.").arg(label, name);
        } else {
            reason = EffectInstance::tr("%1 %2 is not in the scene.").arg(label, name);
        }
    } else if (!prim.IsActive()) {
        reason = EffectInstance::tr("%1 %2 is inactive.").arg(label, name);
    } else if (!prim.IsA<PXR_NS::UsdGeomXformable>()) {
        reason = EffectInstance::tr("%1 %2 cannot hold a transform.").arg(label, name);
    }
    if (reason.isEmpty()) {
        return std::string();
    }

    return (reason + QLatin1Char(' ') + EffectInstance::tr("The scene is passed through unchanged.")).toStdString();
}

// A prim a knob points at, read from the Scene input or the Target input.
struct PrimRef {
    QString label;
    PXR_NS::SdfPath path;
    bool second = false;
    ScenePayload scene;
    PXR_NS::UsdPrim prim;
};

std::string
describeFrames(const std::vector<double>& frames)
{
    const std::size_t kMaxListed = 8;
    QStringList names;

    for (std::size_t i = 0; i < frames.size() && i < kMaxListed; ++i) {
        names.push_back(QString::number(frames[i]));
    }
    QString text = names.join(QString::fromUtf8(", "));
    if (frames.size() > kMaxListed) {
        text += QString::fromUtf8(", ...");
    }

    return text.toStdString();
}
} // anonymous namespace

struct USDConstraint::Knobs {
    KnobChoiceWPtr type;
    PrimSelector primPattern;
    KnobChoiceWPtr targetSource;
    KnobStringWPtr targetPrim;
    KnobBoolWPtr hideTarget;

    KnobBoolWPtr position;
    KnobBoolWPtr rotation;
    KnobBoolWPtr scale;
    KnobBoolWPtr shear;
    KnobBoolWPtr maintainOffset;
    KnobDoubleWPtr referenceFrame;
    KnobDoubleWPtr targetOffset;
    KnobBoolWPtr relativeOffset;
    KnobChoiceWPtr offsetMethod;
    KnobDoubleWPtr offsetFrame;
    KnobBoolWPtr integerFrames;
    KnobDoubleWPtr offsetTime;

    KnobDoubleWPtr targetPosition;
    KnobChoiceWPtr lookAtAxis;
    KnobChoiceWPtr lookUpAxis;
    KnobChoiceWPtr upVectorMode;
    KnobDoubleWPtr upVector;
    KnobChoiceWPtr upSource;
    KnobStringWPtr upPrim;
    KnobDoubleWPtr twist;

    KnobChoiceWPtr parametrization;
    KnobStringWPtr distanceAttribute;
    KnobDoubleWPtr pathPosition;
    KnobChoiceWPtr lookAtMode;
    KnobStringWPtr directionAttribute;
    KnobChoiceWPtr lookAtSource;
    KnobStringWPtr lookAtPrim;
    KnobChoiceWPtr lookUpMode;
    KnobStringWPtr upAttribute;
    KnobDoubleWPtr roll;
};

USDConstraint::USDConstraint(NodePtr node)
    : NativeEffectBase(node)
    , _knobs(new Knobs())
{
}

USDConstraint::~USDConstraint()
{
}

const NodeSpec*
USDConstraint::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDConstraint::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    Knobs& k = *_knobs;

    const auto makeChoice = [this, &page](const char* name,
                                          const QString& label,
                                          const QString& tooltip,
                                          const std::vector<Option>& options,
                                          int defaultIndex) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(tooltip);
        knob->populateChoices(makeOptions(options));
        knob->setDefaultValue(defaultIndex);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto makeBool = [this, &page](const char* name,
                                        const QString& label,
                                        const QString& tooltip,
                                        bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(tooltip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto makeDouble = [this, &page](const char* name,
                                          const QString& label,
                                          const QString& tooltip,
                                          int dimensions,
                                          const std::vector<double>& defaults,
                                          bool animatable) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label, dimensions);
        knob->setName(name);
        knob->setHintToolTip(tooltip);
        for (int d = 0; d < dimensions; ++d) {
            knob->setDefaultValue((d < (int)defaults.size()) ? defaults[d] : 0., d);
        }
        knob->setAnimationEnabled(animatable);
        page->addKnob(knob);

        return knob;
    };
    const auto makePrimPath = [this, &page](const char* name,
                                            const QString& label,
                                            const QString& tooltip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(tooltip);
        knob->setAnimationEnabled(false);
        knob->setPrimPathHint(KnobString::ePrimPathHintPath);
        page->addKnob(knob);

        return knob;
    };
    const auto makeString = [this, &page](const char* name,
                                          const QString& label,
                                          const QString& tooltip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(tooltip);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    k.type = makeChoice(kUSDConstraintParamType, tr("Type"),
                        tr("How the matched prims are attached to the target."),
                        {
                            { "parent", "Parent", "The prims follow the target as if they were parented to it." },
                            { "aim", "Aim", "The prims turn to look at the target." },
                            { "followPath", "Follow Path", "The prims move along a BasisCurves target." },
                        },
                        (int)eTypeParent);

    k.primPattern.create(this, page, kUSDConstraintParamPrimPattern, tr("Prim Pattern"),
                         tr("The prims to constrain. Only prims that can hold a transform match."));

    k.targetSource = makeChoice(kUSDConstraintParamTargetSource, tr("Target Source"),
                                tr("Where the target comes from."),
                                {
                                    { "firstInput", "First Input", "Target Prim is read from the Scene input." },
                                    { "secondInput", "Second Input", "Target Prim is read from the Target input, whose world "
                                                                     "space is taken to be the Scene input's." },
                                    { "position", "Position", "The target is Target Position, a point in world space. Aim "
                                                              "only." },
                                },
                                (int)eTargetSourceFirstInput);

    k.targetPrim = makePrimPath(kUSDConstraintParamTargetPrim, tr("Target Prim"),
                                tr("The prim the matched prims are attached to, such as /World/Rig/Hand. Its world "
                                   "transform is read at every frame; a prim inside an unloaded payload is not loaded to "
                                   "find it."));

    k.hideTarget = makeBool(kUSDConstraintParamHideTarget, tr("Hide Target"),
                            tr("Makes the target prim invisible in the output when it comes from the First Input."),
                            false);

    k.position = makeBool(kUSDConstraintParamPosition, tr("Position"),
                          tr("The prims take their position from the target. Off, they keep their own."), true);
    k.rotation = makeBool(kUSDConstraintParamRotation, tr("Rotation"),
                          tr("The prims take their rotation from the target. Off, they keep their own."), true);
    k.scale = makeBool(kUSDConstraintParamScale, tr("Scale"),
                       tr("The prims take their scale from the target. Off, they keep their own."), true);
    k.shear = makeBool(kUSDConstraintParamShear, tr("Shear"),
                       tr("The prims take their shear from the target. Off, they keep their own."), true);

    k.maintainOffset = makeBool(kUSDConstraintParamMaintainOffset, tr("Maintain Offset"),
                                tr("Keeps each prim where it is at Reference Frame and moves it with the target from "
                                   "there, rather than snapping it onto the target. Changing Type sets it to the Type's "
                                   "default: on for Parent, off for Follow Path."),
                                true);

    double firstFrame = 1., lastFrame = 1.;
    AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        app->getProject()->getFrameRange(&firstFrame, &lastFrame);
    }
    k.referenceFrame = makeDouble(kUSDConstraintParamReferenceFrame, tr("Reference Frame"),
                                  tr("The frame Maintain Offset measures each prim's offset from the target at. A frame "
                                     "outside the project range is read from the scene all the same."),
                                  1, { firstFrame }, false);

    k.targetOffset = makeDouble(kUSDConstraintParamTargetOffset, tr("Target Offset"),
                                tr("A translation in the target's own space applied to the target before the prims "
                                   "follow it."),
                                3, { 0., 0., 0. }, true);

    k.relativeOffset = makeBool(kUSDConstraintParamRelativeOffset, tr("Relative Offset"),
                                tr("Reads the target at a shifted time, so the prims lag behind or lead it."), false);
    k.offsetMethod = makeChoice(kUSDConstraintParamOffsetMethod, tr("Offset Method"),
                                tr("How the time shift of Relative Offset is given."),
                                {
                                    { "byFrame", "By Frame", "The shift is Offset Frame, in frames." },
                                    { "byTime", "By Time", "The shift is Offset Time, in seconds." },
                                },
                                (int)eOffsetMethodByFrame);
    k.offsetFrame = makeDouble(kUSDConstraintParamOffsetFrame, tr("Offset Frame"),
                               tr("Frames added to the current frame to read the target at: negative lags behind it, "
                                  "positive leads it."),
                               1, { 0. }, true);
    k.integerFrames = makeBool(kUSDConstraintParamIntegerFrames, tr("Integer Frames"),
                               tr("Rounds Offset Frame to a whole number of frames."), true);
    k.offsetTime = makeDouble(kUSDConstraintParamOffsetTime, tr("Offset Time"),
                              tr("Seconds added to the current time to read the target at: negative lags behind it, "
                                 "positive leads it."),
                              1, { 0. }, true);

    k.targetPosition = makeDouble(kUSDConstraintParamTargetPosition, tr("Target Position"),
                                  tr("The point in world space the prims look at when Target Source is Position."),
                                  3, { 0., 0., 0. }, true);
    k.lookAtAxis = makeChoice(kUSDConstraintParamLookAtAxis, tr("Look At Axis"),
                              tr("The prim's axis that is turned towards the target."),
                              axisOptions(), (int)SceneConstraintMath::eAxisNegativeZ);
    k.lookUpAxis = makeChoice(kUSDConstraintParamLookUpAxis, tr("Look Up Axis"),
                              tr("The prim's axis that is turned towards the up vector. It must not lie on the line of "
                                 "Look At Axis."),
                              axisOptions(), (int)SceneConstraintMath::eAxisPositiveY);
    k.upVectorMode = makeChoice(kUSDConstraintParamUpVectorMode, tr("Up Vector Mode"),
                                tr("The direction Look Up Axis is turned towards."),
                                {
                                    { "xAxis", "X Axis", "The world X axis." },
                                    { "yAxis", "Y Axis", "The world Y axis." },
                                    { "zAxis", "Z Axis", "The world Z axis." },
                                    { "fromPrimitive", "From Primitive", "From the prim towards Up Prim's origin." },
                                    { "custom", "Custom", "Up Vector, in world space." },
                                },
                                (int)eUpVectorModeYAxis);
    k.upVector = makeDouble(kUSDConstraintParamUpVector, tr("Up Vector"),
                            tr("The up direction in world space when the up mode is Custom."),
                            3, { 0., 1., 0. }, true);
    k.upSource = makeChoice(kUSDConstraintParamUpSource, tr("Up Source"),
                            tr("Which input Up Prim is read from."),
                            inputSourceOptions(), (int)eInputSourceFirstInput);
    k.upPrim = makePrimPath(kUSDConstraintParamUpPrim, tr("Up Prim"),
                            tr("The prim whose origin the prims' Look Up Axis is turned towards when the up mode is "
                               "From Primitive."));
    k.twist = makeDouble(kUSDConstraintParamTwist, tr("Twist"),
                         tr("A turn about the look-at direction, in degrees."),
                         1, { 0. }, true);

    k.parametrization = makeChoice(kUSDConstraintParamParametrization, tr("Parametrization"),
                                   tr("How Path Position places the prims along the curve."),
                                   {
                                       { "normalizedDistance", "Normalized Distance", "0 is the curve's start and 1 its end, "
                                                                                      "evenly by length." },
                                       { "normalizedKnots", "Normalized Knots", "0 is the first point and 1 the last, "
                                                                                "evenly by point." },
                                       { "distanceFromStart", "Distance From Start", "A length along the curve from its "
                                                                                     "start." },
                                       { "distanceFromEnd", "Distance From End", "A length along the curve back from its "
                                                                                 "end." },
                                       { "distancePointAttribute", "Distance Point Attribute", "A value of Distance "
                                                                                               "Attribute, searched "
                                                                                               "along the curve." },
                                   },
                                   (int)eParametrizationNormalizedDistance);
    k.distanceAttribute = makeString(kUSDConstraintParamDistanceAttribute, tr("Distance Attribute"),
                                     tr("The primvar of the curve whose values Path Position is searched in: a float "
                                        "primvar, or the X of a float3 one."));
    k.pathPosition = makeDouble(kUSDConstraintParamPathPosition, tr("Path Position"),
                                tr("Where along the curve the prims sit, in the units Parametrization gives."),
                                1, { 0. }, true);
    k.lookAtMode = makeChoice(kUSDConstraintParamLookAtMode, tr("Look At Mode"),
                              tr("Which way Look At Axis points as the prims move along the curve."),
                              {
                                  { "none", "None", "The prims keep their own rotation." },
                                  { "alongPath", "Along Path", "Along the curve's direction of travel." },
                                  { "directionAttribute", "Direction Attribute From Path", "Along Direction Attribute, a "
                                                                                           "vector primvar of the "
                                                                                           "curve." },
                                  { "fromPrimitive", "From Primitive", "Towards Look At Prim's origin." },
                              },
                              (int)eLookAtModeAlongPath);
    k.directionAttribute = makeString(kUSDConstraintParamDirectionAttribute, tr("Direction Attribute"),
                                      tr("The vector primvar of the curve Look At Axis follows."));
    k.lookAtSource = makeChoice(kUSDConstraintParamLookAtSource, tr("Look At Source"),
                                tr("Which input Look At Prim is read from."),
                                inputSourceOptions(), (int)eInputSourceFirstInput);
    k.lookAtPrim = makePrimPath(kUSDConstraintParamLookAtPrim, tr("Look At Prim"),
                                tr("The prim whose origin Look At Axis points at when Look At Mode is From Primitive."));
    k.lookUpMode = makeChoice(kUSDConstraintParamLookUpMode, tr("Look Up Mode"),
                              tr("The direction Look Up Axis is turned towards as the prims move along the curve."),
                              {
                                  { "upAttribute", "Up Attribute From Path", "Up Attribute, a vector primvar of the "
                                                                             "curve." },
                                  { "alongPath", "Along Path", "The curve's direction of travel." },
                                  { "xAxis", "X Axis", "The world X axis." },
                                  { "yAxis", "Y Axis", "The world Y axis." },
                                  { "zAxis", "Z Axis", "The world Z axis." },
                                  { "fromPrimitive", "From Primitive", "From the prim towards Up Prim's origin." },
                                  { "custom", "Custom", "Up Vector, in world space." },
                              },
                              (int)eLookUpModeYAxis);
    k.upAttribute = makeString(kUSDConstraintParamUpAttribute, tr("Up Attribute"),
                               tr("The vector primvar of the curve Look Up Axis is turned towards."));
    k.roll = makeDouble(kUSDConstraintParamRoll, tr("Roll"),
                        tr("A turn about the look-at direction, in degrees, to bank the prims."),
                        1, { 0. }, true);

    refreshKnobVisibility();
} // USDConstraint::initializeKnobs

USDConstraint::TypeEnum
USDConstraint::getType() const
{
    KnobChoicePtr type = _knobs->type.lock();
    const int value = type ? type->getValue() : (int)eTypeParent;

    if ((value == (int)eTypeAim) || (value == (int)eTypeFollowPath)) {
        return (TypeEnum)value;
    }

    return eTypeParent;
}

std::string
USDConstraint::getBaseOpName() const
{
    return kOpPrefix + getScriptName_mt_safe();
}

void
USDConstraint::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    // The op name is the node's name: the layer must be authored again under the new one.
    invalidateSceneLayer();
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
}

void
USDConstraint::appendNodeContentHash(ContentHasher& h) const
{
    h.appendString(getBaseOpName());
}

void
USDConstraint::onKnobsLoaded()
{
    refreshKnobVisibility();
}

void
USDConstraint::refreshKnobVisibility()
{
    const Knobs& k = *_knobs;
    const auto choiceOf = [](const KnobChoiceWPtr& knob) {
        KnobChoicePtr locked = knob.lock();

        return locked ? locked->getValue() : 0;
    };
    const auto boolOf = [](const KnobBoolWPtr& knob) {
        KnobBoolPtr locked = knob.lock();

        return locked && locked->getValue();
    };
    const auto show = [](const auto& knob,
                         bool visible) {
        auto locked = knob.lock();
        if (locked) {
            locked->setSecret(!visible);
        }
    };

    const TypeEnum type = getType();
    const bool parent = (type == eTypeParent);
    const bool aim = (type == eTypeAim);
    const bool followPath = (type == eTypeFollowPath);
    const int targetSource = choiceOf(k.targetSource);
    const bool fromPosition = (targetSource == (int)eTargetSourcePosition);
    const bool maintainOffset = boolOf(k.maintainOffset);
    const bool relativeOffset = boolOf(k.relativeOffset);
    const bool byFrame = (choiceOf(k.offsetMethod) == (int)eOffsetMethodByFrame);
    const int upVectorMode = choiceOf(k.upVectorMode);
    const int lookAtMode = choiceOf(k.lookAtMode);
    const int lookUpMode = choiceOf(k.lookUpMode);
    const bool followOrients = followPath && (lookAtMode != (int)eLookAtModeNone);
    const bool upFromPrimitive = (aim && (upVectorMode == (int)eUpVectorModeFromPrimitive)) || (followOrients && (lookUpMode == (int)eLookUpModeFromPrimitive));
    const bool upCustom = (aim && (upVectorMode == (int)eUpVectorModeCustom)) || (followOrients && (lookUpMode == (int)eLookUpModeCustom));

    show(k.targetPrim, !fromPosition);
    show(k.hideTarget, targetSource == (int)eTargetSourceFirstInput);

    show(k.position, parent);
    show(k.rotation, parent);
    show(k.scale, parent);
    show(k.shear, parent);
    show(k.maintainOffset, parent || followPath);
    show(k.referenceFrame, (parent || followPath) && maintainOffset);
    show(k.targetOffset, (parent || aim) && !fromPosition);
    show(k.relativeOffset, parent);
    show(k.offsetMethod, parent && relativeOffset);
    show(k.offsetFrame, parent && relativeOffset && byFrame);
    show(k.integerFrames, parent && relativeOffset && byFrame);
    show(k.offsetTime, parent && relativeOffset && !byFrame);

    show(k.targetPosition, aim && fromPosition);
    show(k.lookAtAxis, aim || followOrients);
    show(k.lookUpAxis, aim || followOrients);
    show(k.upVectorMode, aim);
    show(k.upVector, upCustom);
    show(k.upSource, upFromPrimitive);
    show(k.upPrim, upFromPrimitive);
    show(k.twist, aim);

    show(k.parametrization, followPath);
    show(k.distanceAttribute, followPath && (choiceOf(k.parametrization) == (int)eParametrizationDistancePointAttribute));
    show(k.pathPosition, followPath);
    show(k.lookAtMode, followPath);
    show(k.directionAttribute, followPath && (lookAtMode == (int)eLookAtModeDirectionAttribute));
    show(k.lookAtSource, followPath && (lookAtMode == (int)eLookAtModeFromPrimitive));
    show(k.lookAtPrim, followPath && (lookAtMode == (int)eLookAtModeFromPrimitive));
    show(k.lookUpMode, followOrients);
    show(k.upAttribute, followOrients && (lookUpMode == (int)eLookUpModeUpAttribute));
    show(k.roll, followOrients);
} // USDConstraint::refreshKnobVisibility

bool
USDConstraint::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    const Knobs& knobs = *_knobs;
    const auto is = [k](const auto& knob) {
        return k == knob.lock().get();
    };

    if (is(knobs.type)) {
        refreshKnobVisibility();
        const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonNatronInternalEdited);
        NodePtr node = getNode();
        AppInstancePtr app = getApp();
        const bool loading = !node || !node->isNodeCreated() || (app && app->getProject() && app->getProject()->isLoadingProject());
        UndoRecorderPtr recorder = app ? app->getUndoRecorder() : UndoRecorderPtr();
        // Undo and redo replay Type with an edit reason, but Maintain Offset comes back from its own
        // record, so resetting it there would overwrite the value being restored.
        const bool replaying = app && (app->isReplayingUndo() || (recorder && recorder->isReplaying()));
        KnobBoolPtr maintainOffset = knobs.maintainOffset.lock();
        // A project or preset keeps the value it saved; only an edit of Type resets it.
        if (edited && !loading && !replaying && maintainOffset) {
            const bool wanted = (getType() == eTypeParent);
            if (maintainOffset->getValue() != wanted) {
                // A command pushed while the Type edit's command runs is executed but dropped from
                // the history, so the reset is recorded into the running entry instead.
                recordKnobEdit(maintainOffset);
                maintainOffset->setValueFromPlugin(wanted, ViewSpec::all(), 0);
            }
        }

        return true;
    }
    if (is(knobs.targetSource) || is(knobs.maintainOffset) || is(knobs.relativeOffset) || is(knobs.offsetMethod) || is(knobs.upVectorMode)
        || is(knobs.parametrization) || is(knobs.lookAtMode) || is(knobs.lookUpMode)) {
        refreshKnobVisibility();

        return true;
    }

    return false;
}

StatusEnum
USDConstraint::renderScene(const SceneRenderActionArgs& args,
                           ScenePayload* outputScene,
                           std::string* errorMessage)
{
    const auto fail = [this, errorMessage]() {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };
    // Taken before any knob is read, so that an edit landing during the reads moves the key
    // emitSceneLayer() takes past this one and the matrices read are not memoized under it.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        if (errorMessage->empty()) {
            *errorMessage = tr("Could not key the node's layer.").toStdString();
        }

        return fail();
    }

    const Knobs& k = *_knobs;
    KnobChoicePtr targetSourceKnob = k.targetSource.lock();
    KnobStringPtr targetPrimKnob = k.targetPrim.lock();
    KnobBoolPtr hideTargetKnob = k.hideTarget.lock();
    KnobBoolPtr positionKnob = k.position.lock();
    KnobBoolPtr rotationKnob = k.rotation.lock();
    KnobBoolPtr scaleKnob = k.scale.lock();
    KnobBoolPtr shearKnob = k.shear.lock();
    KnobBoolPtr maintainOffsetKnob = k.maintainOffset.lock();
    KnobDoublePtr referenceFrameKnob = k.referenceFrame.lock();
    KnobDoublePtr targetOffsetKnob = k.targetOffset.lock();
    KnobBoolPtr relativeOffsetKnob = k.relativeOffset.lock();
    KnobChoicePtr offsetMethodKnob = k.offsetMethod.lock();
    KnobDoublePtr offsetFrameKnob = k.offsetFrame.lock();
    KnobBoolPtr integerFramesKnob = k.integerFrames.lock();
    KnobDoublePtr offsetTimeKnob = k.offsetTime.lock();
    KnobDoublePtr targetPositionKnob = k.targetPosition.lock();
    KnobChoicePtr lookAtAxisKnob = k.lookAtAxis.lock();
    KnobChoicePtr lookUpAxisKnob = k.lookUpAxis.lock();
    KnobChoicePtr upVectorModeKnob = k.upVectorMode.lock();
    KnobDoublePtr upVectorKnob = k.upVector.lock();
    KnobChoicePtr upSourceKnob = k.upSource.lock();
    KnobStringPtr upPrimKnob = k.upPrim.lock();
    KnobDoublePtr twistKnob = k.twist.lock();
    KnobChoicePtr parametrizationKnob = k.parametrization.lock();
    KnobStringPtr distanceAttributeKnob = k.distanceAttribute.lock();
    KnobDoublePtr pathPositionKnob = k.pathPosition.lock();
    KnobChoicePtr lookAtModeKnob = k.lookAtMode.lock();
    KnobStringPtr directionAttributeKnob = k.directionAttribute.lock();
    KnobChoicePtr lookAtSourceKnob = k.lookAtSource.lock();
    KnobStringPtr lookAtPrimKnob = k.lookAtPrim.lock();
    KnobChoicePtr lookUpModeKnob = k.lookUpMode.lock();
    KnobStringPtr upAttributeKnob = k.upAttribute.lock();
    KnobDoublePtr rollKnob = k.roll.lock();
    if (!parametrizationKnob || !distanceAttributeKnob || !pathPositionKnob || !lookAtModeKnob || !directionAttributeKnob || !lookAtSourceKnob || !lookAtPrimKnob || !lookUpModeKnob
        || !upAttributeKnob || !rollKnob || !targetPositionKnob || !lookAtAxisKnob || !lookUpAxisKnob || !upVectorModeKnob || !upVectorKnob || !upSourceKnob || !upPrimKnob || !twistKnob
        || !targetSourceKnob || !targetPrimKnob || !hideTargetKnob || !positionKnob || !rotationKnob || !scaleKnob || !shearKnob || !maintainOffsetKnob || !referenceFrameKnob
        || !targetOffsetKnob || !relativeOffsetKnob || !offsetMethodKnob || !offsetFrameKnob || !integerFramesKnob || !offsetTimeKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    const ScenePayload upstream = args.getInputScene(kUSDConstraintInputScene);
    const std::string pattern = k.primPattern.getExpression();
    if (!PrimSelector::validate(pattern, errorMessage)) {
        return fail();
    }
    const bool aim = (getType() == eTypeAim);
    const bool follow = (getType() == eTypeFollowPath);
    const bool parent = (getType() == eTypeParent);
    const int targetSource = targetSourceKnob->getValue();
    const bool fromPosition = (targetSource == (int)eTargetSourcePosition);
    if (fromPosition && !aim) {
        *errorMessage = tr("Target Source Position is only for the Aim type: Parent and Follow Path read a target prim.").toStdString();

        return fail();
    }
    const bool fromSecondInput = (targetSource == (int)eTargetSourceSecondInput);
    if (fromSecondInput && !getInput(kUSDConstraintInputTarget)) {
        *errorMessage = tr("Target Source is Second Input but the Target input is not connected").toStdString();

        return fail();
    }
    const SceneConstraintMath::AxisEnum lookAtAxis = (SceneConstraintMath::AxisEnum)lookAtAxisKnob->getValue();
    const SceneConstraintMath::AxisEnum lookUpAxis = (SceneConstraintMath::AxisEnum)lookUpAxisKnob->getValue();
    const int parametrization = parametrizationKnob->getValue();
    const bool distanceMode = follow && (parametrization == (int)eParametrizationDistancePointAttribute);
    const int lookAtMode = lookAtModeKnob->getValue();
    const int lookUpMode = lookUpModeKnob->getValue();
    const bool orient = follow && (lookAtMode != (int)eLookAtModeNone);
    const std::string distanceAttribute = distanceAttributeKnob->getValue();
    const std::string directionAttribute = directionAttributeKnob->getValue();
    const std::string upAttribute = upAttributeKnob->getValue();
    if (distanceMode && distanceAttribute.empty()) {
        *errorMessage = tr("Parametrization is Distance Point Attribute but Distance Attribute is empty.").toStdString();

        return fail();
    }
    if (orient && (lookAtMode == (int)eLookAtModeDirectionAttribute) && directionAttribute.empty()) {
        *errorMessage = tr("Look At Mode is Direction Attribute From Path but Direction Attribute is empty.").toStdString();

        return fail();
    }
    if (orient && (lookUpMode == (int)eLookUpModeUpAttribute) && upAttribute.empty()) {
        *errorMessage = tr("Look Up Mode is Up Attribute From Path but Up Attribute is empty.").toStdString();

        return fail();
    }
    if ((aim || orient) && SceneConstraintMath::axesParallel(lookAtAxis, lookUpAxis)) {
        *errorMessage = tr("Look At Axis and Look Up Axis lie on the same line, so the roll about the look direction is undefined. "
                           "Choose two different axes.")
                            .toStdString();

        return fail();
    }
    const int upVectorMode = upVectorModeKnob->getValue();
    const bool upFromPrimitive = (aim && (upVectorMode == (int)eUpVectorModeFromPrimitive)) || (orient && (lookUpMode == (int)eLookUpModeFromPrimitive));
    const bool upFromSecondInput = upFromPrimitive && (upSourceKnob->getValue() == (int)eInputSourceSecondInput);
    if (upFromSecondInput && !getInput(kUSDConstraintInputTarget)) {
        *errorMessage = tr("Up Source is Second Input but the Target input is not connected").toStdString();

        return fail();
    }
    const bool lookAtFromPrimitive = orient && (lookAtMode == (int)eLookAtModeFromPrimitive);
    const bool lookAtFromSecondInput = lookAtFromPrimitive && (lookAtSourceKnob->getValue() == (int)eInputSourceSecondInput);
    if (lookAtFromSecondInput && !getInput(kUSDConstraintInputTarget)) {
        *errorMessage = tr("Look At Source is Second Input but the Target input is not connected").toStdString();

        return fail();
    }

    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    PrimRef target;
    target.label = tr("Target Prim");
    target.second = fromSecondInput;
    PrimRef up;
    up.label = tr("Up Prim");
    up.second = upFromSecondInput;
    PrimRef lookAt;
    lookAt.label = tr("Look At Prim");
    lookAt.second = lookAtFromSecondInput;
    std::vector<PrimRef*> refs;
    if (!fromPosition) {
        refs.push_back(&target);
    }
    if (lookAtFromPrimitive) {
        refs.push_back(&lookAt);
    }
    if (upFromPrimitive) {
        refs.push_back(&up);
    }
    const std::pair<PrimRef*, KnobStringPtr> refKnobs[] = { { &target, targetPrimKnob }, { &lookAt, lookAtPrimKnob }, { &up, upPrimKnob } };
    for (const auto& entry : refKnobs) {
        if (std::find(refs.begin(), refs.end(), entry.first) == refs.end()) {
            continue;
        }
        if (entry.second->getValue().empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning,
                                 tr("%1 is empty, so nothing is constrained and the scene is passed through unchanged.").arg(entry.first->label).toStdString());

            return eStatusOK;
        }
        if (!SceneNodeAuthoring::getPrimPath(entry.second, &entry.first->path, errorMessage)) {
            return fail();
        }
    }

    SceneQueryPool::Lease lease;
    SceneNodeAuthoring::PatternMatches found;
    const SceneNodeAuthoring::PatternFilter xformable = [](const PXR_NS::UsdPrim& prim) {
        return prim.IsA<PXR_NS::UsdGeomXformable>();
    };
    if (!SceneNodeAuthoring::matchPattern(&_patternMatches, upstream, pattern, args.context, 0, xformable, &lease, &found, errorMessage)) {
        return fail();
    }
    const std::vector<PXR_NS::SdfPath> matches = found.paths;
    if (matches.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMatch(pattern, found,
                                                                 tr("only prims that can hold a transform match, and the scene is "
                                                                    "passed through unchanged")
                                                                     .toStdString()));

        return eStatusOK;
    }

    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }

        return fail();
    }

    const ScenePayload targetInputScene = (fromSecondInput || upFromSecondInput || lookAtFromSecondInput) ? args.getInputScene(kUSDConstraintInputTarget) : ScenePayload();
    SceneQueryPool::Lease targetLease;
    PXR_NS::UsdStageRefPtr targetInputStage;
    if (!targetInputScene.isEmpty()) {
        targetLease = SceneQueryPool::instance().borrow(targetInputScene, args.getInputContext(kUSDConstraintInputTarget).loadSet, errorMessage);
        targetInputStage = targetLease.getStage();
        if (!targetInputStage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the Target input's scene.").toStdString();
            }

            return fail();
        }
    }
    for (PrimRef* ref : refs) {
        ref->scene = ref->second ? targetInputScene : upstream;
        const PXR_NS::UsdStageRefPtr refStage = ref->second ? targetInputStage : stage;
        const std::string unusable = describeUnusableTarget(refStage, ref->path, ref->label);
        if (!unusable.empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning, unusable);

            return eStatusOK;
        }
        if (!ref->second) {
            for (const PXR_NS::SdfPath& match : matches) {
                if (ref->path.HasPrefix(match)) {
                    *errorMessage = tr("%1 %2 is the matched prim %3 or lies under it, so the constraint would move its own %4.")
                                        .arg(ref->label, QString::fromStdString(ref->path.GetString()), QString::fromStdString(match.GetString()),
                                             (ref == &target) ? tr("target") : ((ref == &lookAt) ? tr("look at prim") : tr("up prim")))
                                        .toStdString();

                    return fail();
                }
            }
        }
        ref->prim = refStage->GetPrimAtPath(ref->path);
    }

    const std::string baseOpName = getBaseOpName();
    std::vector<PXR_NS::UsdPrim> sources;
    std::vector<PXR_NS::TfToken> opNames;
    for (const PXR_NS::SdfPath& path : matches) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        sources.push_back(prim);
        opNames.push_back(PXR_NS::TfToken(SceneNodeAuthoring::getFreeOpName(prim, baseOpName)));
    }

    SceneConstraintMath::ParentComponents components;
    components.position = positionKnob->getValue();
    components.rotation = rotationKnob->getValue();
    components.scale = scaleKnob->getValue();
    components.shear = shearKnob->getValue();
    const bool allComponents = components.position && components.rotation && components.scale && components.shear;
    const bool maintainOffset = !aim && maintainOffsetKnob->getValue();
    const bool relativeOffset = parent && relativeOffsetKnob->getValue();
    const bool byFrame = (offsetMethodKnob->getValue() == (int)eOffsetMethodByFrame);
    const bool integerFrames = integerFramesKnob->getValue();
    const double fps = layerKey.framesPerSecond;
    // A target in the Target input is not in the output, so there is nothing to hide.
    const bool hideTarget = hideTargetKnob->getValue() && !fromSecondInput && !fromPosition;

    const auto targetFrameAt = [&](double frame) {
        if (!relativeOffset) {
            return frame;
        }
        if (byFrame) {
            const double shift = offsetFrameKnob->getValueAtTime(frame);

            return frame + (integerFrames ? std::round(shift) : shift);
        }

        return frame + offsetTimeKnob->getValueAtTime(frame) * fps;
    };
    const auto targetOffsetAt = [&](double frame) {
        return PXR_NS::GfVec3d(targetOffsetKnob->getValueAtTime(frame, 0),
                               targetOffsetKnob->getValueAtTime(frame, 1),
                               targetOffsetKnob->getValueAtTime(frame, 2));
    };
    const auto sourceTime = [&](double frame) {
        return PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(upstream, frame, fps));
    };
    const auto refTime = [&](const PrimRef& ref, double frame) {
        return PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(ref.scene, frame, fps));
    };
    const auto targetPositionAt = [&](double frame) {
        return PXR_NS::GfVec3d(targetPositionKnob->getValueAtTime(frame, 0),
                               targetPositionKnob->getValueAtTime(frame, 1),
                               targetPositionKnob->getValueAtTime(frame, 2));
    };
    const auto upVectorAt = [&](double frame) {
        return PXR_NS::GfVec3d(upVectorKnob->getValueAtTime(frame, 0),
                               upVectorKnob->getValueAtTime(frame, 1),
                               upVectorKnob->getValueAtTime(frame, 2));
    };

    bool varying = relativeOffset;
    bool pathVaries = false;
    if (follow) {
        PXR_NS::UsdGeomXformCache probe;
        pathVaries = attributesMightVary(target.prim) || worldMightVary(&probe, target.prim);
        varying = pathVaries || SceneNodeAuthoring::isAnimated(pathPositionKnob) || SceneNodeAuthoring::isAnimated(rollKnob)
            || (orient && (lookUpMode == (int)eLookUpModeCustom) && SceneNodeAuthoring::isAnimated(upVectorKnob));
    } else if (aim) {
        varying = SceneNodeAuthoring::isAnimated(twistKnob) || (fromPosition ? SceneNodeAuthoring::isAnimated(targetPositionKnob) : SceneNodeAuthoring::isAnimated(targetOffsetKnob))
            || ((upVectorMode == (int)eUpVectorModeCustom) && SceneNodeAuthoring::isAnimated(upVectorKnob));
    } else {
        varying = varying || SceneNodeAuthoring::isAnimated(targetOffsetKnob);
    }
    for (const PrimRef* ref : refs) {
        if (!varying) {
            PXR_NS::UsdGeomXformCache probe;
            varying = worldMightVary(&probe, ref->prim);
        }
    }
    // Every mode reads the source's world: the authored op is the change from it to the result.
    if (!varying) {
        PXR_NS::UsdGeomXformCache probe;
        for (const PXR_NS::UsdPrim& prim : sources) {
            if (worldMightVary(&probe, prim)) {
                varying = true;
                break;
            }
        }
    }

    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);
    if (!varying) {
        frames.resize(1);
    }

    std::vector<PXR_NS::GfMatrix4d> offsets(sources.size(), PXR_NS::GfMatrix4d(1.));
    std::vector<PXR_NS::GfMatrix4d> previousRotations(sources.size(), PXR_NS::GfMatrix4d(1.));
    bool referenceDegenerate = false;
    SceneCurvePath path;
    bool pathLoaded = false;
    bool distanceNotIncreasing = false;
    const auto loadPath = [&](double frame, SceneCurvePath* into) {
        const PXR_NS::UsdTimeCode time = refTime(target, frame);
        PXR_NS::UsdGeomXformCache cache(time);
        std::string error;
        bool ok = SceneCurvePath::build(target.prim, time, cache, into, &error);
        ok = ok && (!distanceMode || into->loadDistanceAttribute(target.prim, distanceAttribute, time, &error));
        ok = ok && !(orient && (lookAtMode == (int)eLookAtModeDirectionAttribute) && !into->loadDirectionPrimvar(target.prim, directionAttribute, time, &error));
        ok = ok && !(orient && (lookUpMode == (int)eLookUpModeUpAttribute) && !into->loadDirectionPrimvar(target.prim, upAttribute, time, &error));
        if (!ok) {
            *errorMessage = tr("%1: %2").arg(QString::fromStdString(target.path.GetString()), QString::fromStdString(error)).toStdString();
        } else if (distanceMode && into->distanceAttributeNotIncreasing()) {
            distanceNotIncreasing = true;
        }

        return ok;
    };
    struct Placement {
        PXR_NS::GfVec3d position { 0. };
        PXR_NS::GfVec3d direction { 0. };
        PXR_NS::GfVec3d up { 0. };
    };
    const auto place = [&](const SceneCurvePath& from, double frame, Placement* out) {
        const double value = pathPositionKnob->getValueAtTime(frame, 0);
        SceneCurvePath::Sample sample;
        if (distanceMode) {
            if (!from.sampleDistanceAttribute(value, &sample)) {
                *errorMessage = tr("Distance Attribute %1 could not be read from %2.").arg(QString::fromStdString(distanceAttribute), QString::fromStdString(target.path.GetString())).toStdString();

                return false;
            }
        } else {
            sample = from.sample((SceneCurvePath::Parametrization)parametrization, value);
        }
        out->position = sample.position;
        if (!orient) {
            return true;
        }
        switch ((LookAtModeEnum)lookAtMode) {
        case eLookAtModeNone:
            break;
        case eLookAtModeAlongPath:
            out->direction = sample.tangent;
            break;
        case eLookAtModeDirectionAttribute:
            from.direction(directionAttribute, sample.u, &out->direction);
            break;
        case eLookAtModeFromPrimitive: {
            PXR_NS::UsdGeomXformCache lookAtCache(refTime(lookAt, frame));
            out->direction = lookAtCache.GetLocalToWorldTransform(lookAt.prim).ExtractTranslation() - sample.position;
            break;
        }
        }
        switch ((LookUpModeEnum)lookUpMode) {
        case eLookUpModeUpAttribute:
            from.direction(upAttribute, sample.u, &out->up);
            break;
        case eLookUpModeAlongPath:
            out->up = sample.tangent;
            break;
        case eLookUpModeXAxis:
            out->up = PXR_NS::GfVec3d(1., 0., 0.);
            break;
        case eLookUpModeYAxis:
            out->up = PXR_NS::GfVec3d(0., 1., 0.);
            break;
        case eLookUpModeZAxis:
            out->up = PXR_NS::GfVec3d(0., 0., 1.);
            break;
        case eLookUpModeFromPrimitive: {
            PXR_NS::UsdGeomXformCache upCache(refTime(up, frame));
            out->up = upCache.GetLocalToWorldTransform(up.prim).ExtractTranslation() - sample.position;
            break;
        }
        case eLookUpModeCustom:
            out->up = upVectorAt(frame);
            break;
        }

        return true;
    };
    // The prim's matrix once placed: its own scale and, without an aim, rotation, at the path position.
    const auto placed = [&](const PXR_NS::GfMatrix4d& base, const Placement& at, double frame, PXR_NS::GfMatrix4d* previousRotation, bool* degenerate) {
        PXR_NS::GfMatrix4d moved = base;
        moved.SetTranslateOnly(at.position);
        if (!orient) {
            return moved;
        }

        return SceneConstraintMath::aimWorld(moved, at.position + at.direction, lookAtAxis, lookUpAxis, at.up, rollKnob->getValueAtTime(frame, 0), *previousRotation, degenerate, previousRotation);
    };

    if (maintainOffset && follow) {
        const double referenceFrame = referenceFrameKnob->getValue();
        SceneCurvePath referencePath;
        Placement at;
        if (!loadPath(referenceFrame, &referencePath) || !place(referencePath, referenceFrame, &at)) {
            return fail();
        }
        PXR_NS::GfMatrix4d referenceRotation(1.);
        const PXR_NS::GfMatrix4d onPath = placed(PXR_NS::GfMatrix4d(1.), at, referenceFrame, &referenceRotation, &referenceDegenerate);
        PXR_NS::UsdGeomXformCache sourceCache(sourceTime(referenceFrame));
        for (std::size_t i = 0; i < sources.size(); ++i) {
            offsets[i] = SceneConstraintMath::maintainOffset(sourceCache.GetLocalToWorldTransform(sources[i]), onPath, PXR_NS::GfVec3d(0.));
            // A degenerate first frame then reproduces each prim as it is at Reference Frame.
            previousRotations[i] = referenceRotation;
        }
    } else if (maintainOffset) {
        const double referenceFrame = referenceFrameKnob->getValue();
        PXR_NS::UsdGeomXformCache sourceCache(sourceTime(referenceFrame));
        PXR_NS::UsdGeomXformCache targetCache(refTime(target, targetFrameAt(referenceFrame)));
        const PXR_NS::GfMatrix4d targetWorld = targetCache.GetLocalToWorldTransform(target.prim);
        const PXR_NS::GfVec3d targetOffset = targetOffsetAt(referenceFrame);
        for (std::size_t i = 0; i < sources.size(); ++i) {
            offsets[i] = SceneConstraintMath::maintainOffset(sourceCache.GetLocalToWorldTransform(sources[i]), targetWorld, targetOffset);
        }
    }

    // matrices[i][f]: match i at frames[f].
    std::vector<std::vector<PXR_NS::GfMatrix4d>> matrices(sources.size());
    std::vector<std::string> singular;
    std::vector<bool> isSingular(sources.size(), false);
    const auto noteSingular = [&](std::size_t i) {
        if (!isSingular[i]) {
            isSingular[i] = true;
            singular.push_back(matches[i].GetString());
        }
    };
    std::vector<std::vector<double>> degenerateFrames(sources.size());
    for (double frame : frames) {
        if (aborted()) {
            return eStatusFailed;
        }
        PXR_NS::UsdGeomXformCache sourceCache(sourceTime(frame));
        if (follow) {
            if ((!pathLoaded || pathVaries) && !loadPath(frame, &path)) {
                return fail();
            }
            pathLoaded = true;
            Placement at;
            if (!place(path, frame, &at)) {
                return fail();
            }
            for (std::size_t i = 0; i < sources.size(); ++i) {
                bool degenerate = false;
                if (maintainOffset) {
                    const PXR_NS::GfMatrix4d onPath = placed(PXR_NS::GfMatrix4d(1.), at, frame, &previousRotations[i], &degenerate);
                    matrices[i].push_back(offsets[i] * onPath);
                } else {
                    const PXR_NS::GfMatrix4d sourceWorld = sourceCache.GetLocalToWorldTransform(sources[i]);
                    if (frame == frames.front()) {
                        previousRotations[i] = SceneConstraintMath::aimSeedRotation(sourceWorld, lookAtAxis, lookUpAxis);
                    }
                    matrices[i].push_back(placed(sourceWorld, at, frame, &previousRotations[i], &degenerate));
                }
                if (degenerate) {
                    degenerateFrames[i].push_back(frame);
                }
            }
            continue;
        }
        if (aim) {
            PXR_NS::GfVec3d targetPoint = targetPositionAt(frame);
            if (!fromPosition) {
                PXR_NS::UsdGeomXformCache targetCache(refTime(target, frame));
                targetPoint = targetCache.GetLocalToWorldTransform(target.prim).Transform(targetOffsetAt(frame));
            }
            PXR_NS::GfVec3d upPoint(0.);
            if (upFromPrimitive) {
                PXR_NS::UsdGeomXformCache upCache(refTime(up, frame));
                upPoint = upCache.GetLocalToWorldTransform(up.prim).ExtractTranslation();
            }
            for (std::size_t i = 0; i < sources.size(); ++i) {
                const PXR_NS::GfMatrix4d sourceWorld = sourceCache.GetLocalToWorldTransform(sources[i]);
                if (frame == frames.front()) {
                    previousRotations[i] = SceneConstraintMath::aimSeedRotation(sourceWorld, lookAtAxis, lookUpAxis);
                }
                PXR_NS::GfVec3d upVector;
                switch ((UpVectorModeEnum)upVectorMode) {
                case eUpVectorModeXAxis:
                    upVector = PXR_NS::GfVec3d(1., 0., 0.);
                    break;
                case eUpVectorModeYAxis:
                    upVector = PXR_NS::GfVec3d(0., 1., 0.);
                    break;
                case eUpVectorModeZAxis:
                    upVector = PXR_NS::GfVec3d(0., 0., 1.);
                    break;
                case eUpVectorModeFromPrimitive:
                    upVector = upPoint - sourceWorld.ExtractTranslation();
                    break;
                case eUpVectorModeCustom:
                    upVector = upVectorAt(frame);
                    break;
                }
                bool degenerate = false;
                matrices[i].push_back(SceneConstraintMath::aimWorld(sourceWorld, targetPoint, lookAtAxis, lookUpAxis, upVector, twistKnob->getValueAtTime(frame), previousRotations[i],
                                                                    &degenerate, &previousRotations[i]));
                if (degenerate) {
                    degenerateFrames[i].push_back(frame);
                }
            }
            continue;
        }
        PXR_NS::UsdGeomXformCache targetCache(refTime(target, targetFrameAt(frame)));
        const PXR_NS::GfMatrix4d targetWorld = targetCache.GetLocalToWorldTransform(target.prim);
        const PXR_NS::GfVec3d targetOffset = targetOffsetAt(frame);
        for (std::size_t i = 0; i < sources.size(); ++i) {
            PXR_NS::GfMatrix4d sourceWorld(1.);
            if (allComponents) {
                matrices[i].push_back(SceneConstraintMath::parentWorld(sourceWorld, targetWorld, components, offsets[i], targetOffset));
                continue;
            }
            sourceWorld = sourceCache.GetLocalToWorldTransform(sources[i]);
            // A singular source or target has no rotation to split: the frame keeps the source as it is.
            bool unsplittable = false;
            matrices[i].push_back(SceneConstraintMath::parentWorld(sourceWorld, targetWorld, components, offsets[i], targetOffset, &unsplittable));
            if (unsplittable) {
                noteSingular(i);
            }
        }
    }

    /*
     * The result is authored as one op appended after the prim's own ops, the change that takes
     * the prim's world on the output to the constrained one. The upstream ops stay in the order
     * with the space they had, so their nodes' handles keep editing their own values and the
     * constrained result follows. A matched ancestor is already where the constraint puts it.
     * A prim whose world cannot be inverted on some frame has no such change: its result goes
     * behind a reset instead.
     */
    std::map<PXR_NS::SdfPath, std::size_t> matchIndex;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        matchIndex[matches[i]] = i;
    }
    std::vector<std::vector<PXR_NS::GfMatrix4d>> authored(sources.size());
    std::vector<bool> resets(sources.size(), false);
    const auto reproduces = [](const PXR_NS::GfMatrix4d& composed, const PXR_NS::GfMatrix4d& wanted) {
        double magnitude = 0.;
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                magnitude = std::max(magnitude, std::abs(wanted[r][c]));
            }
        }
        const double tolerance = 1e-9 * std::max(1., magnitude);
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                if (!(std::abs(composed[r][c] - wanted[r][c]) <= tolerance)) {
                    return false;
                }
            }
        }

        return true;
    };
    for (std::size_t f = 0; f < frames.size(); ++f) {
        if (aborted()) {
            return eStatusFailed;
        }
        PXR_NS::UsdGeomXformCache sourceCache(sourceTime(frames[f]));
        for (std::size_t i = 0; i < sources.size(); ++i) {
            bool resetsStack = false;
            PXR_NS::GfMatrix4d world = sourceCache.GetLocalTransformation(sources[i], &resetsStack);
            for (PXR_NS::UsdPrim at = sources[i].GetParent(); !resetsStack && at && !at.IsPseudoRoot(); at = at.GetParent()) {
                const std::map<PXR_NS::SdfPath, std::size_t>::const_iterator it = matchIndex.find(at.GetPath());
                if (it != matchIndex.end()) {
                    world = world * matrices[it->second][f];
                    break;
                }
                world = world * sourceCache.GetLocalTransformation(at, &resetsStack);
            }
            double determinant = 0.;
            const PXR_NS::GfMatrix4d inverse = world.GetInverse(&determinant);
            const PXR_NS::GfMatrix4d change = matrices[i][f] * inverse;
            // Judged by whether the change brings the world back to the constrained matrix rather
            // than by the determinant, whose size follows the prim's scale: a tiny prim inverts
            // fine, a badly conditioned large one may not.
            if ((determinant == 0.) || !std::isfinite(determinant) || !reproduces(change * world, matrices[i][f])) {
                resets[i] = true;
            }
            authored[i].push_back(change);
        }
    }
    std::vector<PXR_NS::VtTokenArray> opOrders(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (resets[i]) {
            authored[i] = matrices[i];
            opOrders[i].push_back(PXR_NS::UsdGeomXformOpTypes->resetXformStack);
        } else {
            PXR_NS::UsdGeomXformable(sources[i]).GetXformOpOrderAttr().Get(&opOrders[i]);
        }
        opOrders[i].push_back(opNames[i]);
    }
    lease.release();
    targetLease.release();

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendBool(varying);
    facts.appendBool(hideTarget);
    facts.appendString(target.path.GetString());
    facts.appendU64(frames.size());
    for (double frame : frames) {
        facts.appendDouble(frame);
    }
    facts.appendU64(matches.size());
    for (std::size_t i = 0; i < matches.size(); ++i) {
        facts.appendString(matches[i].GetString());
        facts.appendString(opNames[i].GetString());
        facts.appendU64(opOrders[i].size());
        for (const PXR_NS::TfToken& token : opOrders[i]) {
            facts.appendString(token.GetString());
        }
        for (const PXR_NS::GfMatrix4d& matrix : authored[i]) {
            facts.appendBytes(matrix.data(), 16 * sizeof(double));
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = varying;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    reads.lineage = true;

    const double firstSample = frames.front();
    SceneLayerMemo::AuthorFunc author = [this, matches, opNames, opOrders, authored, varying, firstSample, hideTarget, targetPath = target.path](const SceneLayerEdit& edit,
                                                                                                                                                 std::string* error) {
        PXR_NS::UsdStageRefPtr layerStage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!layerStage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (std::size_t i = 0; i < matches.size(); ++i) {
            const PXR_NS::SdfPath& path = matches[i];
            const PXR_NS::TfToken& opName = opNames[i];
            const std::vector<PXR_NS::GfMatrix4d>& values = authored[i];
            PXR_NS::UsdPrim prim = layerStage->OverridePrim(path);
            if (!prim) {
                *error = tr("USD could not author over %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
            const auto matrixAt = [&values, firstSample](double frame) {
                const long long index = std::llround(frame - firstSample);

                return values[(std::size_t)std::clamp<long long>(index, 0, (long long)values.size() - 1)];
            };
            const PXR_NS::UsdAttribute op = prim.CreateAttribute(opName, PXR_NS::SdfValueTypeNames->Matrix4d, false);
            if (!SceneNodeAuthoring::authorValue(op, edit, varying, matrixAt)) {
                *error = tr("USD could not author the transform of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
            const PXR_NS::UsdAttribute orderAttr = prim.CreateAttribute(PXR_NS::UsdGeomTokens->xformOpOrder, PXR_NS::SdfValueTypeNames->TokenArray, false, PXR_NS::SdfVariabilityUniform);
            if (!orderAttr || !orderAttr.Set(opOrders[i])) {
                *error = tr("USD could not author the op order of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
        }

        if (hideTarget) {
            // The layer stage holds a typeless over, so a UsdGeomImageable on it would test false.
            const PXR_NS::UsdPrim hidden = layerStage->OverridePrim(targetPath);
            const PXR_NS::UsdAttribute visibility = hidden ? hidden.CreateAttribute(PXR_NS::UsdGeomTokens->visibility, PXR_NS::SdfValueTypeNames->Token, false) : PXR_NS::UsdAttribute();
            if (!visibility || !visibility.Set(PXR_NS::UsdGeomTokens->invisible)) {
                *error = tr("USD could not hide %1.").arg(QString::fromStdString(targetPath.GetString())).toStdString();

                return false;
            }
        }

        return true;
    };

    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not author the node's layer.").toStdString();
        }

        return fail();
    }

    std::string warnings = SceneNodeAuthoring::describeReferenceWarnings(found);
    if (!singular.empty()) {
        QStringList names;
        for (const std::string& name : singular) {
            names.push_back(QString::fromStdString(name));
        }
        const std::string note = tr("These prims, or their constrained result, have a transform that cannot be split into position, rotation, "
                                    "scale and shear on some frames, which keep the prim's own transform: %1")
                                     .arg(names.join(QString::fromUtf8(", ")))
                                     .toStdString();
        warnings = warnings.empty() ? note : (warnings + "\n" + note);
    }
    for (std::size_t i = 0; i < matches.size(); ++i) {
        if (degenerateFrames[i].empty()) {
            continue;
        }
        const std::string note = tr("%1 has no defined aim on frames %2 (the target is at the prim, or the up direction is zero or parallel to the "
                                    "look direction), so it keeps its orientation from the frame before.")
                                     .arg(QString::fromStdString(matches[i].GetString()), QString::fromStdString(describeFrames(degenerateFrames[i])))
                                     .toStdString();
        warnings = warnings.empty() ? note : (warnings + "\n" + note);
    }
    if (referenceDegenerate) {
        const std::string note = tr("The path has no defined orientation at Reference Frame %1, so Maintain Offset measures the offset from "
                                    "an unturned frame.")
                                     .arg(referenceFrameKnob->getValue())
                                     .toStdString();
        warnings = warnings.empty() ? note : (warnings + "\n" + note);
    }
    if (distanceNotIncreasing) {
        const std::string note = tr("Distance Attribute %1 does not increase along %2, so the first segment that matches Path Position is used.")
                                     .arg(QString::fromStdString(distanceAttribute), QString::fromStdString(target.path.GetString()))
                                     .toStdString();
        warnings = warnings.empty() ? note : (warnings + "\n" + note);
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings);
    }

    return eStatusOK;
} // USDConstraint::renderScene

NATRON_NAMESPACE_EXIT
