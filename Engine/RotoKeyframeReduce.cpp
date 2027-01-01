/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "RotoKeyframeReduce.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/Transform.h"
#include "Engine/VectorFollow.h"
#include "Engine/VectorFollowLayer.h"
#include "Engine/VectorFollowReduce.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kMinCornerSpan = 1.;

FollowMatrix
toFollowMatrix(const Transform::Matrix3x3& m)
{
    FollowMatrix out;
    out.m[0] = m.a;
    out.m[1] = m.b;
    out.m[2] = m.c;
    out.m[3] = m.d;
    out.m[4] = m.e;
    out.m[5] = m.f;
    out.m[6] = m.g;
    out.m[7] = m.h;
    out.m[8] = m.i;

    return out;
}

bool
isWholeFrame(double time)
{
    return time == std::floor(time);
}

// The corners of the stroke's box at frame, in its own coordinates, so a transform moves them
// as it moves the stroke; empty for an item that is not a stroke.
std::vector<FollowPoint>
strokeCornersAt(const RotoDrawableItemPtr& item,
                int frame)
{
    const RotoStrokeItem* stroke = dynamic_cast<const RotoStrokeItem*>(item.get());
    if (!stroke) {
        return std::vector<FollowPoint>();
    }
    std::list<std::list<std::pair<Point, double>>> strokes;
    stroke->evaluateStroke(0, frame, &strokes);
    FollowMatrix inverseTotal;
    Transform::Matrix3x3 total;
    item->getTransformAtTime(frame, &total);
    if (!toFollowMatrix(total).inverted(&inverseTotal)) {
        return std::vector<FollowPoint>();
    }
    bool any = false;
    double x1 = 0.;
    double x2 = 0.;
    double y1 = 0.;
    double y2 = 0.;
    for (const std::list<std::pair<Point, double>>& part : strokes) {
        for (const std::pair<Point, double>& p : part) {
            const FollowPoint own = inverseTotal.apply(FollowPoint(p.first.x, p.first.y));
            x1 = any ? std::min(x1, own.x) : own.x;
            x2 = any ? std::max(x2, own.x) : own.x;
            y1 = any ? std::min(y1, own.y) : own.y;
            y2 = any ? std::max(y2, own.y) : own.y;
            any = true;
        }
    }
    if (!any) {
        return std::vector<FollowPoint>();
    }
    if (x2 - x1 < kMinCornerSpan) {
        x1 -= kMinCornerSpan / 2.;
        x2 += kMinCornerSpan / 2.;
    }
    if (y2 - y1 < kMinCornerSpan) {
        y1 -= kMinCornerSpan / 2.;
        y2 += kMinCornerSpan / 2.;
    }

    return { FollowPoint(x1, y1), FollowPoint(x2, y1), FollowPoint(x2, y2), FollowPoint(x1, y2) };
}

/*
 * One animated value, as a copy reduction edits while the original stays as it is. With its last
 * key gone it holds that key's value, as a curve point or knob does once its last key is deleted.
 */
struct Channel {
    CurvePtr curve;
    double constant = 0.;
    // The frame whose removal took its last key, which the removal must also take last.
    int emptiedBy = 0;
    std::map<int, KeyFrame> removed;

    double valueAt(int frame) const
    {
        return (curve->getKeyFramesCount() > 0) ? curve->getValueAt(frame) : constant;
    }

    void remove(int frame)
    {
        KeyFrame key;
        if (!curve->getKeyFrameWithTime(frame, &key)) {
            return;
        }
        if (curve->getKeyFramesCount() == 1) {
            constant = key.getValue();
            emptiedBy = frame;
        }
        removed[frame] = key;
        curve->removeKeyFrameWithTime(frame);
    }

    void restore(int frame)
    {
        std::map<int, KeyFrame>::iterator found = removed.find(frame);
        if (found != removed.end()) {
            curve->addKeyFrame(found->second);
            removed.erase(found);
        }
    }

    bool emptied() const
    {
        return curve->getKeyFramesCount() == 0;
    }
};

// A value that is a channel when reduction keys it, read frame by frame when it animates otherwise,
// or still.
struct Value {
    int channel = -1;
    int live = -1;
    double still = 0.;
};

struct TransformValues {
    Value translate[2];
    Value rotate;
    Value scale[2];
    Value skewX;
    Value skewY;
    Value center[2];
    Value extraMatrix[9];
};

// What the item's own transform does not key but still reads, frame by frame.
struct FrameContext {
    // The total transform with the own transform taken out, so the own one can change under it.
    FollowMatrix before;
    bool uniform = false;
    bool skewOrderYX = false;
    std::vector<double> live;
};

class ShapeMotion
    : public VectorFollowKeyedMotion {
public:
    ShapeMotion(const RotoDrawableItemPtr& item,
                bool ownTransform)
        : _item(item)
        , _bezier(std::dynamic_pointer_cast<Bezier>(item))
    {
        if (_bezier) {
            addPoints(_bezier->getControlPoints_mt_safe());
            if (_bezier->useFeatherPoints()) {
                addPoints(_bezier->getFeatherPoints_mt_safe());
            }
        }
        for (std::size_t i = 0; i < _channels.size(); ++i) {
            _bezierChannels.push_back((int)i);
        }
        addKnob(kRotoDrawableItemTranslateParam, _transform.translate, 2, ownTransform);
        addKnob(kRotoDrawableItemRotateParam, &_transform.rotate, 1, ownTransform);
        addKnob(kRotoDrawableItemScaleParam, _transform.scale, 2, ownTransform);
        addKnob(kRotoDrawableItemSkewXParam, &_transform.skewX, 1, ownTransform);
        addKnob(kRotoDrawableItemSkewYParam, &_transform.skewY, 1, ownTransform);
        addKnob(kRotoDrawableItemCenterParam, _transform.center, 2, ownTransform);
        addKnob(kRotoDrawableItemExtraMatrixParam, _transform.extraMatrix, 9, ownTransform);

        for (const Channel& channel : _channels) {
            const KeyFrameSet keys = channel.curve->getKeyFrames_mt_safe();
            for (const KeyFrame& key : keys) {
                if (isWholeFrame(key.getTime())) {
                    _keys.insert((int)key.getTime());
                }
            }
        }
        if (_keys.empty()) {
            return;
        }
        const int first = *_keys.begin();
        const int last = *_keys.rbegin();
        for (int frame = first; frame <= last; ++frame) {
            _frames[frame] = frameContextAt(frame);
        }
        if (!_bezier) {
            setStrokeCorners(first);
        }
    }

    virtual ~ShapeMotion() { }

    virtual std::set<int> keys() const OVERRIDE FINAL
    {
        return _keys;
    }

    virtual void removeKey(int frame) OVERRIDE FINAL
    {
        for (Channel& channel : _channels) {
            channel.remove(frame);
        }
        _keys.erase(frame);
    }

    virtual void restoreKey(int frame) OVERRIDE FINAL
    {
        for (Channel& channel : _channels) {
            channel.restore(frame);
        }
        _keys.insert(frame);
    }

    virtual void evaluate(int frame,
                          std::vector<FollowPoint>* points) const OVERRIDE FINAL
    {
        const FollowMatrix shown = _frames.at(frame).before * localAt(frame);
        points->clear();
        if (_bezier) {
            for (const std::array<int, 6>& point : _points) {
                for (int i = 0; i < 6; i += 2) {
                    points->push_back(shown.apply(FollowPoint(_channels[point[i]].valueAt(frame), _channels[point[i + 1]].valueAt(frame))));
                }
            }
            for (const FollowPoint& still : _stillPoints) {
                points->push_back(shown.apply(still));
            }

            return;
        }
        for (const FollowPoint& corner : _corners) {
            points->push_back(shown.apply(corner));
        }
    }

    bool hasKeys() const
    {
        return !_keys.empty();
    }

    // Takes the removed frames off the item itself, as they went from the copies.
    void apply(const std::set<int>& removed) const
    {
        if (removed.empty()) {
            return;
        }
        if (_bezier && !_bezierChannels.empty()) {
            const Channel& channel = _channels[_bezierChannels.front()];
            std::set<double> times;
            for (int frame : removed) {
                if (!channel.emptied() || (frame != channel.emptiedBy)) {
                    times.insert(frame);
                }
            }
            _bezier->removeKeyframes(times);
            if (channel.emptied() && removed.count(channel.emptiedBy)) {
                _bezier->removeKeyframe(channel.emptiedBy);
            }
            _bezier->invalidatePolygonOrientation();
        }
        for (const KnobChannels& knob : _knobs) {
            KnobIPtr deletable = knob.knob;
            knob.knob->beginChanges();
            for (std::size_t dim = 0; dim < knob.channels.size(); ++dim) {
                const Channel& channel = _channels[knob.channels[dim]];
                for (int frame : removed) {
                    if (!channel.emptied() || (frame != channel.emptiedBy)) {
                        deletable->deleteValueAtTime(eCurveChangeReasonInternal, frame, ViewSpec::all(), (int)dim, false);
                    }
                }
                if (channel.emptied() && removed.count(channel.emptiedBy)) {
                    deletable->deleteValueAtTime(eCurveChangeReasonInternal, channel.emptiedBy, ViewSpec::all(), (int)dim, true);
                }
            }
            knob.knob->endChanges();
        }
    }

private:
    struct KnobChannels {
        KnobDoublePtr knob;
        std::vector<int> channels;
    };

    int addChannel(const Curve& original)
    {
        Channel channel;
        channel.curve = std::make_shared<Curve>();
        channel.curve->clone(original);
        _channels.push_back(channel);

        return (int)_channels.size() - 1;
    }

    void addPoints(const std::list<BezierCPPtr>& points)
    {
        for (const BezierCPPtr& cp : points) {
            if (cp->getXCurve()->getKeyFramesCount() == 0) {
                double x = 0.;
                double y = 0.;
                cp->getPositionAtTime(false, 0., ViewIdx(0), &x, &y);
                _stillPoints.push_back(FollowPoint(x, y));
                cp->getLeftBezierPointAtTime(false, 0., ViewIdx(0), &x, &y);
                _stillPoints.push_back(FollowPoint(x, y));
                cp->getRightBezierPointAtTime(false, 0., ViewIdx(0), &x, &y);
                _stillPoints.push_back(FollowPoint(x, y));
                continue;
            }
            std::array<int, 6> point;
            point[0] = addChannel(*cp->getXCurve());
            point[1] = addChannel(*cp->getYCurve());
            point[2] = addChannel(*cp->getLeftXCurve());
            point[3] = addChannel(*cp->getLeftYCurve());
            point[4] = addChannel(*cp->getRightXCurve());
            point[5] = addChannel(*cp->getRightYCurve());
            _points.push_back(point);
        }
    }

    // A transform knob that is not the item's own to key, or that another knob or an expression
    // drives, keeps its keys, and its values are read as they are.
    void addKnob(const char* name,
                 Value* values,
                 int dimensions,
                 bool ownTransform)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_item->getKnobByName(name));
        if (!knob) {
            return;
        }
        bool reducible = ownTransform;
        for (int dim = 0; dim < dimensions; ++dim) {
            values[dim].still = knob->getValue(dim);
            if (!knob->getExpression(dim).empty() || knob->isSlave(dim)) {
                reducible = false;
            }
        }
        bool animated = false;
        for (int dim = 0; dim < dimensions; ++dim) {
            animated = animated || (knob->getCurve(ViewIdx(0), dim)->getKeyFramesCount() > 0);
        }
        if (!reducible) {
            for (int dim = 0; dim < dimensions; ++dim) {
                values[dim].live = (int)_liveDimensions.size();
                _liveDimensions.push_back(std::make_pair(knob, dim));
            }

            return;
        }
        if (!animated) {
            return;
        }
        KnobChannels channels;
        channels.knob = knob;
        for (int dim = 0; dim < dimensions; ++dim) {
            const CurvePtr curve = knob->getCurve(ViewIdx(0), dim);
            if (curve->getKeyFramesCount() == 0) {
                channels.channels.push_back(-1);
                continue;
            }
            values[dim].channel = addChannel(*curve);
            channels.channels.push_back(values[dim].channel);
        }
        channels.channels.erase(std::remove(channels.channels.begin(), channels.channels.end(), -1), channels.channels.end());
        _knobs.push_back(channels);
    }

    double valueOf(const Value& value,
                   int frame) const
    {
        if (value.channel >= 0) {
            return _channels[value.channel].valueAt(frame);
        }
        if (value.live >= 0) {
            return _frames.at(frame).live[value.live];
        }

        return value.still;
    }

    FollowMatrix localAt(int frame) const
    {
        const FrameContext& context = _frames.at(frame);
        const double sx = valueOf(_transform.scale[0], frame);
        const double sy = context.uniform ? sx : valueOf(_transform.scale[1], frame);
        Transform::Matrix3x3 local = Transform::matTransformCanonical(valueOf(_transform.translate[0], frame),
                                                                      valueOf(_transform.translate[1], frame),
                                                                      sx,
                                                                      sy,
                                                                      valueOf(_transform.skewX, frame),
                                                                      valueOf(_transform.skewY, frame),
                                                                      context.skewOrderYX,
                                                                      Transform::toRadians(valueOf(_transform.rotate, frame)),
                                                                      valueOf(_transform.center[0], frame),
                                                                      valueOf(_transform.center[1], frame));
        Transform::Matrix3x3 extra;
        extra.a = valueOf(_transform.extraMatrix[0], frame);
        extra.b = valueOf(_transform.extraMatrix[1], frame);
        extra.c = valueOf(_transform.extraMatrix[2], frame);
        extra.d = valueOf(_transform.extraMatrix[3], frame);
        extra.e = valueOf(_transform.extraMatrix[4], frame);
        extra.f = valueOf(_transform.extraMatrix[5], frame);
        extra.g = valueOf(_transform.extraMatrix[6], frame);
        extra.h = valueOf(_transform.extraMatrix[7], frame);
        extra.i = valueOf(_transform.extraMatrix[8], frame);

        return toFollowMatrix(Transform::matMul(local, extra));
    }

    FrameContext frameContextAt(int frame)
    {
        FrameContext context;
        KnobBoolPtr uniform = std::dynamic_pointer_cast<KnobBool>(_item->getKnobByName(kRotoDrawableItemScaleUniformParam));
        KnobChoicePtr skewOrder = std::dynamic_pointer_cast<KnobChoice>(_item->getKnobByName(kRotoDrawableItemSkewOrderParam));
        context.uniform = uniform && uniform->getValueAtTime(frame);
        context.skewOrderYX = skewOrder && (skewOrder->getValueAtTime(frame) == 1);
        for (const std::pair<KnobDoublePtr, int>& live : _liveDimensions) {
            context.live.push_back(live.first->getValueAtTime(frame, live.second));
        }
        Transform::Matrix3x3 total;
        _item->getTransformAtTime(frame, &total);
        Transform::Matrix3x3 local;
        _item->getLocalTransformAtTime(frame, &local);
        FollowMatrix inverseLocal;
        if (toFollowMatrix(local).inverted(&inverseLocal)) {
            context.before = toFollowMatrix(total) * inverseLocal;
        }

        return context;
    }

    void setStrokeCorners(int frame)
    {
        _corners = strokeCornersAt(_item, frame);
    }

    RotoDrawableItemPtr _item;
    BezierPtr _bezier;
    std::vector<Channel> _channels;
    std::vector<int> _bezierChannels;
    std::vector<std::array<int, 6>> _points;
    std::vector<FollowPoint> _stillPoints;
    std::vector<FollowPoint> _corners;
    TransformValues _transform;
    std::vector<KnobChannels> _knobs;
    std::vector<std::pair<KnobDoublePtr, int>> _liveDimensions;
    std::map<int, FrameContext> _frames;
    std::set<int> _keys;
};

double
additiveOffsetAt(const KnobValueOverridePtr& driver,
                 double time)
{
    double value = 0.;
    if (driver && driver->isAdditive() && driver->valueAt(time, &value)) {
        return value;
    }

    return 0.;
}

/*
 * An item's follow layer as reduction edits it: copies of the layer's curves, over the item's own
 * animation read frame by frame. What it evaluates is the item as it shows with the layer on.
 */
class LayerMotion
    : public VectorFollowKeyedMotion {
public:
    explicit LayerMotion(const RotoDrawableItemPtr& item)
        : _item(item)
        , _bezier(std::dynamic_pointer_cast<Bezier>(item))
    {
        const int count = _bezier ? _bezier->getControlPointsCount(false) : 0;
        _pointChannels.assign((std::size_t)count, std::array<int, 4> { { -1, -1, -1, -1 } });
        for (int i = 0; i < 2; ++i) {
            _translate[i] = -1;
        }
        int matrixCurves = 0;
        for (int i = 0; i < 9; ++i) {
            _matrix[i] = -1;
        }
        for (const VectorFollowLayerCurve& curve : VectorFollowLayer::curvesOf(item)) {
            const int channel = addChannel(curve.knob);
            switch (curve.role) {
            case VectorFollowLayerRole::ePoint:
            case VectorFollowLayerRole::eFeather:
                if ((std::size_t)curve.index < _pointChannels.size()) {
                    const int slot = ((curve.role == VectorFollowLayerRole::eFeather) ? 2 : 0) + curve.component;
                    _pointChannels[(std::size_t)curve.index][(std::size_t)slot] = channel;
                }
                break;
            case VectorFollowLayerRole::eTranslate:
                _translate[curve.component] = channel;
                break;
            case VectorFollowLayerRole::eMatrix:
                _matrix[curve.index] = channel;
                ++matrixCurves;
                break;
            }
        }
        _hasMatrix = (matrixCurves == 9);
        for (const Channel& channel : _channels) {
            const KeyFrameSet keys = channel.curve->getKeyFrames_mt_safe();
            for (const KeyFrame& key : keys) {
                if (isWholeFrame(key.getTime())) {
                    _keys.insert((int)key.getTime());
                }
            }
        }
        if (_keys.empty()) {
            return;
        }
        const int first = *_keys.begin();
        const int last = *_keys.rbegin();
        for (int frame = first; frame <= last; ++frame) {
            _frames[frame] = frameAt(frame);
        }
        if (!_bezier) {
            _corners = strokeCornersAt(_item, first);
        }
    }

    virtual ~LayerMotion() { }

    virtual std::set<int> keys() const OVERRIDE FINAL
    {
        return _keys;
    }

    virtual void removeKey(int frame) OVERRIDE FINAL
    {
        for (Channel& channel : _channels) {
            channel.remove(frame);
        }
        _keys.erase(frame);
    }

    virtual void restoreKey(int frame) OVERRIDE FINAL
    {
        for (Channel& channel : _channels) {
            channel.restore(frame);
        }
        _keys.insert(frame);
    }

    virtual void evaluate(int frame,
                          std::vector<FollowPoint>* points) const OVERRIDE FINAL
    {
        const Frame& own = _frames.at(frame);
        const FollowMatrix shown = own.before * localAt(frame);
        points->clear();
        if (!_bezier) {
            for (const FollowPoint& corner : _corners) {
                points->push_back(shown.apply(corner));
            }

            return;
        }
        // The points come in control point order, then their feathers, three to a point.
        const std::size_t count = _pointChannels.size();
        for (std::size_t i = 0; i < own.points.size(); ++i) {
            const std::size_t index = (i / 3) % std::max(count, (std::size_t)1);
            const bool feather = (i / 3) >= count;
            const std::array<int, 4>& channels = _pointChannels[index];
            double offset[2];
            for (int axis = 0; axis < 2; ++axis) {
                // A feather point without a curve of its own moves with its control point.
                int channel = channels[(std::size_t)axis];
                if (feather && (channels[(std::size_t)(2 + axis)] >= 0)) {
                    channel = channels[(std::size_t)(2 + axis)];
                }
                offset[axis] = valueOf(channel, frame, 0.);
            }
            points->push_back(shown.apply(FollowPoint(own.points[i].x + offset[0], own.points[i].y + offset[1])));
        }
    }

    bool hasKeys() const
    {
        return !_keys.empty();
    }

    // Takes the removed frames off the layer's curves, as they went from the copies.
    void apply() const
    {
        for (std::size_t i = 0; i < _channels.size(); ++i) {
            const Channel& channel = _channels[i];
            if (channel.removed.empty()) {
                continue;
            }
            const KnobDoublePtr& knob = _knobs[i];
            KnobIPtr deletable = knob;
            recordKnobEdit(deletable);
            knob->beginChanges();
            for (const std::pair<const int, KeyFrame>& removed : channel.removed) {
                if (!channel.emptied() || (removed.first != channel.emptiedBy)) {
                    deletable->deleteValueAtTime(eCurveChangeReasonInternal, removed.first, ViewSpec::all(), 0, false);
                }
            }
            if (channel.emptied()) {
                deletable->deleteValueAtTime(eCurveChangeReasonInternal, channel.emptiedBy, ViewSpec::all(), 0, true);
            }
            knob->endChanges();
        }
    }

private:
    struct Frame {
        FollowMatrix before;
        // Each point's position and tangents from its own keys, in control point then feather order.
        std::vector<FollowPoint> points;
        double translate[2] = { 0., 0. };
        double scale[2] = { 1., 1. };
        double rotate = 0.;
        double skewX = 0.;
        double skewY = 0.;
        double center[2] = { 0., 0. };
        bool skewOrderYX = false;
        double extraMatrix[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    };

    int addChannel(const KnobDoublePtr& knob)
    {
        Channel channel;
        channel.curve = std::make_shared<Curve>();
        const CurvePtr original = knob->getCurve(ViewIdx(0), 0);
        if (original) {
            channel.curve->clone(*original);
        }
        if (channel.curve->getKeyFramesCount() == 0) {
            channel.constant = knob->getValue(0);
        }
        _channels.push_back(channel);
        _knobs.push_back(knob);

        return (int)_channels.size() - 1;
    }

    double valueOf(int channel,
                   int frame,
                   double fallback) const
    {
        return (channel >= 0) ? _channels[(std::size_t)channel].valueAt(frame) : fallback;
    }

    double knobValue(const char* name,
                     int frame,
                     int dimension,
                     double fallback) const
    {
        const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_item->getKnobByName(name));

        return knob ? knob->getValueAtTime(frame, dimension) : fallback;
    }

    void addOwnPoint(const BezierCP& cp,
                     const BezierCP* leader,
                     int frame,
                     Frame* out) const
    {
        double offset[2] = { 0., 0. };
        for (int axis = 0; axis < 2; ++axis) {
            KnobValueOverridePtr driver = cp.getPositionOverride(false, axis);
            if (!driver && leader) {
                driver = leader->getPositionOverride(false, axis);
            }
            offset[axis] = additiveOffsetAt(driver, frame);
        }
        double x = 0.;
        double y = 0.;
        cp.getPositionAtTime(false, frame, ViewIdx(0), &x, &y);
        out->points.push_back(FollowPoint(x - offset[0], y - offset[1]));
        cp.getLeftBezierPointAtTime(false, frame, ViewIdx(0), &x, &y, false);
        out->points.push_back(FollowPoint(x - offset[0], y - offset[1]));
        cp.getRightBezierPointAtTime(false, frame, ViewIdx(0), &x, &y, false);
        out->points.push_back(FollowPoint(x - offset[0], y - offset[1]));
    }

    Frame frameAt(int frame) const
    {
        Frame out;
        if (_bezier) {
            const std::list<BezierCPPtr> controls = _bezier->getControlPoints_mt_safe();
            for (const BezierCPPtr& cp : controls) {
                addOwnPoint(*cp, nullptr, frame, &out);
            }
            if (_bezier->useFeatherPoints()) {
                const std::list<BezierCPPtr> feathers = _bezier->getFeatherPoints_mt_safe();
                std::list<BezierCPPtr>::const_iterator leader = controls.begin();
                for (const BezierCPPtr& cp : feathers) {
                    addOwnPoint(*cp, (leader != controls.end()) ? leader->get() : nullptr, frame, &out);
                    if (leader != controls.end()) {
                        ++leader;
                    }
                }
            }
        }
        const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_item->getKnobByName(kRotoDrawableItemTranslateParam));
        for (int i = 0; translate && (i < 2); ++i) {
            out.translate[i] = translate->getValueAtTime(frame, i) - additiveOffsetAt(translate->getValueOverride(i), frame);
        }
        KnobBoolPtr uniform = std::dynamic_pointer_cast<KnobBool>(_item->getKnobByName(kRotoDrawableItemScaleUniformParam));
        KnobChoicePtr skewOrder = std::dynamic_pointer_cast<KnobChoice>(_item->getKnobByName(kRotoDrawableItemSkewOrderParam));
        out.scale[0] = knobValue(kRotoDrawableItemScaleParam, frame, 0, 1.);
        out.scale[1] = (uniform && uniform->getValueAtTime(frame)) ? out.scale[0] : knobValue(kRotoDrawableItemScaleParam, frame, 1, 1.);
        out.rotate = knobValue(kRotoDrawableItemRotateParam, frame, 0, 0.);
        out.skewX = knobValue(kRotoDrawableItemSkewXParam, frame, 0, 0.);
        out.skewY = knobValue(kRotoDrawableItemSkewYParam, frame, 0, 0.);
        out.center[0] = knobValue(kRotoDrawableItemCenterParam, frame, 0, 0.);
        out.center[1] = knobValue(kRotoDrawableItemCenterParam, frame, 1, 0.);
        out.skewOrderYX = skewOrder && (skewOrder->getValueAtTime(frame) == 1);
        for (int i = 0; i < 9; ++i) {
            out.extraMatrix[i] = knobValue(kRotoDrawableItemExtraMatrixParam, frame, i, out.extraMatrix[i]);
        }
        Transform::Matrix3x3 total;
        _item->getTransformAtTime(frame, &total);
        Transform::Matrix3x3 local;
        _item->getLocalTransformAtTime(frame, &local);
        FollowMatrix inverseLocal;
        if (toFollowMatrix(local).inverted(&inverseLocal)) {
            out.before = toFollowMatrix(total) * inverseLocal;
        }

        return out;
    }

    FollowMatrix localAt(int frame) const
    {
        const Frame& own = _frames.at(frame);
        Transform::Matrix3x3 local = Transform::matTransformCanonical(own.translate[0] + valueOf(_translate[0], frame, 0.),
                                                                      own.translate[1] + valueOf(_translate[1], frame, 0.),
                                                                      own.scale[0],
                                                                      own.scale[1],
                                                                      own.skewX,
                                                                      own.skewY,
                                                                      own.skewOrderYX,
                                                                      Transform::toRadians(own.rotate),
                                                                      own.center[0],
                                                                      own.center[1]);
        double m[9];
        for (int i = 0; i < 9; ++i) {
            m[i] = _hasMatrix ? valueOf(_matrix[i], frame, own.extraMatrix[i]) : own.extraMatrix[i];
        }
        Transform::Matrix3x3 extra;
        extra.a = m[0];
        extra.b = m[1];
        extra.c = m[2];
        extra.d = m[3];
        extra.e = m[4];
        extra.f = m[5];
        extra.g = m[6];
        extra.h = m[7];
        extra.i = m[8];

        return toFollowMatrix(Transform::matMul(local, extra));
    }

    RotoDrawableItemPtr _item;
    BezierPtr _bezier;
    std::vector<Channel> _channels;
    std::vector<KnobDoublePtr> _knobs;
    // Per control point, the channels of its x and y, then of its feather's x and y; -1 for none.
    std::vector<std::array<int, 4>> _pointChannels;
    int _translate[2];
    int _matrix[9];
    bool _hasMatrix = false;
    std::vector<FollowPoint> _corners;
    std::map<int, Frame> _frames;
    std::set<int> _keys;
};
}

std::vector<RotoReducedItem>
reduceRotoKeyframes(const RotoCurveContextPtr& context,
                    const std::list<RotoDrawableItemPtr>& items,
                    int first,
                    int last,
                    double tolerance,
                    UndoCommandPtr* undo)
{
    return reduceRotoKeyframes(context, items, first, last, tolerance, RotoReduceTarget::eShapeKeys, undo);
}

std::vector<RotoReducedItem>
reduceRotoKeyframes(const RotoCurveContextPtr& context,
                    const std::list<RotoDrawableItemPtr>& items,
                    int first,
                    int last,
                    double tolerance,
                    RotoReduceTarget target,
                    UndoCommandPtr* undo)
{
    std::vector<RotoReducedItem> reduced;
    if (!context || (first > last)) {
        return reduced;
    }

    struct Motion {
        RotoDrawableItemPtr item;
        std::unique_ptr<ShapeMotion> shape;
        std::unique_ptr<LayerMotion> layer;

        VectorFollowKeyedMotion& keyed() const
        {
            return shape ? static_cast<VectorFollowKeyedMotion&>(*shape) : static_cast<VectorFollowKeyedMotion&>(*layer);
        }
    };
    std::vector<Motion> motions;
    for (const RotoDrawableItemPtr& item : items) {
        if (!item) {
            continue;
        }
        Motion motion;
        motion.item = item;
        if ((target == RotoReduceTarget::eFollowLayer) && VectorFollowLayer::hasCurves(item)) {
            motion.layer.reset(new LayerMotion(item));
            if (!motion.layer->hasKeys()) {
                continue;
            }
        } else {
            motion.shape.reset(new ShapeMotion(item, context->fitKeysOwnTransform(*item)));
            if (!motion.shape->hasKeys()) {
                continue;
            }
        }
        motions.push_back(std::move(motion));
    }

    const std::function<bool()> never = []() {
        return false;
    };
    std::vector<std::pair<std::size_t, std::set<int>>> removals;
    for (std::size_t i = 0; i < motions.size(); ++i) {
        std::set<int> removable;
        for (int frame : motions[i].keyed().keys()) {
            if ((frame >= first) && (frame <= last)) {
                removable.insert(frame);
            }
        }
        if (removable.empty()) {
            continue;
        }
        const std::set<int> removed = reduceVectorFollowKeys(motions[i].keyed(), removable, tolerance, never);
        if (!removed.empty()) {
            removals.push_back(std::make_pair(i, removed));
        }
    }
    if (removals.empty()) {
        return reduced;
    }

    std::list<RotoDrawableItemPtr> changed;
    for (const std::pair<std::size_t, std::set<int>>& removal : removals) {
        changed.push_back(motions[removal.first].item);
    }
    std::shared_ptr<FollowVectorsUndoCommand> command = std::make_shared<FollowVectorsUndoCommand>(context, changed, false);
    command->setText(kRotoReduceKeyframesActionName);
    {
        RotoCurveContext::TransformTieSuspension untied(context);
        // The layer's curves are knobs of its nodes, recorded into the command as they are edited.
        FollowVectorsUndoCommand::EditScope recording(command.get());
        for (const std::pair<std::size_t, std::set<int>>& removal : removals) {
            const Motion& motion = motions[removal.first];
            if (motion.shape) {
                motion.shape->apply(removal.second);
            } else {
                motion.layer->apply();
            }
            RotoReducedItem item;
            item.item = motion.item;
            item.removed = removal.second;
            reduced.push_back(item);
        }
    }
    command->captureResult();
    if (undo) {
        *undo = command;
    } else {
        context->getNode()->pushUndoCommand(command);
    }
    context->refreshTrackLinkListeners();
    context->emitRefreshViewerOverlays();
    context->evaluateChange();

    return reduced;
}

NATRON_NAMESPACE_EXIT
