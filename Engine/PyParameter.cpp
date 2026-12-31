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

#include "PyParameter.h"

#include <algorithm> // find
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h" // PythonGILUnlocker
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobColorWarpPins.h"
#include "Engine/KnobDriver.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/TimeLine.h"
#include "Engine/UserKnobEdit.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

namespace {

std::string
formatNumber(double value)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%g", value);

    return std::string(text);
}

// The engine would clamp a weight silently; a script gets told, since a weight it computed
// outside the range is more likely a bug than an intent.
bool
checkTangentWeight(double weight,
                   const char* side,
                   const std::string& keyDescription)
{
    if ((weight >= Interpolation::kMinTangentWeight) && (weight <= Interpolation::kMaxTangentWeight)) {
        return true;
    }
    const std::string message = std::string("The ") + side + " weight of " + keyDescription + " must be between " + formatNumber(Interpolation::kMinTangentWeight) + " and " + formatNumber(Interpolation::kMaxTangentWeight) + ", not " + formatNumber(weight) + ".";
    PyErr_SetString(PyExc_ValueError, message.c_str());

    return false;
}

bool
checkTangentDerivative(double derivative,
                       const char* side,
                       const std::string& keyDescription)
{
    if (std::isfinite(derivative)) {
        return true;
    }
    const std::string message = std::string("The ") + side + " derivative of " + keyDescription + " must be finite, not " + formatNumber(derivative) + ".";
    PyErr_SetString(PyExc_ValueError, message.c_str());

    return false;
}

// A roto item's knob has no holder, so the knob alone reads frame 0; a Param fetched through the
// item reads at its node's time, as a node's own Param does.
double
currentTime(const KnobIPtr& knob,
            const NodeWPtr& itemNode)
{
    double time;
    if (KnobHelper::getExpressionEvaluationTime(&time)) {
        return time;
    }
    NodePtr node = itemNode.lock();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (effect && !knob->getHolder()) {
        return effect->getCurrentTime();
    }

    return knob->getCurrentTime();
}

template <typename KnobPtr>
auto
currentValue(const KnobPtr& knob,
             const NodeWPtr& itemNode,
             int dimension)
{
    if (itemNode.expired()) {
        return knob->getValue(dimension);
    }

    return knob->getValueAtTime(currentTime(knob, itemNode), dimension);
}

} // anonymous namespace

bool
checkHolderIsEditable(const KnobHolder* holder)
{
    const EffectInstance* effect = dynamic_cast<const EffectInstance*>(holder);

    if (!effect || effect->getIsEditable()) {
        return true;
    }
    NodePtr node = effect->getNode();
    const std::string message = "The node " + (node ? node->getScriptName_mt_safe() : std::string()) + " stands in for a plug-in that is not installed and is saved back unchanged, so it cannot be modified.";
    PyErr_SetString(PyExc_ValueError, message.c_str());

    return false;
}

void
raiseNoLongerExists(const char* what)
{
    PyErr_Format(PyExc_RuntimeError, "The %s no longer exists.", what);
}

Param::Param(const KnobIPtr& knob)
    : _knob(knob)
{
}

bool
Param::recordEdit(const KnobIPtr& knob) const
{
    return recordPythonKnobEdit(knob, _itemNode.lock());
}

bool
Param::checkIsEditable() const
{
    KnobIPtr knob = getLiveKnob();

    return knob && checkHolderIsEditable(knob->getHolder());
}

Param::~Param()
{
}

Param*
Param::getParent() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    KnobIPtr parent = knob->getParentKnob();

    if (parent) {
        return new Param(parent);
    } else {
        return 0;
    }
}

int
Param::getNumDimensions() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->getDimension();
}

QString
Param::getScriptName() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return QString();
    }
    return QString::fromUtf8( knob->getName().c_str() );
}

QString
Param::getLabel() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return QString();
    }
    return QString::fromUtf8( knob->getLabel().c_str() );
}

QString
Param::getTypeName() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return QString();
    }
    return QString::fromUtf8( knob->typeName().c_str() );
}

QString
Param::getHelp() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return QString();
    }
    return QString::fromUtf8( knob->getHintToolTip().c_str() );
}

void
Param::setHelp(const QString& help)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setHintToolTip( help.toStdString() );
}

bool
Param::getIsVisible() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return !knob->getIsSecret();
}

void
Param::setVisible(bool visible)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->setSecret(!visible);
}

void
Param::setVisibleByDefault(bool visible)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->setSecretByDefault(!visible);
}

bool
Param::getIsEnabled(int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->isEnabled(dimension);
}

void
Param::setEnabled(bool enabled,
                  int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->setEnabled(dimension, enabled);
}

void
Param::setEnabledByDefault(bool enabled)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->setDefaultAllDimensionsEnabled(enabled);
}

bool
Param::getIsPersistent() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->getIsPersistent();
}

void
Param::setPersistent(bool persistent)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setIsPersistent(persistent);
}

bool
Param::getEvaluateOnChange() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->getEvaluateOnChange();
}

void
Param::setEvaluateOnChange(bool eval)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setEvaluateOnChange(eval);
}

bool
Param::getCanAnimate() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->canAnimate();
}

bool
Param::getIsAnimationEnabled() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->isAnimationEnabled();
}

void
Param::setAnimationEnabled(bool e)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setAnimationEnabled(e);
}

bool
Param::getAddNewLine()
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->isNewLineActivated();
}

void
Param::setAddNewLine(bool a)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }

    KnobIPtr parentKnob = knob->getParentKnob();
    if (parentKnob) {
        KnobGroup* parentIsGrp = dynamic_cast<KnobGroup*>( parentKnob.get() );
        KnobPage* parentIsPage = dynamic_cast<KnobPage*>( parentKnob.get() );
        assert(parentIsGrp || parentIsPage);
        KnobsVec children;
        if (parentIsGrp) {
            children = parentIsGrp->getChildren();
        } else if (parentIsPage) {
            children = parentIsPage->getChildren();
        }
        for (U32 i = 0; i < children.size(); ++i) {
            if (children[i] == knob) {
                if (i > 0) {
                    children[i - 1]->setAddNewLine(a);
                }
                break;
            }
        }
    }
}

bool
Param::copy(Param* other,
            int dimension)
{
    if (!other || !checkIsEditable()) {
        return false;
    }
    KnobIPtr otherKnob = lockOrRaise(other->_knob, "parameter");
    if (!otherKnob) {
        return false;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");
    if (!thisKnob) {
        return false;
    }
    if ( !thisKnob->isTypeCompatible(otherKnob) ) {
        return false;
    }
    thisKnob->cloneAndUpdateGui(otherKnob.get(), dimension);

    return true;
}

// Adds the nodes of the members of the knob's link groups to nodes.
static void
addParamLinkGroupNodes(const KnobIPtr& knob,
                       NodesList* nodes)
{
    for (int i = 0; i < knob->getDimension(); ++i) {
        KnobLinkGroupPtr group = knob->getLinkGroup(i);
        if (!group) {
            continue;
        }
        const std::vector<KnobLinkGroup::Member> members = group->getMembers();
        for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
            KnobIPtr member = it->knob.lock();
            EffectInstance* effect = member ? dynamic_cast<EffectInstance*>(member->getHolder()) : 0;
            NodePtr node = effect ? effect->getNode() : NodePtr();
            if (node && (std::find(nodes->begin(), nodes->end(), node) == nodes->end())) {
                nodes->push_back(node);
            }
        }
    }
}

// Knob link changes do not emit Node::linksChanged(): emits it on the knob's node, the nodes it is
// now linked to and the ones in previousLinkNodes, so that their link lines are redrawn. A knob with
// no node, such as a project knob, has no link line of its own: only the nodes it is or was linked
// to redraw theirs.
static void
emitParamLinksChanged(const KnobIPtr& knob,
                      const NodesList& previousLinkNodes)
{
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();

    if (node) {
        node->emitLinksChanged(previousLinkNodes);

        return;
    }
    NodesList nodes = previousLinkNodes;
    addParamLinkGroupNodes(knob, &nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->emitLinksChanged(NodesList());
    }
}

// The nodes the knob's node is linked to now, or those of the knob's link group members for a knob
// with no node, which must redraw their link lines if a link changes.
static NodesList
getParamLinkNodes(const KnobIPtr& knob)
{
    NodesList nodes;
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();

    if (node) {
        node->getKnobLinkedNodes(&nodes);
    } else {
        addParamLinkGroupNodes(knob, &nodes);
    }

    return nodes;
}

bool
Param::linkTo(Param* other,
              int thisDimension,
              int otherDimension)
{
    if (!other || !checkIsEditable() || !other->checkIsEditable()) {
        return false;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");
    KnobIPtr otherKnob = lockOrRaise(other->_knob, "parameter");

    if (!thisKnob || !otherKnob) {
        return false;
    }
    if ((thisDimension < -1) || (thisDimension >= thisKnob->getDimension()) || (otherDimension < -1) || (otherDimension >= otherKnob->getDimension())) {
        return false;
    }
    NodesList previousLinkNodes = getParamLinkNodes(thisKnob);
    if (!thisKnob->linkTo(thisDimension, otherKnob, otherDimension)) {
        return false;
    }
    emitParamLinksChanged(thisKnob, previousLinkNodes);

    return true;
}

bool
Param::unlink()
{
    if (!checkIsEditable()) {
        return false;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");

    if (!thisKnob) {
        return false;
    }
    for (int i = 0; i < thisKnob->getDimension(); ++i) {
        if (thisKnob->isLinkPermanent(i)) {
            const std::string message = "The parameter " + thisKnob->getName() + " is an alias or has aliases, so it cannot be unlinked.";
            PyErr_SetString(PyExc_ValueError, message.c_str());

            return false;
        }
    }
    NodesList previousLinkNodes = getParamLinkNodes(thisKnob);
    if (!thisKnob->unlinkFromGroups()) {
        return false;
    }
    emitParamLinksChanged(thisKnob, previousLinkNodes);

    return true;
}

bool
Param::relink()
{
    if (!checkIsEditable()) {
        return false;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");

    if (!thisKnob || !thisKnob->hasRelinkableGroups()) {
        return false;
    }
    if (!thisKnob->relinkToGroups()) {
        return false;
    }
    emitParamLinksChanged(thisKnob, NodesList());

    return true;
}

bool
Param::isLinked(int dimension) const
{
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");

    if (!thisKnob || (dimension < -1) || (dimension >= thisKnob->getDimension())) {
        return false;
    }
    if (dimension != -1) {
        return thisKnob->isLinked(dimension);
    }
    for (int i = 0; i < thisKnob->getDimension(); ++i) {
        if (thisKnob->isLinked(i)) {
            return true;
        }
    }

    return false;
}

double
Param::random(double min,
              double max) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->random(min, max);
}

double
Param::random(double min,
              double max,
              double time,
              unsigned int seed) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->random(min, max, time, seed);
}

int
Param::randomInt(int min,
                 int max)
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->randomInt(min, max);
}

int
Param::randomInt(int min,
                 int max,
                 double time,
                 unsigned int seed) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->randomInt(min, max, time, seed);
}

double
Param::curve(double time,
             int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0.;
    }
    return knob->getRawCurveValueAt(time, ViewSpec::current(), dimension);
}

bool
Param::setAsAlias(Param* other)
{
    if (!other) {
        return false;
    }
    if (!other->checkIsEditable()) {
        return false;
    }
    KnobIPtr otherKnob = lockOrRaise(other->_knob, "parameter");
    KnobIPtr thisKnob = getLiveKnob();
    if ( !otherKnob || !thisKnob || ( otherKnob->typeName() != thisKnob->typeName() ) ||
         ( otherKnob->getDimension() != thisKnob->getDimension() ) ) {
        return false;
    }

    // The alias is the other parameter: its knob is the one that changes.
    if (!other->recordEdit(otherKnob)) {
        return false;
    }

    return otherKnob->setKnobAsAliasOfThis(thisKnob, true);
}

void
Param::setIconFilePath(const QString& icon)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");
    if (!thisKnob) {
        return;
    }
    thisKnob->setIconLabel( icon.toStdString() );
}

AnimatedParam::AnimatedParam(const KnobIPtr& knob)
    : Param(knob)
{
}

AnimatedParam::~AnimatedParam()
{
}

bool
AnimatedParam::getIsAnimated(int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    return knob->isAnimated( dimension, ViewSpec::current() );
}

int
AnimatedParam::getNumKeys(int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->getKeyFramesCount(ViewSpec::current(), dimension);
}

int
AnimatedParam::getKeyIndex(double time,
                           int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return knob->getKeyFrameIndex(ViewSpec::current(), dimension, time);
}

bool
AnimatedParam::getKeyTime(int index,
                          int dimension,
                          double* time) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        *time = 0.;
        return false;
    }
    return knob->getKeyFrameTime(ViewSpec::current(), index, dimension, time);
}

void
AnimatedParam::deleteValueAtTime(double time,
                                 int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->deleteValueAtTime(eCurveChangeReasonInternal, time, ViewSpec::all(), dimension, false);
}

void
AnimatedParam::removeAnimation(int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    knob->removeAnimation(ViewSpec::all(), dimension);
}

double
AnimatedParam::getDerivativeAtTime(double time,
                                   int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0.;
    }
    return knob->getDerivativeAtTime(time, ViewSpec::current(), dimension);
}

double
AnimatedParam::getIntegrateFromTimeToTime(double time1,
                                          double time2,
                                          int dimension) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0.;
    }
    return knob->getIntegrateFromTimeToTime(time1, time2, ViewSpec::current(), dimension);
}

int
AnimatedParam::getCurrentTime() const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return 0;
    }
    return currentTime(knob, _itemNode);
}

bool
AnimatedParam::setInterpolationAtTime(double time,
                                      KeyframeTypeEnum interpolation,
                                      int dimension)
{
    if (!checkIsEditable()) {
        return false;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    KeyFrame newKey;

    return knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::current(), dimension, time, interpolation, &newKey);
}

bool
AnimatedParam::getKeyTangents(double time,
                              int dimension,
                              int* interpolation,
                              double* leftDerivative,
                              double* rightDerivative,
                              double* leftWeight,
                              double* rightWeight) const
{
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return false;
    }
    if ((dimension < 0) || (dimension >= knob->getDimension())) {
        const std::string message = "The parameter " + knob->getName() + " has no dimension " + std::to_string(dimension) + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return false;
    }
    CurvePtr curve = knob->canAnimate() ? knob->getCurve(ViewSpec::current(), dimension) : CurvePtr();
    KeyFrame key;
    if (!curve || !curve->getKeyFrameWithTime(time, &key)) {
        const std::string message = "The parameter " + knob->getName() + " has no keyframe at time " + formatNumber(time) + " in dimension " + std::to_string(dimension) + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return false;
    }
    if (interpolation) {
        *interpolation = (int)key.getInterpolation();
    }
    if (leftDerivative) {
        *leftDerivative = key.getLeftDerivative();
    }
    if (rightDerivative) {
        *rightDerivative = key.getRightDerivative();
    }
    if (leftWeight) {
        *leftWeight = key.getLeftWeight();
    }
    if (rightWeight) {
        *rightWeight = key.getRightWeight();
    }

    return true;
}

void
AnimatedParam::setKeyTangents(double time,
                              double leftDerivative,
                              double rightDerivative,
                              double leftWeight,
                              double rightWeight,
                              int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    // Not recorded for undo, but refused like every other write while a job reads the knob.
    if (IsolatedJob::refusesPythonWrite(getInternalKnob().get())) {
        return;
    }
    KnobIPtr knob = getLiveKnob();

    if (!knob) {
        return;
    }
    if ((dimension < 0) || (dimension >= knob->getDimension())) {
        const std::string message = "The parameter " + knob->getName() + " has no dimension " + std::to_string(dimension) + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return;
    }
    const std::string keyDescription = "the keyframe of " + knob->getName() + " at time " + formatNumber(time);
    if (knob->getKeyFrameIndex(ViewSpec::current(), dimension, time) == -1) {
        const std::string message = "The parameter " + knob->getName() + " has no keyframe at time " + formatNumber(time) + " in dimension " + std::to_string(dimension) + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return;
    }
    if (!checkTangentDerivative(leftDerivative, "left", keyDescription) || !checkTangentDerivative(rightDerivative, "right", keyDescription) || !checkTangentWeight(leftWeight, "left", keyDescription) || !checkTangentWeight(rightWeight, "right", keyDescription)) {
        return;
    }

    KeyTangents tangents;
    tangents.left = leftDerivative;
    tangents.right = rightDerivative;
    tangents.leftWeight = leftWeight;
    tangents.rightWeight = rightWeight;
    knob->setTangentsAtTime(eCurveChangeReasonInternal, ViewSpec::current(), dimension, time, tangents, 0);
}

void
Param::_addAsDependencyOf(int fromExprDimension,
                          Param* param,
                          int thisDimension)
{
    //from expr is in the dimension of expressionKnob
    //thisDimension is in the dimesnion of getValueCallerKnob

    KnobIPtr expressionKnob = param->_knob.lock();
    KnobIPtr getValueCallerKnob = _knob.lock();

    if (!expressionKnob || !getValueCallerKnob) {
        return;
    }
    if ( (fromExprDimension < 0) || ( fromExprDimension >= expressionKnob->getDimension() ) ) {
        return;
    }
    if ( (thisDimension != -1) && (thisDimension != 0) && ( thisDimension >= getValueCallerKnob->getDimension() ) ) {
        return;
    }
    if ((getValueCallerKnob == expressionKnob) && ((thisDimension < 0) || (thisDimension == fromExprDimension))) {
        return;
    }

    getValueCallerKnob->addListener(true, fromExprDimension, thisDimension, expressionKnob);
}

bool
AnimatedParam::setExpression(const QString& expr,
                             bool hasRetVariable,
                             int dimension)
{
    if (!checkIsEditable()) {
        return false;
    }
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");
    if (!thisKnob) {
        return false;
    }
    const std::string previous = thisKnob->getExpression(dimension);
    const std::string newExpression = expr.toStdString();
    std::string validityError;
    const bool unchanged = (previous == newExpression) && (newExpression.empty() || ((thisKnob->isExpressionUsingRetVariable(dimension) == hasRetVariable) && thisKnob->isExpressionValid(dimension, &validityError)));
    if (unchanged) {
        return true;
    }
    if (!recordEdit(getInternalKnob())) {
        return false;
    }
    bool ok = true;
    try {
        thisKnob->setExpression(dimension, newExpression, hasRetVariable, true);
    } catch (...) {
        ok = false;
    }
    // A rejected expression has already cleared the previous one, so the knob changed anyway.
    if (ok || (thisKnob->getExpression(dimension) != previous)) {
        thisKnob->evaluateValueChange(dimension, currentTime(thisKnob, _itemNode), ViewIdx(0), eValueChangedReasonNatronInternalEdited);
    }

    return ok;
}

QString
AnimatedParam::getExpression(int dimension,
                             bool* hasRetVariable) const
{
    KnobIPtr thisKnob = lockOrRaise(_knob, "parameter");
    if (!thisKnob) {
        return QString();
    }
    QString ret = QString::fromUtf8( thisKnob->getExpression(dimension).c_str() );

    *hasRetVariable = thisKnob->isExpressionUsingRetVariable(dimension);

    return ret;
}

namespace {
KnobDriverPtr
driverOf(const KnobIPtr& knob,
         int dimension)
{
    const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knob.get());

    return (helper && (dimension >= 0) && (dimension < knob->getDimension())) ? helper->getDriver(dimension) : KnobDriverPtr();
}

bool
setDriverOf(const KnobIPtr& knob,
            const KnobDriverPtr& driver,
            int dimension)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
    if (!helper || (dimension < -1) || (dimension >= knob->getDimension()) || (driver && !helper->canHaveDriver())) {
        return false;
    }
    bool ok = true;
    for (int i = 0; i < knob->getDimension(); ++i) {
        if ((dimension == -1) || (dimension == i)) {
            ok = helper->setDriver(i, driver) && ok;
        }
    }

    return ok;
}
} // anonymous namespace

bool
AnimatedParam::setDriver(const QString& variable,
                         double start,
                         double end,
                         const QString& easing,
                         int dimension)
{
    KnobDriver::EasingEnum easingValue;
    if (!KnobDriver::easingFromString(easing.toStdString(), &easingValue) || !checkIsEditable()) {
        return false;
    }
    KnobIPtr knob = lockOrRaise(_knob, "parameter");
    if (!knob || !recordEdit(knob)) {
        return false;
    }

    return setDriverOf(knob, std::make_shared<const KnobDriver>(variable.toStdString(), start, end, easingValue), dimension);
}

bool
AnimatedParam::removeDriver(int dimension)
{
    if (!checkIsEditable()) {
        return false;
    }
    KnobIPtr knob = lockOrRaise(_knob, "parameter");
    if (!knob || !recordEdit(knob)) {
        return false;
    }

    return setDriverOf(knob, KnobDriverPtr(), dimension);
}

bool
AnimatedParam::hasDriver(int dimension) const
{
    return bool(driverOf(lockOrRaise(_knob, "parameter"), dimension));
}

QString
AnimatedParam::getDriverVariable(int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return driver ? QString::fromUtf8(driver->getVariable().c_str()) : QString();
}

double
AnimatedParam::getDriverStart(int dimension) const
{
    KnobIPtr knob = lockOrRaise(_knob, "parameter");

    return knob ? getDriverStartAtTime(currentTime(knob, _itemNode), dimension) : 0.;
}

double
AnimatedParam::getDriverEnd(int dimension) const
{
    KnobIPtr knob = lockOrRaise(_knob, "parameter");

    return knob ? getDriverEndAtTime(currentTime(knob, _itemNode), dimension) : 0.;
}

double
AnimatedParam::getDriverStartAtTime(double time,
                                    int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return driver ? driver->getStartAt(time) : 0.;
}

double
AnimatedParam::getDriverEndAtTime(double time,
                                  int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return driver ? driver->getEndAt(time) : 0.;
}

int
AnimatedParam::getDriverStartKeyCount(int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return (driver && driver->getStartCurve()) ? driver->getStartCurve()->getKeyFramesCount() : 0;
}

int
AnimatedParam::getDriverEndKeyCount(int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return (driver && driver->getEndCurve()) ? driver->getEndCurve()->getKeyFramesCount() : 0;
}

QString
AnimatedParam::getDriverEasing(int dimension) const
{
    KnobDriverPtr driver = driverOf(lockOrRaise(_knob, "parameter"), dimension);

    return driver ? QString::fromUtf8(KnobDriver::easingToString(driver->getEasing())) : QString();
}

///////////// IntParam

IntParam::IntParam(const KnobIntPtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _intKnob(knob)
{
}

IntParam::~IntParam()
{
}

int
IntParam::get() const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }

    return currentValue(knob, _itemNode, 0);
}

Int2DTuple
Int2DParam::get() const
{
    Int2DTuple ret = {0, 0};
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return ret;
    }

    ret.x = currentValue(knob, _itemNode, 0);
    ret.y = currentValue(knob, _itemNode, 1);

    return ret;
}

Int3DTuple
Int3DParam::get() const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    Int3DTuple ret = {0, 0, 0};
    if (!knob) {
        return ret;
    }

    ret.x = currentValue(knob, _itemNode, 0);
    ret.y = currentValue(knob, _itemNode, 1);
    ret.z = currentValue(knob, _itemNode, 2);

    return ret;
}

int
IntParam::get(double frame) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }

    return knob->getValueAtTime(frame, 0);
}

Int2DTuple
Int2DParam::get(double frame) const
{
    Int2DTuple ret = {0, 0};
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return ret;
    }

    ret.x = knob->getValueAtTime(frame, 0);
    ret.y = knob->getValueAtTime(frame, 1);

    return ret;
}

Int3DTuple
Int3DParam::get(double frame) const
{
    Int3DTuple ret = {0, 0, 0};
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return ret;
    }

    ret.x = knob->getValueAtTime(frame, 0);
    ret.y = knob->getValueAtTime(frame, 1);
    ret.z = knob->getValueAtTime(frame, 2);

    return ret;
}

void
IntParam::set(int x)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(x, ViewSpec::current(), 0);
}

void
Int2DParam::set(int x,
                int y)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->beginChanges();
    knob->setValue(x, ViewSpec::current(), 0);
    knob->setValue(y, ViewSpec::current(), 1);
    knob->endChanges();
}

void
Int3DParam::set(int x,
                int y,
                int z)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->beginChanges();
    knob->setValue(x, ViewSpec::current(), 0);
    knob->setValue(y, ViewSpec::current(), 1);
    knob->setValue(z, ViewSpec::current(), 2);
    knob->endChanges();
}

void
IntParam::set(int x,
              double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValueAtTime(frame, x, ViewSpec::current(), 0);
}

void
Int2DParam::set(int x,
                int y,
                double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValuesAtTime(frame, x, y, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

void
Int3DParam::set(int x,
                int y,
                int z,
                double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValuesAtTime(frame, x, y, z, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

int
IntParam::getValue(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return currentValue(knob, _itemNode, dimension);
}

void
IntParam::setValue(int value,
                   int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(value, ViewSpec::current(), dimension);
}

int
IntParam::getValueAtTime(double time,
                         int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getValueAtTime(time, dimension);
}

void
IntParam::setValueAtTime(int value,
                         double time,
                         int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValueAtTime(time, value, ViewSpec::current(), dimension);
}

void
IntParam::setDefaultValue(int value,
                          int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDefaultValueWithoutApplying(value, dimension);
}

int
IntParam::getDefaultValue(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getDefaultValues_mt_safe()[dimension];
}

void
IntParam::restoreDefaultValue(int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(dimension);
}

void
IntParam::setMinimum(int minimum,
                     int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setMinimum(minimum, dimension);
}

int
IntParam::getMinimum(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getMinimum(dimension);
}

void
IntParam::setMaximum(int maximum,
                     int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setMaximum(maximum, dimension);
}

int
IntParam::getMaximum(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getMaximum(dimension);
}

void
IntParam::setDisplayMinimum(int minimum,
                            int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setDisplayMinimum(minimum, dimension);
}

int
IntParam::getDisplayMinimum(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getDisplayMinimum(dimension);
}

void
IntParam::setDisplayMaximum(int maximum,
                            int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDisplayMaximum(maximum, dimension);
}

int
IntParam::getDisplayMaximum(int dimension) const
{
    KnobIntPtr knob = lockOrRaise(_intKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getDisplayMaximum(dimension);
}

int
IntParam::addAsDependencyOf(int fromExprDimension,
                            Param* param,
                            int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobIntPtr knob = _intKnob.lock();
    if (!knob) {
        return 0;
    }
    return knob->getValue();
}

//////////// DoubleParam

DoubleParam::DoubleParam(const KnobDoublePtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _doubleKnob(knob)
{
}

DoubleParam::~DoubleParam()
{
}

double
DoubleParam::get() const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return currentValue(knob, _itemNode, 0);
}

Double2DTuple
Double2DParam::get() const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    Double2DTuple ret = {0., 0.};
    if (!knob) {
        return ret;
    }

    ret.x = currentValue(knob, _itemNode, 0);
    ret.y = currentValue(knob, _itemNode, 1);

    return ret;
}

Double3DTuple
Double3DParam::get() const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    Double3DTuple ret = {0., 0., 0.};
    if (!knob) {
        return ret;
    }

    ret.x = currentValue(knob, _itemNode, 0);
    ret.y = currentValue(knob, _itemNode, 1);
    ret.z = currentValue(knob, _itemNode, 2);

    return ret;
}

double
DoubleParam::get(double frame) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getValueAtTime(frame, 0);
}

Double2DTuple
Double2DParam::get(double frame) const
{
    Double2DTuple ret = {0., 0.};
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return ret;
    }

    ret.x = knob->getValueAtTime(frame, 0);
    ret.y = knob->getValueAtTime(frame, 1);

    return ret;
}

Double3DTuple
Double3DParam::get(double frame) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    Double3DTuple ret = {0., 0., 0.};
    if (!knob) {
        return ret;
    }

    ret.x = knob->getValueAtTime(frame, 0);
    ret.y = knob->getValueAtTime(frame, 1);
    ret.z = knob->getValueAtTime(frame, 2);

    return ret;
}

void
DoubleParam::set(double x)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(x, ViewSpec::current(), 0);
}

void
Double2DParam::set(double x,
                   double y)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValues(x, y, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

void
Double3DParam::set(double x,
                   double y,
                   double z)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValues(x, y, z, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

void
DoubleParam::set(double x,
                 double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setValueAtTime(frame, x, ViewSpec::current(), 0);
}

void
Double2DParam::set(double x,
                   double y,
                   double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValuesAtTime(frame, x, y, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

void
Double2DParam::setUsePointInteract(bool use)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setHasHostOverlayHandle(use);
}


void
Double2DParam::setCanAutoFoldDimensions(bool can)
{
    if (!checkIsEditable()) {
        return;
    }
    std::shared_ptr<KnobDouble> knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setCanAutoFoldDimensions(can);
}


void
Double3DParam::set(double x,
                   double y,
                   double z,
                   double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValuesAtTime(frame, x, y, z, ViewSpec::current(), eValueChangedReasonNatronInternalEdited);
}

double
DoubleParam::getValue(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return currentValue(knob, _itemNode, dimension);
}

void
DoubleParam::setValue(double value,
                      int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(value, ViewSpec::current(), dimension);
}

double
DoubleParam::getValueAtTime(double time,
                            int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getValueAtTime(time, dimension);
}

void
DoubleParam::setValueAtTime(double value,
                            double time,
                            int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setValueAtTime(time, value, ViewSpec::current(), dimension);
}

void
DoubleParam::setDefaultValue(double value,
                             int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setDefaultValueWithoutApplying(value, dimension);
}

double
DoubleParam::getDefaultValue(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDefaultValues_mt_safe()[dimension];
}

void
DoubleParam::restoreDefaultValue(int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(dimension);
}

void
DoubleParam::setMinimum(double minimum,
                        int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setMinimum(minimum, dimension);
}

double
DoubleParam::getMinimum(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getMinimum(dimension);
}

void
DoubleParam::setMaximum(double maximum,
                        int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setMaximum(maximum, dimension);
}

double
DoubleParam::getMaximum(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getMaximum(dimension);
}

void
DoubleParam::setDisplayMinimum(double minimum,
                               int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setDisplayMinimum(minimum, dimension);
}

double
DoubleParam::getDisplayMinimum(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDisplayMinimum(dimension);
}

void
DoubleParam::setDisplayMaximum(double maximum,
                               int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return;
    }
    return knob->setDisplayMaximum(maximum, dimension);
}

double
DoubleParam::getDisplayMaximum(int dimension) const
{
    KnobDoublePtr knob = lockOrRaise(_doubleKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDisplayMaximum(dimension);
}

double
DoubleParam::addAsDependencyOf(int fromExprDimension,
                               Param* param,
                               int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobDoublePtr knob = _doubleKnob.lock();
    if (!knob) {
        return 0.;
    }
    return knob->getValue();
}

////////ColorParam

ColorParam::ColorParam(const KnobColorPtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _colorKnob(knob)
{
}

ColorParam::~ColorParam()
{
}

ColorTuple
ColorParam::get() const
{
    ColorTuple ret = {0., 0., 0., 0.};
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return ret;
    }
    ret.r = currentValue(knob, _itemNode, 0);
    ret.g = currentValue(knob, _itemNode, 1);
    ret.b = currentValue(knob, _itemNode, 2);
    ret.a = knob->getDimension() == 4 ? currentValue(knob, _itemNode, 3) : 1.;

    return ret;
}

ColorTuple
ColorParam::get(double frame) const
{
    ColorTuple ret = {0., 0., 0., 0.};
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return ret;
    }
    ret.r = knob->getValueAtTime(frame, 0);
    ret.g = knob->getValueAtTime(frame, 1);
    ret.b = knob->getValueAtTime(frame, 2);
    ret.a = knob->getDimension() == 4 ? knob->getValueAtTime(frame, 2) : 1.;

    return ret;
}

void
ColorParam::set(double r,
                double g,
                double b,
                double a)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->beginChanges();
    knob->setValue(r, ViewSpec::current(), 0);
    knob->setValue(g, ViewSpec::current(), 1);
    knob->setValue(b, ViewSpec::current(), 2);
    if (knob->getDimension() == 4) {
        knob->setValue(a, ViewSpec::current(), 3);
    }
    knob->endChanges();
}

void
ColorParam::set(double r,
                double g,
                double b,
                double a,
                double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->beginChanges();
    knob->setValueAtTime(frame, r, ViewSpec::current(), 0);
    knob->setValueAtTime(frame, g, ViewSpec::current(), 1);
    int dims = knob->getDimension();
    knob->setValueAtTime(frame, b, ViewSpec::current(), 2);
    if (dims == 4) {
        knob->setValueAtTime(frame, a, ViewSpec::current(), 3);
    }
    knob->endChanges();
}

double
ColorParam::getValue(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return currentValue(knob, _itemNode, dimension);
}

void
ColorParam::setValue(double value,
                     int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(value, ViewSpec::current(), dimension);
}

double
ColorParam::getValueAtTime(double time,
                           int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getValueAtTime(time, dimension);
}

void
ColorParam::setValueAtTime(double value,
                           double time,
                           int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValueAtTime(time, value, ViewSpec::current(), dimension);
}

void
ColorParam::setDefaultValue(double value,
                            int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDefaultValueWithoutApplying(value, dimension);
}

double
ColorParam::getDefaultValue(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDefaultValues_mt_safe()[dimension];
}

void
ColorParam::restoreDefaultValue(int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(dimension);
}

void
ColorParam::setMinimum(double minimum,
                       int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setMinimum(minimum, dimension);
}

double
ColorParam::getMinimum(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getMinimum(dimension);
}

void
ColorParam::setMaximum(double maximum,
                       int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setMaximum(maximum, dimension);
}

double
ColorParam::getMaximum(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getMaximum(dimension);
}

void
ColorParam::setDisplayMinimum(double minimum,
                              int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setDisplayMinimum(minimum, dimension);
}

double
ColorParam::getDisplayMinimum(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDisplayMinimum(dimension);
}

void
ColorParam::setDisplayMaximum(double maximum,
                              int dimension)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDisplayMaximum(maximum, dimension);
}

double
ColorParam::getDisplayMaximum(int dimension) const
{
    KnobColorPtr knob = lockOrRaise(_colorKnob, "parameter");
    if (!knob) {
        return 0.;
    }
    return knob->getDisplayMaximum(dimension);
}

double
ColorParam::addAsDependencyOf(int fromExprDimension,
                              Param* param,
                              int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobColorPtr knob = _colorKnob.lock();
    if (!knob) {
        return 0.;
    }
    return knob->getValue();
}

//////////////// ChoiceParam
ChoiceParam::ChoiceParam(const KnobChoicePtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _choiceKnob(knob)
{
}

ChoiceParam::~ChoiceParam()
{
}

int
ChoiceParam::get() const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return currentValue(knob, _itemNode, 0);
}

int
ChoiceParam::get(double frame) const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getValueAtTime(frame, 0);
}

void
ChoiceParam::set(int x)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(x, ViewSpec::current(), 0);
}

void
ChoiceParam::set(int x,
                 double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValueAtTime(frame, x, ViewSpec::current(), 0);
}

void
ChoiceParam::set(const QString& label)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    KnobHelper::ValueChangedReturnCodeEnum s = knob->setValueFromID(label.toStdString(), 0);

    Q_UNUSED(s);
}

int
ChoiceParam::getValue() const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return currentValue(knob, _itemNode, 0);
}

void
ChoiceParam::setValue(int value)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValue(value, ViewSpec::current(), 0);
}

void
ChoiceParam::setValue(const QString& label)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    set(label);
}

int
ChoiceParam::getValueAtTime(double time) const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getValueAtTime(time, 0);
}

void
ChoiceParam::setValueAtTime(int value,
                            double time)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setValueAtTime(time, value, ViewSpec::current(), 0);
}

void
ChoiceParam::setDefaultValue(int value)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDefaultValueWithoutApplying(value, 0);
}

void
ChoiceParam::setDefaultValue(const QString& value)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setDefaultValueFromIDWithoutApplying( value.toStdString() );
}

int
ChoiceParam::getDefaultValue() const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getDefaultValues_mt_safe()[0];
}

void
ChoiceParam::restoreDefaultValue()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(0);
}

void
ChoiceParam::addOption(const QString& option,
                       const QString& help)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }

    ChoiceOption opt(option.toStdString(), "", help.toStdString());
    knob->appendChoice(opt);
}

void
ChoiceParam::setOptions(const std::list<std::pair<QString, QString> >& options)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }

    std::vector<ChoiceOption> entries;
    for (std::list<std::pair<QString, QString> >::const_iterator it = options.begin(); it != options.end(); ++it) {
        entries.push_back( ChoiceOption(it->first.toStdString(), "", it->second.toStdString()));
    }
    knob->populateChoices(entries);
}

QString
ChoiceParam::getOption(int index) const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return QString();
    }
    std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();

    if ( (index < 0) || ( index >= (int)entries.size() ) ) {
        return QString();
    }

    return QString::fromUtf8( entries[index].id.c_str() );
}

int
ChoiceParam::getNumOptions() const
{
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return 0;
    }
    return knob->getNumEntries();
}

QStringList
ChoiceParam::getOptions() const
{
    QStringList ret;
    KnobChoicePtr knob = lockOrRaise(_choiceKnob, "parameter");
    if (!knob) {
        return ret;
    }
    std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();

    for (std::size_t i = 0; i < entries.size(); ++i) {
        ret.push_back( QString::fromUtf8( entries[i].id.c_str() ) );
    }

    return ret;
}

int
ChoiceParam::addAsDependencyOf(int fromExprDimension,
                               Param* param,
                               int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobChoicePtr knob = _choiceKnob.lock();
    if (!knob) {
        return 0;
    }
    return knob->getValue();
}

////////////////BooleanParam


BooleanParam::BooleanParam(const KnobBoolPtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _boolKnob(knob)
{
}

BooleanParam::~BooleanParam()
{
}

bool
BooleanParam::get() const
{
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return false;
    }

    return currentValue(knob, _itemNode, 0);
}

bool
BooleanParam::get(double frame) const
{
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return false;
    }

    return knob->getValueAtTime(frame, 0);
}

void
BooleanParam::set(bool x)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValue(x, ViewSpec::current(), 0);
}

void
BooleanParam::set(bool x,
                  double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValueAtTime(frame, x, ViewSpec::current(), 0);
}

bool
BooleanParam::getValue() const
{
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return false;
    }

    return currentValue(knob, _itemNode, 0);
}

void
BooleanParam::setValue(bool value)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValue(value, ViewSpec::current(), 0);
}

bool
BooleanParam::getValueAtTime(double time) const
{
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return false;
    }

    return knob->getValueAtTime(time, 0);
}

void
BooleanParam::setValueAtTime(bool value,
                             double time)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValueAtTime(time, value, ViewSpec::current(), 0);
}

void
BooleanParam::setDefaultValue(bool value)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setDefaultValueWithoutApplying(value, 0);
}

bool
BooleanParam::getDefaultValue() const
{
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return false;
    }

    return knob->getDefaultValues_mt_safe()[0];
}

void
BooleanParam::restoreDefaultValue()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobBoolPtr knob = lockOrRaise(_boolKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(0);
}

bool
BooleanParam::addAsDependencyOf(int fromExprDimension,
                                Param* param,
                                int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobBoolPtr knob = _boolKnob.lock();
    if (!knob) {
        return false;
    }

    return knob->getValue();
}

////////////// StringParamBase


StringParamBase::StringParamBase(const KnobStringBasePtr& knob)
    : AnimatedParam( std::dynamic_pointer_cast<KnobI>(knob) )
    , _stringKnob(knob)
{
}

StringParamBase::~StringParamBase()
{
}

QString
StringParamBase::get() const
{
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(currentValue(knob, _itemNode, 0).c_str());
}

QString
StringParamBase::get(double frame) const
{
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8( knob->getValueAtTime(frame, 0).c_str() );
}

namespace {
std::string
resolvedFilePath(const KnobStringBasePtr& knob)
{
    KnobFile* file = dynamic_cast<KnobFile*>(knob.get());

    return file ? file->getResolvedPath() : std::string();
}

void
refreshNewFilePath(const KnobStringBasePtr& knob,
                   const std::string& previousResolvedPath)
{
    KnobFile* file = dynamic_cast<KnobFile*>(knob.get());

    if (file) {
        file->refreshStaleStampOnNewPath(previousResolvedPath);
    }
}
} // namespace

void
StringParamBase::set(const QString& x)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    const std::string previousResolvedPath = resolvedFilePath(knob);
    knob->setValue(x.toStdString(), ViewSpec::current(), 0);
    refreshNewFilePath(knob, previousResolvedPath);
}

void
StringParamBase::set(const QString& x,
                     double frame)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    const std::string previousResolvedPath = resolvedFilePath(knob);
    knob->setValueAtTime(frame, x.toStdString(), ViewSpec::current(), 0);
    refreshNewFilePath(knob, previousResolvedPath);
}

QString
StringParamBase::getValue() const
{
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(currentValue(knob, _itemNode, 0).c_str());
}

void
StringParamBase::setValue(const QString& value)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    const std::string previousResolvedPath = resolvedFilePath(knob);
    knob->setValue(value.toStdString(), ViewSpec::current(), 0);
    refreshNewFilePath(knob, previousResolvedPath);
}

QString
StringParamBase::getValueAtTime(double time) const
{
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8( knob->getValueAtTime(time, 0).c_str() );
}

void
StringParamBase::setValueAtTime(const QString& value,
                                double time)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setValueAtTime(time, value.toStdString(), ViewSpec::current(), 0);
}

void
StringParamBase::setDefaultValue(const QString& value)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    knob->setDefaultValueWithoutApplying(value.toStdString(), 0);
}

QString
StringParamBase::getDefaultValue() const
{
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8( knob->getDefaultValues_mt_safe()[0].c_str() );
}

void
StringParamBase::restoreDefaultValue()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobStringBasePtr knob = lockOrRaise(_stringKnob, "parameter");
    if (!knob) {
        return;
    }

    return knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(0);
}

QString
StringParamBase::addAsDependencyOf(int fromExprDimension,
                                   Param* param,
                                   int thisDimension)
{
    _addAsDependencyOf(fromExprDimension, param, thisDimension);

    KnobStringBasePtr knob = _stringKnob.lock();
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8( knob->getValue().c_str() );
}

////////////////////StringParam

StringParam::StringParam(const KnobStringPtr& knob)
    : StringParamBase( std::dynamic_pointer_cast<KnobStringBase>(knob) )
    , _sKnob(knob)
{
}

StringParam::~StringParam()
{
}

void
StringParam::setType(StringParam::TypeEnum type)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobStringPtr knob = lockOrRaise(_sKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    switch (type) {
    case eStringTypeLabel:
        knob->setAsLabel();
        break;
    case eStringTypeMultiLine:
        knob->setAsMultiLine();
        break;
    case eStringTypeRichTextMultiLine:
        knob->setAsMultiLine();
        knob->setUsesRichText(true);
        break;
    case eStringTypeCustom:
        knob->setAsCustom();
        break;
    case eStringTypeDefault:
    default:
        break;
    }
}

/////////////////////FileParam

FileParam::FileParam(const KnobFilePtr& knob)
    : StringParamBase( std::dynamic_pointer_cast<KnobStringBase>(knob) )
    , _sKnob(knob)
{
}

FileParam::~FileParam()
{
}

void
FileParam::setSequenceEnabled(bool enabled)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobFilePtr k = lockOrRaise(_sKnob, "parameter");

    if ( !k || !k->isUserKnob() ) {
        return;
    }
    if (enabled) {
        k->setAsInputImage();
    }
}

void
FileParam::openFile()
{
    if (!checkIsEditable()) {
        return;
    }
    KnobFilePtr k = lockOrRaise(_sKnob, "parameter");

    if (k) {
        k->open_file();
    }
}

void
FileParam::reloadFile()
{
    KnobFilePtr k = lockOrRaise(_sKnob, "parameter");

    if (!k) {
        return;
    }
    KnobButtonPtr button = k->getReloadButton();
    if (!button) {
        k->reloadFile();

        return;
    }
    // A reload waits for the renders reading the file, and those may need the Python lock.
    PythonGILUnlocker pgl;

    button->trigger();
}

/////////////////////OutputFileParam

OutputFileParam::OutputFileParam(const KnobOutputFilePtr& knob)
    : StringParamBase( std::dynamic_pointer_cast<KnobStringBase>(knob) )
    , _sKnob(knob)
{
}

OutputFileParam::~OutputFileParam()
{
}

void
OutputFileParam::setSequenceEnabled(bool enabled)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobOutputFilePtr knob = lockOrRaise(_sKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    if (enabled) {
        knob->setAsOutputImageFile();
    } else {
        knob->turnOffSequences();
    }
}

void
OutputFileParam::openFile()
{
    if (!checkIsEditable()) {
        return;
    }
    KnobOutputFilePtr knob = lockOrRaise(_sKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->open_file();
}

////////////////////PathParam

PathParam::PathParam(const KnobPathPtr& knob)
    : StringParamBase( std::dynamic_pointer_cast<KnobStringBase>(knob) )
    , _sKnob(knob)
{
}

PathParam::~PathParam()
{
}

void
PathParam::setAsMultiPathTable()
{
    if (!checkIsEditable()) {
        return;
    }
    KnobPathPtr knob = lockOrRaise(_sKnob, "parameter");

    if ( !knob || !knob->isUserKnob() ) {
        return;
    }
    knob->setMultiPath(true);
}

void
PathParam::setTable(const std::list<std::vector<std::string> >& table)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobPathPtr k = lockOrRaise(_sKnob, "parameter");
    if (!k) {
        return;
    }
    if (!k->isMultiPath()) {
        return;
    }
    try {
        k->setTable(table);
    } catch (...) {

    }
}

void
PathParam::getTable(std::list<std::vector<std::string> >* table) const
{
    KnobPathPtr k = lockOrRaise(_sKnob, "parameter");
    if (!k) {
        return;
    }
    if (!k->isMultiPath()) {
        return;
    }
    try {
        k->getTable(table);
    } catch (const std::exception& /*e*/) {
        return;
    }
}

////////////////////RenderVarsParam

RenderVarsParam::RenderVarsParam(const KnobRenderVarsPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

RenderVarsParam::~RenderVarsParam()
{
}

static bool
checkRenderVarsRow(const std::vector<std::string>& row)
{
    if (row.size() == (std::size_t)KnobRenderVars::eColumnCount) {
        return true;
    }
    const std::string message = "A RenderVars row needs 4 cells (name, sourceType, dataType, layer), not " + std::to_string(row.size()) + ".";
    PyErr_SetString(PyExc_ValueError, message.c_str());

    return false;
}

void
RenderVarsParam::getTable(std::list<std::vector<std::string>>* table) const
{
    KnobRenderVarsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->getTable(table);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
RenderVarsParam::setTable(const std::list<std::vector<std::string>>& table)
{
    for (std::list<std::vector<std::string>>::const_iterator it = table.begin(); it != table.end(); ++it) {
        if (!checkRenderVarsRow(*it)) {
            return;
        }
    }
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobRenderVarsPtr knob = lockOrRaise(_tKnob, "parameter");
    if (!knob) {
        return;
    }
    knob->setTable(table);
}

void
RenderVarsParam::appendRow(const std::vector<std::string>& row)
{
    if (!checkRenderVarsRow(row)) {
        return;
    }
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobRenderVarsPtr knob = lockOrRaise(_tKnob, "parameter");
    if (!knob) {
        return;
    }
    try {
        knob->appendRow(row);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
RenderVarsParam::removeRow(int index)
{
    KnobRenderVarsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::list<std::vector<std::string>> table;
    try {
        knob->getTable(&table);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());

        return;
    }
    if ((index < 0) || (index >= (int)table.size())) {
        const std::string message = "Row " + std::to_string(index) + " is out of range: the table has " + std::to_string(table.size()) + " rows.";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return;
    }
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    knob->removeRow(index);
}

////////////////////CoatingsParam

CoatingsParam::CoatingsParam(const KnobCoatingsPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

CoatingsParam::~CoatingsParam()
{
}

void
CoatingsParam::getTable(std::list<std::vector<std::string>>* table) const
{
    KnobCoatingsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->getTable(table);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

static bool
isCoatingNumber(const std::string& cell)
{
    const char* begin = cell.c_str();
    char* end = nullptr;
    const double value = std::strtod(begin, &end);

    return end != begin && *end == '\0' && std::isfinite(value);
}

void
CoatingsParam::setTable(const std::list<std::vector<std::string>>& table)
{
    KnobCoatingsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::list<std::vector<std::string>> current;
    try {
        knob->getTable(&current);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());

        return;
    }
    if (table.size() != current.size()) {
        const std::string message = "The lens has " + std::to_string(current.size()) + " coatable surfaces, not " + std::to_string(table.size()) + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return;
    }
    std::list<std::vector<std::string>>::const_iterator was = current.begin();
    for (std::list<std::vector<std::string>>::const_iterator it = table.begin(); it != table.end(); ++it, ++was) {
        if (it->size() != (std::size_t)KnobCoatings::eColumnCount) {
            const std::string message = "A Coatings row needs 3 cells (surface, wavelength, ior), not " + std::to_string(it->size()) + ".";
            PyErr_SetString(PyExc_ValueError, message.c_str());

            return;
        }
        if ((was->size() > (std::size_t)KnobCoatings::eColumnSurface) && ((*it)[KnobCoatings::eColumnSurface] != (*was)[KnobCoatings::eColumnSurface])) {
            const std::string message = "Row " + std::to_string(std::distance(table.begin(), it)) + " is surface " + (*was)[KnobCoatings::eColumnSurface] + ", not " + (*it)[KnobCoatings::eColumnSurface] + ".";
            PyErr_SetString(PyExc_ValueError, message.c_str());

            return;
        }
        if (!isCoatingNumber((*it)[KnobCoatings::eColumnWavelength]) || !isCoatingNumber((*it)[KnobCoatings::eColumnIor])) {
            const std::string message = "The wavelength and ior of surface " + (*it)[KnobCoatings::eColumnSurface] + " must be numbers.";
            PyErr_SetString(PyExc_ValueError, message.c_str());

            return;
        }
    }
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    knob->setTable(table);
}

////////////////////ChannelSetParam

static std::string
channelSetRowModeToString(ChannelSetRow::ModeEnum mode)
{
    switch (mode) {
    case ChannelSetRow::eModeNone:
        return "none";
    case ChannelSetRow::eModeAll:
        return "all";
    case ChannelSetRow::eModeRegex:
        return "regex";
    case ChannelSetRow::eModeLayer:
    default:
        return "layer";
    }
}

static std::vector<std::string>
channelsFromStringList(const QStringList& channels)
{
    std::vector<std::string> ret;

    ret.reserve(channels.size());
    for (QStringList::const_iterator it = channels.begin(); it != channels.end(); ++it) {
        ret.push_back(it->toStdString());
    }

    return ret;
}

ChannelSetParam::ChannelSetParam(const KnobChannelSetPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

ChannelSetParam::~ChannelSetParam()
{
}

void
ChannelSetParam::getRows(std::list<std::string>* modes,
                         std::list<std::string>* layersOrPatterns,
                         std::list<std::list<std::string>>* channels) const
{
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::vector<ChannelSetRow> rows = knob->getRows();
    for (std::vector<ChannelSetRow>::const_iterator it = rows.begin(); it != rows.end(); ++it) {
        modes->push_back(channelSetRowModeToString(it->mode));
        layersOrPatterns->push_back(it->layerOrPattern);
        channels->push_back(std::list<std::string>(it->channels.begin(), it->channels.end()));
    }
}

void
ChannelSetParam::setNone()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->setNone();
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
ChannelSetParam::setAll()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->setAll();
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
ChannelSetParam::setLayer(const QString& layerID,
                          const QStringList& channels,
                          int row)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::vector<std::string> chans = channelsFromStringList(channels);
    try {
        knob->setLayer(row, layerID.toStdString(), &chans);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
ChannelSetParam::setChannels(const QStringList& channels,
                             int row)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::vector<std::string> chans = channelsFromStringList(channels);
    try {
        knob->setChannels(row, chans);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
ChannelSetParam::setRegex(const QString& pattern,
                          int row)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->setRegex(row, pattern.toStdString());
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
ChannelSetParam::setExcludedChannels(const QStringList& channels,
                                     int row)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::vector<std::string> chans = channelsFromStringList(channels);
    try {
        knob->setExcludedChannels(row, chans);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

QStringList
ChannelSetParam::getExcludedChannels(int row) const
{
    QStringList ret;
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return ret;
    }
    try {
        std::vector<std::string> chans = knob->getExcludedChannels(row);
        for (std::vector<std::string>::const_iterator it = chans.begin(); it != chans.end(); ++it) {
            ret.push_back(QString::fromUtf8(it->c_str()));
        }
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }

    return ret;
}

int
ChannelSetParam::addLayer(const QString& layerID,
                          const QStringList& channels)
{
    if (!checkIsEditable()) {
        return -1;
    }
    if (!recordEdit(getInternalKnob())) {
        return -1;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return -1;
    }
    std::vector<std::string> chans = channelsFromStringList(channels);

    return knob->addLayer(layerID.toStdString(), &chans);
}

int
ChannelSetParam::addRegex(const QString& pattern)
{
    if (!checkIsEditable()) {
        return -1;
    }
    if (!recordEdit(getInternalKnob())) {
        return -1;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return -1;
    }

    return knob->addRegex(pattern.toStdString());
}

void
ChannelSetParam::removeRow(int row)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    try {
        knob->removeRow(row);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

QString
ChannelSetParam::getSummary() const
{
    KnobChannelSetPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->getSummary().c_str());
}

////////////////////LayerSelectParam

LayerSelectParam::LayerSelectParam(const KnobLayerSelectPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

LayerSelectParam::~LayerSelectParam()
{
}

QString
LayerSelectParam::getLayer() const
{
    KnobLayerSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->getLayer().c_str());
}

void
LayerSelectParam::setLayer(const QString& layerID)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobLayerSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    knob->setLayer(layerID.toStdString());
}

QStringList
LayerSelectParam::getChannels() const
{
    QStringList ret;
    KnobLayerSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return ret;
    }
    std::vector<std::string> channels = knob->getChannels();
    for (std::vector<std::string>::const_iterator it = channels.begin(); it != channels.end(); ++it) {
        ret.push_back(QString::fromUtf8(it->c_str()));
    }

    return ret;
}

void
LayerSelectParam::setChannels(const QStringList& channels)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobLayerSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    std::vector<std::string> chans = channelsFromStringList(channels);
    try {
        knob->setChannels(chans);
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

QString
LayerSelectParam::getSummary() const
{
    KnobLayerSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->getSummary().c_str());
}

////////////////////ChannelSelectParam

ChannelSelectParam::ChannelSelectParam(const KnobChannelSelectPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

ChannelSelectParam::~ChannelSelectParam()
{
}

QString
ChannelSelectParam::get() const
{
    KnobChannelSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->get().c_str());
}

void
ChannelSelectParam::set(const QString& value)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    knob->set(value.toStdString());
}

void
ChannelSelectParam::setNone()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobChannelSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    knob->setNone();
}

bool
ChannelSelectParam::isNone() const
{
    KnobChannelSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return true;
    }

    return knob->isNone();
}

QString
ChannelSelectParam::getSummary() const
{
    KnobChannelSelectPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->getSummary().c_str());
}

////////////////////ShuffleMapParam

static KnobLayerSelectPtr
shuffleMapGetSlotKnob(const KnobShuffleMapPtr& knob,
                      const std::string& slot)
{
    if (!knob) {
        return KnobLayerSelectPtr();
    }
    KnobHolder* holder = knob->getHolder();
    if (!holder) {
        return KnobLayerSelectPtr();
    }

    return holder->getKnobByNameAndType<KnobLayerSelect>(slot);
}

/**
 * @brief The channel names of the layer currently selected on "slot" (one of in1/in2/out1/out2),
 * resolved the same way Shuffle itself resolves an output layer ID: a colour view's own
 * channels (e.g. just "A" for alpha), then the project's
 * layer registry. This is a pure function of the knob's stored selection, independent of
 * whether the corresponding input is actually connected.
 **/
static bool
shuffleMapResolveLayerChannels(const KnobShuffleMapPtr& knob,
                               const std::string& slot,
                               std::vector<std::string>* channels,
                               std::string* error)
{
    KnobLayerSelectPtr slotKnob = shuffleMapGetSlotKnob(knob, slot);

    if (!slotKnob) {
        *error = "\"" + slot + "\" is not a slot on this node";
        return false;
    }
    std::string layerID = slotKnob->getLayer();
    if (layerID.empty()) {
        *error = "slot \"" + slot + "\" has no layer selected";
        return false;
    }
    if (ImageLayerDesc::isColorViewID(layerID)) {
        *channels = ImageLayerDesc::getColorView(layerID).getChannels();
        return true;
    }
    KnobHolder* holder = knob->getHolder();
    AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ImageLayerDesc desc;
    if (project && project->findLayer(layerID, &desc)) {
        *channels = desc.getChannels();
        return true;
    }

    *error = "slot \"" + slot + "\"'s layer is not resolvable";
    return false;
}

static bool
shuffleMapFindChannelIndex(const std::vector<std::string>& channels,
                           const std::string& channel,
                           int* index)
{
    for (std::size_t i = 0; i < channels.size(); ++i) {
        if (channels[i] == channel) {
            *index = (int)i;
            return true;
        }
    }

    return false;
}

// '#' can't appear in a channel name (LayerRegistry allows only letters, digits and '_'), so
// "#N" never collides with a channel literally named "N".
static const char kShuffleMapIndexMarker = '#';

static bool
shuffleMapParseIndex(const std::string& text,
                     int* index)
{
    if ((text.size() < 2) || (text.size() > 10) || (text[0] != kShuffleMapIndexMarker)) {
        return false;
    }
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (!std::isdigit((unsigned char)text[i])) {
            return false;
        }
    }
    *index = std::atoi(text.c_str() + 1);

    return true;
}

/**
 * @brief channel's index on slot: "#N" for index N, whatever the slot's layer, or else a
 * channel name of the slot's current layer.
 **/
static bool
shuffleMapResolveChannelIndex(const KnobShuffleMapPtr& knob,
                              const std::string& slot,
                              const std::string& channel,
                              int* index,
                              std::string* error)
{
    if (shuffleMapParseIndex(channel, index)) {
        return true;
    }

    std::vector<std::string> channels;
    std::string resolveError;
    const bool resolved = shuffleMapResolveLayerChannels(knob, slot, &channels, &resolveError);

    if (resolved && shuffleMapFindChannelIndex(channels, channel, index)) {
        return true;
    }
    *error = resolved ? ("\"" + channel + "\" is not a channel of " + slot + "'s current layer") : resolveError;

    return false;
}

/**
 * @brief "slot.<name>" for index on slot's current layer, or "slot.#<index>" when the slot has
 * no layer channel at that index, so a stored row always has a form
 * shuffleMapResolveChannelIndex() reads back to the same index.
 **/
static std::string
shuffleMapFormatChannel(const KnobShuffleMapPtr& knob,
                        const std::string& slot,
                        int index)
{
    if (index < 0) {
        return std::string();
    }
    std::vector<std::string> channels;
    std::string error;
    if (shuffleMapResolveLayerChannels(knob, slot, &channels, &error) && ((std::size_t)index < channels.size())) {
        return slot + "." + channels[index];
    }

    return slot + "." + kShuffleMapIndexMarker + std::to_string(index);
}

/**
 * @brief Splits "slot.channel" at the first '.'. Neither half may be empty.
 **/
static bool
shuffleMapSplit(const std::string& s,
                std::string* slot,
                std::string* channel)
{
    std::size_t pos = s.find('.');

    if (pos == std::string::npos || pos == 0 || pos == s.size() - 1) {
        return false;
    }
    *slot = s.substr(0, pos);
    *channel = s.substr(pos + 1);

    return true;
}

static bool
shuffleMapParseDst(const KnobShuffleMapPtr& knob,
                   const QString& dstStr,
                   int* outSlot,
                   int* outIndex,
                   std::string* error)
{
    std::string dst = dstStr.toStdString();
    std::string slot, channel;

    if (!shuffleMapSplit(dst, &slot, &channel)) {
        *error = "malformed destination \"" + dst + "\"";
        return false;
    }
    if (slot == "out1") {
        *outSlot = 1;
    } else if (slot == "out2") {
        *outSlot = 2;
    } else {
        *error = "\"" + slot + "\" is not an output slot";
        return false;
    }

    return shuffleMapResolveChannelIndex(knob, slot, channel, outIndex, error);
}

static bool
shuffleMapParseSrc(const KnobShuffleMapPtr& knob,
                   const QString& srcStr,
                   ShuffleSource* src,
                   std::string* error)
{
    std::string s = srcStr.toStdString();

    if (s == "0") {
        *src = ShuffleSource::makeZero();
        return true;
    }
    if (s == "1") {
        *src = ShuffleSource::makeOne();
        return true;
    }

    std::string slot, channel;
    if (!shuffleMapSplit(s, &slot, &channel)) {
        *error = "malformed source \"" + s + "\"";
        return false;
    }

    int slotNumber = 0;
    if (slot == "in1") {
        slotNumber = 1;
    } else if (slot == "in2") {
        slotNumber = 2;
    } else {
        *error = "\"" + slot + "\" is not an input slot";
        return false;
    }

    int index = 0;
    if (!shuffleMapResolveChannelIndex(knob, slot, channel, &index, error)) {
        return false;
    }
    *src = ShuffleSource::makeInput(slotNumber, index);

    return true;
}

static std::string
shuffleMapFormatSrc(const KnobShuffleMapPtr& knob,
                    const ShuffleSource& src)
{
    switch (src.kind) {
    case ShuffleSource::eZero:
        return "0";
    case ShuffleSource::eOne:
        return "1";
    case ShuffleSource::eInput:
        return shuffleMapFormatChannel(knob, (src.slot == 1) ? "in1" : "in2", src.index);
    }

    return std::string();
}

static std::string
shuffleMapFormatDst(const KnobShuffleMapPtr& knob,
                    int outSlot,
                    int outIndex)
{
    return shuffleMapFormatChannel(knob, (outSlot == 1) ? "out1" : "out2", outIndex);
}

/**
 * @brief dst's channel resolved through the owning node's getEffectiveSource(), which
 * turns an implicit source into 0 for a None slot or a channel beyond its layer's channel
 * count. Falls back to the knob's own stored-or-identity source when the knob is not
 * currently attached to a ShuffleMapHolder node.
 **/
static ShuffleSource
shuffleMapEffectiveSource(const KnobShuffleMapPtr& knob,
                          int outSlot,
                          int outIndex)
{
    KnobHolder* holder = knob->getHolder();
    ShuffleMapHolder* effect = dynamic_cast<ShuffleMapHolder*>(holder);

    if (effect) {
        AppInstancePtr app = holder->getApp();
        const double time = app ? app->getTimeLine()->currentFrame() : 0.;

        return effect->getEffectiveSource(outSlot, outIndex, time, ViewIdx(0));
    }

    return knob->getSource(outSlot, outIndex);
}

std::map<std::string, std::string>
getShuffleMapModifiedConnections(const KnobShuffleMapPtr& knob)
{
    std::map<std::string, std::string> ret;

    if (!knob) {
        return ret;
    }

    typedef std::map<std::pair<int, int>, ShuffleSource> RowsByChannel;
    RowsByChannel currentByChannel;
    std::vector<ShuffleMapRow> currentRows = knob->getRows();
    for (std::vector<ShuffleMapRow>::const_iterator it = currentRows.begin(); it != currentRows.end(); ++it) {
        currentByChannel[std::make_pair(it->outSlot, it->outIndex)] = it->src;
    }

    RowsByChannel defaultByChannel;
    std::vector<ShuffleMapRow> defaultRows = knob->decodeRows(knob->getDefaultValue(0));
    for (std::vector<ShuffleMapRow>::const_iterator it = defaultRows.begin(); it != defaultRows.end(); ++it) {
        defaultByChannel[std::make_pair(it->outSlot, it->outIndex)] = it->src;
    }

    std::set<std::pair<int, int>> channels;
    for (RowsByChannel::const_iterator it = currentByChannel.begin(); it != currentByChannel.end(); ++it) {
        channels.insert(it->first);
    }
    for (RowsByChannel::const_iterator it = defaultByChannel.begin(); it != defaultByChannel.end(); ++it) {
        channels.insert(it->first);
    }

    for (std::set<std::pair<int, int>>::const_iterator it = channels.begin(); it != channels.end(); ++it) {
        int outSlot = it->first;
        int outIndex = it->second;

        RowsByChannel::const_iterator curIt = currentByChannel.find(*it);
        ShuffleSource currentSrc = (curIt != currentByChannel.end()) ? curIt->second : knob->implicitDefault(outSlot, outIndex);

        RowsByChannel::const_iterator defIt = defaultByChannel.find(*it);
        ShuffleSource defaultSrc = (defIt != defaultByChannel.end()) ? defIt->second : knob->implicitDefault(outSlot, outIndex);

        if (currentSrc == defaultSrc) {
            continue;
        }

        std::string dst = shuffleMapFormatDst(knob, outSlot, outIndex);
        if (dst.empty()) {
            continue;
        }
        std::string src = shuffleMapFormatSrc(knob, currentSrc);
        if (src.empty()) {
            continue;
        }
        ret[dst] = src;
    }

    return ret;
}

ShuffleMapParam::ShuffleMapParam(const KnobShuffleMapPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

ShuffleMapParam::~ShuffleMapParam()
{
}

void
ShuffleMapParam::connect(const QString& src,
                         const QString& dst)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobShuffleMapPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    int outSlot = 0, outIndex = 0;
    std::string error;
    if (!shuffleMapParseDst(knob, dst, &outSlot, &outIndex, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
        return;
    }
    ShuffleSource source;
    if (!shuffleMapParseSrc(knob, src, &source, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
        return;
    }
    knob->setSource(outSlot, outIndex, source);
}

void
ShuffleMapParam::disconnect(const QString& dst)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobShuffleMapPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    int outSlot = 0, outIndex = 0;
    std::string error;
    if (!shuffleMapParseDst(knob, dst, &outSlot, &outIndex, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
        return;
    }
    knob->clear(outSlot, outIndex);
}

QString
ShuffleMapParam::getSource(const QString& dst) const
{
    KnobShuffleMapPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return QString();
    }
    int outSlot = 0, outIndex = 0;
    std::string error;
    if (!shuffleMapParseDst(knob, dst, &outSlot, &outIndex, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
        return QString();
    }
    ShuffleSource source = shuffleMapEffectiveSource(knob, outSlot, outIndex);

    return QString::fromUtf8(shuffleMapFormatSrc(knob, source).c_str());
}

std::map<std::string, std::string>
ShuffleMapParam::getConnections() const
{
    std::map<std::string, std::string> ret;
    KnobShuffleMapPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return ret;
    }

    static const char* const outSlotNames[2] = { "out1", "out2" };
    for (int s = 0; s < 2; ++s) {
        int outSlot = s + 1;
        std::vector<std::string> channels;
        std::string error;
        if (!shuffleMapResolveLayerChannels(knob, outSlotNames[s], &channels, &error)) {
            // out2 with no layer selected (None) contributes nothing.
            continue;
        }
        for (std::size_t i = 0; i < channels.size(); ++i) {
            ShuffleSource source = shuffleMapEffectiveSource(knob, outSlot, (int)i);
            std::string src = shuffleMapFormatSrc(knob, source);
            if (src.empty()) {
                continue;
            }
            ret[std::string(outSlotNames[s]) + "." + channels[i]] = src;
        }
    }

    return ret;
}

void
ShuffleMapParam::reset()
{
    if (!checkIsEditable()) {
        return;
    }
    if (!recordEdit(getInternalKnob())) {
        return;
    }
    KnobShuffleMapPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    knob->reset();
}

bool
ShuffleMapParam::setExpression(const QString& /*expr*/,
                               bool /*hasRetVariable*/,
                               int /*dimension*/)
{
    PyErr_SetString(PyExc_ValueError, "The mapping parameter does not support expressions");

    return false;
}

////////////////////ButtonParam

ButtonParam::ButtonParam(const KnobButtonPtr& knob)
    : Param(knob)
    , _buttonKnob( std::dynamic_pointer_cast<KnobButton>(knob) )
{
}

ButtonParam::~ButtonParam()
{
}

void
ButtonParam::trigger()
{
    KnobButtonPtr knob = lockOrRaise(_buttonKnob, "parameter");
    if (!knob) {
        return;
    }
    // A Write's render button saves the project for the render process, and that save may wait
    // for an auto-save whose save callback needs the Python lock.
    PythonGILUnlocker pgl;

    knob->trigger();
}

void
ButtonParam::setScript(const QString& script)
{
    KnobButtonPtr knob = lockOrRaise(_buttonKnob, "parameter");
    if (!knob) {
        return;
    }
    if (!knob->isUserKnob()) {
        PyErr_SetString(PyExc_ValueError, "Only a user button runs a script.");

        return;
    }
    KnobHolder* holder = knob->getHolder();
    if (!holder) {
        knob->setScript(script.toStdString());

        return;
    }
    UserKnobSpec spec = specFromKnob(knob);
    Serialization::KnobButtonExtraSerialization extra;
    extra.script = script.toStdString();
    spec.extra = extra;
    std::string error;
    if (!applySpec(holder, knob, spec, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
    }
}

QString
ButtonParam::getScript() const
{
    KnobButtonPtr knob = lockOrRaise(_buttonKnob, "parameter");
    if (!knob) {
        return QString();
    }

    return QString::fromUtf8(knob->getScript().c_str());
}

////////////////////SeparatorParam

SeparatorParam::SeparatorParam(const KnobSeparatorPtr& knob)
    : Param(knob)
    , _separatorKnob( std::dynamic_pointer_cast<KnobSeparator>(knob) )
{
}

SeparatorParam::~SeparatorParam()
{
}

///////////////////GroupParam

GroupParam::GroupParam(const KnobGroupPtr& knob)
    : Param(knob)
    , _groupKnob( std::dynamic_pointer_cast<KnobGroup>(knob) )
{
}

GroupParam::~GroupParam()
{
}

void
GroupParam::addParam(const Param* param)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!param) {
        return;
    }
    KnobIPtr knob = param->getLiveKnob();

    if (!knob || !knob->isUserKnob() || !checkHolderIsEditable(knob->getHolder())) {
        return;
    }
    KnobGroupPtr group = lockOrRaise(_groupKnob, "parameter");
    if (!group) {
        return;
    }
    group->addKnob(knob);
}

void
GroupParam::setAsTab()
{
    if (!checkIsEditable()) {
        return;
    }
    KnobGroupPtr group = lockOrRaise(_groupKnob, "parameter");
    if ( !group || !group->isUserKnob() ) {
        return;
    }
    group->setAsTab();
}

void
GroupParam::setOpened(bool opened)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobGroupPtr group = lockOrRaise(_groupKnob, "parameter");
    if (!group) {
        return;
    }
    group->setValue(opened, ViewSpec::current(), 0);
}

bool
GroupParam::getIsOpened() const
{
    KnobGroupPtr group = lockOrRaise(_groupKnob, "parameter");
    if (!group) {
        return false;
    }
    return group->getValue();
}

//////////////////////PageParam

PageParam::PageParam(const KnobPagePtr& knob)
    : Param(knob)
    , _pageKnob( std::dynamic_pointer_cast<KnobPage>(knob) )
{
}

PageParam::~PageParam()
{
}

void
PageParam::addParam(const Param* param)
{
    if (!checkIsEditable()) {
        return;
    }
    if (!param) {
        return;
    }
    KnobIPtr knob = param->getLiveKnob();

    if (!knob || !knob->isUserKnob() || !checkHolderIsEditable(knob->getHolder())) {
        return;
    }
    KnobPagePtr pageKnob = lockOrRaise(_pageKnob, "parameter");

    if ( !pageKnob ) {
        return;
    }
    pageKnob->addKnob( knob );
}

////////////////////ParametricParam
ParametricParam::ParametricParam(const KnobParametricPtr& knob)
    : Param( std::dynamic_pointer_cast<KnobI>(knob) )
    , _parametricKnob(knob)
{
}

ParametricParam::~ParametricParam()
{
}

void
ParametricParam::setCurveColor(int dimension,
                               double r,
                               double g,
                               double b)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return;
    }
    param->setCurveColor(dimension, r, g, b);
}

void
ParametricParam::getCurveColor(int dimension,
                               ColorTuple& ret) const
{
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return;
    }
    param->getCurveColor(dimension, &ret.r, &ret.g, &ret.b);
    ret.a = 1.;
}

StatusEnum
ParametricParam::addControlPoint(int dimension,
                                 double key,
                                 double value,
                                 KeyframeTypeEnum interpolation)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->addControlPoint(eValueChangedReasonNatronInternalEdited, dimension, key, value, interpolation);
}

StatusEnum
ParametricParam::addControlPoint(int dimension,
                                 double key,
                                 double value,
                                 double leftDerivative,
                                 double rightDerivative,
                                 KeyframeTypeEnum interpolation)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->addControlPoint(eValueChangedReasonNatronInternalEdited, dimension, key, value, leftDerivative, rightDerivative, interpolation);
}

StatusEnum
ParametricParam::addControlPointWithWeights(int dimension,
                                            double key,
                                            double value,
                                            double leftDerivative,
                                            double rightDerivative,
                                            double leftWeight,
                                            double rightWeight,
                                            KeyframeTypeEnum interpolation)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    // Not recorded for undo, but refused like every other write while a job reads the knob.
    if (IsolatedJob::refusesPythonWrite(getInternalKnob().get())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    const std::string keyDescription = "the control point of " + param->getName() + " at " + formatNumber(key);
    // Every check runs before the knob is touched, so a rejected call leaves the curve unchanged.
    if (!checkTangentDerivative(leftDerivative, "left", keyDescription) || !checkTangentDerivative(rightDerivative, "right", keyDescription) || !checkTangentWeight(leftWeight, "left", keyDescription) || !checkTangentWeight(rightWeight, "right", keyDescription)) {
        return eStatusFailed;
    }
    KeyTangents tangents;
    tangents.left = leftDerivative;
    tangents.right = rightDerivative;
    tangents.leftWeight = leftWeight;
    tangents.rightWeight = rightWeight;

    return param->addControlPoint(eValueChangedReasonNatronInternalEdited, dimension, key, value, tangents, interpolation);
}

double
ParametricParam::getValue(int dimension,
                          double parametricPosition) const
{
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return 0.;
    }
    double ret;
    StatusEnum stat = param->getValue(dimension, parametricPosition, &ret);

    if (stat == eStatusFailed) {
        ret =  0.;
    }

    return ret;
}

int
ParametricParam::getNControlPoints(int dimension) const
{
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return 0;
    }
    int ret;
    StatusEnum stat = param->getNControlPoints(dimension, &ret);

    if (stat == eStatusFailed) {
        ret = 0;
    }

    return ret;
}

StatusEnum
ParametricParam::getNthControlPoint(int dimension,
                                    int nthCtl,
                                    double* key,
                                    double* value,
                                    double* leftDerivative,
                                    double* rightDerivative,
                                    double* leftWeight,
                                    double* rightWeight) const
{
    *key = 0.;
    *value = 0.;
    *leftDerivative = 0.;
    *rightDerivative = 0.;
    *leftWeight = Interpolation::kDefaultTangentWeight;
    *rightWeight = Interpolation::kDefaultTangentWeight;
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    KeyTangents tangents;
    const StatusEnum status = param->getNthControlPoint(dimension, nthCtl, key, value, &tangents);
    if (status == eStatusOK) {
        *leftDerivative = tangents.left;
        *rightDerivative = tangents.right;
        *leftWeight = tangents.leftWeight;
        *rightWeight = tangents.rightWeight;
    }

    return status;
}

StatusEnum
ParametricParam::setNthControlPoint(int dimension,
                                    int nthCtl,
                                    double key,
                                    double value,
                                    double leftDerivative,
                                    double rightDerivative)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->setNthControlPoint(eValueChangedReasonNatronInternalEdited, dimension, nthCtl, key, value, leftDerivative, rightDerivative);
}

StatusEnum
ParametricParam::setNthControlPointWithWeights(int dimension,
                                               int nthCtl,
                                               double key,
                                               double value,
                                               double leftDerivative,
                                               double rightDerivative,
                                               double leftWeight,
                                               double rightWeight)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    // Not recorded for undo, but refused like every other write while a job reads the knob.
    if (IsolatedJob::refusesPythonWrite(getInternalKnob().get())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    const std::string keyDescription = "control point " + std::to_string(nthCtl) + " of " + param->getName();
    // Every check runs before the knob is touched, so a rejected call leaves the curve unchanged.
    if (!checkTangentDerivative(leftDerivative, "left", keyDescription) || !checkTangentDerivative(rightDerivative, "right", keyDescription) || !checkTangentWeight(leftWeight, "left", keyDescription) || !checkTangentWeight(rightWeight, "right", keyDescription)) {
        return eStatusFailed;
    }
    KeyTangents tangents;
    tangents.left = leftDerivative;
    tangents.right = rightDerivative;
    tangents.leftWeight = leftWeight;
    tangents.rightWeight = rightWeight;

    return param->setNthControlPoint(eValueChangedReasonNatronInternalEdited, dimension, nthCtl, key, value, tangents);
}

KeyframeTypeEnum
ParametricParam::getNthControlPointInterpolation(int dimension,
                                                 int nthCtl) const
{
    KnobParametricPtr param = _parametricKnob.lock();
    if (!param || (dimension < 0) || (dimension >= param->getDimension())) {
        return eKeyframeTypeNone;
    }
    CurvePtr curve = param->getParametricCurve(dimension);
    KeyFrame key;
    if (!curve || !curve->getKeyFrameWithIndex(nthCtl, &key)) {
        return eKeyframeTypeNone;
    }

    return key.getInterpolation();
}

StatusEnum
ParametricParam::setNthControlPointInterpolation(int dimension,
                                                 int nThCtl,
                                                 KeyframeTypeEnum interpolation)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->setNthControlPointInterpolation(eValueChangedReasonNatronInternalEdited, dimension, nThCtl, interpolation);
}

StatusEnum
ParametricParam::deleteControlPoint(int dimension,
                                    int nthCtl)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->deleteControlPoint(eValueChangedReasonNatronInternalEdited, dimension, nthCtl);
}

StatusEnum
ParametricParam::deleteAllControlPoints(int dimension)
{
    if (!checkIsEditable()) {
        return eStatusFailed;
    }
    if (!recordEdit(getInternalKnob())) {
        return eStatusFailed;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return eStatusFailed;
    }
    return param->deleteAllControlPoints(eValueChangedReasonNatronInternalEdited, dimension);
}

void
ParametricParam::setDefaultCurvesFromCurrentCurves()
{
    if (!checkIsEditable()) {
        return;
    }
    KnobParametricPtr param = lockOrRaise(_parametricKnob, "parameter");
    if (!param) {
        return;
    }
    param->setDefaultCurvesFromCurves();
}

////////////////////ColorWarpPinsParam

ColorWarpPinsParam::ColorWarpPinsParam(const KnobColorWarpPinsPtr& knob)
    : StringParamBase(std::dynamic_pointer_cast<KnobStringBase>(knob))
    , _tKnob(knob)
{
}

ColorWarpPinsParam::~ColorWarpPinsParam()
{
}

bool
ColorWarpPinsParam::readPin(int index,
                            ColorWarpPinData* pin) const
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return false;
    }
    const ColorWarpPinSet pins = knob->getPinSet();
    if ((index < 0) || (index >= (int)pins.pins.size())) {
        PyErr_SetString(PyExc_IndexError, "ColorWarp pin index out of range");

        return false;
    }
    *pin = pins.pins[index];

    return true;
}

bool
ColorWarpPinsParam::beginEdit(int index,
                              ColorWarpPinSet* pins)
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return false;
    }
    *pins = knob->getPinSet();
    if ((index < 0) || (index >= (int)pins->pins.size())) {
        PyErr_SetString(PyExc_IndexError, "ColorWarp pin index out of range");

        return false;
    }
    if (!checkIsEditable() || !recordEdit(getInternalKnob())) {
        return false;
    }

    return true;
}

int
ColorWarpPinsParam::getPinCount() const
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    return knob ? (int)knob->getPinSet().pins.size() : 0;
}

int
ColorWarpPinsParam::addPin(double r,
                           double g,
                           double b,
                           double x,
                           double y,
                           double frame)
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob || !checkIsEditable() || !recordEdit(getInternalKnob())) {
        return -1;
    }
    ColorWarpPinSet pins = knob->getPinSet();
    const double source[3] = { r, g, b };
    const int index = pins.addPin(source, x, y, frame);
    knob->setPinSet(pins);

    return index;
}

void
ColorWarpPinsParam::removePin(int index)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins.erase(pins.pins.begin() + index);
    _tKnob.lock()->setPinSet(pins);
}

QString
ColorWarpPinsParam::getPinName(int index) const
{
    ColorWarpPinData pin;

    return readPin(index, &pin) ? QString::fromStdString(pin.name) : QString();
}

void
ColorWarpPinsParam::setPinName(int index,
                               const QString& name)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].name = name.toStdString();
    _tKnob.lock()->setPinSet(pins);
}

bool
ColorWarpPinsParam::getPinEnabled(int index) const
{
    ColorWarpPinData pin;

    return readPin(index, &pin) && pin.enabled;
}

void
ColorWarpPinsParam::setPinEnabled(int index,
                                  bool enabled)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].enabled = enabled;
    _tKnob.lock()->setPinSet(pins);
}

ColorTuple
ColorWarpPinsParam::getPinSource(int index) const
{
    ColorTuple ret = { 0., 0., 0., 1. };
    ColorWarpPinData pin;

    if (readPin(index, &pin)) {
        ret.r = pin.source[0];
        ret.g = pin.source[1];
        ret.b = pin.source[2];
    }

    return ret;
}

void
ColorWarpPinsParam::setPinSource(int index,
                                 double r,
                                 double g,
                                 double b)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    ColorWarpPinData& pin = pins.pins[index];
    const double source[3] = { r, g, b };
    for (int c = 0; c < 3; ++c) {
        pin.target[c].offset(source[c] - pin.source[c]);
        pin.source[c] = source[c];
    }
    _tKnob.lock()->setPinSet(pins);
}

Double2DTuple
ColorWarpPinsParam::getPinPosition(int index) const
{
    Double2DTuple ret = { 0., 0. };
    ColorWarpPinData pin;

    if (readPin(index, &pin)) {
        ret.x = pin.position[0];
        ret.y = pin.position[1];
    }

    return ret;
}

double
ColorWarpPinsParam::getPinFrame(int index) const
{
    ColorWarpPinData pin;

    return readPin(index, &pin) ? pin.frame : 0.;
}

ColorTuple
ColorWarpPinsParam::getPinTarget(int index,
                                 double frame) const
{
    ColorTuple ret = { 0., 0., 0., 1. };
    ColorWarpPinData pin;

    if (readPin(index, &pin)) {
        ret.r = pin.target[0].valueAt(frame);
        ret.g = pin.target[1].valueAt(frame);
        ret.b = pin.target[2].valueAt(frame);
    }

    return ret;
}

void
ColorWarpPinsParam::setPinTarget(int index,
                                 double r,
                                 double g,
                                 double b,
                                 double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    const double target[3] = { r, g, b };
    for (int c = 0; c < 3; ++c) {
        pins.pins[index].target[c].set(frame, target[c]);
    }
    _tKnob.lock()->setPinSet(pins);
}

void
ColorWarpPinsParam::setPinTargetKey(int index,
                                    double r,
                                    double g,
                                    double b,
                                    double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    const double target[3] = { r, g, b };
    for (int c = 0; c < 3; ++c) {
        pins.pins[index].target[c].setKey(frame, target[c]);
    }
    _tKnob.lock()->setPinSet(pins);
}

double
ColorWarpPinsParam::getPinStrength(int index,
                                   double frame) const
{
    ColorWarpPinData pin;

    return readPin(index, &pin) ? pin.strength.valueAt(frame) : 0.;
}

void
ColorWarpPinsParam::setPinStrength(int index,
                                   double strength,
                                   double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].strength.set(frame, colorWarpClampPinStrength(strength));
    _tKnob.lock()->setPinSet(pins);
}

void
ColorWarpPinsParam::setPinStrengthKey(int index,
                                      double strength,
                                      double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].strength.setKey(frame, colorWarpClampPinStrength(strength));
    _tKnob.lock()->setPinSet(pins);
}

double
ColorWarpPinsParam::getPinFalloff(int index,
                                  double frame) const
{
    ColorWarpPinData pin;

    return readPin(index, &pin) ? pin.falloff.valueAt(frame) : 0.;
}

void
ColorWarpPinsParam::setPinFalloff(int index,
                                  double falloff,
                                  double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].falloff.set(frame, colorWarpClampPinFalloff(falloff));
    _tKnob.lock()->setPinSet(pins);
}

void
ColorWarpPinsParam::setPinFalloffKey(int index,
                                     double falloff,
                                     double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    pins.pins[index].falloff.setKey(frame, colorWarpClampPinFalloff(falloff));
    _tKnob.lock()->setPinSet(pins);
}

bool
ColorWarpPinsParam::getPinHasKey(int index,
                                 double frame) const
{
    ColorWarpPinData pin;

    if (!readPin(index, &pin)) {
        return false;
    }

    return pin.target[0].hasKeyAt(frame) || pin.target[1].hasKeyAt(frame) || pin.target[2].hasKeyAt(frame) || pin.strength.hasKeyAt(frame) || pin.falloff.hasKeyAt(frame);
}

void
ColorWarpPinsParam::removePinKeys(int index,
                                  double frame)
{
    ColorWarpPinSet pins;

    if (!beginEdit(index, &pins)) {
        return;
    }
    ColorWarpPinData& pin = pins.pins[index];
    for (int c = 0; c < 3; ++c) {
        (void)pin.target[c].removeKey(frame);
    }
    (void)pin.strength.removeKey(frame);
    (void)pin.falloff.removeKey(frame);
    _tKnob.lock()->setPinSet(pins);
}

int
ColorWarpPinsParam::getSelectedPin() const
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    return knob ? knob->getPinSet().indexOf(knob->getSelectedPinId()) : -1;
}

void
ColorWarpPinsParam::setSelectedPin(int index)
{
    KnobColorWarpPinsPtr knob = lockOrRaise(_tKnob, "parameter");

    if (!knob) {
        return;
    }
    if (index < 0) {
        knob->setSelectedPinId(0);

        return;
    }
    const ColorWarpPinSet pins = knob->getPinSet();
    if (index >= (int)pins.pins.size()) {
        PyErr_SetString(PyExc_IndexError, "ColorWarp pin index out of range");

        return;
    }
    knob->setSelectedPinId(pins.pins[index].id);
}

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT

