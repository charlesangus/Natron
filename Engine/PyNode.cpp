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

#include "PyNode.h"

#include <algorithm>
#include <cassert>
#include <map>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Hash64.h"
#include "Engine/IsolatedJob.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobColorWarpPins.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Metadata/EffectMetadata.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Project.h"
#include "Engine/PyParameter.h" // checkHolderIsEditable
#include "Engine/PyRoto.h"
#include "Engine/PySplineWarp.h"
#include "Engine/PyTracker.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RFV.h"
#include "Engine/TimeLine.h"
#include "Engine/UserKnobEdit.h"
#include "Engine/ViewIdx.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

ImageLayer::ImageLayer(const QString& layerName,
                       const QStringList& componentsName)
    : _layerName(layerName)
    , _componentsName(componentsName)
    , _comps()
{
    std::vector<std::string> channels( componentsName.size() );
    int i = 0;

    for (QStringList::const_iterator it = componentsName.begin(); it != componentsName.end(); ++it, ++i) {
        channels[i] = it->toStdString();
    }
    const std::string name = layerName.toStdString();
    const ImageLayerDesc& view = ImageLayerDesc::getColorView(name);
    if (view && (view.getChannels() == channels)) {
        _comps.reset(new ImageLayerDesc(view));
    } else {
        _comps.reset(new ImageLayerDesc(name, channels));
    }
}

ImageLayer::ImageLayer(const ImageLayerDesc& comps)
    : _layerName(QString::fromUtf8(comps.getUserFacingLabel().c_str()))
{
    const std::vector<std::string>& channels = comps.getChannels();

    for (std::size_t i = 0; i < channels.size(); ++i) {
        _componentsName.push_back( QString::fromUtf8( channels[i].c_str() ) );
    }
    _comps.reset(new ImageLayerDesc(comps));
}

int
ImageLayer::getHash(const ImageLayer& layer)
{
    Hash64 h;

    Hash64_appendQString(&h, QString::fromUtf8(layer._comps->getLayerID().c_str()));
    const std::vector<std::string>& comps = layer._comps->getChannels();
    for (std::size_t i = 0; i < comps.size(); ++i) {
        Hash64_appendQString( &h, QString::fromUtf8( comps[i].c_str() ) );
    }

    return (int)h.value();
}

bool
ImageLayer::isColorLayer() const
{
    return _comps->isColorLayer();
}

int
ImageLayer::getNumComponents() const
{
    return _comps->getNumComponents();
}

const QString&
ImageLayer::getLayerName() const
{
    return _layerName;
}

const QStringList&
ImageLayer::getComponentsNames() const
{
    return _componentsName;
}

bool
ImageLayer::operator==(const ImageLayer& other) const
{
    return _comps == other._comps;
}

bool
ImageLayer::operator<(const ImageLayer& other) const
{
    return _comps < other._comps;
}

/*
 * These are default presets image components
 */
ImageLayer
ImageLayer::getNoneComponents()
{
    return ImageLayer(ImageLayerDesc::getNoneComponents());
}

ImageLayer
ImageLayer::getRGBAComponents()
{
    return ImageLayer(ImageLayerDesc::getColorView(kNatronColorViewRGBA));
}

ImageLayer
ImageLayer::getRGBComponents()
{
    return ImageLayer(ImageLayerDesc::getColorView(kNatronColorViewRGB));
}

ImageLayer
ImageLayer::getAlphaComponents()
{
    return ImageLayer(ImageLayerDesc::getColorView(kNatronColorViewAlpha));
}

ImageLayer
ImageLayer::getBackwardMotionComponents()
{
    return ImageLayer(ImageLayerDesc::getBackwardMotionComponents());
}

ImageLayer
ImageLayer::getForwardMotionComponents()
{
    return ImageLayer(ImageLayerDesc::getForwardMotionComponents());
}

ImageLayer
ImageLayer::getDisparityLeftComponents()
{
    return ImageLayer(ImageLayerDesc::getDisparityLeftComponents());
}

ImageLayer
ImageLayer::getDisparityRightComponents()
{
    return ImageLayer(ImageLayerDesc::getDisparityRightComponents());
}

UserParamHolder::UserParamHolder()
    : _holder(0)
{
}

UserParamHolder::UserParamHolder(KnobHolder* holder)
    : _holder(holder)
{
}

void
UserParamHolder::setHolder(KnobHolder* holder)
{
    assert(!_holder);
    _holder = holder;
}

bool
UserParamHolder::checkIsEditable() const
{
    if (!isUnsetReference(_holderNode) && !lockOrRaise(_holderNode, "node")) {
        return false;
    }

    return checkHolderIsEditable(_holder);
}

bool
UserParamHolder::checkNewParamName(const QString& name) const
{
    if (!checkIsEditable()) {
        return false;
    }
    if (!dynamic_cast<Project*>(_holder)) {
        return true;
    }
    const std::string error = RFV::getProjectParamNameError(_holder->getApp(), name.toStdString());
    if (!error.empty()) {
        PyErr_SetString(PyExc_ValueError, error.c_str());

        return false;
    }

    return true;
}

void
UserParamHolder::refreshProjectAttributes() const
{
    if (!dynamic_cast<Project*>(_holder)) {
        return;
    }
    AppInstancePtr app = _holder->getApp();
    if (app) {
        app->refreshProjectParamsInPython();
    }
}

Effect::Effect(const NodePtr& node)
    : Group()
    , UserParamHolder(node ? node->getEffectInstance().get() : 0)
    , _node(node)
{
    _holderNode = node;
    if (node) {
        NodeGroupPtr grp;
        if ( node->getEffectInstance() ) {
            grp = std::dynamic_pointer_cast<NodeGroup>( node->getEffectInstance()->shared_from_this() );
            init( std::dynamic_pointer_cast<NodeCollection>(grp) );
        }
    }
}

Effect::~Effect()
{
}

NodePtr
Effect::getInternalNode() const
{
    return _node.lock();
}

NodePtr
Effect::getLiveNode() const
{
    return lockOrRaise(_node, "node");
}

bool
Effect::isReaderNode()
{
    NodePtr n = getLiveNode();

    if (!n) {
        return false;
    }

    return n->getEffectInstance()->isReader();
}

bool
Effect::isWriterNode()
{
    NodePtr n = getLiveNode();

    if (!n) {
        return false;
    }

    return n->getEffectInstance()->isWriter();
}

bool
Effect::isOutputNode()
{
    NodePtr n = getLiveNode();

    if (!n) {
        return false;
    }

    return n->getEffectInstance()->isOutput();
}

void
Effect::destroy(bool autoReconnect)
{
    destroyNodeFromPython(getLiveNode(), autoReconnect);
}

// Links each node of linked, and of the groups in it, to the node of source with the same script name,
// as the node graph links the nodes inside a Linked Node of a group. Dots are copied, not linked, and
// the nodes inside a PyPlug are the ones its script made.
static void
linkChildNodesByName(const NodeCollectionPtr& linked,
                     const NodeCollectionPtr& source)
{
    NodesList nodes = linked->getNodes();

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        NodePtr sourceNode = source->getNodeByName((*it)->getScriptName());
        if (!sourceNode) {
            continue;
        }
        if ((*it)->getPluginID() != PLUGINID_NATRON_DOT) {
            ignore_result((*it)->linkAllKnobsTo(sourceNode));
        }
        NodeGroupPtr linkedGroup = std::dynamic_pointer_cast<NodeGroup>((*it)->getEffectInstance());
        NodeGroupPtr sourceGroup = std::dynamic_pointer_cast<NodeGroup>(sourceNode->getEffectInstance());
        if (linkedGroup && sourceGroup && (*it)->getPluginPythonModule().empty()) {
            linkChildNodesByName(linkedGroup, sourceGroup);
        }
    }
}

Effect*
Effect::createLinkedNode()
{
    NodePtr source = getLiveNode();

    if (!source || !checkHolderIsEditable(source->getEffectInstance().get())) {
        return NULL;
    }
    if (!source->canBeLinkedNode()) {
        const std::string message = "The node " + source->getScriptName_mt_safe() + " cannot be a Linked Node.";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return NULL;
    }
    NodeCollectionPtr collection = source->getGroup();
    if (!collection) {
        return NULL;
    }

    // The copy is made the way the node graph pastes one, then linked last so that it adopts this node's
    // value, animation and expression as they are.
    Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
    source->toSerialization(serialization.get());
    CreateNodeArgs args(serialization->pluginID, collection);
    args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    NodePtr copy = source->getApp()->createNode(args);
    if (!copy) {
        return NULL;
    }
    double x, y, w, h;
    source->getPosition(&x, &y);
    source->getSize(&w, &h);
    copy->setPosition(x + w * 2, y);

    // The nodes inside a group are not made by createNode(), except by a PyPlug's script.
    NodesList copies(1, copy);
    NodeGroupPtr copyGroup = std::dynamic_pointer_cast<NodeGroup>(copy->getEffectInstance());
    if (copyGroup && copy->getPluginPythonModule().empty() && !serialization->children.empty()) {
        std::map<std::string, bool> moduleUpdatesProcessed;
        ignore_result(NodeCollection::restoreFromSerialization(serialization->children, copyGroup, true, &moduleUpdatesProcessed));
        copyGroup->getNodes_recursive(copies, false);
    }
    NodesList allNodes;
    source->getApp()->getProject()->getActiveNodesExpandGroups(&allNodes);
    std::map<std::string, std::string> oldNewScriptNamesMapping;
    if (serialization->scriptName != copy->getScriptName()) {
        oldNewScriptNamesMapping[serialization->scriptName] = copy->getScriptName();
    }
    copy->storeKnobsLinks(*serialization, oldNewScriptNamesMapping);
    for (NodesList::const_iterator it = copies.begin(); it != copies.end(); ++it) {
        (*it)->restoreKnobsLinks(allNodes, oldNewScriptNamesMapping, false);
    }
    KnobHelper::restoreLinkGroups(copies);
    KnobHelper::refreshReadDependencies(copies, false);

    ignore_result(copy->linkAllKnobsTo(source));
    NodeGroupPtr sourceGroup = std::dynamic_pointer_cast<NodeGroup>(source->getEffectInstance());
    if (copyGroup && sourceGroup && copy->getPluginPythonModule().empty()) {
        linkChildNodesByName(copyGroup, sourceGroup);
    }
    recordPythonNodeCreated(copy);

    return new Effect(copy);
}

bool
Effect::unlinkAllParams()
{
    NodePtr node = getLiveNode();

    if (!node || !checkHolderIsEditable(node->getEffectInstance().get())) {
        return false;
    }
    const KnobsVec& knobs = node->getEffectInstance()->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        for (int i = 0; i < (*it)->getDimension(); ++i) {
            if ((*it)->isLinked(i) && !(*it)->isLinkPermanent(i)) {
                recordPythonKnobEdit(*it);
                break;
            }
        }
    }

    return node->unlinkAllKnobs();
}

bool
Effect::isLinkedNode() const
{
    NodePtr node = getLiveNode();

    return node && node->isLinkedNode();
}

std::list<Effect*>
Effect::getLinkedNodes() const
{
    std::list<Effect*> ret;
    NodePtr node = getLiveNode();

    if (!node) {
        return ret;
    }
    NodesList nodes;
    node->getLinkedNodes(&nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        ret.push_back(new Effect(*it));
    }

    return ret;
}

int
Effect::getMaxInputCount() const
{
    NodePtr node = getLiveNode();

    return node ? node->getNInputs() : 0;
}

static std::string
stringKnobValue(const NodePtr& node,
                const char* name)
{
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

    return knob ? knob->getValue() : std::string();
}

// An unwired link follows nothing yet, so a script may give it the source it names, or any source
// when it names none; that is how a script builds a link setup.
static bool
isFirstSourceOfLink(const NodePtr& link,
                    const NodePtr& source)
{
    if (!source || link->getRealInput(0)) {
        return false;
    }
    if (link->getPluginID() == PLUGINID_NATRON_LOCALLINK) {
        const std::string wanted = stringKnobValue(link, kLocalLinkParamSourceName);

        return wanted.empty() || (wanted == source->getScriptName_mt_safe());
    }
    if (!Anchor::isAnchor(source)) {
        return false;
    }
    const std::string wantedId = stringKnobValue(link, kAnchorParamAnchorId);
    const std::string wantedName = stringKnobValue(link, kLinkParamAnchorName);

    if (wantedId.empty() && wantedName.empty()) {
        return true;
    }

    return (!wantedId.empty() && (stringKnobValue(source, kAnchorParamAnchorId) == wantedId)) || (!wantedName.empty() && (Anchor::anchorName(source) == wantedName));
}

// A script that builds a saved group or project replays its links' connections, which is how they
// are restored, so only a script run on an existing graph is refused.
static bool
refusesLockedInput(const NodePtr& node,
                   int inputNumber,
                   const NodePtr& source = NodePtr())
{
    if (!node || !node->isInputLocked(inputNumber) || isFirstSourceOfLink(node, source)) {
        return false;
    }
    AppInstancePtr app = node->getApp();
    if (app && (app->isCreatingPythonGroup() || app->isCreatingNodeTree() || (app->getProject() && app->getProject()->isLoadingProject()))) {
        return false;
    }
    const std::string message = "The input of " + node->getScriptName_mt_safe() + " follows the node it is linked to and cannot be changed.";
    // A warning, not an error: a refused change returns False, even under a warnings filter.
    if (PyErr_WarnEx(PyExc_RuntimeWarning, message.c_str(), 1) < 0) {
        PyErr_Clear();
    }

    return true;
}

bool
Effect::canConnectInput(int inputNumber,
                        const Effect* node) const
{
    if (!node) {
        return false;
    }
    NodePtr thisNode = getLiveNode();
    NodePtr inputNode = node->getLiveNode();
    if (!thisNode || !inputNode) {
        return false;
    }
    Node::CanConnectInputReturnValue ret = thisNode->canConnectInput(inputNode, inputNumber);

    return ret == Node::eCanConnectInput_ok ||
           ret == Node::eCanConnectInput_differentFPS ||
           ret == Node::eCanConnectInput_differentPars;
}

bool
Effect::connectInput(int inputNumber,
                     const Effect* input)
{
    if (refusesLockedInput(getLiveNode(), inputNumber, input ? input->getInternalNode() : NodePtr())) {
        return false;
    }
    if (input && input->getInternalNode() && (getInternalNode()->canConnectInput(input->getInternalNode(), inputNumber) == Node::eCanConnectInput_incompatiblePorts)) {
        std::string reason;
        (void)NetworkPorts::checkInputConnection(input->getInternalNode(), *getInternalNode(), inputNumber, &reason);
        const std::string message = "Cannot connect " + input->getInternalNode()->getScriptName_mt_safe() + " to " + getInternalNode()->getScriptName_mt_safe() + ": " + reason + ".";
        // A warning, not an error: a refused connection returns False, as for any other reason,
        // even when a warnings filter turns the warning into an exception.
        if (PyErr_WarnEx(PyExc_RuntimeWarning, message.c_str(), 1) < 0) {
            PyErr_Clear();
        }

        return false;
    }
    if (input && input->getInternalNode() && (getInternalNode()->canConnectInput(input->getInternalNode(), inputNumber) == Node::eCanConnectInput_refusedNode)) {
        std::string reason;
        (void)getInternalNode()->refusesInputNode(input->getInternalNode(), inputNumber, &reason);
        const std::string message = "Cannot connect " + input->getInternalNode()->getScriptName_mt_safe() + " to " + getInternalNode()->getScriptName_mt_safe() + ": " + reason + ".";
        if (PyErr_WarnEx(PyExc_RuntimeWarning, message.c_str(), 1) < 0) {
            PyErr_Clear();
        }

        return false;
    }
    if ( canConnectInput(inputNumber, input) ) {
        NodePtr node = getInternalNode();
        if (IsolatedJob::refusesPythonEdit(node->getEffectInstance().get(), "the inputs")) {
            return false;
        }
        PythonInputUndoGuard undo(node, inputNumber);

        return node->connectInput(input->getInternalNode(), inputNumber);
    } else {
        return false;
    }
}

void
Effect::disconnectInput(int inputNumber)
{
    NodePtr node = getLiveNode();

    if (!node || refusesLockedInput(node, inputNumber) || IsolatedJob::refusesPythonEdit(node->getEffectInstance().get(), "the inputs")) {
        return;
    }
    PythonInputUndoGuard undo(node, inputNumber);

    node->disconnectInput(inputNumber);
}

Effect*
Effect::getInput(int inputNumber) const
{
    NodePtr thisNode = getLiveNode();
    NodePtr node = thisNode ? thisNode->getRealInput(inputNumber) : NodePtr();

    if (node) {
        return new Effect(node);
    }

    return NULL;
}

Effect*
Effect::getInput(const QString& inputLabel) const
{
    NodePtr node = getLiveNode();
    if (!node) {
        return 0;
    }
    int maxInputs = node->getNInputs();
    for (int i = 0; i < maxInputs; ++i) {
        if (QString::fromUtf8(node->getInputLabel(i).c_str()) == inputLabel) {
            NodePtr ret = node->getRealInput(i);
            if (!ret) {
                return 0;
            }

            return new Effect(ret);
        }
    }
    return 0;
}

Effect*
Effect::getContainerGroup() const
{
    NodePtr node = getLiveNode();
    if (!node) {
        return NULL;
    }
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getGroup());
    if (!group) {
        return NULL;
    }
    NodePtr groupNode = group->getNode();
    if (!groupNode) {
        return NULL;
    }

    return new Effect(groupNode);
}

QString
Effect::getScriptName() const
{
    NodePtr node = getLiveNode();

    return node ? QString::fromUtf8(node->getScriptName_mt_safe().c_str()) : QString();
}

QString
Effect::getNodeId() const
{
    NodePtr node = getLiveNode();

    return node ? QString::fromUtf8(node->getNodeId().c_str()) : QString();
}

bool
Effect::setScriptName(const QString& scriptName)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return false;
    }
    PythonNodeNameUndoGuard undo(node);

    try {
        node->setScriptName(scriptName.toStdString());
    } catch (...) {
        return false;
    }

    return true;
}

QString
Effect::getLabel() const
{
    NodePtr node = getLiveNode();

    return node ? QString::fromUtf8(node->getLabel_mt_safe().c_str()) : QString();
}

QString
Effect::getInputLabel(int inputNumber)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return QString();
    }
    try {
        return QString::fromUtf8(node->getInputLabel(inputNumber).c_str());
    } catch (const std::exception& e) {
        node->getApp()->appendToScriptEditor(e.what());
    }

    return QString();
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

NetworkNode*
networkEffectOf(const NodePtr& node)
{
    return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
}

EffectInstance*
effectOf(NetworkPorts* ports)
{
    return dynamic_cast<EffectInstance*>(ports);
}

QStringList
toQStringList(const std::vector<std::string>& list)
{
    QStringList ret;

    for (const std::string& item : list) {
        ret.push_back(QString::fromUtf8(item.c_str()));
    }

    return ret;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

QStringList
Effect::getPorts() const
{
    NetworkPorts* effect = networkPortsOf(getInternalNode());

    return effect ? toQStringList(effect->getPorts()) : QStringList();
}

QStringList
Effect::getPortAttributes() const
{
    NetworkNode* effect = networkEffectOf(getInternalNode());
    QStringList ret;

    if (!effect) {
        return ret;
    }
    for (const PortDescriptor& descriptor : effect->getPortDescriptors()) {
        ret.push_back(QString::fromUtf8(descriptor.attribute.c_str()));
    }

    return ret;
}

static bool
editNetworkPortFromPython(const NodePtr& node,
                          const QString& attribute,
                          bool show)
{
    NetworkNode* effect = networkEffectOf(node);

    if (!effect || !checkHolderIsEditable(effect)) {
        return false;
    }
    if (IsolatedJob::refusesPythonEdit(effect, "the inputs")) {
        return false;
    }
    UndoCommandPtr command;
    if (!makeNetworkPortCommand(node, attribute.toStdString(), show, &command)) {
        return false;
    }
    runPythonUndoCommand(node, command);

    return true;
}

bool
Effect::showPort(const QString& attribute)
{
    return editNetworkPortFromPython(getInternalNode(), attribute, true);
}

bool
Effect::hidePort(const QString& attribute)
{
    return editNetworkPortFromPython(getInternalNode(), attribute, false);
}

QString
Effect::getOutputForInput(const QString& inputLabel) const
{
    NetworkPorts* effect = networkPortsOf(getInternalNode());

    return effect ? QString::fromUtf8(effect->getOutputForInput(inputLabel.toStdString()).c_str()) : QString();
}

bool
Effect::setOutputForInput(const QString& inputLabel,
                          const QString& outputName)
{
    NodePtr node = getInternalNode();
    NetworkPorts* ports = networkPortsOf(node);
    EffectInstance* effect = effectOf(ports);

    if (!ports || !effect || !checkHolderIsEditable(effect)) {
        return false;
    }
    const std::string label = inputLabel.toStdString();
    const std::string output = outputName.toStdString();
    if (!ports->acceptsOutputForInput(label, output)) {
        return false;
    }
    KnobIPtr knob = effect->getKnobByName(kNetworkNodeParamInputOutputs);
    if (knob && !recordPythonKnobEdit(knob)) {
        return false;
    }
    ports->setOutputForInput(label, output);

    return true;
}

bool
Effect::loadMaterial(bool replaceEdits)
{
    const NodePtr node = getInternalNode();
    USDEditMaterial* effect = node ? dynamic_cast<USDEditMaterial*>(node->getEffectInstance().get()) : nullptr;
    if (!effect || !checkHolderIsEditable(effect)) {
        return false;
    }
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoadFromInput(replaceEdits, &report);
    report = effect->commitMaterialLoad(command, report, [node](const UndoCommandPtr& load) { runPythonUndoCommand(node, load); });
    if (!report.loaded) {
        node->getApp()->appendToScriptEditor(report.toString());
    }

    return report.loaded;
}

bool
Effect::resetMaterialToScene()
{
    const NodePtr node = getInternalNode();
    USDEditMaterial* effect = node ? dynamic_cast<USDEditMaterial*>(node->getEffectInstance().get()) : nullptr;
    if (!effect || !checkHolderIsEditable(effect)) {
        return false;
    }
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoadFromInput(true, &report, true);
    report = effect->commitMaterialLoad(command, report, [node](const UndoCommandPtr& load) { runPythonUndoCommand(node, load); });
    if (!report.loaded) {
        node->getApp()->appendToScriptEditor(report.toString());
    }

    return report.loaded;
}

QString
Effect::getMaterialLoadReport() const
{
    const NodePtr node = getInternalNode();
    const USDEditMaterial* effect = node ? dynamic_cast<const USDEditMaterial*>(node->getEffectInstance().get()) : nullptr;

    return effect ? QString::fromStdString(effect->getLastLoadReport()) : QString();
}

QString
Effect::getPluginID() const
{
    NodePtr node = getLiveNode();

    return node ? QString::fromUtf8(node->getPluginID().c_str()) : QString();
}

unsigned long long
Effect::getContentHash() const
{
    NodePtr node = getLiveNode();

    return node ? node->getContentHash() : 0;
}

Param*
Effect::createParamWrapperForKnob(const KnobIPtr& knob)
{
    int dims = knob->getDimension();
    KnobIntPtr isInt = std::dynamic_pointer_cast<KnobInt>(knob);
    KnobDoublePtr isDouble = std::dynamic_pointer_cast<KnobDouble>(knob);
    KnobBoolPtr isBool = std::dynamic_pointer_cast<KnobBool>(knob);
    KnobChoicePtr isChoice = std::dynamic_pointer_cast<KnobChoice>(knob);
    KnobColorPtr isColor = std::dynamic_pointer_cast<KnobColor>(knob);
    KnobStringPtr isString = std::dynamic_pointer_cast<KnobString>(knob);
    KnobFilePtr isFile = std::dynamic_pointer_cast<KnobFile>(knob);
    KnobOutputFilePtr isOutputFile = std::dynamic_pointer_cast<KnobOutputFile>(knob);
    KnobPathPtr isPath = std::dynamic_pointer_cast<KnobPath>(knob);
    KnobChannelSetPtr isChannelSet = std::dynamic_pointer_cast<KnobChannelSet>(knob);
    KnobLayerSelectPtr isLayerSelect = std::dynamic_pointer_cast<KnobLayerSelect>(knob);
    KnobChannelSelectPtr isChannelSelect = std::dynamic_pointer_cast<KnobChannelSelect>(knob);
    KnobShuffleMapPtr isShuffleMap = std::dynamic_pointer_cast<KnobShuffleMap>(knob);
    KnobColorWarpPinsPtr isColorWarpPins = std::dynamic_pointer_cast<KnobColorWarpPins>(knob);
    KnobRenderVarsPtr isRenderVars = std::dynamic_pointer_cast<KnobRenderVars>(knob);
    KnobAttributeRulesPtr isAttributeRules = std::dynamic_pointer_cast<KnobAttributeRules>(knob);
    KnobButtonPtr isButton = std::dynamic_pointer_cast<KnobButton>(knob);
    KnobGroupPtr isGroup = std::dynamic_pointer_cast<KnobGroup>(knob);
    KnobPagePtr isPage = std::dynamic_pointer_cast<KnobPage>(knob);
    KnobParametricPtr isParametric = std::dynamic_pointer_cast<KnobParametric>(knob);
    KnobSeparatorPtr isSep = std::dynamic_pointer_cast<KnobSeparator>(knob);

    if (isInt) {
        switch (dims) {
        case 1:

            return new IntParam(isInt);
        case 2:

            return new Int2DParam(isInt);
        case 3:

            return new Int3DParam(isInt);
        default:
            // Wider knobs have no tuple type; getValue(dimension) and setValue(value, dimension)
            // reach every dimension.

            return new IntParam(isInt);
        }
    } else if (isDouble) {
        switch (dims) {
        case 1:

            return new DoubleParam(isDouble);
        case 2:

            return new Double2DParam(isDouble);
        case 3:

            return new Double3DParam(isDouble);
        default:
            // Wider knobs, such as the 4-point range knobs, have no tuple type;
            // getValue(dimension) and setValue(value, dimension) reach every dimension.

            return new DoubleParam(isDouble);
        }
    } else if (isBool) {
        return new BooleanParam(isBool);
    } else if (isChoice) {
        return new ChoiceParam(isChoice);
    } else if (isColor) {
        return new ColorParam(isColor);
    } else if (isString) {
        return new StringParam(isString);
    } else if (isFile) {
        return new FileParam(isFile);
    } else if (isOutputFile) {
        return new OutputFileParam(isOutputFile);
    } else if (isPath) {
        return new PathParam(isPath);
    } else if (isChannelSet) {
        return new ChannelSetParam(isChannelSet);
    } else if (isLayerSelect) {
        return new LayerSelectParam(isLayerSelect);
    } else if (isChannelSelect) {
        return new ChannelSelectParam(isChannelSelect);
    } else if (isShuffleMap) {
        return new ShuffleMapParam(isShuffleMap);
    } else if (isColorWarpPins) {
        return new ColorWarpPinsParam(isColorWarpPins);
    } else if (isRenderVars) {
        return new RenderVarsParam(isRenderVars);
    } else if (isAttributeRules) {
        return new StringParamBase(isAttributeRules);
    } else if (isGroup) {
        return new GroupParam(isGroup);
    } else if (isPage) {
        return new PageParam(isPage);
    } else if (isParametric) {
        return new ParametricParam(isParametric);
    } else if (isButton) {
        return new ButtonParam(isButton);
    } else if (isSep) {
        return new SeparatorParam(isSep);
    } else if (KnobRowTablePtr isRowTable = std::dynamic_pointer_cast<KnobRowTable>(knob)) {
        return new StringParamBase(isRowTable);
    }

    return NULL;
} // Effect::createParamWrapperForKnob

std::list<Param*>
Effect::getParams() const
{
    std::list<Param*> ret;
    NodePtr node = getLiveNode();

    if (!node) {
        return ret;
    }
    const KnobsVec& knobs = node->getKnobs();

    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        Param* p = createParamWrapperForKnob(*it);
        if (p) {
            ret.push_back(p);
        }
    }

    return ret;
}

Param*
Effect::getParam(const QString& name) const
{
    NodePtr node = getLiveNode();

    if (!node) {
        return NULL;
    }
    QString fallbackSearchName;
    if (node->getApp()->isCreatingPythonGroup()) {
        // Before Natron 2.2.3, all dynamic choice parameters for multi-layer had a string parameter.
        // The string parameter had the same name as the choice parameter plus "Choice" appended.
        // If we found such a parameter, retrieve the string from it.
        QString str = QString::fromUtf8("Choice");
        if (name.endsWith(str)) {
            fallbackSearchName = name.mid(0, name.size() - str.size());
        }
    }
    KnobIPtr knob = node->getKnobByName( name.toStdString() );

    if (knob) {
        return createParamWrapperForKnob(knob);
    } else {
        if (!fallbackSearchName.isEmpty()) {
            return getParam(fallbackSearchName);
        }
        return NULL;
    }
}

int
Effect::getCurrentTime() const
{
    NodePtr node = getLiveNode();

    return node ? node->getEffectInstance()->getCurrentTime() : 0;
}

void
Effect::setPosition(double x,
                    double y)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    PythonNodeLayoutUndoGuard undo(node);

    node->setPosition(x, y);
}

void
Effect::getPosition(double* x,
                    double* y) const
{
    NodePtr node = getLiveNode();

    if (node) {
        node->getPosition(x, y);
    }
}

void
Effect::setSize(double w,
                double h)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    PythonNodeLayoutUndoGuard undo(node);

    node->setSize(w, h);
}

void
Effect::getSize(double* w,
                double* h) const
{
    NodePtr node = getLiveNode();

    if (node) {
        node->getSize(w, h);
    }
}

void
Effect::getColor(double* r,
                 double *g,
                 double* b) const
{
    NodePtr node = getLiveNode();

    if (node) {
        ignore_result(node->getColor(r, g, b));
    }
}

void
Effect::setColor(double r,
                 double g,
                 double b)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    PythonNodeLayoutUndoGuard undo(node);

    node->setColor(r, g, b);
}

void
Effect::resetColor()
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    PythonNodeLayoutUndoGuard undo(node);

    node->resetColor();
}

bool
Effect::isNodeSelected() const
{
    NodePtr node = getLiveNode();

    return node && node->isUserSelected();
}

QString
Effect::getPersistentMessage() const
{
    QString message;
    int type = 0;
    const NodePtr node = getLiveNode();
    if (!node) {
        return message;
    }
    node->getPersistentMessage(&message, &type, false);

    return message;
}

MessageTypeEnum
Effect::getPersistentMessageType() const
{
    QString message;
    int type = 0;
    const NodePtr node = getLiveNode();
    if (!node) {
        return eMessageTypeInfo;
    }
    node->getPersistentMessage(&message, &type, false);
    if (message.isEmpty()) {
        return eMessageTypeInfo;
    }

    return (MessageTypeEnum)type;
}

void
Effect::beginChanges()
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    node->getEffectInstance()->beginChanges();
    node->beginInputEdition();
}

void
Effect::endChanges()
{
    // The input edition closes without rendering and the holder's final evaluation covers inputs and
    // knobs together, so a mixed batch posts one render request, not two.
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    if (node->endInputEdition(false)) {
        effect->notifyInputsChangedDuringBlock();
    }
    effect->endChanges();
}

IntParam*
UserParamHolder::createIntParam(const QString& name,
                                const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobIntPtr knob = _holder->createIntKnob(name.toStdString(), label.toStdString(), 1);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new IntParam(knob);
    } else {
        return 0;
    }
}

Int2DParam*
UserParamHolder::createInt2DParam(const QString& name,
                                  const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    KnobIntPtr knob = _holder->createIntKnob(name.toStdString(), label.toStdString(), 2);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new Int2DParam(knob);
    } else {
        return 0;
    }
}

Int3DParam*
UserParamHolder::createInt3DParam(const QString& name,
                                  const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    KnobIntPtr knob = _holder->createIntKnob(name.toStdString(), label.toStdString(), 3);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new Int3DParam(knob);
    } else {
        return 0;
    }
}

DoubleParam*
UserParamHolder::createDoubleParam(const QString& name,
                                   const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobDoublePtr knob = _holder->createDoubleKnob(name.toStdString(), label.toStdString(), 1);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new DoubleParam(knob);
    } else {
        return 0;
    }
}

Double2DParam*
UserParamHolder::createDouble2DParam(const QString& name,
                                     const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    KnobDoublePtr knob = _holder->createDoubleKnob(name.toStdString(), label.toStdString(), 2);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new Double2DParam(knob);
    } else {
        return 0;
    }
}

Double3DParam*
UserParamHolder::createDouble3DParam(const QString& name,
                                     const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    KnobDoublePtr knob = _holder->createDoubleKnob(name.toStdString(), label.toStdString(), 3);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new Double3DParam(knob);
    } else {
        return 0;
    }
}

BooleanParam*
UserParamHolder::createBooleanParam(const QString& name,
                                    const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobBoolPtr knob = _holder->createBoolKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new BooleanParam(knob);
    } else {
        return 0;
    }
}

ChoiceParam*
UserParamHolder::createChoiceParam(const QString& name,
                                   const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobChoicePtr knob = _holder->createChoiceKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ChoiceParam(knob);
    } else {
        return 0;
    }
}

ColorParam*
UserParamHolder::createColorParam(const QString& name,
                                  const QString& label,
                                  bool useAlpha)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobColorPtr knob = _holder->createColorKnob(name.toStdString(), label.toStdString(), useAlpha ? 4 : 3);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ColorParam(knob);
    } else {
        return 0;
    }
}

StringParam*
UserParamHolder::createStringParam(const QString& name,
                                   const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobStringPtr knob = _holder->createStringKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new StringParam(knob);
    } else {
        return 0;
    }
}

FileParam*
UserParamHolder::createFileParam(const QString& name,
                                 const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobFilePtr knob = _holder->createFileKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new FileParam(knob);
    } else {
        return 0;
    }
}

OutputFileParam*
UserParamHolder::createOutputFileParam(const QString& name,
                                       const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobOutputFilePtr knob = _holder->createOuptutFileKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new OutputFileParam(knob);
    } else {
        return 0;
    }
}

PathParam*
UserParamHolder::createPathParam(const QString& name,
                                 const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobPathPtr knob = _holder->createPathKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new PathParam(knob);
    } else {
        return 0;
    }
}

ChannelSetParam*
UserParamHolder::createChannelSetParam(const QString& name,
                                       const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobChannelSetPtr knob = _holder->createChannelSetKnob(name.toStdString(), label.toStdString());

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ChannelSetParam(knob);
    } else {
        return 0;
    }
}

LayerSelectParam*
UserParamHolder::createLayerSelectParam(const QString& name,
                                        const QString& label,
                                        bool withChannelButtons)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobLayerSelectPtr knob = _holder->createLayerSelectKnob(name.toStdString(), label.toStdString(), withChannelButtons);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new LayerSelectParam(knob);
    } else {
        return 0;
    }
}

ChannelSelectParam*
UserParamHolder::createChannelSelectParam(const QString& name,
                                          const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobChannelSelectPtr knob = _holder->createChannelSelectKnob(name.toStdString(), label.toStdString());

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ChannelSelectParam(knob);
    } else {
        return 0;
    }
}

ButtonParam*
UserParamHolder::createButtonParam(const QString& name,
                                   const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobButtonPtr knob = _holder->createButtonKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ButtonParam(knob);
    } else {
        return 0;
    }
}

SeparatorParam*
UserParamHolder::createSeparatorParam(const QString& name,
                                      const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobSeparatorPtr knob = _holder->createSeparatorKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new SeparatorParam(knob);
    } else {
        return 0;
    }
}

GroupParam*
UserParamHolder::createGroupParam(const QString& name,
                                  const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobGroupPtr knob = _holder->createGroupKnob( name.toStdString(), label.toStdString() );

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new GroupParam(knob);
    } else {
        return 0;
    }
}

PageParam*
UserParamHolder::createPageParam(const QString& name,
                                 const QString& label)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    if (!_holder) {
        assert(false);

        return 0;
    }
    KnobPagePtr knob = _holder->createPageKnob( name.toStdString(), label.toStdString() );
    if (knob) {
        refreshProjectAttributes();

        return new PageParam(knob);
    } else {
        return 0;
    }
}

ParametricParam*
UserParamHolder::createParametricParam(const QString& name,
                                       const QString& label,
                                       int nbCurves)
{
    if (!checkNewParamName(name)) {
        return 0;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    KnobParametricPtr knob = _holder->createParametricKnob(name.toStdString(), label.toStdString(), nbCurves);

    if (knob) {
        KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : _holder->getOrCreateUserPageKnob();
        if (userPage) {
            userPage->addKnob(knob);
        }

        refreshProjectAttributes();

        return new ParametricParam(knob);
    } else {
        return 0;
    }
}

bool
UserParamHolder::removeParam(Param* param)
{
    if (!checkIsEditable()) {
        return false;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    if (!param) {
        return false;
    }
    KnobIPtr knob = param->getLiveKnob();
    if (!knob || !knob->isUserKnob()) {
        return false;
    }

    _holder->deleteKnob(knob.get(), true);
    refreshProjectAttributes();

    return true;
}

Param*
UserParamHolder::changeParamType(Param* param,
                                 const QString& typeName,
                                 bool allowReset)
{
    if (!checkIsEditable()) {
        return 0;
    }
    if (!param) {
        return 0;
    }
    KnobIPtr knob = param->getLiveKnob();
    if (!knob) {
        return 0;
    }
    const std::string name = typeName.toStdString();
    const int parametricCurves = dynamic_cast<KnobParametric*>(knob.get()) ? knob->getDimension() : 1;
    const std::pair<const char*, std::pair<std::string, int>> types[] = {
        { "Int", { KnobInt::typeNameStatic(), 1 } },
        { "Int2D", { KnobInt::typeNameStatic(), 2 } },
        { "Int3D", { KnobInt::typeNameStatic(), 3 } },
        { "Double", { KnobDouble::typeNameStatic(), 1 } },
        { "Double2D", { KnobDouble::typeNameStatic(), 2 } },
        { "Double3D", { KnobDouble::typeNameStatic(), 3 } },
        { "Color", { KnobColor::typeNameStatic(), 3 } },
        { "ColorRGBA", { KnobColor::typeNameStatic(), 4 } },
        { "Boolean", { KnobBool::typeNameStatic(), 1 } },
        { "Choice", { KnobChoice::typeNameStatic(), 1 } },
        { "String", { KnobString::typeNameStatic(), 1 } },
        { "Label", { KnobString::typeNameStatic(), 1 } },
        { "File", { KnobFile::typeNameStatic(), 1 } },
        { "OutputFile", { KnobOutputFile::typeNameStatic(), 1 } },
        { "Path", { KnobPath::typeNameStatic(), 1 } },
        { "ChannelSet", { KnobChannelSet::typeNameStatic(), 1 } },
        { "LayerSelect", { KnobLayerSelect::typeNameStatic(), 1 } },
        { "ChannelSelect", { KnobChannelSelect::typeNameStatic(), 1 } },
        { "Button", { KnobButton::typeNameStatic(), 1 } },
        { "Separator", { KnobSeparator::typeNameStatic(), 1 } },
        { "Parametric", { KnobParametric::typeNameStatic(), parametricCurves } },
    };
    const std::pair<std::string, int>* target = 0;
    for (const std::pair<const char*, std::pair<std::string, int>>& type : types) {
        if (name == type.first) {
            target = &type.second;
            break;
        }
    }
    if (!target) {
        const std::string message = "There is no parameter type named " + name + ".";
        PyErr_SetString(PyExc_ValueError, message.c_str());

        return 0;
    }

    // A Label is a String shown as text; a label made a String again becomes a plain line.
    Serialization::KnobExtraSerialization extra;
    KnobString* isString = dynamic_cast<KnobString*>(knob.get());
    if (name == "Label") {
        Serialization::KnobTextExtraSerialization text;
        text.isLabel = true;
        extra = text;
    } else if ((name == "String") && isString && isString->isLabel()) {
        extra = Serialization::KnobTextExtraSerialization();
    }
    KnobIPtr newKnob;
    std::string error;
    const UserKnobTypeChangeEnum result = changeUserKnobType(_holder, knob, target->first, target->second, allowReset, &newKnob, &error, extra);
    if (result == eUserKnobTypeChangeFailed) {
        PyErr_SetString(PyExc_ValueError, error.c_str());

        return 0;
    }
    if ((result == eUserKnobTypeChangeNeedsReset) || !newKnob) {
        return 0;
    }

    return Effect::createParamWrapperForKnob(newKnob);
} // UserParamHolder::changeParamType

void
UserParamHolder::addRFVKnob(Param* param)
{
    if (!checkIsEditable()) {
        return;
    }
    KnobIPtr knob;
    if (param) {
        knob = param->getLiveKnob();
        if (!knob) {
            return;
        }
    }
    std::string error;
    if (!RFV::canAddAsVariable(_holder, knob, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());

        return;
    }
    PythonUserKnobsUndoGuard undo(_holder);
    if (!RFV::addAsVariable(_holder, knob, &error)) {
        PyErr_SetString(PyExc_ValueError, error.c_str());
    }
}

PageParam*
Effect::getUserPageParam() const
{
    NodePtr node = getLiveNode();

    if (!node || !checkHolderIsEditable(node->getEffectInstance().get())) {
        return 0;
    }
    KnobPagePtr page = node->getEffectInstance()->getOrCreateUserPageKnob();

    assert(page);

    return new PageParam(page);
}

void
UserParamHolder::refreshUserParamsGUI()
{
    if (!checkIsEditable()) {
        return;
    }
    _holder->recreateUserKnobs(false);
}


Roto*
Effect::getRotoContext() const
{
    NodePtr node = getLiveNode();
    RotoCurveContextPtr roto = node ? node->getCurveContext() : RotoCurveContextPtr();

    if (roto) {
        return new Roto(roto);
    }

    return 0;
}

SplineWarpCurves*
Effect::getSplineWarp() const
{
    NodePtr node = getLiveNode();
    SplineWarpContextPtr ctx = node ? std::dynamic_pointer_cast<SplineWarpContext>(node->getCurveContext()) : SplineWarpContextPtr();

    if (ctx) {
        return new SplineWarpCurves(ctx);
    }

    return 0;
}

Tracker*
Effect::getTrackerContext() const
{
    NodePtr node = getLiveNode();
    TrackerContextPtr t = node ? node->getTrackerContext() : TrackerContextPtr();

    if (t) {
        return new Tracker(t);
    }

    return 0;
}

RectD
Effect::getRegionOfDefinition(double time,
                              int view) const
{
    RectD rod;
    NodePtr node = getLiveNode();

    if (!node || !node->getEffectInstance()) {
        return rod;
    }
    U64 hash = node->getHashValue();
    bool isProject;
    StatusEnum stat = node->getEffectInstance()->getRegionOfDefinition_public(hash, time, RenderScale::identity, ViewIdx(view), &rod, &isProject);
    if (stat != eStatusOK) {
        return RectD();
    }

    return rod;
}

void
Effect::setSubGraphEditable(bool editable)
{
    NodePtr node = getLiveNode();

    if (!node) {
        return;
    }
    NodeGroup* isGroup = node->isEffectGroup();
    if (isGroup) {
        isGroup->setSubGraphEditable(editable);
    }
}

std::list<ImageLayer>
Effect::getAvailableLayers(int inputNb) const
{
    std::list<ImageLayer> ret;
    NodePtr node = getLiveNode();

    if (!node) {
        return ret;
    }
    double time(node->getApp()->getTimeLine()->currentFrame());

    std::list<ImageLayerDesc> availComps;
    node->getEffectInstance()->getAvailableLayers(time, ViewIdx(0), inputNb, &availComps);
    ImageLayerDesc::expandColorViews(&availComps);
    for (std::list<ImageLayerDesc>::iterator it = availComps.begin(); it != availComps.end(); ++it) {
        ret.push_back(ImageLayer(*it));
    }

    return ret;
}

namespace {
NodeMetadataConstPtr
getEffectMetadataAt(const NodePtr& node,
                    double time,
                    int view)
{
    if (!node || !node->getEffectInstance()) {
        return NodeMetadataConstPtr();
    }

    return node->getEffectInstance()->getMetadata(time, ViewIdx(view));
}
} // namespace

RectI
Effect::getOutputFormat(double time,
                        int view) const
{
    NodeMetadataConstPtr metadata = getEffectMetadataAt(getLiveNode(), time, view);

    if (!metadata) {
        return RectI();
    }

    return metadata->getOutputFormat();
}

double
Effect::getFrameRate(double time,
                     int view) const
{
    NodeMetadataConstPtr metadata = getEffectMetadataAt(getLiveNode(), time, view);

    if (!metadata) {
        return 24.;
    }

    return metadata->getOutputFrameRate();
}

namespace {
PyObject*
metadataValueToPython(const ImageMetadata::Value& value)
{
    return std::visit([](const auto& v) -> PyObject* {
        using T = std::decay_t<decltype(v)>;

        if constexpr (std::is_same_v<T, int>) {
            return PyLong_FromLong(v);
        } else if constexpr (std::is_same_v<T, double>) {
            return PyFloat_FromDouble(v);
        } else if constexpr (std::is_same_v<T, std::string>) {
            return PyUnicode_FromStringAndSize(v.data(), (Py_ssize_t)v.size());
        } else {
            PyObject* list = PyList_New((Py_ssize_t)v.size());

            if (!list) {
                return NULL;
            }
            Py_ssize_t i = 0;
            for (const auto& element : v) {
                PyObject* item = std::is_same_v<T, std::vector<int>> ? PyLong_FromLong((long)element) : PyFloat_FromDouble((double)element);

                if (!item) {
                    Py_DECREF(list);

                    return NULL;
                }
                PyList_SetItem(list, i++, item);
            }

            return list;
        }
    },
                      value);
}

ImageMetadata
metadataOf(const NodePtr& node,
           double frame,
           int view)
{
    if (!node) {
        return ImageMetadata();
    }

    return getEffectOutputMetadata(node->getEffectInstance(), frame, ViewIdx(view));
}

// An expression evaluated at another frame than the timeline's (getValueAtTime(), a render) must
// read the metadata of that frame, as frame does.
double
defaultMetadataFrame(const Effect& effect)
{
    double time;

    return KnobHelper::getExpressionEvaluationTime(&time) ? time : effect.getCurrentTime();
}
} // namespace

PyObject*
Effect::metadata(const QString& key) const
{
    return metadata(key, defaultMetadataFrame(*this));
}

PyObject*
Effect::metadata(const QString& key,
                 double frame,
                 int view) const
{
    NodePtr node = getLiveNode();

    if (!node) {
        return NULL;
    }
    const ImageMetadata metadata = metadataOf(node, frame, view);
    const ImageMetadata::Value* value = metadata.find(key.toStdString());

    if (!value) {
        Py_RETURN_NONE;
    }

    return metadataValueToPython(*value);
}

QStringList
Effect::metadataKeys() const
{
    return metadataKeys(defaultMetadataFrame(*this));
}

QStringList
Effect::metadataKeys(double frame,
                     int view) const
{
    const ImageMetadata metadata = metadataOf(getLiveNode(), frame, view);
    QStringList keys;

    for (ImageMetadata::const_iterator it = metadata.begin(); it != metadata.end(); ++it) {
        keys.push_back(QString::fromStdString(it->first));
    }

    return keys;
}

void
Effect::addMetadataAsDependencyOf(int fromExprDimension,
                                  Param* param)
{
    NodePtr node = getInternalNode();
    KnobIPtr expressionKnob = param ? param->getInternalKnob() : KnobIPtr();

    if (!node || !expressionKnob) {
        return;
    }
    expressionKnob->addMetadataDependency(fromExprDimension, node);
}

Scene
Effect::scene(int view) const
{
    NodePtr node = getLiveNode();

    if (!node) {
        return Scene();
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    if (!effect || !effect->producesSceneData()) {
        PyErr_Format(PyExc_ValueError, "%s puts out no scene.", node->getScriptName_mt_safe().c_str());

        return Scene();
    }

    return Scene::ofNode(node, view);
}

double
Effect::getPixelAspectRatio(double time,
                            int view) const
{
    NodeMetadataConstPtr metadata = getEffectMetadataAt(getLiveNode(), time, view);

    if (!metadata) {
        return 1.;
    }

    return metadata->getPixelAspectRatio(-1);
}

ImageBitDepthEnum
Effect::getBitDepth(double time,
                    int view) const
{
    NodeMetadataConstPtr metadata = getEffectMetadataAt(getLiveNode(), time, view);

    if (!metadata) {
        return eImageBitDepthFloat;
    }

    return metadata->getBitDepth(-1);
}

void
Effect::setPagesOrder(const QStringList& pages)
{
    NodePtr node = getLiveNode();

    if (!node || !checkHolderIsEditable(node->getEffectInstance().get())) {
        return;
    }
    PythonUserKnobsUndoGuard undo(node->getEffectInstance().get());

    std::list<std::string> order;
    for (QStringList::const_iterator it = pages.begin(); it != pages.end(); ++it) {
        order.push_back( it->toStdString() );
    }
    node->setPagesOrder(order);
}

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT
