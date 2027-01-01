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

#include "Curve.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"

#include "Engine/CurvePrivate.h"
#include "Engine/Interpolation.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobFile.h"
#include "Engine/Smooth1D.h"

NATRON_NAMESPACE_ENTER

static_assert(int(eKeyframeTypeConstant) == int(Serialization::KeyFrameInterpolation::eConstant), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeLinear) == int(Serialization::KeyFrameInterpolation::eLinear), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeSmooth) == int(Serialization::KeyFrameInterpolation::eSmooth), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeCatmullRom) == int(Serialization::KeyFrameInterpolation::eCatmullRom), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeCubic) == int(Serialization::KeyFrameInterpolation::eCubic), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeHorizontal) == int(Serialization::KeyFrameInterpolation::eHorizontal), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeFree) == int(Serialization::KeyFrameInterpolation::eFree), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeBroken) == int(Serialization::KeyFrameInterpolation::eBroken), "KeyFrameInterpolation must mirror KeyframeTypeEnum");
static_assert(int(eKeyframeTypeNone) == int(Serialization::KeyFrameInterpolation::eNone), "KeyFrameInterpolation must mirror KeyframeTypeEnum");

// The project format validates weights against its own copy of these bounds.
static_assert(Serialization::kKeyFrameDefaultTangentWeight == Interpolation::kDefaultTangentWeight, "tangent weight defaults differ");
static_assert(Serialization::kKeyFrameMinTangentWeight == Interpolation::kMinTangentWeight, "tangent weight minimums differ");
static_assert(Serialization::kKeyFrameMaxTangentWeight == Interpolation::kMaxTangentWeight, "tangent weight maximums differ");

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct KeyFrameCloner
{
    KeyFrame operator()(const KeyFrame & kf) const
    {
        return KeyFrame(kf);
    }
};

NATRON_NAMESPACE_ANONYMOUS_EXIT


/************************************KEYFRAME************************************/

KeyFrame::KeyFrame()
    : _time(0.)
    , _value(0.)
    , _leftDerivative(0.)
    , _rightDerivative(0.)
    , _leftWeight(Interpolation::kDefaultTangentWeight)
    , _rightWeight(Interpolation::kDefaultTangentWeight)
    , _interpolation(eKeyframeTypeSmooth)
{
}

KeyFrame::KeyFrame(double time,
                   double initialValue,
                   double leftDerivative,
                   double rightDerivative,
                   KeyframeTypeEnum interpolation,
                   double leftWeight,
                   double rightWeight)
    : _time(time)
    , _value(initialValue)
    , _leftDerivative(leftDerivative)
    , _rightDerivative(rightDerivative)
    , _leftWeight(Interpolation::kDefaultTangentWeight)
    , _rightWeight(Interpolation::kDefaultTangentWeight)
    , _interpolation(interpolation)
{
    assert( !std::isnan(_time) && !std::isinf(_time) );
    assert( !std::isnan(_value) && !std::isinf(_value) );
    assert( !std::isnan(_leftDerivative) && !std::isinf(_leftDerivative) );
    assert( !std::isnan(_rightDerivative) && !std::isinf(_rightDerivative) );
    setLeftWeight(leftWeight);
    setRightWeight(rightWeight);
}

KeyFrame::KeyFrame(const KeyFrame& other)
    : _time(other._time)
    , _value(other._value)
    , _leftDerivative(other._leftDerivative)
    , _rightDerivative(other._rightDerivative)
    , _leftWeight(other._leftWeight)
    , _rightWeight(other._rightWeight)
    , _interpolation(other._interpolation)
{
    assert( !std::isnan(_time) && !std::isinf(_time) );
    assert( !std::isnan(_value) && !std::isinf(_value) );
    assert( !std::isnan(_leftDerivative) && !std::isinf(_leftDerivative) );
    assert( !std::isnan(_rightDerivative) && !std::isinf(_rightDerivative) );
}

void
KeyFrame::operator=(const KeyFrame & o)
{
    _time = o._time;
    _value = o._value;
    _leftDerivative = o._leftDerivative;
    _rightDerivative = o._rightDerivative;
    _leftWeight = o._leftWeight;
    _rightWeight = o._rightWeight;
    _interpolation = o._interpolation;
    assert( !std::isnan(_time) && !std::isinf(_time) );
    assert( !std::isnan(_value) && !std::isinf(_value) );
    assert( !std::isnan(_leftDerivative) && !std::isinf(_leftDerivative) );
    assert( !std::isnan(_rightDerivative) && !std::isinf(_rightDerivative) );
}

KeyFrame::~KeyFrame()
{
}

void
KeyFrame::setLeftDerivative(double leftDerivative)
{
    _leftDerivative = leftDerivative;
    assert( !std::isnan(_leftDerivative) && !std::isinf(_leftDerivative) );
}

void
KeyFrame::setRightDerivative(double rightDerivative)
{
    _rightDerivative = rightDerivative;
    assert( !std::isnan(_rightDerivative) && !std::isinf(_rightDerivative) );
}

bool
interpolationHasWeights(KeyframeTypeEnum interp)
{
    return (interp == eKeyframeTypeFree) || (interp == eKeyframeTypeBroken);
}

double
KeyFrame::getLeftWeight() const
{
    return _leftWeight;
}

double
KeyFrame::getRightWeight() const
{
    return _rightWeight;
}

void
KeyFrame::setLeftWeight(double w)
{
    if (interpolationHasWeights(_interpolation)) {
        _leftWeight = Interpolation::clampTangentWeight(w);
    }
}

void
KeyFrame::setRightWeight(double w)
{
    if (interpolationHasWeights(_interpolation)) {
        _rightWeight = Interpolation::clampTangentWeight(w);
    }
}

void
KeyFrame::setValue(double value)
{
    _value = value;
    assert( !std::isnan(_value) && !std::isinf(_value) );
}

void
KeyFrame::setTime(double time)
{
    _time = time;
    assert( !std::isnan(_time) && !std::isinf(_time) );
}

void
KeyFrame::setInterpolation(KeyframeTypeEnum interp)
{
    _interpolation = interp;
    if (!interpolationHasWeights(interp)) {
        _leftWeight = Interpolation::kDefaultTangentWeight;
        _rightWeight = Interpolation::kDefaultTangentWeight;
    }
}

KeyframeTypeEnum
KeyFrame::getInterpolation() const
{
    return _interpolation;
}

double
KeyFrame::getValue() const
{
    return _value;
}

double
KeyFrame::getTime() const
{
    return _time;
}

double
KeyFrame::getLeftDerivative() const
{
    return _leftDerivative;
}

double
KeyFrame::getRightDerivative() const
{
    return _rightDerivative;
}

/************************************CURVEPATH************************************/

Curve::Curve()
    : _imp(new CurvePrivate)
{
}

Curve::Curve(KnobI *owner,
             int dimensionInOwner)
    : _imp(new CurvePrivate)
{
    assert(owner);
    _imp->owner = owner;
    _imp->dimensionInOwner = dimensionInOwner;
    //std::string typeName = _imp->owner->typeName(); // crashes because the Knob constructor is not finished at this point
    bool found = false;
    // use RTTI to guess curve type
    if (!found) {
        KnobDouble* k = dynamic_cast<KnobDouble*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeDouble;
            found = true;
        }
    }
    if (!found) {
        KnobColor* k = dynamic_cast<KnobColor*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeDouble;
            found = true;
        }
    }
    if (!found) {
        KnobInt* k = dynamic_cast<KnobInt*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeInt;
            found = true;
        }
    }
    if (!found) {
        KnobChoice* k = dynamic_cast<KnobChoice*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeIntConstantInterp;
            found = true;
        }
    }
    if (!found) {
        KnobString* k = dynamic_cast<KnobString*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeString;
            found = true;
        }
    }
    if (!found) {
        KnobFile* k = dynamic_cast<KnobFile*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeString;
            found = true;
        }
    }
    if (!found) {
        KnobOutputFile* k = dynamic_cast<KnobOutputFile*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeString;
            found = true;
        }
    }
    if (!found) {
        KnobPath* k = dynamic_cast<KnobPath*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeString;
            found = true;
        }
    }
    if (!found) {
        KnobBool* k = dynamic_cast<KnobBool*>(owner);
        if (k) {
            _imp->type = CurvePrivate::eCurveTypeBool;
            found = true;
        }
    }

    if (!found) {
        KnobParametric* parametric = dynamic_cast<KnobParametric*>(owner);
        if (parametric) {
            _imp->isParametric = true;
            found = true;
        }
    }
    assert(found);
}

Curve::Curve(const Curve & other)
    : _imp( new CurvePrivate(*other._imp) )
{
}

std::shared_ptr<const Curve>
Curve::makeLockedCopy() const
{
    QMutexLocker l(&_imp->_lock);
    std::shared_ptr<Curve> copy = std::make_shared<Curve>(*this);
    // Resolved while locked: with an owner the stored range is ignored in favour of the knob's.
    const YRange range = getCurveYRange();
    copy->_imp->owner = NULL;
    copy->_imp->dimensionInOwner = -1;
    copy->_imp->yMin = range.min;
    copy->_imp->yMax = range.max;

    return copy;
}

// Does not clear through clearKeyFrames(): that would notify an owner that may be mid-destruction.
Curve::~Curve()
{
}

void
Curve::setPeriodic(bool periodic)
{
    KnobContentWrite write;
    QMutexLocker k(&_imp->_lock);
    _imp->isPeriodic = periodic;
    _imp->keyFrames.clear();
    invalidateOwnerContentHash();
}

bool
Curve::isCurvePeriodic() const
{
    return _imp->isPeriodic;
}

void
Curve::operator=(const Curve & other)
{
    *_imp = *other._imp;
    invalidateOwnerContentHash();
}

void
Curve::clearKeyFrames()
{
    KnobContentWrite write;
    QMutexLocker l(&_imp->_lock);

    _imp->keyFrames.clear();
    invalidateOwnerContentHash();
}

bool
Curve::areKeyFramesTimeClampedToIntegers() const
{
    QMutexLocker l(&_imp->_lock);

    return !_imp->isParametric;
}

void
Curve::clone(const Curve & other)
{
    KnobContentWrite write;
    KeyFrameSet otherKeys = other.getKeyFrames_mt_safe();
    QMutexLocker l(&_imp->_lock);

    _imp->keyFrames.clear();
    std::transform( otherKeys.begin(), otherKeys.end(), std::inserter( _imp->keyFrames, _imp->keyFrames.begin() ), KeyFrameCloner() );
    onCurveChanged();
}

void
Curve::toSerialization(Serialization::CurveSerialization* serialization) const
{
    QMutexLocker l(&_imp->_lock);

    serialization->keyframes.clear();
    serialization->keyframes.reserve(_imp->keyFrames.size());
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        Serialization::KeyFrameSerialization keyframe;
        keyframe.time = it->getTime();
        keyframe.value = it->getValue();
        keyframe.interpolation = (int)it->getInterpolation();
        keyframe.leftDerivative = it->getLeftDerivative();
        keyframe.rightDerivative = it->getRightDerivative();
        keyframe.leftWeight = it->getLeftWeight();
        keyframe.rightWeight = it->getRightWeight();
        serialization->keyframes.push_back(keyframe);
    }
}

void
Curve::fromSerialization(const Serialization::CurveSerialization& serialization)
{
    KnobContentWrite write;
    KeyFrameSet keys;

    for (std::vector<Serialization::KeyFrameSerialization>::const_iterator it = serialization.keyframes.begin(); it != serialization.keyframes.end(); ++it) {
        KeyFrame k(it->time, it->value, it->leftDerivative, it->rightDerivative, (KeyframeTypeEnum)it->interpolation, it->leftWeight, it->rightWeight);
        keys.insert(k);
    }

    // A project file keeps the derivatives of free and broken keys only: the others are computed
    // from the neighbouring keys, as editing the curve would.
    QMutexLocker l(&_imp->_lock);
    setKeyframesInternal(keys, true);
}

void
Curve::appendContentHash(ContentHasher& h) const
{
    QMutexLocker l(&_imp->_lock);

    h.appendBool(_imp->isPeriodic);
    h.appendDouble(_imp->xMin);
    h.appendDouble(_imp->xMax);
    h.appendDouble(_imp->yMin);
    h.appendDouble(_imp->yMax);
    h.appendU64(_imp->keyFrames.size());
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        h.appendDouble(it->getTime());
        h.appendDouble(it->getValue());
        h.appendI64((int)it->getInterpolation());
        h.appendDouble(it->getLeftDerivative());
        h.appendDouble(it->getRightDerivative());
        h.appendDouble(it->getLeftWeight());
        h.appendDouble(it->getRightWeight());
    }
}

bool
Curve::cloneAndCheckIfChanged(const Curve& other)
{
    KnobContentWrite write;
    KeyFrameSet otherKeys = other.getKeyFrames_mt_safe();
    QMutexLocker l(&_imp->_lock);
    bool hasChanged = false;

    if ( otherKeys.size() != _imp->keyFrames.size() ) {
        hasChanged = true;
    }
    if (!hasChanged) {
        assert( otherKeys.size() == _imp->keyFrames.size() );
        KeyFrameSet::iterator oit = otherKeys.begin();
        for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it, ++oit) {
            if (*it != *oit) {
                hasChanged = true;
                break;
            }
        }
    }
    if (hasChanged) {
        _imp->keyFrames.clear();
        std::transform( otherKeys.begin(), otherKeys.end(), std::inserter( _imp->keyFrames, _imp->keyFrames.begin() ), KeyFrameCloner() );
        onCurveChanged();
    }

    return hasChanged;
}

namespace {

enum AutomaticRoleEnum {
    eAutomaticRoleNone,
    eAutomaticRoleValueOnly,
    eAutomaticRoleCubic,
    eAutomaticRoleLinear
};

bool
hasWrappingNeighbours(const KeyFrameSet& keys,
                      bool periodic)
{
    return periodic && (keys.size() > 1);
}

KeyFrameSet::const_iterator
previousKeyWrapping(const KeyFrameSet& keys,
                    KeyFrameSet::const_iterator it)
{
    if (it == keys.begin()) {
        it = keys.end();
    }

    return --it;
}

KeyFrameSet::const_iterator
nextKeyWrapping(const KeyFrameSet& keys,
                KeyFrameSet::const_iterator it)
{
    ++it;

    return (it == keys.end()) ? keys.begin() : it;
}

// How refreshing the keyframe reads its neighbours' derivatives. Without a wrapping neighbour an
// end keyframe is computed as linear whatever its type, horizontal aside, as in
// Interpolation::autoComputeDerivatives().
AutomaticRoleEnum
automaticRole(const KeyFrameSet& keys,
              KeyFrameSet::const_iterator it,
              bool periodic)
{
    const KeyframeTypeEnum interp = it->getInterpolation();
    if ((interp == eKeyframeTypeBroken) || (interp == eKeyframeTypeFree) || (interp == eKeyframeTypeNone)) {
        return eAutomaticRoleNone;
    }
    if (!hasWrappingNeighbours(keys, periodic) && (interp != eKeyframeTypeHorizontal)) {
        KeyFrameSet::const_iterator next = it;
        ++next;
        if ((it == keys.begin()) || (next == keys.end())) {
            return eAutomaticRoleLinear;
        }
    }
    switch (interp) {
    case eKeyframeTypeLinear:
        return eAutomaticRoleLinear;
    case eKeyframeTypeCubic:
        return eAutomaticRoleCubic;
    default:
        return eAutomaticRoleValueOnly;
    }
}

bool
isCubicRunKey(const KeyFrameSet& keys,
              KeyFrameSet::const_iterator it,
              bool periodic)
{
    return automaticRole(keys, it, periodic) == eAutomaticRoleCubic;
}

// Two keyframes before pos and two after it (last is one past the end), the radius a change
// reaches through neighbours' derivatives, on a curve that is not periodic. A cubic keyframe's
// slopes depend on every keyframe of its run of cubic ones, and the keyframes either side of a
// run read its end slopes, so the span grows to take in each run it touches and one keyframe
// beyond.
void
nearSpanBounds(const KeyFrameSet& keys,
               KeyFrameSet::const_iterator pos,
               KeyFrameSet::const_iterator* first,
               KeyFrameSet::const_iterator* last)
{
    *first = pos;
    for (int i = 0; i < 2 && *first != keys.begin(); ++i) {
        --*first;
    }
    while ((*first != keys.begin()) && isCubicRunKey(keys, *first, false)) {
        --*first;
    }
    *last = pos;
    for (int i = 0; i < 3 && *last != keys.end(); ++i) {
        ++*last;
    }
    while (*last != keys.end()) {
        KeyFrameSet::const_iterator lastIncluded = *last;
        --lastIncluded;
        if (!isCubicRunKey(keys, lastIncluded, false)) {
            break;
        }
        ++*last;
    }
}

struct AutoDerivativeInputs {
    KeyframeTypeEnum interp;
    KeyframeTypeEnum prevType;
    KeyframeTypeEnum nextType;
    double tprev, vprev;
    double tcur, vcur;
    double tnext, vnext;
    double vprevDerivRight;
    double vnextDerivLeft;
};

void
gatherAutoDerivativeInputs(const KeyFrameSet& keys,
                           KeyFrameSet::const_iterator key,
                           bool periodic,
                           double period,
                           AutoDerivativeInputs* in)
{
    assert(key != keys.end());
    in->interp = key->getInterpolation();
    in->tcur = key->getTime();
    in->vcur = key->getValue();

    if (key == keys.begin()) {
        if (hasWrappingNeighbours(keys, periodic)) {
            KeyFrameSet::const_reverse_iterator prev = keys.rbegin();
            in->tprev = prev->getTime() - period;
            in->vprev = prev->getValue();
            in->vprevDerivRight = prev->getRightDerivative();
            in->prevType = prev->getInterpolation();
        } else {
            in->tprev = in->tcur;
            in->vprev = in->vcur;
            in->vprevDerivRight = 0.;
            in->prevType = eKeyframeTypeNone;
        }
    } else {
        KeyFrameSet::const_iterator prev = key;
        --prev;
        in->tprev = prev->getTime();
        in->vprev = prev->getValue();
        in->vprevDerivRight = prev->getRightDerivative();
        in->prevType = prev->getInterpolation();

        // if prev is the first keyframe, and not edited by the user then interpolate linearly
        if (!periodic && (prev == keys.begin()) && (in->prevType != eKeyframeTypeFree) && (in->prevType != eKeyframeTypeBroken)) {
            in->prevType = eKeyframeTypeLinear;
        }
    }

    KeyFrameSet::const_iterator next = key;
    ++next;
    if (next == keys.end()) {
        if (hasWrappingNeighbours(keys, periodic)) {
            KeyFrameSet::const_iterator start = keys.begin();
            in->tnext = start->getTime() + period;
            in->vnext = start->getValue();
            in->vnextDerivLeft = start->getLeftDerivative();
            in->nextType = start->getInterpolation();
        } else {
            in->tnext = in->tcur;
            in->vnext = in->vcur;
            in->vnextDerivLeft = 0.;
            in->nextType = eKeyframeTypeNone;
        }
    } else {
        in->tnext = next->getTime();
        in->vnext = next->getValue();
        in->vnextDerivLeft = next->getLeftDerivative();
        in->nextType = next->getInterpolation();

        KeyFrameSet::const_iterator nextnext = next;
        ++nextnext;
        // if next is thelast keyframe, and not edited by the user then interpolate linearly
        if (!periodic && (nextnext == keys.end()) && (in->nextType != eKeyframeTypeFree) && (in->nextType != eKeyframeTypeBroken)) {
            in->nextType = eKeyframeTypeLinear;
        }
    }
}

void
computeAutoDerivatives(const AutoDerivativeInputs& in,
                       double* left,
                       double* right)
{
    Interpolation::autoComputeDerivatives(in.prevType,
                                          in.interp,
                                          in.nextType,
                                          in.tprev, in.vprev,
                                          in.tcur, in.vcur,
                                          in.tnext, in.vnext,
                                          in.vprevDerivRight,
                                          in.vnextDerivLeft,
                                          left, right);
}

KeyFrameSet::iterator
storeAutoDerivatives(KeyFrameSet& keys,
                     KeyFrameSet::const_iterator key,
                     double left,
                     double right)
{
    KeyFrame newKey(*key);
    newKey.setLeftDerivative(left);
    newKey.setRightDerivative(right);
    const KeyFrameSet::const_iterator hint = keys.erase(key);

    return keys.insert(hint, newKey);
}

enum CubicInputEnum {
    eCubicInputNone,
    eCubicInputPrevious,
    eCubicInputNext
};

// The one neighbour derivative a cubic keyframe's slopes are affine in, following the branches of
// Interpolation::autoComputeDerivatives().
CubicInputEnum
cubicInput(const AutoDerivativeInputs& in)
{
    if (in.prevType == eKeyframeTypeLinear) {
        return (in.nextType == eKeyframeTypeLinear) ? eCubicInputNone : eCubicInputNext;
    }

    return eCubicInputPrevious;
}

void
evaluateCubicKey(AutoDerivativeInputs in,
                 double input,
                 double* left,
                 double* right)
{
    switch (cubicInput(in)) {
    case eCubicInputPrevious:
        in.vprevDerivRight = input;
        break;
    case eCubicInputNext:
        in.vnextDerivLeft = input;
        break;
    case eCubicInputNone:
        break;
    }
    computeAutoDerivatives(in, left, right);
}

// The solution of x = offset + slope * x. A system with no unique solution falls back to a zero
// input so that the result still depends on the keyframes alone.
double
solveAffineFixedPoint(double offset,
                      double slope)
{
    const double denominator = 1. - slope;
    if (!(std::abs(denominator) > 1e-12)) {
        return 0.;
    }
    const double x = offset / denominator;

    return std::isfinite(x) ? x : 0.;
}

KeyFrameSet::const_iterator
cubicRunStart(const KeyFrameSet& keys,
              KeyFrameSet::const_iterator it,
              bool periodic)
{
    for (std::size_t steps = 0; steps < keys.size(); ++steps) {
        const KeyFrameSet::const_iterator prev = previousKeyWrapping(keys, it);
        if (!isCubicRunKey(keys, prev, periodic)) {
            return it;
        }
        it = prev;
    }

    return keys.begin();
}
} // anon namespace

void
Curve::copyKeyFrameFrom(const Curve& other,
                        double time)
{
    if (&other == this) {
        return;
    }
    // The first and last keys of a periodic curve are each other's neighbours.
    if (other.isCurvePeriodic() || isCurvePeriodic()) {
        clone(other);

        return;
    }

    KnobContentWrite write;
    std::vector<KeyFrame> span;
    {
        QMutexLocker l(&other._imp->_lock);
        const KeyFrameSet& keys = other._imp->keyFrames;
        const KeyFrame probe(time, 0.);
        // The span appendAutomaticKeyTimesNear() refreshes around the keyframe at time, or around
        // the place a removed one left.
        const KeyFrameSet::const_iterator pos = keys.lower_bound(probe);
        KeyFrameSet::const_iterator first, last;
        nearSpanBounds(keys, pos, &first, &last);
        span.assign(first, last);
    }

    const double spanStart = span.empty() ? time : std::min(time, span.front().getTime());
    const double spanEnd = span.empty() ? time : std::max(time, span.back().getTime());

    QMutexLocker l(&_imp->_lock);
    KeyFrameSet::iterator eraseStart = _imp->keyFrames.lower_bound(KeyFrame(spanStart, 0.));
    KeyFrameSet::iterator eraseEnd = _imp->keyFrames.upper_bound(KeyFrame(spanEnd, 0.));
    _imp->keyFrames.erase(eraseStart, eraseEnd);
    _imp->keyFrames.insert(span.begin(), span.end());
    onCurveChanged();
}

void
Curve::clone(const Curve & other,
             SequenceTime offset,
             const RangeD* range)
{
    KnobContentWrite write;
    KeyFrameSet otherKeys = other.getKeyFrames_mt_safe();
    // The range=[0,0] case is obviously a bug in the spec of paramCopy() from the parameter suite:
    // it prevents copying the value of frame 0.
    bool copyRange = range != NULL /*&& (range->min != 0 || range->max != 0)*/;
    QMutexLocker l(&_imp->_lock);

    _imp->keyFrames.clear();
    for (KeyFrameSet::iterator it = otherKeys.begin(); it != otherKeys.end(); ++it) {
        double time = it->getTime();
        if ( copyRange && ( (time < range->min) || (time > range->max) ) ) {
            continue;
        }
        KeyFrame k(*it);
        if (offset != 0) {
            k.setTime(time + offset);
        }
        _imp->keyFrames.insert(k);
    }
    onCurveChanged();
}

double
Curve::getMinimumTimeCovered() const
{
    QMutexLocker l(&_imp->_lock);

    assert( !_imp->keyFrames.empty() );

    return ( *_imp->keyFrames.begin() ).getTime();
}

double
Curve::getMaximumTimeCovered() const
{
    QMutexLocker l(&_imp->_lock);

    assert( !_imp->keyFrames.empty() );

    return ( *_imp->keyFrames.rbegin() ).getTime();
}

bool
Curve::addKeyFrame(KeyFrame key)
{
    KnobContentWrite write;
    QMutexLocker l(&_imp->_lock);

    // the default interpolation for bool, string, chaice, int is constant
    if ( (_imp->type == CurvePrivate::eCurveTypeBool) || (_imp->type == CurvePrivate::eCurveTypeString) ||
         ( _imp->type == CurvePrivate::eCurveTypeInt) ||
         ( _imp->type == CurvePrivate::eCurveTypeIntConstantInterp) ) {
        key.setInterpolation(eKeyframeTypeConstant);
    }


    std::pair<KeyFrameSet::iterator, bool> it = addKeyFrameNoUpdate(key);

    it.first = evaluateCurveChanged(eCurveChangedReasonKeyframeChanged, it.first);
    l.unlock();

    return it.second;
}

bool
Curve::hasKeyFrameEquivalentTo(KeyFrame key) const
{
    QMutexLocker l(&_imp->_lock);

    if ((_imp->type == CurvePrivate::eCurveTypeBool) || (_imp->type == CurvePrivate::eCurveTypeString) || (_imp->type == CurvePrivate::eCurveTypeInt) || (_imp->type == CurvePrivate::eCurveTypeIntConstantInterp)) {
        key.setInterpolation(eKeyframeTypeConstant);
    }
    KeyFrameSet::const_iterator it = find(key.getTime());
    if (it == _imp->keyFrames.end()) {
        return false;
    }
    if ((it->getValue() != key.getValue()) || (it->getInterpolation() != key.getInterpolation()) || (it->getLeftWeight() != key.getLeftWeight()) || (it->getRightWeight() != key.getRightWeight())) {
        return false;
    }

    // Other interpolations derive the tangents from the neighbours; these keep the key's own.
    const KeyframeTypeEnum interpolation = key.getInterpolation();
    if ((interpolation == eKeyframeTypeFree) || (interpolation == eKeyframeTypeBroken)) {
        return (it->getLeftDerivative() == key.getLeftDerivative()) && (it->getRightDerivative() == key.getRightDerivative());
    }

    return true;
}

std::pair<KeyFrameSet::iterator, bool> Curve::addKeyFrameNoUpdate(const KeyFrame & cp)
{
    // PRIVATE - should not lock
    if (!_imp->isParametric) { //< if keyframes are clamped to integers
        std::pair<KeyFrameSet::iterator, bool> newKey = _imp->keyFrames.insert(cp);
        // keyframe at this time exists, erase and insert again
        bool addedKey = true;
        if (!newKey.second) {
            _imp->keyFrames.erase(newKey.first);
            newKey = _imp->keyFrames.insert(cp);
            assert(newKey.second);
            addedKey = false;
        }

        return std::make_pair(newKey.first, addedKey);
    } else {
        bool addedKey = true;
        double paramEps = NATRON_CURVE_X_SPACING_EPSILON;
        for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
            if (std::abs( it->getTime() - cp.getTime() ) < paramEps) {
                _imp->keyFrames.erase(it);
                addedKey = false;
                break;
            }
        }
        std::pair<KeyFrameSet::iterator, bool> newKey = _imp->keyFrames.insert(cp);
        newKey.second = addedKey;

        return newKey;
    }
}

void
Curve::removeKeyFrame(KeyFrameSet::const_iterator it)
{
    KnobContentWrite write;
    // PRIVATE - should not lock
    assert(it != _imp->keyFrames.end());
    KeyFrameSet::const_iterator next = it;
    ++next;
    _imp->keyFrames.erase(it);

    std::vector<double> times;
    appendAutomaticKeyTimesNear(next, true, &times);
    refreshAutomaticDerivatives(times);
    onCurveChanged();
}

void
Curve::removeKeyFrameWithIndex(int index)
{
    KnobContentWrite write;
    if (index == -1) {
        return;
    }
    QMutexLocker l(&_imp->_lock);

    removeKeyFrame( atIndex(index) );
}

void
Curve::removeKeyFrameWithTime(double time)
{
    KnobContentWrite write;
    QMutexLocker l(&_imp->_lock);
    KeyFrameSet::iterator it = find(time);

    if ( it == _imp->keyFrames.end() ) {
        throw std::out_of_range("Curve::removeKeyFrameWithTime: non-existent keyframe");
    }

    removeKeyFrame(it);
}

void
Curve::removeKeyFramesBeforeTime(double time,
                                 std::list<int>* keyframeRemoved)
{
    KnobContentWrite write;
    KeyFrameSet newSet;
    QMutexLocker l(&_imp->_lock);

    for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if (it->getTime() < time) {
            keyframeRemoved->push_back( it->getTime() );
            continue;
        }
        newSet.insert(*it);
    }
    _imp->keyFrames = newSet;
    std::vector<double> times;
    appendAutomaticKeyTimesNear(_imp->keyFrames.begin(), true, &times);
    refreshAutomaticDerivatives(times);
    onCurveChanged();
}

void
Curve::removeKeyFramesAfterTime(double time,
                                std::list<int>* keyframeRemoved)
{
    KnobContentWrite write;
    KeyFrameSet newSet;
    QMutexLocker l(&_imp->_lock);

    for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if (it->getTime() > time) {
            keyframeRemoved->push_back( it->getTime() );
            continue;
        }
        newSet.insert(*it);
    }
    _imp->keyFrames = newSet;
    std::vector<double> times;
    appendAutomaticKeyTimesNear(_imp->keyFrames.end(), true, &times);
    refreshAutomaticDerivatives(times);
    onCurveChanged();
}

bool
Curve::getKeyFrameWithIndex(int index,
                            KeyFrame* k) const
{
    assert(k);
    QMutexLocker l(&_imp->_lock);
    if ( (index < 0) || ( (int)_imp->keyFrames.size() <= index ) ) {
        return false;
    }
    *k = *atIndex(index);

    return true;
}

bool
Curve::getNearestKeyFrameWithTime(double time,
                                  KeyFrame* k) const
{
    assert(k);
    QMutexLocker l(&_imp->_lock);
    if ( _imp->keyFrames.empty() ) {
        return false;
    }
    if (_imp->keyFrames.size() == 1) {
        *k = *_imp->keyFrames.begin();

        return true;
    }

    KeyFrame kt(time, 0.); // virtual keyframe at t for comparison
    KeyFrameSet::const_iterator lower = _imp->keyFrames.lower_bound(kt);
    if ( lower == _imp->keyFrames.end() ) {
        // all elements are before, take the last one
        *k = *_imp->keyFrames.rbegin();

        return true;
    }
    if (lower->getTime() >= time) {
        // we are before the first element, return it
        *k = *lower;

        return true;
    }
    KeyFrameSet::const_iterator upper = _imp->keyFrames.upper_bound(kt);
    if ( upper == _imp->keyFrames.end() ) {
        // no element after this one, return the lower bound
        *k = *lower;

        return true;
    }

    // upper and lower are both valid iterators, take the closest one
    assert(time - lower->getTime() > 0);
    assert(upper->getTime() - time > 0);

    if ( (upper->getTime() - time) < ( time - lower->getTime() ) ) {
        *k = *upper;
    } else {
        *k = *lower;
    }

    return true;
}

bool
Curve::getPreviousKeyframeTime(double time,
                               KeyFrame* k) const
{
    assert(k);
    QMutexLocker l(&_imp->_lock);
    if ( _imp->keyFrames.empty() ) {
        return false;
    }
    KeyFrameSet::const_iterator upper = _imp->keyFrames.end();
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if (it->getTime() > time) {
            upper = it;
            break;
        } else if (it->getTime() == time) {
            if ( it == _imp->keyFrames.begin() ) {
                return false;
            } else {
                --it;
                *k = *it;

                return true;
            }
        }
    }
    if ( upper == _imp->keyFrames.end() ) {
        *k = *_imp->keyFrames.rbegin();

        return true;
    } else if ( upper == _imp->keyFrames.begin() ) {
        return false;
    } else {
        ///If we reach here the previous keyframe is exactly the previous to upper because we already checked
        ///in the for loop that the previous key wasn't equal to the given time
        --upper;
        assert(upper->getTime() < time);
        *k = *upper;

        return true;
    }
}

void
Curve::getKeyFrameTimesAround(double time,
                              int reach,
                              double* before,
                              double* after) const
{
    assert(reach > 0);
    *before = -std::numeric_limits<double>::infinity();
    *after = std::numeric_limits<double>::infinity();

    QMutexLocker l(&_imp->_lock);
    const KeyFrameSet& keys = _imp->keyFrames;
    const KeyFrame probe(time, 0.);
    KeyFrameSet::const_iterator lo = keys.lower_bound(probe);
    int n = 0;
    while ((n < reach) && (lo != keys.begin())) {
        --lo;
        ++n;
    }
    if (n == reach) {
        *before = lo->getTime();
    }
    KeyFrameSet::const_iterator hi = keys.upper_bound(probe);
    for (n = 1; (n < reach) && (hi != keys.end()); ++n) {
        ++hi;
    }
    if (hi != keys.end()) {
        *after = hi->getTime();
    }
}

bool
Curve::getNextKeyframeTime(double time,
                           KeyFrame* k) const
{
    assert(k);
    QMutexLocker l(&_imp->_lock);
    if ( _imp->keyFrames.empty() ) {
        return false;
    }
    KeyFrameSet::const_iterator upper = _imp->keyFrames.end();
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if (it->getTime() > time) {
            upper = it;
            break;
        }
    }
    if ( upper == _imp->keyFrames.end() ) {
        return false;
    } else {
        *k = *upper;

        return true;
    }
}

int
Curve::getNKeyFramesInRange(double first,
                            double last) const
{
    int ret = 0;
    QMutexLocker k(&_imp->_lock);
    KeyFrameSet::const_iterator upper = _imp->keyFrames.end();

    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if (it->getTime() >= first) {
            upper = it;
            break;
        }
    }
    for (; upper != _imp->keyFrames.end(); ++upper) {
        if (upper->getTime() >= last) {
            break;
        }
        ++ret;
    }

    return ret;
}

bool
Curve::getKeyFrameWithTime(double time,
                           KeyFrame* k) const
{
    assert(k);
    QMutexLocker l(&_imp->_lock);
    KeyFrameSet::const_iterator it = find(time);

    if ( it == _imp->keyFrames.end() ) {
        return false;
    }

    *k = *it;

    return true;
}

/// compute interpolation parameters from keyframes and an iterator
/// to the next keyframe (the first with time > t)
static void
interParams(const KeyFrameSet& keyFrames,
            bool isPeriodic,
            double xMin,
            double xMax,
            double* t,
            KeyFrameSet::const_iterator itup,
            double* tcur,
            double* vcur,
            double* vcurDerivRight,
            double* vcurWeightRight,
            KeyframeTypeEnum* interp,
            double* tnext,
            double* vnext,
            double* vnextDerivLeft,
            double* vnextWeightLeft,
            KeyframeTypeEnum* interpNext)
{

    assert(keyFrames.size() >= 1);
    assert( itup == keyFrames.end() || *t < itup->getTime() );
    double period = xMax - xMin;
    if (isPeriodic) {
        // if the curve is periodic, bring back t in the curve keyframes range
        double minKeyFrameX = keyFrames.begin()->getTime() + xMin;
        assert(xMin < xMax);
        if (*t < minKeyFrameX || *t > minKeyFrameX + period) {
            // This will bring t either in minTime <= t <= maxTime or t in the range minTime - (maxTime - minTime) < t < minTime
            *t = std::fmod(*t - minKeyFrameX, period ) + minKeyFrameX;
            if (*t < minKeyFrameX) {
                *t += period;
            }
            assert(*t >= minKeyFrameX && *t <= minKeyFrameX + period);
        }
        itup = keyFrames.upper_bound(KeyFrame(*t, 0.));
    }
    if ( itup == keyFrames.begin() ) {
        // We are in the case where all keys have a greater time
        // If periodic, we are in between xMin and the first keyframe
        if (isPeriodic) {
            *tnext = itup->getTime();
            *vnext = itup->getValue();
            *vnextDerivLeft = itup->getLeftDerivative();
            *vnextWeightLeft = itup->getLeftWeight();
            *interpNext = itup->getInterpolation();
            KeyFrameSet::const_reverse_iterator last =  keyFrames.rbegin();
            *tcur = last->getTime() - period;
            *vcur = last->getValue();
            *vcurDerivRight = last->getRightDerivative();
            *vcurWeightRight = last->getRightWeight();
            *interp = last->getInterpolation();
        } else {
            *tnext = itup->getTime();
            *vnext = itup->getValue();
            *vnextDerivLeft = itup->getLeftDerivative();
            *vnextWeightLeft = itup->getLeftWeight();
            *interpNext = itup->getInterpolation();
            *tcur = *tnext - 1.;
            *vcur = *vnext;
            *vcurDerivRight = 0.;
            *vcurWeightRight = Interpolation::kDefaultTangentWeight;
            *interp = eKeyframeTypeNone;
        }

    } else if ( itup == keyFrames.end() ) {

        // We are in the case where no key has a greater time
        // If periodic, we are in-between the last keyframe and xMax
        if (isPeriodic) {
            KeyFrameSet::const_iterator next = keyFrames.begin();
            KeyFrameSet::const_reverse_iterator prev = keyFrames.rbegin();
            *tcur = prev->getTime();
            *vcur = prev->getValue();
            *vcurDerivRight = prev->getRightDerivative();
            *vcurWeightRight = prev->getRightWeight();
            *interp = prev->getInterpolation();
            *tnext = next->getTime() + period;
            *vnext = next->getValue();
            *vnextDerivLeft = next->getLeftDerivative();
            *vnextWeightLeft = next->getLeftWeight();
            *interpNext = next->getInterpolation();
        } else {

            KeyFrameSet::const_reverse_iterator itlast = keyFrames.rbegin();
            *tcur = itlast->getTime();
            *vcur = itlast->getValue();
            *vcurDerivRight = itlast->getRightDerivative();
            *vcurWeightRight = itlast->getRightWeight();
            *interp = itlast->getInterpolation();
            *tnext = *tcur + 1.;
            *vnext = *vcur;
            *vnextDerivLeft = 0.;
            *vnextWeightLeft = Interpolation::kDefaultTangentWeight;
            *interpNext = eKeyframeTypeNone;
        }
        
    } else {
        // between two keyframes
        // get the last keyframe with time <= t
        KeyFrameSet::const_iterator itcur = itup;
        --itcur;
        assert(itcur->getTime() <= *t);
        *tcur = itcur->getTime();
        *vcur = itcur->getValue();
        *vcurDerivRight = itcur->getRightDerivative();
        *vcurWeightRight = itcur->getRightWeight();
        *interp = itcur->getInterpolation();
        *tnext = itup->getTime();
        *vnext = itup->getValue();
        *vnextDerivLeft = itup->getLeftDerivative();
        *vnextWeightLeft = itup->getLeftWeight();
        *interpNext = itup->getInterpolation();
    }
}

double
Curve::getValueAt(double t,
                  bool doClamp) const
{
    QMutexLocker l(&_imp->_lock);

    if ( _imp->keyFrames.empty() ) {
        //throw std::runtime_error("Curve has no control points!");

        // A curve with no control points is considered to be 0
        // this is to avoid returning StatFailed when KnobParametric::getValue() is called on a parametric curve without control point.
        return 0.;

        // There is no special case for a curve with one (1) keyframe: the result is a linear curve before and after the keyframe.
    //} else if (_imp->keyFrames.size() == 1) {
    //    return _imp->keyFrames.begin()->getValue();
    }

    double v;
#ifdef NATRON_CURVE_USE_CACHE
    std::map<double, double>::const_iterator foundCached = _imp->resultCache.find(t);
    if ( foundCached != _imp->resultCache.end() ) {
        v = foundCached->second;
    } else
#endif
    {
        // even when there is only one keyframe, there may be tangents!
        //if (_imp->keyFrames.size() == 1) {
        //    //if there's only 1 keyframe, don't bother interpolating
        //    return (*_imp->keyFrames.begin()).getValue();
        //}
        double tcur, tnext;
        double vcurDerivRight, vnextDerivLeft, vcurWeightRight, vnextWeightLeft, vcur, vnext;
        KeyframeTypeEnum interp, interpNext;
        KeyFrame k(t, 0.);
        // find the first keyframe with time greater than t
        KeyFrameSet::const_iterator itup;
        itup = _imp->keyFrames.upper_bound(k);
        interParams(_imp->keyFrames,
                    _imp->isPeriodic,
                    _imp->xMin,
                    _imp->xMax,
                    &t,
                    itup,
                    &tcur,
                    &vcur,
                    &vcurDerivRight,
                    &vcurWeightRight,
                    &interp,
                    &tnext,
                    &vnext,
                    &vnextDerivLeft,
                    &vnextWeightLeft,
                    &interpNext);

        v = Interpolation::interpolate(tcur, vcur,
                                       vcurDerivRight,
                                       vnextDerivLeft,
                                       vcurWeightRight,
                                       vnextWeightLeft,
                                       tnext, vnext,
                                       t,
                                       interp,
                                       interpNext);
#ifdef NATRON_CURVE_USE_CACHE
        _imp->resultCache[t] = v;
#endif
    }

    if ( doClamp && mustClamp() ) {
        v = clampValueToCurveYRange(v);
    }

    switch (_imp->type) {
    case CurvePrivate::eCurveTypeString:
    case CurvePrivate::eCurveTypeInt:

        return std::floor(v + 0.5);
    case CurvePrivate::eCurveTypeDouble:

        return v;
    case CurvePrivate::eCurveTypeBool:

        return v >= 0.5 ? 1. : 0.;
    default:

        return v;
    }
} // getValueAt

double
Curve::getDerivativeAt(double t) const
{
    QMutexLocker l(&_imp->_lock);

    if ( _imp->keyFrames.empty() ) {
        throw std::runtime_error("Curve has no control points!");
    }
    assert(_imp->type == CurvePrivate::eCurveTypeDouble); // only real-valued curves can be derived

    // even when there is only one keyframe, there may be tangents!
    //if (_imp->keyFrames.size() == 1) {
    //    //if there's only 1 keyframe, don't bother interpolating
    //    return (*_imp->keyFrames.begin()).getValue();
    //}
    double tcur, tnext;
    double vcurDerivRight, vnextDerivLeft, vcurWeightRight, vnextWeightLeft, vcur, vnext;
    KeyframeTypeEnum interp, interpNext;
    KeyFrame k(t, 0.);
    // find the first keyframe with time greater than t
    KeyFrameSet::const_iterator itup;
    itup = _imp->keyFrames.upper_bound(k);
    interParams(_imp->keyFrames,
                _imp->isPeriodic,
                _imp->xMin,
                _imp->xMax,
                &t,
                itup,
                &tcur,
                &vcur,
                &vcurDerivRight,
                &vcurWeightRight,
                &interp,
                &tnext,
                &vnext,
                &vnextDerivLeft,
                &vnextWeightLeft,
                &interpNext);

    double d;

    if ( mustClamp() ) {
        Curve::YRange minmax = getCurveYRange();
        d = Interpolation::derive_clamp(tcur, vcur,
                                        vcurDerivRight,
                                        vnextDerivLeft,
                                        vcurWeightRight,
                                        vnextWeightLeft,
                                        tnext, vnext,
                                        t,
                                        minmax.min, minmax.max,
                                        interp,
                                        interpNext);
    } else {
        d = Interpolation::derive(tcur, vcur,
                                  vcurDerivRight,
                                  vnextDerivLeft,
                                  vcurWeightRight,
                                  vnextWeightLeft,
                                  tnext, vnext,
                                  t,
                                  interp,
                                  interpNext);
    }

    return d;
} // getDerivativeAt

double
Curve::getIntegrateFromTo(double t1,
                          double t2) const
{
    QMutexLocker l(&_imp->_lock);
    bool opposite = false;

    // the following assumes that t2 > t1. If it's not the case, swap them and return the opposite.
    if (t1 > t2) {
        opposite = true;
        std::swap(t1, t2);
    }

    if ( _imp->keyFrames.empty() ) {
        throw std::runtime_error("Curve has no control points!");
    }
    assert(_imp->type == CurvePrivate::eCurveTypeDouble); // only real-valued curves can be derived

    // even when there is only one keyframe, there may be tangents!
    //if (_imp->keyFrames.size() == 1) {
    //    //if there's only 1 keyframe, don't bother interpolating
    //    return (*_imp->keyFrames.begin()).getValue();
    //}
    double tcur, tnext;
    double vcurDerivRight, vnextDerivLeft, vcurWeightRight, vnextWeightLeft, vcur, vnext;
    KeyframeTypeEnum interp, interpNext;
    KeyFrame k(t1, 0.);
    // find the first keyframe with time strictly greater than t1
    KeyFrameSet::const_iterator itup;
    itup = _imp->keyFrames.upper_bound(k);
    interParams(_imp->keyFrames,
                _imp->isPeriodic,
                _imp->xMin,
                _imp->xMax,
                &t1,
                itup,
                &tcur,
                &vcur,
                &vcurDerivRight,
                &vcurWeightRight,
                &interp,
                &tnext,
                &vnext,
                &vnextDerivLeft,
                &vnextWeightLeft,
                &interpNext);

    double sum = 0.;

    // while there are still keyframes after the current time, add to the total sum and advance
    while (itup != _imp->keyFrames.end() && itup->getTime() < t2) {
        // add integral from t1 to itup->getTime() to sum
        if ( mustClamp() ) {
            Curve::YRange minmax = getCurveYRange();
            sum += Interpolation::integrate_clamp(tcur, vcur,
                                                  vcurDerivRight,
                                                  vnextDerivLeft,
                                                  vcurWeightRight,
                                                  vnextWeightLeft,
                                                  tnext, vnext,
                                                  t1, itup->getTime(),
                                                  minmax.min, minmax.max,
                                                  interp,
                                                  interpNext);
        } else {
            sum += Interpolation::integrate(tcur, vcur,
                                            vcurDerivRight,
                                            vnextDerivLeft,
                                            vcurWeightRight,
                                            vnextWeightLeft,
                                            tnext, vnext,
                                            t1, itup->getTime(),
                                            interp,
                                            interpNext);
        }
        // advance
        t1 = itup->getTime();
        ++itup;
        interParams(_imp->keyFrames,
                    _imp->isPeriodic,
                    _imp->xMin,
                    _imp->xMax,
                    &t1,
                    itup,
                    &tcur,
                    &vcur,
                    &vcurDerivRight,
                    &vcurWeightRight,
                    &interp,
                    &tnext,
                    &vnext,
                    &vnextDerivLeft,
                    &vnextWeightLeft,
                    &interpNext);
    }

    assert( itup == _imp->keyFrames.end() || t2 <= itup->getTime() );
    // add integral from t1 to t2 to sum
    if ( mustClamp() ) {
        Curve::YRange minmax = getCurveYRange();
        sum += Interpolation::integrate_clamp(tcur, vcur,
                                              vcurDerivRight,
                                              vnextDerivLeft,
                                              vcurWeightRight,
                                              vnextWeightLeft,
                                              tnext, vnext,
                                              t1, t2,
                                              minmax.min, minmax.max,
                                              interp,
                                              interpNext);
    } else {
        sum += Interpolation::integrate(tcur, vcur,
                                        vcurDerivRight,
                                        vnextDerivLeft,
                                        vcurWeightRight,
                                        vnextWeightLeft,
                                        tnext, vnext,
                                        t1, t2,
                                        interp,
                                        interpNext);
    }

    return opposite ? -sum : sum;
} // getIntegrateFromTo

Curve::YRange
Curve::getCurveDisplayYRange() const
{
    QMutexLocker l(&_imp->_lock);

    if ( !mustClamp() ) {
        return YRange( -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() );
    }
    if (!_imp->owner) {
        return YRange(_imp->yMin, _imp->yMax);
    }

    KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(_imp->owner);
    KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(_imp->owner);
    if (isDouble) {
        double min = isDouble->getDisplayMinimum(_imp->dimensionInOwner);
        if (min <= std::numeric_limits<double>::lowest()) {
            min = -std::numeric_limits<double>::infinity();
        }
        double max = isDouble->getDisplayMaximum(_imp->dimensionInOwner);
        if (max >= std::numeric_limits<double>::max()) {
            max = std::numeric_limits<double>::infinity();
        }

        return YRange(min, max);
    } else if (isInt) {
        double min = isInt->getDisplayMinimum(_imp->dimensionInOwner);
        double max = isInt->getDisplayMaximum(_imp->dimensionInOwner);

        return YRange(min, max);
    } else {
        return YRange( -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() );
    }
}

Curve::YRange Curve::getCurveYRange() const
{
    QMutexLocker l(&_imp->_lock);

    if ( !mustClamp() ) {
        return YRange( -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() );
    }
    if (!_imp->owner) {
        return YRange(_imp->yMin, _imp->yMax);
    }

    KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(_imp->owner);
    KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(_imp->owner);
    if (isDouble) {
        double min = isDouble->getMinimum(_imp->dimensionInOwner);
        if (min <= std::numeric_limits<double>::lowest()) {
            min = -std::numeric_limits<double>::infinity();
        }
        double max = isDouble->getMaximum(_imp->dimensionInOwner);
        if (max >= std::numeric_limits<double>::max()) {
            max = std::numeric_limits<double>::infinity();
        }

        return YRange(min, max);
    } else if (isInt) {
        double min = isInt->getMinimum(_imp->dimensionInOwner);
        double max = isInt->getMaximum(_imp->dimensionInOwner);

        return YRange(min, max);
    } else {
        return YRange( -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() );
    }

}

double
Curve::clampValueToCurveYRange(double v) const
{
    // PRIVATE - should not lock
    ////clamp to min/max if the owner of the curve is a Double or Int knob.
    YRange minmax = getCurveYRange();

    if (v > minmax.max) {
        return minmax.max;
    } else if (v < minmax.min) {
        return minmax.min;
    }

    return v;
}

bool
Curve::isAnimated() const
{
    QMutexLocker l(&_imp->_lock);

    // even when there is only one keyframe, there may be tangents!
    return _imp->keyFrames.size() > 0;
}

void
Curve::setXRange(double a,
                 double b)
{
    KnobContentWrite write;
    QMutexLocker l(&_imp->_lock);

    _imp->xMin = a;
    _imp->xMax = b;
    invalidateOwnerContentHash();
}

std::pair<double, double> Curve::getXRange() const
{
    QMutexLocker l(&_imp->_lock);

    return std::make_pair(_imp->xMin, _imp->xMax);
}

U64
Curve::getContentChanges() const
{
    return _imp->contentChanges.load();
}

int
Curve::getKeyFramesCount() const
{
    QMutexLocker l(&_imp->_lock);

    return (int)_imp->keyFrames.size();
}

bool
Curve::isConstant() const
{
    QMutexLocker l(&_imp->_lock);

    if (_imp->keyFrames.empty()) {
        return true;
    }
    // A tangent would carry the value away past the outermost keyframe, so it counts even alone.
    const double value = _imp->keyFrames.begin()->getValue();
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        if ((it->getValue() != value) || (it->getLeftDerivative() != 0.) || (it->getRightDerivative() != 0.)) {
            return false;
        }
    }

    return true;
}

KeyFrameSet
Curve::getKeyFrames_mt_safe() const
{
    QMutexLocker l(&_imp->_lock);

    return _imp->keyFrames;
}

KeyFrameSet::iterator
Curve::setKeyFrameValueAndTimeNoUpdate(double value,
                                       double time,
                                       KeyFrameSet::iterator k)
{
    // PRIVATE - should not lock
    KeyFrame newKey(*k);

    // nothing special has to be done, since the derivatives are with respect to t
    newKey.setTime(time);
    newKey.setValue(value);
    _imp->keyFrames.erase(k);

    return addKeyFrameNoUpdate(newKey).first;
}

KeyFrame
Curve::setKeyFrameValueAndTimeInternal(double time, double value, int index, int* newIndex)
{
    KnobContentWrite write;
    KeyFrame ret;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = atIndex(index);
        if ( it == _imp->keyFrames.end() ) {
            QString err = QString( QString::fromUtf8("No such keyframe at index %1") ).arg(index);
            throw std::invalid_argument( err.toStdString() );
        }

        bool setTime = ( time != it->getTime() );
        bool setValue = ( value != it->getValue() );

        if (setTime || setValue) {
            const double previousTime = it->getTime();
            it = setKeyFrameValueAndTimeNoUpdate(value, time, it);
            it = evaluateKeyFrameMoved(previousTime, it);
        }
        if (newIndex) {
            *newIndex = std::distance(_imp->keyFrames.begin(), it);
        }
        ret = *it;
    }
    return ret;
}

KeyFrame
Curve::setKeyFrameValueAndTime(double time,
                               double value,
                               int index,
                               int* newIndex)
{
    KnobContentWrite write;
    return setKeyFrameValueAndTimeInternal(time, value, index, newIndex);
}

bool
Curve::moveKeyFrameValueAndTimeInternal(const double time, const double dt, const double dv, KeyFrame* newKey)
{
    KnobContentWrite write;
    bool isFirst = false;
    bool isLast = false;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = find(time);

        if (_imp->isPeriodic) {
            if (it == _imp->keyFrames.begin()) {
                isFirst = true;
            } else if (it != _imp->keyFrames.end()) {
                KeyFrameSet::iterator next = it;
                ++next;
                if (next == _imp->keyFrames.end()) {
                    isLast = true;
                }
            }
        }

        if ( it == _imp->keyFrames.end() ) {
            return false;
        }
        if ( (dt == 0) && (dv == 0) ) {
            return true;
        }

        double newX = it->getTime() + dt;
        double newY = it->getValue() + dv;
        if (_imp->type == CurvePrivate::eCurveTypeInt) {
            newY = std::floor(newY + 0.5);
        } else if (_imp->type == CurvePrivate::eCurveTypeBool) {
            newY = newY < 0.5 ? 0 : 1;
        }

        const double previousTime = it->getTime();
        it = setKeyFrameValueAndTimeNoUpdate(newY, newX, it);
        it = evaluateKeyFrameMoved(previousTime, it);
        if (newKey) {
            *newKey = *it;
        }
    }
    Q_UNUSED(isFirst);
    Q_UNUSED(isLast);
    return true;
}

bool
Curve::moveKeyFrameValueAndTime(const double time,
                                const double dt,
                                const double dv,
                                KeyFrame* newKey)
{
    KnobContentWrite write;
    return moveKeyFrameValueAndTimeInternal(time, dt, dv, newKey);
}

KeyFrame
Curve::setKeyFrameLeftDerivativeInternal(double value, int index, int* newIndex)
{
    KnobContentWrite write;
    KeyFrame ret;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = atIndex(index);
        assert( it != _imp->keyFrames.end() );

        if ( value != it->getLeftDerivative() ) {
            KeyFrame newKey(*it);
            newKey.setLeftDerivative(value);
            it = addKeyFrameNoUpdate(newKey).first;
            it = evaluateCurveChanged(eCurveChangedReasonDerivativesChanged, it);
        }
        if (newIndex) {
            *newIndex = std::distance(_imp->keyFrames.begin(), it);
        }
        ret = *it;
    }
    return ret;
}

KeyFrame
Curve::setKeyFrameLeftDerivative(double value,
                                 int index,
                                 int* newIndex)
{
    KnobContentWrite write;
    return setKeyFrameLeftDerivativeInternal(value, index, newIndex);
}

KeyFrame
Curve::setKeyFrameRightDerivativeInternal(double value, int index, int* newIndex)
{
    KnobContentWrite write;
    KeyFrame ret;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = atIndex(index);
        assert( it != _imp->keyFrames.end() );

        if ( value != it->getRightDerivative() ) {
            KeyFrame newKey(*it);
            newKey.setRightDerivative(value);
            it = addKeyFrameNoUpdate(newKey).first;
            it = evaluateCurveChanged(eCurveChangedReasonDerivativesChanged, it);
        }
        if (newIndex) {
            *newIndex = std::distance(_imp->keyFrames.begin(), it);
        }
        ret = *it;
    }
    return ret;

}

KeyFrame
Curve::setKeyFrameRightDerivative(double value,
                                  int index,
                                  int* newIndex)
{
    KnobContentWrite write;
    return setKeyFrameRightDerivativeInternal(value, index, newIndex);
}

KeyFrame
Curve::setKeyFrameTangents(double left,
                           double right,
                           double leftWeight,
                           double rightWeight,
                           int index,
                           int* newIndex)
{
    KnobContentWrite write;
    KeyFrame ret;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = atIndex(index);
        assert(it != _imp->keyFrames.end());

        KeyFrame newKey(*it);
        newKey.setLeftDerivative(left);
        newKey.setRightDerivative(right);
        newKey.setLeftWeight(leftWeight);
        newKey.setRightWeight(rightWeight);
        if (newKey != *it) {
            it = addKeyFrameNoUpdate(newKey).first;
            it = evaluateCurveChanged(eCurveChangedReasonDerivativesChanged, it);
        }
        if (newIndex) {
            *newIndex = std::distance(_imp->keyFrames.begin(), it);
        }
        ret = *it;
    }

    return ret;
}

KeyFrame
Curve::setKeyFrameInterpolationInternal(KeyframeTypeEnum interp, int index, int* newIndex)
{
    KnobContentWrite write;
    KeyFrame ret;
    {
        QMutexLocker l(&_imp->_lock);
        KeyFrameSet::iterator it = atIndex(index);
        assert( it != _imp->keyFrames.end() );

        ///if the curve is a string_curve or bool_curve the interpolation is bound to be constant.
        if ( ( (_imp->type == CurvePrivate::eCurveTypeString) || (_imp->type == CurvePrivate::eCurveTypeBool) ||
              ( _imp->type == CurvePrivate::eCurveTypeIntConstantInterp) ) && ( interp != eKeyframeTypeConstant) ) {
            return *it;
        }


        if ( interp != it->getInterpolation() ) {
            it = setKeyframeInterpolation_internal(it, interp);
        }
        if (newIndex) {
            *newIndex = std::distance(_imp->keyFrames.begin(), it);
        }
        ret = *it;
    }
    
    return ret;

}

KeyFrame
Curve::setKeyFrameInterpolation(KeyframeTypeEnum interp,
                                int index,
                                int* newIndex)
{
    KnobContentWrite write;
    return setKeyFrameInterpolationInternal(interp, index, newIndex);
}

void
Curve::setCurveInterpolation(KeyframeTypeEnum interp)
{
    KnobContentWrite write;
    {
        QMutexLocker l(&_imp->_lock);
        ///if the curve is a string_curve or bool_curve the interpolation is bound to be constant.
        if ( ( (_imp->type == CurvePrivate::eCurveTypeString) || (_imp->type == CurvePrivate::eCurveTypeBool) ||
               ( _imp->type == CurvePrivate::eCurveTypeIntConstantInterp) ) && ( interp != eKeyframeTypeConstant) ) {
            return;
        }
        for (int i = 0; i < (int)_imp->keyFrames.size(); ++i) {
            KeyFrameSet::iterator it = _imp->keyFrames.begin();
            std::advance(it, i);
            if ( interp != it->getInterpolation() ) {
                it = setKeyframeInterpolation_internal(it, interp);
            }
        }
    }
}

KeyFrameSet::iterator
Curve::setKeyframeInterpolation_internal(KeyFrameSet::iterator it,
                                         KeyframeTypeEnum interp)
{
    KnobContentWrite write;
    ///private should not be locked
    assert( it != _imp->keyFrames.end() );
    KeyFrame newKey(*it);
    newKey.setInterpolation(interp);
    it = addKeyFrameNoUpdate(newKey).first;
    it = evaluateCurveChanged(eCurveChangedReasonKeyframeChanged, it);

    return it;
}

KeyFrameSet::iterator
Curve::refreshDerivatives(KeyFrameSet::iterator key)
{
    KnobContentWrite write;
    // PRIVATE - should not lock
    assert(key != _imp->keyFrames.end() &&
           key->getInterpolation() != eKeyframeTypeNone &&
           key->getInterpolation() != eKeyframeTypeBroken &&
           key->getInterpolation() != eKeyframeTypeFree);
    if ( key == _imp->keyFrames.end() ) {
        throw std::logic_error("Curve::refreshDerivatives");
    }
    AutoDerivativeInputs in;
    gatherAutoDerivativeInputs(_imp->keyFrames, key, _imp->isPeriodic, _imp->xMax - _imp->xMin, &in);
    double vcurDerivLeft, vcurDerivRight;
    computeAutoDerivatives(in, &vcurDerivLeft, &vcurDerivRight);

    return storeAutoDerivatives(_imp->keyFrames, key, vcurDerivLeft, vcurDerivRight);
} // refreshDerivatives

void
Curve::refreshCubicRun(KeyFrameSet::const_iterator start)
{
    KnobContentWrite write;
    // PRIVATE - should not lock
    const KeyFrameSet& keys = _imp->keyFrames;
    const bool periodic = _imp->isPeriodic;
    const double period = _imp->xMax - _imp->xMin;

    std::vector<KeyFrameSet::const_iterator> run;
    KeyFrameSet::const_iterator it = start;
    do {
        run.push_back(it);
        it = nextKeyWrapping(keys, it);
    } while ((run.size() < keys.size()) && isCubicRunKey(keys, it, periodic));

    const std::size_t count = run.size();
    std::vector<AutoDerivativeInputs> inputs(count);
    for (std::size_t i = 0; i < count; ++i) {
        gatherAutoDerivativeInputs(keys, run[i], periodic, period, &inputs[i]);
    }

    // Each keyframe's slopes are affine in its one input, so evaluating at inputs 0 and 1 gives
    // the coefficients of the system the run's first input closes.
    double input;
    if (count == keys.size()) {
        double offset = 0.;
        double slope = 1.;
        for (std::size_t i = 0; i < count; ++i) {
            double left0, right0, left1, right1;
            evaluateCubicKey(inputs[i], 0., &left0, &right0);
            evaluateCubicKey(inputs[i], 1., &left1, &right1);
            offset = right0 + (right1 - right0) * offset;
            slope = (right1 - right0) * slope;
        }
        input = solveAffineFixedPoint(offset, slope);
    } else if ((cubicInput(inputs[0]) == eCubicInputNext) && (count > 1)) {
        // The first keyframe reads the second's left slope, which reads the first's right slope.
        double left0, right0, left1, right1;
        evaluateCubicKey(inputs[0], 0., &left0, &right0);
        evaluateCubicKey(inputs[0], 1., &left1, &right1);
        const double firstOffset = right0;
        const double firstSlope = right1 - right0;
        evaluateCubicKey(inputs[1], 0., &left0, &right0);
        evaluateCubicKey(inputs[1], 1., &left1, &right1);
        const double secondOffset = left0;
        const double secondSlope = left1 - left0;
        input = solveAffineFixedPoint(secondOffset + secondSlope * firstOffset, secondSlope * firstSlope);
    } else if (cubicInput(inputs[0]) == eCubicInputNext) {
        input = inputs[0].vnextDerivLeft;
    } else {
        input = inputs[0].vprevDerivRight;
    }

    std::vector<double> lefts(count);
    std::vector<double> rights(count);
    for (std::size_t i = 0; i < count; ++i) {
        evaluateCubicKey(inputs[i], input, &lefts[i], &rights[i]);
        input = rights[i];
    }
    for (std::size_t i = 0; i < count; ++i) {
        storeAutoDerivatives(_imp->keyFrames, run[i], lefts[i], rights[i]);
    }
} // refreshCubicRun

KeyFrameSet::iterator
Curve::evaluateCurveChanged(CurveChangedReasonEnum reason,
                            KeyFrameSet::iterator key)
{
    // PRIVATE - should not lock
    assert( key != _imp->keyFrames.end() );
    const double time = key->getTime();

    std::vector<double> times;
    appendAutomaticKeyTimesNear(key, reason != eCurveChangedReasonDerivativesChanged, &times);
    refreshAutomaticDerivatives(times);
    onCurveChanged();

    return find(time);
}

KeyFrameSet::iterator
Curve::evaluateKeyFrameMoved(double previousTime,
                             KeyFrameSet::iterator key)
{
    // PRIVATE - should not lock
    assert(key != _imp->keyFrames.end());
    const double time = key->getTime();

    std::vector<double> times;
    appendAutomaticKeyTimesNear(key, true, &times);
    if (previousTime != time) {
        appendAutomaticKeyTimesNear(_imp->keyFrames.lower_bound(KeyFrame(previousTime, 0.)), true, &times);
    }
    refreshAutomaticDerivatives(times);
    onCurveChanged();

    return find(time);
}

void
Curve::appendAutomaticKeyTimesNear(KeyFrameSet::const_iterator pos,
                                   bool includePos,
                                   std::vector<double>* times) const
{
    // PRIVATE - should not lock
    const KeyFrameSet& keys = _imp->keyFrames;
    if (keys.empty()) {
        return;
    }

    // Two either side: an end key's slope reads its neighbour's derivative, which depends on the
    // keyframe after that one, so a change reaches two keyframes away. A cubic run it touches
    // is taken in whole, with the keyframe either side of it.
    std::vector<KeyFrameSet::const_iterator> span;
    if (hasWrappingNeighbours(keys, _imp->isPeriodic)) {
        if (pos == keys.end()) {
            pos = keys.begin();
        }
        KeyFrameSet::const_iterator first = pos;
        KeyFrameSet::const_iterator last = pos;
        for (int i = 0; i < 2; ++i) {
            first = previousKeyWrapping(keys, first);
            last = nextKeyWrapping(keys, last);
        }
        std::size_t count = 5;
        while ((count < keys.size()) && isCubicRunKey(keys, first, true)) {
            first = previousKeyWrapping(keys, first);
            ++count;
        }
        while ((count < keys.size()) && isCubicRunKey(keys, last, true)) {
            last = nextKeyWrapping(keys, last);
            ++count;
        }
        if (count >= keys.size()) {
            for (KeyFrameSet::const_iterator it = keys.begin(); it != keys.end(); ++it) {
                span.push_back(it);
            }
        } else {
            KeyFrameSet::const_iterator it = first;
            for (std::size_t i = 0; i < count; ++i) {
                span.push_back(it);
                it = nextKeyWrapping(keys, it);
            }
        }
    } else {
        KeyFrameSet::const_iterator first, last;
        nearSpanBounds(keys, pos, &first, &last);
        for (KeyFrameSet::const_iterator it = first; it != last; ++it) {
            span.push_back(it);
        }
    }

    for (std::size_t i = 0; i < span.size(); ++i) {
        const KeyFrameSet::const_iterator it = span[i];
        if (!includePos && (it == pos)) {
            continue;
        }
        if (automaticRole(keys, it, _imp->isPeriodic) == eAutomaticRoleNone) {
            continue;
        }
        times->push_back(it->getTime());
    }
    std::sort(times->begin(), times->end());
    times->erase(std::unique(times->begin(), times->end()), times->end());
}

void
Curve::refreshAutomaticDerivatives(const std::vector<double>& times)
{
    // PRIVATE - should not lock
    // Value-only keys read no derivative, a cubic run reads theirs and user-set ones, and a key
    // computed as linear reads cubic and value-only neighbours but never another linear key, so
    // refreshing in that order reads only settled derivatives.
    const KeyFrameSet& keys = _imp->keyFrames;
    std::vector<double> cubicTimes;
    std::vector<double> linearTimes;
    for (std::size_t i = 0; i < times.size(); ++i) {
        KeyFrameSet::iterator it = find(times[i]);
        assert(it != _imp->keyFrames.end());
        if (it == _imp->keyFrames.end()) {
            continue;
        }
        switch (automaticRole(keys, it, _imp->isPeriodic)) {
        case eAutomaticRoleValueOnly:
            refreshDerivatives(it);
            break;
        case eAutomaticRoleCubic:
            cubicTimes.push_back(times[i]);
            break;
        case eAutomaticRoleLinear:
            linearTimes.push_back(times[i]);
            break;
        case eAutomaticRoleNone:
            break;
        }
    }

    std::set<double> solvedRunStarts;
    for (std::size_t i = 0; i < cubicTimes.size(); ++i) {
        const KeyFrameSet::const_iterator start = cubicRunStart(keys, find(cubicTimes[i]), _imp->isPeriodic);
        if (solvedRunStarts.insert(start->getTime()).second) {
            refreshCubicRun(start);
        }
    }

    for (std::size_t i = 0; i < linearTimes.size(); ++i) {
        refreshDerivatives(find(linearTimes[i]));
    }
}

void
Curve::refreshAllAutomaticDerivatives()
{
    // PRIVATE - should not lock
    std::vector<double> times;
    times.reserve(_imp->keyFrames.size());
    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        const KeyframeTypeEnum interp = it->getInterpolation();
        if ((interp != eKeyframeTypeBroken) && (interp != eKeyframeTypeFree) && (interp != eKeyframeTypeNone)) {
            times.push_back(it->getTime());
        }
    }
    refreshAutomaticDerivatives(times);
}

KeyFrameSet::const_iterator
Curve::findWithTime(const KeyFrameSet& keys,
                    double time)
{
    return keys.find(KeyFrame(time, 0.));
}

KeyFrameSet::const_iterator
Curve::find(double time) const
{
    // PRIVATE - should not lock
    return findWithTime(_imp->keyFrames, time);
}

KeyFrameSet::const_iterator
Curve::atIndex(int index) const
{
    // PRIVATE - should not lock
    if ( index >= (int)_imp->keyFrames.size() ) {
        throw std::out_of_range("Curve::removeKeyFrameWithIndex: non-existent keyframe");
    }

    KeyFrameSet::iterator it = _imp->keyFrames.begin();
    std::advance(it, index);

    return it;
}

int
Curve::keyFrameIndex(double time) const
{
    QMutexLocker l(&_imp->_lock);
    int i = 0;
    double paramEps;

    paramEps = NATRON_CURVE_X_SPACING_EPSILON;

    for (KeyFrameSet::const_iterator it = _imp->keyFrames.begin();
         it != _imp->keyFrames.end() && (it->getTime() < time + paramEps);
         ++it, ++i) {
        if (std::abs(it->getTime() - time) < paramEps) {
            return i;
        }
    }

    return -1;
}

KeyFrameSet::const_iterator
Curve::begin() const
{
    // PRIVATE - should not lock
    return _imp->keyFrames.begin();
}

KeyFrameSet::const_iterator
Curve::end() const
{
    // PRIVATE - should not lock
    return _imp->keyFrames.end();
}

bool
Curve::isYComponentMovable() const
{
    QMutexLocker l(&_imp->_lock);

    return _imp->type != CurvePrivate::eCurveTypeString;
}

bool
Curve::areKeyFramesValuesClampedToIntegers() const
{
    QMutexLocker l(&_imp->_lock);

    return _imp->type == CurvePrivate::eCurveTypeInt;
}

bool
Curve::areKeyFramesValuesClampedToBooleans() const
{
    QMutexLocker l(&_imp->_lock);

    return _imp->type == CurvePrivate::eCurveTypeBool;
}

void
Curve::setYRange(double yMin,
                 double yMax)
{
    KnobContentWrite write;
    QMutexLocker l(&_imp->_lock);

    _imp->yMin = yMin;
    _imp->yMax = yMax;
    invalidateOwnerContentHash();
}

bool
Curve::mustClamp() const
{
    // PRIVATE - should not lock
    return _imp->owner || _imp->yMin != -std::numeric_limits<double>::infinity() || _imp->yMax != std::numeric_limits<double>::infinity();
}

void
Curve::onCurveChanged()
{
    // PRIVATE - should not lock
    if (_imp->owner) {
        _imp->owner->clearExpressionsResults(_imp->dimensionInOwner);
    }
#ifdef NATRON_CURVE_USE_CACHE
    _imp->resultCache.clear();
#endif
    invalidateOwnerContentHash();
}

void
Curve::invalidateOwnerContentHash()
{
    ++_imp->contentChanges;
    if (_imp->owner) {
        _imp->owner->invalidateContentHash();
    }
}

void
Curve::setKeyframesInternal(const KeyFrameSet& keys, bool refreshDerivatives)
{
    KnobContentWrite write;
    if (!refreshDerivatives) {
        _imp->keyFrames = keys;
    } else {
        _imp->keyFrames.clear();
        for (KeyFrameSet::iterator it = keys.begin(); it != keys.end(); ++it) {
            std::pair<KeyFrameSet::iterator, bool> ret = addKeyFrameNoUpdate(*it);
            Q_UNUSED(ret);
        }
        refreshAllAutomaticDerivatives();
    }
    onCurveChanged();

}

void
Curve::setKeyframes(const KeyFrameSet& keys, bool refreshDerivatives)
{
    KnobContentWrite write;
    QMutexLocker k(&_imp->_lock);
    setKeyframesInternal(keys, refreshDerivatives);
}

void
Curve::smooth(const RangeD* range)
{
    KnobContentWrite write;
    std::vector<float> smoothedCurve;

    QMutexLocker l(&_imp->_lock);

    KeyFrameSet::iterator start = _imp->keyFrames.end();

    for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != _imp->keyFrames.end(); ++it) {
        double time = it->getTime();
        if ( range != 0 ) {
            if (time < range->min) {
                continue;
            }
            if (time > range->max) {
                break;
            }
        }
        if (start == _imp->keyFrames.end()) {
            start = it;
        }
        smoothedCurve.push_back(it->getValue());
    }

    Smooth1D::laplacian_1D(smoothedCurve);

    KeyFrameSet newSet;
    if (start != _imp->keyFrames.end()) {

        // Add keyframes before range first
        for (KeyFrameSet::iterator it = _imp->keyFrames.begin(); it != start; ++it) {
            newSet.insert(*it);
        }

        // Now insert modified keyframes
        for (std::size_t i = 0; i < smoothedCurve.size(); ++i, ++start) {
            KeyFrame k(*start);
            k.setValue(smoothedCurve[i]);
            newSet.insert(k);
        }

        // Now insert original keys after range
        for (KeyFrameSet::iterator it = start; it != _imp->keyFrames.end(); ++it) {
            newSet.insert(*it);
        }

        setKeyframesInternal(newSet, true);

    }
}

NATRON_NAMESPACE_EXIT
