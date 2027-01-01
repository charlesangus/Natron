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
#include <functional>
#include <set>
#include <sstream>
#include <utility>

#include "Engine/AppInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/GroupOutput.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewerProcess.h"

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

void
Node::initNodeScriptName(const Serialization::NodeSerialization* serialization, const QString& fixedName)
{
    /*
     If the serialization is not null, we are either pasting a node or loading it from a project.
     */
    NodeCollectionPtr group = getGroup();
    bool isMultiInstanceChild = false;
    if ( !_imp->multiInstanceParentName.empty() ) {
        isMultiInstanceChild = true;
    }

    if (!fixedName.isEmpty()) {

        std::string name = fixedName.toStdString();
        // If the script name is available, use it as is (else we get issue #755).
        // Else look for a similar name by adding a (different) number suffix.
        if (group) {
            name = group->findAvailableNodeName(name, this);
        }
        //This version of setScriptName will not error if the name is invalid or already taken
        setScriptName_no_error_check(name);

    } else if (serialization) {
        adoptSerializedCacheID(serialization->cacheID);
        std::string name = serialization->scriptName;
        // If the serialized script name is available, use it as is (else we get issue #755).
        // Else look for a similar name by adding a (different) number suffix.
        if (group) {
            name = group->findAvailableNodeName(name, this);
        }

        //This version of setScriptName will not error if the name is invalid or already taken
        setScriptName_no_error_check(name);

    } else {
        std::string name;
        QString pluginLabel;
        AppManager::AppTypeEnum appType = appPTR->getAppType();
        if (_imp->plugin) {
            if ( ( appType == AppManager::eAppTypeBackground) ||
                 ( appType == AppManager::eAppTypeGui) ||
                 ( appType == AppManager::eAppTypeInterpreter) ) {
                pluginLabel = _imp->plugin->getLabelWithoutSuffix();
            } else {
                pluginLabel = _imp->plugin->getPluginLabel();
            }
        }
        try {
            if (group) {
                group->initNodeName(isMultiInstanceChild ? _imp->multiInstanceParentName + '_' : pluginLabel.toStdString(), &name);
            } else {
                name = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly( pluginLabel.toStdString() );
            }
        } catch (...) {
        }

        setNameInternal(name.c_str(), false);
    }

    if (serialization) {
        restoreSerializedNodeId(serialization->id);
        restoreSerializedOrigin(serialization->origin.templateKey, serialization->origin.nodeId);
    }
}

std::string
Node::getOriginTemplate() const
{
    QMutexLocker k(&_imp->nameMutex);

    return _imp->originTemplate;
}

std::string
Node::getOriginNode() const
{
    QMutexLocker k(&_imp->nameMutex);

    return _imp->originNode;
}

void
Node::setOrigin(const std::string& templateKey,
                const std::string& templateNodeId)
{
    std::string previousTemplate;
    std::string previousNode;
    {
        QMutexLocker k(&_imp->nameMutex);
        previousTemplate = _imp->originTemplate;
        previousNode = _imp->originNode;
        _imp->originTemplate = templateKey;
        _imp->originNode = templateKey.empty() ? std::string() : templateNodeId;
    }
    if ((previousTemplate == templateKey) && (previousNode == templateNodeId)) {
        return;
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        project->onNodeOriginChanged(shared_from_this(), previousTemplate, previousNode);
    }
}

void
Node::restoreSerializedOrigin(const std::string& templateKey,
                              const std::string& templateNodeId)
{
    if (templateKey.empty()) {
        return;
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project && !project->isLoadingProject()) {
        NodePtr holder = project->findActiveNodeWithOrigin(templateKey, templateNodeId);
        if (holder && (holder.get() != this)) {
            return;
        }
    }
    setOrigin(templateKey, templateNodeId);
}

void
Node::swapIdentity(const NodePtr& a,
                   const NodePtr& b)
{
    if (!a || !b || (a == b)) {
        return;
    }
    const std::string aOriginTemplate = a->getOriginTemplate();
    const std::string aOriginNode = a->getOriginNode();
    const std::string bOriginTemplate = b->getOriginTemplate();
    const std::string bOriginNode = b->getOriginNode();
    {
        // In address order, so two swaps of the same pair never wait on each other.
        QMutex* first = std::min(&a->_imp->nameMutex, &b->_imp->nameMutex, std::less<QMutex*>());
        QMutex* second = std::max(&a->_imp->nameMutex, &b->_imp->nameMutex, std::less<QMutex*>());
        QMutexLocker k1(first);
        QMutexLocker k2(second);
        std::swap(a->_imp->nodeId, b->_imp->nodeId);
    }
    AppInstancePtr app = a->getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        project->onNodeIdsSwapped(a, b);
    }
    if (CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr) {
        exports->onIdentitySwapped(a, b);
    }
    b->setOrigin(aOriginTemplate, aOriginNode);
    a->setOrigin(bOriginTemplate, bOriginNode);
}

void
Node::restoreSerializedNodeId(const std::string& id)
{
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || !project->isLoadingProject() || id.empty()) {
        return;
    }
    const QString nodeName = QString::fromUtf8(getFullyQualifiedName().c_str());
    QString refusal;
    if (!adoptNodeId(id, &refusal)) {
        project->addLoadWarning(tr("%1: %2; the node was given a new ID").arg(nodeName).arg(refusal));
    }
}

bool
Node::adoptNodeId(const std::string& id,
                  QString* refusal)
{
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const std::string current = getNodeId();
    if (id == current) {
        return true;
    }
    if (!isValidNodeId(id)) {
        if (refusal) {
            *refusal = tr("the node ID \"%1\" is not 32 lowercase hex digits").arg(QString::fromUtf8(id.c_str()));
        }

        return false;
    }
    NodePtr holder = project ? project->findNodeHoldingId(id) : NodePtr();
    if (holder && (holder.get() != this)) {
        if (refusal) {
            *refusal = tr("its node ID %1 is already used by %2")
                           .arg(QString::fromUtf8(id.c_str()))
                           .arg(QString::fromUtf8(holder->getFullyQualifiedName().c_str()));
        }

        return false;
    }
    {
        QMutexLocker k(&_imp->nameMutex);
        _imp->nodeId = id;
    }
    if (project) {
        project->onNodeIdChanged(shared_from_this(), current);
    }

    return true;
}

const std::string &
Node::getScriptName() const
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    QMutexLocker l(&_imp->nameMutex);

    return _imp->scriptName;
}

std::string
Node::getScriptName_mt_safe() const
{
    QMutexLocker l(&_imp->nameMutex);

    return _imp->scriptName;
}

static void
prependGroupNameRecursive(const NodePtr& group,
                          std::string& name)
{
    name.insert(0, ".");
    name.insert( 0, group->getScriptName_mt_safe() );
    NodeCollectionPtr hasParentGroup = group->getGroup();
    NodeGroupPtr isGrp = std::dynamic_pointer_cast<NodeGroup>(hasParentGroup);
    if (isGrp) {
        prependGroupNameRecursive(isGrp->getNode(), name);
    }
}

std::string
Node::getFullyQualifiedNameInternal(const std::string& scriptName) const
{
    std::string ret = scriptName;
    NodePtr parent = getParentMultiInstance();

    if (parent) {
        prependGroupNameRecursive(parent, ret);
    } else {
        NodeCollectionPtr hasParentGroup = getGroup();
        NodeGroup* isGrp = dynamic_cast<NodeGroup*>( hasParentGroup.get() );
        if (isGrp) {
            NodePtr grpNode = isGrp->getNode();
            if (grpNode) {
                prependGroupNameRecursive(grpNode, ret);
            }
        }
    }

    return ret;
}

std::string
Node::getFullyQualifiedName() const
{
    return getFullyQualifiedNameInternal( getScriptName_mt_safe() );
}

const std::string&
Node::getLabel() const
{
    return getScriptName();
}

std::string
Node::getLabel_mt_safe() const
{
    return getScriptName_mt_safe();
}

void
Node::setScriptName_no_error_check(const std::string & name)
{
    setNameInternal(name, false);
}

static void
addListeningDimension(const KnobIPtr& knob,
                      int dimension,
                      KnobI::ListenerDimsMap* dependencies)
{
    if ((dimension < 0) || (dimension >= knob->getDimension())) {
        return;
    }
    KnobI::ListenerDimsMap::iterator found = dependencies->find(KnobIWPtr(knob));
    if (found == dependencies->end()) {
        found = dependencies->insert(std::make_pair(KnobIWPtr(knob), std::vector<KnobI::ListenerDim>(knob->getDimension()))).first;
    }
    found->second[dimension].isExpr = true;
    found->second[dimension].isListening = true;
}

// Fills dependencies with the expressions reading knobs of node or of the nodes inside it, and
// metadataDependencies with those reading their metadata.
static void
insertDependenciesRecursive(Node* node,
                            KnobI::ListenerDimsMap* dependencies,
                            KnobI::ListenerDimsMap* metadataDependencies)
{
    const KnobsVec & knobs = node->getKnobs();

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobI::ListenerDimsMap dimDeps;
        knobs[i]->getListeners(dimDeps);
        for (KnobI::ListenerDimsMap::iterator it = dimDeps.begin(); it != dimDeps.end(); ++it) {
            KnobI::ListenerDimsMap::iterator found = dependencies->find(it->first);
            if ( found != dependencies->end() ) {
                if (found->second.size() != it->second.size()) {
                    continue;
                }
                // One knob may list a dimension as a link and another as an expression read.
                for (std::size_t j = 0; j < found->second.size(); ++j) {
                    found->second[j].isExpr |= it->second[j].isExpr;
                    found->second[j].isListening |= it->second[j].isListening;
                }
            } else {
                dependencies->insert(*it);
            }
        }

        // A render-hashed knob reading its own node's metadata is not one of the node's readers.
        for (int d = 0; d < knobs[i]->getDimension(); ++d) {
            std::list<NodePtr> sources;
            knobs[i]->getMetadataDependencies(d, &sources);
            for (std::list<NodePtr>::const_iterator it = sources.begin(); it != sources.end(); ++it) {
                if (it->get() == node) {
                    addListeningDimension(knobs[i], d, metadataDependencies);
                    break;
                }
            }
        }
    }

    std::list<std::pair<KnobIPtr, int>> metadataReaders;
    node->getMetadataReaders(&metadataReaders);
    for (std::list<std::pair<KnobIPtr, int>>::const_iterator it = metadataReaders.begin(); it != metadataReaders.end(); ++it) {
        addListeningDimension(it->first, it->second, metadataDependencies);
    }

    NodeGroup* isGroup = node->isEffectGroup();
    if (isGroup) {
        NodesList nodes = isGroup->getNodes();
        for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
            insertDependenciesRecursive(it->get(), dependencies, metadataDependencies);
        }
    }
}

// The readers of the knobs of the shapes, layers and tracks of node and of the nodes inside it,
// which are not knobs of the node.
static void
insertItemReadersRecursive(Node* node,
                           std::set<KnobIPtr>* readers)
{
    std::vector<KnobIPtr> knobs;
    if (const RotoCurveContextPtr context = node->getCurveContext()) {
        for (const RotoLayerPtr& layer : context->getLayers()) {
            const std::vector<KnobIPtr> own = layer->getItemKnobs();
            knobs.insert(knobs.end(), own.begin(), own.end());
            for (const RotoItemPtr& item : layer->getItems()) {
                const std::vector<KnobIPtr> itemKnobs = item->getItemKnobs();
                knobs.insert(knobs.end(), itemKnobs.begin(), itemKnobs.end());
            }
        }
    }
    if (const TrackerContextPtr context = node->getTrackerContext()) {
        std::vector<TrackMarkerPtr> markers;
        context->getAllMarkers(&markers);
        for (const TrackMarkerPtr& marker : markers) {
            const std::vector<KnobIPtr> markerKnobs = marker->getItemKnobs();
            knobs.insert(knobs.end(), markerKnobs.begin(), markerKnobs.end());
        }
    }
    for (const KnobIPtr& knob : knobs) {
        KnobI::ListenerDimsMap listeners;
        knob->getListeners(listeners);
        for (KnobI::ListenerDimsMap::const_iterator it = listeners.begin(); it != listeners.end(); ++it) {
            if (const KnobIPtr listener = it->first.lock()) {
                readers->insert(listener);
            }
        }
    }

    NodeGroup* isGroup = node->isEffectGroup();
    if (isGroup) {
        NodesList nodes = isGroup->getNodes();
        for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
            insertItemReadersRecursive(it->get(), readers);
        }
    }
}

void
Node::setNameInternal(const std::string& name,
                      bool throwErrors)
{
    std::string oldName = getScriptName_mt_safe();
    std::string fullOldName = getFullyQualifiedName();
    std::string newName = name;
    bool onlySpaces = true;

    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name[i] != '_') {
            onlySpaces = false;
            break;
        }
    }
    if (onlySpaces) {
        QString err = tr("The name must at least contain a character");
        if (throwErrors) {
            throw std::runtime_error(err.toStdString());
        } else {
            LogEntry::LogEntryColor c;
            if (getColor(&c.r, &c.g, &c.b)) {
                c.colorSet = true;
            }
            appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(getFullyQualifiedName().c_str()), QDateTime::currentDateTime(), err, false, c);
            std::cerr << err.toStdString() << std::endl;

            return;
        }
    }

    NodeCollectionPtr collection = getGroup();
    if (collection) {
        if (throwErrors) {
            try {
                collection->checkNodeName(this, name, false, false, &newName);
            } catch (const std::exception& e) {
                LogEntry::LogEntryColor c;
                if (getColor(&c.r, &c.g, &c.b)) {
                    c.colorSet = true;
                }
                appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(getFullyQualifiedName().c_str()), QDateTime::currentDateTime(), QString::fromUtf8( e.what() ), false, c );
                std::cerr << e.what() << std::endl;

                return;
            }
        } else {
            collection->checkNodeName(this, name, false, false, &newName);
        }
    }


    if (oldName == newName) {
        return;
    }


    if ( !newName.empty() ) {
        if ( NATRON_PYTHON_NAMESPACE::isKeyword(newName) ) {
            throw std::runtime_error(newName + " is a Python keyword");
        }
        bool isAttrDefined = false;
        std::string newPotentialQualifiedName = getApp()->getAppIDString() + "." + getFullyQualifiedNameInternal(newName);
        PyObject* obj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(newPotentialQualifiedName, appPTR->getMainModule(), &isAttrDefined);
        Q_UNUSED(obj);
        if (isAttrDefined) {
            std::stringstream ss;
            ss << "A Python attribute with the same name (" << newPotentialQualifiedName << ") already exists.";
            if (throwErrors) {
                throw std::runtime_error( ss.str() );
            } else {
                std::string err = ss.str();
                LogEntry::LogEntryColor c;
                if (getColor(&c.r, &c.g, &c.b)) {
                    c.colorSet = true;
                }
                appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(oldName.c_str()), QDateTime::currentDateTime(), QString::fromUtf8( err.c_str() ), false, c );
                std::cerr << err << std::endl;

                return;
            }
        }
    }

    {
        QMutexLocker l(&_imp->nameMutex);
        _imp->scriptName = newName;
    }
    if (!oldName.empty() && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeRenamed(this);
    }
    // A loop lists its LoopBegins by script name.
    const U64 upstreamStampGeneration = getUpstreamInputEditStampGraphGeneration();
    LoopEnd::onGraphChanged();
    absorbGraphChangeOfOwnSources(upstreamStampGeneration, false);
    std::string fullySpecifiedName = getFullyQualifiedName();

    if (collection) {
        collection->notifyNodeNamesChanged(shared_from_this(), oldName);
        if (!oldName.empty()) {
            // A group labels its inputs, and a kernel group its unnamed ports, by their connectors' names.
            collection->notifyNodeNameChanged(shared_from_this());
        }
    }

    if (collection) {
        if ( !oldName.empty() ) {
            if (fullOldName != fullySpecifiedName) {
                try {
                    setNodeVariableToPython(fullOldName, fullySpecifiedName);
                } catch (const std::exception& e) {
                    qDebug() << e.what();
                }
            }
        } else if (!deferPythonDeclarationToBatch()) {
            NodeCreationStageLog::Scope stage("pythonCallbacks");
            declareNodeVariableToPython(fullySpecifiedName);
        }

        if (_imp->nodeCreated) {
            // Every listener has the name replaced only where it names a node in code: a metadata
            // key or another string may hold it as text that must stay, and a longer name that
            // starts with it (Blur10 for Blur1) is another node.
            KnobI::ListenerDimsMap dependencies;
            KnobI::ListenerDimsMap metadataDependencies;
            insertDependenciesRecursive(this, &dependencies, &metadataDependencies);
            std::set<std::pair<KnobI*, std::size_t>> renamed;
            const auto rename = [&](const KnobI::ListenerDimsMap& listeners, bool exprOnly) {
                for (KnobI::ListenerDimsMap::const_iterator it = listeners.begin(); it != listeners.end(); ++it) {
                    KnobIPtr listener = it->first.lock();
                    if (!listener) {
                        continue;
                    }
                    for (std::size_t d = 0; d < it->second.size(); ++d) {
                        if (!it->second[d].isListening || (exprOnly && !it->second[d].isExpr)) {
                            continue;
                        }
                        if (renamed.insert(std::make_pair(listener.get(), d)).second) {
                            listener->replaceNodeNameInExpressionCode((int)d, oldName, newName);
                        }
                    }
                }
            };
            rename(metadataDependencies, false);
            rename(dependencies, true);
            if (!oldName.empty() && !_imp->pythonDeclarationDeferred) {
                // After the listeners: one naming this node by its old name has its text renamed.
                redefineKnobsExpressionFunctions();
            }
            if (!oldName.empty()) {
                // An expression naming the new name was invalid until now.
                getApp()->recheckInvalidExpressions();
            }
            AppInstancePtr app = getApp();
            if (app && !app->getProject()->isLoadingProject()) {
                std::set<std::string> names;
                names.insert(oldName);
                names.insert(newName);
                app->recheckInvalidExpressionsReferencing(names);
            }
            if (!oldName.empty()) {
                // Every listener, whatever its record says: the records merged above lose which
                // dimensions read, and each knob knows its own targets.
                std::set<KnobIPtr> readers;
                for (KnobI::ListenerDimsMap::const_iterator it = dependencies.begin(); it != dependencies.end(); ++it) {
                    if (const KnobIPtr listener = it->first.lock()) {
                        readers.insert(listener);
                    }
                }
                insertItemReadersRecursive(this, &readers);
                for (const KnobIPtr& listener : readers) {
                    if (KnobHelper* const reader = dynamic_cast<KnobHelper*>(listener.get())) {
                        reader->notifyReadTargetsRenamed(*this, fullOldName, fullySpecifiedName);
                    }
                }
            }
        }
    }

    // A rename, not the node's first name: the effect may keep state derived from its name.
    if (!oldName.empty() && _imp->effect) {
        try {
            _imp->effect->onScriptNameChanged(fullySpecifiedName);
        } catch (const std::exception& e) {
            qDebug() << e.what();
        }
        LoopEnd::onLoopBeginRenamed(shared_from_this(), oldName);
    }

    if (!oldName.empty() && collection && _imp->nodeCreated) {
        ViewerProcess::onNodeRenamed(getApp(), fullOldName, fullySpecifiedName);
    }

    QString qnewName = QString::fromUtf8( newName.c_str() );
    Q_EMIT scriptNameChanged(qnewName);
} // Node::setNameInternal

void
Node::setScriptName(const std::string& name)
{
    std::string newName;

    if ( getGroup() ) {
        getGroup()->checkNodeName(this, name, false, true, &newName);
    } else {
        newName = name;
    }
    if ( NATRON_PYTHON_NAMESPACE::isKeyword(newName) ) {
        throw std::runtime_error(newName + " is a Python keyword");
    }

    //We do not allow setting the script-name of output nodes because we rely on it with NatronRenderer
    if ( dynamic_cast<GroupOutput*>( _imp->effect.get() ) ) {
        throw std::runtime_error( tr("Changing the script-name of an Output node is not a valid operation.").toStdString() );

        return;
    }


    setNameInternal(newName, true);
}

NATRON_NAMESPACE_EXIT
