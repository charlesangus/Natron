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

#include "RotoStrokeItem.h"

#include <algorithm> // min, max
#include <cassert>
#include <iterator>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

#include <QLineF>
#include <QDebug>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPoint.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Engine/ViewerInstance.h"

#define kBlurCImgParamSize "size"

#define kTransformParamTranslate "translate"
#define kTransformParamRotate "rotate"
#define kTransformParamScale "scale"
#define kTransformParamUniform "uniform"
#define kTransformParamSkewX "skewX"
#define kTransformParamSkewY "skewY"
#define kTransformParamSkewOrder "skewOrder"
#define kTransformParamCenter "center"
#define kTransformParamFilter "filter"
#define kTransformParamResetCenter "resetCenter"
#define kTransformParamBlackOutside "black_outside"

//This will enable correct evaluation of beziers
//#define ROTO_USE_MESH_PATTERN_ONLY

// The number of pressure levels is 256 on an old Wacom Graphire 4, and 512 on an entry-level Wacom Bamboo
// 512 should be OK, see:
// http://www.davidrevoy.com/article182/calibrating-wacom-stylus-pressure-on-krita
#define ROTO_PRESSURE_LEVELS 512

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif

NATRON_NAMESPACE_ENTER

////////////////////////////////////Stroke//////////////////////////////////

RotoStrokeItem::RotoStrokeItem(RotoStrokeType type,
                               const RotoCurveContextPtr& context,
                               const std::string& name,
                               const RotoLayerPtr& parent)

    : RotoDrawableItem(context, name, parent, true)
    , _imp(new RotoStrokeItemPrivate(type))
{
}

RotoStrokeItem::~RotoStrokeItem()
{
    for (std::size_t i = 0; i < _imp->strokeDotPatterns.size(); ++i) {
        if (_imp->strokeDotPatterns[i]) {
            cairo_pattern_destroy(_imp->strokeDotPatterns[i]);
            _imp->strokeDotPatterns[i] = 0;
        }
    }
    deactivateNodes();
}

RotoStrokeType
RotoStrokeItem::getBrushType() const
{
    return _imp->type;
}

void
RotoStrokeItem::appendGeometryContentHash(ContentHasher& h) const
{
    // Distinguishes a stroke from a Bezier whose own fields happen to hash alike.
    h.appendI64(2);

    QMutexLocker k(&itemMutex);

    h.appendI64((int)_imp->type);
    h.appendBool(_imp->finished);
    h.appendU64(_imp->strokes.size());
    // A growing stroke changes only its last curves: the others' hashes are kept.
    QMutexLocker cached(&_imp->evaluatedMutex);
    _imp->hashed.resize(_imp->strokes.size());
    for (std::size_t s = 0; s < _imp->strokes.size(); ++s) {
        const RotoStrokeItemPrivate::StrokeCurves& stroke = _imp->strokes[s];
        RotoStrokeItemPrivate::HashedStroke& hashed = _imp->hashed[s];
        const CurvePtr curves[3] = { stroke.xCurve, stroke.yCurve, stroke.pressureCurve };
        for (int i = 0; i < 3; ++i) {
            h.appendBool(bool(curves[i]));
            if (!curves[i]) {
                continue;
            }
            RotoStrokeItemPrivate::CurveAt& at = hashed.curves[i];
            if ((at.curve != curves[i]) || !at.current()) {
                at.curve = curves[i];
                // Read first, so that a change made while hashing leaves the hash stale, never wrong.
                at.changes = curves[i]->getContentChanges();
                ContentHasher curve;
                curves[i]->appendContentHash(curve);
                hashed.hashes[i] = curve.finalize();
            }
            h.appendU64(hashed.hashes[i]);
        }
    }
}

namespace {
bool
sameMatrix(const Transform::Matrix3x3& m,
           const Transform::Matrix3x3& n)
{
    return (m.a == n.a) && (m.b == n.b) && (m.c == n.c) && (m.d == n.d) && (m.e == n.e) && (m.f == n.f) && (m.g == n.g) && (m.h == n.h) && (m.i == n.i);
}
} // namespace

static void
projectStrokePoint(const Transform::Matrix3x3& transform,
                   double* x,
                   double* y,
                   double* z)
{
    Transform::Point3D p;
    p.x = *x;
    p.y = *y;
    p.z = *z;
    p = Transform::matApplyProjected(transform, p);
    *x = p.x;
    *y = p.y;
    *z = p.z;
}

static void
evaluateStrokeInternal(const KeyFrameSet& xCurve,
                       const KeyFrameSet& yCurve,
                       const KeyFrameSet& pCurve,
                       const Transform::Matrix3x3& transform,
                       unsigned int mipmapLevel,
                       double halfBrushSize,
                       bool pressureAffectsSize,
                       std::list<std::pair<Point, double> >* points,
                       RectD* bbox)
{
    //Increment the half brush size so that the stroke is enclosed in the RoD
    halfBrushSize += 1.;
    if (bbox) {
        bbox->setupInfinity();
    }
    if ( xCurve.empty() ) {
        return;
    }

    assert( xCurve.size() == yCurve.size() && xCurve.size() == pCurve.size() );

    KeyFrameSet::const_iterator xIt = xCurve.begin();
    KeyFrameSet::const_iterator yIt = yCurve.begin();
    KeyFrameSet::const_iterator pIt = pCurve.begin();
    KeyFrameSet::const_iterator xNext = xIt;
    if ( xNext != xCurve.end() ) {
        ++xNext;
    }
    KeyFrameSet::const_iterator yNext = yIt;
    if ( yNext != yCurve.end() ) {
        ++yNext;
    }
    KeyFrameSet::const_iterator pNext = pIt;
    if ( pNext != pCurve.end() ) {
        ++pNext;
    }


    int pot = 1 << mipmapLevel;

    if ( (xCurve.size() == 1) && ( xIt != xCurve.end() ) && ( yIt != yCurve.end() ) && ( pIt != pCurve.end() ) ) {
        assert( xNext == xCurve.end() && yNext == yCurve.end() && pNext == pCurve.end() );
        Transform::Point3D p;
        p.x = xIt->getValue();
        p.y = yIt->getValue();
        p.z = 1.;

        p = Transform::matApplyProjected(transform, p);

        Point pixelPoint;
        pixelPoint.x = p.x / pot;
        pixelPoint.y = p.y / pot;
        points->push_back( std::make_pair( pixelPoint, pIt->getValue() ) );
        if (bbox) {
            bbox->x1 = p.x;
            bbox->x2 = p.x;
            bbox->y1 = p.y;
            bbox->y2 = p.y;
            double pressure = pressureAffectsSize ? pIt->getValue() : 1.;
            double padding = std::max(0.5, halfBrushSize) * pressure;
            bbox->x1 -= padding;
            bbox->x2 += padding;
            bbox->y1 -= padding;
            bbox->y2 += padding;
        }

        return;
    }

    double pressure = 0;
    for (;
         xNext != xCurve.end() && yNext != yCurve.end() && pNext != pCurve.end();
         ++xIt, ++yIt, ++pIt, ++xNext, ++yNext, ++pNext) {
        assert( xIt != xCurve.end() && yIt != yCurve.end() && pIt != pCurve.end() );

        double x1 = xIt->getValue();
        double y1 = yIt->getValue();
        double z1 = 1.;
        double press1 = pIt->getValue();
        double x2 = xNext->getValue();
        double y2 = yNext->getValue();
        double z2 = 1;
        double press2 = pNext->getValue();
        double dt = ( xNext->getTime() - xIt->getTime() );
        double x1pr = x1 + dt * xIt->getRightDerivative() / 3.;
        double y1pr = y1 + dt * yIt->getRightDerivative() / 3.;
        double z1pr = 1.;
        double press1pr = press1 + dt * pIt->getRightDerivative() / 3.;
        double x2pl = x2 - dt * xNext->getLeftDerivative() / 3.;
        double y2pl = y2 - dt * yNext->getLeftDerivative() / 3.;
        double z2pl = 1;
        double press2pl = press2 - dt * pNext->getLeftDerivative() / 3.;
        projectStrokePoint(transform, &x1, &y1, &z1);
        projectStrokePoint(transform, &x1pr, &y1pr, &z1pr);
        projectStrokePoint(transform, &x2pl, &y2pl, &z2pl);
        projectStrokePoint(transform, &x2, &y2, &z2);

        /*
         * Approximate the necessary number of line segments, using http://antigrain.com/research/adaptive_bezier/
         */
        double dx1, dy1, dx2, dy2, dx3, dy3;
        dx1 = x1pr - x1;
        dy1 = y1pr - y1;
        dx2 = x2pl - x1pr;
        dy2 = y2pl - y1pr;
        dx3 = x2 - x2pl;
        dy3 = y2 - y2pl;
        double length = std::sqrt(dx1 * dx1 + dy1 * dy1) +
                        std::sqrt(dx2 * dx2 + dy2 * dy2) +
                        std::sqrt(dx3 * dx3 + dy3 * dy3);
        double nbPointsPerSegment = (int)std::max(length * 0.25, 2.);
        double incr = 1. / (double)(nbPointsPerSegment - 1);

        pressure = std::max(pressure, pressureAffectsSize ? std::max(press1, press2) : 1.);


        for (int i = 0; i < nbPointsPerSegment; ++i) {
            double t = incr * i;
            Point p;
            p.x = Bezier::bezierEval(x1, x1pr, x2pl, x2, t);
            p.y = Bezier::bezierEval(y1, y1pr, y2pl, y2, t);

            if (bbox) {
                bbox->x1 = std::min(p.x, bbox->x1);
                bbox->x2 = std::max(p.x, bbox->x2);
                bbox->y1 = std::min(p.y, bbox->y1);
                bbox->y2 = std::max(p.y, bbox->y2);
            }

            double pi = Bezier::bezierEval(press1, press1pr, press2pl, press2, t);
            p.x /= pot;
            p.y /= pot;
            points->push_back( std::make_pair(p, pi) );
        }
    } // for (; xNext != xCurve.end() ;++xNext, ++yNext, ++pNext) {
    if (bbox) {
        double padding = std::max(0.5, halfBrushSize) * pressure;
        bbox->x1 -= padding;
        bbox->x2 += padding;
        bbox->y1 -= padding;
        bbox->y2 += padding;
    }
} // evaluateStrokeInternal

bool
RotoStrokeItem::isEmpty() const
{
    QMutexLocker k(&itemMutex);

    return _imp->strokes.empty();
}

void
RotoStrokeItem::setStrokeFinished()
{
    {
        QMutexLocker k(&itemMutex);
        _imp->finished = true;

        for (std::size_t i = 0; i < _imp->strokeDotPatterns.size(); ++i) {
            if (_imp->strokeDotPatterns[i]) {
                cairo_pattern_destroy(_imp->strokeDotPatterns[i]);
                _imp->strokeDotPatterns[i] = 0;
            }
        }
        _imp->strokeDotPatterns.clear();
    }
    invalidateContentHash();

    resetTransformCenter();

    NodePtr effectNode = getEffectNode();
    NodePtr mergeNode = getMergeNode();
    NodePtr timeOffsetNode = getTimeOffsetNode();
    NodePtr frameHoldNode = getFrameHoldNode();

    if (effectNode) {
        effectNode->setWhileCreatingPaintStroke(false);
        effectNode->markHashDirty();
    }
    if (mergeNode) {
        mergeNode->setWhileCreatingPaintStroke(false);
        mergeNode->markHashDirty();
    }
    if (timeOffsetNode) {
        timeOffsetNode->setWhileCreatingPaintStroke(false);
        timeOffsetNode->markHashDirty();
    }
    if (frameHoldNode) {
        frameHoldNode->setWhileCreatingPaintStroke(false);
        frameHoldNode->markHashDirty();
    }

    RotoContextPtr paintContext = getPaintContext();
    if (paintContext) {
        paintContext->setWhileCreatingPaintStrokeOnMergeNodes(false);
        paintContext->clearViewersLastRenderedStrokes();
    }
    //Might have to do this somewhere else if several viewers are active on the rotopaint node
    resetNodesThreadSafety();
}

bool
RotoStrokeItem::appendPoint(bool newStroke,
                            const RotoPoint& p)
{
    assert( QThread::currentThread() == qApp->thread() );


    RotoStrokeItemPtr thisShared = std::dynamic_pointer_cast<RotoStrokeItem>( shared_from_this() );
    assert(thisShared);
    {
        QMutexLocker k(&itemMutex);
        if (_imp->finished) {
            _imp->finished = false;
        }

        if (newStroke) {
            setNodesThreadSafetyForRotopainting();
        }

        if ( _imp->strokeDotPatterns.empty() ) {
            _imp->strokeDotPatterns.resize(ROTO_PRESSURE_LEVELS);
            for (std::size_t i = 0; i < _imp->strokeDotPatterns.size(); ++i) {
                _imp->strokeDotPatterns[i] = (cairo_pattern_t*)0;
            }
        }

        RotoStrokeItemPrivate::StrokeCurves* stroke = 0;
        if (newStroke) {
            RotoStrokeItemPrivate::StrokeCurves s;
            s.xCurve = std::make_shared<Curve>();
            s.yCurve = std::make_shared<Curve>();
            s.pressureCurve = std::make_shared<Curve>();
            _imp->strokes.push_back(s);
        }
        stroke = &_imp->strokes.back();
        assert(stroke);
        if (!stroke || !stroke->xCurve || !stroke->yCurve) {
            throw std::logic_error("");
        }

        assert( stroke->xCurve->getKeyFramesCount() == stroke->yCurve->getKeyFramesCount() &&
                stroke->xCurve->getKeyFramesCount() == stroke->pressureCurve->getKeyFramesCount() );
        int nk = stroke->xCurve->getKeyFramesCount();
        double t;
        if (nk == 0) {
            t = 0.;
            // set time origin for this curve
            _imp->curveT0 = p.timestamp();
        } else if (p.timestamp() == 0.) {
            t = nk; // some systems may not have a proper timestamp use a dummy one
        } else {
            t = p.timestamp() - _imp->curveT0;
        }
        if (nk > 0) {
            //Clamp timestamps difference to 1e-3 in case Qt delivers its events all at once
            double dt = t - _imp->lastTimestamp;
            if (dt < 0.01) {
                t = _imp->lastTimestamp + 0.01;
            }
        }
        _imp->lastTimestamp = t;

        // Catmull-Rom keys, so the tangent may be modified by the next point on the curve. They are
        // inserted as Catmull-Rom rather than switched after insertion: a switch refreshes the last
        // key's tangents a second time, which a project load does not, and the stroke would change shape.
        bool addKeyFrameOk; // did we add a new keyframe (normally yes, but just in case)
        {
            KeyFrame k;
            k.setTime(t);
            k.setValue(p.pos().x);
            k.setInterpolation(eKeyframeTypeCatmullRom);
            addKeyFrameOk = stroke->xCurve->addKeyFrame(k);
        }
        {
            KeyFrame k;
            k.setTime(t);
            k.setValue(p.pos().y);
            k.setInterpolation(eKeyframeTypeCatmullRom);
            bool aok = stroke->yCurve->addKeyFrame(k);
            assert(aok == addKeyFrameOk);
            if (aok != addKeyFrameOk) {
                throw std::logic_error("RotoStrokeItem::appendPoint");
            }
        }

        {
            KeyFrame k;
            k.setTime(t);
            k.setValue( p.pressure() );
            k.setInterpolation(eKeyframeTypeCatmullRom);
            bool aok = stroke->pressureCurve->addKeyFrame(k);
            assert(aok == addKeyFrameOk);
            if (aok != addKeyFrameOk) {
                throw std::logic_error("RotoStrokeItem::appendPoint");
            }
        }
    } // QMutexLocker k(&itemMutex);
    invalidateContentHash();

    return true;
} // RotoStrokeItem::appendPoint

void
RotoStrokeItem::addStroke(const CurvePtr& xCurve,
                          const CurvePtr& yCurve,
                          const CurvePtr& pCurve)
{
    RotoStrokeItemPrivate::StrokeCurves s;

    s.xCurve = xCurve;
    s.yCurve = yCurve;
    s.pressureCurve = pCurve;

    {
        QMutexLocker k(&itemMutex);
        _imp->strokes.push_back(s);
    }
    invalidateContentHash();
}

bool
RotoStrokeItem::removeLastStroke(CurvePtr* xCurve,
                                 CurvePtr* yCurve,
                                 CurvePtr* pCurve)
{
    bool empty;
    {
        QMutexLocker k(&itemMutex);
        if ( _imp->strokes.empty() ) {
            return true;
        }
        RotoStrokeItemPrivate::StrokeCurves& last = _imp->strokes.back();
        *xCurve = last.xCurve;
        *yCurve = last.yCurve;
        *pCurve = last.pressureCurve;
        _imp->strokes.pop_back();
        empty =  _imp->strokes.empty();
    }

    invalidateContentHash();

    return empty;
}

std::vector<cairo_pattern_t*>
RotoStrokeItem::getPatternCache() const
{
    assert( !_imp->strokeDotPatternsMutex.tryLock() );

    return _imp->strokeDotPatterns;
}

void
RotoStrokeItem::updatePatternCache(const std::vector<cairo_pattern_t*>& cache)
{
    assert( !_imp->strokeDotPatternsMutex.tryLock() );
    _imp->strokeDotPatterns = cache;
}

RectD
RotoStrokeItem::getWholeStrokeRoDWhilePainting() const
{
    QMutexLocker k(&itemMutex);

    return _imp->wholeStrokeBboxWhilePainting;
}

bool
RotoStrokeItem::getMostRecentStrokeChangesSinceAge(double time,
                                                   int lastAge,
                                                   int lastMultiStrokeIndex,
                                                   std::list<std::pair<Point, double> >* points,
                                                   RectD* pointsBbox,
                                                   RectD* wholeStrokeBbox,
                                                   int* newAge,
                                                   int* strokeIndex)
{
    Transform::Matrix3x3 transform;

    getTransformAtTime(time, &transform);

    if (lastAge == -1) {
        *wholeStrokeBbox = computeBoundingBox(time);
    } else {
        QMutexLocker k(&itemMutex);
        *wholeStrokeBbox = _imp->wholeStrokeBboxWhilePainting;
    }

    QMutexLocker k(&itemMutex);
    assert( !_imp->strokes.empty() );
    if ( (lastMultiStrokeIndex < 0) || ( lastMultiStrokeIndex >= (int)_imp->strokes.size() ) ) {
        return false;
    }
    RotoStrokeItemPrivate::StrokeCurves* stroke = 0;
    assert(_imp->strokes[lastMultiStrokeIndex].xCurve &&
           _imp->strokes[lastMultiStrokeIndex].yCurve &&
           _imp->strokes[lastMultiStrokeIndex].pressureCurve);
    if (!_imp->strokes[lastMultiStrokeIndex].xCurve ||
        !_imp->strokes[lastMultiStrokeIndex].yCurve ||
        !_imp->strokes[lastMultiStrokeIndex].pressureCurve) {
        return false;
    }
    if (lastAge == _imp->strokes[lastMultiStrokeIndex].xCurve->getKeyFramesCount() - 1) {
        //We rendered completely that stroke so far, pick the next one if there is
        if (lastMultiStrokeIndex == (int)_imp->strokes.size() - 1) {
            //nothing to do
            return false;
        } else {
            assert( lastMultiStrokeIndex + 1 < (int)_imp->strokes.size() );
            stroke = &_imp->strokes[lastMultiStrokeIndex + 1];
            *strokeIndex = lastMultiStrokeIndex + 1;
        }
    } else {
        stroke = &_imp->strokes[lastMultiStrokeIndex];
        *strokeIndex = lastMultiStrokeIndex;
    }
    if (!stroke || !stroke->xCurve || !stroke->yCurve) {
        return false;
    }
    assert( stroke && stroke->xCurve->getKeyFramesCount() == stroke->yCurve->getKeyFramesCount() && stroke->xCurve->getKeyFramesCount() == stroke->pressureCurve->getKeyFramesCount() );

    //We changed stroke index so far, reset the age
    if ( (*strokeIndex != lastMultiStrokeIndex) && (lastAge != -1) ) {
        lastAge = -1;
        *wholeStrokeBbox = computeBoundingBoxInternal(time, transform);
    }

    KeyFrameSet xCurve = stroke->xCurve->getKeyFrames_mt_safe();
    KeyFrameSet yCurve = stroke->yCurve->getKeyFrames_mt_safe();
    KeyFrameSet pCurve = stroke->pressureCurve->getKeyFrames_mt_safe();

    if ( xCurve.empty() ) {
        return false;
    }
    // A stroke nothing of which was drawn yet hands over even its lone press point, which gets its dab at once.
    const bool starting = lastAge == -1;
    if (starting) {
        lastAge = 0;
    }

    if (lastAge >= (int) xCurve.size()) {
        return false;
    }

    KeyFrameSet realX, realY, realP;
    KeyFrameSet::iterator xIt = xCurve.begin();
    KeyFrameSet::iterator yIt = yCurve.begin();
    KeyFrameSet::iterator pIt = pCurve.begin();
    std::advance(xIt, lastAge);
    std::advance(yIt, lastAge);
    std::advance(pIt, lastAge);
    *newAge = (int)xCurve.size() - 1;

    if (starting || (lastAge != (int)(xCurve.size() - 1))) {
        for (; xIt != xCurve.end(); ++xIt, ++yIt, ++pIt) {
            realX.insert(*xIt);
            realY.insert(*yIt);
            realP.insert(*pIt);
        }
    }

    if ( realX.empty() ) {
        return false;
    }

    double halfBrushSize = getBrushSizeKnob()->getValue() / 2.;
    bool pressureSize = getPressureSizeKnob()->getValue();
    evaluateStrokeInternal(realX, realY, realP, transform, 0, halfBrushSize, pressureSize, points, pointsBbox);

    if ( !wholeStrokeBbox->isNull() ) {
        wholeStrokeBbox->merge(*pointsBbox);
    } else {
        *wholeStrokeBbox = *pointsBbox;
    }

    _imp->wholeStrokeBboxWhilePainting = *wholeStrokeBbox;

    return true;
} // RotoStrokeItem::getMostRecentStrokeChangesSinceAge

void
RotoStrokeItem::clone(const RotoItem* other)
{
    const RotoStrokeItem* otherStroke = dynamic_cast<const RotoStrokeItem*>(other);

    assert(otherStroke);
    if (!otherStroke) {
        throw std::logic_error("RotoStrokeItem::clone");
    }
    // The other item may be growing on the main thread, so its list is copied under its own lock,
    // released before this item's is taken so that the two locks are never held together.
    std::vector<RotoStrokeItemPrivate::StrokeCurves> otherCurves;
    RotoStrokeType otherType;
    {
        QMutexLocker k(&otherStroke->itemMutex);
        otherCurves = otherStroke->_imp->strokes;
        otherType = otherStroke->_imp->type;
    }
    {
        QMutexLocker k(&itemMutex);
        _imp->strokes.clear();
        for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = otherCurves.begin(); it != otherCurves.end(); ++it) {
            RotoStrokeItemPrivate::StrokeCurves s;
            s.xCurve = std::make_shared<Curve>();
            s.yCurve = std::make_shared<Curve>();
            s.pressureCurve = std::make_shared<Curve>();
            s.xCurve->clone( *(it->xCurve) );
            s.yCurve->clone( *(it->yCurve) );
            s.pressureCurve->clone( *(it->pressureCurve) );
            _imp->strokes.push_back(s);
        }
        _imp->type = otherType;
        _imp->finished = true;
    }
    RotoDrawableItem::clone(other);
    invalidateContentHash();
    resetNodesThreadSafety();
}

RectD
RotoStrokeItem::computeBoundingBoxInternal(double time,
                                           const Transform::Matrix3x3& transform) const
{
    RectD bbox;
    bool pressureAffectsSize = getPressureSizeKnob()->getValueAtTime(time);
    bool bboxSet = false;
    const double halfBrushSize = getBrushSizeKnob()->getValueAtTime(time) / 2. + 1;

    _imp->boxed.resize(_imp->strokes.size());
    for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = _imp->strokes.begin(); it != _imp->strokes.end(); ++it) {
        RotoStrokeItemPrivate::BoxedStroke& boxed = _imp->boxed[(std::size_t)(it - _imp->strokes.begin())];
        if ((boxed.x.curve == it->xCurve) && (boxed.y.curve == it->yCurve) && (boxed.pressure.curve == it->pressureCurve) && boxed.x.current() && boxed.y.current() && boxed.pressure.current() && sameMatrix(boxed.transform, transform) && (boxed.halfBrushSize == halfBrushSize) && (boxed.pressureAffectsSize == pressureAffectsSize)) {
            if (!bboxSet) {
                bboxSet = true;
                bbox = boxed.bbox;
            } else {
                bbox.merge(boxed.bbox);
            }
            continue;
        }
        // Read before the keyframes, so that a change made meanwhile leaves the box stale, never wrong.
        RotoStrokeItemPrivate::BoxedStroke at;
        at.x.curve = it->xCurve;
        at.x.changes = it->xCurve->getContentChanges();
        at.y.curve = it->yCurve;
        at.y.changes = it->yCurve->getContentChanges();
        at.pressure.curve = it->pressureCurve;
        at.pressure.changes = it->pressureCurve->getContentChanges();
        RectD strokeBox;
        bool strokeBoxSet = false;
        KeyFrameSet xCurve = it->xCurve->getKeyFrames_mt_safe();
        KeyFrameSet yCurve = it->yCurve->getKeyFrames_mt_safe();
        KeyFrameSet pCurve = it->pressureCurve->getKeyFrames_mt_safe();

        if ( xCurve.empty() ) {
            return RectD();
        }

        assert( xCurve.size() == yCurve.size() && xCurve.size() == pCurve.size() );

        KeyFrameSet::const_iterator xIt = xCurve.begin();
        KeyFrameSet::const_iterator yIt = yCurve.begin();
        KeyFrameSet::const_iterator pIt = pCurve.begin();
        KeyFrameSet::const_iterator xNext = xIt;
        KeyFrameSet::const_iterator yNext = yIt;
        KeyFrameSet::const_iterator pNext = pIt;
        ++xNext;
        ++yNext;
        ++pNext;

        if (xCurve.size() == 1) {
            Transform::Point3D p;
            p.x = xIt->getValue();
            p.y = yIt->getValue();
            p.z = 1.;
            p = Transform::matApplyProjected(transform, p);
            double pressure = pressureAffectsSize ? pIt->getValue() : 1.;
            RectD subBox;
            subBox.x1 = p.x;
            subBox.x2 = p.x;
            subBox.y1 = p.y;
            subBox.y2 = p.y;
            subBox.x1 -= halfBrushSize * pressure;
            subBox.x2 += halfBrushSize * pressure;
            subBox.y1 -= halfBrushSize * pressure;
            subBox.y2 += halfBrushSize * pressure;
            if (!strokeBoxSet) {
                strokeBoxSet = true;
                strokeBox = subBox;
            } else {
                strokeBox.merge(subBox);
            }
        }

        for (; xNext != xCurve.end(); ++xIt, ++yIt, ++pIt, ++xNext, ++yNext, ++pNext) {
            RectD subBox;
            subBox.setupInfinity();

            double dt = xNext->getTime() - xIt->getTime();
            double pressure = pressureAffectsSize ? std::max( pIt->getValue(), pNext->getValue() ) : 1.;
            Transform::Point3D p0, p1, p2, p3;
            p0.z = p1.z = p2.z = p3.z = 1;
            p0.x = xIt->getValue();
            p0.y = yIt->getValue();
            p1.x = p0.x + dt * xIt->getRightDerivative() / 3.;
            p1.y = p0.y + dt * yIt->getRightDerivative() / 3.;
            p3.x = xNext->getValue();
            p3.y = yNext->getValue();
            p2.x = p3.x - dt * xNext->getLeftDerivative() / 3.;
            p2.y = p3.y - dt * yNext->getLeftDerivative() / 3.;

            p0 = Transform::matApplyProjected(transform, p0);
            p1 = Transform::matApplyProjected(transform, p1);
            p2 = Transform::matApplyProjected(transform, p2);
            p3 = Transform::matApplyProjected(transform, p3);

            Point p0_, p1_, p2_, p3_;
            p0_.x = p0.x; p0_.y = p0.y;
            p1_.x = p1.x; p1_.y = p1.y;
            p2_.x = p2.x; p2_.y = p2.y;
            p3_.x = p3.x; p3_.y = p3.y;

            Bezier::bezierPointBboxUpdate(p0_, p1_, p2_, p3_, &subBox);
            subBox.x1 -= halfBrushSize * pressure;
            subBox.x2 += halfBrushSize * pressure;
            subBox.y1 -= halfBrushSize * pressure;
            subBox.y2 += halfBrushSize * pressure;

            if (!strokeBoxSet) {
                strokeBoxSet = true;
                strokeBox = subBox;
            } else {
                strokeBox.merge(subBox);
            }
        }
        boxed.x = at.x;
        boxed.y = at.y;
        boxed.pressure = at.pressure;
        boxed.transform = transform;
        boxed.halfBrushSize = halfBrushSize;
        boxed.pressureAffectsSize = pressureAffectsSize;
        boxed.bbox = strokeBox;
        if (!bboxSet) {
            bboxSet = true;
            bbox = strokeBox;
        } else {
            bbox.merge(strokeBox);
        }
    }

    return bbox;
} // RotoStrokeItem::computeBoundingBoxInternal

RectD
RotoStrokeItem::computeBoundingBox(double time) const
{
    // Composing the transform reads the parent layer, which takes itemMutex.
    Transform::Matrix3x3 transform;
    getTransformAtTime(time, &transform);
    QMutexLocker k(&itemMutex);

    return computeBoundingBoxInternal(time, transform);
}

RectD
RotoStrokeItem::getBoundingBox(double time,
                               bool /*useGuiCurves*/) const
{
    const RotoCurveContextPtr context = getContext();
    const bool lifetimesIgnored = context && context->getIgnoreItemLifetimes();

    if (!lifetimesIgnored && !getActivatedKnob()->getValueAtTime(time)) {
        return RectD();
    }

    return computeBoundingBox(time);
}

std::list<CurvePtr>
RotoStrokeItem::getXControlPoints() const
{
    assert( QThread::currentThread() == qApp->thread() );
    std::list<CurvePtr> ret;
    QMutexLocker k(&itemMutex);
    for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = _imp->strokes.begin(); it != _imp->strokes.end(); ++it) {
        ret.push_back(it->xCurve);
    }

    return ret;
}

std::list<CurvePtr>
RotoStrokeItem::getYControlPoints() const
{
    assert( QThread::currentThread() == qApp->thread() );
    std::list<CurvePtr> ret;
    QMutexLocker k(&itemMutex);
    for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = _imp->strokes.begin(); it != _imp->strokes.end(); ++it) {
        ret.push_back(it->xCurve);
    }

    return ret;
}

void
RotoStrokeItem::evaluateStroke(unsigned int mipmapLevel,
                               double time,
                               std::list<std::list<std::pair<Point, double>>>* strokes,
                               RectD* bbox,
                               bool settledOnly) const
{
    std::vector<std::shared_ptr<const std::list<std::pair<Point, double>>>> shared;

    evaluateSharedStroke(mipmapLevel, time, &shared, bbox, settledOnly);
    for (const std::shared_ptr<const std::list<std::pair<Point, double>>>& points : shared) {
        strokes->push_back(*points);
    }
}

void
RotoStrokeItem::evaluateSharedStroke(unsigned int mipmapLevel,
                                     double time,
                                     std::vector<std::shared_ptr<const std::list<std::pair<Point, double>>>>* strokes,
                                     RectD* bbox,
                                     bool settledOnly) const
{
    double brushSize = getBrushSizeKnob()->getValueAtTime(time) / 2.;
    bool pressureAffectsSize = getPressureSizeKnob()->getValueAtTime(time);
    Transform::Matrix3x3 transform;

    getTransformAtTime(time, &transform);

    // appendPoint() grows strokes on the main thread while renders and bakes evaluate it, so the
    // vector is copied under the lock rather than iterated in place.
    std::vector<RotoStrokeItemPrivate::StrokeCurves> curves;
    {
        QMutexLocker k(&itemMutex);
        curves = _imp->strokes;
    }

    bool bboxSet = false;
    {
        QMutexLocker cached(&_imp->evaluatedMutex);
        _imp->evaluated.resize(curves.size());
    }
    for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        const std::size_t index = (std::size_t)(it - curves.begin());
        const bool trimmed = settledOnly && (it + 1 == curves.end());
        std::shared_ptr<const std::list<std::pair<Point, double>>> points;
        RectD strokeBbox;
        if (!trimmed) {
            QMutexLocker cached(&_imp->evaluatedMutex);
            if (index < _imp->evaluated.size()) {
                const RotoStrokeItemPrivate::EvaluatedStroke& kept = _imp->evaluated[index];
                if ((kept.x.curve == it->xCurve) && (kept.y.curve == it->yCurve) && (kept.pressure.curve == it->pressureCurve) && kept.x.current() && kept.y.current() && kept.pressure.current() && sameMatrix(kept.transform, transform) && (kept.mipmapLevel == mipmapLevel) && (kept.halfBrushSize == brushSize) && (kept.pressureAffectsSize == pressureAffectsSize)) {
                    points = kept.points;
                    strokeBbox = kept.bbox;
                }
            }
        }
        if (points) {
            if (bbox) {
                if (bboxSet) {
                    bbox->merge(strokeBbox);
                } else {
                    *bbox = strokeBbox;
                    bboxSet = true;
                }
            }
            strokes->push_back(points);
            continue;
        }
        RotoStrokeItemPrivate::EvaluatedStroke evaluated;
        KeyFrameSet xSet, ySet, pSet;
        {
            QMutexLocker k(&itemMutex);
            // Read before the keyframes, so that a change made meanwhile leaves them stale, never wrong.
            evaluated.x.curve = it->xCurve;
            evaluated.x.changes = it->xCurve->getContentChanges();
            evaluated.y.curve = it->yCurve;
            evaluated.y.changes = it->yCurve->getContentChanges();
            evaluated.pressure.curve = it->pressureCurve;
            evaluated.pressure.changes = it->pressureCurve->getContentChanges();
            xSet = it->xCurve->getKeyFrames_mt_safe();
            ySet = it->yCurve->getKeyFrames_mt_safe();
            pSet = it->pressureCurve->getKeyFrames_mt_safe();
        }
        assert( xSet.size() == ySet.size() && xSet.size() == pSet.size() );
        if (trimmed) {
            if (xSet.empty() || (xSet.size() != ySet.size()) || (xSet.size() != pSet.size())) {
                continue;
            }
            // A lone press point is settled: every stroke starts its spacing at its first point, so the
            // dab laid on it now is where the grown stroke lays its first one.
            if (xSet.size() >= 2) {
                xSet.erase(std::prev(xSet.end()));
                ySet.erase(std::prev(ySet.end()));
                pSet.erase(std::prev(pSet.end()));
            }
        }

        std::shared_ptr<std::list<std::pair<Point, double>>> fresh = std::make_shared<std::list<std::pair<Point, double>>>();
        evaluateStrokeInternal(xSet, ySet, pSet, transform, mipmapLevel, brushSize, pressureAffectsSize, fresh.get(), &strokeBbox);
        points = fresh;
        if (!trimmed) {
            evaluated.transform = transform;
            evaluated.mipmapLevel = mipmapLevel;
            evaluated.halfBrushSize = brushSize;
            evaluated.pressureAffectsSize = pressureAffectsSize;
            evaluated.points = points;
            evaluated.bbox = strokeBbox;
            QMutexLocker cached(&_imp->evaluatedMutex);
            if (index < _imp->evaluated.size()) {
                _imp->evaluated[index] = std::move(evaluated);
            }
        }
        if (bbox) {
            if (bboxSet) {
                bbox->merge(strokeBbox);
            } else {
                *bbox = strokeBbox;
                bboxSet = true;
            }
        }
        strokes->push_back(points);
    }
}

NATRON_NAMESPACE_EXIT

