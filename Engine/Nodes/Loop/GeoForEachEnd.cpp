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

#include "GeoForEachEnd.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/FrameArgsOverlay.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Loop/GeoForEachBegin.h"
#include "Engine/Nodes/Loop/GeoForEachBench.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/PyRFV.h"
#include "Engine/TLSHolder.h"
#include "Global/PythonUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

const LoopEndKind&
forEachKind()
{
    static const LoopEndKind kind = { &GeoForEachBegin::isGeoForEachBegin, &GeoForEachEnd::isGeoForEachEnd };

    return kind;
}

struct FeedbackRegistry {
    std::mutex mutex;
    std::unordered_map<U64, std::weak_ptr<const GeoDetail>> details;
    std::size_t sweepSize = 1024;
};

FeedbackRegistry&
feedbackRegistry()
{
    static FeedbackRegistry registry;

    return registry;
}

// A helper of the merge's parallel cooks reads the frame args the calling thread had when it handed
// the iterations out: the links of that chain never change, whatever the calling thread pushes for
// the iterations it cooks itself. It does not inherit the calling thread's TLS, which those
// iterations do write. It borrows the render's abort state, so a body node polling aborted() stops
// mid-iteration on the helper as on the caller.
struct LoopAbortState {
    bool isRenderResponseToUserInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;
};

class HelperIterationScope {
public:
    HelperIterationScope(const FrameRenderContext* frameContext,
                         const IsolatedJob* job,
                         int runnablePriority,
                         bool scheduledTask,
                         const FrameArgsOverlayPtr& frameArgsHead,
                         const LoopAbortState& abort)
        : _frame(frameContext, 1, runnablePriority, scheduledTask)
        , _previousJob(IsolatedJob::exchangeCurrent(job))
        , _abort(abort.isRenderResponseToUserInteraction, abort.abortInfo, abort.treeRoot)
    {
        // _frame puts the head it found back when it ends.
        FrameArgsOverlay::exchangeHead(frameArgsHead);
    }

    ~HelperIterationScope()
    {
        IsolatedJob::exchangeCurrent(_previousJob);
    }

    HelperIterationScope(const HelperIterationScope&) = delete;
    HelperIterationScope& operator=(const HelperIterationScope&) = delete;

private:
    AppTLS::FrameContextScope _frame;
    const IsolatedJob* _previousJob;
    EffectInstance::InheritedAbortScope _abort;
};

thread_local GeoForEachCook* tCurrentCook = NULL;
thread_local GeoForEachIteration* tCurrentIteration = NULL;

// Whether context holds anything base does not.
bool
differsFromBase(const RenderContextPtr& context,
                const RenderContextPtr& base)
{
    if (!context || (context == base)) {
        return false;
    }
    for (const RenderContext::Entry& entry : context->entries()) {
        const RenderContextValue* shared = base ? base->find(entry.first) : NULL;
        if (!shared || !renderContextValuesEqual(entry.second, *shared)) {
            return true;
        }
    }

    return false;
}

} // anonymous namespace

GeoForEachCook::GeoForEachCook(const GeoForEachEnd* end,
                               const GeoForEachEnd::Settings& settings,
                               const std::string& loopName,
                               const RenderContextPtr& base)
    : _settings(settings)
    , _pieceVariables(GeoForEachEnd::pieceVariables(loopName))
    , _base(base)
    , _graphGeneration(LoopEnd::getGraphGeneration())
    , _enclosing(tCurrentCook)
    , _enclosingIteration(tCurrentIteration)
{
    for (const NodePtr& node : end->getBegins()) {
        const EffectInstancePtr effect = node->getEffectInstance();
        const GeoForEachBegin* begin = dynamic_cast<const GeoForEachBegin*>(effect.get());
        if (begin && (begin->pairedEnd().get() == end)) {
            _begins.push_back(effect);
        }
    }
}

GeoForEachCook::Scope::Scope(GeoForEachCook* cook)
    : _previous(tCurrentCook)
{
    tCurrentCook = cook;
}

GeoForEachCook::Scope::~Scope()
{
    tCurrentCook = _previous;
}

GeoForEachCook*
GeoForEachCook::current()
{
    return tCurrentCook;
}

GeoForEachCook*
GeoForEachCook::of(const GeoForEachBegin* begin)
{
    for (GeoForEachCook* cook = tCurrentCook; cook; cook = cook->_enclosing) {
        for (const EffectInstancePtr& opens : cook->_begins) {
            if (opens.get() == begin) {
                return (cook->_graphGeneration == LoopEnd::getGraphGeneration()) ? cook : NULL;
            }
        }
    }

    return NULL;
}

bool
GeoForEachCook::variesPerIteration(const RenderContextPtr& context) const
{
    return differsFromBase(context, _base);
}

GeoDetailConstPtr
GeoForEachCook::findIn(const KeptInputs& kept,
                       const EffectInstancePtr& input,
                       const RenderContextPtr& context,
                       double time,
                       ViewIdx view,
                       bool byPassCache)
{
    const U64 contextKey = context ? context->hash() : 0;
    const auto range = kept.equal_range(input.get());
    for (auto it = range.first; it != range.second; ++it) {
        const KeptInput& candidate = it->second;
        if ((candidate.contextKey == contextKey) && (candidate.time == time) && (candidate.view == view) && (candidate.byPassCache == byPassCache)) {
            return candidate.detail;
        }
    }

    return GeoDetailConstPtr();
}

GeoDetailConstPtr
GeoForEachCook::findInput(const EffectInstancePtr& input,
                          const RenderContextPtr& context,
                          double time,
                          ViewIdx view,
                          bool byPassCache) const
{
    return findIn(_inputs, input, context, time, view, byPassCache);
}

void
GeoForEachCook::keepInput(const EffectInstancePtr& input,
                          const RenderContextPtr& context,
                          double time,
                          ViewIdx view,
                          bool byPassCache,
                          const GeoDetailConstPtr& detail)
{
    if (_sealed || !detail || variesPerIteration(context)) {
        return;
    }
    // Evaluating the input keeps it itself when it belongs to an enclosing iteration.
    if (findInput(input, context, time, view, byPassCache)) {
        return;
    }
    _inputs.emplace(input.get(), KeptInput { input, context ? context->hash() : 0, time, view, byPassCache, detail });
}

GeoDetailConstPtr
GeoForEachCook::findEnclosingOutput(const EffectInstancePtr& effect,
                                    const RenderContextPtr& context,
                                    double time,
                                    ViewIdx view,
                                    bool byPassCache) const
{
    GeoDetailConstPtr found = findInput(effect, context, time, view, byPassCache);
    if (!found && _sealed) {
        std::lock_guard<std::mutex> lock(_lateMutex);
        found = findIn(_late, effect, context, time, view, byPassCache);
    }

    return found;
}

void
GeoForEachCook::keepEnclosingOutput(const EffectInstancePtr& effect,
                                    const RenderContextPtr& context,
                                    double time,
                                    ViewIdx view,
                                    bool byPassCache,
                                    const GeoDetailConstPtr& detail)
{
    if (!_sealed) {
        keepInput(effect, context, time, view, byPassCache, detail);

        return;
    }
    std::lock_guard<std::mutex> lock(_lateMutex);
    if (!findIn(_late, effect, context, time, view, byPassCache)) {
        _late.emplace(effect.get(), KeptInput { effect, context ? context->hash() : 0, time, view, byPassCache, detail });
    }
}

const GeoPiecePartition*
GeoForEachCook::findPartition(const GeoDetailConstPtr& detail) const
{
    for (const KeptPartition& kept : _partitions) {
        if (kept.detail == detail) {
            return kept.partition.get();
        }
    }

    return NULL;
}

void
GeoForEachCook::keepPartition(const GeoDetailConstPtr& detail,
                              const GeoPiecePartitionConstPtr& partition)
{
    // A loop nested in this one's first iteration may ask from several threads, on all of which that
    // loop is the current one.
    if (!_sealed && (tCurrentCook == this)) {
        _partitions.push_back(KeptPartition { detail, partition });
    }
}

GeoForEachIteration::GeoForEachIteration(GeoForEachCook* cook,
                                         GeoForEachIteration* enclosing,
                                         const RenderContextPtr& base,
                                         const RenderContextPtr& context)
    : _cook(cook)
    , _previous(tCurrentIteration)
    , _enclosing((enclosing == tCurrentIteration) ? enclosing : NULL)
    , _base(base)
    , _context(context)
{
    tCurrentIteration = this;
}

GeoForEachIteration::~GeoForEachIteration()
{
    tCurrentIteration = _previous;
}

GeoForEachIteration*
GeoForEachIteration::current()
{
    return tCurrentIteration;
}

bool
GeoForEachIteration::agreesWith(const RenderContextPtr& context) const
{
    for (const RenderContext::Entry& entry : context->entries()) {
        if (!entry.first.isOneUse()) {
            continue;
        }
        const RenderContextValue* own = _context ? _context->find(entry.first) : NULL;
        if (!own || !renderContextValuesEqual(entry.second, *own)) {
            return false;
        }
    }

    return true;
}

bool
GeoForEachIteration::handles(const RenderContextPtr& context) const
{
    for (const GeoForEachIteration* it = this; it && it->agreesWith(context); it = it->_enclosing) {
        if (it->_cook || differsFromBase(context, it->_base)) {
            return true;
        }
    }

    return false;
}

GeoDetailConstPtr
GeoForEachIteration::find(const Output& output) const
{
    for (const GeoForEachIteration* it = this; it && it->agreesWith(output.context); it = it->_enclosing) {
        if (differsFromBase(output.context, it->_base)) {
            for (const Kept& kept : it->_kept) {
                if ((kept.effect == output.effect.get()) && (kept.nodeHash == output.nodeHash) && (kept.time == output.time) && (kept.view == output.view) && (kept.byPassCache == output.byPassCache)) {
                    return kept.detail;
                }
            }

            return GeoDetailConstPtr();
        }
        if (it->_cook) {
            if (GeoDetailConstPtr kept = it->_cook->findEnclosingOutput(output.effect, output.context, output.time, output.view, output.byPassCache)) {
                return kept;
            }
        }
    }

    return GeoDetailConstPtr();
}

void
GeoForEachIteration::keep(const Output& output,
                          const GeoDetailConstPtr& detail)
{
    for (GeoForEachIteration* it = this; it && it->agreesWith(output.context); it = it->_enclosing) {
        if (differsFromBase(output.context, it->_base)) {
            it->_kept.push_back(Kept { output.effect.get(), output.nodeHash, output.time, output.view, output.byPassCache, detail });

            return;
        }
        if (it->_cook) {
            it->_cook->keepEnclosingOutput(output.effect, output.context, output.time, output.view, output.byPassCache, detail);
        }
    }
}

GeoForEachEnd::GeoForEachEnd(NodePtr node)
    : NativeEffectBase(node)
    , _pairing(forEachKind())
{
}

GeoForEachEnd::~GeoForEachEnd()
{
}

const NodeSpec*
GeoForEachEnd::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

bool
GeoForEachEnd::isGeoForEachEnd(const NodePtr& node)
{
    return node && (node->getPluginID() == PLUGINID_NATRON_GEOFOREACHEND);
}

std::shared_ptr<GeoForEachEnd>
GeoForEachEnd::pairedEndOf(const NodePtr& begin)
{
    const NodePtr end = loopPairedEnd(forEachKind(), begin);

    return end ? std::dynamic_pointer_cast<GeoForEachEnd>(end->getEffectInstance()) : std::shared_ptr<GeoForEachEnd>();
}

std::vector<NodePtr>
GeoForEachEnd::getBegins() const
{
    return _pairing.getBegins(getNode());
}

std::string
GeoForEachEnd::getLoopName() const
{
    KnobStringPtr name = _loopName.lock();
    const std::string value = name ? name->getValue() : std::string();

    return value.empty() ? getScriptName_mt_safe() : value;
}

RenderContextName
GeoForEachEnd::hiddenVariable(const std::string& loopName,
                              const std::string& name)
{
    return RenderContextName("geoForEach." + loopName, name);
}

GeoForEachEnd::PieceVariables
GeoForEachEnd::pieceVariables(const std::string& loopName)
{
    return PieceVariables { RenderContextName::oneUse("geoForEach." + loopName, kGeoForEachHiddenPiece),
                            hiddenVariable(loopName, kGeoForEachHiddenPiece) };
}

const RenderContextValue*
GeoForEachEnd::PieceVariables::find(const RenderContextPtr& context) const
{
    if (!context) {
        return NULL;
    }
    const RenderContextValue* found = context->find(oneUse);

    return found ? found : context->find(kept);
}

const std::vector<std::string>&
GeoForEachEnd::loopVariables()
{
    static const std::vector<std::string> names = { "iteration", "numiterations", "count", "t", "value", "ivalue", "svalue", "frame" };

    return names;
}

std::string
GeoForEachEnd::getBlockLoopName() const
{
    return getLoopName();
}

std::vector<NodePtr>
GeoForEachEnd::getBlockBegins() const
{
    return getBegins();
}

KnobStringPtr
GeoForEachEnd::getBlockNameKnob() const
{
    return _loopName.lock();
}

const std::vector<std::string>&
GeoForEachEnd::getBlockVariables() const
{
    return loopVariables();
}

RenderContextPtr
GeoForEachEnd::getBlockPreviewContext(const RenderContextPtr& base,
                                      double time) const
{
    const Settings s = readSettings();
    const bool pieces = (s.iteration == eGeoForEachIteratePieces);
    const int wanted = std::max(0, s.singlePassIteration);
    Iteration iteration;
    std::int64_t count = 0;

    if (pieces) {
        QMutexLocker locker(&_cookedMutex);
        count = (std::int64_t)_cookedPieces.size();
        if (count > 0) {
            iteration = _cookedPieces[(std::size_t)std::min<std::int64_t>(count - 1, wanted)];
        }
    } else {
        count = s.iterations;
        if (count > 0) {
            iteration.index = std::min<std::int64_t>(count - 1, wanted);
            iteration.value = s.startValue + (double)iteration.index * s.increment;
            iteration.ivalue = (std::int64_t)std::llround(iteration.value);
        }
    }
    if (count <= 0) {
        iteration = Iteration();
        iteration.index = wanted;
        iteration.value = (double)wanted;
        iteration.ivalue = wanted;
        count = wanted + 1;
    }

    return iterationContext(base ? base : RenderContext::empty(), getLoopName(), iteration, count, time, ePieceNamingNone, GeoDetailConstPtr());
}

GeoForEachEnd::Settings
GeoForEachEnd::readSettings() const
{
    Settings s;
    KnobChoicePtr iterationMethod = _iterationMethod.lock();
    KnobChoicePtr gatherMethod = _gatherMethod.lock();
    KnobIntPtr iterations = _iterations.lock();
    KnobDoublePtr startValue = _startValue.lock();
    KnobDoublePtr increment = _increment.lock();
    KnobChoicePtr pieceElements = _pieceElements.lock();
    KnobChoicePtr pieceMethod = _pieceMethod.lock();
    KnobStringPtr pieceAttribute = _pieceAttribute.lock();
    KnobIntPtr maxIterations = _maxIterations.lock();
    KnobBoolPtr singlePass = _singlePass.lock();
    KnobIntPtr singlePassIteration = _singlePassIteration.lock();
    KnobStringPtr stopCondition = _stopCondition.lock();
    KnobStringPtr stopAttribute = _stopAttribute.lock();

    if (iterationMethod) {
        s.iteration = (GeoForEachIterationEnum)iterationMethod->getValue();
    }
    if (gatherMethod) {
        s.gather = (GeoForEachGatherEnum)gatherMethod->getValue();
    }
    if (iterations) {
        s.iterations = std::max(0, iterations->getValue());
    }
    if (startValue) {
        s.startValue = startValue->getValue();
    }
    if (increment) {
        s.increment = increment->getValue();
    }
    if (pieceElements) {
        s.pieces.elements = (GeoPieceElementsEnum)pieceElements->getValue();
    }
    if (pieceMethod) {
        s.pieces.method = (GeoPieceMethodEnum)pieceMethod->getValue();
    }
    if (pieceAttribute) {
        s.pieces.attribute = pieceAttribute->getValue();
    }
    if (maxIterations) {
        s.maxIterations = std::max(1, maxIterations->getValue());
    }
    if (singlePass) {
        s.singlePass = singlePass->getValue();
    }
    if (singlePassIteration) {
        s.singlePassIteration = std::max(0, singlePassIteration->getValue());
    }
    if (stopCondition) {
        s.stopCondition = stopCondition->getValue();
        if (s.stopCondition.find_first_not_of(" \t\r\n") == std::string::npos) {
            s.stopCondition.clear();
        }
    }
    if (stopAttribute) {
        s.stopAttribute = stopAttribute->getValue();
    }

    return s;
}

GeoForEachIterationEnum
GeoForEachEnd::getIterationMethod() const
{
    KnobChoicePtr iterationMethod = _iterationMethod.lock();

    return iterationMethod ? (GeoForEachIterationEnum)iterationMethod->getValue() : Settings().iteration;
}

void
GeoForEachEnd::appendBeginKnobsHash(ContentHasher& h) const
{
    const Settings s = readSettings();

    h.appendI64((std::int64_t)s.iteration);
    h.appendI64((std::int64_t)s.pieces.elements);
    h.appendI64((std::int64_t)s.pieces.method);
    h.appendString(s.pieces.attribute);
    h.appendI64(s.iterations);
    h.appendDouble(s.startValue);
    h.appendDouble(s.increment);
    h.appendI64(s.singlePass ? s.singlePassIteration : 0);
}

U64
GeoForEachEnd::publishFeedback(const GeoDetailConstPtr& detail)
{
    const U64 hash = detail->contentHash();
    FeedbackRegistry& registry = feedbackRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    // Details the geometry cache still holds survive a sweep, so sweeping at a fixed size would scan
    // every live entry on each publish of a long Feedback loop.
    if (registry.details.size() >= registry.sweepSize) {
        for (auto it = registry.details.begin(); it != registry.details.end();) {
            it = it->second.expired() ? registry.details.erase(it) : std::next(it);
        }
        registry.sweepSize = std::max<std::size_t>(1024, registry.details.size() * 2);
    }
    registry.details[hash] = detail;

    return hash;
}

GeoDetailConstPtr
GeoForEachEnd::findFeedback(U64 contentHash)
{
    FeedbackRegistry& registry = feedbackRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.details.find(contentHash);

    return (it == registry.details.end()) ? GeoDetailConstPtr() : it->second.lock();
}

void
GeoForEachEnd::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr iterationMethod = createKnob<KnobChoice>(tr("Iteration Method").toStdString());
    iterationMethod->setName(kGeoForEachEndParamIterationMethod);
    iterationMethod->setAnimationEnabled(false);
    iterationMethod->setHintToolTip(tr("What the iterations step through."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("pieces", tr("Pieces or Points").toStdString(),
                                       tr("One iteration per piece of the piece geometry, as Piece Elements and Piece Method split it.").toStdString()));
        options.push_back(ChoiceOption("count", tr("Count").toStdString(),
                                       tr("Iterations iterations, whose value goes from Start Value by Increment.").toStdString()));
        iterationMethod->populateChoices(options);
    }
    iterationMethod->setDefaultValue((int)eGeoForEachIteratePieces);
    page->addKnob(iterationMethod);
    _iterationMethod = iterationMethod;

    KnobChoicePtr gatherMethod = createKnob<KnobChoice>(tr("Gather Method").toStdString());
    gatherMethod->setName(kGeoForEachEndParamGatherMethod);
    gatherMethod->setAnimationEnabled(false);
    gatherMethod->setHintToolTip(tr("How the iterations make the output."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("merge", tr("Merge").toStdString(),
                                       tr("Every iteration's result, merged in iteration order as GeoMerge merges. The iterations cook in parallel.").toStdString()));
        options.push_back(ChoiceOption("feedback", tr("Feedback").toStdString(),
                                       tr("Each iteration starts from the result of the one before, which a GeoForEachBegin set to Fetch Feedback outputs; "
                                          "the last result is the output. The iterations cook one after the other.")
                                           .toStdString()));
        gatherMethod->populateChoices(options);
    }
    gatherMethod->setDefaultValue((int)eGeoForEachGatherMerge);
    page->addKnob(gatherMethod);
    _gatherMethod = gatherMethod;

    KnobChoicePtr pieceElements = createKnob<KnobChoice>(tr("Piece Elements").toStdString());
    pieceElements->setName(kGeoForEachEndParamPieceElements);
    pieceElements->setAnimationEnabled(false);
    pieceElements->setHintToolTip(tr("Whether pieces are made of primitives, with the points they use, or of points."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(),
                                       tr("A piece is primitives and the points they use.").toStdString()));
        options.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                       tr("A piece is points and the primitives all of whose points it holds.").toStdString()));
        pieceElements->populateChoices(options);
    }
    pieceElements->setDefaultValue((int)eGeoPieceElementsPrimitives);
    page->addKnob(pieceElements);
    _pieceElements = pieceElements;

    KnobChoicePtr pieceMethod = createKnob<KnobChoice>(tr("Piece Method").toStdString());
    pieceMethod->setName(kGeoForEachEndParamPieceMethod);
    pieceMethod->setAnimationEnabled(false);
    pieceMethod->setHintToolTip(tr("How the piece geometry splits into pieces."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("attribute", tr("Attribute").toStdString(),
                                       tr("Elements with the same value of Piece Attribute, an integer or string attribute of the Piece Elements. Pieces are in ascending value order, numeric or lexical.").toStdString()));
        options.push_back(ChoiceOption("connectivity", tr("Connectivity").toStdString(),
                                       tr("Elements connected through shared points. Pieces are numbered in the order of their first element.").toStdString()));
        options.push_back(ChoiceOption("each", tr("Each Element").toStdString(),
                                       tr("Every primitive or point on its own.").toStdString()));
        pieceMethod->populateChoices(options);
    }
    pieceMethod->setDefaultValue((int)eGeoPieceMethodConnectivity);
    page->addKnob(pieceMethod);
    _pieceMethod = pieceMethod;

    KnobStringPtr pieceAttribute = createKnob<KnobString>(tr("Piece Attribute").toStdString());
    pieceAttribute->setName(kGeoForEachEndParamPieceAttribute);
    pieceAttribute->setAnimationEnabled(false);
    pieceAttribute->setHintToolTip(tr("The integer or string attribute whose values split the pieces under Piece Method Attribute, "
                                      "such as name. Missing on the piece geometry is an error."));
    pieceAttribute->setDefaultValue("name");
    page->addKnob(pieceAttribute);
    _pieceAttribute = pieceAttribute;

    KnobIntPtr iterations = createKnob<KnobInt>(tr("Iterations").toStdString());
    iterations->setName(kGeoForEachEndParamIterations);
    iterations->setAnimationEnabled(false);
    iterations->setHintToolTip(tr("How many times the body cooks under Iteration Method Count. 0 outputs empty geometry."));
    iterations->setMinimum(0);
    iterations->setDisplayMinimum(0);
    iterations->setDisplayMaximum(100);
    iterations->setDefaultValue(10);
    page->addKnob(iterations);
    _iterations = iterations;

    KnobDoublePtr startValue = createKnob<KnobDouble>(tr("Start Value").toStdString());
    startValue->setName(kGeoForEachEndParamStartValue);
    startValue->setAnimationEnabled(false);
    startValue->setHintToolTip(tr("loop.value of the first iteration under Iteration Method Count."));
    startValue->setDefaultValue(0.);
    page->addKnob(startValue);
    _startValue = startValue;

    KnobDoublePtr increment = createKnob<KnobDouble>(tr("Increment").toStdString());
    increment->setName(kGeoForEachEndParamIncrement);
    increment->setAnimationEnabled(false);
    increment->setHintToolTip(tr("What loop.value grows by from one iteration to the next under Iteration Method Count."));
    increment->setDefaultValue(1.);
    page->addKnob(increment);
    _increment = increment;

    KnobIntPtr maxIterations = createKnob<KnobInt>(tr("Max Iterations").toStdString());
    maxIterations->setName(kGeoForEachEndParamMaxIterations);
    maxIterations->setAnimationEnabled(false);
    maxIterations->setHintToolTip(tr("A safety cap on the iterations cooked: more than this, from Iterations or from the pieces, is an error, except under Single Pass, which cooks one."));
    maxIterations->setMinimum(1);
    maxIterations->setDisplayMinimum(1);
    maxIterations->setDisplayMaximum(kGeoForEachEndDefaultMaxIterations);
    maxIterations->setDefaultValue(kGeoForEachEndDefaultMaxIterations);
    page->addKnob(maxIterations);
    _maxIterations = maxIterations;

    KnobBoolPtr singlePass = createKnob<KnobBool>(tr("Single Pass").toStdString());
    singlePass->setName(kGeoForEachEndParamSinglePass);
    singlePass->setAnimationEnabled(false);
    singlePass->setHintToolTip(tr("Cooks only the Single Pass Iteration and outputs its result, to look at one piece or iteration. "
                                  "Under Feedback it starts from the GeoForEachBegin's input."));
    singlePass->setDefaultValue(false);
    page->addKnob(singlePass);
    _singlePass = singlePass;

    KnobIntPtr singlePassIteration = createKnob<KnobInt>(tr("Single Pass Iteration").toStdString());
    singlePassIteration->setName(kGeoForEachEndParamSinglePassIteration);
    singlePassIteration->setAnimationEnabled(false);
    singlePassIteration->setHintToolTip(tr("The iteration Single Pass cooks, counted from 0. Past the last iteration is an error. "
                                           "With Single Pass on, a GeoForEachBegin viewed outside a cook of the loop shows this iteration's piece."));
    singlePassIteration->setMinimum(0);
    singlePassIteration->setDisplayMinimum(0);
    singlePassIteration->setDisplayMaximum(64);
    singlePassIteration->setDefaultValue(0);
    page->addKnob(singlePassIteration);
    _singlePassIteration = singlePassIteration;

    KnobStringPtr stopCondition = createKnob<KnobString>(tr("Stop Condition").toStdString());
    stopCondition->setName(kGeoForEachEndParamStopCondition);
    stopCondition->setAnimationEnabled(false);
    stopCondition->setHintToolTip(tr("A Python expression, written as a parameter expression is, evaluated before each iteration "
                                     "with loop.iteration, loop.numiterations, loop.count, loop.t, loop.value, loop.ivalue, "
                                     "loop.svalue and loop.frame of that iteration, also as loops.<name>.*, and the loops.<name>.* of the loops "
                                     "around this one. The loop ends before the first iteration it is true for. It may read "
                                     "parameters, never geometry: Stop Attribute reads geometry. An exception is an error. Empty "
                                     "runs every iteration."));
    stopCondition->setDefaultValue(std::string());
    page->addKnob(stopCondition);
    _stopCondition = stopCondition;

    KnobStringPtr stopAttribute = createKnob<KnobString>(tr("Stop Attribute").toStdString());
    stopAttribute->setName(kGeoForEachEndParamStopAttribute);
    stopAttribute->setAnimationEnabled(false);
    stopAttribute->setHintToolTip(tr("Under Feedback, an integer detail attribute of each iteration's result: when it is not 0 the "
                                     "loop ends there and that result is the output. Empty or missing never stops the loop."));
    stopAttribute->setDefaultValue(std::string());
    page->addKnob(stopAttribute);
    _stopAttribute = stopAttribute;

    KnobStringPtr loopName = createKnob<KnobString>(tr("Loop Name").toStdString());
    loopName->setName(kGeoForEachEndParamLoopName);
    loopName->setAnimationEnabled(false);
    loopName->setHintToolTip(tr("The name of the loops.<name>.* variables this loop sets, so a loop inside it can still "
                                "read this one's. Empty uses the node's script name."));
    loopName->setDefaultValue(kLoopBlockDefaultName);
    page->addKnob(loopName);
    _loopName = loopName;

    KnobStringPtr drivenKnobs = createKnob<KnobString>(tr("Driven Knobs").toStdString());
    drivenKnobs->setName(kLoopBlockParamDrivenKnobs);
    drivenKnobs->setAnimationEnabled(false);
    drivenKnobs->setIsPersistent(false);
    drivenKnobs->setHashExempt(true);
    drivenKnobs->setHintToolTip(tr("The parameters of the loop's body that a loop variable drives: each row's "
                                   "variable, Start, End and Easing can be edited in place. Right-click a "
                                   "parameter in the body and choose Drive from loop to add one.")
                                    .toStdString());
    page->addKnob(drivenKnobs);

    refreshKnobVisibility();
} // GeoForEachEnd::initializeKnobs

void
GeoForEachEnd::refreshKnobVisibility()
{
    const Settings s = readSettings();
    const bool pieces = (s.iteration == eGeoForEachIteratePieces);
    const std::pair<KnobIPtr, bool> knobs[] = {
        { _pieceElements.lock(), pieces },
        { _pieceMethod.lock(), pieces },
        { _pieceAttribute.lock(), pieces && (s.pieces.method == eGeoPieceMethodAttribute) },
        { _iterations.lock(), !pieces },
        { _startValue.lock(), !pieces },
        { _increment.lock(), !pieces },
        { _singlePassIteration.lock(), s.singlePass },
        { _stopAttribute.lock(), s.gather == eGeoForEachGatherFeedback },
    };
    for (const std::pair<KnobIPtr, bool>& knob : knobs) {
        if (knob.first) {
            knob.first->setSecret(!knob.second);
        }
    }
}

void
GeoForEachEnd::refreshStopDependencies()
{
    KnobStringPtr stopCondition = _stopCondition.lock();

    if (!stopCondition) {
        return;
    }
    const std::string expression = stopCondition->getValue();
    stopCondition->setReadDependencyExpression(0, (expression.find_first_not_of(" \t\r\n") == std::string::npos) ? std::string() : expression);
    invalidateRenderContextReads();
}

bool
GeoForEachEnd::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    KnobStringPtr loopName = _loopName.lock();
    KnobChoicePtr iterationMethod = _iterationMethod.lock();
    if ((loopName && (k == loopName.get())) || (iterationMethod && (k == iterationMethod.get()))) {
        // The variables the body and the GeoForEachBegins read move with them.
        invalidateRenderContextReads();
        refreshKnobVisibility();

        return true;
    }
    KnobStringPtr stopCondition = _stopCondition.lock();
    if (stopCondition && (k == stopCondition.get())) {
        refreshStopDependencies();

        return true;
    }
    const KnobIPtr visibility[] = { _gatherMethod.lock(), _pieceMethod.lock(), _singlePass.lock() };
    for (const KnobIPtr& knob : visibility) {
        if (knob && (k == knob.get())) {
            refreshKnobVisibility();

            return true;
        }
    }

    return false;
}

void
GeoForEachEnd::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    // An empty Loop Name follows the script name.
    invalidateRenderContextReads();
}

void
GeoForEachEnd::onEffectCreated(bool /*mayCreateFileDialog*/,
                               const CreateNodeArgs& /*args*/)
{
    LoopBlocks::assignFreeName(this);
}

void
GeoForEachEnd::onKnobsLoaded()
{
    refreshKnobVisibility();
    refreshStopDependencies();
}

StatusEnum
GeoForEachEnd::getPreferredMetadataAt(double /*time*/,
                                      ViewIdx /*view*/,
                                      NodeMetadata& metadata)
{
    // The stop condition may read the frame, or knobs at it.
    if (!readSettings().stopCondition.empty()) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

RenderContextReadSet
GeoForEachEnd::getOverriddenContextVariables(int inputNb) const
{
    RenderContextReadSet overridden;

    if (inputNb != 0) {
        return overridden;
    }
    const std::string loopName = getLoopName();
    for (const std::string& name : loopVariables()) {
        overridden.add(RenderContextName::loop(name));
        overridden.add(RenderContextName::loops(loopName, name));
    }
    const PieceVariables piece = pieceVariables(loopName);
    overridden.add(piece.oneUse);
    overridden.add(piece.kept);
    overridden.add(hiddenVariable(loopName, kGeoForEachHiddenFeedback));

    return overridden;
}

bool
GeoForEachEnd::pullsInputInRender(int inputNb,
                                  double /*time*/,
                                  ViewIdx /*view*/,
                                  const RenderContextPtr& /*context*/) const
{
    return inputNb == 0;
}

void
GeoForEachEnd::appendExtraHashDependents(std::vector<NodePtr>* dependents) const
{
    const std::vector<NodePtr> begins = getBegins();

    dependents->insert(dependents->end(), begins.begin(), begins.end());
}

void
GeoForEachEnd::postMessage(MessageTypeEnum type,
                           const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    refreshLoopMessage(getNode(), type, message, &_posted);
}

StatusEnum
GeoForEachEnd::fail(const std::string& message,
                    std::string* errorMessage)
{
    const std::string full = getScriptName_mt_safe() + ": " + message;

    postMessage(eMessageTypeError, full);
    if (errorMessage) {
        *errorMessage = full;
    }

    return eStatusFailed;
}

GeoForEachEnd::IterationNames
GeoForEachEnd::iterationNames(const std::string& loopName)
{
    IterationNames out;
    for (const std::string& name : loopVariables()) {
        out.loop.push_back(RenderContextName::loop(name));
        out.loops.push_back(RenderContextName::loops(loopName, name));
    }
    out.piece = pieceVariables(loopName);
    out.feedback = hiddenVariable(loopName, kGeoForEachHiddenFeedback);

    return out;
}

RenderContextPtr
GeoForEachEnd::iterationContext(const RenderContextPtr& base,
                                const std::string& loopName,
                                const Iteration& iteration,
                                std::int64_t count,
                                double frame,
                                PieceNamingEnum pieceNaming,
                                const GeoDetailConstPtr& feedback) const
{
    return iterationContext(base, iterationNames(loopName), iteration, count, frame, pieceNaming, feedback);
}

RenderContextPtr
GeoForEachEnd::iterationContext(const RenderContextPtr& base,
                                const IterationNames& names,
                                const Iteration& iteration,
                                std::int64_t count,
                                double frame,
                                PieceNamingEnum pieceNaming,
                                const GeoDetailConstPtr& feedback) const
{
    const double t = (count > 1) ? (double)iteration.index / (double)(count - 1) : 0.;
    RenderContext::Builder builder(base);

    for (const std::vector<RenderContextName>* prefixed : { &names.loop, &names.loops }) {
        const std::vector<RenderContextName>& set = *prefixed;
        builder.set(set[0], iteration.index)
            .set(set[1], count)
            .set(set[2], count)
            .set(set[3], t)
            .set(set[4], iteration.value)
            .set(set[5], iteration.ivalue)
            .set(set[6], iteration.svalue)
            .set(set[7], frame);
    }
    builder.erase(names.piece.oneUse);
    builder.erase(names.piece.kept);
    if (pieceNaming != ePieceNamingNone) {
        builder.set((pieceNaming == ePieceNamingOneUse) ? names.piece.oneUse : names.piece.kept, iteration.piece);
    }
    if (feedback) {
        builder.set(names.feedback, (std::int64_t)publishFeedback(feedback));
    } else {
        builder.erase(names.feedback);
    }

    return builder.build();
}

int
GeoForEachEnd::evaluateStop(const std::vector<Iteration>& iterations,
                            const std::string& loopName,
                            double time,
                            std::string* error) const
{
    static const std::string kLoopsPrefix("loops.");
    KnobStringPtr stopCondition = _stopCondition.lock();
    const std::string expression = stopCondition ? stopCondition->getValue() : std::string();
    const RenderContextPtr context = getCurrentRenderContext();
    const int count = (int)iterations.size();
    int stopAt = count;

    error->clear();
    PythonGILLocker pgl;
    std::string failure;
    PyObject* function = stopCondition ? stopCondition->compileExpressionSource(expression, "<stopCondition>", { "loop", "loops" }, &failure) : NULL;
    PyObject* types = function ? PyImport_ImportModule("types") : NULL;
    PyObject* simpleNamespace = types ? PyObject_GetAttrString(types, "SimpleNamespace") : NULL;
    PyObject* noArgs = simpleNamespace ? PyTuple_New(0) : NULL;
    PyObject* enclosing = noArgs ? PyDict_New() : NULL;
    bool ok = (enclosing != NULL);

    // loops.<name> for every enclosing loop, from the context this loop cooks under.
    if (ok && context) {
        std::map<std::string, PyObject*> loopVariablesByName;
        for (const RenderContext::Entry& entry : context->entries()) {
            if ((entry.first.ns.size() <= kLoopsPrefix.size()) || (entry.first.ns.compare(0, kLoopsPrefix.size(), kLoopsPrefix) != 0)) {
                continue;
            }
            PyObject*& variables = loopVariablesByName[entry.first.ns.substr(kLoopsPrefix.size())];
            if (!variables) {
                variables = PyDict_New();
            }
            PyObject* value = PyRFV::toPython(entry.second);
            ok = ok && variables && value && (PyDict_SetItemString(variables, entry.first.name.c_str(), value) == 0);
            Py_XDECREF(value);
        }
        for (std::map<std::string, PyObject*>::const_iterator it = loopVariablesByName.begin(); it != loopVariablesByName.end(); ++it) {
            PyObject* outer = (ok && it->second) ? PyObject_Call(simpleNamespace, noArgs, it->second) : NULL;
            ok = outer && (PyDict_SetItemString(enclosing, it->first.c_str(), outer) == 0);
            Py_XDECREF(outer);
            Py_XDECREF(it->second);
        }
    }

    // Between calls of the expression the GIL is given up now and then, so that the GUI thread
    // is not kept from running Python by a loop of many iterations.
    static constexpr int kGILYieldIterations = 256;
    bool wasAborted = false;
    int k = 0;
    for (; ok && (k < count); ++k) {
        if (aborted()) {
            wasAborted = true;
            break;
        }
        if ((k > 0) && ((k % kGILYieldIterations) == 0)) {
            const PythonUnlockedWhileWaiting yield;
        }
        const Iteration& iteration = iterations[(std::size_t)k];
        const double t = (count > 1) ? (double)k / (double)(count - 1) : 0.;
        PyObject* variables = PyDict_New();
        PyObject* values[] = {
            PyLong_FromLongLong((long long)iteration.index),
            PyLong_FromLongLong((long long)count),
            PyLong_FromLongLong((long long)count),
            PyFloat_FromDouble(t),
            PyFloat_FromDouble(iteration.value),
            PyLong_FromLongLong((long long)iteration.ivalue),
            PyUnicode_FromStringAndSize(iteration.svalue.data(), (Py_ssize_t)iteration.svalue.size()),
            PyFloat_FromDouble(time),
        };
        ok = (variables != NULL);
        const std::vector<std::string>& names = loopVariables();
        for (std::size_t i = 0; i < names.size(); ++i) {
            ok = ok && values[i] && (PyDict_SetItemString(variables, names[i].c_str(), values[i]) == 0);
            Py_XDECREF(values[i]);
        }
        PyObject* loop = ok ? PyObject_Call(simpleNamespace, noArgs, variables) : NULL;
        Py_XDECREF(variables);
        PyObject* loopsVariables = loop ? PyDict_Copy(enclosing) : NULL;
        ok = loopsVariables && (PyDict_SetItemString(loopsVariables, loopName.c_str(), loop) == 0);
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
    stopAt = std::min(k, count);
    if (wasAborted) {
        PyErr_Clear();
        stopAt = kStopAborted;
    } else if (!function || !ok) {
        if (failure.empty()) {
            failure = "the expression could not be evaluated";
        }
        PyErr_Clear();
        *error = tr("Stop Condition failed at iteration %1: %2").arg(stopAt).arg(QString::fromUtf8(failure.c_str())).toStdString();
        stopAt = kStopFailed;
    }
    Py_XDECREF(enclosing);
    Py_XDECREF(noArgs);
    Py_XDECREF(simpleNamespace);
    Py_XDECREF(types);
    Py_XDECREF(function);

    return stopAt;
} // GeoForEachEnd::evaluateStop

void
GeoForEachEnd::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);

    _cooks.onHashChanged(hash);
}

void
GeoForEachEnd::abortCooksStaleAfterEdit()
{
    _cooks.abortStaleAfterEdit();
}

StatusEnum
GeoForEachEnd::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const LoopEndCooks::Scope running(&_cooks);
    const Settings s = readSettings();
    const std::string loopName = getLoopName();
    const IterationNames names = iterationNames(loopName);
    const bool pieces = (s.iteration == eGeoForEachIteratePieces);
    const RenderContextPtr base = getCurrentRenderContext();
    EffectInstancePtr body = getInput(0);
    const int benchThreads = GeoForEachBench::enabled() ? appPTR->getNCPUsAvailableForEffect() : 0;
    GeoForEachBench::Stopwatch benchTotal;
    GeoForEachBench::Stopwatch benchStage;
    if (benchThreads > 0) {
        GeoForEachBench::reset();
    }

    if (!body || !body->producesGeometryData()) {
        return fail(tr("connect the loop body to Source.").toStdString(), errorMessage);
    }

    std::vector<Iteration> iterations;
    if (pieces) {
        GeoDetailConstPtr pieceSource = args.getInputDetail(1);
        if (!pieceSource) {
            // The input of the first GeoForEachBegin that extracts pieces.
            for (const NodePtr& node : getBegins()) {
                GeoForEachBegin* begin = dynamic_cast<GeoForEachBegin*>(node->getEffectInstance().get());
                if (!begin || (begin->getMethod() != eGeoForEachBeginExtractPiece)) {
                    continue;
                }
                EffectInstancePtr source = begin->getInput(0);
                if (!source || !source->producesGeometryData()) {
                    pieceSource = std::make_shared<const GeoDetail>();
                    break;
                }
                const RenderRoIRetCode code = source->evaluateGeometry(EvaluateGeometryArgs(args.time, args.view, args.byPassCache, base), &pieceSource, errorMessage);
                if (code != eRenderRoIRetCodeOk) {
                    return eStatusFailed;
                }
                break;
            }
        }
        if (benchThreads > 0) {
            GeoForEachBench::print("source", benchThreads, benchStage.lap());
        }
        if (!pieceSource) {
            return fail(tr("there is no geometry to split into pieces: connect the Piece input, or set a GeoForEachBegin "
                           "of this loop to Extract Piece or Point.")
                            .toStdString(),
                        errorMessage);
        }
        std::string partitionError;
        const GeoPiecePartitionConstPtr partition = GeoForEachPieces::partition(*pieceSource, s.pieces, &partitionError);
        if (benchThreads > 0) {
            GeoForEachBench::print("partition", benchThreads, benchStage.lap());
        }
        if (!partition) {
            return fail(partitionError, errorMessage);
        }
        if (!s.singlePass && (partition->size() > (std::size_t)s.maxIterations)) {
            return fail(tr("%1 iterations is more than Max Iterations (%2).").arg(partition->size()).arg(s.maxIterations).toStdString(), errorMessage);
        }
        iterations.resize(partition->size());
        for (std::size_t k = 0; k < partition->size(); ++k) {
            Iteration& it = iterations[k];
            it.index = (std::int64_t)k;
            if (partition->hasStringValues()) {
                it.value = (double)k;
                it.ivalue = (std::int64_t)k;
                it.svalue = partition->stringValue(k);
                it.piece = it.svalue;
            } else {
                it.ivalue = partition->intValue(k);
                it.value = (double)it.ivalue;
                it.piece = it.ivalue;
            }
        }
    } else {
        if (!s.singlePass && (s.iterations > s.maxIterations)) {
            return fail(tr("%1 iterations is more than Max Iterations (%2).").arg(s.iterations).arg(s.maxIterations).toStdString(), errorMessage);
        }
        iterations.resize((std::size_t)s.iterations);
        for (int k = 0; k < s.iterations; ++k) {
            Iteration& it = iterations[(std::size_t)k];
            it.index = k;
            it.value = s.startValue + (double)k * s.increment;
            it.ivalue = (std::int64_t)std::llround(it.value);
            it.piece = it.ivalue;
        }
    }

    if (pieces) {
        QMutexLocker locker(&_cookedMutex);
        _cookedPieces = iterations;
    }

    const std::int64_t numIterations = (std::int64_t)iterations.size();

    int runCount = (int)iterations.size();
    if (!s.stopCondition.empty()) {
        std::string stopError;
        runCount = evaluateStop(iterations, loopName, args.time, &stopError);
        if (runCount == kStopAborted) {
            return eStatusFailed;
        }
        if (runCount < 0) {
            return fail(stopError, errorMessage);
        }
    }

    std::vector<std::size_t> run;
    if (s.singlePass && (runCount > 0)) {
        if (s.singlePassIteration >= runCount) {
            return fail(tr("Single Pass Iteration %1 is past the last iteration (%2 run).").arg(s.singlePassIteration).arg(runCount).toStdString(), errorMessage);
        }
        run.push_back((std::size_t)s.singlePassIteration);
    } else {
        for (int k = 0; k < runCount; ++k) {
            run.push_back((std::size_t)k);
        }
    }

    if (benchThreads > 0) {
        GeoForEachBench::print("setup", benchThreads, benchStage.lap());
    }

    if (run.empty()) {
        postMessage(eMessageTypeInfo, getScriptName_mt_safe() + ": " + (pieces ? tr("there are no pieces to iterate over.") : tr("there are no iterations.")).toStdString());
        *outputDetail = std::make_shared<const GeoDetail>();

        return eStatusOK;
    }

    if ((s.gather == eGeoForEachGatherFeedback) && !s.singlePass) {
        // Holding previous keeps it findable by the next iteration's Fetch Feedback.
        GeoDetailConstPtr previous;
        GeoForEachIteration* const enclosing = GeoForEachIteration::current();
        for (std::size_t k : run) {
            if (previous && !s.stopAttribute.empty()) {
                const GeoAttribute* stop = previous->findAttribute(eGeoAttribClassDetail, s.stopAttribute);
                if (stop && !stop->isArray() && (stop->size() > 0)) {
                    const bool stopped = (stop->storage() == eGeoStorageInt32) ? (stop->get<std::int32_t>(0) != 0) : (stop->storage() == eGeoStorageInt64) ? (stop->get<std::int64_t>(0) != 0)
                                                                                                                                                           : false;
                    if (stopped) {
                        break;
                    }
                }
            }
            const RenderContextPtr context = iterationContext(base, names, iterations[k], numIterations, args.time, pieces ? ePieceNamingKept : ePieceNamingNone, previous);
            GeoForEachIteration open(NULL, enclosing, base, context);
            GeoDetailConstPtr result;
            std::string iterationError;
            const RenderRoIRetCode code = body->evaluateGeometry(EvaluateGeometryArgs(args.time, args.view, args.byPassCache, context), &result, &iterationError);
            if (code == eRenderRoIRetCodeAborted) {
                return eStatusFailed;
            }
            if ((code != eRenderRoIRetCodeOk) || !result) {
                return fail(tr("iteration %1 failed: %2").arg(k).arg(QString::fromUtf8(iterationError.c_str())).toStdString(), errorMessage);
            }
            previous = result;
            if (running.editedSinceStart() || aborted()) {
                return eStatusFailed;
            }
        }
        postMessage(eMessageTypeInfo, std::string());
        *outputDetail = previous ? previous : std::make_shared<const GeoDetail>();

        return eStatusOK;
    }

    std::vector<GeoDetailConstPtr> results(run.size());
    std::vector<std::string> errors(run.size());
    std::vector<RenderRoIRetCode> codes(run.size(), eRenderRoIRetCodeOk);
    GeoForEachCook shared(this, s, loopName, base);
    // Single Pass cooks one iteration, so it has no other thread to wait on for the caches.
    const PieceNamingEnum pieceNaming = !pieces ? ePieceNamingNone : (s.singlePass ? ePieceNamingKept : ePieceNamingOneUse);
    // Each iteration builds its own context as it starts, so an abort is not held up behind a
    // context for every iteration: at the largest counts that alone takes seconds.
    const auto cook = [&](std::size_t j) {
        GeoForEachBench::ScopedTimer contextTimer(GeoForEachBench::eCounterContext);
        const RenderContextPtr context = iterationContext(base, names, iterations[run[j]], numIterations, args.time, pieceNaming, GeoDetailConstPtr());
        contextTimer.stop();
        const GeoForEachCook::Scope cooking(&shared);
        GeoForEachIteration open(&shared, shared.enclosingIteration(), base, context);
        const GeoForEachBench::ScopedTimer evaluateTimer(GeoForEachBench::eCounterEvaluate);
        codes[j] = body->evaluateGeometry(EvaluateGeometryArgs(args.time, args.view, args.byPassCache, context), &results[j], &errors[j]);
    };

    // The first iteration cooks alone, so what every iteration shares upstream of the
    // GeoForEachBegins is cooked once before the others start.
    cook(0);
    shared.seal();
    if (benchThreads > 0) {
        GeoForEachBench::print("first", benchThreads, benchStage.lap());
    }
    if ((codes[0] == eRenderRoIRetCodeOk) && (run.size() > 1)) {
        QThread* const callingThread = QThread::currentThread();
        const FrameRenderContext* const frameContext = AppTLS::currentFrameContext();
        const IsolatedJob* const job = IsolatedJob::current();
        const int runnablePriority = AppTLS::currentRunnablePriority();
        const bool scheduledTask = AppTLS::isRunningScheduledTask();
        const FrameArgsOverlayPtr frameArgsHead = FrameArgsOverlay::currentHead();
        LoopAbortState abort;
        if (!getAbortState(&abort.isRenderResponseToUserInteraction, &abort.abortInfo, &abort.treeRoot)) {
            abort = LoopAbortState();
        }
        RenderCancellation cancel([this, &running]() { return running.editedSinceStart() || aborted(); });
        parallelForCancellable((int)run.size() - 1, appPTR->getNCPUsAvailableForEffect(), cancel, [&](int i) {
            std::optional<HelperIterationScope> helperScope;
            if (QThread::currentThread() != callingThread) {
                const GeoForEachBench::ScopedTimer helperTimer(GeoForEachBench::eCounterHelperScope);
                helperScope.emplace(frameContext, job, runnablePriority, scheduledTask, frameArgsHead, abort);
            }
            const std::size_t j = (std::size_t)i + 1;
            // On a helper, cancel.check() only sees the abort once the calling thread has polled
            // for it, which may be after this helper claimed another iteration.
            if (cancel.check() || (abort.abortInfo && abort.abortInfo->isAborted())) {
                codes[j] = eRenderRoIRetCodeAborted;

                return;
            }
            cook(j);
        });
    }
    if (benchThreads > 0) {
        GeoForEachBench::print("body", benchThreads, benchStage.lap());
    }
    if (aborted()) {
        return eStatusFailed;
    }
    for (std::size_t j = 0; j < run.size(); ++j) {
        if (codes[j] == eRenderRoIRetCodeAborted) {
            return eStatusFailed;
        }
        if ((codes[j] != eRenderRoIRetCodeOk) || !results[j]) {
            return fail(tr("iteration %1 failed: %2").arg(run[j]).arg(QString::fromUtf8(errors[j].c_str())).toStdString(), errorMessage);
        }
    }

    std::vector<std::string> warnings;
    std::optional<GeoDetail> merged = GeoMerge::merge(std::span<const GeoDetailConstPtr>(results), &warnings, [this, &running]() { return running.editedSinceStart() || aborted(); });
    if (!merged) {
        return eStatusFailed;
    }
    if (benchThreads > 0) {
        GeoForEachBench::print("merge", benchThreads, benchStage.lap());
    }
    if (warnings.empty()) {
        postMessage(eMessageTypeInfo, std::string());
    } else {
        postMessage(eMessageTypeWarning, getScriptName_mt_safe() + ": " + warnings.front());
    }
    *outputDetail = std::make_shared<const GeoDetail>(std::move(*merged));
    if (benchThreads > 0) {
        GeoForEachBench::print("total", benchThreads, benchTotal.lap());
        GeoForEachBench::printCounters(benchThreads);
    }

    return eStatusOK;
} // GeoForEachEnd::renderGeometry

NATRON_NAMESPACE_EXIT
