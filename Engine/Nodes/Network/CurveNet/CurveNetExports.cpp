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

#include "CurveNetExports.h"

#include <algorithm>
#include <list>
#include <set>

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QTimer>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Project.h"
#include "Engine/ThreadPool.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Short enough that a cancelled command-line render returns promptly, long enough not to spin.
const int kWaitSliceMs = 5;

// Long enough that an ordinary first cook says nothing.
const qint64 kWaitLogMs = 5000;

bool
onMainThread()
{
    const QCoreApplication* const app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

NodePtr
holderNode(const KnobI& knob)
{
    if (const std::shared_ptr<KnobItemOwner> item = KnobHelper::getItemOwner(&knob)) {
        return item->getItemNode();
    }
    const EffectInstance* const effect = dynamic_cast<const EffectInstance*>(knob.getHolder());

    return effect ? effect->getNode() : NodePtr();
}

bool
isInside(NodePtr node,
         const NodePtr& container)
{
    for (; node; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        if (node == container) {
            return true;
        }
    }

    return false;
}

// The outermost node of node's groups, itself included, that is deleted, or null when none is.
NodePtr
deletedAncestor(NodePtr node)
{
    NodePtr deleted;
    for (; node; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        if (!node->isActivated() || node->isBeingDestroyed()) {
            deleted = node;
        }
    }

    return deleted;
}

void
collectOrder(const NodeCollection& collection,
             std::map<const Node*, std::size_t>* order)
{
    for (const NodePtr& node : collection.getNodes()) {
        order->emplace(node.get(), order->size());
        if (const NodeGroup* const group = dynamic_cast<const NodeGroup*>(node->getEffectInstance().get())) {
            collectOrder(*group, order);
        }
    }
}

// The curve a target reads from set, or null for none.
const CurveNetSampleSet::SampledCurve*
findCurve(const CurveNetSampleSet& set,
          const std::string& curve,
          int order,
          const std::string& pattern)
{
    if (order < 0) {
        return set.find(curve);
    }
    int index = 0;
    for (std::size_t i = 0; i < set.curveCount(); ++i) {
        const CurveNetSampleSet::SampledCurve& candidate = set.curve(i);
        if (!matchCurveNames(pattern, { candidate.name() }).empty() && (index++ == order)) {
            return &candidate;
        }
    }

    return nullptr;
}

/**
 * @brief Gives a dimension the value of an exported curve from the pin it was made with, whose
 * cook hash and serial its hash folds. Only while that pin holds no set does a render thread wait,
 * for the set of the exporter's current hash: the empty pin's serial is used by no other pin, so
 * the frames cached under it are found by no override made later.
 **/
class ExportOverride
    : public KnobValueOverride {
public:
    ExportOverride(const NodePtr& exporter,
                   const std::string& curve,
                   int order,
                   const std::string& pattern,
                   bool additive,
                   const CurveNetReadPins::PinConstPtr& pin)
        : _exporter(exporter)
        , _exporterPath(exporter->getFullyQualifiedName())
        , _curve(curve)
        , _order(order)
        , _pattern(pattern)
        , _additive(additive)
        , _pin(pin)
        , _variesOverTime(curveVaries(pin, curve, order, pattern))
    {
    }

    virtual bool valueAt(double time,
                         double* out) const OVERRIDE FINAL
    {
        CurveNetReadPins::PinConstPtr pin = _pin;
        if (!pin->set) {
            if (const CurveNetReadPins::PinConstPtr waited = waitIfRendering()) {
                pin = waited;
            }
        }
        if (!pin->set) {
            return false;
        }
        const CurveNetSampleSet::SampledCurve* const curve = findCurve(*pin->set, _curve, _order, _pattern);
        if (!curve) {
            return false;
        }
        *out = curve->sample(time);

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        h.appendString(_exporterPath);
        h.appendString(_curve);
        h.appendI64(_order);
        h.appendString(_pattern);
        h.appendU64(_pin->cookHash);
        h.appendU64(_pin->serial);
    }

    virtual bool getSampledCurve(CurveNetSampleSetConstPtr* set,
                                 std::size_t* index) const OVERRIDE FINAL
    {
        if (!_pin->set) {
            return false;
        }
        const CurveNetSampleSet::SampledCurve* const curve = findCurve(*_pin->set, _curve, _order, _pattern);
        for (std::size_t i = 0; curve && (i < _pin->set->curveCount()); ++i) {
            if (&_pin->set->curve(i) == curve) {
                *set = _pin->set;
                *index = i;

                return true;
            }
        }

        return false;
    }

    virtual bool variesOverTime() const OVERRIDE FINAL
    {
        return _variesOverTime;
    }

    virtual bool isAdditive() const OVERRIDE FINAL
    {
        return _additive;
    }

private:
    // Without a set, valueAt() reads whatever a render pins later, or falls back to the knob's own
    // value, either of which can vary.
    static bool curveVaries(const CurveNetReadPins::PinConstPtr& pin,
                            const std::string& curve,
                            int order,
                            const std::string& pattern)
    {
        if (!pin->set) {
            return true;
        }
        const CurveNetSampleSet::SampledCurve* const found = findCurve(*pin->set, curve, order, pattern);

        return !found || !found->isConstant();
    }

    CurveNetReadPins::PinConstPtr waitIfRendering() const
    {
        const NodePtr exporter = _exporter.lock();
        const AppInstancePtr app = exporter ? exporter->getApp() : AppInstancePtr();
        CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;

        return pins ? pins->pinForRender(exporter) : CurveNetReadPins::PinConstPtr();
    }

    const NodeWPtr _exporter;
    const std::string _exporterPath;
    const std::string _curve;
    const int _order;
    const std::string _pattern;
    const bool _additive;
    const CurveNetReadPins::PinConstPtr _pin;
    const bool _variesOverTime;
};

// Why exporting from network to a target would close a cycle, or empty.
std::string
refusalOf(const CurveNetExportTarget& target,
          const NodePtr& network,
          const CurveNetKnobDrivers* drivers)
{
    const std::string path = target.getPath();
    if (isInside(target.getOwnerNode(), network)) {
        return "Cannot export to " + path + ": it is inside the network that exports it";
    }
    int dimension = -1;
    const KnobIPtr knob = target.getKnob(&dimension);

    std::set<std::pair<const KnobI*, int>> visited;
    std::vector<std::pair<KnobIPtr, int>> left;
    const auto reach = [&](const KnobIPtr& next, int nextDimension) {
        if (!next) {
            return;
        }
        for (int i = 0; i < next->getDimension(); ++i) {
            if (((nextDimension == -1) || (nextDimension == i)) && visited.insert(std::make_pair(next.get(), i)).second) {
                left.push_back(std::make_pair(next, i));
            }
        }
    };
    const std::string cycle = "Exporting to " + path + " forms a cycle: it depends on ";

    if (knob) {
        reach(knob, dimension);
    }
    std::vector<std::pair<KnobIPtr, int>> dependencies;
    target.appendDependencies(&dependencies);
    for (const std::pair<KnobIPtr, int>& dependency : dependencies) {
        reach(dependency.first, dependency.second);
    }
    while (!left.empty()) {
        const std::pair<KnobIPtr, int> next = left.back();
        left.pop_back();
        const bool isTarget = knob && (next.first == knob) && (next.second == dimension);
        if (!isTarget) {
            if (isInside(holderNode(*next.first), network)) {
                return cycle + CurveNetKnobPaths::dimensionPath(*next.first, next.second) + ", which is inside the exporting network";
            }
            const NodePtr driver = drivers ? drivers->getDriver(*next.first, next.second) : NodePtr();
            if (driver && isInside(driver, network)) {
                return cycle + CurveNetKnobPaths::dimensionPath(*next.first, next.second) + ", which the exporting network drives";
            }
        }
        const std::pair<int, KnobIPtr> master = next.first->getMaster(next.second);
        reach(master.second, master.first);
        std::list<std::pair<KnobIWPtr, int>> read;
        if (next.first->getExpressionDependencies(next.second, read)) {
            for (const std::pair<KnobIWPtr, int>& dependency : read) {
                reach(dependency.first.lock(), dependency.second);
            }
        }
        if (KnobHelper::anyExpressionReadsMetadata()) {
            std::list<NodePtr> sources;
            next.first->getMetadataDependencies(next.second, &sources);
            for (const NodePtr& source : sources) {
                if (source && (isInside(source, network) || source->hashDependsOn(network.get(), nullptr, -1))) {
                    return cycle + "the metadata of " + source->getFullyQualifiedName() + ", which depends on the exporting network";
                }
            }
        }
        if (const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(next.first.get())) {
            std::list<NodePtr> sources;
            helper->getCurveNetReads(next.second, &sources);
            for (const NodePtr& source : sources) {
                if (isInside(source, network)) {
                    return cycle + "the curves of " + source->getFullyQualifiedName() + " through curveNet(), which is inside the exporting network";
                }
                if (source->hashDependsOn(network.get(), nullptr, -1)) {
                    return cycle + "the curves of " + source->getFullyQualifiedName() + " through curveNet(), which depend on the exporting network";
                }
            }
        }
    }

    return std::string();
}

void
appendLine(std::string* text,
           const std::string& line)
{
    if (line.empty()) {
        return;
    }
    if (!text->empty()) {
        *text += "\n";
    }
    *text += line;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveNetExports::CurveNetExports(AppInstance* app)
    : _app(app)
{
}

CurveNetExports::~CurveNetExports()
{
    for (const std::pair<const Dimension, Installed>& installed : _installed) {
        clearOverride(installed.second);
    }
}

CurveNetKnobDrivers*
CurveNetExports::drivers() const
{
    return _app ? _app->getCurveNetKnobDrivers() : nullptr;
}

CurveNetReadPins*
CurveNetExports::pins() const
{
    return _app ? _app->getCurveNetReadPins() : nullptr;
}

void
CurveNetExports::setExporter(const NodePtr& node,
                             const Binder& binder)
{
    if (!node || !onMainThread()) {
        return;
    }
    std::unique_ptr<Exporter>& slot = _exporters[node.get()];
    if (!slot) {
        slot.reset(new Exporter);
        slot->node = node;
        Exporter* const exporter = slot.get();
        exporter->reader = std::make_shared<CurveNetReadPins::Reader>([this]() { schedule(); });
        if (CurveNetReadPins* const readPins = pins()) {
            exporter->handle = readPins->acquire(node, exporter->reader);
        }
        watch(exporter);
    }
    slot->binder = binder;
    schedule();
}

void
CurveNetExports::removeExporter(const NodePtr& node)
{
    if (!node || !onMainThread()) {
        return;
    }
    const std::map<const Node*, std::unique_ptr<Exporter>>::iterator found = _exporters.find(node.get());
    if (found == _exporters.end()) {
        return;
    }
    showMessage(found->second.get(), eMessageTypeInfo, std::string());
    for (const QMetaObject::Connection& connection : found->second->connections) {
        QObject::disconnect(connection);
    }
    _exporters.erase(found);
    if (CurveNetKnobDrivers* const knobDrivers = drivers()) {
        knobDrivers->setDriven(node, std::vector<std::pair<KnobIPtr, int>>());
    }
    // The registry already says nothing drives these dimensions; until the queued recompute their
    // overrides would otherwise keep giving the exported values.
    for (std::map<Dimension, Installed>::iterator it = _installed.begin(); it != _installed.end();) {
        if (it->second.exporter.lock() == node) {
            clearOverride(it->second);
            it = _installed.erase(it);
        } else {
            ++it;
        }
    }
    notify();
    schedule();
}

void
CurveNetExports::refresh(const NodePtr& node)
{
    if (node && (_exporters.count(node.get()) != 0)) {
        schedule();
    }
}

void
CurveNetExports::reinstallGroup(const CurveNetExportTarget::Identity& group)
{
    if (!onMainThread()) {
        return;
    }
    bool found = false;
    for (std::map<Dimension, Installed>::iterator it = _installed.begin(); it != _installed.end();) {
        if (it->second.target && (it->second.target->getGroupIdentity() == group)) {
            it = _installed.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    if (!found) {
        return;
    }
    _drivenChanged = true;
    notify();
    schedule();
}

void
CurveNetExports::schedule()
{
    _due = true;
    if (_scheduled || !onMainThread()) {
        return;
    }
    _scheduled = true;
    QMetaObject::invokeMethod(&_context, [this]() {
        _scheduled = false;
        flush(); }, Qt::QueuedConnection);
}

void
CurveNetExports::flush()
{
    if (!_due || !onMainThread()) {
        return;
    }
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    if (!project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    _due = false;
    recompute();
}

void
CurveNetExports::clear()
{
    for (const std::pair<const Node* const, std::unique_ptr<Exporter>>& exporter : _exporters) {
        for (const QMetaObject::Connection& connection : exporter.second->connections) {
            QObject::disconnect(connection);
        }
    }
    _exporters.clear();
    for (const std::pair<const Dimension, Installed>& installed : _installed) {
        clearOverride(installed.second);
    }
    _installed.clear();
    _due = false;
    _swapped.clear();
    notify();
}

void
CurveNetExports::watch(Exporter* exporter)
{
    const NodePtr node = exporter->node.lock();
    exporter->connections.push_back(QObject::connect(node.get(), &QObject::destroyed, &_context, [this]() { schedule(); }, Qt::QueuedConnection));
    for (NodePtr watched = node; watched; watched = CurveNetKnobPaths::enclosingGroup(*watched)) {
        exporter->connections.push_back(QObject::connect(watched.get(), &Node::activated, &_context, [this]() { schedule(); }));
        exporter->connections.push_back(QObject::connect(watched.get(), &Node::deactivated, &_context, [this]() { schedule(); }));
        // Some deletions and their undo only show as linksChanged().
        exporter->connections.push_back(QObject::connect(watched.get(), &Node::linksChanged, &_context, [this]() { schedule(); }));
    }
}

void
CurveNetExports::showMessage(Exporter* exporter,
                             MessageTypeEnum type,
                             const std::string& message)
{
    const NodePtr node = exporter->node.lock();
    if (!node || (message == exporter->message)) {
        return;
    }
    if (message.empty()) {
        QString current;
        int currentType = 0;
        node->getPersistentMessage(&current, &currentType, false);
        // Another message may have replaced it since.
        if (current == QString::fromStdString(exporter->message)) {
            node->clearPersistentMessage(false);
        }
    } else {
        node->setPersistentMessage(type, message);
    }
    exporter->message = message;
}

void
CurveNetExports::clearOverride(const Installed& installed)
{
    if (installed.target && installed.target->lock()) {
        (void)installed.target->install(KnobValueOverridePtr());
    }
    _drivenChanged = true;
}

void
CurveNetExports::notify()
{
    if (!_drivenChanged) {
        return;
    }
    _drivenChanged = false;
    // A callback may subscribe or drop subscriptions.
    const std::vector<std::weak_ptr<const Callback>> callbacks = _callbacks;
    for (const std::weak_ptr<const Callback>& weak : callbacks) {
        if (const Subscription callback = weak.lock()) {
            (*callback)();
        }
    }
}

void
CurveNetExports::recompute()
{
    CurveNetKnobDrivers* const knobDrivers = drivers();
    CurveNetReadPins* const readPins = pins();
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    if (!knobDrivers || !readPins || !project) {
        return;
    }

    // Destroyed exporters go first: the drivers registry forgets them by itself.
    for (std::map<const Node*, std::unique_ptr<Exporter>>::iterator it = _exporters.begin(); it != _exporters.end();) {
        if (it->second->node.expired()) {
            for (const QMetaObject::Connection& connection : it->second->connections) {
                QObject::disconnect(connection);
            }
            it = _exporters.erase(it);
        } else {
            ++it;
        }
    }

    std::map<const Node*, std::size_t> order;
    collectOrder(*project, &order);

    struct Claim {
        std::size_t order = 0;
        Exporter* exporter = nullptr;
        CurveNetExportTargetPtr target;
        Target binding;
    };

    struct State {
        Exporter* exporter = nullptr;
        NodePtr node;
        NodePtr network;
        NodePtr deleted;
        Binding binding;
        std::string errors;
        std::string warnings;
        std::vector<CurveNetExportTargetPtr> driven;
    };

    std::vector<State> states;
    std::map<Dimension, std::vector<Claim>> claims;
    for (const std::pair<const Node* const, std::unique_ptr<Exporter>>& entry : _exporters) {
        State state;
        state.exporter = entry.second.get();
        state.node = entry.second->node.lock();
        state.deleted = deletedAncestor(state.node);
        if (!state.deleted) {
            const NodePtr network = CurveNetKnobPaths::enclosingNetwork(state.node);
            state.network = network ? network : state.node;
            if (entry.second->binder) {
                state.binding = entry.second->binder(readPins->pin(state.node)->set.get());
            }
            appendLine(&state.errors, state.binding.error);
            appendLine(&state.warnings, state.binding.warning);
        }
        states.push_back(std::move(state));
    }

    for (State& state : states) {
        if (state.deleted) {
            continue;
        }
        const std::map<const Node*, std::size_t>::const_iterator at = order.find(state.node.get());
        const std::size_t position = (at != order.end()) ? at->second : order.size();
        for (const Target& binding : state.binding.targets) {
            const CurveNetExportTargetPtr target = binding.target ? binding.target : CurveNetExportTarget::ofKnob(binding.knob, binding.dimension);
            if (!target || !target->isValid()) {
                continue;
            }
            const std::string refusal = refusalOf(*target, state.network, knobDrivers);
            if (!refusal.empty()) {
                appendLine(&state.errors, refusal);
                continue;
            }
            std::vector<Claim>& claimed = claims[target->getIdentity()];
            // An exporter naming a dimension twice keeps the last.
            claimed.erase(std::remove_if(claimed.begin(), claimed.end(), [&](const Claim& claim) { return claim.exporter == state.exporter; }), claimed.end());
            claimed.push_back(Claim { position, state.exporter, target, binding });
        }
    }

    std::map<Dimension, Claim> winners;
    for (std::pair<const Dimension, std::vector<Claim>>& entry : claims) {
        std::vector<Claim>& claimed = entry.second;
        std::stable_sort(claimed.begin(), claimed.end(), [](const Claim& a, const Claim& b) { return a.order < b.order; });
        const Claim& winner = claimed.back();
        winners[entry.first] = winner;
        if (claimed.size() < 2) {
            continue;
        }
        const std::string path = winner.target->getPath();
        const NodePtr winnerNode = winner.exporter->node.lock();
        for (State& state : states) {
            if (state.exporter == winner.exporter) {
                for (std::size_t i = 0; i + 1 < claimed.size(); ++i) {
                    const NodePtr loser = claimed[i].exporter->node.lock();
                    appendLine(&state.warnings, path + " is also exported by " + (loser ? loser->getFullyQualifiedName() : std::string()) + "; this export is later in board order and wins");
                }
            } else if (std::any_of(claimed.begin(), claimed.end() - 1, [&](const Claim& claim) { return claim.exporter == state.exporter; })) {
                appendLine(&state.warnings, path + " is also exported by " + (winnerNode ? winnerNode->getFullyQualifiedName() : std::string()) + ", which is later in board order and wins");
            }
        }
    }
    for (const std::pair<const Dimension, Claim>& winner : winners) {
        for (State& state : states) {
            if (state.exporter == winner.second.exporter) {
                state.driven.push_back(winner.second.target);
            }
        }
    }

    // Declared before the overrides are installed, as the drivers registry asks. A deleted
    // exporter keeps its declaration, which the registry suspends and undoing the deletion restores.
    for (State& state : states) {
        if (!state.deleted) {
            knobDrivers->setDrivenTargets(state.node, state.driven);
        }
    }

    for (std::map<Dimension, Installed>::iterator it = _installed.begin(); it != _installed.end();) {
        const std::map<Dimension, Claim>::const_iterator winner = winners.find(it->first);
        if (!it->second.target->lock() || (winner == winners.end()) || !winner->second.target->isSameAs(*it->second.target)) {
            clearOverride(it->second);
            it = _installed.erase(it);
        } else {
            ++it;
        }
    }
    for (const std::pair<const Dimension, Claim>& winner : winners) {
        const Claim& claim = winner.second;
        const NodePtr exporter = claim.exporter->node.lock();
        if (!exporter) {
            continue;
        }
        const Target& binding = claim.binding;
        const CurveNetReadPins::PinConstPtr pin = readPins->pin(exporter);
        Installed& installed = _installed[winner.first];
        if (installed.valueOverride && (installed.exporter.lock() == exporter) && (installed.curve == binding.curve) && (installed.order == binding.order) && (installed.pattern == binding.pattern) && (installed.additive == binding.additive) && (installed.pin == pin)) {
            continue;
        }
        const bool exporterChanged = !installed.valueOverride || (installed.exporter.lock() != exporter);
        installed.target = claim.target;
        installed.exporter = exporter;
        installed.curve = binding.curve;
        installed.order = binding.order;
        installed.pattern = binding.pattern;
        installed.additive = binding.additive;
        installed.pin = pin;
        installed.valueOverride = std::make_shared<const ExportOverride>(exporter, binding.curve, binding.order, binding.pattern, binding.additive, pin);
        if (!claim.target->install(installed.valueOverride)) {
            _installed.erase(winner.first);
            _drivenChanged = true;
        } else if (exporterChanged) {
            _drivenChanged = true;
        }
    }

    std::map<NodePtr, std::size_t> stopped;
    for (State& state : states) {
        Exporter* const exporter = state.exporter;
        if (state.deleted) {
            if (exporter->wasLive && (exporter->drivenCount > 0)) {
                stopped[state.deleted] += exporter->drivenCount;
            }
            exporter->wasLive = false;
            exporter->drivenCount = 0;
            continue;
        }
        exporter->wasLive = true;
        exporter->drivenCount = state.driven.size();
        if (!state.errors.empty()) {
            std::string message = state.errors;
            appendLine(&message, state.warnings);
            showMessage(exporter, eMessageTypeError, message);
        } else {
            showMessage(exporter, eMessageTypeWarning, state.warnings);
        }
    }
    for (const std::pair<const NodePtr, std::size_t>& entry : stopped) {
        const QString message = QString::fromStdString("Deleting " + entry.first->getFullyQualifiedName() + " stopped driving " + std::to_string(entry.second) + ((entry.second == 1) ? " parameter" : " parameters"));
        _app->showStatusMessage(message);
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("Curve Network"), QDateTime::currentDateTime(), message);
    }
    notify();
}

bool
CurveNetExports::waitForDrivenValues(const std::function<bool()>& isAborted,
                                     std::string* error)
{
    CurveNetReadPins* const readPins = pins();
    if (!readPins || !onMainThread()) {
        return true;
    }
    const PythonUnlockedWhileWaiting unlocked;
    QElapsedTimer waited;
    waited.start();
    bool logged = false;
    for (;;) {
        flush();
        std::vector<NodePtr> pending;
        for (const NodePtr& node : readPins->readNodes()) {
            if (deletedAncestor(node)) {
                continue;
            }
            const U64 hash = node->getContentHash();
            const CurveNetReadPins::PinConstPtr pin = readPins->pin(node);
            if (pin->set && (pin->cookHash == hash)) {
                continue;
            }
            if (!pin->error.empty() && (pin->errorHash == hash)) {
                if (error) {
                    *error = node->getFullyQualifiedName() + ": " + pin->error;
                }

                return false;
            }
            // The previous set is not what the node gives now, so nothing is rendered from it.
            if (!pin->cancelError.empty() && (pin->cancelledHash == hash)) {
                if (error) {
                    *error = pin->cancelError;
                }

                return false;
            }
            pending.push_back(node);
        }
        if (pending.empty() && !_due) {
            return true;
        }
        if ((isAborted && isAborted()) || QCoreApplication::closingDown()) {
            return false;
        }
        if (!logged && (waited.elapsed() >= kWaitLogMs)) {
            logged = true;
            std::string names;
            for (const NodePtr& node : pending) {
                names += (names.empty() ? "" : ", ") + node->getFullyQualifiedName();
            }
            const std::string message = names.empty() ? std::string("Waiting for the curve exports to be applied before rendering")
                                                      : "Waiting for " + names + " to cook before rendering";
            appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("Curve Network"), QDateTime::currentDateTime(), QString::fromStdString(message));
        }
        // User input would edit the project the render is about to read.
        QEventLoop loop;
        QTimer::singleShot(kWaitSliceMs, &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    }
}

void
CurveNetExports::refreshAll()
{
    if (!_exporters.empty()) {
        schedule();
    }
}

NodePtr
CurveNetExports::getExporter(const KnobI& knob,
                             int dimension) const
{
    return getExporter(Dimension(&knob, dimension));
}

NodePtr
CurveNetExports::getExporter(const CurveNetExportTarget::Identity& target) const
{
    const std::map<Dimension, Installed>::const_iterator found = _installed.find(target);

    return (found != _installed.end()) ? found->second.exporter.lock() : NodePtr();
}

std::string
CurveNetExports::getMessage(const NodePtr& node) const
{
    const std::map<const Node*, std::unique_ptr<Exporter>>::const_iterator found = node ? _exporters.find(node.get()) : _exporters.end();

    return (found != _exporters.end()) ? found->second->message : std::string();
}

std::vector<CurveNetExports::Driven>
CurveNetExports::getDriven() const
{
    std::vector<Driven> driven;

    for (const std::pair<const Dimension, Installed>& installed : _installed) {
        const CurveNetExportTargetPtr& target = installed.second.target;
        if (!target || !target->lock()) {
            continue;
        }
        Driven entry;
        entry.knob = target->getKnob(&entry.dimension);
        entry.exporter = installed.second.exporter.lock();
        entry.owner = target->getOwnerNode();
        entry.target = target;
        driven.push_back(entry);
    }

    return driven;
}

CurveNetExports::Subscription
CurveNetExports::subscribe(const Callback& callback)
{
    if (!callback || !onMainThread()) {
        return Subscription();
    }
    _callbacks.erase(std::remove_if(_callbacks.begin(), _callbacks.end(), [](const std::weak_ptr<const Callback>& weak) { return weak.expired(); }), _callbacks.end());
    const Subscription subscription = std::make_shared<const Callback>(callback);
    _callbacks.push_back(subscription);

    return subscription;
}

CurveNetExports::NodesSubscription
CurveNetExports::subscribeNodes(const NodesCallback& callback)
{
    if (!callback || !onMainThread()) {
        return NodesSubscription();
    }
    _nodesCallbacks.erase(std::remove_if(_nodesCallbacks.begin(), _nodesCallbacks.end(), [](const std::weak_ptr<const NodesCallback>& weak) { return weak.expired(); }), _nodesCallbacks.end());
    const NodesSubscription subscription = std::make_shared<const NodesCallback>(callback);
    _nodesCallbacks.push_back(subscription);

    return subscription;
}

void
CurveNetExports::onNodesChanged()
{
    if (_nodesScheduled || !onMainThread()) {
        return;
    }
    _nodesScheduled = true;
    QMetaObject::invokeMethod(&_context, [this]() { notifyNodes(); }, Qt::QueuedConnection);
}

void
CurveNetExports::onIdentitySwapped(const NodePtr& a,
                                   const NodePtr& b)
{
    if (!a || !b || !onMainThread()) {
        return;
    }
    _swapped.push_back(std::make_pair(NodeWPtr(a), NodeWPtr(b)));
    onNodesChanged();
}

void
CurveNetExports::notifyNodes()
{
    _nodesScheduled = false;
    std::vector<std::pair<NodeWPtr, NodeWPtr>> swapped;
    swapped.swap(_swapped);
    const ProjectPtr project = _app ? _app->getProject() : ProjectPtr();
    if (!project || project->isProjectClosing()) {
        return;
    }
    StandIns standIns;
    for (const std::pair<NodeWPtr, NodeWPtr>& pair : swapped) {
        const NodePtr a = pair.first.lock();
        const NodePtr b = pair.second.lock();
        if (a && b) {
            standIns.push_back(std::make_pair(a, b));
            standIns.push_back(std::make_pair(b, a));
        }
    }
    // A callback may subscribe or drop subscriptions.
    const std::vector<std::weak_ptr<const NodesCallback>> callbacks = _nodesCallbacks;
    for (const std::weak_ptr<const NodesCallback>& weak : callbacks) {
        if (const NodesSubscription callback = weak.lock()) {
            (*callback)(standIns);
        }
    }
}

NATRON_NAMESPACE_EXIT
