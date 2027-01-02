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

#include "NodePrivate.h"

#include <QDebug>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <functional>
#include <list>
#include <ofxImageEffect.h>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/PrecompNode.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/RenderContext.h"
#include "Engine/Settings.h"
#include "Engine/ThreadPool.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"

NATRON_NAMESPACE_ENTER

namespace {
std::atomic<U64> cycleCheckVisits { 0 };

// The viewers downstream of a node whose input is being edited, found by the walk aborting their
// renders before the edit, for endInputEdition() to render after it. Changing a node's input
// leaves what is downstream of it as it was (the new input is not downstream of it, or the
// connection would be a cycle), so the list holds while nothing else changes the graph.
struct DownstreamViewersOfEdit {
    const Node* node = nullptr;
    U64 graphGeneration = 0; //< 0 until the edit itself has been made
    bool ownGraphChangeSeen = false;
    std::list<ViewerInstance*> viewers;
};

thread_local DownstreamViewersOfEdit* downstreamViewersOfEdit = nullptr;

class DownstreamViewersOfEditScope {
public:
    explicit DownstreamViewersOfEditScope(DownstreamViewersOfEdit* edit)
        : _previous(downstreamViewersOfEdit)
    {
        downstreamViewersOfEdit = edit;
    }

    ~DownstreamViewersOfEditScope()
    {
        downstreamViewersOfEdit = _previous;
    }

private:
    DownstreamViewersOfEdit* _previous;
};

// Stamped once, by the outermost edit of the node: an edit of it nested in a callback must not
// hide a graph change made before it.
void
stampDownstreamViewersOfEdit(const Node* node)
{
    if (downstreamViewersOfEdit && (downstreamViewersOfEdit->node == node) && (downstreamViewersOfEdit->graphGeneration == 0)) {
        downstreamViewersOfEdit->graphGeneration = LoopEnd::getGraphGeneration();
    }
}

// The node's onInputChanged() for the edit counts as a graph change of its own; only it may follow
// the stamp for the list to hold.
void
acceptOwnGraphChangeOfEdit(const Node* node)
{
    if (!downstreamViewersOfEdit || (downstreamViewersOfEdit->node != node) || (downstreamViewersOfEdit->graphGeneration == 0) || downstreamViewersOfEdit->ownGraphChangeSeen) {
        return;
    }
    downstreamViewersOfEdit->ownGraphChangeSeen = true;
    const U64 current = LoopEnd::getGraphGeneration();
    if (current == downstreamViewersOfEdit->graphGeneration + 1) {
        downstreamViewersOfEdit->graphGeneration = current;
    }
}

void
dropDownstreamViewersOfEdit(const Node* node)
{
    if (downstreamViewersOfEdit && (downstreamViewersOfEdit->node == node)) {
        downstreamViewersOfEdit->node = nullptr;
    }
}

bool
feedsAnyInput(const std::vector<NodeWPtr>& inputs,
              const Node* node)
{
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i].lock().get() == node) {
            return true;
        }
    }

    return false;
}
} // anonymous namespace

// onInputChanged() invalidates from the consumer, but the removed edge may have been the only path
// between it and the detached input, so a kind the input derived through that edge (a requirement
// from downstream, possibly across a group boundary) would otherwise stay memoized.
static void
invalidateDetachedInputDataKind(const NodePtr& detached)
{
    if (!detached) {
        return;
    }
    AppInstancePtr app = detached->getApp();
    if (!app || app->getProject()->isProjectClosing()) {
        return;
    }
    detached->invalidateEffectiveOutputDataKindCache();
}

/**
 * @brief Resolves links of the graph in the case of containers (that do not do any rendering but only contain nodes inside)
 * so that algorithms that cycle the tree from bottom to top
 * properly visit all nodes in the correct order
 **/
static NodePtr
applyNodeRedirectionsUpstream(const NodePtr& node,
                              bool useGuiInput)
{
    if (!node) {
        return node;
    }
    NodeGroup* isGrp = node->isPassThroughGroup();
    if (isGrp) {
        //The node is a group, instead jump directly to the output node input of the  group
        return applyNodeRedirectionsUpstream(isGrp->getOutputNodeInput(useGuiInput), useGuiInput);
    }

    PrecompNode* isPrecomp = dynamic_cast<PrecompNode*>( node->getEffectInstance().get() );
    if (isPrecomp) {
        //The node is a precomp, instead jump directly to the output node of the precomp
        return applyNodeRedirectionsUpstream(isPrecomp->getOutputNode(), useGuiInput);
    }

    if (actsAsGroupInput(node->getEffectInstance().get())) {
        //The node is a group input,  jump to the corresponding input of the group
        NodeCollectionPtr collection = node->getGroup();
        assert(collection);
        isGrp = dynamic_cast<NodeGroup*>( collection.get() );
        if (isGrp) {
            return applyNodeRedirectionsUpstream(isGrp->getRealInputForInput(useGuiInput, node), useGuiInput);
        }
    }

    return node;
}

/**
 * @brief Resolves links of the graph in the case of containers (that do not do any rendering but only contain nodes inside)
 * so that algorithms that cycle the tree from top to bottom
 * properly visit all nodes in the correct order. Note that one node may translate to several nodes since multiple nodes
 * may be connected to the same node.
 **/
static void
applyNodeRedirectionsDownstream(int recurseCounter,
                                const NodePtr& node,
                                bool useGuiOutputs,
                                NodesList& translated)
{
    NodeGroup* isGrp = node->isPassThroughGroup();

    if (isGrp) {
        //The node is a group, meaning it should not be taken into account, instead jump directly to the input nodes output of the group
        NodesList inputNodes;
        isGrp->getInputsOutputs(&inputNodes, useGuiOutputs);
        for (NodesList::iterator it2 = inputNodes.begin(); it2 != inputNodes.end(); ++it2) {
            //Call recursively on them
            applyNodeRedirectionsDownstream(recurseCounter + 1, *it2, useGuiOutputs, translated);
        }

        return;
    }

    GroupOutput* isOutput = dynamic_cast<GroupOutput*>( node->getEffectInstance().get() );
    if (isOutput) {
        //The node is the output of a group, its outputs are the outputs of the group
        NodeCollectionPtr collection = isOutput->getNode()->getGroup();
        if (!collection) {
            return;
        }
        isGrp = dynamic_cast<NodeGroup*>( collection.get() );
        if (isGrp && isGrp->isPassThrough()) {
            NodesWList groupOutputs;
            if (useGuiOutputs) {
                groupOutputs = isGrp->getNode()->getGuiOutputs();
            } else {
                NodePtr grpNode = isGrp->getNode();
                if (grpNode) {
                    grpNode->getOutputs_mt_safe(groupOutputs);
                }
            }
            for (NodesWList::iterator it2 = groupOutputs.begin(); it2 != groupOutputs.end(); ++it2) {
                //Call recursively on them
                NodePtr output = it2->lock();
                if (output) {
                    applyNodeRedirectionsDownstream(recurseCounter + 1, output, useGuiOutputs, translated);
                }
            }
        }

        return;
    }

    PrecompNodePtr isInPrecomp = node->isPartOfPrecomp();
    if ( isInPrecomp && (isInPrecomp->getOutputNode() == node) ) {
        //This node is the output of the precomp, its outputs are the outputs of the precomp node
        NodesWList groupOutputs;
        if (useGuiOutputs) {
            groupOutputs = isInPrecomp->getNode()->getGuiOutputs();
        } else {
            isInPrecomp->getNode()->getOutputs_mt_safe(groupOutputs);
        }
        for (NodesWList::iterator it2 = groupOutputs.begin(); it2 != groupOutputs.end(); ++it2) {
            //Call recursively on them
            NodePtr output = it2->lock();
            if (output) {
                applyNodeRedirectionsDownstream(recurseCounter + 1, output, useGuiOutputs, translated);
            }
        }

        return;
    }

    //Base case: return this node
    if (recurseCounter > 0) {
        translated.push_back(node);
    }
} // applyNodeRedirectionsDownstream

void
Node::getOutputsWithGroupRedirection(NodesList& outputs) const
{
    NodesList redirections;
    NodePtr thisShared = std::const_pointer_cast<Node>( shared_from_this() );

    applyNodeRedirectionsDownstream(0, thisShared, false, redirections);
    if ( !redirections.empty() ) {
        outputs.insert( outputs.begin(), redirections.begin(), redirections.end() );
    } else {
        {
            QMutexLocker l(&_imp->outputsMutex);
            for (NodesWList::const_iterator it = _imp->outputs.begin(); it != _imp->outputs.end(); ++it) {
                NodePtr output = it->lock();
                if (output) {
                    outputs.push_back(output);
                }
            }
        }
        NodePtr builder = getBuilderOfResultNode();
        if (builder) {
            outputs.push_back(std::move(builder));
        }
    }
}

void
Node::appendOutputsWithGroupRedirection(std::vector<NodePtr>* outputs) const
{
    // The redirections only start at a group, a GroupOutput or a precomp's output node; any
    // other node's outputs are its own, and the downstream walks of every edit read them.
    const EffectInstance* effect = _imp->effect.get();
    const bool mayRedirect = isPassThroughGroup() || dynamic_cast<const GroupOutput*>(effect) || _imp->precomp.lock();
    if (!mayRedirect) {
        {
            QMutexLocker l(&_imp->outputsMutex);
            for (NodesWList::const_iterator it = _imp->outputs.begin(); it != _imp->outputs.end(); ++it) {
                NodePtr output = it->lock();
                if (output) {
                    outputs->push_back(std::move(output));
                }
            }
        }
        NodePtr builder = getBuilderOfResultNode();
        if (builder) {
            outputs->push_back(std::move(builder));
        }

        return;
    }
    NodesList redirected;
    getOutputsWithGroupRedirection(redirected);
    outputs->insert(outputs->end(), redirected.begin(), redirected.end());
}

void
Node::appendDraftFlagDependents(std::vector<NodePtr>* dependents) const
{
    appendOutputsWithGroupRedirection(dependents);
    // The flag is read through raw inputs, so a container's own outputs read it even where the
    // redirection skips them for the nodes inside.
    const bool redirected = isPassThroughGroup() || dynamic_cast<const GroupOutput*>(_imp->effect.get()) || _imp->precomp.lock();
    if (redirected) {
        QMutexLocker l(&_imp->outputsMutex);
        for (NodesWList::const_iterator it = _imp->outputs.begin(); it != _imp->outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                dependents->push_back(std::move(output));
            }
        }
    }
}

bool
Node::getDownstreamViewersOfOwnEdit(std::list<ViewerInstance*>* viewers) const
{
    if (!downstreamViewersOfEdit || (downstreamViewersOfEdit->node != this) || (downstreamViewersOfEdit->graphGeneration != LoopEnd::getGraphGeneration())) {
        return false;
    }
    *viewers = downstreamViewersOfEdit->viewers;

    return true;
}

void
Node::appendOutputsThroughOneRedirection(std::vector<NodePtr>* outputs) const
{
    auto appendOutputsOf = [outputs](const Node& node) {
        NodesWList list;
        node.getOutputs_mt_safe(list);
        for (NodesWList::const_iterator it = list.begin(); it != list.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                outputs->push_back(std::move(output));
            }
        }
    };
    const std::size_t start = outputs->size();

    if (NodeGroup* isGrp = isPassThroughGroup()) {
        NodesList inputsOutputs;
        isGrp->getInputsOutputs(&inputsOutputs, false);
        outputs->insert(outputs->end(), inputsOutputs.begin(), inputsOutputs.end());
    } else if (dynamic_cast<const GroupOutput*>(_imp->effect.get())) {
        NodeGroup* group = dynamic_cast<NodeGroup*>(getGroup().get());
        NodePtr groupNode = (group && group->isPassThrough()) ? group->getNode() : NodePtr();
        if (groupNode) {
            appendOutputsOf(*groupNode);
        }
    } else if (isPrecompOutputNode()) {
        PrecompNodePtr precomp = _imp->precomp.lock();
        NodePtr precompNode = precomp ? precomp->getNode() : NodePtr();
        if (precompNode) {
            appendOutputsOf(*precompNode);
        }
    }
    // As getOutputsWithGroupRedirection(): a redirection leading nowhere falls back to the node's
    // own outputs.
    if (outputs->size() == start) {
        appendOutputsOf(*this);
    }
}

bool
Node::isPrecompOutputNode() const
{
    PrecompNodePtr precomp = _imp->precomp.lock();

    return precomp && (precomp->getOutputNode().get() == this);
}

NodePtr
Node::getBuilderOfResultNode() const
{
    const NetworkNode* network = dynamic_cast<const NetworkNode*>(_imp->effect.get());
    const NetworkBuilder* builder = network ? dynamic_cast<const NetworkBuilder*>(getGroup().get()) : nullptr;

    return (builder && builder->isResultNode(*network)) ? builder->getNode() : NodePtr();
}

NodePtr
Node::getInput(int index) const
{
    return getInputInternal(false, true, index);
}

NodePtr
Node::getInputInternal(bool useGuiInput,
                       bool useGroupRedirections,
                       int index) const
{
    NodePtr parent = _imp->multiInstanceParent.lock();

    if (parent) {
        return parent->getInput(index);
    }
    if (!_imp->inputsInitialized) {
        qDebug() << "Node::getInput(): inputs not initialized";
    }
    QMutexLocker l(&_imp->inputsMutex);
    if ( ( index >= (int)_imp->inputs.size() ) || (index < 0) ) {
        return NodePtr();
    }

    NodePtr ret =  useGuiInput ? _imp->guiInputs[index].lock() : _imp->inputs[index].lock();
    if (ret && useGroupRedirections) {
        ret = applyNodeRedirectionsUpstream(ret, useGuiInput);
    }

    return ret;
}

NodePtr
Node::getGuiInput(int index) const
{
    return getInputInternal(true, true, index);
}

NodePtr
Node::getRealInput(int index) const
{
    return getInputInternal(false, false, index);
}

NodePtr
Node::getRealGuiInput(int index) const
{
    return getInputInternal(true, false, index);
}

int
Node::getInputIndex(const Node* node) const
{
    QMutexLocker l(&_imp->inputsMutex);

    for (U32 i = 0; i < _imp->inputs.size(); ++i) {
        if (_imp->inputs[i].lock().get() == node) {
            return i;
        }
    }

    return -1;
}

const std::vector<NodeWPtr> &
Node::getInputs() const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->inputsInitialized);

    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->getInputs();
    }

    return _imp->inputs;
}

const std::vector<NodeWPtr> &
Node::getGuiInputs() const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->inputsInitialized);

    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->getGuiInputs();
    }

    return _imp->guiInputs;
}

std::vector<NodeWPtr>
Node::getInputs_copy() const
{
    assert(_imp->inputsInitialized);

    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->getInputs();
    }

    QMutexLocker l(&_imp->inputsMutex);

    return _imp->inputs;
}

std::string
Node::getInputLabel(int inputNb) const
{
    assert(_imp->inputsInitialized);

    QMutexLocker l(&_imp->inputsLabelsMutex);
    if ( (inputNb < 0) || ( inputNb >= (int)_imp->inputLabels.size() ) ) {
        throw std::invalid_argument("Index out of range");
    }

    return _imp->inputLabels[inputNb];
}

std::string
Node::getInputHint(int inputNb) const
{
    assert(_imp->inputsInitialized);

    QMutexLocker l(&_imp->inputsLabelsMutex);
    if ( (inputNb < 0) || ( inputNb >= (int)_imp->inputHints.size() ) ) {
        throw std::invalid_argument("Index out of range");
    }

    return _imp->inputHints[inputNb];
}

void
Node::setInputLabel(int inputNb, const std::string& label)
{
    {
        QMutexLocker l(&_imp->inputsLabelsMutex);
        if ( (inputNb < 0) || ( inputNb >= (int)_imp->inputLabels.size() ) ) {
            throw std::invalid_argument("Index out of range");
        }
        _imp->inputLabels[inputNb] = label;
    }
    std::map<int, MaskSelector>::iterator foundMask = _imp->maskSelectors.find(inputNb);
    if (foundMask != _imp->maskSelectors.end()) {
        foundMask->second.channel.lock()->setLabel(label);
    }

    Q_EMIT inputEdgeLabelChanged(inputNb, QString::fromUtf8(label.c_str()));
}

void
Node::setInputHint(int inputNb, const std::string& hint)
{
    {
        QMutexLocker l(&_imp->inputsLabelsMutex);
        if ( (inputNb < 0) || ( inputNb >= (int)_imp->inputHints.size() ) ) {
            throw std::invalid_argument("Index out of range");
        }
        _imp->inputHints[inputNb] = hint;
    }
}

bool
Node::isInputVisible(int inputNb) const
{
    QMutexLocker k(&_imp->inputsMutex);
    if (inputNb >= 0 && inputNb < (int)_imp->inputsVisibility.size()) {
        return _imp->inputsVisibility[inputNb];
    } else {
        throw std::invalid_argument("Index out of range");
    }
    return false;
}

void
Node::setInputVisible(int inputNb, bool visible)
{
    {
        QMutexLocker k(&_imp->inputsMutex);
        if (inputNb >= 0 && inputNb < (int)_imp->inputsVisibility.size()) {
            _imp->inputsVisibility[inputNb] = visible;
        } else {
            throw std::invalid_argument("Index out of range");
        }
    }
    Q_EMIT inputVisibilityChanged(inputNb);
}


int
Node::getInputNumberFromLabel(const std::string& inputLabel) const
{
    assert(_imp->inputsInitialized);
    QMutexLocker l(&_imp->inputsLabelsMutex);
    for (U32 i = 0; i < _imp->inputLabels.size(); ++i) {
        if (_imp->inputLabels[i] == inputLabel) {
            return i;
        }
    }

    return -1;
}

bool
Node::isInputOnlyAlpha(int inputNb) const
{
    assert(_imp->inputsInitialized);

    const std::list<ImageLayerDesc>& inputSupportedComps = _imp->inputsComponents[inputNb];
    return (inputSupportedComps.size() == 1 && inputSupportedComps.front().getNumComponents() == 1);
}

int
Node::getNInputs() const
{
    /// MT-safe, never changes
    // A destroyed node has none, and an output with a queued input edit still reads it until the
    // edit lands.
    return _imp->effect ? _imp->effect->getNInputs() : 0;
}

void
Node::initializeInputs()
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    const int inputCount = getNInputs();
    InputsV oldInputs;
    {
        QMutexLocker k(&_imp->inputsLabelsMutex);
        _imp->inputLabels.resize(inputCount);
        _imp->inputHints.resize(inputCount);
        for (int i = 0; i < inputCount; ++i) {
            _imp->inputLabels[i] = _imp->effect->getInputLabel(i);
            _imp->inputHints[i] = _imp->effect->getInputHint(i);
        }
    }
    {
        const Implementation::InputExecutionCounts* counts = _imp->inputExecutionCounts.load(std::memory_order_acquire);
        if ((inputCount > 0) && (!counts || (counts->size < inputCount))) {
            _imp->inputExecutionCountBlocks.push_back(std::make_unique<Implementation::InputExecutionCounts>(inputCount));
            _imp->inputExecutionCounts.store(_imp->inputExecutionCountBlocks.back().get(), std::memory_order_release);
        }
    }
    {
        QMutexLocker l(&_imp->inputsMutex);
        oldInputs = _imp->inputs;

        std::vector<bool> oldInputsVisibility = _imp->inputsVisibility;
        _imp->inputs.resize(inputCount);
        _imp->guiInputs.resize(inputCount);
        _imp->inputsVisibility.resize(inputCount);
        ///if we added inputs, just set to NULL the new inputs, and add their label to the labels map
        for (int i = 0; i < inputCount; ++i) {
            if ( i < (int)oldInputs.size() ) {
                _imp->inputs[i] = oldInputs[i];
                _imp->guiInputs[i] = oldInputs[i];
            } else {
                _imp->inputs[i].reset();
                _imp->guiInputs[i].reset();
            }
            if (i < (int) oldInputsVisibility.size()) {
                _imp->inputsVisibility[i] = oldInputsVisibility[i];
            } else {
                _imp->inputsVisibility[i] = true;
            }
        }


        ///Set the components the plug-in accepts
        _imp->inputsComponents.resize(inputCount);
        for (int i = 0; i < inputCount; ++i) {
            _imp->inputsComponents[i].clear();
            if ( _imp->effect->isInputMask(i) ) {
                //Force alpha for masks
                _imp->inputsComponents[i].push_back(ImageLayerDesc::getAlphaComponents());
            } else {
                _imp->effect->addAcceptedComponents(i, &_imp->inputsComponents[i]);
            }
        }
        _imp->outputComponents.clear();
        _imp->effect->addAcceptedComponents(-1, &_imp->outputComponents);
    }
    _imp->inputsInitialized = true;
    const U64 upstreamStampGeneration = getUpstreamInputEditStampGraphGeneration();
    LoopEnd::onGraphChanged();
    absorbGraphChangeOfOwnSources(upstreamStampGeneration, true);

    Q_EMIT inputsInitialized();
} // Node::initializeInputs

void
Node::reorderInputSlots(const std::vector<int>& sourceSlots)
{
    assert(QThread::currentThread() == qApp->thread());
    {
        QMutexLocker l(&_imp->inputsMutex);
        const InputsV oldInputs = _imp->inputs;
        const InputsV oldGuiInputs = _imp->guiInputs;
        const std::vector<bool> oldVisibility = _imp->inputsVisibility;
        const int newCount = (int)sourceSlots.size();
        _imp->inputs.assign(newCount, NodeWPtr());
        _imp->guiInputs.assign(newCount, NodeWPtr());
        _imp->inputsVisibility.assign(newCount, true);
        for (int i = 0; i < newCount; ++i) {
            const int source = sourceSlots[i];
            if (source < 0) {
                continue;
            }
            if (source < (int)oldInputs.size()) {
                _imp->inputs[i] = oldInputs[source];
            }
            if (source < (int)oldGuiInputs.size()) {
                _imp->guiInputs[i] = oldGuiInputs[source];
            }
            if (source < (int)oldVisibility.size()) {
                _imp->inputsVisibility[i] = oldVisibility[source];
            }
        }
    }
    markHashDirty();
}

bool
Node::isInputConnected(int inputNb) const
{
    assert(_imp->inputsInitialized);

    return getInput(inputNb) != NULL;
}

bool
Node::hasInputConnected() const
{
    assert(_imp->inputsInitialized);

    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->hasInputConnected();
    }
    QMutexLocker l(&_imp->inputsMutex);
    for (U32 i = 0; i < _imp->inputs.size(); ++i) {
        if ( _imp->inputs[i].lock() ) {
            return true;
        }
    }


    return false;
}

bool
Node::hasInputOrQueuedInputConnected() const
{
    QMutexLocker l(&_imp->inputsMutex);
    for (const NodeWPtr& input : _imp->inputs) {
        if (input.lock()) {
            return true;
        }
    }
    for (const NodeWPtr& input : _imp->guiInputs) {
        if (input.lock()) {
            return true;
        }
    }

    return false;
}

bool
Node::hasMandatoryInputDisconnected() const
{
    QMutexLocker l(&_imp->inputsMutex);

    for (U32 i = 0; i < _imp->inputs.size(); ++i) {
        if ( !_imp->inputs[i].lock() && !_imp->effect->isInputOptional(i) ) {
            return true;
        }
    }

    return false;
}

bool
Node::hasAllInputsConnected() const
{
    QMutexLocker l(&_imp->inputsMutex);

    for (U32 i = 0; i < _imp->inputs.size(); ++i) {
        if ( !_imp->inputs[i].lock() ) {
            return false;
        }
    }

    return true;
}

bool
Node::hasOutputConnected() const
{
    ////Only called by the main-thread
    NodePtr parent = _imp->multiInstanceParent.lock();

    if (parent) {
        return parent->hasOutputConnected();
    }
    if ( isOutputNode() ) {
        return true;
    }
    if ( QThread::currentThread() == qApp->thread() ) {
        if (_imp->outputs.size() == 1) {
            NodePtr output = _imp->outputs.front().lock();

            return !( output->isTrackerNodePlugin() && output->isMultiInstance() );
        } else if (_imp->outputs.size() > 1) {
            return true;
        }
    } else {
        QMutexLocker l(&_imp->outputsMutex);
        if (_imp->outputs.size() == 1) {
            NodePtr output = _imp->outputs.front().lock();

            return !( output->isTrackerNodePlugin() && output->isMultiInstance() );
        } else if (_imp->outputs.size() > 1) {
            return true;
        }
    }

    return false;
}

bool
Node::checkIfConnectingInputIsOk(Node* input) const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!input || input == this) {
        return false;
    }
    bool found;
    input->isNodeUpstream(this, &found);

    return !found;
}

void
Node::isNodeUpstream(const Node* input,
                     bool* ok) const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    *ok = false;
    if (!input) {
        return;
    }

    // Every node listing input as one of its inputs went through input->connectOutput(), so with
    // no metadata read to depend on it through, a node never connected depends on nothing.
    if (!KnobHelper::anyExpressionReadsMetadata()) {
        QMutexLocker l(&input->_imp->outputsMutex);
        if (!input->_imp->everConnectedAsInput) {
            return;
        }
    }

    // The graph is acyclic, so nothing at or above one of input's own inputs depends on input: a
    // node inserted between an input and its output is checked without walking what feeds it.
    std::vector<const Node*> inputsOfInput;
    {
        QMutexLocker l(&input->_imp->inputsMutex);
        for (std::size_t i = 0; i < input->_imp->inputs.size(); ++i) {
            NodePtr in = input->_imp->inputs[i].lock();
            if (in) {
                inputsOfInput.push_back(in.get());
            }
        }
    }
    auto feedsInput = [&inputsOfInput](const Node* node) {
        return std::find(inputsOfInput.begin(), inputsOfInput.end(), node) != inputsOfInput.end();
    };
    if (feedsInput(this)) {
        return;
    }

    // A node's hash folds those of the nodes whose metadata its hashed knobs read, as it does its
    // inputs', so a cycle through them would never let the hashes settle. These are the edges
    // hashDependsOn() follows.
    std::unordered_set<const Node*> visited;
    std::vector<const Node*> stack;
    visited.insert(this);
    stack.push_back(this);
    // Published once per check: a shared counter written per node would bounce its cache line
    // between the threads checking at once.
    struct VisitCount {
        U64 visits = 0;
        ~VisitCount()
        {
            cycleCheckVisits.fetch_add(visits, std::memory_order_relaxed);
        }
    } visitCount;
    while (!stack.empty()) {
        const Node* current = stack.back();
        stack.pop_back();
        ++visitCount.visits;
        std::vector<NodePtr> dependencies;
        {
            QMutexLocker l(&current->_imp->inputsMutex);
            for (std::size_t i = 0; i < current->_imp->inputs.size(); ++i) {
                NodePtr in = current->_imp->inputs[i].lock();
                if (in) {
                    dependencies.push_back(in);
                }
            }
        }
        current->appendMetadataSources(&dependencies, NULL);
        for (std::size_t i = 0; i < dependencies.size(); ++i) {
            const Node* dependency = dependencies[i].get();
            if (dependency == input) {
                *ok = true;

                return;
            }
            if (!feedsInput(dependency) && visited.insert(dependency).second) {
                stack.push_back(dependency);
            }
        }
    }
}

U64
Node::getCycleCheckVisitCount()
{
    return cycleCheckVisits.load();
}

static Node::CanConnectInputReturnValue
checkCanConnectNoMultiRes(const Node* output,
                          const NodePtr& input)
{
    //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsMultiResolution
    //Check that the input has the same RoD that another input and that its rod is set to 0,0
    RectD rod;
    bool isProjectFormat;
    StatusEnum stat = input->getEffectInstance()->getRegionOfDefinition_public(input->getHashValue(),
                                                                               output->getApp()->getTimeLine()->currentFrame(),
                                                                               RenderScale::identity,
                                                                               ViewIdx(0),
                                                                               &rod, &isProjectFormat);

    if ( (stat == eStatusFailed) && !rod.isNull() ) {
        return Node::eCanConnectInput_givenNodeNotConnectable;
    }
    if ( (rod.x1 != 0) || (rod.y1 != 0) ) {
        return Node::eCanConnectInput_multiResNotSupported;
    }

    // Commented-out: Some Furnace plug-ins from The Foundry (e.g F_Steadiness) are not supporting multi-resolution but actually produce an output
    // with a RoD different from the input

    /*RectD outputRod;
       stat = output->getEffectInstance()->getRegionOfDefinition_public(output->getHashValue(), output->getApp()->getTimeLine()->currentFrame(), scale, ViewIdx(0), &outputRod, &isProjectFormat);
       Q_UNUSED(stat);

       if ( !outputRod.isNull() && (rod != outputRod) ) {
        return Node::eCanConnectInput_multiResNotSupported;
       }*/

    for (int i = 0; i < output->getNInputs(); ++i) {
        NodePtr inputNode = output->getInput(i);
        if (inputNode) {
            RectD inputRod;
            stat = inputNode->getEffectInstance()->getRegionOfDefinition_public(inputNode->getHashValue(),
                                                                                output->getApp()->getTimeLine()->currentFrame(),
                                                                                RenderScale::identity,
                                                                                ViewIdx(0),
                                                                                &inputRod, &isProjectFormat);
            if ( (stat == eStatusFailed) && !inputRod.isNull() ) {
                return Node::eCanConnectInput_givenNodeNotConnectable;
            }
            if (inputRod != rod) {
                return Node::eCanConnectInput_multiResNotSupported;
            }
        }
    }

    return Node::eCanConnectInput_ok;
}

bool
Node::isInputLocked(int inputNumber) const
{
    if ((inputNumber != 0) || !_imp->effect) {
        return false;
    }
    const std::string pluginID = _imp->effect->getPluginID();

    return (pluginID == PLUGINID_NATRON_LINK) || (pluginID == PLUGINID_NATRON_LOCALLINK);
}

Node::CanConnectInputReturnValue
Node::canConnectInput(const NodePtr& input,
                      int inputNumber,
                      NodePtr* conflictingNode) const
{
    ///No-one is allowed to connect to the other node
    if ( !input || !input->canOthersConnectToThisNode() ) {
        return eCanConnectInput_givenNodeNotConnectable;
    }

    ///Check for invalid index
    {
        QMutexLocker l(&_imp->inputsMutex);
        if ( (inputNumber < 0) || ( inputNumber >= (int)_imp->guiInputs.size() ) ) {
            return eCanConnectInput_indexOutOfRange;
        }
        if ( _imp->guiInputs[inputNumber].lock() ) {
            return eCanConnectInput_inputAlreadyConnected;
        }
    }

    NodeGroup* isGrp = input->isPassThroughGroup();
    if ( isGrp && !isGrp->getOutputNode(true) ) {
        return eCanConnectInput_groupHasNoOutput;
    }

    if ( getParentMultiInstance() || input->getParentMultiInstance() ) {
        return eCanConnectInput_inputAlreadyConnected;
    }

    {
        const std::string pluginID = _imp->effect->getPluginID();
        const bool isLink = (pluginID == PLUGINID_NATRON_LINK);
        if (isLink || (pluginID == PLUGINID_NATRON_LOCALLINK)) {
            if (isLink && !Anchor::isAnchor(input)) {
                return eCanConnectInput_linkRefused;
            }
            if (input->getGroup() != getGroup()) {
                return eCanConnectInput_linkRefused;
            }
        }
    }

    ///Applying this connection would create cycles in the graph
    if ( !checkIfConnectingInputIsOk( input.get() ) ) {
        return eCanConnectInput_graphCycles;
    }

    if ( _imp->effect->isInputRotoBrush(inputNumber) ) {
        qDebug() << "Debug: Attempt to connect " << input->getScriptName_mt_safe().c_str() << " to Roto brush";

        return eCanConnectInput_indexOutOfRange;
    }

    if ( !_imp->effect->supportsMultiResolution() ) {
        CanConnectInputReturnValue ret = checkCanConnectNoMultiRes(this, input);
        if (ret != eCanConnectInput_ok) {
            return ret;
        }
    }

    {
        ///Check for invalid pixel aspect ratio if the node doesn't support multiple clip PARs

        // These only warn, so they judge the frame the user is looking at; the stream warnings
        // cover the other frames.
        const double time = getApp()->getTimeLine()->currentFrame();
        const NodeMetadataConstPtr inputMetadata = input->getEffectInstance()->getMetadata(time, ViewIdx(0));
        if (inputMetadata) {
            const double inputPAR = inputMetadata->getPixelAspectRatio(-1);
            const double inputFPS = inputMetadata->getOutputFrameRate();
            InputsV inputs;
            {
                QMutexLocker l(&_imp->inputsMutex);
                inputs = _imp->guiInputs;
            }

            for (InputsV::const_iterator it = inputs.begin(); it != inputs.end(); ++it) {
                NodePtr node = it->lock();
                if (!node) {
                    continue;
                }
                const NodeMetadataConstPtr nodeMetadata = node->getEffectInstance()->getMetadata(time, ViewIdx(0));
                if (!nodeMetadata) {
                    continue;
                }
                if ( !_imp->effect->supportsMultipleClipPARs() ) {
                    if (nodeMetadata->getPixelAspectRatio(-1) != inputPAR) {
                        return eCanConnectInput_differentPars;
                    }
                }

                if (std::abs(nodeMetadata->getOutputFrameRate() - inputFPS) > 0.01) {
                    return eCanConnectInput_differentFPS;
                }
            }
        }
    }

    // Not while loading: kinds resolve structurally through the graph, so mid-restore the answer
    // depends on how much of the tree is connected yet. Project::reportDataKindConflicts() is the
    // backstop that judges the whole restored tree at once.
    if (!getApp()->getProject()->isLoadingProject()) {
        CanConnectInputReturnValue kindRet = checkDataKindCompatibility(input, inputNumber, conflictingNode);
        if (kindRet != eCanConnectInput_ok) {
            return kindRet;
        }
    }

    // Unlike kinds, this judges the two nodes alone, so it holds while loading too.
    if (NetworkPorts::checkInputConnection(input, *this, inputNumber) != NetworkPorts::eConnectionOk) {
        return eCanConnectInput_incompatiblePorts;
    }

    if (refusesInputNode(input, inputNumber)) {
        return eCanConnectInput_refusedNode;
    }

    return eCanConnectInput_ok;
} // Node::canConnectInput

bool
Node::refusesInputNode(const NodePtr& input,
                       int inputNumber,
                       std::string* reason) const
{
    // Not getInput(): it would follow an Input of a builder out to what feeds the builder.
    NodePtr source = input;
    while (source && (source->getPluginID() == PLUGINID_NATRON_DOT)) {
        source = source->getRealInput(0);
    }
    // A placeholder for a missing plug-in cannot say what that plug-in was, and its saved edges
    // must load and save back unchanged.
    if (!source || (source->getPluginID() == PLUGINID_NATRON_MISSING_PLUGIN)) {
        return false;
    }

    return _imp->effect->refusesInputNode(inputNumber, *source, reason);
}

bool
Node::connectInput(const NodePtr & input,
                   int inputNumber)
{
    assert(_imp->inputsInitialized);
    assert(input);

    ///Check for cycles: they are forbidden in the graph
    if ( !checkIfConnectingInputIsOk( input.get() ) ) {
        return false;
    }
    if ( _imp->effect->isInputRotoBrush(inputNumber) ) {
        qDebug() << "Debug: Attempt to connect " << input->getScriptName_mt_safe().c_str() << " to Roto brush";

        return false;
    }

    ///For effects that do not support multi-resolution, make sure the input effect is correct
    ///otherwise the rendering might crash
    if ( !_imp->effect->supportsMultiResolution() && !getApp()->getProject()->isLoadingProject() ) {
        CanConnectInputReturnValue ret = checkCanConnectNoMultiRes(this, input);
        if (ret != eCanConnectInput_ok) {
            return false;
        }
    }

    if (IsolatedJob::refusesEdit(_imp->effect.get(), "the inputs")) {
        return false;
    }
    DownstreamViewersOfEdit downstreamViewers;
    if (abortViewerRendersForInputEdit(&downstreamViewers.viewers)) {
        downstreamViewers.node = this;
    }
    DownstreamViewersOfEditScope downstreamViewersScope(&downstreamViewers);

    bool useGuiInputs;
    {
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&useGuiInputs);
        ///Check for invalid index
        QMutexLocker l(&_imp->inputsMutex);
        if ( (inputNumber < 0) ||
             ( inputNumber >= (int)_imp->inputs.size() ) ||
             ( !useGuiInputs && _imp->inputs[inputNumber].lock() ) ||
             ( useGuiInputs && _imp->guiInputs[inputNumber].lock() ) ) {
            return false;
        }

        ///Set the input
        if (!useGuiInputs) {
            _imp->inputs[inputNumber] = input;
            _imp->guiInputs[inputNumber] = input;
        } else {
            _imp->guiInputs[inputNumber] = input;
            _imp->actionsQueued = true;
        }
        // Marked before a render can start: one starting once the lock is released must not find
        // the new inputs under the old hash, and onInputChanged() below must read the new hash.
        markHashDirty();
    }
    input->connectOutput(useGuiInputs, shared_from_this());
    stampDownstreamViewersOfEdit(this);

    {
        std::set<std::string> names;
        names.insert(getScriptName_mt_safe());
        names.insert(input->getScriptName_mt_safe());
        getApp()->recheckInvalidExpressionsReferencing(names);
    }

    ///Get notified when the input name has changed
    QObject::connect(input.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInputLabelChanged(QString)), Qt::UniqueConnection);

    ///Notify the GUI
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onInputChanged(this, inputNumber);
    }
    Q_EMIT inputChanged(inputNumber);
    bool mustCallEnd = false;

    if (!useGuiInputs) {
        ///Call the instance changed action with a reason clip changed
        beginInputEdition();
        mustCallEnd = true;
        onInputChanged(inputNumber);
    }

    std::string inputChangedCB = getInputChangedCallback();
    if ( !inputChangedCB.empty() ) {
        dropDownstreamViewersOfEdit(this);
        _imp->runInputChangedCallback(inputNumber, inputChangedCB);
    }

    if (mustCallEnd) {
        endInputEdition(true);
    }

    return true;
} // Node::connectInput

bool
Node::replaceInputInternal(const NodePtr& input, int inputNumber, bool queueWhileRendering)
{
    assert(_imp->inputsInitialized);
    assert(input);
    ///Check for cycles: they are forbidden in the graph
    if ( !checkIfConnectingInputIsOk( input.get() ) ) {
        return false;
    }
    if ( _imp->effect->isInputRotoBrush(inputNumber) ) {
        qDebug() << "Debug: Attempt to connect " << input->getScriptName_mt_safe().c_str() << " to Roto brush";

        return false;
    }

    ///For effects that do not support multi-resolution, make sure the input effect is correct
    ///otherwise the rendering might crash
    if ( !_imp->effect->supportsMultiResolution() ) {
        CanConnectInputReturnValue ret = checkCanConnectNoMultiRes(this, input);
        if (ret != eCanConnectInput_ok) {
            return false;
        }
    }

    {
        ///Check for invalid index
        QMutexLocker l(&_imp->inputsMutex);
        if ( (inputNumber < 0) || ( inputNumber > (int)_imp->inputs.size() ) ) {
            return false;
        }
    }

    NodePtr detachedInput;
    NodePtr curIn;
    bool useGuiInputs;
    {
        bool rendering;
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&rendering);
        useGuiInputs = queueWhileRendering && rendering;
        QMutexLocker l(&_imp->inputsMutex);
        if (inputNumber >= (int)_imp->inputs.size()) {
            return false;
        }
        ///Set the input

        if (!useGuiInputs) {
            curIn = _imp->inputs[inputNumber].lock();
            if (curIn && (curIn != input)) {
                detachedInput = curIn;
            }
            _imp->inputs[inputNumber] = input;
            _imp->guiInputs[inputNumber] = input;
        } else {
            curIn = _imp->guiInputs[inputNumber].lock();
            _imp->guiInputs[inputNumber] = input;
            _imp->actionsQueued = true;
        }
        // Under the render-start lock, as in connectInput().
        markHashDirty();
    }
    if (curIn) {
        if (!feedsAnyInput(_imp->guiInputs, curIn.get())) {
            QObject::disconnect(curIn.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInputLabelChanged(QString)));
        }
        curIn->disconnectOutput(useGuiInputs, this);
    }
    input->connectOutput(useGuiInputs, shared_from_this());
    stampDownstreamViewersOfEdit(this);

    ///Get notified when the input name has changed
    QObject::connect(input.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInputLabelChanged(QString)), Qt::UniqueConnection);

    ///Notify the GUI
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onInputChanged(this, inputNumber);
    }
    Q_EMIT inputChanged(inputNumber);
    bool mustCallEnd = false;
    if (!useGuiInputs) {
        beginInputEdition();
        mustCallEnd = true;
        ///Call the instance changed action with a reason clip changed
        onInputChanged(inputNumber);
        invalidateDetachedInputDataKind(detachedInput);
    }

    std::string inputChangedCB = getInputChangedCallback();
    if ( !inputChangedCB.empty() ) {
        dropDownstreamViewersOfEdit(this);
        _imp->runInputChangedCallback(inputNumber, inputChangedCB);
    }

    if (mustCallEnd) {
        endInputEdition(true);
    }

    return true;
}

bool
Node::replaceInput(const NodePtr& input,
                   int inputNumber)
{

    if (IsolatedJob::refusesEdit(_imp->effect.get(), "the inputs")) {
        return false;
    }
    DownstreamViewersOfEdit downstreamViewers;
    if (abortViewerRendersForInputEdit(&downstreamViewers.viewers)) {
        downstreamViewers.node = this;
    }
    DownstreamViewersOfEditScope downstreamViewersScope(&downstreamViewers);

    return replaceInputInternal(input, inputNumber, true);
} // Node::replaceInput

void
Node::switchInput0And1()
{
    assert(_imp->inputsInitialized);
    int maxInputs = getNInputs();
    if (maxInputs < 2) {
        return;
    }
    ///get the first input number to switch
    int inputAIndex = -1;
    for (int i = 0; i < maxInputs; ++i) {
        if ( !_imp->effect->isInputMask(i) ) {
            inputAIndex = i;
            break;
        }
    }

    ///There's only a mask ??
    if (inputAIndex == -1) {
        return;
    }

    ///get the second input number to switch
    int inputBIndex = -1;
    int firstMaskInput = -1;
    for (int j = 0; j < maxInputs; ++j) {
        if (j == inputAIndex) {
            continue;
        }
        if ( !_imp->effect->isInputMask(j) ) {
            inputBIndex = j;
            break;
        } else {
            firstMaskInput = j;
        }
    }
    if (inputBIndex == -1) {
        ///if there's a mask use it as input B for the switch
        if (firstMaskInput != -1) {
            inputBIndex = firstMaskInput;
        }
    }

    if (IsolatedJob::refusesEdit(_imp->effect.get(), "the inputs")) {
        return;
    }
    _imp->effect->abortViewerRendersForEdit();

    bool useGuiInputs;
    {
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&useGuiInputs);
        QMutexLocker l(&_imp->inputsMutex);
        assert( inputAIndex < (int)_imp->inputs.size() && inputBIndex < (int)_imp->inputs.size() );
        NodePtr input0;

        if (!useGuiInputs) {
            input0 = _imp->inputs[inputAIndex].lock();
            _imp->inputs[inputAIndex] = _imp->inputs[inputBIndex];
            _imp->inputs[inputBIndex] = input0;
            _imp->guiInputs[inputAIndex] = _imp->inputs[inputAIndex];
            _imp->guiInputs[inputBIndex] = _imp->inputs[inputBIndex];
        } else {
            input0 = _imp->guiInputs[inputAIndex].lock();
            _imp->guiInputs[inputAIndex] = _imp->guiInputs[inputBIndex];
            _imp->guiInputs[inputBIndex] = input0;
            _imp->actionsQueued = true;
        }
        // Under the render-start lock, as in connectInput().
        markHashDirty();
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onInputChanged(this, inputAIndex);
    }
    Q_EMIT inputChanged(inputAIndex);
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onInputChanged(this, inputBIndex);
    }
    Q_EMIT inputChanged(inputBIndex);
    bool mustCallEnd = false;
    if (!useGuiInputs) {
        beginInputEdition();
        mustCallEnd = true;
        onInputChanged(inputAIndex);
        onInputChanged(inputBIndex);
    }

    std::string inputChangedCB = getInputChangedCallback();
    if ( !inputChangedCB.empty() ) {
        _imp->runInputChangedCallback(inputAIndex, inputChangedCB);
        _imp->runInputChangedCallback(inputBIndex, inputChangedCB);
    }

    if (mustCallEnd) {
        endInputEdition(true);
    }
} // switchInput0And1



void
Node::onInputLabelChanged(const QString & name)
{
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->inputsInitialized);
    Node* inp = dynamic_cast<Node*>( sender() );
    assert(inp);
    if (!inp) {
        // coverity[dead_error_line]
        return;
    }
    /// No need to lock, inputs is only written to by the mainthread
    for (U32 i = 0; i < _imp->guiInputs.size(); ++i) {
        if (_imp->guiInputs[i].lock().get() == inp) {
            Q_EMIT inputLabelChanged(i, name);
        }
    }
}

void
Node::connectOutput(bool useGuiValues,
                    const NodePtr& output)
{
    assert(output);

    {
        bool queued = false;
        std::unique_lock<QMutex> renderStarts;
        if (useGuiValues) {
            renderStarts = _imp->lockOutputEditStarts(&queued);
        }
        QMutexLocker l(&_imp->outputsMutex);
        _imp->everConnectedAsInput = true;
        if (!queued) {
            _imp->outputs.push_back(output);
            _imp->guiOutputs.push_back(output);
        } else {
            _imp->guiOutputs.push_back(output);
        }
    }
    // The output's inputs have been set to this node already; only their sources have changed.
    const U64 upstreamStampGeneration = getUpstreamInputEditStampGraphGeneration();
    LoopEnd::onGraphChanged();
    output->absorbGraphChangeOfOwnSources(upstreamStampGeneration, true);
    Q_EMIT outputsChanged();
}

int
Node::disconnectInput(int inputNumber)
{
    assert(_imp->inputsInitialized);

    NodePtr inputShared;
    bool destroyed;
    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        destroyed = _imp->isBeingDestroyed;
    }
    if (!destroyed) {
        if (IsolatedJob::refusesEdit(_imp->effect.get(), "the inputs")) {
            return -1;
        }
        _imp->effect->abortViewerRendersForEdit();
    }

    bool useGuiValues;
    {
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&useGuiValues);
        QMutexLocker l(&_imp->inputsMutex);
        if ((inputNumber < 0) || (inputNumber >= (int)_imp->inputs.size()) || (!useGuiValues && !_imp->inputs[inputNumber].lock()) || (useGuiValues && !_imp->guiInputs[inputNumber].lock())) {
            return -1;
        }
        inputShared = useGuiValues ? _imp->guiInputs[inputNumber].lock() : _imp->inputs[inputNumber].lock();
        if (!useGuiValues) {
            _imp->inputs[inputNumber].reset();
            _imp->guiInputs[inputNumber].reset();
        } else {
            _imp->guiInputs[inputNumber].reset();
            _imp->actionsQueued = true;
        }
        // Under the render-start lock, as in connectInput().
        markHashDirty();
    }

    if (!feedsAnyInput(_imp->guiInputs, inputShared.get())) {
        QObject::disconnect(inputShared.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInputLabelChanged(QString)));
    }
    inputShared->disconnectOutput(useGuiValues, this);

    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        if (_imp->isBeingDestroyed) {
            return -1;
        }
    }

    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onInputChanged(this, inputNumber);
    }
    Q_EMIT inputChanged(inputNumber);
    bool mustCallEnd = false;
    if (!useGuiValues) {
        beginInputEdition();
        mustCallEnd = true;
        onInputChanged(inputNumber);
        invalidateDetachedInputDataKind(inputShared);
    }

    std::string inputChangedCB = getInputChangedCallback();
    if ( !inputChangedCB.empty() ) {
        dropDownstreamViewersOfEdit(this);
        _imp->runInputChangedCallback(inputNumber, inputChangedCB);
    }
    if (mustCallEnd) {
        endInputEdition(true);
    }

    return inputNumber;
} // Node::disconnectInput

int
Node::disconnectInputInternal(Node* input, bool queueWhileRendering)
{
    assert(_imp->inputsInitialized);
    assert(input);
    if (!input) {
        throw std::logic_error(__func__);
    }
    int found = -1;
    NodePtr inputShared;
    bool useGuiValues;
    {
        bool rendering;
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&rendering);
        useGuiValues = queueWhileRendering && rendering;
        QMutexLocker l(&_imp->inputsMutex);
        if (!useGuiValues) {
            for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
                NodePtr curInput = _imp->inputs[i].lock();
                if (curInput.get() == input) {
                    inputShared = curInput;
                    found = (int)i;
                    break;
                }
            }
        } else {
            for (std::size_t i = 0; i < _imp->guiInputs.size(); ++i) {
                NodePtr curInput = _imp->guiInputs[i].lock();
                if (curInput.get() == input) {
                    inputShared = curInput;
                    found = (int)i;
                    break;
                }
            }
        }
        if (found != -1) {
            if (!useGuiValues) {
                _imp->inputs[found].reset();
                _imp->guiInputs[found].reset();
            } else {
                _imp->guiInputs[found].reset();
                _imp->actionsQueued = true;
            }
            // Under the render-start lock, as in connectInput().
            markHashDirty();
        }
    }
    if (found != -1) {
        input->disconnectOutput(useGuiValues, this);
        if (GraphEditRecorder::isActive()) {
            GraphEditRecorder::onInputChanged(this, found);
        }
        Q_EMIT inputChanged(found);
        bool mustCallEnd = false;
        if (!useGuiValues) {
            beginInputEdition();
            mustCallEnd = true;
            onInputChanged(found);
            invalidateDetachedInputDataKind(inputShared);
        }

        std::string inputChangedCB = getInputChangedCallback();
        if ( !inputChangedCB.empty() ) {
            _imp->runInputChangedCallback(found, inputChangedCB);
        }

        if (mustCallEnd) {
            endInputEdition(true);
        }

        return found;
    }

    return -1;
}

int
Node::disconnectInput(Node* input)
{
    if (IsolatedJob::refusesEdit(_imp->effect.get(), "the inputs")) {
        return -1;
    }
    _imp->effect->abortViewerRendersForEdit();
    return disconnectInputInternal(input, true);
} // Node::disconnectInput

bool
Node::dropInputsFromDeactivated(const Node* input)
{
    assert(input);
    std::vector<int> realChanged;
    std::vector<int> guiChanged;
    {
        bool rendering;
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&rendering);
        QMutexLocker l(&_imp->inputsMutex);
        for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
            if (_imp->inputs[i].lock().get() == input) {
                _imp->inputs[i].reset();
                realChanged.push_back((int)i);
            }
            if (_imp->guiInputs[i].lock().get() == input) {
                _imp->guiInputs[i].reset();
                guiChanged.push_back((int)i);
            }
        }
        if (realChanged.empty() && guiChanged.empty()) {
            return false;
        }
        // Under the render-start lock, as in connectInput().
        markHashDirty();
    }
    for (std::size_t i = 0; i < guiChanged.size(); ++i) {
        Q_EMIT inputChanged(guiChanged[i]);
    }
    if (!realChanged.empty()) {
        beginInputEdition();
        for (std::size_t i = 0; i < realChanged.size(); ++i) {
            if (std::find(guiChanged.begin(), guiChanged.end(), realChanged[i]) == guiChanged.end()) {
                Q_EMIT inputChanged(realChanged[i]);
            }
            onInputChanged(realChanged[i]);
        }
        endInputEdition(true);
    }

    return true;
} // Node::dropInputsFromDeactivated

int
Node::disconnectOutput(bool useGuiValues,
                       const Node* output)
{
    assert(output);
    int ret = -1;
    {
        bool queued = false;
        std::unique_lock<QMutex> renderStarts;
        if (useGuiValues) {
            renderStarts = _imp->lockOutputEditStarts(&queued);
        }
        QMutexLocker l(&_imp->outputsMutex);
        if (!queued) {
            int ret = 0;
            for (NodesWList::iterator it = _imp->outputs.begin(); it != _imp->outputs.end(); ++it, ++ret) {
                if (it->lock().get() == output) {
                    _imp->outputs.erase(it);
                    break;
                }
            }
        }
        int ret = 0;
        for (NodesWList::iterator it = _imp->guiOutputs.begin(); it != _imp->guiOutputs.end(); ++it, ++ret) {
            if (it->lock().get() == output) {
                _imp->guiOutputs.erase(it);
                break;
            }
        }
    }

    const U64 upstreamStampGeneration = getUpstreamInputEditStampGraphGeneration();
    LoopEnd::onGraphChanged();
    output->absorbGraphChangeOfOwnSources(upstreamStampGeneration, true);
    //Will just refresh the gui
    Q_EMIT outputsChanged();

    return ret;
}

int
Node::inputIndex(const NodePtr& n) const
{
    if (!n) {
        return -1;
    }

    ///Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->inputsInitialized);

    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->inputIndex(n);
    }

    ///No need to lock this is only called by the main-thread
    for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
        if (_imp->inputs[i].lock() == n) {
            return i;
        }
    }


    return -1;
}

const std::vector<std::string> &
Node::getInputLabels() const
{
    assert(_imp->inputsInitialized);
    ///MT-safe as it never changes.
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->inputLabels;
}


void
Node::getOutputsConnectedToThisNode(std::map<NodePtr, int>* outputs)
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    NodePtr thisSHared = shared_from_this();
    for (NodesWList::iterator it = _imp->outputs.begin(); it != _imp->outputs.end(); ++it) {
        NodePtr output = it->lock();
        if (!output) {
            continue;
        }

        int indexOfThis = output->inputIndex(thisSHared);
        assert(indexOfThis != -1);
        if (indexOfThis >= 0) {
            outputs->insert( std::make_pair(output, indexOfThis) );
        }
    }
}


const NodesWList &
Node::getOutputs() const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->outputs;
}

const NodesWList &
Node::getGuiOutputs() const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->guiOutputs;
}

void
Node::getOutputs_mt_safe(NodesWList& outputs) const
{
    QMutexLocker l(&_imp->outputsMutex);

    outputs =  _imp->outputs;
}

void
Node::getInputNames(std::map<std::string, std::string> & inputNames) const
{
    ///This is called by the serialization thread.
    ///We use the guiInputs because we want to serialize exactly how the tree was to the user

    NodePtr parent = _imp->multiInstanceParent.lock();

    if (parent) {
        parent->getInputNames(inputNames);

        return;
    }

    std::vector<NodePtr> inputs;
    {
        QMutexLocker l(&_imp->inputsMutex);
        inputs.reserve(_imp->guiInputs.size());
        for (const NodeWPtr& input : _imp->guiInputs) {
            inputs.push_back(input.lock());
        }
    }
    QMutexLocker l(&_imp->inputsLabelsMutex);
    assert(inputs.size() == _imp->inputLabels.size());
    for (std::size_t i = 0; (i < inputs.size()) && (i < _imp->inputLabels.size()); ++i) {
        // A node outside the project is not in the file, so its name could never be resolved on load.
        if (inputs[i] && inputs[i]->isPartOfProject()) {
            inputNames.insert(std::make_pair(_imp->inputLabels[i], inputs[i]->getScriptName_mt_safe()));
        }
    }
}

static const NodeSpec*
nativeNodeSpec(const EffectInstancePtr& effect)
{
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get());

    return native ? native->nodeSpec() : nullptr;
}

int
Node::getPreferredInputInternal(bool connected,
                                const std::function<bool(int)>& accepts) const
{
    int nInputs = getNInputs();

    if (nInputs == 0) {
        return -1;
    }
    const int mainInput = _imp->effect->getMainInput();
    if ((mainInput >= 0) && (mainInput < nInputs)) {
        const bool mainConnected = bool(getInput(mainInput));
        // A disabled node without its main stream outputs nothing rather than a side input.
        if (connected) {
            return mainConnected ? mainInput : -1;
        }
        if (!mainConnected) {
            return mainInput;
        }
    }
    std::vector<NodePtr> inputs(nInputs);
    std::vector<std::string> inputLabels(nInputs);
    int inputA = -1;
    int inputB = -1;
    {
        // fill input labels, and if one is called "Source", return it
        // if it's "A" or "B", keep the index.
        for (int i = 0; i < nInputs; ++i) {
            std::string inputLabel = getInputLabel(i);
            //printf("%d->%s\n", i, inputLabel.c_str());
            if (inputLabel == kOfxImageEffectSimpleSourceClipName) {
                inputs[i] = getInput(i);
                if (accepts(i) && ((connected && inputs[i]) || (!connected && !inputs[i]))) {
                    return i;
                }
            } else if (inputLabel == "A") {
                inputA = i;
            } else if (inputLabel == "B") {
                inputB = i;
            }
        }
    }
    bool useInputA = false;
    if (!connected) {
        // For the merge node, use the preference (only when not connected)
        useInputA = appPTR->getCurrentSettings()->useInputAForMergeAutoConnect();
    }

    ///Find an input named A
    int inputToFind = -1, foundOther = -1;
    if (useInputA) {
        inputToFind = inputA;
        foundOther = inputB;
    } else {
        inputToFind = inputB;
        foundOther = inputA;
    }
    if (inputToFind != -1) {
        inputs[inputToFind] = getInput(inputToFind);
        if (accepts(inputToFind) && ((connected && inputs[inputToFind]) || (!connected && !inputs[inputToFind]))) {
            return inputToFind;
        }
    }
    if (foundOther != -1) {
        inputs[foundOther] = getInput(foundOther);
        if (accepts(foundOther) && ((connected && inputs[foundOther]) || (!connected && !inputs[foundOther]))) {
            return foundOther;
        }
    }

    const NodeSpec* spec = nativeNodeSpec(_imp->effect);
    if (spec) {
        for (int i = 0; i < nInputs; ++i) {
            const InputSpec* input = spec->resolveInput(i).spec;
            if (!input || (input->role != InputRole::Source) || !accepts(i)) {
                continue;
            }
            if (!inputs[i]) {
                inputs[i] = getInput(i);
            }
            if ((connected && inputs[i]) || (!connected && !inputs[i])) {
                return i;
            }
        }
    }

    for (int i = 0; i < nInputs; ++i) {
        if (!inputs[i]) {
            inputs[i] = getInput(i);
        }
    }


    ///we return the first non-optional empty input
    int firstNonOptionalEmptyInput = -1;
    std::list<int> optionalEmptyInputs;
    std::list<int> optionalEmptyMasks;

    for (int i = 0; i < nInputs; ++i) {
        if (_imp->effect->isInputRotoBrush(i) || !accepts(i)) {
            continue;
        }
        if ( (connected && inputs[i]) || (!connected && !inputs[i]) ) {
            if ( !_imp->effect->isInputOptional(i) ) {
                if (firstNonOptionalEmptyInput == -1) {
                    firstNonOptionalEmptyInput = i;
                    break;
                }
            } else {
                if ( _imp->effect->isInputMask(i) ) {
                    optionalEmptyMasks.push_back(i);
                } else {
                    optionalEmptyInputs.push_back(i);
                }
            }
        }
    }


    ///Default to the first non optional empty input
    if (firstNonOptionalEmptyInput != -1) {
        return firstNonOptionalEmptyInput;
    }  else {
        if ( !optionalEmptyInputs.empty() ) {
            //We return the first optional empty input
            std::list<int>::iterator first = optionalEmptyInputs.begin();
            while ( first != optionalEmptyInputs.end() && _imp->effect->isInputRotoBrush(*first) ) {
                ++first;
            }
            if ( first == optionalEmptyInputs.end() ) {
                return -1;
            } else {
                return *first;
            }
        } else if ( !optionalEmptyMasks.empty() ) {
            return optionalEmptyMasks.front();
        } else {
            return -1;
        }
    }
} // Node::getPreferredInputInternal

int
Node::getPreferredInputInternal(bool connected,
                                const std::optional<DataKindEnum>& upstreamKind,
                                const std::vector<int>& excludedInputs) const
{
    const auto isFree = [&](int i) {
        return std::find(excludedInputs.begin(), excludedInputs.end(), i) == excludedInputs.end();
    };
    if (upstreamKind) {
        const DataKindEnum kind = *upstreamKind;
        const EffectInstancePtr effect = _imp->effect;
        const std::function<bool(int)> declared = [&](int i) {
            if (!isFree(i)) {
                return false;
            }
            if (kind == eDataKindPolymorphic) {
                return true;
            }
            const DataKindEnum inputKind = effect->getInputDataKind(i);

            return inputKind == kind || inputKind == eDataKindPolymorphic;
        };
        int found = getPreferredInputInternal(connected, declared);
        if (found != -1) {
            return found;
        }
        const std::function<bool(int)> viaAdapter = [&](int i) {
            return isFree(i) && inputAcceptsKindViaAdapter(i, kind);
        };
        found = getPreferredInputInternal(connected, viaAdapter);
        if (found != -1) {
            return found;
        }
    }
    if (!excludedInputs.empty()) {
        return getPreferredInputInternal(connected, std::function<bool(int)>(isFree));
    }
    static const std::function<bool(int)> any = [](int) {
        return true;
    };

    return getPreferredInputInternal(connected, any);
}

int
Node::getPreferredInput() const
{
    return getPreferredInputInternal(true, std::optional<DataKindEnum>(), std::vector<int>());
}

int
Node::getDeclaredDisabledInput() const
{
    const NodeSpec* spec = nativeNodeSpec(_imp->effect);

    return spec ? spec->disabledInput : -1;
}

bool
Node::outputsNothingWhenDisabled() const
{
    const NodeSpec* spec = nativeNodeSpec(_imp->effect);

    return spec && spec->disabledOutputsNothing;
}

int
Node::getDisabledInput() const
{
    if (outputsNothingWhenDisabled()) {
        return -1;
    }
    const int declared = getDeclaredDisabledInput();

    return (declared != -1) ? declared : getPreferredInput();
}

NodePtr
Node::getDisabledInputNode() const
{
    if (outputsNothingWhenDisabled()) {
        return NodePtr();
    }
    if (getDeclaredDisabledInput() != -1) {
        return getInput(getDisabledInput());
    }

    return getPreferredInputNode();
}

int
Node::getPreferredInputForConnection() const
{
    return getPreferredInputInternal(false, std::optional<DataKindEnum>(), std::vector<int>());
}

int
Node::getPreferredInputForConnection(const std::optional<DataKindEnum>& upstreamKind,
                                     const std::vector<int>& excludedInputs) const
{
    return getPreferredInputInternal(false, upstreamKind, excludedInputs);
}

NodePtr
Node::getPreferredInputNode() const
{
    const bool isInput = actsAsGroupInput(_imp->effect.get());
    PrecompNode* isPrecomp = dynamic_cast<PrecompNode*>( _imp->effect.get() );

    if (isInput) {
        // An Input node can be created at the top level of the project, where no group feeds it.
        NodeGroup* isGroup = dynamic_cast<NodeGroup*>(getGroup().get());
        if (!isGroup) {
            return NodePtr();
        }
        int inputNb = -1;
        std::vector<NodePtr> groupInputs;
        isGroup->getInputs(&groupInputs, false);
        for (std::size_t i = 0; i < groupInputs.size(); ++i) {
            if (groupInputs[i].get() == this) {
                inputNb = i;
                break;
            }
        }
        if (inputNb != -1) {
            NodePtr input = isGroup->getNode()->getInput(inputNb);

            return input;
        }
    } else if (isPrecomp) {
        return isPrecomp->getOutputNode();
    } else {
        int idx = getPreferredInput();
        if (idx != -1) {
            return getInput(idx);
        }
    }

    return NodePtr();
}


void
Node::beginInputEdition()
{
    assert( QThread::currentThread() == qApp->thread() );
    ++_imp->inputModifiedRecursion;
}

bool
Node::endInputEdition(bool triggerRender)
{
    bool inputsChanged = false;
    assert( QThread::currentThread() == qApp->thread() );
    if (_imp->inputModifiedRecursion > 0) {
        --_imp->inputModifiedRecursion;
    }

    if (!_imp->inputModifiedRecursion) {
        bool hasChanged = !_imp->inputsModified.empty();
        inputsChanged = hasChanged;
        _imp->inputsModified.clear();

        if (hasChanged) {
            if ( !getApp()->isCreatingNodeTree() ) {
                refreshInputRelatedDataAfterInputChange();
            }
            refreshDynamicProperties();
        }

        triggerRender = triggerRender && hasChanged;

        if (triggerRender) {
            std::list<ViewerInstance* > viewers;
            if (!getDownstreamViewersOfOwnEdit(&viewers)) {
                hasViewersConnected(&viewers);
            }
            for (std::list<ViewerInstance* >::iterator it2 = viewers.begin(); it2 != viewers.end(); ++it2) {
                (*it2)->renderCurrentFrame(true);
            }
        }
    }

    return inputsChanged;
}

void
Node::onInputChanged(int inputNb,
                     bool isInputA)
{
    const U64 upstreamStampGeneration = getUpstreamInputEditStampGraphGeneration();
    LoopEnd::onGraphChanged();
    absorbGraphChangeOfOwnSources(upstreamStampGeneration, true);
    acceptOwnGraphChangeOfEdit(this);
    // A destroy deferred until the node's renders quit can finish after its app is gone.
    AppInstancePtr app = getApp();
    if (!app || app->getProject()->isProjectClosing()) {
        return;
    }
    assert( QThread::currentThread() == qApp->thread() );

    invalidateEffectiveOutputDataKindCache();

    bool mustCallEndInputEdition = _imp->inputModifiedRecursion == 0;
    if (mustCallEndInputEdition) {
        beginInputEdition();
    }

    refreshMaskEnabledNess(inputNb);
    _imp->effect->onInputConnectionChanged(inputNb);

    InspectorNode* isInspector = dynamic_cast<InspectorNode*>(this);
    if (isInspector) {
        isInspector->refreshActiveInputs(inputNb, isInputA);
    }
    // The path from an RFVRead to the viewer may run through this connection.
    RFV::scheduleReaderRefresh(app);
    // A group's Output input is the root a Viewer Process renders, or its absence the missing banner.
    if (dynamic_cast<GroupOutput*>(_imp->effect.get())) {
        ViewerProcess::onGraphChanged(app);
    }

    bool shouldDoInputChanged = ( !getApp()->getProject()->isProjectClosing() && !getApp()->isCreatingNodeTree() ) ||
                                _imp->effect->isRotoPaintNode();

    if (shouldDoInputChanged) {
        ///When loading a group (or project) just wait until everything is setup to actually compute input
        ///related data such as clip preferences
        ///Exception for the Rotopaint node which needs to setup its own graph internally

        // Upstream frame args are installed on demand by EffectInstance::getImage if the plug-in pulls an input.
        double time = getApp()->getTimeLine()->currentFrame();
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
        const bool isRenderUserInteraction = true;
        const bool isSequentialRender = false;
        AbortableThread* isAbortable = dynamic_cast<AbortableThread*>( QThread::currentThread() );
        if (isAbortable) {
            isAbortable->setAbortInfo( isRenderUserInteraction, abortInfo, getEffectInstance() );
        }
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 isRenderUserInteraction,
                                                 isSequentialRender,
                                                 abortInfo,
                                                 shared_from_this(),
                                                 0, // texture index
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false,
                                                 false,
                                                 RenderStatsPtr(),
                                                 false);

        ///Don't do clip preferences while loading a project, they will be refreshed globally once the project is loaded.
        _imp->effect->onInputChanged(inputNb);
        _imp->inputsModified.insert(inputNb);

        // A LoopBegin wired into or out of a loop body changes what its LoopEnd shows.
        LoopEnd::refreshLoopsOf(shared_from_this());

        // If the effect has render clones, kill them as the plug-in might have changed its internal state
        _imp->effect->clearRenderInstances();

        //A knob value might have changed recursively, redraw  any overlay
        if ( !_imp->effect->isDequeueingValuesSet() &&
             ( _imp->effect->getRecursionLevel() == 0) && _imp->effect->checkIfOverlayRedrawNeeded() ) {
            _imp->effect->redrawOverlayInteract();
        }
    }

    /*
       If this is a group, also notify the output nodes of the GroupInput node inside the Group corresponding to
       the this inputNb
     */
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGroup) {
        std::vector<NodePtr> groupInputs;
        isGroup->getInputs(&groupInputs, false);
        if ( (inputNb >= 0) && ( inputNb < (int)groupInputs.size() ) && groupInputs[inputNb] ) {
            // The GroupInput's own effective kind is resolved from this (the group's) input, so its
            // cache needs to be invalidated directly: nothing upstream of it changed to trigger that
            // through its own (nonexistent) inputs.
            groupInputs[inputNb]->invalidateEffectiveOutputDataKindCache();

            std::map<NodePtr, int> inputOutputs;
            groupInputs[inputNb]->getOutputsConnectedToThisNode(&inputOutputs);
            for (std::map<NodePtr, int> ::iterator it = inputOutputs.begin(); it != inputOutputs.end(); ++it) {
                it->first->onInputChanged(it->second);
            }
        }
    }

    /*
       If this is an output node, notify the Group output nodes that their input have changed.
     */
    GroupOutput* isOutput = dynamic_cast<GroupOutput*>( _imp->effect.get() );
    if (isOutput) {
        NodeGroup* containerGroup = dynamic_cast<NodeGroup*>( isOutput->getNode()->getGroup().get() );
        if (containerGroup) {
            std::map<NodePtr, int> groupOutputs;
            containerGroup->getNode()->getOutputsConnectedToThisNode(&groupOutputs);
            for (std::map<NodePtr, int> ::iterator it = groupOutputs.begin(); it != groupOutputs.end(); ++it) {
                it->first->onInputChanged(it->second);
            }
        }
    }

    /*
     * If this node is the output of a pre-comp, notify the precomp output nodes that their input have changed
     */
    PrecompNodePtr isInPrecomp = isPartOfPrecomp();
    if ( isInPrecomp && (isInPrecomp->getOutputNode().get() == this) ) {
        std::map<NodePtr, int> inputOutputs;
        isInPrecomp->getNode()->getOutputsConnectedToThisNode(&inputOutputs);
        for (std::map<NodePtr, int> ::iterator it = inputOutputs.begin(); it != inputOutputs.end(); ++it) {
            it->first->onInputChanged(it->second);
        }
    }

    if (mustCallEndInputEdition) {
        endInputEdition(true);
    }
} // Node::onInputChanged


bool
Node::duringInputChangedAction() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->inputModifiedRecursion > 0;
}


bool
Node::hasSequentialOnlyNodeUpstream(std::string & nodeName) const
{
    ///Just take into account sequentiallity for writers
    if ( (_imp->effect->getSequentialPreference() == eSequentialPreferenceOnlySequential) && _imp->effect->isWriter() ) {
        nodeName = getScriptName_mt_safe();

        return true;
    } else {
        QMutexLocker l(&_imp->inputsMutex);

        for (InputsV::iterator it = _imp->inputs.begin(); it != _imp->inputs.end(); ++it) {
            NodePtr input = it->lock();
            if ( input && input->isActivated() && input->hasSequentialOnlyNodeUpstream(nodeName) && input->getEffectInstance()->isWriter() ) {
                nodeName = input->getScriptName_mt_safe();

                return true;
            }
        }

        return false;
    }
}

//////////////////////////////////

InspectorNode::InspectorNode(const AppInstancePtr& app,
                             const NodeCollectionPtr& group,
                             Plugin* plugin)
    : Node(app, group, plugin)
{
    for (int i = 0; i < 2; ++i) {
        _activeInputs[i] = -1;
    }
}

InspectorNode::~InspectorNode()
{
}

bool
InspectorNode::connectInput(const NodePtr& input,
                            int inputNumber)
{
    ///Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    if ( !isEffectViewer() ) {
        return connectInputBase(input, inputNumber);
    }

    ///cannot connect more than _maxInputs inputs.
    assert( inputNumber <= getNInputs() );

    assert(input);

    if ( !checkIfConnectingInputIsOk( input.get() ) ) {
        return false;
    }

    ///For effects that do not support multi-resolution, make sure the input effect is correct
    ///otherwise the rendering might crash
    if ( !getEffectInstance()->supportsMultiResolution() ) {
        CanConnectInputReturnValue ret = checkCanConnectNoMultiRes(this, input);
        if (ret != eCanConnectInput_ok) {
            return false;
        }
    }

    const std::vector<NodeWPtr>& currentInputs = getInputs();
    if ((inputNumber < (int)currentInputs.size()) && (currentInputs[inputNumber].lock() == input)) {
        return false;
    }

    if ( !Node::connectInput(input, inputNumber) ) {
        computeHash();
    }

    return true;
}

void
Node::editBeforeRenderStarts(const std::function<bool()>& edit)
{
    bool rendering;
    std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&rendering);

    // Marked outside the edit's own locks: the mark can let a hash read through, and that read
    // may take them.
    if (edit()) {
        markHashDirty();
    }
}

int
InspectorNode::sideForActiveInput(bool isASide) const
{
    int activeA = -1;
    int activeB = -1;
    getActiveInputs(activeA, activeB);

    return (isASide || (activeA == -1)) ? 0 : 1;
}

bool
InspectorNode::canShowActiveInput(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < getNInputs()) && getInput(inputNb);
}

void
InspectorNode::setActiveInputAndRefresh(int inputNb,
                                        bool isASide)
{
    assert( QThread::currentThread() == qApp->thread() );

    if (!canShowActiveInput(inputNb)) {
        return;
    }

    // Picking an input shows it live, so the side it goes to stops showing a catalogue snapshot.
    if (ViewerInstance* viewer = isEffectViewer()) {
        const int side = sideForActiveInput(isASide);
        if (!viewer->getSideSnapshot(side).empty()) {
            viewer->setSideSnapshot(side, std::string());
        }
    }

    // refreshActiveInputs() marks the hash, so the rest of onInputChanged() reads the new one.
    Q_EMIT inputChanged(inputNb);
    onInputChanged(inputNb, isASide);

    runInputChangedCallback(inputNb);


    if ( isOutputNode() ) {
        OutputEffectInstance* oei = dynamic_cast<OutputEffectInstance*>( getEffectInstance().get() );
        assert(oei);
        if (oei) {
            oei->renderCurrentFrame(true);
        }
    }
}

void
InspectorNode::refreshActiveInputs(int inputNbChanged,
                                   bool isASide)
{
    assert( QThread::currentThread() == qApp->thread() );
    NodePtr inputNode = getRealInput(inputNbChanged);
    // The viewer's content hash folds the active inputs: a render starting once they changed must
    // find the hash marked, and so must the rest of onInputChanged().
    bool bSideSet = false;
    editBeforeRenderStarts([&]() {
        QMutexLocker l(&_activeInputsMutex);
        const int before[2] = { _activeInputs[0], _activeInputs[1] };
        if (!inputNode) {
            ///check if the input was one of the active ones if so set to -1
            if (_activeInputs[0] == inputNbChanged) {
                _activeInputs[0] = -1;
            } else if (_activeInputs[1] == inputNbChanged) {
                _activeInputs[1] = -1;
            }
        } else {
            if ( !isASide && (_activeInputs[0] != -1) ) {
                bSideSet = true;
                _activeInputs[1] = inputNbChanged;
            } else {
                _activeInputs[0] = inputNbChanged;
                if (_activeInputs[1] == -1) {
                    _activeInputs[1] = inputNbChanged;
                }
            }
        }
        return (before[0] != _activeInputs[0]) || (before[1] != _activeInputs[1]);
    });
    if (bSideSet) {
        ViewerInstance* isViewer = isEffectViewer();
        OpenGLViewerI* viewerUI = isViewer ? isViewer->getUiContext() : 0;
        if (viewerUI && (viewerUI->getCompositingOperator() == eViewerCompositingOperatorNone)) {
            viewerUI->setCompositingOperator(eViewerCompositingOperatorWipeUnder);
        }
    }
    Q_EMIT activeInputsChanged();
    Q_EMIT refreshOptionalState();
}

// Inputs in excludedInputs count as connected.
static int
inspectorPreferredInput(const InspectorNode& node,
                        bool connected,
                        const std::vector<int>& excludedInputs)
{
    const auto taken = [&](int i) {
        return node.getInput(i) || (std::find(excludedInputs.begin(), excludedInputs.end(), i) != excludedInputs.end());
    };
    bool useInputA = false;
    if (!connected) {
        // For the merge node, use the preference (only when not connected)
        useInputA = appPTR->getCurrentSettings()->useInputAForMergeAutoConnect();
    }

    ///Find an input named A
    std::string inputNameToFind, otherName;

    if (useInputA) {
        inputNameToFind = "A";
        otherName = "B";
    } else {
        inputNameToFind = "B";
        otherName = "A";
    }
    int foundOther = -1;
    int maxinputs = node.getNInputs();
    for (int i = 0; i < maxinputs; ++i) {
        std::string inputLabel = node.getInputLabel(i);
        if (inputLabel == inputNameToFind) {
            const bool inp = taken(i);
            if ( (connected && inp) || (!connected && !inp) ) {
                return i;
            }
        } else if (inputLabel == otherName) {
            foundOther = i;
        }
    }
    if (foundOther != -1) {
        const bool inp = taken(foundOther);
        if ( (connected && inp) || (!connected && !inp) ) {
            return foundOther;
        }
    }

    int maxInputs = node.getNInputs();
    for (int i = 0; i < maxInputs; ++i) {
        const bool inp = taken(i);
        if ( (!inp && !connected) || (inp && connected) ) {
            return i;
        }
    }

    return -1;
}

int
InspectorNode::getPreferredInputInternal(bool connected) const
{
    return inspectorPreferredInput(*this, connected, std::vector<int>());
}

int
InspectorNode::getPreferredInput() const
{
    return getPreferredInputInternal(true);
}

int
InspectorNode::getPreferredInputForConnection() const
{
    return getPreferredInputInternal(false);
}

int
InspectorNode::getPreferredInputForConnection(const std::optional<DataKindEnum>& /*upstreamKind*/,
                                              const std::vector<int>& excludedInputs) const
{
    return inspectorPreferredInput(*this, false, excludedInputs);
}

void
InspectorNode::getActiveInputs(int & a,
                               int &b) const
{
    QMutexLocker l(&_activeInputsMutex);

    a = _activeInputs[0];
    b = _activeInputs[1];
}

void
InspectorNode::setInputA(int inputNb)
{
    assert( QThread::currentThread() == qApp->thread() );
    editBeforeRenderStarts([&]() {
        QMutexLocker l(&_activeInputsMutex);
        const bool changed = _activeInputs[0] != inputNb;
        _activeInputs[0] = inputNb;

        return changed;
    });
    Q_EMIT refreshOptionalState();
    RFV::scheduleReaderRefresh(getApp());
}

void
InspectorNode::setInputB(int inputNb)
{
    assert( QThread::currentThread() == qApp->thread() );
    editBeforeRenderStarts([&]() {
        QMutexLocker l(&_activeInputsMutex);
        const bool changed = _activeInputs[1] != inputNb;
        _activeInputs[1] = inputNb;

        return changed;
    });
    Q_EMIT refreshOptionalState();
    RFV::scheduleReaderRefresh(getApp());
}

RenderContextReadSet
EffectInstance::getExtraContextReads() const
{
    return RenderContextReadSet();
}

RenderContextReadSet
Node::getExtraContextReads() const
{
    const EffectInstancePtr effect = _imp->effectForWorker();

    return effect ? effect->getExtraContextReads() : RenderContextReadSet();
}

RenderContextReadSet
EffectInstance::getOverriddenContextVariables(int /*inputNb*/) const
{
    return RenderContextReadSet();
}

bool
EffectInstance::getInputContextForKey(int /*inputNb*/,
                                      const RenderContextPtr& /*base*/,
                                      RenderContextPtr* /*out*/) const
{
    return false;
}

void
Node::getContextReadSuccessors(std::vector<NodePtr>* successors,
                               std::vector<RenderContextReadSet>* overridden) const
{
    // Settings workers walk a graph that a project reset may be tearing down, which takes the
    // effect away mid-walk.
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    for (U32 i = 0, n = getInputSlotCount(); i < n; ++i) {
        NodePtr input = getInput(i);
        if (input && (input.get() != this)) {
            successors->push_back(std::move(input));
            overridden->push_back(effect->getOverriddenContextVariables((int)i));
        }
    }
    std::set<NodePtr> dependencies;
    effect->getAllExpressionDependenciesRecursive(dependencies);
    for (const NodePtr& dependency : dependencies) {
        if (dependency && (dependency.get() != this)) {
            successors->push_back(dependency);
            overridden->push_back(RenderContextReadSet());
        }
    }
    effect->appendExtraContextReadSuccessors(successors, overridden);
}

namespace {

/**
 * @brief Merges into reads what a successor reads, less the variables the edge to it overrides.
 **/
void
mergeSuccessorReads(RenderContextReadSet* reads,
                    const RenderContextReadSet& successorReads,
                    const RenderContextReadSet& overridden)
{
    if (overridden.empty() || overridden.readsAll() || successorReads.readsAll()) {
        reads->merge(successorReads);

        return;
    }
    for (const RenderContextName& name : successorReads.names()) {
        if (!overridden.contains(name)) {
            reads->add(name);
        }
    }
}
} // anonymous namespace

void
Node::appendOwnContextReads(RenderContextReadSet* reads) const
{
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    const KnobsVec knobs = effect->getKnobs_mt_safe();
    for (const KnobIPtr& knob : knobs) {
        if (knob && knob->hasContextReadSources()) {
            reads->merge(knob->getContextReadSet());
        }
    }
    reads->merge(getExtraContextReads());
}

RenderContextReadSetConstPtr
Node::getMemoizedContextReads(U64 generation) const
{
    std::shared_lock<std::shared_mutex> l(_imp->contextReadsMutex);

    if (_imp->contextReadsGeneration != generation) {
        return RenderContextReadSetConstPtr();
    }

    return _imp->contextReads;
}

void
Node::setMemoizedContextReads(U64 generation,
                              const RenderContextReadSetConstPtr& reads) const
{
    std::lock_guard<std::shared_mutex> l(_imp->contextReadsMutex);

    _imp->contextReadsGeneration = generation;
    _imp->contextReads = reads;
}

RenderContextReadSetConstPtr
Node::getUpstreamContextReadSet() const
{
    // Read before anything the walk looks at, so that a change landing during the walk leaves
    // the memos it stores stale.
    const U64 generation = getRenderContextReadsGeneration();
    {
        RenderContextReadSetConstPtr memo = getMemoizedContextReads(generation);
        if (memo) {
            return memo;
        }
    }

    static const RenderContextReadSetConstPtr emptyReads = std::make_shared<const RenderContextReadSet>();

    // Tarjan's strongly connected components, iteratively so that a deep graph cannot overflow
    // the stack. Expressions and Feedback Loop Begins can make the graph cyclic. An edge of a cycle
    // can override variables, as the LoopEnd of a loop nested in a Feedback body does, so the nodes
    // of a cycle read different sets: each component is solved to its least fixed point. Every
    // node walked gets its memo, so asking each node of a graph in turn walks the graph once.
    struct Visit {
        const Node* node;
        NodePtr hold;
        std::vector<NodePtr> successors;
        std::vector<RenderContextReadSet> overridden;
        std::size_t next;
        std::size_t index;
        std::size_t lowlink;
        bool onStack;
        RenderContextReadSet reads;
        RenderContextReadSetConstPtr closure;
    };
    std::vector<Visit> visits;
    std::unordered_map<const Node*, std::size_t> visitOf;
    std::vector<std::size_t> callStack;
    std::vector<std::size_t> componentStack;

    auto open = [&](const Node* node,
                    const NodePtr& hold) {
        const std::size_t v = visits.size();
        visits.emplace_back();
        Visit& visit = visits.back();
        visit.node = node;
        visit.hold = hold;
        visit.next = 0;
        visit.index = v;
        visit.lowlink = v;
        visit.onStack = true;
        node->appendOwnContextReads(&visit.reads);
        node->getContextReadSuccessors(&visit.successors, &visit.overridden);
        visitOf[node] = v;
        callStack.push_back(v);
        componentStack.push_back(v);
    };

    open(this, NodePtr());
    while (!callStack.empty()) {
        const std::size_t v = callStack.back();
        if (visits[v].next < visits[v].successors.size()) {
            const std::size_t edge = visits[v].next++;
            const NodePtr w = visits[v].successors[edge];
            std::unordered_map<const Node*, std::size_t>::const_iterator found = visitOf.find(w.get());
            if (found == visitOf.end()) {
                RenderContextReadSetConstPtr memo = w->getMemoizedContextReads(generation);
                if (memo) {
                    mergeSuccessorReads(&visits[v].reads, *memo, visits[v].overridden[edge]);
                } else {
                    open(w.get(), w);
                }
            } else if (visits[found->second].onStack) {
                visits[v].lowlink = std::min(visits[v].lowlink, visits[found->second].index);
            } else {
                mergeSuccessorReads(&visits[v].reads, *visits[found->second].closure, visits[v].overridden[edge]);
            }
            continue;
        }

        callStack.pop_back();
        if (visits[v].lowlink == visits[v].index) {
            std::size_t first = componentStack.size();
            do {
                --first;
            } while (componentStack[first] != v);
            // Each member's reads hold what leaves the component so far. Reads flow against the
            // edges and discovery order follows them, so walking it backwards takes few passes.
            bool changed = (componentStack.size() - first) > 1;
            while (changed) {
                changed = false;
                for (std::size_t i = componentStack.size(); i-- > first;) {
                    Visit& member = visits[componentStack[i]];
                    for (std::size_t edge = 0; edge < member.successors.size(); ++edge) {
                        std::unordered_map<const Node*, std::size_t>::const_iterator found = visitOf.find(member.successors[edge].get());
                        if ((found == visitOf.end()) || !visits[found->second].onStack || (found->second == componentStack[i])) {
                            continue;
                        }
                        const bool readAll = member.reads.readsAll();
                        const std::size_t nNames = member.reads.names().size();
                        mergeSuccessorReads(&member.reads, visits[found->second].reads, member.overridden[edge]);
                        changed = changed || (member.reads.readsAll() != readAll) || (member.reads.names().size() != nNames);
                    }
                }
            }
            RenderContextReadSetConstPtr closure;
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                Visit& member = visits[componentStack[i]];
                if (!closure || (*closure != member.reads)) {
                    closure = member.reads.empty() ? emptyReads : std::make_shared<const RenderContextReadSet>(member.reads);
                }
                member.closure = closure;
                member.node->setMemoizedContextReads(generation, closure);
            }
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                Visit& member = visits[componentStack[i]];
                member.onStack = false;
                member.reads = RenderContextReadSet();
            }
            componentStack.resize(first);
        }
        if (!callStack.empty()) {
            Visit& parent = visits[callStack.back()];
            parent.lowlink = std::min(parent.lowlink, visits[v].lowlink);
            if (!visits[v].onStack) {
                mergeSuccessorReads(&parent.reads, *visits[v].closure, parent.overridden[parent.next - 1]);
            }
        }
    }

    return visits[0].closure;
} // Node::getUpstreamContextReadSet

std::shared_ptr<const std::vector<KnobFileWPtr>>
Node::getUpstreamPathVariableFiles() const
{
    typedef std::shared_ptr<const std::vector<KnobFileWPtr>> FilesPtr;
    const U64 generation = getRenderContextReadsGeneration();
    const auto memoOf = [generation](const Node* node) {
        std::lock_guard<std::mutex> l(node->_imp->pathVariableFilesMutex);

        return (node->_imp->pathVariableFilesGeneration == generation) ? node->_imp->pathVariableFiles : FilesPtr();
    };
    if (FilesPtr memo = memoOf(this)) {
        return memo;
    }

    static const FilesPtr noFiles = std::make_shared<const std::vector<KnobFileWPtr>>();

    // Tarjan's strongly connected components, iteratively, as getUpstreamContextReadSet() walks:
    // every node walked gets its memo, so asking each node of a graph in turn walks it once. The
    // members of a cycle see the same files. A node with no file of its own below one input shares
    // that input's list, so a deep chain holds one list rather than one per node.
    struct Visit {
        const Node* node;
        NodePtr hold;
        std::vector<NodePtr> successors;
        std::size_t next;
        std::size_t index;
        std::size_t lowlink;
        bool onStack;
        std::vector<KnobFilePtr> own;
        std::vector<FilesPtr> below;
        FilesPtr closure;
    };
    std::vector<Visit> visits;
    std::unordered_map<const Node*, std::size_t> visitOf;
    std::vector<std::size_t> callStack;
    std::vector<std::size_t> componentStack;

    auto open = [&](const Node* node,
                    const NodePtr& hold) {
        const std::size_t v = visits.size();
        visits.emplace_back();
        Visit& visit = visits.back();
        visit.node = node;
        visit.hold = hold;
        visit.next = 0;
        visit.index = v;
        visit.lowlink = v;
        visit.onStack = true;
        if (const EffectInstancePtr effect = node->_imp->effectForWorker()) {
            for (const KnobIPtr& knob : effect->getKnobs_mt_safe()) {
                const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(knob);
                if (file && file->spellsPathVariables()) {
                    visit.own.push_back(file);
                }
            }
        }
        std::vector<RenderContextReadSet> overridden;
        node->getContextReadSuccessors(&visit.successors, &overridden);
        visitOf[node] = v;
        callStack.push_back(v);
        componentStack.push_back(v);
    };
    const auto addBelow = [](Visit* visit,
                             const FilesPtr& files) {
        if (files && !files->empty()) {
            visit->below.push_back(files);
        }
    };

    open(this, NodePtr());
    while (!callStack.empty()) {
        const std::size_t v = callStack.back();
        if (visits[v].next < visits[v].successors.size()) {
            const NodePtr w = visits[v].successors[visits[v].next++];
            if (!w) {
                continue;
            }
            std::unordered_map<const Node*, std::size_t>::const_iterator found = visitOf.find(w.get());
            if (found == visitOf.end()) {
                if (FilesPtr memo = memoOf(w.get())) {
                    addBelow(&visits[v], memo);
                } else {
                    open(w.get(), w);
                }
            } else if (visits[found->second].onStack) {
                visits[v].lowlink = std::min(visits[v].lowlink, visits[found->second].index);
            } else {
                addBelow(&visits[v], visits[found->second].closure);
            }
            continue;
        }

        callStack.pop_back();
        if (visits[v].lowlink == visits[v].index) {
            std::size_t first = componentStack.size();
            do {
                --first;
            } while (componentStack[first] != v);
            std::size_t nOwn = 0;
            std::vector<FilesPtr> below;
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                const Visit& member = visits[componentStack[i]];
                nOwn += member.own.size();
                for (const FilesPtr& files : member.below) {
                    if (std::find(below.begin(), below.end(), files) == below.end()) {
                        below.push_back(files);
                    }
                }
            }
            FilesPtr closure;
            if ((nOwn == 0) && below.empty()) {
                closure = noFiles;
            } else if ((nOwn == 0) && (below.size() == 1)) {
                closure = below.front();
            } else {
                std::vector<KnobFileWPtr> files;
                std::unordered_set<const KnobFile*> seen;
                const auto add = [&files, &seen](const KnobFilePtr& file) {
                    if (file && seen.insert(file.get()).second) {
                        files.push_back(file);
                    }
                };
                for (std::size_t i = first; i < componentStack.size(); ++i) {
                    for (const KnobFilePtr& file : visits[componentStack[i]].own) {
                        add(file);
                    }
                }
                for (const FilesPtr& list : below) {
                    for (const KnobFileWPtr& file : *list) {
                        add(file.lock());
                    }
                }
                closure = std::make_shared<const std::vector<KnobFileWPtr>>(std::move(files));
            }
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                Visit& member = visits[componentStack[i]];
                member.closure = closure;
                member.onStack = false;
                member.below.clear();
                std::lock_guard<std::mutex> l(member.node->_imp->pathVariableFilesMutex);
                member.node->_imp->pathVariableFilesGeneration = generation;
                member.node->_imp->pathVariableFiles = closure;
            }
            componentStack.resize(first);
        }
        if (!callStack.empty()) {
            Visit& parent = visits[callStack.back()];
            parent.lowlink = std::min(parent.lowlink, visits[v].lowlink);
            if (!visits[v].onStack) {
                addBelow(&parent, visits[v].closure);
            }
        }
    }

    return visits[0].closure;
} // Node::getUpstreamPathVariableFiles

namespace {

// The nodes whose getUpstreamKeyOverlays() walk runs on this thread, which a cycle through an
// expression would otherwise enter again.
thread_local std::vector<const Node*> keyOverlayWalks;

/**
 * @brief Whether effect keys by the context it gives input inputNb: it sets a project variable
 * there that the input reads and a path upstream of the input spells a project variable, or the
 * input is itself keyed by such contexts farther up, which this one may change.
 **/
bool
keysByInputContext(const EffectInstance& effect,
                   int inputNb,
                   const NodePtr& input,
                   const Project* project)
{
    if (!input || !project) {
        return false;
    }
    if ((std::find(keyOverlayWalks.begin(), keyOverlayWalks.end(), input.get()) == keyOverlayWalks.end()) && !input->getUpstreamKeyOverlays()->empty()) {
        return true;
    }
    const RenderContextReadSetConstPtr reads = input->getUpstreamContextReadSet();
    if (!reads || reads->empty()) {
        return false;
    }
    // Held by name: names() refers into the set, which a temporary would take away before the loop.
    const RenderContextReadSet overridden = effect.getOverriddenContextVariables(inputNb);
    bool setsRead = false;
    for (const RenderContextName& name : overridden.names()) {
        if (name.ns.empty() && (reads->readsAll() || reads->contains(name)) && RFV::findDeclaredVariable(project, name.name)) {
            setsRead = true;
            break;
        }
    }

    return setsRead && !input->getUpstreamPathVariableFiles()->empty();
}
} // anonymous namespace

Node::KeyOverlaysPtr
Node::getUpstreamKeyOverlays() const
{
    const U64 generation = getRenderContextReadsGeneration();
    const auto memoOf = [generation](const Node* node) {
        std::lock_guard<std::mutex> l(node->_imp->keyOverlaysMutex);

        return (node->_imp->keyOverlaysGeneration == generation) ? node->_imp->keyOverlays : KeyOverlaysPtr();
    };
    if (KeyOverlaysPtr memo = memoOf(this)) {
        return memo;
    }

    static const KeyOverlaysPtr noOverlays = std::make_shared<const std::vector<KeyOverlay>>();

    struct WalkScope {
        explicit WalkScope(const Node* node)
        {
            keyOverlayWalks.push_back(node);
        }

        ~WalkScope()
        {
            keyOverlayWalks.pop_back();
        }
    };
    const WalkScope walking(this);
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    // Tarjan's strongly connected components, iteratively, as getUpstreamPathVariableFiles() walks,
    // and with the same sharing of lists along a chain.
    struct Visit {
        const Node* node;
        NodePtr hold;
        std::vector<NodePtr> successors;
        std::size_t next;
        std::size_t index;
        std::size_t lowlink;
        bool onStack;
        std::vector<KeyOverlay> own;
        std::vector<KeyOverlaysPtr> below;
        KeyOverlaysPtr closure;
    };
    std::vector<Visit> visits;
    std::unordered_map<const Node*, std::size_t> visitOf;
    std::vector<std::size_t> callStack;
    std::vector<std::size_t> componentStack;

    auto open = [&](const Node* node,
                    const NodePtr& hold) {
        const std::size_t v = visits.size();
        visits.emplace_back();
        Visit& visit = visits.back();
        visit.node = node;
        visit.hold = hold;
        visit.next = 0;
        visit.index = v;
        visit.lowlink = v;
        visit.onStack = true;
        std::vector<NodePtr> successors;
        std::vector<RenderContextReadSet> overridden;
        node->getContextReadSuccessors(&successors, &overridden);
        std::set<const Node*> keyed;
        if (const EffectInstancePtr effect = node->_imp->effectForWorker()) {
            for (U32 i = 0, n = node->getInputSlotCount(); i < n; ++i) {
                const NodePtr input = node->getInput(i);
                if (!input || (input.get() == node) || !effect->getInputContextForKey((int)i, RenderContextPtr(), nullptr)) {
                    continue;
                }
                // What lies beyond is keyed by the input's own key under the context given.
                keyed.insert(input.get());
                const std::shared_ptr<const Node> self = node->weak_from_this().lock();
                if (self && keysByInputContext(*effect, (int)i, input, project.get())) {
                    KeyOverlay overlay;
                    overlay.node = std::const_pointer_cast<Node>(self);
                    overlay.inputNb = (int)i;
                    visit.own.push_back(overlay);
                }
            }
        }
        for (NodePtr& successor : successors) {
            if (successor && !keyed.count(successor.get())) {
                visit.successors.push_back(std::move(successor));
            }
        }
        visitOf[node] = v;
        callStack.push_back(v);
        componentStack.push_back(v);
    };
    const auto addBelow = [](Visit* visit,
                             const KeyOverlaysPtr& overlays) {
        if (overlays && !overlays->empty()) {
            visit->below.push_back(overlays);
        }
    };

    open(this, NodePtr());
    while (!callStack.empty()) {
        const std::size_t v = callStack.back();
        if (visits[v].next < visits[v].successors.size()) {
            const NodePtr w = visits[v].successors[visits[v].next++];
            std::unordered_map<const Node*, std::size_t>::const_iterator found = visitOf.find(w.get());
            if (found == visitOf.end()) {
                if (KeyOverlaysPtr memo = memoOf(w.get())) {
                    addBelow(&visits[v], memo);
                } else {
                    open(w.get(), w);
                }
            } else if (visits[found->second].onStack) {
                visits[v].lowlink = std::min(visits[v].lowlink, visits[found->second].index);
            } else {
                addBelow(&visits[v], visits[found->second].closure);
            }
            continue;
        }

        callStack.pop_back();
        if (visits[v].lowlink == visits[v].index) {
            std::size_t first = componentStack.size();
            do {
                --first;
            } while (componentStack[first] != v);
            std::size_t nOwn = 0;
            std::vector<KeyOverlaysPtr> below;
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                const Visit& member = visits[componentStack[i]];
                nOwn += member.own.size();
                for (const KeyOverlaysPtr& overlays : member.below) {
                    if (std::find(below.begin(), below.end(), overlays) == below.end()) {
                        below.push_back(overlays);
                    }
                }
            }
            KeyOverlaysPtr closure;
            if ((nOwn == 0) && below.empty()) {
                closure = noOverlays;
            } else if ((nOwn == 0) && (below.size() == 1)) {
                closure = below.front();
            } else {
                std::vector<KeyOverlay> overlays;
                std::set<std::pair<const Node*, int>> seen;
                const auto add = [&overlays, &seen](const KeyOverlay& overlay) {
                    const NodePtr node = overlay.node.lock();
                    if (node && seen.insert(std::make_pair(node.get(), overlay.inputNb)).second) {
                        overlays.push_back(overlay);
                    }
                };
                for (std::size_t i = first; i < componentStack.size(); ++i) {
                    for (const KeyOverlay& overlay : visits[componentStack[i]].own) {
                        add(overlay);
                    }
                }
                for (const KeyOverlaysPtr& list : below) {
                    for (const KeyOverlay& overlay : *list) {
                        add(overlay);
                    }
                }
                closure = std::make_shared<const std::vector<KeyOverlay>>(std::move(overlays));
            }
            for (std::size_t i = first; i < componentStack.size(); ++i) {
                Visit& member = visits[componentStack[i]];
                member.closure = closure;
                member.onStack = false;
                member.below.clear();
                std::lock_guard<std::mutex> l(member.node->_imp->keyOverlaysMutex);
                member.node->_imp->keyOverlaysGeneration = generation;
                member.node->_imp->keyOverlays = closure;
            }
            componentStack.resize(first);
        }
        if (!callStack.empty()) {
            Visit& parent = visits[callStack.back()];
            parent.lowlink = std::min(parent.lowlink, visits[v].lowlink);
            if (!visits[v].onStack) {
                addBelow(&parent, visits[v].closure);
            }
        }
    }

    return visits[0].closure;
} // Node::getUpstreamKeyOverlays

NATRON_NAMESPACE_EXIT
