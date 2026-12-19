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

#include "LoopEnd.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QThread>

#include <SequenceParsing.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopFrameBake.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/PyRFV.h"
#include "Engine/TLSHolder.h"
#include "Global/PythonUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kLoopVariables[] = { "iteration", "count", "t", "frame" };

constexpr MapKnobHints kMapLevelKnobHints = {
    .response = QT_TRANSLATE_NOOP("Natron::EffectInstance", "How Map values between 0 and 1, after Map Gamma, pick the iterations Map Blend "
                                                            "blends, from the first at 0 to the last at 1."),
    .responseLinear = QT_TRANSLATE_NOOP("Natron::EffectInstance", "The level follows the Map value in proportion."),
    .responseSmooth = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Smoothstep, 3m^2 - 2m^3: the levels crowd towards the first and last iterations."),
    .gamma = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Raises the Map, clamped to [0,1], to the power 1/gamma, as the Gamma node does: "
                                                         "above 1 the levels lean towards the last iteration, below 1 towards the first. "
                                                         "0 and 1 stay put."),
};

// Within kLoopEndFrameSnap of a step, the range ends on a sample, which division rounding would
// otherwise drop.
double
frameSamples(double before,
             double after,
             double frameStep)
{
    return std::floor((before + after) / frameStep + kLoopEndFrameSnap) + 1.;
}

std::atomic<int> liveLoopEnds(0);

// Moves with every change of the graph the pairing walks read; 0 is never current.
std::atomic<U64> loopGraphGeneration(1);

// Every LoopEnd alive, under liveLoopEndsMutex(). Never destroyed: a LoopEnd may outlive statics.
QMutex&
liveLoopEndsMutex()
{
    static QMutex* mutex = new QMutex();

    return *mutex;
}

std::vector<LoopEnd*>&
liveLoopEndList()
{
    static std::vector<LoopEnd*>* list = new std::vector<LoopEnd*>();

    return *list;
}

std::vector<NodePtr>
lockAll(const std::vector<NodeWPtr>& weak,
        bool* expired)
{
    std::vector<NodePtr> nodes;

    nodes.reserve(weak.size());
    for (const NodeWPtr& each : weak) {
        NodePtr node = each.lock();
        if (!node) {
            *expired = true;

            return std::vector<NodePtr>();
        }
        nodes.push_back(std::move(node));
    }

    return nodes;
}

typedef std::pair<Node*, int> WalkStep;

// The walks count the loops they enter: a LoopEnd met going up (a LoopBegin going down) opens a
// nested loop, whose own boundary closes it, so only a boundary met at depth 0 pairs.
void
collectPairedBegins(const NodePtr& from,
                    std::set<Node*>* found)
{
    std::set<WalkStep> visited;
    std::vector<std::pair<NodePtr, int>> pending;

    pending.push_back(std::make_pair(from, 0));
    while (!pending.empty()) {
        const NodePtr node = pending.back().first;
        int depth = pending.back().second;
        pending.pop_back();
        if (!node || !visited.insert(WalkStep(node.get(), depth)).second) {
            continue;
        }
        bool nestedEnd = false;
        if (LoopBegin::isLoopBegin(node)) {
            if (depth == 0) {
                found->insert(node.get());
                continue;
            }
            --depth;
        } else if (LoopEnd::isLoopEnd(node)) {
            nestedEnd = true;
        }
        // Only a nested LoopEnd's Source is its body: its Map is read where the LoopEnd is.
        for (int i = 0, n = node->getNInputs(); i < n; ++i) {
            NodePtr input = node->getInput(i);
            if (input) {
                pending.push_back(std::make_pair(input, (nestedEnd && (i == kLoopEndInputSource)) ? depth + 1 : depth));
            }
        }
    }
}

// Whether from reaches end only through inputs other than its Source. from is the node getInput()
// resolves the edge to, so the walk must carry it across group redirections.
bool
reachesOnlyAside(const NodePtr& end,
                 const NodePtr& from)
{
    if (!from || (end->getInput(kLoopEndInputSource) == from)) {
        return false;
    }
    for (int i = 0, n = end->getNInputs(); i < n; ++i) {
        if ((i != kLoopEndInputSource) && (end->getInput(i) == from)) {
            return true;
        }
    }

    return false;
}

// getInput() resolves through groups, their GroupInputs and GroupOutputs to the node feeding
// them, so the edges leaving those nodes are named by the node that entered them.
bool
passesThrough(const NodePtr& node)
{
    const EffectInstance* effect = node->getEffectInstance().get();

    return node->isPassThroughGroup() || dynamic_cast<const GroupOutput*>(effect) || dynamic_cast<const GroupInput*>(effect);
}

void
collectPairedEnds(const NodePtr& begin,
                  std::set<Node*>* found)
{
    struct Pending {
        NodePtr node;
        int depth;
        NodePtr from;
    };
    // A node passed through also keys on the node that entered it, which its outputs carry on.
    std::set<std::tuple<Node*, int, Node*>> visited;
    std::vector<Pending> pending;
    // Through groups the way the hash walks go, so a node inside a group in the body, whose
    // GroupOutput has no outputs of its own, still finds the loop's end.
    std::vector<NodePtr> outputs;

    begin->appendOutputsWithGroupRedirection(&outputs);
    for (NodePtr& output : outputs) {
        pending.push_back(Pending { std::move(output), 0, begin });
    }
    while (!pending.empty()) {
        const NodePtr node = pending.back().node;
        int depth = pending.back().depth;
        const NodePtr from = pending.back().from;
        pending.pop_back();
        if (!node) {
            continue;
        }
        const bool passedThrough = passesThrough(node);
        // A LoopEnd reached through its Map reads it outside its own body, at this depth.
        const bool aside = LoopEnd::isLoopEnd(node) && reachesOnlyAside(node, from);
        if (!visited.insert(std::make_tuple(node.get(), 2 * depth + (aside ? 1 : 0), passedThrough ? from.get() : (Node*)0)).second) {
            continue;
        }
        if (LoopEnd::isLoopEnd(node) && !aside) {
            if (depth == 0) {
                found->insert(node.get());
                continue;
            }
            --depth;
        } else if (LoopBegin::isLoopBegin(node)) {
            ++depth;
        }
        outputs.clear();
        node->appendOutputsWithGroupRedirection(&outputs);
        const NodePtr enteredFrom = passedThrough ? from : node;
        for (NodePtr& output : outputs) {
            pending.push_back(Pending { std::move(output), depth, enteredFrom });
        }
    }
}

bool
isLoopNameIdentifier(const std::string& name)
{
    if (name.empty() || ((name[0] >= '0') && (name[0] <= '9'))) {
        return false;
    }
    for (char c : name) {
        const bool alnum = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9'));
        if (!alnum && (c != '_')) {
            return false;
        }
    }

    return true;
}

std::string
loopNameOf(const NodePtr& end)
{
    KnobStringPtr name = end ? std::dynamic_pointer_cast<KnobString>(end->getKnobByName(kLoopEndParamName)) : KnobStringPtr();

    return name ? name->getValue() : std::string();
}

std::list<NodePtr>
otherLoopEndsInGroup(const NodePtr& node)
{
    std::list<NodePtr> others;
    NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();

    if (!group) {
        return others;
    }
    const NodesList nodes = group->getNodes();
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it != node) && LoopEnd::isLoopEnd(*it)) {
            others.push_back(*it);
        }
    }

    return others;
}

// The first of begins other than begin that begin's outputs reach without passing end, if any.
NodePtr
otherBeginBelow(const NodePtr& begin,
                const NodePtr& end,
                const std::vector<NodePtr>& begins)
{
    std::set<Node*> visited;
    std::vector<NodePtr> pending;

    begin->appendOutputsWithGroupRedirection(&pending);
    while (!pending.empty()) {
        NodePtr node = std::move(pending.back());
        pending.pop_back();
        if (!node || (node == end) || (node == begin) || !visited.insert(node.get()).second) {
            continue;
        }
        if (std::find(begins.begin(), begins.end(), node) != begins.end()) {
            return node;
        }
        node->appendOutputsWithGroupRedirection(&pending);
    }

    return NodePtr();
}

RenderContextName
foldStepName()
{
    return RenderContextName::loopFold("step");
}

// The fold step context renders, count - 1 (the whole fold) when it sets none.
int
foldStepOf(const RenderContextPtr& context,
           int count)
{
    const RenderContextValue* value = context ? context->find(foldStepName()) : 0;
    const std::int64_t* step = value ? std::get_if<std::int64_t>(value) : 0;

    if (!step || (*step < 0) || (*step >= count)) {
        return count - 1;
    }

    return (int)*step;
}

bool
sameRenderContext(const RenderContextPtr& a,
                  const RenderContextPtr& b)
{
    if (a == b) {
        return true;
    }

    return a && b && (*a == *b);
}

RenderContextPtr
withFoldStep(const RenderContextPtr& context,
             int step)
{
    return RenderContext::Builder(context).set(foldStepName(), (std::int64_t)step).build();
}

// image as getImage() maps an input to a float plane of layer for the fold, over roi.
ImagePtr
asFoldInput(const ImagePtr& image,
            const RectI& roi,
            const ImageLayerDesc& layer)
{
    if (!image || ((image->getComponentsCount() == (unsigned int)layer.getNumComponents()) && (image->getBitDepth() == eImageBitDepthFloat))) {
        return image;
    }
    Image::ReadAccess access = image->getReadRights();
    const RectI bounds = roi.intersect(image->getBounds());
    if (bounds.isNull()) {
        return ImagePtr();
    }
    ImagePtr converted = std::make_shared<Image>(layer, image->getRoD(), bounds, image->getMipmapLevel(), image->getPixelAspectRatio(), eImageBitDepthFloat, image->getFieldingOrder(), false);
    image->convertToFormat(bounds, -1, false, converted.get());

    return converted;
}

int
alphaIndexOf(const ImageLayerDesc& layer)
{
    const std::vector<std::string>& channels = layer.getChannels();

    for (std::size_t i = 0; i < channels.size(); ++i) {
        if (channels[i] == "A") {
            return (int)i;
        }
    }

    return -1;
}
} // anonymous namespace

LoopEnd::LoopEnd(NodePtr node)
    : NativeEffectBase(node)
    , _frameCache(new LoopFrameCache(LoopFrameBudget::shared()))
    , _bakeGeneration(0)
    , _baking(false)
    , _bakeCancelled(false)
    , _visibilityRefreshQueued(false)
{
    QMutexLocker k(&liveLoopEndsMutex());

    liveLoopEndList().push_back(this);
    ++liveLoopEnds;
}

LoopEnd::~LoopEnd()
{
    {
        QMutexLocker k(&liveLoopEndsMutex());
        std::vector<LoopEnd*>& list = liveLoopEndList();

        list.erase(std::remove(list.begin(), list.end(), this), list.end());
    }
    cancelBake();
    {
        std::lock_guard<std::mutex> l(_bakeThreadMutex);
        // The bake let go of the last reference to this node: it ends right after.
        if (_bakeThread.joinable() && (_bakeThread.get_id() == std::this_thread::get_id())) {
            _bakeThread.detach();
        }
    }
    waitForBake();
    --liveLoopEnds;
}

bool
LoopEnd::anyExists()
{
    return liveLoopEnds.load() > 0;
}

bool
LoopEnd::anyFeedbackExists()
{
    if (!anyExists()) {
        return false;
    }
    QMutexLocker k(&liveLoopEndsMutex());
    for (const LoopEnd* end : liveLoopEndList()) {
        if (end->isFeedback() || end->isCrossFrame()) {
            return true;
        }
    }

    return false;
}

void
LoopEnd::onGraphChanged()
{
    loopGraphGeneration.fetch_add(1);
}

U64
LoopEnd::getGraphGeneration()
{
    return loopGraphGeneration.load();
}

std::shared_ptr<LoopEnd>
LoopEnd::pairedEndOf(const NodePtr& begin)
{
    const LoopBegin* effect = (begin && LoopBegin::isLoopBegin(begin)) ? dynamic_cast<const LoopBegin*>(begin->getEffectInstance().get()) : 0;

    if (!effect) {
        return std::shared_ptr<LoopEnd>();
    }
    const U64 generation = loopGraphGeneration.load();
    {
        QMutexLocker k(&effect->_pairingMutex);
        if (effect->_pairingGeneration == generation) {
            return effect->_pairedEnd.lock();
        }
    }
    std::shared_ptr<LoopEnd> end;
    std::set<Node*> ends;
    collectPairedEnds(begin, &ends);
    if (ends.size() == 1) {
        end = std::dynamic_pointer_cast<LoopEnd>((*ends.begin())->getEffectInstance());
    }
    if (end) {
        const std::vector<NodePtr> begins = end->getLoopBegins();
        if (std::find(begins.begin(), begins.end(), begin) == begins.end()) {
            end.reset();
        }
    }
    // Under the generation the walks started at: a change since leaves it stale.
    QMutexLocker k(&effect->_pairingMutex);
    effect->_pairingGeneration = generation;
    effect->_pairedEnd = end;

    return end;
}

std::shared_ptr<LoopEnd>
LoopEnd::chainingPairedEndOf(const NodePtr& begin)
{
    std::shared_ptr<LoopEnd> end = pairedEndOf(begin);

    return (end && end->feedsBack(begin)) ? end : std::shared_ptr<LoopEnd>();
}

std::shared_ptr<LoopEnd>
LoopEnd::feedbackEndOf(const NodePtr& begin)
{
    std::shared_ptr<LoopEnd> end = chainingPairedEndOf(begin);

    return (end && end->isFeedback()) ? end : std::shared_ptr<LoopEnd>();
}

std::shared_ptr<LoopEnd>
LoopEnd::crossFrameEndOf(const NodePtr& begin)
{
    std::shared_ptr<LoopEnd> end = chainingPairedEndOf(begin);

    return (end && end->isCrossFrame()) ? end : std::shared_ptr<LoopEnd>();
}

std::shared_ptr<LoopEnd>
LoopEnd::chainingEndOf(const NodePtr& begin)
{
    std::shared_ptr<LoopEnd> end = chainingPairedEndOf(begin);

    return (end && (end->isFeedback() || end->isCrossFrame())) ? end : std::shared_ptr<LoopEnd>();
}

void
LoopEnd::refreshLoopsOf(const NodePtr& node)
{
    if (!node || !anyExists()) {
        return;
    }
    // How many LoopBegins open a loop only shows on a LoopEnd in Feedback mode or Cross Frame,
    // whose Mode and Cross Frame refresh it when they change. Each of those refreshes once per turn of the event loop, not
    // once per edit, and walks no further than its own body.
    std::vector<std::weak_ptr<EffectInstance>> queued;
    {
        QMutexLocker k(&liveLoopEndsMutex());
        for (LoopEnd* end : liveLoopEndList()) {
            if (!end->isFeedback() && !end->isCrossFrame()) {
                continue;
            }
            std::weak_ptr<EffectInstance> weak = end->weak_from_this();
            // Not owned yet while it is being created, and no longer while it is destroyed.
            if (!weak.expired() && !end->_visibilityRefreshQueued.exchange(true)) {
                queued.push_back(std::move(weak));
            }
        }
    }
    for (const std::weak_ptr<EffectInstance>& weak : queued) {
        QMetaObject::invokeMethod(QCoreApplication::instance(), [weak]() {
            const std::shared_ptr<LoopEnd> end = std::dynamic_pointer_cast<LoopEnd>(weak.lock());
            if (end) {
                end->_visibilityRefreshQueued.store(false);
                end->refreshKnobVisibility();
            } }, Qt::QueuedConnection);
    }
}

std::size_t
LoopEnd::FeedbackBeginsLookup::StepHash::operator()(const Step& step) const
{
    std::size_t hash = std::hash<const Node*>()(std::get<0>(step));

    hash ^= std::hash<int>()(std::get<1>(step)) * 0x9e3779b97f4a7c15ULL;
    hash ^= std::hash<const Node*>()(std::get<2>(step)) * 0xc2b2ae3d27d4eb4fULL;

    return hash;
}

const std::vector<NodePtr>&
LoopEnd::FeedbackBeginsLookup::pairedEndsAt(const NodePtr& node,
                                            int depth,
                                            const NodePtr& from)
{
    // The walk collectPairedEnds() runs from each output, each step's ends found once for every
    // node asked about. Post-order, so a step unions the ends of the steps below it, found first.
    struct Pending {
        NodePtr node;
        int depth;
        NodePtr from;
        bool expanded;
    };
    const auto stepOf = [](const NodePtr& at, int atDepth, const NodePtr& atFrom) {
        const bool passedThrough = passesThrough(at);
        const bool aside = LoopEnd::isLoopEnd(at) && reachesOnlyAside(at, atFrom);

        return Step(at.get(), 2 * atDepth + (aside ? 1 : 0), passedThrough ? atFrom.get() : (const Node*)0);
    };
    std::vector<Pending> stack(1, Pending { node, depth, from, false });
    std::vector<NodePtr> outputs;

    while (!stack.empty()) {
        Pending& top = stack.back();
        const Step step = stepOf(top.node, top.depth, top.from);
        const bool aside = (std::get<1>(step) & 1) != 0;
        const NodePtr enteredFrom = std::get<2>(step) ? top.from : top.node;
        int below = top.depth;
        bool ends = false;
        if (LoopEnd::isLoopEnd(top.node) && !aside) {
            ends = (below == 0);
            --below;
        } else if (LoopBegin::isLoopBegin(top.node)) {
            ++below;
        }
        if (top.expanded) {
            const NodePtr current = top.node;
            stack.pop_back();
            std::vector<NodePtr> found;
            outputs.clear();
            current->appendOutputsWithGroupRedirection(&outputs);
            for (const NodePtr& output : outputs) {
                if (!output) {
                    continue;
                }
                const auto it = _pairedEnds.find(stepOf(output, below, enteredFrom));
                if (it != _pairedEnds.end()) {
                    found.insert(found.end(), it->second.begin(), it->second.end());
                }
            }
            std::sort(found.begin(), found.end());
            found.erase(std::unique(found.begin(), found.end()), found.end());
            _pairedEnds[step] = std::move(found);
            continue;
        }
        if (_pairedEnds.find(step) != _pairedEnds.end()) {
            stack.pop_back();
            continue;
        }
        if (ends) {
            _pairedEnds[step] = std::vector<NodePtr>(1, top.node);
            stack.pop_back();
            continue;
        }
        // Empty until expanded, which a cycle in the graph would meet before then.
        _pairedEnds[step] = std::vector<NodePtr>();
        top.expanded = true;
        const NodePtr current = top.node;
        outputs.clear();
        current->appendOutputsWithGroupRedirection(&outputs);
        for (NodePtr& output : outputs) {
            if (output && (_pairedEnds.find(stepOf(output, below, enteredFrom)) == _pairedEnds.end())) {
                stack.push_back(Pending { std::move(output), below, enteredFrom, false });
            }
        }
    }

    return _pairedEnds[stepOf(node, depth, from)];
}

void
LoopEnd::FeedbackBeginsLookup::appendFeedbackBeginsOf(const NodePtr& node,
                                                      std::vector<NodePtr>* begins)
{
    if (!node) {
        return;
    }
    // As enclosingLoopEnds(): the LoopEnds node's outputs reach, then those enclosing them.
    std::set<const Node*> seen;
    std::vector<NodePtr> from(1, node);
    std::vector<NodePtr> outputs;
    while (!from.empty()) {
        std::vector<NodePtr> next;
        for (const NodePtr& start : from) {
            outputs.clear();
            start->appendOutputsWithGroupRedirection(&outputs);
            for (const NodePtr& output : outputs) {
                if (!output) {
                    continue;
                }
                const std::vector<NodePtr>& ends = pairedEndsAt(output, 0, start);
                for (const NodePtr& end : ends) {
                    if (seen.insert(end.get()).second) {
                        next.push_back(end);
                    }
                }
            }
        }
        for (const NodePtr& endNode : next) {
            auto found = _feedbackBegins.find(endNode.get());
            if (found == _feedbackBegins.end()) {
                const LoopEnd* end = dynamic_cast<const LoopEnd*>(endNode->getEffectInstance().get());
                found = _feedbackBegins.emplace(endNode.get(), end ? end->getChainingBegins() : std::vector<NodePtr>()).first;
            }
            begins->insert(begins->end(), found->second.begin(), found->second.end());
        }
        from.swap(next);
    }
}

bool
LoopEnd::isFeedback() const
{
    KnobChoicePtr mode = _mode.lock();

    return mode && (mode->getActiveEntry().id == kLoopEndParamModeFeedback);
}

bool
LoopEnd::isCrossFrame() const
{
    KnobBoolPtr crossFrame = _crossFrame.lock();

    return crossFrame && crossFrame->getValue() && !isMapBlend();
}

bool
LoopEnd::isMapBlend() const
{
    KnobChoicePtr mode = _mode.lock();

    return mode && (mode->getActiveEntry().id == kLoopEndParamModeMapBlend);
}

LoopMapBlend::InterpolationEnum
LoopEnd::mapBlendInterpolation() const
{
    KnobChoicePtr interpolation = _interpolation.lock();
    const std::string id = interpolation ? interpolation->getActiveEntry().id : std::string();

    if (id == kLoopEndParamInterpolationCubic) {
        return LoopMapBlend::eInterpolationCubic;
    }
    if (id == kLoopEndParamInterpolationNearest) {
        return LoopMapBlend::eInterpolationNearest;
    }

    return LoopMapBlend::eInterpolationLinear;
}

int
LoopEnd::crossFrameStart() const
{
    KnobIntPtr startFrame = _startFrame.lock();

    return startFrame ? startFrame->getValue() : 1;
}

double
LoopEnd::Resolved::offset(int k) const
{
    if (frames) {
        const double at = frameFirst + (double)k * frameStep;
        const double snap = kLoopEndFrameSnap * frameStep;
        if ((k == count - 1) && (std::abs(at - frameLast) <= snap)) {
            return frameLast;
        }
        // Samples meant to land on whole frames, the current one above all, land there exactly,
        // so they share whole-frame renders and cache entries.
        const double whole = std::round(at);

        return (std::abs(at - whole) <= snap) ? whole : at;
    }
    if (subframes && (count > 1)) {
        // The last iteration lands on the frame itself, exactly.
        return (double)(k + 1 - count) / (double)count;
    }

    return 0.;
}

double
LoopEnd::Resolved::loopFrame(double frameK,
                             int k) const
{
    const double frame = frameK - offset(k);
    if (!subframes && !fractionalFrames) {
        return frame;
    }
    // Undoing a fraction of a frame can miss a whole frame by a rounding error, which would make
    // the iterations derived from one another miss the times the loop set and the frame before.
    const double whole = std::round(frame);

    return (std::abs(frame - whole) <= 1e-9 * std::max(1., std::abs(whole))) ? whole : frame;
}

void
LoopEnd::Resolved::iterationFrom(int i,
                                 double frameI,
                                 double timeI,
                                 int j,
                                 double* frameJ,
                                 double* timeJ) const
{
    if (!subframes && !fractionalFrames) {
        // Whole frames apart, which subtract exactly.
        const double back = offset(i) - offset(j);
        *frameJ = frameI - back;
        *timeJ = timeI - back;

        return;
    }
    *frameJ = loopFrame(frameI, i) + offset(j);
    *timeJ = (timeI == frameI) ? *frameJ : timeI - (frameI - *frameJ);
}

bool
LoopEnd::crossFrameDriven(double time) const
{
    if (!isCrossFrame() || (time != std::floor(time)) || (time < (double)crossFrameStart())) {
        return false;
    }
    const Resolved resolved = resolve();

    return resolved.message.empty() && (resolved.count > 0);
}

RenderContextPtr
LoopEnd::crossFrameBase(const RenderContextPtr& context,
                        const std::string& loopName,
                        U64* contextKey) const
{
    RenderContext::Builder builder(context);

    builder.erase(foldStepName());
    for (const char* variable : kLoopVariables) {
        builder.erase(RenderContextName::loop(variable));
        if (!loopName.empty()) {
            builder.erase(RenderContextName::loops(loopName, variable));
        }
    }
    // The LoopBegin reads at least what this node reads, so the two agree on the key.
    RenderContextPtr restricted;
    *contextKey = restrictContextToNode(builder.build(), getNode(), &restricted);

    return restricted ? restricted : RenderContext::empty();
}

bool
LoopEnd::crossFrameStepBefore(const RenderContextPtr& context,
                              double /*time*/,
                              CrossFrameStep* previous) const
{
    if (!context || !isCrossFrame()) {
        return false;
    }
    const Resolved resolved = resolve();
    if (!resolved.message.empty() || resolved.loopName.empty()) {
        return false;
    }
    const RenderContextValue* tValue = context->find(RenderContextName::loops(resolved.loopName, "t"));
    const RenderContextValue* countValue = context->find(RenderContextName::loops(resolved.loopName, "count"));
    const RenderContextValue* frameValue = context->find(RenderContextName::loops(resolved.loopName, "frame"));
    const double* t = tValue ? std::get_if<double>(tValue) : 0;
    const std::int64_t* count = countValue ? std::get_if<std::int64_t>(countValue) : 0;
    const double* frame = frameValue ? std::get_if<double>(frameValue) : 0;
    if (!t || !count || !frame || (*count < 1)) {
        return false;
    }
    const int k = (*count > 1) ? (int)std::llround(*t * (double)(*count - 1)) : 0;
    if ((k < 0) || (k >= *count) || (resolved.feedback && (k > 0))) {
        return false;
    }
    // The frame the loop renders, which iteration k of Iterate Over Frames or Subframes renders the body away from.
    const double outer = resolved.loopFrame(*frame, k);
    if (!(outer > (double)crossFrameStart())) {
        return false;
    }
    U64 contextKey = 0;
    previous->frame = (int)std::ceil(outer) - 1;
    previous->driven = (outer == std::floor(outer));
    previous->base = crossFrameBase(context, resolved.loopName, &contextKey);

    return true;
}

void
LoopEnd::appendCrossFrameKnobsHash(ContentHasher& h) const
{
    const KnobIPtr knobs[] = {
        _operation.lock(),
        _reverseOrder.lock(),
        _crossFrame.lock(),
        _startFrame.lock(),
        _subframes.lock(),
    };

    for (const KnobIPtr& knob : knobs) {
        h.appendBool(bool(knob));
        if (knob) {
            knob->appendContentHash(h);
        }
    }
}

LoopFrameCache*
LoopEnd::crossFrameCache() const
{
    return _frameCache.get();
}

U64
LoopEnd::simulationHash() const
{
    std::vector<std::pair<std::string, U64>> entries;

    for (const KnobIPtr& knob : getKnobs_mt_safe()) {
        if (!knob || !knob->isRenderHashed()) {
            continue;
        }
        const std::string name = knob->getName();
        // Where the frames are kept, and whether they are read, are not the simulation.
        if ((name == kLoopEndParamCacheFile) || (name == kLoopEndParamLoadFromCache)) {
            continue;
        }
        entries.push_back(std::make_pair(name, knob->getContentHash()));
    }
    std::sort(entries.begin(), entries.end());
    ContentHasher h;
    h.appendString(std::string("LoopEnd simulation"));
    h.appendU64(entries.size());
    for (const std::pair<std::string, U64>& entry : entries) {
        h.appendString(entry.first);
        h.appendU64(entry.second);
    }
    const NodePtr inputNode = getNode()->getInput(0);
    const EffectInstancePtr input = inputNode ? inputNode->getEffectInstance() : EffectInstancePtr();
    h.appendBool(bool(input));
    if (input) {
        // Refreshes the hashes the walk below reads as they are stored.
        const U64 inputHash = input->getHash();
        const std::vector<NodePtr> begins = getChainingBegins();
        if (begins.empty()) {
            h.appendU64(inputHash);
        } else {
            // The chaining LoopBegins' hashes fold in the bake state, which a frame's stamp must not
            // follow, or the bake itself would make its frames stale: the body with them left out,
            // and what feeds them.
            U64 body = 0;
            Node::walkLoopBody(begins, inputNode, getNode(), &body, 0);
            h.appendU64(body);
            for (const NodePtr& begin : begins) {
                const NodePtr source = begin->getInput(0);
                h.appendU64(source ? source->getHashValue() : 0);
            }
        }
    }

    return h.finalize();
}

bool
LoopEnd::loadsBaked() const
{
    KnobBoolPtr loadFromCache = _loadFromCache.lock();
    KnobOutputFilePtr cacheFile = _cacheFile.lock();

    // A bake renders the frames whatever the files hold.
    return !_baking.load() && isCrossFrame() && loadFromCache && loadFromCache->getValue() && cacheFile && !cacheFile->getValue().empty();
}

U64
LoopEnd::seriesHash(bool loadBaked) const
{
    const U64 simulation = simulationHash();

    if (!loadBaked) {
        return simulation;
    }
    KnobOutputFilePtr cacheFile = _cacheFile.lock();
    ContentHasher h;
    h.appendU64(simulation);
    h.appendString(std::string("bake"));
    h.appendU64(_bakeGeneration.load());
    h.appendString(cacheFile ? cacheFile->getValue() : std::string());

    return h.finalize();
}

void
LoopEnd::appendNodeContentHash(ContentHasher& h) const
{
    appendBakeHash(h);
}

void
LoopEnd::appendBakeHash(ContentHasher& h) const
{
    KnobBoolPtr loadFromCache = _loadFromCache.lock();
    const bool loading = isCrossFrame() && loadFromCache && loadFromCache->getValue();

    // The output reads the files of the latest bake.
    h.appendBool(loading);
    if (loading) {
        h.appendU64(_bakeGeneration.load());
    }
}

std::string
LoopEnd::bakedFramePath(int frame) const
{
    KnobOutputFilePtr cacheFile = _cacheFile.lock();

    return bakedFramePath(cacheFile ? cacheFile->getValue() : std::string(), frame);
}

std::string
LoopEnd::bakedFramePath(const std::string& cacheFile,
                        int frame) const
{
    if (cacheFile.empty()) {
        return std::string();
    }
    std::vector<std::string> views;
    const AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        views = app->getProject()->getProjectViewNames();
    }
    std::string path = SequenceParsing::generateFileNameFromPattern(cacheFile, views, frame, 0);
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(path);
    }

    return path;
}

LoopEnd::BakeSettings
LoopEnd::bakeSettings() const
{
    KnobOutputFilePtr cacheFile = _cacheFile.lock();
    KnobIntPtr bakeEnd = _bakeEnd.lock();
    BakeSettings settings;

    settings.cacheFile = cacheFile ? cacheFile->getValue() : std::string();
    settings.start = crossFrameStart();
    settings.end = bakeEnd ? bakeEnd->getValue() : settings.start;

    return settings;
}

bool
LoopEnd::isBakedContext(const RenderContextPtr& base,
                        ViewIdx view) const
{
    if (view.value() != 0) {
        return false;
    }
    const std::string loopName = getLoopName();
    U64 key = 0;
    U64 rootKey = 0;
    (void)crossFrameBase(base, loopName, &key);
    (void)crossFrameBase(RenderContextPtr(), loopName, &rootKey);

    return key == rootKey;
}

void
LoopEnd::crossFrameLayer(const RenderContextPtr& base,
                         double time,
                         ViewIdx view,
                         ImageLayerDesc* layer,
                         double* par)
{
    ImageLayerDesc pairedLayer;

    *layer = ImageLayerDesc();
    *par = 1.;
    {
        ActionContextScope actions(true, base);
        NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
        if (metadata) {
            getLayersFromMetadata(*metadata, -1, layer, &pairedLayer);
            *par = metadata->getPixelAspectRatio(-1);
        }
    }
    if (layer->getNumComponents() == 0) {
        *layer = ImageLayerDesc::getRGBAComponents();
    }
}

bool
LoopEnd::bakedRegion(int frame,
                     RectD* rod) const
{
    const std::string path = bakedFramePath(frame);

    if (path.empty() || !QFileInfo(QString::fromUtf8(path.c_str())).isFile()) {
        return false;
    }
    LoopFrameBake::FrameInfo info;
    std::string error;
    if (!LoopFrameBake::readFrameInfo(path, &info, &error)) {
        return false;
    }
    *rod = info.regionOfDefinition;

    return true;
}

ImagePtr
LoopEnd::loadBakedFrame(const RenderContextPtr& base,
                        int frame,
                        ViewIdx view,
                        unsigned int mipmapLevel)
{
    const std::string path = bakedFramePath(frame);

    if (path.empty() || !QFileInfo(QString::fromUtf8(path.c_str())).isFile()) {
        return ImagePtr();
    }
    ImageLayerDesc layer;
    double par = 1.;
    crossFrameLayer(base, (double)frame, view, &layer, &par);
    LoopFrameBake::FrameInfo info;
    std::string error;
    ImagePtr full = LoopFrameBake::readFrame(path, layer, &info, &error);
    if (!full) {
        // Rendered instead, as past the bake.
        refreshBakeMessage(eMessageTypeWarning, tr("Frame %1 could not be read from %2, so it is rendered: %3").arg(frame).arg(QString::fromUtf8(path.c_str())).arg(QString::fromUtf8(error.c_str())).toStdString());

        return ImagePtr();
    }
    if (!info.hasHash || (info.hash != simulationHash())) {
        refreshBakeMessage(eMessageTypeWarning, tr("Frame %1 of %2 was baked before the latest edit to the loop or to what "
                                                   "is upstream of it, and is loaded as baked. Bake again to update it.")
                                                    .arg(frame)
                                                    .arg(QString::fromUtf8(path.c_str()))
                                                    .toStdString());
    } else {
        refreshBakeMessage(eMessageTypeWarning, std::string());
    }
    if (mipmapLevel == 0) {
        return full;
    }
    const RectI bounds = full->getBounds().downscalePowerOfTwoSmallestEnclosing(mipmapLevel);
    ImagePtr scaled = std::make_shared<Image>(layer, full->getRoD(), bounds, mipmapLevel, full->getPixelAspectRatio(), eImageBitDepthFloat, eImageFieldingOrderNone, false);
    full->downscaleMipmap(full->getRoD(), full->getBounds(), 0, mipmapLevel, false, scaled.get());

    return scaled;
}

void
LoopEnd::refreshCrossFrameMessage(MessageTypeEnum type,
                                  const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    if (message.empty() && _crossFramePosted.empty()) {
        return;
    }
    refreshLoopMessage(getNode(), type, message, &_crossFramePosted);
}

void
LoopEnd::refreshBakeMessage(MessageTypeEnum type,
                            const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    if (message.empty() && _bakePosted.empty()) {
        return;
    }
    refreshLoopMessage(getNode(), type, message, &_bakePosted);
}

LoopEnd::ProgressScope::ProgressScope(LoopEnd* effect,
                                      bool bake)
    : _effect(effect)
    , _app(effect->getApp())
    , _node(effect->getNode())
    , _bake(bake)
    , _token(0)
    , _registered(false)
{
}

LoopEnd::ProgressScope::~ProgressScope()
{
    end();
}

bool
LoopEnd::ProgressScope::start(const std::string& message)
{
    const AppInstancePtr app = _app.lock();
    const NodePtr node = _node.lock();

    if (!app || !node || _token) {
        return false;
    }
    QMutexLocker k(&_effect->_progressMutex);
    if (!_bake && _effect->_progressHolder) {
        return false;
    }
    _token = ++_effect->_progressSerial;
    _effect->_progressHolder = _token;
    // From another thread the task is registered later, when the main thread gets to it: until
    // then an update finds none, which is no cancel.
    _registered = !qApp || (QThread::currentThread() == qApp->thread());
    app->progressStart(node, message, std::string(), true);

    return true;
}

void
LoopEnd::ProgressScope::adopt()
{
    QMutexLocker k(&_effect->_progressMutex);

    _token = ++_effect->_progressSerial;
    _effect->_progressHolder = _token;
    _registered = true;
}

bool
LoopEnd::ProgressScope::started() const
{
    return _token != 0;
}

bool
LoopEnd::ProgressScope::holds() const
{
    QMutexLocker k(&_effect->_progressMutex);

    return _token && (_effect->_progressHolder == _token);
}

bool
LoopEnd::ProgressScope::update(double progress)
{
    const AppInstancePtr app = _app.lock();
    const NodePtr node = _node.lock();

    if (!app || !node || !holds()) {
        return true;
    }
    if (app->progressUpdate(node, progress)) {
        _registered = true;

        return true;
    }

    // A bake that took the task over meanwhile answered for its own.
    return !_registered || !holds();
}

void
LoopEnd::ProgressScope::end()
{
    if (!_token) {
        return;
    }
    {
        QMutexLocker k(&_effect->_progressMutex);
        if (_effect->_progressHolder == _token) {
            _effect->_progressHolder = 0;
            const AppInstancePtr app = _app.lock();
            const NodePtr node = _node.lock();
            if (app && node) {
                app->progressEnd(node);
            }
        }
    }
    _token = 0;
}

bool
LoopEnd::bakeFrames(bool progressStarted,
                    std::string* error)
{
    ProgressScope progress(this, true);

    if (progressStarted) {
        progress.adopt();

        return bakeSequence(progress, bakeSettings(), error);
    }
    if (_baking.exchange(true)) {
        *error = tr("A bake of this loop is running.").toStdString();

        return false;
    }
    _bakeCancelled = false;
    const bool ok = bakeSequence(progress, bakeSettings(), error);
    progress.end();
    _baking = false;
    onBakeFinished();

    return ok;
}

bool
LoopEnd::bakeSequence(ProgressScope& progress,
                      const BakeSettings& settings,
                      std::string* error)
{
    const AppInstancePtr app = getApp();
    const NodePtr node = getNode();

    if (!isCrossFrame()) {
        *error = tr("Bake renders a Cross Frame loop: turn Cross Frame on.").toStdString();

        return false;
    }
    const int start = settings.start;
    const int end = settings.end;
    if (end < start) {
        *error = tr("Bake End (%1) is before Start Frame (%2).").arg(end).arg(start).toStdString();

        return false;
    }
    const std::string first = bakedFramePath(settings.cacheFile, start);
    if (first.empty()) {
        *error = tr("Cache File is empty.").toStdString();

        return false;
    }
    if (first == bakedFramePath(settings.cacheFile, start + 1)) {
        *error = tr("Cache File names every frame %1: put the frame number in it, as in sim.####.exr.")
                     .arg(QString::fromUtf8(first.c_str()))
                     .toStdString();

        return false;
    }
    if (!crossFrameDriven((double)start)) {
        const Resolved resolved = resolve();
        *error = tr("The loop does not run: %1").arg(QString::fromUtf8(resolved.message.c_str())).toStdString();

        return false;
    }

    const AbortableRenderInfoPtr render = AbortableRenderInfo::create(true, 0);
    {
        QMutexLocker k(&_bakeMutex);
        _bakeRender = render;
    }
    struct RenderReset {
        QMutex* mutex;
        AbortableRenderInfoPtr* render;
        ~RenderReset()
        {
            QMutexLocker k(mutex);
            render->reset();
        }
    } renderReset { &_bakeMutex, &_bakeRender };
    if (_bakeCancelled.load()) {
        render->setAborted();
    }
    if (!progress.started()) {
        progress.start(tr("Baking frames %1 to %2 to %3").arg(start).arg(end).arg(QString::fromUtf8(first.c_str())).toStdString());
    }
    const std::function<bool()> cancelled = [this, render]() {
        return _bakeCancelled.load() || render->isAborted();
    };
    U64 contextKey = 0;
    const RenderContextPtr root = crossFrameBase(RenderContextPtr(), getLoopName(), &contextKey);
    for (int frame = start; frame <= end; ++frame) {
        if (cancelled()) {
            *error = tr("The bake was cancelled before frame %1.").arg(frame).toStdString();

            return false;
        }
        // The hash of what this frame renders from; an edit made meanwhile restarts the simulation.
        const U64 hash = simulationHash();
        ImagePtr image;
        RenderRoIRetCode code = eRenderRoIRetCodeFailed;
        RectI format;
        {
            ParallelRenderArgsSetter frameArgs((double)frame,
                                               ViewIdx(0),
                                               true /*isRenderUserInteraction*/,
                                               false /*isSequential*/,
                                               render,
                                               node,
                                               0 /*textureIndex*/,
                                               app ? app->getTimeLine().get() : 0,
                                               NodePtr(),
                                               false /*isAnalysis*/,
                                               false /*draftMode*/,
                                               RenderStatsPtr());
            // As a render of the whole frame plans it.
            RectD window;
            {
                ActionContextScope actions(true, root);
                bool isProjectFormat = false;
                if (getRegionOfDefinition_public(getRenderHash(), (double)frame, RenderScale::identity, ViewIdx(0), &window, &isProjectFormat) == eStatusFailed) {
                    window.clear();
                }
            }
            if (!window.isNull()) {
                FrameRequestMap request;
                if (EffectInstance::computeRequestPass((double)frame, ViewIdx(0), 0, window, node, request) != eStatusFailed) {
                    frameArgs.updateNodesRequest(request);
                }
            }
            CrossFrameOptions options;
            options.showProgress = false;
            code = crossFrameImageWith(this, root, frame, ViewIdx(0), RenderScale::identity, false, options, &image);
            ActionContextScope actions(true, root);
            NodeMetadataConstPtr metadata = getRenderMetadata((double)frame, ViewIdx(0));
            if (metadata) {
                format = metadata->getOutputFormat();
            }
        }
        if ((code == eRenderRoIRetCodeAborted) || cancelled()) {
            *error = tr("The bake was cancelled at frame %1.").arg(frame).toStdString();

            return false;
        }
        if ((code != eRenderRoIRetCodeOk) || !image) {
            *error = tr("Frame %1 did not render.").arg(frame).toStdString();

            return false;
        }
        const std::string path = bakedFramePath(settings.cacheFile, frame);
        QDir().mkpath(QFileInfo(QString::fromUtf8(path.c_str())).absolutePath());
        std::string writeError;
        if (!LoopFrameBake::writeFrame(path, *image, format, hash, cancelled, &writeError)) {
            *error = cancelled() ? tr("The bake was cancelled at frame %1.").arg(frame).toStdString()
                                 : tr("Frame %1 could not be written to %2: %3").arg(frame).arg(QString::fromUtf8(path.c_str())).arg(QString::fromUtf8(writeError.c_str())).toStdString();

            return false;
        }
        if (!progress.update((double)(frame - start + 1) / (double)(end - start + 1))) {
            _bakeCancelled = true;
            *error = tr("The bake was cancelled after frame %1.").arg(frame).toStdString();

            return false;
        }
    }

    return true;
} // LoopEnd::bakeSequence

bool
LoopEnd::startBake()
{
    if (_baking.exchange(true)) {
        return false;
    }
    waitForBake();
    _bakeCancelled = false;
    refreshBakeMessage(eMessageTypeWarning, std::string());
    const NodePtr node = getNode();
    std::shared_ptr<ProgressScope> progress = std::make_shared<ProgressScope>(this, true);
    progress->start(tr("Baking %1").arg(QString::fromUtf8(node->getLabel().c_str())).toStdString());
    const NodeWPtr weakNode = node;
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const BakeSettings settings = bakeSettings();
    std::lock_guard<std::mutex> l(_bakeThreadMutex);
    // Only weak references outlive the bake: deleting the node or closing the project cancels it
    // and waits for it. Should this thread still drop the last reference, ~LoopEnd detaches it,
    // so nothing here touches the effect after self is released.
    _bakeThread = std::thread([weakSelf, weakNode, settings, progress]() mutable {
        EffectInstancePtr self = weakSelf.lock();
        LoopEnd* effect = dynamic_cast<LoopEnd*>(self.get());
        if (!effect) {
            return;
        }
        std::string error;
        const bool ok = effect->bakeSequence(*progress, settings, &error);
        const bool wasCancelled = effect->_bakeCancelled.load();
        progress.reset();
        appPTR->getAppTLS()->cleanupTLSForThread();
        effect->_baking = false;
        if (qApp) {
            QMetaObject::invokeMethod(qApp, [weakNode, ok, wasCancelled, error]() {
                NodePtr node = weakNode.lock();
                LoopEnd* effect = node ? dynamic_cast<LoopEnd*>(node->getEffectInstance().get()) : 0;
                if (!effect) {
                    return;
                }
                effect->onBakeFinished();
                if (!ok && !wasCancelled) {
                    effect->refreshBakeMessage(eMessageTypeError, error);
                } }, Qt::QueuedConnection);
        }
        self.reset();
    });

    return true;
}

void
LoopEnd::cancelBake()
{
    _bakeCancelled = true;
    QMutexLocker k(&_bakeMutex);
    if (_bakeRender) {
        _bakeRender->setAborted();
    }
}

void
LoopEnd::waitForBake()
{
    std::lock_guard<std::mutex> l(_bakeThreadMutex);

    if (!_bakeThread.joinable() || (_bakeThread.get_id() == std::this_thread::get_id())) {
        return;
    }
    _bakeThread.join();
}

void
LoopEnd::quitBackgroundWork(bool blocking)
{
    if (_baking.load()) {
        cancelBake();
    }
    if (blocking) {
        waitForBake();
    }
}

bool
LoopEnd::isBaking() const
{
    return _baking.load();
}

void
LoopEnd::onBakeFinished()
{
    ++_bakeGeneration;
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    node->markHashDirty();
    const AppInstancePtr app = getApp();
    if (app && qApp && (QThread::currentThread() == qApp->thread())) {
        app->renderAllViewers(true);
    }
}

StatusEnum
LoopEnd::crossFrameRegion(const RenderContextPtr& base,
                          int frame,
                          const RenderScale& scale,
                          ViewIdx view,
                          RectD* rod)
{
    const int start = crossFrameStart();

    if (frame < start) {
        return eStatusFailed;
    }
    LoopFrameSeries series;
    const RenderContextPtr restricted = crossFrameBase(base, getLoopName(), &series.contextKey);
    series.hash = getHash();
    series.view = view;
    series.mipmapLevel = scale.toMipmapLevel();
    // The series whose regions this thread is finding. Asked again inside, a region is one found
    // already; one that is not would be found from inside itself, without end.
    static thread_local std::vector<std::pair<const LoopEnd*, LoopFrameSeries>> finding;
    const std::pair<const LoopEnd*, LoopFrameSeries> self(this, series);
    const bool reentered = std::find(finding.begin(), finding.end(), self) != finding.end();
    int from = start;
    {
        QMutexLocker k(&_crossFrameMutex);
        if (_regionsHash != series.hash) {
            _crossFrameRegions.clear();
            _regionsHash = series.hash;
        }
        const std::map<int, RectD>& known = _crossFrameRegions[series];
        std::map<int, RectD>::const_iterator it = known.upper_bound(frame);
        if (it != known.begin()) {
            --it;
            if (it->first == frame) {
                *rod = it->second;

                return eStatusOK;
            }
            from = it->first + 1;
        }
    }
    if (reentered) {
        refreshCrossFrameMessage(eMessageTypeError,
                                 tr("Frame %1 of loop %2 was asked while the regions of the frames before it are found: inside "
                                    "a Cross Frame loop the body reads only the frame before, so a body node that changes "
                                    "loops.%2.frame cannot be rendered.")
                                     .arg(frame)
                                     .arg(QString::fromUtf8(getLoopName().c_str()))
                                     .toStdString());

        return eStatusFailed;
    }
    finding.push_back(self);
    struct FindingPop {
        std::vector<std::pair<const LoopEnd*, LoopFrameSeries>>* finding;
        ~FindingPop()
        {
            finding->pop_back();
        }
    } findingPop { &finding };
    // Frame j's region asks the LoopBegin's at j, which is frame j - 1's: known by then.
    for (int j = from; j <= frame; ++j) {
        RectD region;
        {
            ActionContextScope actions(true, restricted);
            bool isProjectFormat = false;
            if (getRegionOfDefinition_public(getRenderHash(), (double)j, scale, view, &region, &isProjectFormat) == eStatusFailed) {
                return eStatusFailed;
            }
        }
        QMutexLocker k(&_crossFrameMutex);
        if (_regionsHash == series.hash) {
            _crossFrameRegions[series][j] = region;
        }
        *rod = region;
    }

    return eStatusOK;
} // LoopEnd::crossFrameRegion

EffectInstance::RenderRoIRetCode
LoopEnd::crossFrameImage(const EffectInstance* consumer,
                         const RenderContextPtr& base,
                         int frame,
                         ViewIdx view,
                         const RenderScale& scale,
                         bool byPassCache,
                         ImagePtr* image,
                         bool fromDrivenFrame)
{
    CrossFrameOptions options;

    options.loadBaked = loadsBaked();
    options.fromDrivenFrame = fromDrivenFrame;

    return crossFrameImageWith(consumer, base, frame, view, scale, byPassCache, options, image);
}

EffectInstance::RenderRoIRetCode
LoopEnd::crossFrameImageWith(const EffectInstance* consumer,
                             const RenderContextPtr& base,
                             int frame,
                             ViewIdx view,
                             const RenderScale& scale,
                             bool byPassCache,
                             const CrossFrameOptions& options,
                             ImagePtr* image)
{
    image->reset();
    const int start = crossFrameStart();
    if (!consumer || !isCrossFrame() || (frame < start)) {
        return eRenderRoIRetCodeFailed;
    }
    LoopFrameSeries series;
    const RenderContextPtr restricted = crossFrameBase(base, getLoopName(), &series.contextKey);
    // Taken once: an edit made while the frames render does not mix generations in a series.
    series.hash = seriesHash(options.loadBaked);
    series.view = view;
    series.mipmapLevel = scale.toMipmapLevel();
    // Every series of the node shares the generation, baked or not, so none purges another's.
    const bool fromFiles = options.loadBaked && isBakedContext(base, view);
    _frameCache->purgeOtherGenerations(series.hash);
    *image = _frameCache->lookup(series, frame);
    if (*image) {
        return eRenderRoIRetCodeOk;
    }
    if (fromFiles) {
        *image = loadBakedFrame(restricted, frame, view, series.mipmapLevel);
        if (*image) {
            _frameCache->insert(series, start, frame, *image);

            return eRenderRoIRetCodeOk;
        }
    }

    const ParallelRenderArgsPtr frameArgs = consumer->getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    QThread* const self = QThread::currentThread();
    std::shared_ptr<CrossFrameChain> chain;
    int rendering = 0;
    bool stalled = false;
    {
        QMutexLocker k(&_crossFrameMutex);
        _crossFrameChains.erase(std::remove_if(_crossFrameChains.begin(), _crossFrameChains.end(), [](const std::shared_ptr<CrossFrameChain>& c) { return !c->driver && (c.use_count() == 1); }), _crossFrameChains.end());
        for (const std::shared_ptr<CrossFrameChain>& c : _crossFrameChains) {
            if (c->series == series) {
                chain = c;
                break;
            }
        }
        // The LoopBegin of the frame being rendered, on whichever thread renders it.
        if (chain && chain->driver && chain->image && (chain->frame == frame)) {
            *image = chain->image;

            return eRenderRoIRetCodeOk;
        }
        // Another frame, asked from inside the one being rendered: on its driving thread, or by
        // the body of a whole frame of the same render, on another one. Its render waits for
        // this one, so waiting for it would never end.
        if (chain && chain->driver && ((chain->driver == self) || (options.fromDrivenFrame && render && (chain->render.lock() == render)))) {
            stalled = true;
            rendering = chain->frame + 1;
        }
        if (!chain) {
            chain = std::make_shared<CrossFrameChain>();
            chain->series = series;
            _crossFrameChains.push_back(chain);
        }
    }
    if (stalled) {
        refreshCrossFrameMessage(eMessageTypeError,
                                 tr("Frame %1 of loop %2 was asked while frame %3 renders: inside a Cross Frame loop the body "
                                    "reads only the frame before, so a body node that changes loops.%2.frame cannot be rendered.")
                                     .arg(frame)
                                     .arg(QString::fromUtf8(getLoopName().c_str()))
                                     .arg(rendering)
                                     .toStdString());

        return eRenderRoIRetCodeFailed;
    }

    while (!chain->driving.tryLock(50)) {
        if (consumer->aborted()) {
            return eRenderRoIRetCodeAborted;
        }
    }
    struct DrivingUnlock {
        QMutex* mutex;
        ~DrivingUnlock()
        {
            mutex->unlock();
        }
    } drivingUnlock { &chain->driving };

    // Another render may have rendered it meanwhile.
    *image = _frameCache->lookup(series, frame);
    if (*image) {
        return eRenderRoIRetCodeOk;
    }
    int from = start;
    ImagePtr previous;
    int found = 0;
    if ((frame > start) && _frameCache->nearestBefore(series, frame, &found, &previous) && (found >= start)) {
        from = found + 1;
    } else {
        previous.reset();
    }
    if (fromFiles) {
        // A later frame baked than any in RAM: the frames past the bake follow from it.
        for (int j = frame - 1; j >= from; --j) {
            ImagePtr baked = loadBakedFrame(restricted, j, view, series.mipmapLevel);
            if (baked) {
                _frameCache->insert(series, start, j, baked);
                previous = baked;
                from = j + 1;
                break;
            }
        }
    }
    {
        QMutexLocker k(&_crossFrameMutex);
        chain->driver = self;
        chain->render = render;
    }
    struct DriverReset {
        QMutex* mutex;
        CrossFrameChain* chain;
        ~DriverReset()
        {
            QMutexLocker k(mutex);
            chain->driver = 0;
            chain->render.reset();
            chain->image.reset();
        }
    } driverReset { &_crossFrameMutex, chain.get() };

    const int total = frame - from + 1;
    ProgressScope progress(this, false);
    // A bake shows its own progress, which this run's would replace.
    if (options.showProgress && (total > 2) && !_baking.load()) {
        progress.start(tr("Rendering frames %1 to %2 of the cross-frame loop").arg(from).arg(frame).toStdString());
    }
    for (int j = from; j <= frame; ++j) {
        if (consumer->aborted()) {
            return eRenderRoIRetCodeAborted;
        }
        {
            QMutexLocker k(&_crossFrameMutex);
            chain->frame = j - 1;
            chain->image = previous;
        }
        ImagePtr rendered;
        const RenderRoIRetCode code = renderCrossFrame(consumer, restricted, j, view, scale, byPassCache, &rendered);
        if (code != eRenderRoIRetCodeOk) {
            return code;
        }
        _frameCache->insert(series, start, j, rendered);
        previous = rendered;
        if (!progress.update((double)(j - from + 1) / (double)total)) {
            // Cancelled: the frames rendered so far are kept, this one is not output.
            return eRenderRoIRetCodeFailed;
        }
    }
    *image = previous;
    refreshCrossFrameMessage(eMessageTypeError, std::string());

    return eRenderRoIRetCodeOk;
} // LoopEnd::crossFrameImageWith

EffectInstance::RenderRoIRetCode
LoopEnd::renderCrossFrame(const EffectInstance* consumer,
                          const RenderContextPtr& base,
                          int frame,
                          ViewIdx view,
                          const RenderScale& scale,
                          bool byPassCache,
                          ImagePtr* image)
{
    image->reset();
    const NodePtr tailNode = getNode()->getInput(0);
    const EffectInstancePtr tail = tailNode ? tailNode->getEffectInstance() : EffectInstancePtr();
    const double time = (double)frame;
    const unsigned int mipmapLevel = scale.toMipmapLevel();
    Resolved resolved;
    {
        ActionContextScope actions(true, base);
        resolved = resolveAt(time);
    }
    if (!tail || (!resolved.message.empty() && (resolved.messageType == eMessageTypeError))) {
        return eRenderRoIRetCodeFailed;
    }
    ImageLayerDesc layer;
    double par = 1.;
    crossFrameLayer(base, time, view, &layer, &par);
    // The whole region of definition, unclipped: what leaves the format comes back.
    RectD window;
    if (crossFrameRegion(base, frame, scale, view, &window) == eStatusFailed) {
        return eRenderRoIRetCodeFailed;
    }
    RectI bounds = window.toPixelEnclosing(mipmapLevel, par);
    if (bounds.isNull()) {
        window = RectD(0., 0., 1., 1.);
        bounds = window.toPixelEnclosing(mipmapLevel, par);
    }
    const int nComps = layer.getNumComponents();
    const int alphaIndex = alphaIndexOf(layer);
    const std::size_t rowSize = (std::size_t)bounds.width() * nComps;
    KnobChoicePtr operationKnob = _operation.lock();
    const LoopFold::OperationEnum operation = (resolved.singlePass >= 0) ? LoopFold::eOperationSum
        : operationKnob                                                  ? (LoopFold::OperationEnum)operationKnob->getValue()
                                                                         : LoopFold::eOperationMean;
    const bool runs = resolved.message.empty() && (resolved.folded > 0);
    std::vector<float> acc(rowSize * bounds.height(), runs ? LoopFold::initialValue(operation) : 0.f);

    // As render() folds, over the whole window.
    auto foldIn = [&](const ImagePtr& src) {
        const bool usable = src && (src->getBitDepth() == eImageBitDepthFloat);
        const int srcComps = usable ? (int)src->getComponentsCount() : 0;
        const RectI covered = usable ? bounds.intersect(src->getBounds()) : RectI();
        Image::ReadAccess access = usable ? src->getReadRights() : Image::ReadAccess(NULL);
        for (int y = bounds.y1; y < bounds.y2; ++y) {
            const bool rowCovered = !covered.isNull() && (y >= covered.y1) && (y < covered.y2);
            const float* srcRow = rowCovered ? (const float*)access.pixelAt(covered.x1, y) : NULL;
            LoopFold::foldRow(operation, srcRow, srcComps, covered.x1, covered.x2, &acc[(std::size_t)(y - bounds.y1) * rowSize], nComps, alphaIndex, bounds.x1, bounds.x2);
        }
    };
    if (runs) {
        const std::vector<Iteration> iterations = foldedIterations(resolved, base, time);
        if (resolved.feedback) {
            FeedbackStep last;
            last.tail = tailNode;
            last.context = iterations.front().context;
            last.time = iterations.front().time;
            last.iteration = resolved.singlePass;
            last.count = resolved.count;
            ImagePtr output;
            const RenderRoIRetCode code = feedbackImage(consumer, last, view, scale, byPassCache, &output, true /*wholeRegion*/);
            if (code != eRenderRoIRetCodeOk) {
                return code;
            }
            foldIn(asFoldInput(output, bounds, layer));
        } else {
            // One iteration image at a time, as render() pulls them.
            for (int k = 0; k < resolved.folded; ++k) {
                if (consumer->aborted()) {
                    return eRenderRoIRetCodeAborted;
                }
                const Iteration& iteration = iterations[iterationOfStep(k, resolved)];
                ImagePtr src;
                {
                    InputContextScope scope(consumer, iteration.context);
                    InputContextArgs tailContext(consumer, tail, -1, iteration.time, view);
                    RenderRoIArgs tailArgs(iteration.time,
                                           scale,
                                           mipmapLevel,
                                           view,
                                           byPassCache,
                                           bounds,
                                           RectD(),
                                           std::list<ImageLayerDesc>(1, layer),
                                           eImageBitDepthFloat,
                                           false,
                                           consumer,
                                           eStorageModeRAM,
                                           iteration.time);
                    std::map<ImageLayerDesc, ImagePtr> images;
                    const RenderRoIRetCode code = renderInputOrTakeFromStore(tail, -1, &tailArgs, &images, consumer, &tailContext);
                    if (code != eRenderRoIRetCodeOk) {
                        return code;
                    }
                    if (!images.empty()) {
                        src = images.begin()->second;
                    }
                }
                foldIn(asFoldInput(src, bounds, layer));
            }
        }
        LoopFold::finishRow(operation, resolved.folded, acc.data(), acc.size());
    }

    ImagePtr out = std::make_shared<Image>(layer, window, bounds, mipmapLevel, par, eImageBitDepthFloat, eImageFieldingOrderNone, false);
    {
        Image::WriteAccess access(out.get());
        for (int y = bounds.y1; y < bounds.y2; ++y) {
            float* dstPix = (float*)access.pixelAt(bounds.x1, y);
            if (!dstPix) {
                return eRenderRoIRetCodeFailed;
            }
            const float* accRow = &acc[(std::size_t)(y - bounds.y1) * rowSize];
            std::copy(accRow, accRow + rowSize, dstPix);
        }
    }
    *image = out;

    return eRenderRoIRetCodeOk;
} // LoopEnd::renderCrossFrame

bool
LoopEnd::feedbackStepBefore(const RenderContextPtr& context,
                            double time,
                            FeedbackStep* previous) const
{
    if (!context || !isFeedback()) {
        return false;
    }
    const Resolved resolved = resolve();
    if (!resolved.message.empty() || resolved.loopName.empty()) {
        return false;
    }
    const RenderContextValue* tValue = context->find(RenderContextName::loops(resolved.loopName, "t"));
    const RenderContextValue* countValue = context->find(RenderContextName::loops(resolved.loopName, "count"));
    const RenderContextValue* frameValue = context->find(RenderContextName::loops(resolved.loopName, "frame"));
    const double* t = tValue ? std::get_if<double>(tValue) : 0;
    const std::int64_t* count = countValue ? std::get_if<std::int64_t>(countValue) : 0;
    const double* frame = frameValue ? std::get_if<double>(frameValue) : 0;
    if (!t || !count || !frame || (*count <= 1)) {
        return false;
    }
    const int k = (int)std::llround(*t * (double)(*count - 1));
    if ((k <= 0) || (k >= *count)) {
        return false;
    }
    previous->tail = getNode()->getInput(0);
    if (!previous->tail) {
        return false;
    }
    double previousFrame = 0.;
    resolved.iterationFrom(k, *frame, time, k - 1, &previousFrame, &previous->time);
    previous->context = iterationContext(context, resolved.loopName, k - 1, (int)*count, resolved.start, resolved.step, previousFrame);
    previous->iteration = k - 1;
    previous->count = (int)*count;

    return true;
}

void
LoopEnd::appendFeedbackKnobsHash(ContentHasher& h) const
{
    const KnobIPtr knobs[] = {
        _mode.lock(),
        _singlePass.lock(),
        _singlePassIteration.lock(),
        _iterateOver.lock(),
        _iterations.lock(),
        _start.lock(),
        _step.lock(),
        _framesBefore.lock(),
        _framesAfter.lock(),
        _frameStep.lock(),
        _stopCondition.lock(),
        _maxIterations.lock(),
        _passThroughBegins.lock(),
    };

    for (const KnobIPtr& knob : knobs) {
        h.appendBool(bool(knob));
        if (knob) {
            knob->appendContentHash(h);
        }
    }
}

EffectInstance::RenderRoIRetCode
LoopEnd::feedbackImage(const EffectInstance* consumer,
                       const FeedbackStep& step,
                       ViewIdx view,
                       const RenderScale& scale,
                       bool byPassCache,
                       ImagePtr* image,
                       bool wholeRegion)
{
    image->reset();
    const Resolved resolved = resolve();
    const EffectInstancePtr tail = step.tail ? step.tail->getEffectInstance() : EffectInstancePtr();
    if (!consumer || !resolved.message.empty() || resolved.loopName.empty() || !tail || !step.context || (step.iteration < 0) || (step.iteration >= step.count)) {
        return eRenderRoIRetCodeFailed;
    }
    const RenderContextValue* frameValue = step.context->find(RenderContextName::loops(resolved.loopName, "frame"));
    const double* frame = frameValue ? std::get_if<double>(frameValue) : 0;
    if (!frame) {
        return eRenderRoIRetCodeFailed;
    }
    const unsigned int mipmapLevel = scale.toMipmapLevel();
    // Iteration j of the chain step belongs to, under the variables step.context sets besides it.
    auto iterationAt = [&](int j, double* time) {
        double frameJ = 0.;
        resolved.iterationFrom(step.iteration, *frame, step.time, j, &frameJ, time);

        return iterationContext(step.context, resolved.loopName, j, step.count, resolved.start, resolved.step, frameJ);
    };
    double time0 = 0.;
    const U64 contextKey = restrictContextToNode(iterationAt(0, &time0), step.tail, 0);
    const ParallelRenderArgsPtr frameArgs = consumer ? consumer->getFrameArgs() : ParallelRenderArgsPtr();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    QThread* const self = QThread::currentThread();

    // A chain is owned by its render, so its image goes when the render ends; one outside any
    // render is only shared with the renders it drives itself, which own it meanwhile.
    std::shared_ptr<FeedbackChain> chain;
    {
        QMutexLocker k(&_feedbackMutex);
        _feedbackChains.erase(std::remove_if(_feedbackChains.begin(), _feedbackChains.end(), [](const std::weak_ptr<FeedbackChain>& c) { return c.expired(); }), _feedbackChains.end());
        for (const std::weak_ptr<FeedbackChain>& weak : _feedbackChains) {
            std::shared_ptr<FeedbackChain> c = weak.lock();
            if (c && (c->contextKey == contextKey) && (c->time == time0) && (c->view == view) && (c->mipmapLevel == mipmapLevel) && (render ? (c->render.lock() == render) : (c->render.expired() && c->driver))) {
                chain = std::move(c);
                break;
            }
        }
        if (chain && (chain->iteration == step.iteration)) {
            *image = chain->image;

            return eRenderRoIRetCodeOk;
        }
        if (chain && (chain->driver == self)) {
            // Only the last iteration is kept: asking its own chain for another one while rendering
            // it would start the chain over below itself.
            return eRenderRoIRetCodeFailed;
        }
        if (!chain) {
            chain = std::make_shared<FeedbackChain>();
            chain->render = render;
            chain->contextKey = contextKey;
            chain->time = time0;
            chain->view = view;
            chain->mipmapLevel = mipmapLevel;
            // A whole-region chain is let go once driven, so its render does not keep it.
            if (render && !wholeRegion) {
                render->keepAliveWithRender(chain);
            }
            _feedbackChains.push_back(chain);
        }
    }

    QMutexLocker driving(&chain->driving);
    int first;
    {
        QMutexLocker k(&_feedbackMutex);
        if (chain->iteration == step.iteration) {
            *image = chain->image;

            return eRenderRoIRetCodeOk;
        }
        first = (chain->iteration < step.iteration) ? chain->iteration + 1 : 0;
        chain->driver = self;
    }
    struct DriverReset {
        QMutex* mutex;
        std::vector<std::weak_ptr<FeedbackChain>>* chains;
        std::shared_ptr<FeedbackChain> chain;
        // A whole-region chain is driven once, for a cross-frame frame: then it is let go.
        bool release;
        ~DriverReset()
        {
            QMutexLocker k(mutex);
            chain->driver = 0;
            if (release) {
                const std::shared_ptr<FeedbackChain>& self = chain;
                chains->erase(std::remove_if(chains->begin(), chains->end(), [&self](const std::weak_ptr<FeedbackChain>& c) { return c.expired() || (c.lock() == self); }), chains->end());
            }
        }
    } driverReset { &_feedbackMutex, &_feedbackChains, chain, wholeRegion };

    ImagePtr last;
    for (int j = first; j <= step.iteration; ++j) {
        if (consumer->aborted()) {
            return eRenderRoIRetCodeAborted;
        }
        double time = 0.;
        const RenderContextPtr context = iterationAt(j, &time);
        ImagePtr rendered;
        {
            InputContextScope scope(consumer, context);
            InputContextArgs tailContext(consumer, tail, -1, time, view);
            ImageLayerDesc layer, pairedLayer;
            ImageBitDepthEnum depth = eImageBitDepthFloat;
            double par = 1.;
            {
                ActionContextScope actions(true, context);
                NodeMetadataConstPtr metadata = tail->getRenderMetadata(time, view);
                if (metadata) {
                    getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
                    depth = metadata->getBitDepth(-1);
                    par = metadata->getPixelAspectRatio(-1);
                }
            }
            RectI roi;
            const ParallelRenderArgsPtr& planned = tailContext.args();
            if (wholeRegion || !planned || !planned->request || !planned->request->getFrameViewPixelRoI(time, view, mipmapLevel, &roi)) {
                // Not planned: the whole of the iteration.
                ActionContextScope actions(true, context);
                RectD region;
                bool isProjectFormat = false;
                if (tail->getRegionOfDefinition_public(tail->getRenderHash(), time, scale, view, &region, &isProjectFormat) == eStatusFailed) {
                    return eRenderRoIRetCodeFailed;
                }
                roi = region.toPixelEnclosing(mipmapLevel, par);
            }
            if ((layer.getNumComponents() > 0) && !roi.isNull()) {
                RenderRoIArgs tailArgs(time,
                                       scale,
                                       mipmapLevel,
                                       view,
                                       byPassCache,
                                       roi,
                                       RectD(),
                                       std::list<ImageLayerDesc>(1, layer),
                                       depth,
                                       false,
                                       consumer,
                                       eStorageModeRAM,
                                       time);
                std::map<ImageLayerDesc, ImagePtr> images;
                const RenderRoIRetCode code = renderInputOrTakeFromStore(tail, -1, &tailArgs, &images, consumer, &tailContext);
                if (code != eRenderRoIRetCodeOk) {
                    return code;
                }
                if (!images.empty()) {
                    rendered = images.begin()->second;
                }
            }
        }
        QMutexLocker k(&_feedbackMutex);
        chain->iteration = j;
        chain->image = rendered;
        last = rendered;
    }
    *image = last;

    return eRenderRoIRetCodeOk;
} // LoopEnd::feedbackImage

void
LoopEnd::appendExtraHashDependents(std::vector<NodePtr>* dependents) const
{
    // A Feedback LoopBegin folds in this node's knobs, and in any mode whether it is in Feedback.
    std::string error;
    const std::vector<NodePtr> begins = findLoopBegins(&error);

    dependents->insert(dependents->end(), begins.begin(), begins.end());
}

bool
LoopEnd::isLoopEnd(const NodePtr& node)
{
    return node && (node->getPluginID() == PLUGINID_NATRON_LOOPEND);
}

RenderContextPtr
LoopEnd::iterationContext(const RenderContextPtr& base,
                          const std::string& loopName,
                          int k,
                          int count,
                          int start,
                          int step,
                          double frame)
{
    const std::int64_t iteration = (std::int64_t)start + (std::int64_t)k * step;
    const double t = (count > 1) ? (double)k / (double)(count - 1) : 0.;
    RenderContext::Builder builder(base);

    // The loop's own loops.<name>.* stay visible under a nested loop's loop.*.
    builder.set(RenderContextName::loop("iteration"), iteration)
        .set(RenderContextName::loop("count"), (std::int64_t)count)
        .set(RenderContextName::loop("t"), t)
        .set(RenderContextName::loop("frame"), frame)
        .set(RenderContextName::loops(loopName, "iteration"), iteration)
        .set(RenderContextName::loops(loopName, "count"), (std::int64_t)count)
        .set(RenderContextName::loops(loopName, "t"), t)
        .set(RenderContextName::loops(loopName, "frame"), frame);

    return builder.build();
}

std::vector<NodePtr>
LoopEnd::enclosingLoopEnds(const NodePtr& node)
{
    std::vector<NodePtr> ends;
    std::set<Node*> seen;
    std::vector<NodePtr> from;

    if (node) {
        from.push_back(node);
    }
    while (!from.empty()) {
        std::vector<NodePtr> next;
        for (const NodePtr& start : from) {
            std::set<Node*> found;
            collectPairedEnds(start, &found);
            for (Node* end : found) {
                if (seen.insert(end).second) {
                    next.push_back(end->shared_from_this());
                }
            }
        }
        // The walk collects a set of pointers: sort each level for a stable order.
        std::sort(next.begin(), next.end(), [](const NodePtr& a, const NodePtr& b) {
            return a->getScriptName_mt_safe() < b->getScriptName_mt_safe();
        });
        ends.insert(ends.end(), next.begin(), next.end());
        from.swap(next);
    }

    return ends;
}

std::vector<NodePtr>
LoopEnd::bodyNodes() const
{
    std::vector<NodePtr> body;
    const NodePtr self = getNode();
    const NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();

    if (!group) {
        return body;
    }
    const NodesList nodes = group->getNodes();
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (*it == self) {
            continue;
        }
        const std::vector<NodePtr> ends = enclosingLoopEnds(*it);
        if (std::find(ends.begin(), ends.end(), self) != ends.end()) {
            body.push_back(*it);
        }
    }

    return body;
}

std::string
LoopEnd::getLoopName() const
{
    return resolve().loopName;
}

std::vector<NodePtr>
LoopEnd::getLoopBegins() const
{
    std::string error;

    return findLoopBegins(&error);
}

std::vector<NodePtr>
LoopEnd::getFeedbackBegins() const
{
    return isFeedback() ? feedsBackBegins() : std::vector<NodePtr>();
}

std::vector<NodePtr>
LoopEnd::getChainingBegins() const
{
    return (isFeedback() || isCrossFrame()) ? feedsBackBegins() : std::vector<NodePtr>();
}

std::vector<NodePtr>
LoopEnd::feedsBackBegins() const
{
    std::vector<NodePtr> begins;
    std::string error;
    const std::vector<NodePtr> paired = findLoopBegins(&error);

    for (const NodePtr& node : paired) {
        if (feedsBack(node)) {
            begins.push_back(node);
        }
    }

    return begins;
}

std::vector<std::string>
LoopEnd::getPassThroughBeginNames() const
{
    std::vector<std::string> names;
    KnobStringPtr knob = _passThroughBegins.lock();

    if (!knob) {
        return names;
    }
    const std::string value = knob->getValue();
    std::size_t from = 0;
    while (from <= value.size()) {
        std::size_t to = value.find('\n', from);
        if (to == std::string::npos) {
            to = value.size();
        }
        if (to > from) {
            names.push_back(value.substr(from, to - from));
        }
        from = to + 1;
    }

    return names;
}

bool
LoopEnd::feedsBack(const NodePtr& begin) const
{
    if (!begin) {
        return false;
    }
    const std::vector<std::string> passThrough = getPassThroughBeginNames();

    return std::find(passThrough.begin(), passThrough.end(), begin->getScriptName_mt_safe()) == passThrough.end();
}

std::string
LoopEnd::encodePassThroughBeginNames(std::vector<std::string> names)
{
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    std::string value;
    for (const std::string& each : names) {
        if (each.empty()) {
            continue;
        }
        if (!value.empty()) {
            value += '\n';
        }
        value += each;
    }

    return value;
}

void
LoopEnd::setPassThroughBeginNames(const std::vector<std::string>& names)
{
    KnobStringPtr knob = _passThroughBegins.lock();

    if (!knob) {
        return;
    }
    const std::string value = encodePassThroughBeginNames(names);
    if (value != knob->getValue()) {
        knob->setValue(value);
    }
}

void
LoopEnd::setFeedsBack(const NodePtr& begin,
                      bool feedsBack)
{
    if (!begin) {
        return;
    }
    const std::string name = begin->getScriptName_mt_safe();
    std::vector<std::string> names = getPassThroughBeginNames();
    const std::vector<std::string>::iterator found = std::find(names.begin(), names.end(), name);
    if (feedsBack == (found == names.end())) {
        return;
    }
    if (feedsBack) {
        names.erase(found);
    } else {
        names.push_back(name);
    }
    setPassThroughBeginNames(names);
}

void
LoopEnd::onLoopBeginRenamed(const NodePtr& begin,
                            const std::string& oldName)
{
    if (!LoopBegin::isLoopBegin(begin) || !anyExists()) {
        return;
    }
    std::shared_ptr<LoopEnd> end = pairedEndOf(begin);
    if (!end) {
        return;
    }
    std::vector<std::string> names = end->getPassThroughBeginNames();
    const std::vector<std::string>::iterator found = std::find(names.begin(), names.end(), oldName);
    if (found == names.end()) {
        return;
    }
    *found = begin->getScriptName_mt_safe();
    end->setPassThroughBeginNames(names);
}

std::string
LoopEnd::getLoopNameError() const
{
    const std::string name = loopNameOf(getNode());

    if (!isLoopNameIdentifier(name)) {
        return tr("The loop name \"%1\" is not valid: use letters, digits and underscores, not starting with a digit.")
            .arg(QString::fromUtf8(name.c_str()))
            .toStdString();
    }
    const std::vector<NodePtr> others = cachedOtherLoopEnds();
    for (std::vector<NodePtr>::const_iterator it = others.begin(); it != others.end(); ++it) {
        if (loopNameOf(*it) == name) {
            return tr("Another LoopEnd in this group, %1, is also named \"%2\".")
                .arg(QString::fromUtf8((*it)->getScriptName_mt_safe().c_str()))
                .arg(QString::fromUtf8(name.c_str()))
                .toStdString();
        }
    }

    return std::string();
}

RenderContextPtr
LoopEnd::previewContext(const RenderContextPtr& base,
                        double time) const
{
    const Resolved resolved = resolve();
    KnobIntPtr singlePassIteration = _singlePassIteration.lock();

    if (resolved.loopName.empty() || (resolved.count <= 0) || !singlePassIteration) {
        return base;
    }
    const int k = std::max(0, std::min(resolved.count - 1, singlePassIteration->getValue()));
    const double frame = time + resolved.offset(k);

    return iterationContext(base ? base : RenderContext::empty(), resolved.loopName, k, resolved.count, resolved.start, resolved.step, frame);
}

RenderContextPtr
LoopEnd::previewContextOf(const NodePtr& node,
                          double time)
{
    const std::vector<NodePtr> ends = enclosingLoopEnds(node);
    RenderContextPtr context;

    for (std::vector<NodePtr>::const_reverse_iterator it = ends.rbegin(); it != ends.rend(); ++it) {
        const LoopEnd* end = dynamic_cast<const LoopEnd*>((*it)->getEffectInstance().get());
        if (end) {
            context = end->previewContext(context, time);
        }
    }

    return context;
}

void
LoopEnd::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr name = createKnob<KnobString>(tr("Name"));
    name->setName(kLoopEndParamName);
    name->setAnimationEnabled(false);
    name->setDefaultValue("loop1");
    name->setHintToolTip(tr("The loop's name, whichever of its LoopBegins the body starts from. A loop nested in "
                            "this one sees this loop's variables as loops.<name>.iteration, loops.<name>.count, "
                            "loops.<name>.t and loops.<name>.frame. Unique within the group."));
    page->addKnob(name);
    _name = name;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kLoopEndParamMode);
    mode->setAnimationEnabled(false);
    mode->setHintToolTip(tr("How the iterations become the output."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLoopEndParamModeAccumulate, tr("Accumulate").toStdString(),
                                       tr("Renders every iteration from the LoopBegin's input and folds them together with the Operation.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamModeFeedback, tr("Feedback").toStdString(),
                                       tr("Each iteration's LoopBegins with Feedback on output the iteration before it, the first "
                                          "one their input; the output is the last iteration.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamModeMapBlend, tr("Map Blend").toStdString(),
                                       tr("Each pixel blends the iterations its Map value falls between, the first at "
                                          "Map 0 and the last at Map 1; an iteration no pixel of a region reads is not "
                                          "rendered there.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue(0);
    page->addKnob(mode);
    _mode = mode;

    KnobChoicePtr interpolation = createKnob<KnobChoice>(tr("Interpolation"));
    interpolation->setName(kLoopEndParamInterpolation);
    interpolation->setAnimationEnabled(false);
    interpolation->setHintToolTip(tr("How Map Blend blends the iterations around a pixel's Map value."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLoopEndParamInterpolationLinear, tr("Linear").toStdString(),
                                       tr("The two iterations either side, in proportion to how close the Map value is to each.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamInterpolationCubic, tr("Cubic").toStdString(),
                                       tr("A Catmull-Rom curve through the four nearest iterations, held on the first and "
                                          "last at the ends: smoother across levels, and it may overshoot them.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamInterpolationNearest, tr("Nearest").toStdString(),
                                       tr("The iteration nearest the Map value, unblended.").toStdString()));
        interpolation->populateChoices(options);
    }
    interpolation->setDefaultValue(0);
    page->addKnob(interpolation);
    _interpolation = interpolation;

    KnobStringPtr levelSpacing = createKnob<KnobString>(tr("Level Spacing"));
    levelSpacing->setName(kLoopEndParamLevelSpacing);
    levelSpacing->setHintToolTip(tr("How far apart in Map value the iterations sit under Map Blend: 1 / (Iterations - 1)."));
    levelSpacing->setAsLabel();
    levelSpacing->setAnimationEnabled(false);
    levelSpacing->setEvaluateOnChange(false);
    levelSpacing->setIsPersistent(false);
    levelSpacing->setHashExempt(true);
    page->addKnob(levelSpacing);
    _levelSpacing = levelSpacing;

    _map.createKnobs(this, page, kMapLevelKnobHints);
    _map.declareLayerKnob(getNode(), kLoopEndInputMap);

    // Shown as a list of the loop's LoopBegins to tick; it holds the ones left unticked, so a
    // LoopBegin newly wired in feeds back.
    KnobStringPtr passThroughBegins = createKnob<KnobString>(tr("Feedback Loop Begins"));
    passThroughBegins->setName(kLoopEndParamPassThroughBegins);
    passThroughBegins->setAnimationEnabled(false);
    passThroughBegins->setDefaultValue(std::string());
    passThroughBegins->setHintToolTip(tr("Which of the loop's LoopBegins output the iteration before under Feedback, "
                                         "and the frame before under Cross Frame. An unticked one passes its input "
                                         "through at every iteration and frame, which brings an unchanging source into "
                                         "the body. Shown when several LoopBegins open the loop."));
    page->addKnob(passThroughBegins);
    _passThroughBegins = passThroughBegins;

    KnobBoolPtr singlePass = createKnob<KnobBool>(tr("Single Pass"));
    singlePass->setName(kLoopEndParamSinglePass);
    singlePass->setAnimationEnabled(false);
    singlePass->setHintToolTip(tr("Outputs the iteration Single Pass Iteration names rather than the whole loop: unfolded "
                                  "under Accumulate, and under Feedback after the iterations before it."));
    singlePass->setDefaultValue(false);
    page->addKnob(singlePass);
    _singlePass = singlePass;

    KnobIntPtr singlePassIteration = createKnob<KnobInt>(tr("Single Pass Iteration"));
    singlePassIteration->setName(kLoopEndParamSinglePassIteration);
    singlePassIteration->setAnimationEnabled(false);
    singlePassIteration->setHintToolTip(tr("The iteration Single Pass outputs, counted from 0: its loop variables are "
                                           "the ones it has in the whole loop. Past the last iteration is an error. "
                                           "With Single Pass on or off, the knobs of the body show their driven values at "
                                           "this iteration, the last one when it is past it."));
    singlePassIteration->setMinimum(0);
    singlePassIteration->setDisplayMinimum(0);
    singlePassIteration->setDisplayMaximum(64);
    singlePassIteration->setDefaultValue(0);
    page->addKnob(singlePassIteration);
    _singlePassIteration = singlePassIteration;

    KnobChoicePtr operation = createKnob<KnobChoice>(tr("Operation"));
    operation->setName(kLoopEndParamOperation);
    operation->setAnimationEnabled(false);
    operation->setHintToolTip(tr("How Accumulate folds the iterations together, per pixel and channel."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLoopEndParamOperationMean, tr("Mean").toStdString(), tr("The average of the iterations.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamOperationSum, tr("Sum").toStdString(), tr("The sum of the iterations.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamOperationMin, tr("Min").toStdString(), tr("The smallest value any iteration has.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamOperationMax, tr("Max").toStdString(), tr("The largest value any iteration has.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamOperationOver, tr("Over").toStdString(), tr("Each iteration over the ones before it.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamOperationUnder, tr("Under").toStdString(), tr("Each iteration under the ones before it.").toStdString()));
        operation->populateChoices(options);
    }
    operation->setDefaultValue((int)LoopFold::eOperationMean);
    page->addKnob(operation);
    _operation = operation;

    KnobBoolPtr reverseOrder = createKnob<KnobBool>(tr("Reverse Order"));
    reverseOrder->setName(kLoopEndParamReverseOrder);
    reverseOrder->setAnimationEnabled(false);
    reverseOrder->setHintToolTip(tr("Folds the iterations from the last to the first, so with Over the first iteration ends on top."));
    reverseOrder->setDefaultValue(false);
    page->addKnob(reverseOrder);
    _reverseOrder = reverseOrder;

    KnobChoicePtr iterateOver = createKnob<KnobChoice>(tr("Iterate Over"));
    iterateOver->setName(kLoopEndParamIterateOver);
    iterateOver->setAnimationEnabled(false);
    iterateOver->setHintToolTip(tr("What the iterations step through."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLoopEndParamIterateOverCount, tr("Count").toStdString(),
                                       tr("Iterations iterations, all at the current frame.").toStdString()));
        options.push_back(ChoiceOption(kLoopEndParamIterateOverFrames, tr("Frames").toStdString(),
                                       tr("One iteration per frame of a range relative to the current frame, the body rendered at that frame.").toStdString()));
        iterateOver->populateChoices(options);
    }
    iterateOver->setDefaultValue(0);
    page->addKnob(iterateOver);
    _iterateOver = iterateOver;

    KnobIntPtr iterations = createKnob<KnobInt>(tr("Iterations"));
    iterations->setName(kLoopEndParamIterations);
    iterations->setAnimationEnabled(false);
    iterations->setHintToolTip(tr("How many times the body is rendered. 0 outputs black."));
    iterations->setMinimum(0);
    iterations->setMaximum(kContextCountWarningThreshold);
    iterations->setDisplayMinimum(1);
    iterations->setDisplayMaximum(64);
    iterations->setDefaultValue(4);
    page->addKnob(iterations);
    _iterations = iterations;

    KnobIntPtr start = createKnob<KnobInt>(tr("Start"));
    start->setName(kLoopEndParamStart);
    start->setAnimationEnabled(false);
    start->setHintToolTip(tr("loop.iteration at the first iteration."));
    start->setDisplayMinimum(0);
    start->setDisplayMaximum(100);
    start->setDefaultValue(0);
    page->addKnob(start);
    _start = start;

    KnobIntPtr step = createKnob<KnobInt>(tr("Step"));
    step->setName(kLoopEndParamStep);
    step->setAnimationEnabled(false);
    step->setHintToolTip(tr("What loop.iteration goes up by from one iteration to the next."));
    step->setDisplayMinimum(1);
    step->setDisplayMaximum(10);
    step->setDefaultValue(1);
    page->addKnob(step);
    _step = step;

    KnobDoublePtr framesBefore = createKnob<KnobDouble>(tr("Frames Before"));
    framesBefore->setName(kLoopEndParamFramesBefore);
    framesBefore->setAnimationEnabled(false);
    framesBefore->setHintToolTip(tr("How far before the current frame the first iteration renders the body, in frames. "
                                    "Fractional values render subframes: 0.5 starts half a frame before."));
    framesBefore->setMinimum(0.);
    framesBefore->setDisplayMinimum(0.);
    framesBefore->setDisplayMaximum(10.);
    framesBefore->setIncrement(0.1);
    framesBefore->setDecimals(3);
    framesBefore->setDefaultValue(2.);
    page->addKnob(framesBefore);
    _framesBefore = framesBefore;

    KnobDoublePtr framesAfter = createKnob<KnobDouble>(tr("Frames After"));
    framesAfter->setName(kLoopEndParamFramesAfter);
    framesAfter->setAnimationEnabled(false);
    framesAfter->setHintToolTip(tr("How far after the current frame the last iteration renders the body, in frames. "
                                   "Fractional values render subframes."));
    framesAfter->setMinimum(0.);
    framesAfter->setDisplayMinimum(0.);
    framesAfter->setDisplayMaximum(10.);
    framesAfter->setIncrement(0.1);
    framesAfter->setDecimals(3);
    framesAfter->setDefaultValue(2.);
    page->addKnob(framesAfter);
    _framesAfter = framesAfter;

    KnobDoublePtr frameStep = createKnob<KnobDouble>(tr("Frame Step"));
    frameStep->setName(kLoopEndParamFrameStep);
    frameStep->setAnimationEnabled(false);
    frameStep->setHintToolTip(tr("How many frames apart the iterations render the body, from Frames Before the current "
                                 "frame to Frames After it, both included. A fraction renders subframes: Frames Before "
                                 "0.5, Frames After 0 and Frame Step 0.1 render the body at f - 0.5, f - 0.4, ..., f, "
                                 "6 iterations. An input that only has whole frames, such as an image sequence, "
                                 "holds each frame up to the next one."));
    frameStep->setMinimum(kLoopEndMinFrameStep);
    frameStep->setDisplayMinimum(0.1);
    frameStep->setDisplayMaximum(10.);
    frameStep->setIncrement(0.1);
    frameStep->setDecimals(3);
    frameStep->setDefaultValue(1.);
    page->addKnob(frameStep);
    _frameStep = frameStep;

    KnobBoolPtr crossFrame = createKnob<KnobBool>(tr("Cross Frame"));
    crossFrame->setName(kLoopEndParamCrossFrame);
    crossFrame->setAnimationEnabled(false);
    crossFrame->setHintToolTip(tr("After Start Frame, the LoopBegins that feed back output this node's output at "
                                  "the frame before instead of their input: under Accumulate at every iteration, under "
                                  "Feedback at the first. With several LoopBegins, the ones Feedback Loop Begins leaves "
                                  "unticked pass their input through. "
                                  "A trail or a simulation builds up from Start Frame, the iterations of each "
                                  "frame being its substeps. Each frame's output is kept in RAM, whole, beyond the "
                                  "format when it reaches past it; a frame not kept is rendered from the latest one "
                                  "kept before it, or from Start Frame. At Start Frame and before it, the LoopBegins "
                                  "output their input."));
    crossFrame->setDefaultValue(false);
    page->addKnob(crossFrame);
    _crossFrame = crossFrame;

    KnobIntPtr startFrame = createKnob<KnobInt>(tr("Start Frame"));
    startFrame->setName(kLoopEndParamStartFrame);
    startFrame->setAnimationEnabled(false);
    startFrame->setHintToolTip(tr("The frame Cross Frame starts from: there the LoopBegins output their input, and "
                                  "from the frame after it those that feed back output the frame before."));
    startFrame->setDisplayMinimum(1);
    startFrame->setDisplayMaximum(100);
    startFrame->setDefaultValue(1);
    page->addKnob(startFrame);
    _startFrame = startFrame;

    KnobBoolPtr subframes = createKnob<KnobBool>(tr("Subframes"));
    subframes->setName(kLoopEndParamSubframes);
    subframes->setAnimationEnabled(false);
    subframes->setHintToolTip(tr("Under Cross Frame and Iterate Over Count, spreads the iterations of frame f over the "
                                 "interval from the frame before: iteration k renders the body at f - 1 + (k + 1) / "
                                 "Iterations, the last at f, so an animated input moves smoothly between substeps. The "
                                 "inputs are always asked for those fractional times; one that only has whole frames, "
                                 "such as an image sequence, answers with the frame it has. Off, every iteration "
                                 "renders the body at f."));
    subframes->setDefaultValue(true);
    page->addKnob(subframes);
    _subframes = subframes;

    KnobOutputFilePtr cacheFile = createKnob<KnobOutputFile>(tr("Cache File"));
    cacheFile->setName(kLoopEndParamCacheFile);
    cacheFile->setAsOutputImageFile();
    cacheFile->setAnimationEnabled(false);
    cacheFile->setHintToolTip(tr("The EXR sequence Bake writes the frames to and Load From Cache reads them from, "
                                 "its frame number written #### or %04d, as in sim.####.exr. Each frame is stored "
                                 "whole: the file's data window is the frame's region of definition, beyond the "
                                 "format where it reaches past it."));
    page->addKnob(cacheFile);
    _cacheFile = cacheFile;

    KnobIntPtr bakeEnd = createKnob<KnobInt>(tr("Bake End"));
    bakeEnd->setName(kLoopEndParamBakeEnd);
    bakeEnd->setAnimationEnabled(false);
    bakeEnd->setHashExempt(true);
    bakeEnd->setHintToolTip(tr("The last frame Bake writes: it renders Start Frame to Bake End in order."));
    bakeEnd->setDisplayMinimum(1);
    bakeEnd->setDisplayMaximum(1000);
    bakeEnd->setDefaultValue(100);
    page->addKnob(bakeEnd);
    _bakeEnd = bakeEnd;

    KnobButtonPtr bake = createKnob<KnobButton>(tr("Bake"));
    bake->setName(kLoopEndParamBake);
    bake->setHashExempt(true);
    bake->setHintToolTip(tr("Renders Start Frame to Bake End in order, in the background, and writes each frame "
                            "to Cache File as a float EXR stamped with the loop's hash. The progress panel shows "
                            "it and cancels it; the frames written by then stay."));
    page->addKnob(bake);
    _bake = bake;

    KnobBoolPtr loadFromCache = createKnob<KnobBool>(tr("Load From Cache"));
    loadFromCache->setName(kLoopEndParamLoadFromCache);
    loadFromCache->setAnimationEnabled(false);
    loadFromCache->setHintToolTip(tr("Reads the frames Cache File holds instead of rendering them, and renders the "
                                     "frames past the last one baked from it. Frames baked before an edit upstream "
                                     "or in the loop still load, with a warning."));
    loadFromCache->setDefaultValue(false);
    page->addKnob(loadFromCache);
    _loadFromCache = loadFromCache;

    KnobButtonPtr clearCache = createKnob<KnobButton>(tr("Clear Cache"));
    clearCache->setName(kLoopEndParamClearCache);
    clearCache->setHashExempt(true);
    clearCache->setHintToolTip(tr("Forgets the frames kept in RAM. The files in Cache File stay."));
    page->addKnob(clearCache);
    _clearCache = clearCache;

    KnobStringPtr stopCondition = createKnob<KnobString>(tr("Stop Condition"));
    stopCondition->setName(kLoopEndParamStopCondition);
    stopCondition->setAnimationEnabled(false);
    stopCondition->setHintToolTip(tr("A Python expression, written as a parameter expression is, evaluated before "
                                     "each iteration: node names, thisNode, frame and rfv (context variables) are "
                                     "available, with loop.iteration, loop.count, loop.t and loop.frame of that "
                                     "iteration, also as loops.<name>.*, and the loops.<name>.* of the loops "
                                     "around this one. The loop ends before the first iteration it "
                                     "is true for. It may read parameters, never pixels. An exception ends the loop "
                                     "at that iteration and shows the error. Empty runs every iteration."));
    stopCondition->setDefaultValue(std::string());
    page->addKnob(stopCondition);
    _stopCondition = stopCondition;

    KnobIntPtr maxIterations = createKnob<KnobInt>(tr("Max Iterations"));
    maxIterations->setName(kLoopEndParamMaxIterations);
    maxIterations->setAnimationEnabled(false);
    maxIterations->setHintToolTip(tr("A safety cap: more iterations than this, from Iterations or from the frame range under Iterate Over Frames, is an error, and the output is black."));
    maxIterations->setMinimum(1);
    maxIterations->setMaximum(kContextCountWarningThreshold);
    maxIterations->setDisplayMinimum(1);
    maxIterations->setDisplayMaximum(kContextCountWarningThreshold);
    maxIterations->setDefaultValue(kLoopEndDefaultMaxIterations);
    page->addKnob(maxIterations);
    _maxIterations = maxIterations;

    // A placeholder the GUI shows as the table of the body's driven knobs; it holds no value.
    KnobStringPtr drivenKnobs = createKnob<KnobString>(tr("Driven Knobs"));
    drivenKnobs->setName(kLoopEndParamDrivenKnobs);
    drivenKnobs->setAnimationEnabled(false);
    drivenKnobs->setIsPersistent(false);
    drivenKnobs->setHashExempt(true);
    drivenKnobs->setHintToolTip(tr("The parameters of the loop's body that a loop variable drives: each row's "
                                   "variable, Start, End and Easing can be edited in place. Right-click a "
                                   "parameter in the body and choose Drive from loop to add one."));
    page->addKnob(drivenKnobs);

    refreshKnobVisibility();
    refreshLevelSpacing();
}

std::vector<NodePtr>
LoopEnd::findLoopBegins(std::string* error) const
{
    const U64 generation = loopGraphGeneration.load();
    {
        QMutexLocker k(&_pairingMutex);
        if (_pairing.generation == generation) {
            bool expired = false;
            std::vector<NodePtr> begins = lockAll(_pairing.begins, &expired);
            if (!expired) {
                *error = _pairing.error;

                return begins;
            }
        }
    }
    std::string found;
    std::vector<NodePtr> begins = walkLoopBegins(&found);
    {
        // Under the generation the walk started at: a change since leaves it stale.
        QMutexLocker k(&_pairingMutex);
        _pairing.generation = generation;
        _pairing.begins.assign(begins.begin(), begins.end());
        _pairing.error = found;
    }
    *error = found;

    return begins;
}

std::vector<NodePtr>
LoopEnd::cachedOtherLoopEnds() const
{
    const U64 generation = loopGraphGeneration.load();
    {
        QMutexLocker k(&_pairingMutex);
        if (_pairing.othersGeneration == generation) {
            bool expired = false;
            std::vector<NodePtr> others = lockAll(_pairing.others, &expired);
            if (!expired) {
                return others;
            }
        }
    }
    const std::list<NodePtr> listed = otherLoopEndsInGroup(getNode());
    const std::vector<NodePtr> others(listed.begin(), listed.end());
    QMutexLocker k(&_pairingMutex);
    _pairing.othersGeneration = generation;
    _pairing.others.assign(others.begin(), others.end());

    return others;
}

std::vector<NodePtr>
LoopEnd::walkLoopBegins(std::string* error) const
{
    std::vector<NodePtr> begins;
    const NodePtr self = getNode();
    NodePtr input = self->getInput(0);

    if (!input) {
        *error = tr("The input is not connected.").toStdString();

        return begins;
    }
    std::set<Node*> found;
    collectPairedBegins(input, &found);
    if (found.empty()) {
        *error = tr("No LoopBegin was found above this LoopEnd.").toStdString();

        return begins;
    }
    for (Node* node : found) {
        begins.push_back(node->shared_from_this());
    }
    std::sort(begins.begin(), begins.end(), [](const NodePtr& a, const NodePtr& b) {
        return a->getScriptName_mt_safe() < b->getScriptName_mt_safe();
    });
    // Feedback Loop Begins lists them by script name, which LoopBegins in different groups may
    // share.
    for (std::size_t i = 1; i < begins.size(); ++i) {
        const std::string name = begins[i]->getScriptName_mt_safe();
        if (name == begins[i - 1]->getScriptName_mt_safe()) {
            *error = tr("The LoopBegins %1 and %2 of this loop are both named %3: the LoopBegins of one loop need different names.")
                         .arg(QString::fromUtf8(begins[i - 1]->getFullyQualifiedName().c_str()))
                         .arg(QString::fromUtf8(begins[i]->getFullyQualifiedName().c_str()))
                         .arg(QString::fromUtf8(name.c_str()))
                         .toStdString();

            return std::vector<NodePtr>();
        }
    }
    for (const NodePtr& begin : begins) {
        std::set<Node*> ends;
        collectPairedEnds(begin, &ends);
        if (ends.size() > 1) {
            std::vector<std::string> names;
            for (Node* end : ends) {
                names.push_back(end->getScriptName_mt_safe());
            }
            std::sort(names.begin(), names.end());
            QStringList quoted;
            for (const std::string& name : names) {
                quoted.push_back(QString::fromUtf8(name.c_str()));
            }
            *error = tr("The LoopBegin %1 belongs to more than one loop: it is reached from the LoopEnds %2. A LoopBegin opens one loop only.")
                         .arg(QString::fromUtf8(begin->getScriptName_mt_safe().c_str()))
                         .arg(quoted.join(QString::fromUtf8(", ")))
                         .toStdString();

            return std::vector<NodePtr>();
        }
    }
    // A LoopBegin of this loop under another one would sit inside the body that one opens.
    if (begins.size() > 1) {
        for (const NodePtr& begin : begins) {
            const NodePtr inside = otherBeginBelow(begin, self, begins);
            if (inside) {
                *error = tr("The LoopBegin %1 is inside the body the LoopBegin %2 opens: the LoopBegins of one loop must not feed each other.")
                             .arg(QString::fromUtf8(inside->getScriptName_mt_safe().c_str()))
                             .arg(QString::fromUtf8(begin->getScriptName_mt_safe().c_str()))
                             .toStdString();

                return std::vector<NodePtr>();
            }
        }
    }

    return begins;
}

LoopEnd::Resolved
LoopEnd::resolve() const
{
    Resolved resolved;
    KnobIntPtr iterations = _iterations.lock();
    KnobIntPtr start = _start.lock();
    KnobIntPtr step = _step.lock();
    KnobIntPtr maxIterations = _maxIterations.lock();
    KnobChoicePtr mode = _mode.lock();
    KnobBoolPtr singlePass = _singlePass.lock();
    KnobIntPtr singlePassIteration = _singlePassIteration.lock();
    KnobChoicePtr iterateOver = _iterateOver.lock();
    KnobDoublePtr framesBefore = _framesBefore.lock();
    KnobDoublePtr framesAfter = _framesAfter.lock();
    KnobDoublePtr frameStep = _frameStep.lock();

    if (!iterations || !start || !step || !maxIterations || !mode || !singlePass || !singlePassIteration || !iterateOver || !framesBefore || !framesAfter || !frameStep) {
        resolved.message = "LoopEnd: missing knobs.";

        return resolved;
    }
    resolved.begins = findLoopBegins(&resolved.message);
    if (resolved.begins.empty()) {
        return resolved;
    }
    const std::string nameError = getLoopNameError();
    if (!nameError.empty()) {
        resolved.message = nameError;
        resolved.begins.clear();

        return resolved;
    }
    resolved.loopName = loopNameOf(getNode());
    resolved.feedback = (mode->getActiveEntry().id == kLoopEndParamModeFeedback);
    resolved.mapBlend = (mode->getActiveEntry().id == kLoopEndParamModeMapBlend);
    resolved.frames = (iterateOver->getActiveEntry().id == kLoopEndParamIterateOverFrames);
    const int cap = maxIterations->getValue();
    if (resolved.frames) {
        const double before = std::max(0., framesBefore->getValue());
        const double after = std::max(0., framesAfter->getValue());
        resolved.frameFirst = -before;
        resolved.frameLast = after;
        resolved.frameStep = std::max(kLoopEndMinFrameStep, frameStep->getValue());
        resolved.fractionalFrames = (before != std::round(before)) || (after != std::round(after)) || (resolved.frameStep != std::round(resolved.frameStep));
        const double samples = frameSamples(before, after, resolved.frameStep);
        if (samples > (double)cap) {
            resolved.message = tr("%1 iterations is more than Max Iterations (%2).").arg(std::min(samples, 1e15), 0, 'f', 0).arg(cap).toStdString();

            return resolved;
        }
        resolved.count = (int)samples;
        resolved.start = 0;
        resolved.step = 1;
    } else {
        resolved.count = iterations->getValue();
        resolved.start = start->getValue();
        resolved.step = step->getValue();
        KnobBoolPtr subframes = _subframes.lock();
        resolved.subframes = isCrossFrame() && subframes && subframes->getValue();
    }
    if (resolved.count <= 0) {
        resolved.count = 0;
        resolved.messageType = eMessageTypeWarning;
        resolved.message = tr("Iterations is 0: the output is black.").toStdString();

        return resolved;
    }
    if (resolved.count > cap) {
        resolved.message = tr("%1 iterations is more than Max Iterations (%2).").arg(resolved.count).arg(cap).toStdString();

        return resolved;
    }
    resolved.folded = resolved.count;
    if (resolved.mapBlend) {
        if (!getInput(kLoopEndInputMap)) {
            resolved.warning = tr("No Map is connected: Map Blend outputs the first iteration.").toStdString();
        }

        return resolved;
    }
    if (singlePass->getValue()) {
        const int k = singlePassIteration->getValue();
        if ((k < 0) || (k >= resolved.count)) {
            resolved.message = tr("Single Pass Iteration %1 is past the last iteration, %2.").arg(k).arg(resolved.count - 1).toStdString();

            return resolved;
        }
        resolved.singlePass = k;
        resolved.folded = 1;
    }

    return resolved;
} // LoopEnd::resolve

LoopEnd::Resolved
LoopEnd::resolveAt(double time) const
{
    Resolved resolved = resolve();

    // Single Pass shows any iteration, whether or not the loop would have reached it.
    if (!resolved.message.empty() || (resolved.singlePass >= 0) || resolved.mapBlend) {
        return resolved;
    }
    const std::string expression = activeStopCondition();
    if (!expression.empty()) {
        resolved.folded = evaluateStop(resolved, expression, time, &resolved.stopError);
    }
    if (resolved.feedback && (resolved.folded > 0)) {
        // The output is the last iteration run, unfolded: the LoopBegin chains the ones before.
        resolved.singlePass = resolved.folded - 1;
        resolved.folded = 1;
    }
    if (resolved.folded == 0) {
        if (resolved.stopError.empty()) {
            resolved.messageType = eMessageTypeWarning;
            resolved.message = tr("The Stop Condition ended the loop before its first iteration: the output is black.").toStdString();
        } else {
            resolved.messageType = eMessageTypeError;
            resolved.message = resolved.stopError;
        }
    }

    return resolved;
}

int
LoopEnd::evaluateStop(const Resolved& resolved,
                      const std::string& expression,
                      double time,
                      std::string* error) const
{
    KnobStringPtr stopCondition = _stopCondition.lock();
    // The request pass, the render and every action of one frame agree on where the loop stops,
    // under each context the render asks under: rfv reads the context of the render that asks.
    const ParallelRenderArgsPtr frameArgs = isRenderingTLS() ? getFrameArgs() : ParallelRenderArgsPtr();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    // Enclosing loops' variables reach the expression as loops.<name>.*, so where the loop stops
    // can change with the iteration of an enclosing loop: they key the result along with what the
    // stop condition reads through rfv.
    static const std::string kLoopsPrefix("loops.");
    RenderContextPtr context = getCurrentRenderContext();
    RenderContextPtr acting;
    if (!frameArgs && !ActionContextScope::current(&acting)) {
        // Outside a render, as knob expressions read: the enclosing loops' preview iterations.
        context = previewContextOf(getNode(), time);
    }
    U64 contextKey = 0;
    if (render && stopCondition && context && !context->isEmpty()) {
        RenderContextReadSetConstPtr reads;
        stopCondition->getMemoizedValueContext(&reads, NULL);
        RenderContextReadSet keyed = reads ? *reads : RenderContextReadSet();
        for (const RenderContext::Entry& entry : context->entries()) {
            if ((entry.first.ns.size() > kLoopsPrefix.size()) && (entry.first.ns.compare(0, kLoopsPrefix.size(), kLoopsPrefix) == 0)) {
                keyed.add(entry.first);
            }
        }
        const RenderContextPtr kept = keyed.empty() ? RenderContextPtr() : context->restrictTo(keyed);
        contextKey = kept ? kept->hash() : 0;
    }
    if (render) {
        QMutexLocker k(&_stopMutex);
        for (const StopResult& result : _stopResults) {
            if ((result.render.lock() == render) && (result.time == time) && (result.contextKey == contextKey) && (result.count == resolved.count) && (result.expression == expression)) {
                *error = result.error;

                return result.stopAt;
            }
        }
    }

    int stopAt = resolved.count;
    error->clear();
    {
        PythonGILLocker pgl;
        std::string failure;
        PyObject* function = stopCondition ? stopCondition->compileExpressionSource(expression, "<stopCondition>", { "loop", "loops" }, &failure) : NULL;
        PyObject* types = function ? PyImport_ImportModule("types") : NULL;
        PyObject* simpleNamespace = types ? PyObject_GetAttrString(types, "SimpleNamespace") : NULL;
        PyObject* noArgs = simpleNamespace ? PyTuple_New(0) : NULL;
        bool ok = (noArgs != NULL);
        // loops.<name> for every enclosing loop, from the context this loop renders under.
        PyObject* enclosing = ok ? PyDict_New() : NULL;
        ok = (enclosing != NULL);
        if (ok && context) {
            std::map<std::string, PyObject*> loopVariables;
            for (const RenderContext::Entry& entry : context->entries()) {
                if ((entry.first.ns.size() <= kLoopsPrefix.size()) || (entry.first.ns.compare(0, kLoopsPrefix.size(), kLoopsPrefix) != 0)) {
                    continue;
                }
                PyObject*& variables = loopVariables[entry.first.ns.substr(kLoopsPrefix.size())];
                if (!variables) {
                    variables = PyDict_New();
                }
                PyObject* value = PyRFV::toPython(entry.second);
                ok = ok && variables && value && (PyDict_SetItemString(variables, entry.first.name.c_str(), value) == 0);
                Py_XDECREF(value);
            }
            for (std::map<std::string, PyObject*>::const_iterator it = loopVariables.begin(); it != loopVariables.end(); ++it) {
                PyObject* outer = (ok && it->second) ? PyObject_Call(simpleNamespace, noArgs, it->second) : NULL;
                ok = outer && (PyDict_SetItemString(enclosing, it->first.c_str(), outer) == 0);
                Py_XDECREF(outer);
                Py_XDECREF(it->second);
            }
        }
        // Between calls of the expression the GIL is given up now and then, so that the GUI
        // thread is not kept from running Python by a loop of many iterations.
        static constexpr int kGILYieldIterations = 256;
        int k = 0;
        for (; ok && (k < resolved.count); ++k) {
            if ((k > 0) && ((k % kGILYieldIterations) == 0)) {
                const PythonUnlockedWhileWaiting yield;
            }
            const double t = (resolved.count > 1) ? (double)k / (double)(resolved.count - 1) : 0.;
            const double iterationTime = time + resolved.offset(k);
            PyObject* variables = PyDict_New();
            PyObject* iteration = PyLong_FromLongLong((long long)resolved.start + (long long)k * resolved.step);
            PyObject* count = PyLong_FromLong(resolved.count);
            PyObject* tValue = PyFloat_FromDouble(t);
            PyObject* frameValue = PyFloat_FromDouble(iterationTime);
            ok = variables && iteration && count && tValue && frameValue && (PyDict_SetItemString(variables, "iteration", iteration) == 0) && (PyDict_SetItemString(variables, "count", count) == 0) && (PyDict_SetItemString(variables, "t", tValue) == 0) && (PyDict_SetItemString(variables, "frame", frameValue) == 0);
            Py_XDECREF(iteration);
            Py_XDECREF(count);
            Py_XDECREF(tValue);
            Py_XDECREF(frameValue);
            PyObject* loop = ok ? PyObject_Call(simpleNamespace, noArgs, variables) : NULL;
            Py_XDECREF(variables);
            // loops.<name> is this loop under its name, and the enclosing loops under theirs.
            PyObject* loopsVariables = loop ? PyDict_Copy(enclosing) : NULL;
            ok = loopsVariables && (resolved.loopName.empty() || (PyDict_SetItemString(loopsVariables, resolved.loopName.c_str(), loop) == 0));
            PyObject* loops = ok ? PyObject_Call(simpleNamespace, noArgs, loopsVariables) : NULL;
            Py_XDECREF(loopsVariables);
            PyObject* arguments = loops ? PyTuple_Pack(2, loop, loops) : NULL;
            Py_XDECREF(loop);
            Py_XDECREF(loops);
            if (!arguments) {
                ok = false;
                break;
            }
            PyObject* result = NULL;
            const bool evaluated = stopCondition->callExpressionFunction(function, time, ViewIdx(0), arguments, &result, &failure);
            Py_DECREF(arguments);
            const int truth = evaluated ? PyObject_IsTrue(result) : -1;
            Py_XDECREF(result);
            if (truth != 0) {
                ok = (truth == 1);
                if (!ok && evaluated) {
                    failure = "the result is not a truth value";
                }
                break;
            }
        }
        stopAt = std::min(k, resolved.count);
        if (!function || !ok) {
            if (failure.empty()) {
                failure = "the expression could not be evaluated";
            }
            PyErr_Clear();
            *error = tr("Stop Condition failed at iteration %1, where the loop stops: %2").arg(stopAt).arg(QString::fromUtf8(failure.c_str())).toStdString();
        }
        Py_XDECREF(enclosing);
        Py_XDECREF(noArgs);
        Py_XDECREF(simpleNamespace);
        Py_XDECREF(types);
        Py_XDECREF(function);
    }

    if (render) {
        QMutexLocker k(&_stopMutex);
        // Results of renders that have ended are dropped.
        _stopResults.erase(std::remove_if(_stopResults.begin(), _stopResults.end(), [](const StopResult& result) { return result.render.expired(); }), _stopResults.end());
        StopResult result;
        result.render = render;
        result.time = time;
        result.contextKey = contextKey;
        result.expression = expression;
        result.count = resolved.count;
        result.stopAt = stopAt;
        result.error = *error;
        _stopResults.push_back(result);
    }

    return stopAt;
} // LoopEnd::evaluateStop

void
LoopEnd::refreshMessage(const Resolved& resolved)
{
    QMutexLocker k(&_messageMutex);

    if (resolved.message.empty() && !resolved.stopError.empty()) {
        refreshLoopMessage(getNode(), eMessageTypeError, resolved.stopError, &_postedMessage);
    } else if (resolved.message.empty() && !resolved.warning.empty()) {
        refreshLoopMessage(getNode(), eMessageTypeWarning, resolved.warning, &_postedMessage);
    } else {
        refreshLoopMessage(getNode(), resolved.messageType, resolved.message, &_postedMessage);
    }
}

void
LoopEnd::refreshLevelSpacing()
{
    KnobStringPtr levelSpacing = _levelSpacing.lock();
    KnobChoicePtr iterateOver = _iterateOver.lock();
    KnobIntPtr iterations = _iterations.lock();
    KnobDoublePtr framesBefore = _framesBefore.lock();
    KnobDoublePtr framesAfter = _framesAfter.lock();
    KnobDoublePtr frameStep = _frameStep.lock();

    if (!levelSpacing || !iterateOver || !iterations || !framesBefore || !framesAfter || !frameStep) {
        return;
    }
    double count = iterations->getValue();
    if (iterateOver->getActiveEntry().id == kLoopEndParamIterateOverFrames) {
        count = frameSamples(std::max(0., framesBefore->getValue()), std::max(0., framesAfter->getValue()),
                             std::max(kLoopEndMinFrameStep, frameStep->getValue()));
    }
    QString text;
    if (count == 1.) {
        text = tr("One iteration: the Map has no effect.");
    } else if (count > 1.) {
        text = tr("%1 apart, %2 levels").arg(1. / (count - 1.), 0, 'g', 4).arg(count, 0, 'f', 0);
    }
    const std::string value = text.toStdString();
    if (levelSpacing->getValue() != value) {
        levelSpacing->setValue(value);
    }
}

void
LoopEnd::refreshKnobVisibility()
{
    KnobChoicePtr mode = _mode.lock();
    KnobBoolPtr singlePassKnob = _singlePass.lock();
    KnobChoicePtr iterateOver = _iterateOver.lock();

    if (!mode || !singlePassKnob || !iterateOver) {
        return;
    }
    const bool feedback = (mode->getActiveEntry().id == kLoopEndParamModeFeedback);
    const bool mapBlend = (mode->getActiveEntry().id == kLoopEndParamModeMapBlend);
    const bool singlePass = singlePassKnob->getValue() && !mapBlend;
    const bool frames = (iterateOver->getActiveEntry().id == kLoopEndParamIterateOverFrames);
    const bool crossFrame = isCrossFrame();
    // With one LoopBegin, Mode and Cross Frame alone say whether it feeds back.
    const bool severalBegins = (feedback || crossFrame) && getNode() && (getLoopBegins().size() > 1);
    const std::pair<KnobIPtr, bool> visibility[] = {
        std::make_pair(KnobIPtr(_passThroughBegins.lock()), severalBegins),
        std::make_pair(KnobIPtr(_singlePass.lock()), !mapBlend),
        std::make_pair(KnobIPtr(_operation.lock()), !singlePass && !feedback && !mapBlend),
        std::make_pair(KnobIPtr(_reverseOrder.lock()), !singlePass && !feedback && !mapBlend),
        std::make_pair(KnobIPtr(_stopCondition.lock()), !singlePass && !mapBlend),
        std::make_pair(KnobIPtr(_crossFrame.lock()), !mapBlend),
        std::make_pair(KnobIPtr(_interpolation.lock()), mapBlend),
        std::make_pair(KnobIPtr(_levelSpacing.lock()), mapBlend),
        std::make_pair(getKnobByName(kMapInputParamChannel), mapBlend),
        std::make_pair(getKnobByName(kMapInputParamInvert), mapBlend),
        std::make_pair(getKnobByName(kMapInputParamResponse), mapBlend),
        std::make_pair(getKnobByName(kMapInputParamGamma), mapBlend),
        std::make_pair(KnobIPtr(_iterations.lock()), !frames),
        std::make_pair(KnobIPtr(_start.lock()), !frames),
        std::make_pair(KnobIPtr(_step.lock()), !frames),
        std::make_pair(KnobIPtr(_framesBefore.lock()), frames),
        std::make_pair(KnobIPtr(_framesAfter.lock()), frames),
        std::make_pair(KnobIPtr(_frameStep.lock()), frames),
        std::make_pair(KnobIPtr(_startFrame.lock()), crossFrame),
        std::make_pair(KnobIPtr(_subframes.lock()), crossFrame && !frames),
        std::make_pair(KnobIPtr(_cacheFile.lock()), crossFrame),
        std::make_pair(KnobIPtr(_bakeEnd.lock()), crossFrame),
        std::make_pair(KnobIPtr(_bake.lock()), crossFrame),
        std::make_pair(KnobIPtr(_loadFromCache.lock()), crossFrame),
        std::make_pair(KnobIPtr(_clearCache.lock()), crossFrame),
    };
    for (const std::pair<KnobIPtr, bool>& knob : visibility) {
        if (knob.first) {
            knob.first->setSecret(!knob.second);
        }
    }
}

std::string
LoopEnd::activeStopCondition() const
{
    KnobStringPtr stopCondition = _stopCondition.lock();
    KnobBoolPtr singlePass = _singlePass.lock();

    if (!stopCondition || (singlePass && singlePass->getValue()) || isMapBlend()) {
        return std::string();
    }
    const std::string expression = stopCondition->getValue();

    return (expression.find_first_not_of(" \t\r\n") == std::string::npos) ? std::string() : expression;
}

void
LoopEnd::refreshStopDependencies()
{
    KnobStringPtr stopCondition = _stopCondition.lock();

    if (!stopCondition) {
        return;
    }
    const std::string expression = stopCondition->getValue();
    stopCondition->setReadDependencyExpression(0, (expression.find_first_not_of(" \t\r\n") == std::string::npos) ? std::string() : expression);
    // What it reads of enclosing loops is among the node's extra context reads.
    invalidateRenderContextReads();
}

StatusEnum
LoopEnd::getPreferredMetadataAt(double /*time*/,
                                ViewIdx /*view*/,
                                NodeMetadata& metadata)
{
    // The stop condition may read the frame, or knobs at it, so where the loop stops can change
    // from frame to frame with nothing animated: the output is only cached per frame.
    if (!activeStopCondition().empty() || isCrossFrame()) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

Route
LoopEnd::route(double time,
               ViewIdx /*view*/)
{
    const Resolved resolved = resolveAt(time);

    refreshMessage(resolved);

    return resolved.message.empty() ? Route::none() : Route::black();
}

bool
LoopEnd::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double time,
                     bool /*originatedFromMainThread*/)
{
    KnobButtonPtr bake = _bake.lock();
    if (bake && (k == bake.get())) {
        startBake();

        return true;
    }
    KnobButtonPtr clearCache = _clearCache.lock();
    if (clearCache && (k == clearCache.get())) {
        _frameCache->clear();

        return true;
    }
    KnobBoolPtr loadFromCache = _loadFromCache.lock();
    KnobOutputFilePtr cacheFile = _cacheFile.lock();
    if ((loadFromCache && (k == loadFromCache.get())) || (cacheFile && (k == cacheFile.get()))) {
        // A warning about other frames than those now loaded, if any.
        refreshBakeMessage(eMessageTypeWarning, std::string());

        return true;
    }

    const KnobIPtr resolving[] = {
        _iterations.lock(),
        _maxIterations.lock(),
        _mode.lock(),
        _singlePass.lock(),
        _singlePassIteration.lock(),
        _iterateOver.lock(),
        _framesBefore.lock(),
        _framesAfter.lock(),
        _frameStep.lock(),
        _stopCondition.lock(),
        _crossFrame.lock(),
        _startFrame.lock(),
        _subframes.lock(),
    };

    KnobStringPtr passThroughBegins = _passThroughBegins.lock();
    if (passThroughBegins && (k == passThroughBegins.get())) {
        // Whether each LoopBegin reads its loop's variables moves with it.
        invalidateRenderContextReads();
        refreshMessage(resolveAt(time));

        return true;
    }
    KnobStringPtr name = _name.lock();
    if (name && (k == name.get())) {
        // The loops.<name>.* variables the body and the LoopBegins read move with it.
        invalidateRenderContextReads();
        refreshMessage(resolveAt(time));
        const std::list<NodePtr> others = otherLoopEndsInGroup(getNode());
        for (std::list<NodePtr>::const_iterator it = others.begin(); it != others.end(); ++it) {
            LoopEnd* other = dynamic_cast<LoopEnd*>((*it)->getEffectInstance().get());
            if (other) {
                other->refreshMessage(other->resolve());
            }
        }

        return true;
    }
    for (const KnobIPtr& knob : resolving) {
        if (knob && (k == knob.get())) {
            KnobChoicePtr mode = _mode.lock();
            KnobBoolPtr singlePass = _singlePass.lock();
            KnobChoicePtr iterateOver = _iterateOver.lock();
            KnobBoolPtr crossFrame = _crossFrame.lock();
            const bool modeChanged = (mode && (k == mode.get())) || (crossFrame && (k == crossFrame.get()));
            const bool singlePassChanged = singlePass && (k == singlePass.get());
            if (modeChanged || singlePassChanged || (iterateOver && (k == iterateOver.get()))) {
                refreshKnobVisibility();
            }
            refreshLevelSpacing();
            if ((k == _stopCondition.lock().get()) || singlePassChanged) {
                refreshStopDependencies();
            } else if (modeChanged) {
                // Feedback and Cross Frame have the paired LoopBegin read its own loop's variables.
                invalidateRenderContextReads();
            }
            refreshMessage(resolveAt(time));

            return true;
        }
    }

    return false;
}

void
LoopEnd::onInputChanged(int /*inputNb*/)
{
    refreshKnobVisibility();
    refreshMessage(resolve());
}

void
LoopEnd::onSettingsPanelOpened()
{
    // The LoopBegins may have been wired while no input of this node changed.
    refreshKnobVisibility();
}

const std::vector<std::string>&
LoopEnd::loopVariables()
{
    static const std::vector<std::string> names(std::begin(kLoopVariables), std::end(kLoopVariables));

    return names;
}

std::string
LoopEnd::getBlockLoopName() const
{
    return getLoopName();
}

std::vector<NodePtr>
LoopEnd::getBlockBegins() const
{
    return getLoopBegins();
}

KnobStringPtr
LoopEnd::getBlockNameKnob() const
{
    return _name.lock();
}

const std::vector<std::string>&
LoopEnd::getBlockVariables() const
{
    return loopVariables();
}

RenderContextPtr
LoopEnd::getBlockPreviewContext(const RenderContextPtr& base,
                                double time) const
{
    return previewContext(base, time);
}

void
LoopEnd::onEffectCreated(bool /*mayCreateFileDialog*/,
                         const CreateNodeArgs& /*args*/)
{
    LoopBlocks::assignFreeName(this);
    refreshKnobVisibility();
}

void
LoopEnd::onKnobsLoaded()
{
    refreshKnobVisibility();
    refreshLevelSpacing();
    refreshStopDependencies();
    refreshMessage(resolve());
}

void
LoopEnd::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

RenderContextReadSet
LoopEnd::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.add(foldStepName());
    // What the stop condition reads of enclosing loops and of the project's variables: its own
    // loop's variables are set by this loop, not read from the context.
    const std::string expression = activeStopCondition();
    if (!expression.empty()) {
        const RenderContextReadSet stopReads = KnobHelper::getRFVExpressionReads(expression);
        if (stopReads.readsAll()) {
            reads.setReadsAll();

            return reads;
        }
        const std::string loopName = resolve().loopName;
        const std::string ownLoop = RenderContextName::loops(loopName, std::string()).ns;
        for (const RenderContextName& name : stopReads.names()) {
            if ((name.ns != RenderContextName::loop(std::string()).ns) && (loopName.empty() || (name.ns != ownLoop))) {
                reads.add(name);
            }
        }
    }

    return reads;
}

RenderContextReadSet
LoopEnd::getOverriddenContextVariables(int inputNb) const
{
    RenderContextReadSet overridden;

    if (inputNb != 0) {
        return overridden;
    }
    overridden.add(foldStepName());
    for (const char* variable : kLoopVariables) {
        overridden.add(RenderContextName::loop(variable));
    }
    const Resolved resolved = resolve();
    if (!resolved.loopName.empty()) {
        for (const char* variable : kLoopVariables) {
            overridden.add(RenderContextName::loops(resolved.loopName, variable));
        }
    }

    return overridden;
}

std::vector<LoopEnd::Iteration>
LoopEnd::foldedIterations(const Resolved& resolved,
                          const RenderContextPtr& context,
                          double time) const
{
    std::vector<Iteration> iterations;
    // The body never sees this loop's fold step, nor an enclosing loop's.
    const RenderContextPtr base = RenderContext::Builder(context).erase(foldStepName()).build();
    const int first = (resolved.singlePass >= 0) ? resolved.singlePass : 0;

    iterations.reserve(resolved.folded);
    for (int k = first; k < first + resolved.folded; ++k) {
        Iteration iteration;
        iteration.time = time + resolved.offset(k);
        iteration.context = iterationContext(base, resolved.loopName, k, resolved.count, resolved.start, resolved.step, iteration.time);
        iterations.push_back(iteration);
    }

    return iterations;
}

int
LoopEnd::iterationOfStep(int k,
                         const Resolved& resolved) const
{
    KnobBoolPtr reverseOrder = _reverseOrder.lock();

    return ((resolved.singlePass < 0) && reverseOrder && reverseOrder->getValue()) ? resolved.folded - 1 - k : k;
}

FramesNeededMap
LoopEnd::getFramesNeeded(double time,
                         ViewIdx view)
{
    if (crossFrameDriven(time)) {
        // crossFrameImage() renders the body, at the frames before as well.
        return FramesNeededMap();
    }
    const Resolved resolved = resolveAt(time);

    if (resolved.message.empty() && resolved.mapBlend) {
        // The Source is requested by getRenderContinuation(), where the Map reads it.
        FramesNeededMap frames;
        if (getInput(kLoopEndInputMap)) {
            FrameRangesMap views;
            views.insert(std::make_pair(view, std::vector<RangeD>(1, RangeD { time, time })));
            frames.insert(std::make_pair(kLoopEndInputMap, views));
        }

        return frames;
    }
    if (!resolved.message.empty() || (!resolved.frames && !resolved.subframes) || !getInput(0)) {
        FramesNeededMap frames = EffectInstance::getFramesNeeded(time, view);
        frames.erase(kLoopEndInputMap);

        return frames;
    }
    const RenderContextPtr context = getCurrentRenderContext();
    const std::vector<Iteration> iterations = foldedIterations(resolved, context, time);
    std::vector<RangeD> ranges;
    const double frame = iterations[iterationOfStep(foldStepOf(context, resolved.folded), resolved)].time;
    ranges.push_back(RangeD { frame, frame });
    FrameRangesMap views;
    views.insert(std::make_pair(view, ranges));
    FramesNeededMap frames;
    frames.insert(std::make_pair(0, views));

    return frames;
}

bool
LoopEnd::getInputContexts(int inputNb,
                          double time,
                          ViewIdx /*view*/,
                          const RenderContextPtr& context,
                          std::vector<RenderContextPtr>* contexts) const
{
    if ((inputNb != 0) || crossFrameDriven(time)) {
        return false;
    }
    const Resolved resolved = resolveAt(time);
    if (!resolved.message.empty()) {
        return false;
    }
    const std::vector<Iteration> iterations = foldedIterations(resolved, context, time);
    contexts->clear();
    if (!resolved.mapBlend) {
        // A fold step needs only the iteration it folds in.
        contexts->push_back(iterations[iterationOfStep(foldStepOf(context, resolved.folded), resolved)].context);
    } else {
        // In the order render() pulls them: the last is the one a fold step with none set needs.
        for (int k = 0; k < resolved.folded; ++k) {
            contexts->push_back(iterations[iterationOfStep(k, resolved)].context);
        }
    }

    return true;
}

void
LoopEnd::getContextNodeRequests(double time,
                                ViewIdx view,
                                const RenderContextPtr& context,
                                const RectD& roi,
                                std::vector<ContextNodeRequest>* requests) const
{
    if (crossFrameDriven(time)) {
        return;
    }
    const Resolved resolved = resolveAt(time);
    if (!resolved.message.empty() || resolved.mapBlend) {
        return;
    }
    const int step = foldStepOf(context, resolved.folded);
    if (step <= 0) {
        return;
    }
    ContextNodeRequest request;
    request.node = getNode();
    request.context = withFoldStep(context, step - 1);
    request.time = time;
    request.view = view;
    request.roi = roi;
    // The layer the step stores, which is the one the next step renders and looks up.
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    if (metadata) {
        ImageLayerDesc layer, pairedLayer;
        getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
        if (layer.getNumComponents() > 0) {
            request.comps.push_back(layer);
        }
    }
    requests->push_back(request);
}

StatusEnum
LoopEnd::getRegionOfDefinition(U64 hash,
                               double time,
                               const RenderScale& scale,
                               ViewIdx view,
                               RectD* rod)
{
    EffectInstancePtr input = getInput(0);
    const Resolved resolved = resolveAt(time);

    if (!input || !resolved.message.empty() || (resolved.folded <= 0)) {
        return EffectInstance::getRegionOfDefinition(hash, time, scale, view, rod);
    }
    const RenderContextPtr context = getCurrentRenderContext();
    // A baked frame loads whole, over the region it was baked with.
    if (loadsBaked() && crossFrameDriven(time) && isBakedContext(context, view) && bakedRegion((int)time, rod)) {
        return eStatusOK;
    }
    if (context && context->find(foldStepName())) {
        // Every step covers the whole fold's region, so a step's output holds the accumulator
        // wherever the next one reads it. Asked once, under no step, and cached there.
        ActionContextScope scope(true, RenderContext::Builder(context).erase(foldStepName()).build());
        bool isProjectFormat = false;

        return getRegionOfDefinition_public(getRenderHash(), time, scale, view, rod, &isProjectFormat);
    }
    // The union of the body's region over the iterations, each asked under its own context.
    bool first = true;
    for (const Iteration& iteration : foldedIterations(resolved, context, time)) {
        ActionContextScope scope(true, iteration.context);
        RectD inputRod;
        bool isProjectFormat = false;
        const StatusEnum stat = input->getRegionOfDefinition_public(input->getRenderHash(), iteration.time, scale, view, &inputRod, &isProjectFormat);
        if (stat == eStatusFailed) {
            return stat;
        }
        if (first) {
            *rod = inputRod;
            first = false;
        } else {
            rod->merge(inputRod);
        }
    }

    return eStatusOK;
}

bool
LoopEnd::takePreviousStep(const RenderActionArgs& args,
                          const RenderContextPtr& context,
                          int step,
                          const ImageLayerDesc& layer,
                          int nComps,
                          float* acc)
{
    const EffectInstancePtr self = shared_from_this();
    std::list<ImagePtr> images;
    {
        InputContextScope scope(this, withFoldStep(context, step - 1));
        const InputContextArgs previous(this, self, -1, args.time, args.view);
        if (!lookupFrameStore(self, args.time, args.view, args.mappedScale.toMipmapLevel(), std::list<ImageLayerDesc>(1, layer), args.roi, &images, &previous)) {
            return false;
        }
    }
    noteFrameStoreHit();
    if ((images.size() != 1) || !frameStoreImagesMatch(images, eImageBitDepthFloat, eStorageModeRAM)) {
        return false;
    }
    const ImagePtr& image = images.front();
    if (((int)image->getComponentsCount() != nComps) || !image->getBounds().contains(args.roi)) {
        return false;
    }
    const RectI& roi = args.roi;
    const std::size_t rowSize = (std::size_t)roi.width() * nComps;
    Image::ReadAccess access = image->getReadRights();
    for (int y = roi.y1; y < roi.y2; ++y) {
        const float* row = (const float*)access.pixelAt(roi.x1, y);
        if (!row) {
            return false;
        }
        std::copy(row, row + rowSize, acc + (std::size_t)(y - roi.y1) * rowSize);
    }

    return true;
}

class LoopEnd::RunningRenderScope {
public:
    explicit RunningRenderScope(LoopEnd* end)
        : _end(end)
    {
        const ParallelRenderArgsPtr frameArgs = end->getFrameArgs();
        if (!frameArgs || !frameArgs->isRenderResponseToUserInteraction) {
            return;
        }
        AbortableRenderInfoPtr abortInfo = frameArgs->abortInfo.lock();
        if (!abortInfo || !abortInfo->canAbort()) {
            return;
        }
        QMutexLocker k(&end->_runningRendersMutex);
        _entry = end->_runningRenders.insert(end->_runningRenders.end(), std::move(abortInfo));
        _registered = true;
    }

    ~RunningRenderScope()
    {
        if (_registered) {
            QMutexLocker k(&_end->_runningRendersMutex);
            _end->_runningRenders.erase(_entry);
        }
    }

    RunningRenderScope(const RunningRenderScope&) = delete;
    RunningRenderScope& operator=(const RunningRenderScope&) = delete;

private:
    LoopEnd* _end;
    std::list<AbortableRenderInfoPtr>::iterator _entry;
    bool _registered = false;
};

void
LoopEnd::abortCooksStaleAfterEdit()
{
    noteEditAtLatestRenderSequence(&_editedAtRenderSequence);
    // A drag keeps its oldest render, as it keeps any render.
    const AppInstancePtr app = getApp();
    if (app && app->isDraftRenderEnabled()) {
        return;
    }
    std::vector<AbortableRenderInfoPtr> stale;
    {
        QMutexLocker k(&_runningRendersMutex);
        stale.assign(_runningRenders.begin(), _runningRenders.end());
    }
    for (const AbortableRenderInfoPtr& abortInfo : stale) {
        abortInfo->setAborted();
    }
}

bool
LoopEnd::abortIfEditedSinceFrameStart() const
{
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    if (!frameArgs || !frameArgs->isRenderResponseToUserInteraction) {
        return false;
    }
    const AbortableRenderInfoPtr abortInfo = frameArgs->abortInfo.lock();
    if (!abortInfo || !abortInfo->canAbort()) {
        return false;
    }
    // An edit keeps the oldest viewer render running so that the user sees something while dragging
    // (ViewerInstance::markAllOnGoingRendersAsAborted). A loop's render can take many seconds, and its
    // body reads knob values live, so finishing it would show a stale frame, or one folding
    // iterations from before and after the edit. Only a drag keeps it, as it keeps any render.
    AppInstancePtr app = getApp();
    if (app && app->isDraftRenderEnabled()) {
        return false;
    }
    // Every edit upstream (a body knob, a driver, the wiring, LoopBegin) or on this node moves its
    // hash, which the frame folded its context key into when it was set up, unless the render
    // holds it back: abortCooksStaleAfterEdit() then hears of it.
    NodePtr node = getNode();
    U64 current = 0;
    const bool madeBeforeEdit = abortInfo->getRenderSequence() <= _editedAtRenderSequence.load();
    if (!madeBeforeEdit && node && node->getHashValueIfUpToDate(&current) && (mixRenderContextKey(current, frameArgs->contextKey) == frameArgs->nodeHash)) {
        return false;
    }
    abortInfo->setAborted();

    return true;
}

bool
LoopEnd::feedbackUsesFrameStore()
{
    return AppTLS::isRunningScheduledTask();
}

bool
LoopEnd::drivesFeedbackChain(const Resolved& resolved) const
{
    return resolved.feedback && !feedbackUsesFrameStore();
}

bool
LoopEnd::pullsInputInRender(int inputNb,
                            double time,
                            ViewIdx /*view*/,
                            const RenderContextPtr& /*context*/) const
{
    if (inputNb != 0) {
        return false;
    }
    if (crossFrameDriven(time)) {
        return true;
    }
    const Resolved resolved = resolveAt(time);

    return resolved.message.empty() && drivesFeedbackChain(resolved);
}

bool
LoopEnd::canRenderOnGpu(const GpuQuery& query) const
{
    if ((query.bitDepth != eImageBitDepthFloat) || query.hasMask || (query.mix != 1.) || query.hasConcatenatedInput) {
        return false;
    }
    if ((query.nComps < 1) || (query.nComps > 4) || (query.plane.getNumComponents() != query.nComps)) {
        return false;
    }
    // Cross-frame work stays on the CPU.
    if (crossFrameDriven(query.time)) {
        return false;
    }
    const Resolved resolved = resolveAt(query.time);
    if (!resolved.message.empty() || (resolved.folded <= 0)) {
        return false;
    }
    if (resolved.mapBlend) {
        // The only layer the render continuation requests of the iterations.
        return LoopMapBlend::hasGpuKernel() && (query.plane == mapBlendLayer(query.time, query.view));
    }

    return true;
}

bool
LoopEnd::getGpuInputLayer(int inputNb,
                          const ImageLayerDesc& plane,
                          double time,
                          ViewIdx view,
                          ImageLayerDesc* layer) const
{
    if (inputNb == kLoopEndInputMap) {
        int channel = -1;

        return _map.resolveChannel(const_cast<LoopEnd*>(this), kLoopEndInputMap, time, view, layer, &channel);
    }
    if ((inputNb != 0) && (inputNb != FrameViewRequest::TaskEdge::kContextRequestInputNb) && (inputNb != kGpuContinuationInputNb)) {
        return false;
    }
    *layer = plane;

    return true;
}

bool
LoopEnd::readsGpuInput(int inputNb,
                       const ImageLayerDesc& /*plane*/,
                       double time,
                       ViewIdx view) const
{
    if (!isMapBlend()) {
        return inputNb != kLoopEndInputMap;
    }
    if (inputNb == kLoopEndInputSource) {
        return false;
    }
    if (inputNb == kLoopEndInputMap) {
        ImageLayerDesc layer;
        int channel = -1;

        return _map.resolveChannel(const_cast<LoopEnd*>(this), kLoopEndInputMap, time, view, &layer, &channel);
    }

    return true;
}

StatusEnum
LoopEnd::renderGpu(const GpuRenderArgs& args)
{
    const GpuQuery& query = args.query;

    if (!canRenderOnGpu(query)) {
        return eStatusFailed;
    }
    const Resolved resolved = resolveAt(query.time);
    if (resolved.mapBlend) {
        return renderMapBlendGpu(args, resolved);
    }
    if (drivesFeedbackChain(resolved)) {
        return eStatusFailed;
    }
    const int count = resolved.folded;
    const int step = foldStepOf(getCurrentRenderContext(), count);
    KnobChoicePtr operationKnob = _operation.lock();
    // As render(): a single iteration summed onto black is that iteration.
    const LoopFold::OperationEnum operation = (resolved.singlePass >= 0) ? LoopFold::eOperationSum
        : operationKnob                                                  ? (LoopFold::OperationEnum)operationKnob->getValue()
                                                                         : LoopFold::eOperationMean;

    // The only output this node requests under a context is its own step k - 1, without which
    // the steps before cannot be refolded here as render() does.
    const GpuImageView* previous = nullptr;
    if (step > 0) {
        for (const GpuContextInput& input : args.contextInputs) {
            if (input.view.buffer) {
                previous = &input.view;
                break;
            }
        }
        if (!previous) {
            return eStatusFailed;
        }
    }
    const GpuImageView* source = (!args.inputs.empty() && args.inputs[0].buffer) ? &args.inputs[0] : nullptr;
    const int divisor = (step == count - 1) ? count : 0;

    return LoopFold::recordGpu(operation, args, previous, source, alphaIndexOf(query.plane), divisor) ? eStatusOK : eStatusFailed;
}

StatusEnum
LoopEnd::render(const RenderActionArgs& args)
{
    const RunningRenderScope running(this);
    if (abortIfEditedSinceFrameStart()) {
        return eStatusOK;
    }
    const Resolved resolved = resolveAt(args.time);

    if (!resolved.message.empty() || (resolved.folded <= 0)) {
        return eStatusFailed;
    }
    const RenderContextPtr context = getCurrentRenderContext();
    if (crossFrameDriven(args.time)) {
        return renderCrossFrameOutput(args, context, resolved.loopName);
    }
    if (resolved.mapBlend) {
        return renderMapBlend(args, resolved, context);
    }
    const std::vector<Iteration> iterations = foldedIterations(resolved, context, args.time);
    const int count = resolved.folded;
    const int step = foldStepOf(context, count);
    // Outside a scheduler task there is no store to find the previous step in.
    const bool chained = AppTLS::isRunningScheduledTask();

    // Feedback without a frame store outputs the chain's last iteration, driven once per render
    // whatever the number of rectangles rendered: the host does not pre-render the input.
    ImagePtr feedbackOutput;
    const bool feedbackChain = drivesFeedbackChain(resolved);
    if (feedbackChain) {
        FeedbackStep last;
        last.tail = getNode()->getInput(0);
        last.context = iterations.front().context;
        last.time = iterations.front().time;
        last.iteration = resolved.singlePass;
        last.count = resolved.count;
        const RenderRoIRetCode code = feedbackImage(this, last, args.view, args.mappedScale, args.byPassCache, &feedbackOutput);
        if (code == eRenderRoIRetCodeAborted) {
            return eStatusOK;
        }
        if (code != eRenderRoIRetCodeOk) {
            return eStatusFailed;
        }
    }
    KnobChoicePtr operationKnob = _operation.lock();
    // A single iteration summed onto black is that iteration, whatever the Operation.
    const LoopFold::OperationEnum operation = (resolved.singlePass >= 0) ? LoopFold::eOperationSum
        : operationKnob                                                  ? (LoopFold::OperationEnum)operationKnob->getValue()
                                                                         : LoopFold::eOperationMean;
    const RectI& roi = args.roi;
    const int width = roi.width();
    const int height = roi.height();

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& dst = it->second;
        if (!dst || (dst->getBitDepth() != eImageBitDepthFloat)) {
            return eStatusFailed;
        }
        const int nComps = (int)dst->getComponentsCount();
        const int alphaIndex = alphaIndexOf(it->first);
        const std::size_t rowSize = (std::size_t)width * nComps;
        std::vector<float> acc(rowSize * height, LoopFold::initialValue(operation));

        // Without the previous step's output, the steps up to this one are folded here, in the
        // same order and with the same arithmetic, so the result does not depend on which ran.
        int first = 0;
        if (chained && (step > 0) && takePreviousStep(args, context, step, it->first, nComps, acc.data())) {
            first = step;
        }
        // One iteration image at a time: each is folded in and released before the next is pulled.
        for (int k = first; k <= step; ++k) {
            if (abortIfEditedSinceFrameStart() || aborted()) {
                return eStatusOK;
            }
            ImagePtr src;
            if (feedbackChain) {
                src = asFoldInput(feedbackOutput, roi, it->first);
            } else {
                const Iteration& iteration = iterations[iterationOfStep(k, resolved)];
                InputContextScope scope(this, iteration.context);
                RectI inputRoI;
                src = getImage(0, iteration.time, args.mappedScale, args.view, NULL, &it->first, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &inputRoI);
            }
            const bool usable = src && (src->getBitDepth() == eImageBitDepthFloat);
            const int srcComps = usable ? (int)src->getComponentsCount() : 0;
            const RectI covered = usable ? roi.intersect(src->getBounds()) : RectI();
            Image::ReadAccess access = usable ? src->getReadRights() : Image::ReadAccess(NULL);
            for (int y = roi.y1; y < roi.y2; ++y) {
                const bool rowCovered = !covered.isNull() && (y >= covered.y1) && (y < covered.y2);
                const float* srcRow = rowCovered ? (const float*)access.pixelAt(covered.x1, y) : NULL;
                LoopFold::foldRow(operation, srcRow, srcComps, covered.x1, covered.x2, &acc[(std::size_t)(y - roi.y1) * rowSize], nComps, alphaIndex, roi.x1, roi.x2);
            }
        }
        // The last iteration was pulled before this check, so an edit after it reached none.
        if (abortIfEditedSinceFrameStart() || aborted()) {
            return eStatusOK;
        }
        if (step == count - 1) {
            LoopFold::finishRow(operation, count, acc.data(), acc.size());
        }

        Image::WriteAccess out(dst.get());
        for (int y = roi.y1; y < roi.y2; ++y) {
            float* dstPix = (float*)out.pixelAt(roi.x1, y);
            if (!dstPix) {
                return eStatusFailed;
            }
            const float* accRow = &acc[(std::size_t)(y - roi.y1) * rowSize];
            std::copy(accRow, accRow + rowSize, dstPix);
        }
    }

    return eStatusOK;
}

bool
LoopEnd::offersRenderContinuation() const
{
    return isMapBlend();
}

bool
LoopEnd::supportsRenderContinuationOnGpu() const
{
    return isMapBlend() && LoopMapBlend::hasGpuKernel();
}

StatusEnum
LoopEnd::renderMapBlendGpu(const GpuRenderArgs& args,
                           const Resolved& resolved)
{
    const GpuQuery& query = args.query;
    const int count = resolved.folded;
    const std::vector<Iteration> iterations = foldedIterations(resolved, getCurrentRenderContext(), query.time);
    std::vector<LoopMapBlend::GpuIteration> taps;

    taps.reserve(args.continuationInputs.size());
    for (const GpuContinuationInput& input : args.continuationInputs) {
        int k = 0;
        while ((k < count) && !((iterations[k].time == input.time) && sameRenderContext(iterations[k].context, input.context))) {
            ++k;
        }
        if (k == count) {
            return eStatusFailed;
        }
        // Each of an iteration's disjoint regions requested it again, and each request reads its whole output.
        const bool tapped = std::any_of(taps.begin(), taps.end(), [k](const LoopMapBlend::GpuIteration& tap) {
            return tap.iteration == k;
        });
        if (tapped) {
            continue;
        }
        LoopMapBlend::GpuIteration tap;
        tap.iteration = k;
        tap.view = &input.view;
        taps.push_back(tap);
    }
    // A pixel sums its taps in iteration order, as the CPU does.
    std::stable_sort(taps.begin(), taps.end(), [](const LoopMapBlend::GpuIteration& a, const LoopMapBlend::GpuIteration& b) {
        return a.iteration < b.iteration;
    });

    LoopMapBlend::GpuMap map;
    // As readMapPlane(): no Map reads 0, a Map reads its remapped black beyond its image or
    // everywhere when its channel does not resolve.
    if (getInput(kLoopEndInputMap)) {
        const MapInputParams params = _map.bake(KnobReader(query.time, query.view));
        map.invert = params.invert;
        map.smooth = params.smooth;
        map.exponent = params.exponent;
        map.outside = params.remap(0.f);
        ImageLayerDesc layer;
        int channel = -1;
        const bool resolves = _map.resolveChannel(this, kLoopEndInputMap, query.time, query.view, &layer, &channel);
        if (resolves && ((int)args.inputs.size() > kLoopEndInputMap) && args.inputs[kLoopEndInputMap].buffer) {
            map.view = &args.inputs[kLoopEndInputMap];
            map.channel = channel;
        }
    }

    return LoopMapBlend::recordGpu(args, map, taps, count, mapBlendInterpolation()) ? eStatusOK : eStatusFailed;
}

bool
LoopEnd::getInputLayersRead(int inputNb,
                            double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers)
{
    if (inputNb == kLoopEndInputMap) {
        return _map.getInputLayersRead(this, kLoopEndInputMap, time, view, layers);
    }

    return NativeEffectBase::getInputLayersRead(inputNb, time, view, layers);
}

ImageLayerDesc
LoopEnd::mapBlendLayer(double time,
                       ViewIdx view) const
{
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    if (metadata) {
        ImageLayerDesc layer, pairedLayer;
        getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
        if (layer.getNumComponents() > 0) {
            return layer;
        }
    }

    return ImageLayerDesc::getRGBAComponents();
}

LoopEnd::RenderContinuationRequest
LoopEnd::mapBlendRequest(const Iteration& iteration,
                         ViewIdx view,
                         unsigned int mipmapLevel,
                         const RectI& region,
                         const ImageLayerDesc& layer) const
{
    const EffectInstancePtr source = getInput(kLoopEndInputSource);
    NodeMetadataConstPtr metadata = getRenderMetadata(iteration.time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    RenderContinuationRequest request;

    request.node = source ? source->getNode() : NodePtr();
    request.context = iteration.context;
    request.time = iteration.time;
    request.view = view;
    request.roi = region.toCanonical_noClipping(mipmapLevel, par);
    request.comps.push_back(layer);

    return request;
}

bool
LoopEnd::readMapPlane(double time,
                      ViewIdx view,
                      unsigned int mipmapLevel,
                      const RectI& window,
                      const RenderContextPtr& context,
                      MapPlane* plane)
{
    const EffectInstancePtr map = getInput(kLoopEndInputMap);
    if (!map) {
        plane->reset(window, 0.f);

        return true;
    }
    const MapInputParams params = _map.bake(KnobReader(time, view));
    ImageLayerDesc layer;
    int channel = -1;
    if (!_map.resolveChannel(this, kLoopEndInputMap, time, view, &layer, &channel)) {
        MapInput::fill(NULL, -1, params, window, plane);

        return true;
    }
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    RenderContinuationRequest request;
    request.node = map->getNode();
    request.context = context;
    request.time = time;
    request.view = view;
    request.roi = window.toCanonical_noClipping(mipmapLevel, par);
    request.comps.push_back(layer);
    std::map<ImageLayerDesc, ImagePtr> planes;
    if (pullRenderContinuationRequest(request, mipmapLevel, &planes) != eRenderRoIRetCodeOk) {
        return false;
    }
    std::map<ImageLayerDesc, ImagePtr>::const_iterator found = planes.find(layer);
    const ImagePtr image = (found != planes.end()) ? found->second : (planes.empty() ? ImagePtr() : planes.begin()->second);
    if (image && (image->getBitDepth() != eImageBitDepthFloat)) {
        return false;
    }
    // Black beyond the Map's image whatever its edge mode: past its region the Map reads 0.
    MapInput::fill(image.get(), channel, params, window, plane, EdgeMode::Black);

    return true;
}

bool
LoopEnd::getRenderContinuation(const RenderContinuationArgs& args,
                               RenderContinuation* continuation)
{
    if (!isMapBlend() || !getInput(kLoopEndInputSource)) {
        return false;
    }
    const Resolved resolved = resolveAt(args.time);
    if (!resolved.message.empty() || !resolved.mapBlend || (resolved.folded <= 0)) {
        return false;
    }
    MapPlane map;
    if (!readMapPlane(args.time, args.view, args.mipmapLevel, args.roi, args.context, &map)) {
        return false;
    }
    RenderCancellation cancel([this]() {
        return abortIfEditedSinceFrameStart() || aborted();
    });
    std::vector<std::vector<RectI>> regions;
    if (!LoopMapBlend::iterationRegions(map, args.roi, resolved.folded, mapBlendInterpolation(), &regions, &cancel)) {
        // The render, aborted, requests nothing more.
        return true;
    }
    const std::vector<Iteration> iterations = foldedIterations(resolved, args.context, args.time);
    const ImageLayerDesc layer = mapBlendLayer(args.time, args.view);
    for (int k = 0; k < resolved.folded; ++k) {
        for (const RectI& region : regions[k]) {
            continuation->requests.push_back(mapBlendRequest(iterations[k], args.view, args.mipmapLevel, region, layer));
        }
    }

    return true;
}

StatusEnum
LoopEnd::renderMapBlend(const RenderActionArgs& args,
                        const Resolved& resolved,
                        const RenderContextPtr& context)
{
    const unsigned int mipmapLevel = args.mappedScale.toMipmapLevel();
    const RectI& roi = args.roi;
    MapPlane map;
    if (!readMapPlane(args.time, args.view, mipmapLevel, roi, context, &map)) {
        return aborted() ? eStatusOK : eStatusFailed;
    }
    const int count = resolved.folded;
    const LoopMapBlend::InterpolationEnum interpolation = mapBlendInterpolation();
    const bool hasSource = (bool)getInput(kLoopEndInputSource);
    RenderCancellation cancel([this]() {
        return abortIfEditedSinceFrameStart() || aborted();
    });
    // The same tiles as the probe's, so each region pulled is one it requested.
    std::vector<std::vector<RectI>> regions(count);
    if (hasSource && !LoopMapBlend::iterationRegions(map, roi, count, interpolation, &regions, &cancel)) {
        return eStatusOK;
    }
    const std::vector<Iteration> iterations = foldedIterations(resolved, context, args.time);
    const std::size_t width = (std::size_t)roi.width();
    const std::size_t height = (std::size_t)roi.height();

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& dst = it->second;
        if (!dst || (dst->getBitDepth() != eImageBitDepthFloat)) {
            return eStatusFailed;
        }
        const int nComps = (int)dst->getComponentsCount();
        const std::size_t rowSize = width * (std::size_t)nComps;
        std::vector<float> acc(rowSize * height, 0.f);
        // In iteration order, one image at a time: a pixel sums its taps in the same order
        // whichever regions were culled. An iteration's regions are disjoint, so a pixel takes it once.
        for (int k = 0; k < count; ++k) {
            for (const RectI& region : regions[k]) {
                if (cancel.check()) {
                    return eStatusOK;
                }
                std::map<ImageLayerDesc, ImagePtr> planes;
                const RenderRoIRetCode code = pullRenderContinuationRequest(mapBlendRequest(iterations[k], args.view, mipmapLevel, region, it->first), mipmapLevel, &planes);
                if (code == eRenderRoIRetCodeAborted) {
                    return eStatusOK;
                }
                if (code != eRenderRoIRetCodeOk) {
                    return eStatusFailed;
                }
                std::map<ImageLayerDesc, ImagePtr>::const_iterator found = planes.find(it->first);
                const ImagePtr pulled = (found != planes.end()) ? found->second : (planes.empty() ? ImagePtr() : planes.begin()->second);
                const ImagePtr src = asFoldInput(pulled, region, it->first);
                if (src && (src->getBitDepth() != eImageBitDepthFloat)) {
                    return eStatusFailed;
                }
                if (!LoopMapBlend::accumulate(map, src.get(), region, k, count, interpolation, roi, nComps, acc.data(), &cancel)) {
                    return eStatusOK;
                }
            }
        }
        if (cancel.check()) {
            return eStatusOK;
        }
        Image::WriteAccess out(dst.get());
        for (int y = roi.y1; y < roi.y2; ++y) {
            float* dstPix = (float*)out.pixelAt(roi.x1, y);
            if (!dstPix) {
                return eStatusFailed;
            }
            const float* accRow = &acc[(std::size_t)(y - roi.y1) * rowSize];
            std::copy(accRow, accRow + rowSize, dstPix);
        }
    }

    return eStatusOK;
}

StatusEnum
LoopEnd::renderCrossFrameOutput(const RenderActionArgs& args,
                                const RenderContextPtr& context,
                                const std::string& loopName)
{
    U64 contextKey = 0;
    const RenderContextPtr base = crossFrameBase(context, loopName, &contextKey);
    ImagePtr src;
    const RenderRoIRetCode code = crossFrameImage(this, base, (int)args.time, args.view, args.mappedScale, args.byPassCache, &src);

    if (code == eRenderRoIRetCodeAborted) {
        return eStatusOK;
    }
    if (code != eRenderRoIRetCodeOk) {
        return eStatusFailed;
    }
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& dst = it->second;
        if (!dst) {
            return eStatusFailed;
        }
        const RectI covered = src ? args.roi.intersect(src->getBounds()) : RectI();
        if (covered != args.roi) {
            dst->fillZero(args.roi);
        }
        if (covered.isNull()) {
            continue;
        }
        if ((src->getComponents() == dst->getComponents()) && (src->getBitDepth() == dst->getBitDepth())) {
            dst->pasteFrom(*src, covered, false);
            continue;
        }
        const int srcComps = (int)src->getComponentsCount();
        src->convertToFormat(covered, (srcComps == 4) ? 3 : ((srcComps == 1) ? 0 : -1), false, dst.get());
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
