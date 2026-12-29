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

#include "PythonUndoCommands.h"

#include <algorithm>
#include <list>
#include <map>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/IsolatedJob.h"
#include "Engine/Knob.h"
#include "Engine/KnobFactory.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/TrackMarker.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoKnobRef.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {

UndoRecorderPtr
recorderFor(const AppInstancePtr& app)
{
    return app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
}

UndoRecorderPtr
recorderForNode(const NodePtr& node)
{
    return node ? recorderFor(node->getApp()) : UndoRecorderPtr();
}

UndoTouched
touchedNode(const NodePtr& node)
{
    UndoTouched touched;

    touched.nodes.push_back(node);

    return touched;
}

void
collectViewers(const NodePtr& node,
               std::list<ViewerInstance*>* viewers)
{
    std::list<ViewerInstance*> connected;

    node->hasViewersConnected(&connected);
    for (std::list<ViewerInstance*>::iterator it = connected.begin(); it != connected.end(); ++it) {
        if (std::find(viewers->begin(), viewers->end(), *it) == viewers->end()) {
            viewers->push_back(*it);
        }
    }
}

// Graph edits made through undo pass no render request of their own, like the node graph's.
void
refreshAfterGraphEdit(const NodePtr& node,
                      std::list<ViewerInstance*> viewers)
{
    collectViewers(node, &viewers);
    for (std::list<ViewerInstance*>::iterator it = viewers.begin(); it != viewers.end(); ++it) {
        (*it)->renderCurrentFrame(true);
    }
    AppInstancePtr app = node->getApp();
    if (app) {
        app->triggerAutoSave();
        app->redrawAllViewers();
    }
}

//================================================================

// A dimension in a link group that is not permanent, and a linked member of the group that it can
// rejoin the group through.
struct KnobGroupLink {
    int dimension;
    bool linked;
    bool nodeLink;
    UndoKnobRef partner;
    int partnerDimension;
    bool partnerNodeLink;
};

struct KnobState {
    // Holds the values, animation and defaults; expressions and links are kept apart since a
    // detached knob cannot hold them.
    KnobIPtr values;
    std::vector<std::string> expressions;
    std::vector<bool> expressionsHaveRet;
    // A clone does not copy drivers.
    std::vector<KnobDriverPtr> drivers;
    std::vector<std::pair<int, UndoKnobRef>> masters;
    std::vector<KnobGroupLink> groupLinks;
    UndoKnobRef aliasMaster;
    bool hasAliasMaster;

    KnobState()
        : values()
        , expressions()
        , expressionsHaveRet()
        , masters()
        , groupLinks()
        , aliasMaster()
        , hasAliasMaster(false)
    {
    }
};

void
captureGroupLinks(const KnobIPtr& knob,
                  std::vector<KnobGroupLink>* links)
{
    for (int i = 0; i < knob->getDimension(); ++i) {
        KnobLinkGroupPtr group = knob->getLinkGroup(i);
        if (!group || group->isPermanent()) {
            continue;
        }
        std::vector<KnobLinkGroup::Member> members = group->getMembers();
        for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
            KnobIPtr partner = it->knob.lock();
            if (!partner || !it->linked || ((partner == knob) && (it->dimension == i))) {
                continue;
            }
            KnobGroupLink link;
            link.dimension = i;
            link.linked = group->isMemberLinked(knob.get(), i);
            link.nodeLink = group->isMemberNodeLink(knob.get(), i);
            link.partner = UndoKnobRef(partner);
            link.partnerDimension = it->dimension;
            link.partnerNodeLink = it->nodeLink;
            links->push_back(link);
            break;
        }
    }
}

// Adds the nodes of the knobs in a link group with knob to nodes.
void
collectGroupLinkNodes(const KnobIPtr& knob,
                      NodesList* nodes)
{
    for (int i = 0; i < knob->getDimension(); ++i) {
        KnobLinkGroupPtr group = knob->getLinkGroup(i);
        if (!group) {
            continue;
        }
        std::vector<KnobLinkGroup::Member> members = group->getMembers();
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

// Emits linkChanged() for every live member of the group.
void
notifyLinkGroupMembers(const KnobLinkGroupPtr& group)
{
    std::vector<KnobLinkGroup::Member> members = group->getMembers();
    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        KnobIPtr member = it->knob.lock();
        KnobSignalSlotHandlerPtr handler = member ? member->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (handler) {
            handler->s_linkChanged();
        }
        if (member && GraphEditRecorder::isActive()) {
            GraphEditRecorder::onKnobContentChanged(member.get());
        }
    }
}

KnobState
captureKnobState(const KnobIPtr& knob)
{
    KnobState state;
    Serialization::KnobSerialization serialization;

    knob->toSerialization(&serialization);
    state.values = createDetachedKnobFromSerialization(completeKnobSerializationForKnob(*knob, serialization));

    KnobIPtr aliasMaster = knob->getAliasMaster();
    state.hasAliasMaster = bool(aliasMaster);
    state.aliasMaster = UndoKnobRef(aliasMaster);
    for (int i = 0; i < knob->getDimension(); ++i) {
        state.expressions.push_back(knob->getExpression(i));
        state.expressionsHaveRet.push_back(knob->isExpressionUsingRetVariable(i));
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knob.get());
        state.drivers.push_back(helper ? helper->getDriver(i) : KnobDriverPtr());
        std::pair<int, KnobIPtr> master = knob->isSlave(i) ? knob->getMaster(i) : std::make_pair(-1, KnobIPtr());
        state.masters.push_back(std::make_pair(master.first, UndoKnobRef(master.second)));
    }
    captureGroupLinks(knob, &state.groupLinks);

    return state;
}

void
applyKnobExpressions(const KnobIPtr& knob,
                     const KnobState& state,
                     int dimension = -1)
{
    for (int i = 0; i < knob->getDimension(); ++i) {
        if ((dimension != -1) && (i != dimension)) {
            continue;
        }
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (helper && (i < (int)state.drivers.size())) {
            helper->setDriver(i, state.drivers[i]);
        }
        knob->clearExpression(i, true);
        if ((i < (int)state.expressions.size()) && !state.expressions[i].empty()) {
            try {
                knob->setExpression(i, state.expressions[i], state.expressionsHaveRet[i], false);
            } catch (...) {
                // The expression was valid when recorded; what it names may since be gone.
            }
        }
    }
}

void
applyKnobState(const KnobIPtr& knob,
               const KnobState& state)
{
    KnobIPtr aliasMaster = state.hasAliasMaster ? state.aliasMaster.lock() : KnobIPtr();
    KnobIPtr currentAliasMaster = knob->getAliasMaster();
    // An alias follows its master entirely; re-making an unchanged one would only churn its links.
    const bool keepAlias = currentAliasMaster && (currentAliasMaster == aliasMaster);

    // The nodes the knob shares a group with now, whose link lines change if it leaves.
    NodesList previousLinkNodes;
    collectGroupLinkNodes(knob, &previousLinkNodes);
    bool linksChanged = !previousLinkNodes.empty();

    knob->beginChanges();
    if (currentAliasMaster && !keepAlias) {
        knob->setKnobAsAliasOfThis(currentAliasMaster, false);
    }
    if (!keepAlias) {
        for (int i = 0; i < knob->getDimension(); ++i) {
            if (knob->isSlave(i)) {
                knob->unSlave(i, false);
            }
            if (knob->getLinkGroup(i) && !knob->isLinkPermanent(i)) {
                knob->leaveLinkGroups(i);
            }
        }
    }
    // An alias kept as it was is linked: its recorded state goes back to its master through the group.
    if (state.values) {
        knob->clone(state.values);
    }
    applyKnobExpressions(knob, state);
    if (!keepAlias) {
        if (aliasMaster) {
            knob->setKnobAsAliasOfThis(aliasMaster, true);
        } else {
            for (int i = 0; i < knob->getDimension() && i < (int)state.masters.size(); ++i) {
                KnobIPtr master = state.masters[i].second.lock();
                if (master) {
                    knob->slaveTo(i, master, state.masters[i].first);
                }
            }
        }
        // Each dimension rejoins a group with the member it shared it with. Rejoining adopts the group's
        // current state, so the recorded state is put back afterwards: through the group to every member
        // for a dimension that was linked, as the knob's own for one that had unlinked.
        for (std::vector<KnobGroupLink>::const_iterator it = state.groupLinks.begin(); it != state.groupLinks.end(); ++it) {
            KnobIPtr partner = it->partner.lock();
            if (!partner || !knob->linkTo(it->dimension, partner, it->partnerDimension)) {
                continue;
            }
            linksChanged = true;
            KnobLinkGroupPtr group = knob->getLinkGroup(it->dimension);
            if (!group) {
                continue;
            }
            group->setMemberNodeLink(knob.get(), it->dimension, it->nodeLink);
            group->setMemberNodeLink(partner.get(), it->partnerDimension, it->partnerNodeLink);
            if (!it->linked) {
                group->setMemberLinked(knob.get(), it->dimension, false);
                notifyLinkGroupMembers(group);
            }
            if (state.values) {
                knob->clone(state.values.get(), it->dimension, std::min(it->dimension, state.values->getDimension() - 1));
            }
            applyKnobExpressions(knob, state, it->dimension);
        }
    }
    knob->endChanges();
    if (linksChanged) {
        EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
        NodePtr node = effect ? effect->getNode() : NodePtr();
        if (node) {
            node->emitLinksChanged(previousLinkNodes);
        } else {
            // A knob with no node, such as a project knob, draws no link line: the nodes it was and
            // is now linked to redraw theirs.
            NodesList nodes = previousLinkNodes;
            collectGroupLinkNodes(knob, &nodes);
            for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
                (*it)->emitLinksChanged(NodesList());
            }
        }
    }
    knob->evaluateValueChange(-1, knob->getCurrentTime(), ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
}

// Whether the knob state serialized as from and to differs anywhere but in its dimensions; the
// differing dimensions are added to dimensions.
bool
diffKnobSerializations(const Serialization::KnobSerialization& from,
                       const Serialization::KnobSerialization& to,
                       std::vector<int>* dimensions)
{
    if ((from.dimensions.size() != to.dimensions.size()) || (from.masterIsAlias != to.masterIsAlias) || (from.parametricCurves != to.parametricCurves) || (from.stringAnimation != to.stringAnimation) || (from.choiceOptionID != to.choiceOptionID)) {
        return true;
    }
    for (std::size_t i = 0; i < from.dimensions.size(); ++i) {
        if (!(from.dimensions[i] == to.dimensions[i])) {
            dimensions->push_back((int)i);
        }
    }

    return false;
}

// Makes dimension of state what it is in current.
void
rebaseKnobStateDimension(KnobState* state,
                         const KnobState& current,
                         int dimension)
{
    state->values->clone(current.values.get(), dimension, dimension);
    state->expressions[dimension] = current.expressions[dimension];
    state->expressionsHaveRet[dimension] = current.expressionsHaveRet[dimension];
    state->drivers[dimension] = current.drivers[dimension];
    state->masters[dimension] = current.masters[dimension];
    std::vector<KnobGroupLink> links;
    for (std::vector<KnobGroupLink>::const_iterator it = state->groupLinks.begin(); it != state->groupLinks.end(); ++it) {
        if (it->dimension != dimension) {
            links.push_back(*it);
        }
    }
    for (std::vector<KnobGroupLink>::const_iterator it = current.groupLinks.begin(); it != current.groupLinks.end(); ++it) {
        if (it->dimension == dimension) {
            links.push_back(*it);
        }
    }
    state->groupLinks.swap(links);
}

/*
 * Restores a knob to the state it had before a step's first Python edit of it. The state to redo
 * is taken when undoing: the history only undoes an entry once every later one is undone, so the
 * knob then holds exactly what the step left it with.
 *
 * That snapshot would also hold the edits made while recording was suppressed inside the step,
 * which then undo with it and redo again. So once a suppression ends, each dimension it changed
 * is taken into the state to restore, and stays as the suppression left it through undo and redo.
 * A change outside the dimensions, such as a parametric curve or an alias, takes in the whole
 * knob: the step no longer changes it at all.
 */
class KnobStateCommand
    : public UndoCommand,
      public UndoSuppressionListenerI {
public:
    explicit KnobStateCommand(const KnobIPtr& knob)
        : UndoCommand("Edit " + knob->getLabel())
        , UndoSuppressionListenerI()
        , _knob(knob)
        , _before(captureKnobState(knob))
        , _after()
        , _hasAfter(false)
        , _suppressedFrom()
        , _suppressedAliasMaster()
        , _isSuppressed(false)
    {
    }

    virtual void suppressionBegins() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        _isSuppressed = bool(knob);
        if (!knob) {
            return;
        }
        _suppressedFrom = Serialization::KnobSerialization();
        knob->toSerialization(&_suppressedFrom);
        _suppressedAliasMaster = knob->getAliasMaster();
    }

    virtual void suppressionEnds() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob || !_isSuppressed) {
            return;
        }
        _isSuppressed = false;
        Serialization::KnobSerialization now;
        knob->toSerialization(&now);
        std::vector<int> dimensions;
        bool whole = diffKnobSerializations(_suppressedFrom, now, &dimensions) || (_suppressedAliasMaster.lock() != knob->getAliasMaster());
        _suppressedFrom = Serialization::KnobSerialization();
        _suppressedAliasMaster.reset();
        if (!whole && dimensions.empty()) {
            return;
        }
        KnobState current = captureKnobState(knob);
        int dimensionCount = knob->getDimension();
        whole = whole || !_before.values || !current.values || ((int)_before.expressions.size() != dimensionCount) || ((int)current.expressions.size() != dimensionCount);
        if (whole) {
            _before = current;

            return;
        }
        for (std::size_t i = 0; i < dimensions.size(); ++i) {
            if (dimensions[i] < dimensionCount) {
                rebaseKnobStateDimension(&_before, current, dimensions[i]);
            }
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob) {
            return;
        }
        _after = captureKnobState(knob);
        _hasAfter = true;
        applyKnobState(knob, _before);
    }

    virtual void redo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob || !_hasAfter) {
            return;
        }
        applyKnobState(knob, _after);
    }

    // Successive records of one knob keep the oldest state: it is what undoing them all returns to.
    virtual bool mergeWith(const UndoCommandPtr& other) OVERRIDE FINAL
    {
        const KnobStateCommand* isKnobState = dynamic_cast<const KnobStateCommand*>(other.get());
        if (!isKnobState) {
            return false;
        }
        KnobIPtr knob = _knob.lock();

        return knob && (isKnobState->_knob.lock() == knob);
    }

private:
    UndoKnobRef _knob;
    KnobState _before;
    KnobState _after;
    bool _hasAfter;
    Serialization::KnobSerialization _suppressedFrom;
    KnobIWPtr _suppressedAliasMaster;
    bool _isSuppressed;
};

//================================================================

class TemplateImportsCommand
    : public UndoCommand {
public:
    TemplateImportsCommand(const ProjectPtr& project,
                           const std::list<Serialization::TemplateImportSerialization>& before,
                           const std::list<Serialization::TemplateImportSerialization>& after)
        : UndoCommand("Import Template")
        , _project(project)
        , _before(before)
        , _after(after)
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        if (ProjectPtr project = _project.lock()) {
            project->setTemplateImports(_before);
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        if (ProjectPtr project = _project.lock()) {
            project->setTemplateImports(_after);
        }
    }

private:
    ProjectWPtr _project;
    std::list<Serialization::TemplateImportSerialization> _before;
    std::list<Serialization::TemplateImportSerialization> _after;
};

class NodeCreatedCommand
    : public UndoCommand {
public:
    explicit NodeCreatedCommand(const NodePtr& node)
        : UndoCommand("Create " + node->getLabel_mt_safe())
        , _node(node)
        , _undone(false)
    {
    }

    virtual ~NodeCreatedCommand()
    {
        NodePtr node = _node.lock();
        if (_undone && node) {
            node->destroyNode(false, false);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        std::list<ViewerInstance*> viewers;
        collectViewers(node, &viewers);
        node->deactivate(NodesList(), true, true, true, false);
        _undone = true;
        refreshAfterGraphEdit(node, viewers);
    }

    virtual void redo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        node->activate(NodesList(), true, false);
        _undone = false;
        refreshAfterGraphEdit(node, std::list<ViewerInstance*>());
    }

private:
    NodeWPtr _node;
    bool _undone;
};

//================================================================

class NodeRemovedCommand
    : public UndoCommand {
public:
    NodeRemovedCommand(const NodePtr& node,
                       bool autoReconnect)
        : UndoCommand("Remove " + node->getLabel_mt_safe())
        , _node(node)
        , _outputs()
        , _autoReconnect(autoReconnect)
        , _removed(false)
    {
        const NodesWList& outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            if (it->lock()) {
                _outputs.push_back(*it);
            }
        }
    }

    // The node stays in its group while removed, for undo; once undo can no longer bring it back
    // it is destroyed as deleting it without undo would have.
    virtual ~NodeRemovedCommand()
    {
        NodePtr node = _node.lock();
        if (_removed && node) {
            node->destroyNode(false, false);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        node->activate(outputs(), false, false);
        _removed = false;
        refreshAfterGraphEdit(node, std::list<ViewerInstance*>());
    }

    virtual void redo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        std::list<ViewerInstance*> viewers;
        collectViewers(node, &viewers);
        node->deactivate(outputs(), false, _autoReconnect, true, false);
        node->notifyOutputsOfDeletion();
        _removed = true;
        refreshAfterGraphEdit(node, viewers);
    }

private:
    NodesList outputs() const
    {
        NodesList ret;
        for (NodesWList::const_iterator it = _outputs.begin(); it != _outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                ret.push_back(output);
            }
        }

        return ret;
    }

    NodeWPtr _node;
    NodesWList _outputs;
    bool _autoReconnect;
    bool _removed;
};

//================================================================

class InputCommand
    : public UndoCommand {
public:
    InputCommand(const NodePtr& node,
                 int inputNb,
                 const NodePtr& before,
                 const NodePtr& after)
        : UndoCommand("Connect " + node->getLabel_mt_safe())
        , _node(node)
        , _inputNb(inputNb)
        , _before(before)
        , _after(after)
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        setInput(_before);
    }

    virtual void redo() OVERRIDE FINAL
    {
        setInput(_after);
    }

private:
    void setInput(const NodeWPtr& input)
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        NodePtr inputNode = input.lock();
        if (inputNode) {
            node->replaceInput(inputNode, _inputNb);
        } else {
            node->disconnectInput(_inputNb);
        }
        refreshAfterGraphEdit(node, std::list<ViewerInstance*>());
    }

    NodeWPtr _node;
    int _inputNb;
    NodeWPtr _before;
    NodeWPtr _after;
};

//================================================================

class NodeNameCommand
    : public UndoCommand {
public:
    NodeNameCommand(const NodePtr& node,
                    const std::string& scriptNameBefore)
        : UndoCommand("Rename " + node->getScriptName_mt_safe())
        , _node(node)
        , _scriptNameBefore(scriptNameBefore)
        , _scriptNameAfter(node->getScriptName_mt_safe())
    {
    }

    bool changes() const
    {
        return _scriptNameBefore != _scriptNameAfter;
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_scriptNameBefore);
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_scriptNameAfter);
    }

private:
    void apply(const std::string& scriptName)
    {
        NodePtr node = _node.lock();
        if (!node) {
            return;
        }
        if (node->getScriptName_mt_safe() != scriptName) {
            try {
                node->setScriptName(scriptName);
            } catch (...) {
                // Another node took the name since; the node keeps its current one.
            }
        }
    }

    NodeWPtr _node;
    std::string _scriptNameBefore;
    std::string _scriptNameAfter;
};

} // anon namespace

//================================================================

struct PythonNodeLayout {
    double x, y;
    bool hasSize;
    double w, h;
    bool hasColor;
    double r, g, b;

    explicit PythonNodeLayout(const Node& node)
        : x(0)
        , y(0)
        , hasSize(node.hasSize())
        , w(0)
        , h(0)
        , hasColor(node.hasUserColor())
        , r(0)
        , g(0)
        , b(0)
    {
        node.getPosition(&x, &y);
        node.getSize(&w, &h);
        node.getUserColor(&r, &g, &b);
    }

    bool operator==(const PythonNodeLayout& other) const
    {
        return (x == other.x) && (y == other.y) && (hasSize == other.hasSize) && (w == other.w) && (h == other.h) && (hasColor == other.hasColor) && (!hasColor || ((r == other.r) && (g == other.g) && (b == other.b)));
    }

    void apply(Node& node) const
    {
        node.setPosition(x, y);
        if (hasSize) {
            node.setSize(w, h);
        }
        if (hasColor) {
            node.setColor(r, g, b);
        } else if (node.hasUserColor()) {
            node.resetColor();
        }
    }
};

namespace {

class NodeLayoutCommand
    : public UndoCommand {
public:
    NodeLayoutCommand(const NodePtr& node,
                      const std::shared_ptr<PythonNodeLayout>& before)
        : UndoCommand("Move " + node->getLabel_mt_safe())
        , _node(node)
        , _before(before)
        , _after(std::make_shared<PythonNodeLayout>(*node))
    {
    }

    bool changes() const
    {
        return !(*_before == *_after);
    }

    virtual void undo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (node) {
            _before->apply(*node);
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        NodePtr node = _node.lock();
        if (node) {
            _after->apply(*node);
        }
    }

private:
    NodeWPtr _node;
    std::shared_ptr<PythonNodeLayout> _before;
    std::shared_ptr<PythonNodeLayout> _after;
};

} // anon namespace

//================================================================

namespace {

// The user knobs a snapshot of holder rebuilds.
bool
isRebuiltUserKnob(const KnobHolder& holder,
                  const KnobIPtr& knob)
{
    if (!knob || (knob->getHolder() != &holder) || !knob->isUserKnob()) {
        return false;
    }
    const Project* isProject = dynamic_cast<const Project*>(&holder);

    return !isProject || !isProject->isVariablesPageOrGroup(knob);
}

void
collectUserPageKnobs(const std::list<Serialization::GroupKnobChildSerialization>& children,
                     std::list<const Serialization::KnobSerialization*>* knobs)
{
    for (std::list<Serialization::GroupKnobChildSerialization>::const_iterator it = children.begin(); it != children.end(); ++it) {
        if (it->isGroup) {
            collectUserPageKnobs(it->group.children, knobs);
        } else {
            knobs->push_back(&it->knob);
        }
    }
}

} // anon namespace

struct PythonUserKnobs {
    Serialization::NodeSerialization serialization;

    explicit PythonUserKnobs(const Node& node)
        : serialization()
    {
        Serialization::NodeSerialization full;
        node.toSerialization(&full, false);
        // Only the user pages, so that restoring them leaves the plug-in's own knobs alone.
        serialization.userPages = full.userPages;
        serialization.pagesOrder = full.pagesOrder;
    }

    explicit PythonUserKnobs(const Project& project)
        : serialization()
    {
        project.userPagesToSerialization(&serialization.userPages);
        serialization.pagesOrder = getKnobPagesOrder(project);
    }

    static std::shared_ptr<PythonUserKnobs> capture(const UndoUserKnobHolderRef& holder)
    {
        NodePtr node = holder.getNode();
        if (node) {
            return std::make_shared<PythonUserKnobs>(*node);
        }
        ProjectPtr project = holder.getProject();

        return project ? std::make_shared<PythonUserKnobs>(*project) : std::shared_ptr<PythonUserKnobs>();
    }

    bool sameAs(const PythonUserKnobs& other) const
    {
        return (serialization.userPages == other.serialization.userPages) && (serialization.pagesOrder == other.serialization.pagesOrder);
    }

    void apply(const UndoUserKnobHolderRef& holder) const
    {
        NodePtr node = holder.getNode();
        if (node) {
            apply(*node);

            return;
        }
        ProjectPtr project = holder.getProject();
        if (project) {
            apply(*project);
        }
    }

    void apply(Node& node) const
    {
        std::list<KnobIWPtr> userKnobs;
        const KnobsVec& knobs = node.getKnobs();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            // The plug-in's own user pages and groups stay, and with them the plug-in's knobs
            // placed in them, which deleting a page or group would take along; the restore below
            // finds them by name and refills them.
            if ((*it)->isUserKnob() && !(*it)->isDeclaredByPlugin()) {
                userKnobs.push_back(*it);
            }
        }
        node.deleteUserKnobs(userKnobs);
        node.restoreUserKnobs(serialization);

        const std::map<std::string, std::string> noRenames;
        node.storeKnobsLinks(serialization, noRenames);
        NodesList allNodes;
        AppInstancePtr app = node.getApp();
        if (app) {
            app->getProject()->getActiveNodesExpandGroups(&allNodes);
        }
        // A link to a node that is gone stays unresolved rather than abort the restore.
        node.restoreKnobsLinks(allNodes, noRenames, false);
        KnobHelper::restoreLinkGroups(NodesList(1, node.shared_from_this()));
        node.getEffectInstance()->recreateUserKnobs(true);
        // recreateUserKnobs() only declares the knobs to Python when a settings panel exists.
        node.declarePythonFields();
    }

    void apply(Project& project) const
    {
        std::vector<KnobIPtr> userKnobs;
        const KnobsVec knobs = project.getKnobs();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (isRebuiltUserKnob(project, *it)) {
                userKnobs.push_back(*it);
            }
        }
        // Children before the pages and groups they were created in, which delete their children too.
        for (std::vector<KnobIPtr>::const_reverse_iterator it = userKnobs.rbegin(); it != userKnobs.rend(); ++it) {
            if (project.getKnobByName((*it)->getName()) == *it) {
                project.deleteKnob(it->get(), true);
            }
        }
        restoreUserKnobPages(project, serialization.userPages, serialization.pagesOrder);
        project.recreateUserKnobs(true);
        AppInstancePtr app = project.getApp();
        // Expressions naming app.<knob> only resolve once the knobs are declared on the app.
        if (app) {
            app->refreshProjectParamsInPython();
        }

        std::list<const Serialization::KnobSerialization*> serializations;
        for (std::list<Serialization::GroupKnobSerialization>::const_iterator it = serialization.userPages.begin(); it != serialization.userPages.end(); ++it) {
            collectUserPageKnobs(it->children, &serializations);
        }
        NodesList allNodes;
        project.getActiveNodesExpandGroups(&allNodes);
        const std::map<std::string, std::string> noRenames;
        KnobsVec restored;
        for (std::list<const Serialization::KnobSerialization*>::const_iterator it = serializations.begin(); it != serializations.end(); ++it) {
            KnobIPtr knob = project.getKnobByName(NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly((*it)->name));
            if (!knob) {
                continue;
            }
            restored.push_back(knob);
            knob->storeLinksFromSerialization(**it);
            knob->restoreExpressionsFromSerialization(**it, noRenames);
            // A link to a node that is gone stays unresolved rather than abort the restore.
            knob->restoreLinks(allNodes, noRenames, false);
        }
        KnobHelper::restoreLinkGroups(NodesList(), false, restored);
    }
};

/*
 * The expressions and links of the knobs outside a holder's rebuilt user knobs that read or link
 * to them: knobs of other nodes and the holder's own other knobs.
 * Rebuilding the user knobs from a snapshot leaves those knobs with expressions naming knobs that
 * are gone and links that were dropped.
 */
struct UserKnobDependentStates {
    // The user knob dimension a dimension shares a link group with, and both members' flags in it.
    struct Link {
        std::string partner;
        int partnerDimension = -1;
        bool linked = false;
        bool nodeLink = false;
        bool partnerLinked = false;
        bool partnerNodeLink = false;

        bool operator==(const Link& other) const
        {
            return (partner == other.partner) && (partnerDimension == other.partnerDimension) && (linked == other.linked) && (nodeLink == other.nodeLink) && (partnerLinked == other.partnerLinked) && (partnerNodeLink == other.partnerNodeLink);
        }

        bool operator!=(const Link& other) const
        {
            return !(*this == other);
        }
    };

    struct Dependent {
        UndoKnobRef knob;
        std::vector<std::string> expressions;
        std::vector<bool> expressionsHaveRet;
        // Per dimension; an empty partner name when the dimension shares no group with a user knob.
        std::vector<Link> links;
    };

    std::vector<Dependent> dependents;

    static std::vector<KnobIPtr> collect(const KnobHolder& holder)
    {
        std::vector<KnobIPtr> found;
        const auto add = [&](const KnobIPtr& knob) {
            if (knob && !isRebuiltUserKnob(holder, knob) && (std::find(found.begin(), found.end(), knob) == found.end())) {
                found.push_back(knob);
            }
        };
        const KnobsVec& knobs = holder.getKnobs();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (!isRebuiltUserKnob(holder, *it)) {
                continue;
            }
            KnobI::ListenerDimsMap listeners;
            (*it)->getListeners(listeners);
            for (KnobI::ListenerDimsMap::const_iterator l = listeners.begin(); l != listeners.end(); ++l) {
                add(l->first.lock());
            }
            // Unlinked members too: they can rejoin the group.
            for (int i = 0; i < (*it)->getDimension(); ++i) {
                KnobLinkGroupPtr group = (*it)->getLinkGroup(i);
                if (!group) {
                    continue;
                }
                const std::vector<KnobLinkGroup::Member> members = group->getMembers();
                for (std::size_t m = 0; m < members.size(); ++m) {
                    add(members[m].knob.lock());
                }
            }
        }

        return found;
    }

    static Dependent capture(const KnobHolder& holder,
                             const KnobIPtr& knob)
    {
        Dependent dependent;
        dependent.knob = UndoKnobRef(knob);
        const int dimensionCount = knob->getDimension();
        dependent.links.resize(dimensionCount);
        for (int i = 0; i < dimensionCount; ++i) {
            dependent.expressions.push_back(knob->getExpression(i));
            dependent.expressionsHaveRet.push_back(knob->isExpressionUsingRetVariable(i));
            KnobLinkGroupPtr group = knob->getLinkGroup(i);
            if (!group) {
                continue;
            }
            const std::vector<KnobLinkGroup::Member> members = group->getMembers();
            const KnobLinkGroup::Member* partner = 0;
            KnobIPtr partnerKnob;
            for (std::size_t m = 0; m < members.size(); ++m) {
                KnobIPtr member = members[m].knob.lock();
                if (!isRebuiltUserKnob(holder, member) || (partner && partner->linked)) {
                    continue;
                }
                partner = &members[m];
                partnerKnob = member;
            }
            if (!partner) {
                continue;
            }
            Link& link = dependent.links[i];
            link.partner = partnerKnob->getName();
            link.partnerDimension = partner->dimension;
            link.linked = group->isMemberLinked(knob.get(), i);
            link.nodeLink = group->isMemberNodeLink(knob.get(), i);
            link.partnerLinked = partner->linked;
            link.partnerNodeLink = partner->nodeLink;
        }

        return dependent;
    }

    void captureAll(const KnobHolder& holder,
                    const std::vector<KnobIPtr>& knobs)
    {
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            dependents.push_back(capture(holder, knobs[i]));
        }
    }

    bool sameAs(const UserKnobDependentStates& other) const
    {
        if (dependents.size() != other.dependents.size()) {
            return false;
        }
        for (std::size_t i = 0; i < dependents.size(); ++i) {
            const Dependent& a = dependents[i];
            const Dependent& b = other.dependents[i];
            if ((a.knob.lock() != b.knob.lock()) || (a.expressions != b.expressions) || (a.expressionsHaveRet != b.expressionsHaveRet) || (a.links != b.links)) {
                return false;
            }
        }

        return true;
    }

    std::vector<KnobIPtr> knobs() const
    {
        std::vector<KnobIPtr> ret;
        for (std::size_t i = 0; i < dependents.size(); ++i) {
            KnobIPtr knob = dependents[i].knob.lock();
            if (knob) {
                ret.push_back(knob);
            }
        }

        return ret;
    }

    // Returns whether the dimension is in partner's group afterwards.
    static bool relink(const KnobIPtr& knob,
                       int dimension,
                       const KnobIPtr& partner,
                       const Link& link)
    {
        KnobLinkGroupPtr group = knob->getLinkGroup(dimension);
        KnobLinkGroupPtr partnerGroup = partner->getLinkGroup(link.partnerDimension);
        KnobHelperPtr ownState;
        if (!group || (group != partnerGroup)) {
            if (!link.linked) {
                // Joining adopts the group's state, which an unlinked member does not share.
                ownState = appPTR->getKnobFactory().createKnob(knob->typeName(), NULL, knob->getName(), knob->getDimension(), false);
                if (ownState) {
                    ownState->clone(knob.get(), dimension, dimension);
                }
            }
            if (partnerGroup) {
                // Linking to an unlinked member would move it out of its group.
                partnerGroup->setMemberLinked(partner.get(), link.partnerDimension, true);
            }
            knob->linkTo(dimension, partner, link.partnerDimension);
            group = knob->getLinkGroup(dimension);
            if (partnerGroup && (group != partnerGroup)) {
                partnerGroup->setMemberLinked(partner.get(), link.partnerDimension, link.partnerLinked);
            }
        }
        if (!group || (group != partner->getLinkGroup(link.partnerDimension))) {
            return false;
        }
        group->setMemberNodeLink(knob.get(), dimension, link.nodeLink);
        group->setMemberNodeLink(partner.get(), link.partnerDimension, link.partnerNodeLink);
        if (link.linked && !group->isMemberLinked(knob.get(), dimension)) {
            group->setMemberLinked(partner.get(), link.partnerDimension, true);
            knob->linkTo(dimension, partner, link.partnerDimension);
        }
        group->setMemberLinked(partner.get(), link.partnerDimension, link.partnerLinked);
        if (!link.linked) {
            group->setMemberLinked(knob.get(), dimension, false);
            if (ownState) {
                knob->clone(ownState.get(), dimension, dimension);
            }
        }

        return true;
    }

    void apply(KnobHolder& holder,
               const NodePtr& node) const
    {
        bool nodeLinks = false;
        for (std::size_t d = 0; d < dependents.size(); ++d) {
            const Dependent& dependent = dependents[d];
            KnobIPtr knob = dependent.knob.lock();
            if (!knob || (knob->getDimension() != (int)dependent.expressions.size())) {
                continue;
            }
            for (int i = 0; i < knob->getDimension(); ++i) {
                const Link& link = dependent.links[i];
                KnobIPtr partner = link.partner.empty() ? KnobIPtr() : holder.getKnobByName(link.partner);
                if (partner && (link.partnerDimension >= 0) && (link.partnerDimension < partner->getDimension()) && relink(knob, i, partner, link)) {
                    nodeLinks |= link.nodeLink || link.partnerNodeLink;
                    if (link.linked) {
                        // A linked dimension shares the group's expression. Members adopt it only when its text
                        // changes, so one left invalid by a deleted knob is re-set, and the set reaches the group.
                        if (!dependent.expressions[i].empty() && !knob->isExpressionValid(i, 0)) {
                            try {
                                knob->setExpression(i, dependent.expressions[i], dependent.expressionsHaveRet[i], false);
                            } catch (...) {
                            }
                        }
                        continue;
                    }
                }
                // Even when the text is unchanged: it was read from the knobs the rebuild replaced.
                try {
                    if (dependent.expressions[i].empty()) {
                        if (!knob->getExpression(i).empty()) {
                            knob->clearExpression(i, true);
                        }
                    } else {
                        knob->setExpression(i, dependent.expressions[i], dependent.expressionsHaveRet[i], false);
                    }
                } catch (...) {
                }
            }
        }
        if (nodeLinks && node) {
            node->emitLinksChanged(NodesList());
        }
    }
};

namespace {

/*
 * Rebuilds a holder's user knobs from a snapshot rather than replaying each creation or removal:
 * a removed knob takes its expressions, links and Python attribute with it.
 */
class UserKnobsCommand
    : public UndoCommand {
public:
    UserKnobsCommand(const UndoUserKnobHolderRef& holder,
                     const std::shared_ptr<PythonUserKnobs>& before,
                     const std::shared_ptr<UserKnobDependentStates>& beforeDependents)
        : UndoCommand(holder.getEditText())
        , _holder(holder)
        , _before(before)
        , _after(PythonUserKnobs::capture(holder))
        , _beforeDependents(beforeDependents)
        , _afterDependents(std::make_shared<UserKnobDependentStates>())
    {
        KnobHolderPtr locked = holder.lock();
        if (!locked) {
            return;
        }
        std::vector<KnobIPtr> knobs = _beforeDependents->knobs();
        const std::vector<KnobIPtr> now = UserKnobDependentStates::collect(*locked);
        for (std::size_t i = 0; i < now.size(); ++i) {
            if (std::find(knobs.begin(), knobs.end(), now[i]) == knobs.end()) {
                knobs.push_back(now[i]);
            }
        }
        _afterDependents->captureAll(*locked, knobs);
    }

    bool changes() const
    {
        return _after && (!_before->sameAs(*_after) || !_beforeDependents->sameAs(*_afterDependents));
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(*_before, *_beforeDependents);
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(*_after, *_afterDependents);
    }

private:
    void apply(const PythonUserKnobs& knobs,
               const UserKnobDependentStates& dependents)
    {
        KnobHolderPtr locked = _holder.lock();
        if (!locked) {
            return;
        }
        knobs.apply(_holder);
        dependents.apply(*locked, _holder.getNode());
    }

    UndoUserKnobHolderRef _holder;
    std::shared_ptr<PythonUserKnobs> _before;
    std::shared_ptr<PythonUserKnobs> _after;
    std::shared_ptr<UserKnobDependentStates> _beforeDependents;
    std::shared_ptr<UserKnobDependentStates> _afterDependents;
};

// The holders a PythonUserKnobsUndoGuard is recording, which nested guards leave to it.
std::vector<const KnobHolder*>&
holdersRecordingUserKnobs()
{
    static std::vector<const KnobHolder*> holders;

    return holders;
}

bool
isRecordingUserKnobs(const KnobHolder* holder)
{
    const std::vector<const KnobHolder*>& recording = holdersRecordingUserKnobs();

    return std::find(recording.begin(), recording.end(), holder) != recording.end();
}

UndoRecorderPtr
recorderForHolder(const UndoUserKnobHolderRef& holder)
{
    KnobHolderPtr locked = holder.lock();

    return locked ? recorderFor(locked->getApp()) : UndoRecorderPtr();
}

UndoTouched
touchedHolder(const UndoUserKnobHolderRef& holder)
{
    NodePtr node = holder.getNode();
    if (node) {
        return touchedNode(node);
    }
    UndoTouched touched;
    ProjectPtr project = holder.getProject();
    if (project) {
        // The history keys a record by the holders of the knobs it touches; any knob the
        // project never deletes stands for the project.
        const KnobsVec& knobs = project->getKnobs();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (!(*it)->isUserKnob()) {
                touched.knobs.push_back(*it);
                break;
            }
        }
    }

    return touched;
}

// Knobs whose holder is part of the project: a node, a node's track, or the project itself.
bool
isRecordedHolder(KnobHolder* holder)
{
    return dynamic_cast<EffectInstance*>(holder) || dynamic_cast<TrackMarker*>(holder) || dynamic_cast<Project*>(holder);
}

} // anon namespace

//================================================================

UndoUserKnobHolderRef::UndoUserKnobHolderRef()
    : _node()
    , _project()
{
}

UndoUserKnobHolderRef::UndoUserKnobHolderRef(KnobHolder* holder)
    : _node()
    , _project()
{
    if (EffectInstance* effect = dynamic_cast<EffectInstance*>(holder)) {
        _node = effect->getNode();
    } else if (Project* project = dynamic_cast<Project*>(holder)) {
        _project = project->weak_from_this();
    }
}

KnobHolderPtr
UndoUserKnobHolderRef::lock() const
{
    NodePtr node = _node.lock();
    if (node) {
        return node->getEffectInstance();
    }

    return _project.lock();
}

NodePtr
UndoUserKnobHolderRef::getNode() const
{
    return _node.lock();
}

ProjectPtr
UndoUserKnobHolderRef::getProject() const
{
    return _project.lock();
}

std::string
UndoUserKnobHolderRef::getEditText() const
{
    NodePtr node = _node.lock();
    if (node) {
        return "Edit parameters of " + node->getLabel_mt_safe();
    }

    return "Edit parameters of the project";
}

//================================================================

bool
recordPythonKnobEdit(const KnobIPtr& knob)
{
    if (!knob) {
        return true;
    }
    if (IsolatedJob::refusesPythonWrite(knob.get())) {
        return false;
    }
    recordKnobEdit(knob);

    return true;
}

bool
recordPythonKnobEdit(const KnobIPtr& knob,
                     const NodePtr& itemNode)
{
    if (!knob || knob->getHolder() || !itemNode) {
        return recordPythonKnobEdit(knob);
    }
    if (IsolatedJob::refusesPythonWrite(knob.get())) {
        return false;
    }
    recordRotoItemKnobEdit(itemNode, knob);

    return true;
}

void
recordKnobEdit(const KnobIPtr& knob)
{
    if (!knob) {
        return;
    }
    KnobHolder* holder = knob->getHolder();
    if (!holder || !isRecordedHolder(holder)) {
        return;
    }
    UndoRecorderPtr recorder = recorderFor(holder->getApp());
    if (!recorder || !recorder->claimKnob(knob)) {
        return;
    }
    UndoTouched touched;
    touched.knobs.push_back(knob);
    std::shared_ptr<KnobStateCommand> command = std::make_shared<KnobStateCommand>(knob);
    recorder->record(command, touched);
    recorder->watchSuppression(command);
}

void
recordRotoItemKnobEdit(const NodePtr& node,
                       const KnobIPtr& knob)
{
    if (!node || !knob) {
        return;
    }
    UndoRecorderPtr recorder = recorderForNode(node);
    if (!recorder || !recorder->claimKnob(knob)) {
        return;
    }
    std::shared_ptr<KnobStateCommand> command = std::make_shared<KnobStateCommand>(knob);
    recorder->record(command, touchedNode(node));
    recorder->watchSuppression(command);
}

void
recordPythonNodeCreated(const NodePtr& node)
{
    UndoRecorderPtr recorder = recorderForNode(node);

    if (recorder) {
        recorder->record(std::make_shared<NodeCreatedCommand>(node), touchedNode(node));
    }
}

void
recordPythonTemplateImport(const ProjectPtr& project,
                           const std::list<Serialization::TemplateImportSerialization>& importsBefore,
                           const NodesList& created)
{
    UndoRecorderPtr recorder = project ? recorderFor(project->getApp()) : UndoRecorderPtr();
    if (!recorder) {
        return;
    }
    UndoTouched touched;
    touched.nodes = created;
    recorder->record(std::make_shared<TemplateImportsCommand>(project, importsBefore, project->getTemplateImports()), touched);
}

void
destroyNodeFromPython(const NodePtr& node,
                      bool autoReconnect)
{
    if (!node) {
        return;
    }
    UndoRecorderPtr recorder = recorderForNode(node);
    if (!recorder) {
        node->destroyNode(false, autoReconnect);

        return;
    }
    UndoCommandPtr command = std::make_shared<NodeRemovedCommand>(node, autoReconnect);
    command->redo();
    recorder->record(command, touchedNode(node));
}

UndoCommandPtr
makeNodeRemovedCommand(const NodePtr& node,
                       bool autoReconnect)
{
    return node ? std::make_shared<NodeRemovedCommand>(node, autoReconnect) : UndoCommandPtr();
}

void
runPythonUndoCommand(const NodePtr& node,
                     const UndoCommandPtr& command)
{
    if (!node || !command) {
        return;
    }
    UndoRecorderPtr recorder = recorderForNode(node);
    command->redo();
    if (recorder) {
        recorder->record(command, touchedNode(node));
    }
}

//================================================================

PythonInputUndoGuard::PythonInputUndoGuard(const NodePtr& node,
                                           int inputNb)
    : _recorder(recorderForNode(node))
    , _node(node)
    , _inputNb(inputNb)
    , _before()
{
    if (_recorder) {
        _before = node->getGuiInput(inputNb);
    }
}

PythonInputUndoGuard::~PythonInputUndoGuard()
{
    if (!_recorder) {
        return;
    }
    NodePtr before = _before.lock();
    NodePtr after = _node->getGuiInput(_inputNb);
    if (before == after) {
        return;
    }
    UndoTouched touched = touchedNode(_node);
    _recorder->record(std::make_shared<InputCommand>(_node, _inputNb, before, after), touched);
}

PythonNodeNameUndoGuard::PythonNodeNameUndoGuard(const NodePtr& node)
    : _recorder(recorderForNode(node))
    , _node(node)
    , _scriptName()
{
    if (_recorder) {
        _scriptName = node->getScriptName_mt_safe();
    }
}

PythonNodeNameUndoGuard::~PythonNodeNameUndoGuard()
{
    if (!_recorder) {
        return;
    }
    std::shared_ptr<NodeNameCommand> command = std::make_shared<NodeNameCommand>(_node, _scriptName);
    if (command->changes()) {
        _recorder->record(command, touchedNode(_node));
    }
}

PythonNodeLayoutUndoGuard::PythonNodeLayoutUndoGuard(const NodePtr& node)
    : _recorder(recorderForNode(node))
    , _node(node)
    , _before()
{
    if (_recorder) {
        _before = std::make_shared<PythonNodeLayout>(*node);
    }
}

PythonNodeLayoutUndoGuard::~PythonNodeLayoutUndoGuard()
{
    if (!_recorder) {
        return;
    }
    std::shared_ptr<NodeLayoutCommand> command = std::make_shared<NodeLayoutCommand>(_node, _before);
    if (command->changes()) {
        _recorder->record(command, touchedNode(_node));
    }
}

PythonUserKnobsUndoGuard::PythonUserKnobsUndoGuard(KnobHolder* holder)
    : _recorder()
    , _holder(holder)
    , _locked(_holder.lock())
    , _before()
    , _beforeDependents()
{
    if (!_locked) {
        return;
    }
    _recorder = recorderFor(_locked->getApp());
    if (!_recorder) {
        return;
    }
    if (isRecordingUserKnobs(_locked.get())) {
        _recorder.reset();

        return;
    }
    _before = PythonUserKnobs::capture(_holder);
    if (!_before) {
        _recorder.reset();

        return;
    }
    holdersRecordingUserKnobs().push_back(_locked.get());
    _beforeDependents = std::make_shared<UserKnobDependentStates>();
    _beforeDependents->captureAll(*_locked, UserKnobDependentStates::collect(*_locked));
}

PythonUserKnobsUndoGuard::~PythonUserKnobsUndoGuard()
{
    if (!_recorder) {
        return;
    }
    std::vector<const KnobHolder*>& recording = holdersRecordingUserKnobs();
    std::vector<const KnobHolder*>::iterator found = std::find(recording.begin(), recording.end(), _locked.get());
    if (found != recording.end()) {
        recording.erase(found);
    }
    std::shared_ptr<UserKnobsCommand> command = std::make_shared<UserKnobsCommand>(_holder, _before, _beforeDependents);
    if (command->changes()) {
        _recorder->record(command, touchedHolder(_holder));
    }
}

UserKnobsUndoScope::UserKnobsUndoScope(KnobHolder* holder,
                                       const std::string& label,
                                       bool snapshot)
    : _holder(holder)
    , _changed(false)
    , _step()
    , _guard()
{
    KnobHolderPtr locked = UndoUserKnobHolderRef(holder).lock();
    if (!locked) {
        return;
    }
    _step.reset(new UndoStepGuard(locked->getApp(), label, true));
    if (snapshot) {
        _guard.reset(new PythonUserKnobsUndoGuard(holder));
    }
}

UserKnobsUndoScope::~UserKnobsUndoScope()
{
    _guard.reset();
    _step.reset();
    // Edits of a knob's definition alone, such as its label, list no knob change otherwise.
    if (_changed && _holder && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(_holder);
    }
}

void
UserKnobsUndoScope::record(const UndoCommandPtr& command)
{
    _changed = true;
    const UndoUserKnobHolderRef holder(_holder);
    KnobHolderPtr locked = holder.lock();
    if (!command || !locked || isRecordingUserKnobs(locked.get())) {
        return;
    }
    UndoRecorderPtr recorder = recorderForHolder(holder);
    if (recorder) {
        recorder->record(command, touchedHolder(holder));
    }
}

void
UserKnobsUndoScope::markChanged()
{
    _changed = true;
}

NATRON_NAMESPACE_EXIT
