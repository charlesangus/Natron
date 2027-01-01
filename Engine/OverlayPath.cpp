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

#include "OverlayPath.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

namespace {

// Below this the matrix cannot be inverted in double precision.
const double kSingularDeterminant = 1e-24;

// A scale no larger than the smallest one a transform applies is a collapsed axis: a Transform
// scale of 0 is applied as TransformMath::kScaleMin, which inverts to a huge but finite scale.
const double kCollapsedScale = TransformMath::kScaleMin * (1. + 1e-6);

const int kMaxRetimeIterations = 8;
const double kRetimeTolerance = 1e-6;

// One edge of a path: node reads the next node of the path through input inputNb.
struct PathStep {
    EffectInstance* node;
    int inputNb;
};

// One leg of a path as a point crosses it, at the time its node is evaluated at.
struct PathLeg {
    EffectInstance* node;
    int inputNb;
    OverlayPointMap::Direction direction;
    double time;
};

class OverlayPathResolver {
public:
    explicit OverlayPathResolver(ViewIdx view)
        : _view(view)
    {
    }

    // The connected inputs of node: its main input first, then non-optional before optional,
    // each from last to first. A node disabled at time has the input it passes through as main.
    static std::vector<int> orderedInputs(EffectInstance* node,
                                          double time)
    {
        std::vector<int> nonOptional;
        std::vector<int> optional;
        const NodePtr owner = node->getNode();
        const int mainInput = !owner ? -1 : (owner->isNodeDisabled(time) ? owner->getDisabledInput() : owner->getPreferredInput());
        if ((mainInput >= 0) && node->getInput(mainInput)) {
            nonOptional.push_back(mainInput);
        }
        for (int i = node->getNInputs() - 1; i >= 0; --i) {
            if ((i == mainInput) || !node->getInput(i)) {
                continue;
            }
            if (node->isInputOptional(i)) {
                optional.push_back(i);
            } else {
                nonOptional.push_back(i);
            }
        }
        nonOptional.insert(nonOptional.end(), optional.begin(), optional.end());

        return nonOptional;
    }

    // The first frame node reads from input inputNb at time; found is false when it reads none.
    // single is whether that is one frame rather than a range.
    double neededFrame(EffectInstance* node,
                       int inputNb,
                       double time,
                       bool* found,
                       bool* single) const
    {
        *found = false;
        *single = false;
        const FramesNeededMap needed = node->getFramesNeeded_public(node->getHash(), time, _view, 0);
        const FramesNeededMap::const_iterator input = needed.find(inputNb);
        if ((input == needed.end()) || input->second.empty()) {
            return time;
        }
        FrameRangesMap::const_iterator ranges = input->second.find(_view);
        if (ranges == input->second.end()) {
            ranges = input->second.begin();
        }
        if (ranges->second.empty()) {
            return time;
        }
        *found = true;
        *single = (ranges->second.size() == 1) && (ranges->second.front().min == ranges->second.front().max);

        return ranges->second.front().min;
    }

    // Whether node reads the single frame held from inputNb whatever its own time around time.
    bool isHold(EffectInstance* node,
                int inputNb,
                double time,
                double held) const
    {
        for (double probe : { time + 1., time - 1. }) {
            bool found = false;
            bool single = false;
            const double frame = neededFrame(node, inputNb, probe, &found, &single);
            if (!found || !single || (frame != held)) {
                return false;
            }
        }

        return true;
    }

    // The frame of input inputNb that node shows at time. held is set when node is a hold.
    double forwardTime(EffectInstance* node,
                       int inputNb,
                       double time,
                       bool* held) const
    {
        if (node->getNode()->isNodeDisabled(time)) {
            return time;
        }
        bool found = false;
        bool single = false;
        const double frame = neededFrame(node, inputNb, time, &found, &single);
        if (!found) {
            return time;
        }
        // On the held frame itself the hold maps nothing, yet it still sets the time: at every
        // other viewer frame the overlay stays where it is here.
        if (single && isHold(node, inputNb, time, frame)) {
            *held = true;
        }

        return frame;
    }

    // The frame of node that shows inputTime of input inputNb.
    double inverseTime(EffectInstance* node,
                       int inputNb,
                       double inputTime) const
    {
        if (node->getNode()->isNodeDisabled(inputTime)) {
            return inputTime;
        }
        bool found = false;
        bool single = false;
        const double frame = neededFrame(node, inputNb, inputTime, &found, &single);
        if (!found || (frame == inputTime)) {
            return inputTime;
        }
        if (single && isHold(node, inputNb, inputTime, frame)) {
            // Every frame of node shows the held one, so none is closer than the one asked for.
            return inputTime;
        }

        // Newton steps on the retime curve, its slope probed one frame on: exact at once for an
        // offset or a constant speed.
        double time = inputTime + (inputTime - frame);
        for (int iteration = 0; iteration < kMaxRetimeIterations; ++iteration) {
            const double at = neededFrame(node, inputNb, time, &found, &single);
            if (!found || (std::fabs(at - inputTime) < kRetimeTolerance)) {
                break;
            }
            const double next = neededFrame(node, inputNb, time + 1., &found, &single);
            const double slope = next - at;
            if (!found || (slope == 0.)) {
                break;
            }
            time += (inputTime - at) / slope;
        }
        const double rounded = std::round(time);
        if (std::fabs(rounded - time) < kRetimeTolerance) {
            time = rounded;
        }

        return time;
    }

    // The canonical transform node applies to input inputNb at time, identity when it applies none
    // or applies it to another input.
    Transform::Matrix3x3 edgeMatrix(EffectInstance* node,
                                    int inputNb,
                                    double time,
                                    StatusEnum* status,
                                    EffectInstancePtr* transformedInput = NULL) const
    {
        *status = eStatusReplyDefault;
        if (node->getNode()->isNodeDisabled(time)) {
            return Transform::Matrix3x3();
        }
        EffectInstancePtr input;
        Transform::Matrix3x3 mat;
        if (transformedInput) {
            *transformedInput = EffectInstancePtr();
        }
        // Draft mode, so a motion-blurred transform still reports its matrix.
        *status = node->getOverlayTransform_public(time, RenderScale::identity, true, _view, &input, &mat);
        if (*status != eStatusOK) {
            return Transform::Matrix3x3();
        }
        if (!input || ((inputNb >= 0) && (input != node->getInput(inputNb)))) {
            *status = eStatusReplyDefault;

            return Transform::Matrix3x3();
        }
        if (transformedInput) {
            *transformedInput = input;
        }
        const NodeMetadataConstPtr metadata = input->getMetadata(time, _view);
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;

        // getOverlayTransform answers in pixel coordinates.
        mat = Transform::matMul(Transform::matPixelToCanonical(par, 1, 1, false), mat);

        return Transform::matMul(mat, Transform::matCanonicalToPixel(par, 1, 1, false));
    }

    static int inputIndexOf(EffectInstance* node,
                            const EffectInstancePtr& input)
    {
        for (int i = 0; i < node->getNInputs(); ++i) {
            if (node->getInput(i) == input) {
                return i;
            }
        }

        return -1;
    }

    // Depth-first from current down to target, following a transform's own input and otherwise
    // every input in preference order. legs gets the path's legs, the one next to target first;
    // held is set when a hold is among them.
    bool forwardWalk(EffectInstance* current,
                     EffectInstance* target,
                     double time,
                     Transform::Matrix3x3* matrix,
                     double* targetTime,
                     bool* held,
                     std::set<EffectInstance*>* explored,
                     std::vector<PathLeg>* legs) const
    {
        if (current == target) {
            *matrix = Transform::Matrix3x3();
            *targetTime = time;

            return true;
        }
        if (!explored->insert(current).second) {
            return false;
        }

        StatusEnum status = eStatusReplyDefault;
        EffectInstancePtr transformedInput;
        const Transform::Matrix3x3 local = edgeMatrix(current, -1, time, &status, &transformedInput);
        if (status == eStatusFailed) {
            return false;
        }
        std::vector<int> inputs;
        if (status == eStatusOK) {
            const int inputNb = inputIndexOf(current, transformedInput);
            if (inputNb >= 0) {
                inputs.push_back(inputNb);
            }
        } else {
            inputs = orderedInputs(current, time);
        }

        for (int inputNb : inputs) {
            bool legHeld = false;
            const double inputTime = forwardTime(current, inputNb, time, &legHeld);
            Transform::Matrix3x3 below;
            if (forwardWalk(current->getInput(inputNb).get(), target, inputTime, &below, targetTime, &legHeld, explored, legs)) {
                *matrix = Transform::matMul(local, below);
                legs->push_back(PathLeg { current, inputNb, OverlayPointMap::eDirectionForward, time });
                *held = *held || legHeld;

                return true;
            }
        }

        return false;
    }

    // Depth-first over inputs in preference order from node; steps gets the path to the first
    // node accept takes, node first. A node explored once is not explored again: nothing it reads
    // was taken then, nor will be.
    template <class Accept>
    static bool searchInputs(EffectInstance* node,
                             double time,
                             const Accept& accept,
                             std::vector<PathStep>* steps,
                             std::set<EffectInstance*>* explored)
    {
        if (accept(node)) {
            return true;
        }
        if (!explored->insert(node).second) {
            return false;
        }
        for (int inputNb : orderedInputs(node, time)) {
            steps->push_back(PathStep { node, inputNb });
            if (searchInputs(node->getInput(inputNb).get(), time, accept, steps, explored)) {
                return true;
            }
            steps->pop_back();
        }

        return false;
    }

    // Every node root reads, root included.
    static void collectAncestors(EffectInstance* root,
                                 double time,
                                 std::set<EffectInstance*>* ancestors)
    {
        std::vector<EffectInstance*> stack(1, root);
        while (!stack.empty()) {
            EffectInstance* node = stack.back();
            stack.pop_back();
            if (!ancestors->insert(node).second) {
                continue;
            }
            for (int inputNb : orderedInputs(node, time)) {
                stack.push_back(node->getInput(inputNb).get());
            }
        }
    }

    // The preference-order path from root to target, root first; false when root does not read it.
    static bool pathTo(EffectInstance* root,
                       EffectInstance* target,
                       double time,
                       std::vector<PathStep>* steps)
    {
        std::set<EffectInstance*> explored;

        return searchInputs(root, time, [target](EffectInstance* node) { return node == target; }, steps, &explored);
    }

    // Composes steps forward from the time the first of them is shown at. legs gets their legs,
    // the last step's first, as a point crosses them on its way to the first step's output; held
    // is set when a hold is among the steps.
    Transform::Matrix3x3 composeForward(const std::vector<PathStep>& steps,
                                        double time,
                                        double* endTime,
                                        bool* visible,
                                        bool* held,
                                        std::vector<PathLeg>* legs) const
    {
        Transform::Matrix3x3 matrix;
        const std::size_t firstLeg = legs->size();
        for (const PathStep& step : steps) {
            legs->push_back(PathLeg { step.node, step.inputNb, OverlayPointMap::eDirectionForward, time });
            StatusEnum status = eStatusReplyDefault;
            matrix = Transform::matMul(matrix, edgeMatrix(step.node, step.inputNb, time, &status));
            if (status == eStatusFailed) {
                *visible = false;
            }
            time = forwardTime(step.node, step.inputNb, time, held);
        }
        std::reverse(legs->begin() + firstLeg, legs->end());
        *endTime = time;

        return matrix;
    }

    // Composes steps forward, their times found back from the time the last one reads. The first
    // step is the overlay node's own edge: only its retime counts, as its overlay is drawn in the
    // space of its input. legs gets the other steps' legs inverted, the second step's first, as a
    // point crosses them on its way from the overlay down to the last step's input.
    Transform::Matrix3x3 composeBackward(const std::vector<PathStep>& steps,
                                         double endTime,
                                         double* startTime,
                                         bool* visible,
                                         std::vector<PathLeg>* legs) const
    {
        Transform::Matrix3x3 matrix;
        const std::size_t firstLeg = legs->size();
        double time = endTime;
        for (std::vector<PathStep>::const_reverse_iterator step = steps.rbegin(); step != steps.rend(); ++step) {
            time = inverseTime(step->node, step->inputNb, time);
            if (step + 1 == steps.rend()) {
                break;
            }
            legs->push_back(PathLeg { step->node, step->inputNb, OverlayPointMap::eDirectionInverse, time });
            StatusEnum status = eStatusReplyDefault;
            matrix = Transform::matMul(edgeMatrix(step->node, step->inputNb, time, &status), matrix);
            if (status == eStatusFailed) {
                *visible = false;
            }
        }
        std::reverse(legs->begin() + firstLeg, legs->end());
        *startTime = time;

        return matrix;
    }

private:
    ViewIdx _view;
};

// The nodes a viewer displays: its active A input, then its B input while it wipes or compares.
// Any other node displays itself.
std::vector<EffectInstance*>
displayedNodes(EffectInstance* viewed)
{
    std::vector<EffectInstance*> nodes;
    ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(viewed);
    if (!viewer) {
        if (viewed) {
            nodes.push_back(viewed);
        }

        return nodes;
    }
    int a = -1;
    int b = -1;
    viewer->getActiveInputs(a, b);
    const OpenGLViewerI* ui = viewer->getUiContext();
    const bool compare = ui && (ui->getCompositingOperator() != eViewerCompositingOperatorNone);
    for (int inputNb : { a, compare ? b : -1 }) {
        if ((inputNb < 0) || (inputNb >= viewed->getNInputs())) {
            continue;
        }
        EffectInstance* input = viewed->getInput(inputNb).get();
        if (input && (std::find(nodes.begin(), nodes.end(), input) == nodes.end())) {
            nodes.push_back(input);
        }
    }

    return nodes;
}

// Whether m collapses the plane onto a line or a point: singular, or its derivative at the
// origin has a singular value no larger than kCollapsedScale.
bool
collapsesPlane(const Transform::Matrix3x3& m)
{
    const double det = Transform::matDeterminant(m);
    if (!std::isfinite(det) || (std::fabs(det) < kSingularDeterminant)) {
        return true;
    }
    if (m.i == 0.) {
        return false;
    }
    const double w2 = m.i * m.i;
    const double a = (m.a * m.i - m.c * m.g) / w2;
    const double b = (m.b * m.i - m.c * m.h) / w2;
    const double d = (m.d * m.i - m.f * m.g) / w2;
    const double e = (m.e * m.i - m.f * m.h) / w2;
    const double jacobianDet = std::fabs(a * e - b * d);
    const double sumSquares = a * a + b * b + d * d + e * e;
    const double largest = std::sqrt((sumSquares + std::sqrt(std::max(0., sumSquares * sumSquares - 4. * jacobianDet * jacobianDet))) / 2.);
    if (!std::isfinite(largest) || !(largest > 0.)) {
        return true;
    }

    return (jacobianDet / largest) <= kCollapsedScale;
}

// The legs as a chain when one of them is non-linear, and otherwise empty, as the matrix then
// holds the whole path.
OverlayPointMap::OverlayMapChain
chainOf(const std::vector<PathLeg>& legs,
        ViewIdx view)
{
    OverlayPointMap::OverlayMapChain chain;
    bool nonLinear = false;

    for (const PathLeg& leg : legs) {
        const OverlayPointMap::Kind kind = leg.node->overlayMapKind_public(leg.time, view);
        if (kind == OverlayPointMap::eKindNone) {
            continue;
        }
        nonLinear = nonLinear || (kind == OverlayPointMap::eKindNonLinear);
        chain.append(leg.node->shared_from_this(), leg.inputNb, leg.direction, leg.time);
    }

    return nonLinear ? chain : OverlayPointMap::OverlayMapChain();
}

// The matrix and, where a leg is non-linear, the chain of legs [first, last), as a point crosses
// them.
void
composeLegs(const OverlayPathResolver& resolver,
            const std::vector<PathLeg>& legs,
            std::size_t first,
            std::size_t last,
            ViewIdx view,
            Transform::Matrix3x3* matrix,
            OverlayPointMap::OverlayMapChain* chain)
{
    *matrix = Transform::Matrix3x3();
    for (std::size_t i = first; i < last; ++i) {
        StatusEnum status = eStatusReplyDefault;
        *matrix = Transform::matMul(resolver.edgeMatrix(legs[i].node, legs[i].inputNb, legs[i].time, &status), *matrix);
    }
    *chain = chainOf(std::vector<PathLeg>(legs.begin() + first, legs.begin() + last), view);
}

// The scene a downstream path crosses, from its legs as a point crosses them; null when it crosses
// none, or leaves the scene other than through a USDRender, or enters another scene after it.
OverlaySurfaceRouteConstPtr
surfaceRouteOf(const OverlayPathResolver& resolver,
               EffectInstance* viewed,
               const std::vector<PathLeg>& legs,
               ViewIdx view)
{
    std::size_t consumer = legs.size();
    for (std::size_t i = 0; i < legs.size(); ++i) {
        const EffectInstancePtr input = legs[i].node->getInput(legs[i].inputNb);
        if (input && !input->producesSceneData() && legs[i].node->producesSceneData()) {
            consumer = i;
            break;
        }
    }
    if (consumer == legs.size()) {
        return OverlaySurfaceRouteConstPtr();
    }
    std::size_t render = legs.size();
    for (std::size_t i = consumer + 1; i < legs.size(); ++i) {
        if (!legs[i].node->producesSceneData()) {
            render = i;
            break;
        }
    }
    std::shared_ptr<OverlaySurfaceRoute> route = std::make_shared<OverlaySurfaceRoute>();
    route->consumer = legs[consumer].node->shared_from_this();
    route->inputNb = legs[consumer].inputNb;
    route->consumerTime = legs[consumer].time;
    composeLegs(resolver, legs, 0, consumer, view, &route->beforeMatrix, &route->before);
    if (render == legs.size()) {
        if (!viewed->producesSceneData()) {
            return OverlaySurfaceRouteConstPtr();
        }
        route->scene = viewed->shared_from_this();
        route->sceneTime = legs.back().time;

        return route;
    }
    if (!dynamic_cast<USDRender*>(legs[render].node)) {
        return OverlaySurfaceRouteConstPtr();
    }
    for (std::size_t i = render + 1; i < legs.size(); ++i) {
        if (legs[i].node->producesSceneData()) {
            return OverlaySurfaceRouteConstPtr();
        }
    }
    const EffectInstancePtr scene = legs[render].node->getInput(legs[render].inputNb);
    if (!scene) {
        return OverlaySurfaceRouteConstPtr();
    }
    route->scene = scene;
    route->sceneTime = legs[render].time;
    route->render = legs[render].node->shared_from_this();
    route->renderTime = legs[render].time;
    composeLegs(resolver, legs, render + 1, legs.size(), view, &route->afterMatrix, &route->after);

    return route;
} // surfaceRouteOf

// The node whose overlay space a Group's overlay is drawn in: its output node's input.
NodePtr
resolvedOverlayNode(const NodePtr& overlayNode)
{
    NodePtr target = overlayNode;
    while (target) {
        NodeGroup* group = target->isPassThroughGroup();
        if (!group) {
            break;
        }
        target = group->getOutputNodeInput(false);
    }

    return target;
}

// A retime between a hold and the overlay can hold it at a fractional frame, where an edit would
// key between frames; that one keeps the retime lock.
static bool
editableHold(bool held,
             double time)
{
    return held && (time == std::floor(time));
}

OverlayPathResult
resolveResolvedOverlayPath(EffectInstance* viewed,
                           EffectInstance* targetEffect,
                           double time,
                           ViewIdx view,
                           bool mapSiblings)
{
    OverlayPathResult result;
    result.time = time;
    if (!viewed || !targetEffect) {
        return result;
    }

    OverlayPathResolver resolver(view);

    {
        std::set<EffectInstance*> explored;
        Transform::Matrix3x3 matrix;
        double targetTime = time;
        bool held = false;
        std::vector<PathLeg> legs;
        if (resolver.forwardWalk(viewed, targetEffect, time, &matrix, &targetTime, &held, &explored, &legs)) {
            result.relation = OverlayPathRelation::eDownstream;
            result.matrix = matrix;
            result.chain = chainOf(legs, view);
            result.time = targetTime;
            result.held = editableHold(held, targetTime);
            result.surface = surfaceRouteOf(resolver, viewed, legs, view);

            return result;
        }
    }

    std::set<EffectInstance*> viewedAncestors;
    OverlayPathResolver::collectAncestors(viewed, time, &viewedAncestors);

    std::vector<PathStep> fromOverlay;
    std::vector<PathStep> fromViewed;
    if (viewedAncestors.count(targetEffect)) {
        // Reached only through an input a transform does not move, such as a mask, or across a
        // leg whose transform failed, which the composition hides.
        result.relation = OverlayPathRelation::eDownstream;
        OverlayPathResolver::pathTo(viewed, targetEffect, time, &fromViewed);
        bool visible = true;
        bool held = false;
        double targetTime = time;
        std::vector<PathLeg> legs;
        result.matrix = resolver.composeForward(fromViewed, time, &targetTime, &visible, &held, &legs);
        result.chain = chainOf(legs, view);
        result.time = targetTime;
        result.visible = visible;
        result.held = editableHold(held, targetTime);
        result.surface = surfaceRouteOf(resolver, viewed, legs, view);

        return result;
    }

    EffectInstance* ancestor = NULL;
    {
        std::set<EffectInstance*> explored;
        const auto isViewed = [viewed, targetEffect, &ancestor](EffectInstance* node) {
            if ((node == targetEffect) || (node != viewed)) {
                return false;
            }
            ancestor = node;

            return true;
        };
        if (OverlayPathResolver::searchInputs(targetEffect, time, isViewed, &fromOverlay, &explored)) {
            result.relation = OverlayPathRelation::eUpstream;
        }
    }
    if (!ancestor) {
        fromOverlay.clear();
        std::set<EffectInstance*> explored;
        const auto isShared = [targetEffect, &viewedAncestors, &ancestor](EffectInstance* node) {
            if ((node == targetEffect) || !viewedAncestors.count(node)) {
                return false;
            }
            ancestor = node;

            return true;
        };
        if (!OverlayPathResolver::searchInputs(targetEffect, time, isShared, &fromOverlay, &explored)) {
            return result;
        }
        result.relation = OverlayPathRelation::eSibling;
        if (!mapSiblings) {
            return result;
        }
    }
    OverlayPathResolver::pathTo(viewed, ancestor, time, &fromViewed);

    bool visible = true;
    // A hold the viewer reads the shared ancestor through does not hold this overlay: the render
    // never reads its branch, so it keeps the retime lock.
    bool viewerSideHeld = false;
    double ancestorTime = time;
    std::vector<PathLeg> toViewedLegs;
    const Transform::Matrix3x3 toViewed = resolver.composeForward(fromViewed, time, &ancestorTime, &visible, &viewerSideHeld, &toViewedLegs);
    double overlayTime = ancestorTime;
    std::vector<PathLeg> legs;
    const Transform::Matrix3x3 fromAncestor = resolver.composeBackward(fromOverlay, ancestorTime, &overlayTime, &visible, &legs);
    legs.insert(legs.end(), toViewedLegs.begin(), toViewedLegs.end());

    if (collapsesPlane(fromAncestor)) {
        result.matrix = Transform::Matrix3x3();
        result.time = overlayTime;
        result.visible = false;

        return result;
    }
    result.matrix = Transform::matMul(toViewed, Transform::matInverse(fromAncestor, Transform::matDeterminant(fromAncestor)));
    result.chain = chainOf(legs, view);
    result.time = overlayTime;
    result.visible = visible;

    return result;
} // resolveResolvedOverlayPath

// The closest relation over the displayed nodes, the earlier node on a tie.
OverlayPathResult
resolveDisplayedOverlayPath(const std::vector<EffectInstance*>& displayed,
                            EffectInstance* targetEffect,
                            double time,
                            ViewIdx view,
                            bool mapSiblings)
{
    OverlayPathResult best;
    best.time = time;
    bool found = false;
    for (EffectInstance* node : displayed) {
        const OverlayPathResult result = resolveResolvedOverlayPath(node, targetEffect, time, view, mapSiblings);
        if (!found || (result.relation < best.relation)) {
            best = result;
            found = true;
        }
    }

    return best;
}

} // anonymous namespace

OverlayPathResult
resolveOverlayPath(EffectInstance* viewed,
                   const NodePtr& overlayNode,
                   double time,
                   ViewIdx view,
                   bool mapSiblings)
{
    const NodePtr target = resolvedOverlayNode(overlayNode);

    return resolveDisplayedOverlayPath(displayedNodes(viewed), target ? target->getEffectInstance().get() : NULL, time, view, mapSiblings);
}

OverlayPathResult
OverlayPathCache::resolve(EffectInstance* viewed,
                          const NodePtr& overlayNode,
                          double time,
                          ViewIdx view,
                          bool mapSiblings)
{
    const NodePtr target = resolvedOverlayNode(overlayNode);
    const NodePtr viewedNode = viewed ? viewed->getNode() : NodePtr();
    const std::vector<EffectInstance*> displayed = displayedNodes(viewed);
    if (!overlayNode || !target || !viewedNode) {
        return resolveDisplayedOverlayPath(displayed, target ? target->getEffectInstance().get() : NULL, time, view, mapSiblings);
    }
    // Applying queued marks walks every node downstream of them, which waits on whatever locks a
    // render holds on those nodes, so this runs on the paint path without it. Until they are
    // applied the counts cannot tell an edit happened, so the path is resolved afresh and not kept.
    if (Node::hasQueuedHashMarks()) {
        return resolveDisplayedOverlayPath(displayed, target->getEffectInstance().get(), time, view, mapSiblings);
    }
    // Read before resolving, so an edit made while resolving leaves the entry stale.
    const U64 viewedMarks = viewedNode->getHashMarkCountWithoutFlush();
    const U64 resolvedMarks = target->getHashMarkCountWithoutFlush();

    std::map<const Node*, Entry>::iterator it = _entries.find(overlayNode.get());
    if ((it != _entries.end()) && (it->second.overlayNode.lock() == overlayNode) && (it->second.resolvedNode.lock() == target) && (it->second.viewed == viewed) && (it->second.displayed == displayed) && (it->second.viewedMarks == viewedMarks) && (it->second.resolvedMarks == resolvedMarks) && (it->second.time == time) && (it->second.view == view) && (it->second.mapSiblings == mapSiblings)) {
        return it->second.result;
    }

    const OverlayPathResult result = resolveDisplayedOverlayPath(displayed, target->getEffectInstance().get(), time, view, mapSiblings);
    if (it == _entries.end()) {
        for (std::map<const Node*, Entry>::iterator entry = _entries.begin(); entry != _entries.end();) {
            if (entry->second.overlayNode.expired()) {
                entry = _entries.erase(entry);
            } else {
                ++entry;
            }
        }
        it = _entries.insert(std::make_pair(overlayNode.get(), Entry())).first;
    }
    Entry& entry = it->second;
    entry.overlayNode = overlayNode;
    entry.resolvedNode = target;
    entry.viewed = viewed;
    entry.displayed = displayed;
    entry.viewedMarks = viewedMarks;
    entry.resolvedMarks = resolvedMarks;
    entry.time = time;
    entry.view = view;
    entry.mapSiblings = mapSiblings;
    entry.result = result;

    return result;
} // OverlayPathCache::resolve

void
OverlayPathCache::clear()
{
    _entries.clear();
}

bool
mapToOverlaySpace(const OverlayPathResult& result,
                  double x,
                  double y,
                  bool keepBehind,
                  double* overlayX,
                  double* overlayY)
{
    if (result.matrix.isIdentity()) {
        *overlayX = x;
        *overlayY = y;

        return true;
    }
    const double det = Transform::matDeterminant(result.matrix);
    if (!std::isfinite(det) || (std::fabs(det) < kSingularDeterminant)) {
        return false;
    }
    Transform::Point3D p(x, y, 1.);
    p = Transform::matApply(Transform::matInverse(result.matrix, det), p);
    if (p.z < 0.) {
        if (!keepBehind) {
            return false;
        }
        p.z = -p.z;
    }
    if (p.z == 0.) {
        return false;
    }
    *overlayX = p.x / p.z;
    *overlayY = p.y / p.z;

    return true;
}

NATRON_NAMESPACE_EXIT
