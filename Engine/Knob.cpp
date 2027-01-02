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
#undef Py_LIMITED_API  // Needed for PyRun_SimpleString, PyRun_String, Py_NoUserSiteDirectory
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Knob.h"
#include "KnobImpl.h"

#include <algorithm> // min, max
#include <atomic>
#include <cassert>
#include <cctype> // isspace
#include <chrono>
#include <cmath> // floor
#include <cstddef>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QDataStream>
#include <QDateTime>
#include <QByteArray>
#include <QCoreApplication>
#include <QThread>
#include <QDebug>

#include <ofxNatron.h>

#include "Global/GlobalDefines.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/Curve.h"
#include "Engine/DockablePanelI.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/Hash64.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobDriver.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobGuiI.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Scene/SceneExpressionQuery.h"
#include "Engine/Project.h"
#include "Engine/PyCurveNet.h"
#include "Engine/PyRFV.h"
#include "Engine/RFV.h"
#include "Engine/RenderContext.h"
#include "Engine/StringAnimationManager.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/Transform.h"
#include "Engine/UndoGesture.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

namespace {
// An expression's result is cached under the time it was evaluated for, so the knobs it reads
// without a time (getValue()) must read at that time, not at the timeline's frame or at the time
// of an enclosing render, or the cached result belongs to another frame.
thread_local double tExpressionTime = 0.;
thread_local int tExpressionTimeDepth = 0;

class ExpressionTimeScope {
    const double _previous;

public:
    explicit ExpressionTimeScope(double time)
        : _previous(tExpressionTime)
    {
        tExpressionTime = time;
        ++tExpressionTimeDepth;
    }

    ~ExpressionTimeScope()
    {
        tExpressionTime = _previous;
        --tExpressionTimeDepth;
    }
};

// Metadata reads registered by all expressions; while there are none, no hash folds another
// node's through a knob, and the walks looking for such folds are skipped.
std::atomic<int> gExpressionMetadataDependencies { 0 };

// Lets a node keep what it gathered from KnobHelper::appendHashedMetadataSources() until an edit
// able to alter it moves this. Starts past the 0 of a node not yet filled.
std::atomic<U64> gHashedMetadataSourcesGeneration { 1 };

// Moves when a Python name an expression function is reached by may stop leading to it: a node
// renamed or deleted, or a parameter removed from Python. A kept function is used only while the
// generation it was resolved under is current.
std::atomic<U64> gExpressionFunctionsGeneration { 1 };
std::atomic<U64> gExpressionFunctionsResolved { 0 };
std::atomic<U64> gExpressionScriptsRun { 0 };
std::atomic<U64> gExpressionEvaluations { 0 };
std::atomic<U64> gExpressionResultStoresDroppedByGeneration { 0 };
std::atomic<U64> gExpressionResultStoresDroppedByBindings { 0 };
std::atomic<U64> gExpressionResultClears { 0 };
} // anon namespace

using std::make_pair; using std::pair;

KnobSignalSlotHandler::KnobSignalSlotHandler(const KnobIPtr& knob)
    : QObject()
    , k(knob)
{
}

void
KnobSignalSlotHandler::onAnimationRemoved(ViewSpec view,
                                          int dimension)
{
    getKnob()->onAnimationRemoved(view, dimension);
}

void
KnobSignalSlotHandler::onMasterKeyFrameSet(double time,
                                           ViewSpec view,
                                           int dimension,
                                           int reason,
                                           bool added)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>( sender() );

    assert(handler);
    KnobIPtr master = handler->getKnob();

    getKnob()->clone(master.get(), dimension);
    Q_EMIT keyFrameSet(time, view, dimension, reason, added);
}

void
KnobSignalSlotHandler::onMasterKeyFrameRemoved(double time,
                                               ViewSpec view,
                                               int dimension,
                                               int reason)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>( sender() );

    assert(handler);
    KnobIPtr master = handler->getKnob();

    getKnob()->clone(master.get(), dimension);
    Q_EMIT keyFrameRemoved(time, view, dimension, reason);
}

void
KnobSignalSlotHandler::onMasterKeyFrameMoved(ViewSpec view,
                                             int dimension,
                                             double oldTime,
                                             double newTime)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>( sender() );

    assert(handler);
    KnobIPtr master = handler->getKnob();

    getKnob()->clone(master.get(), dimension);
    Q_EMIT keyFrameMoved(view, dimension, oldTime, newTime);
}

void
KnobSignalSlotHandler::onMasterAnimationRemoved(ViewSpec view,
                                                int dimension)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>( sender() );

    assert(handler);
    KnobIPtr master = handler->getKnob();

    getKnob()->clone(master.get(), dimension);
    Q_EMIT animationRemoved(view, dimension);
}

/***************** KNOBI**********************/

bool
KnobI::slaveTo(int dimension,
               const KnobIPtr & other,
               int otherDimension,
               bool ignoreMasterPersistence)
{
    return slaveToInternal(dimension, other, otherDimension, eValueChangedReasonNatronInternalEdited, ignoreMasterPersistence);
}

static KnobIPtr
findMaster(const KnobIPtr & knob,
           const NodesList & allNodes,
           const std::string& masterNodeNameFull,
           const std::string& masterNodeName,
           const std::string& masterTrackName,
           const std::string& masterKnobName,
           const std::map<std::string, std::string>& oldNewScriptNamesMapping)
{
    ///we need to cycle through all the nodes of the project to find the real master
    NodePtr masterNode;

    qDebug() << "Link slave/master for" << knob->getName().c_str() << "restoring linkage" << masterNodeNameFull.c_str() << '|' << masterNodeName.c_str()  << '/' << masterTrackName.c_str() << '/' << masterKnobName.c_str();

    /*
       When copy pasting, the new node copied has a script-name different from what is inside the serialization because 2
       nodes cannot co-exist with the same script-name. We keep in the map the script-names mapping.
       oldNewScriptNamesMapping is set in NodeGraphPrivate::pasteNode()
     */
    std::string masterNodeNameToFind = masterNodeName;
    std::string masterNodeNameFullToFind = masterNodeNameFull;
    {
        std::map<std::string, std::string>::const_iterator foundMapping = oldNewScriptNamesMapping.find(masterNodeName);
        if ( foundMapping != oldNewScriptNamesMapping.end() ) {
            // found it!
            // first, replace the last past of the full name
            if (!masterNodeNameFull.empty()) {
                std::size_t found = masterNodeNameFullToFind.find_last_of('.');
                if (found != std::string::npos && masterNodeNameFullToFind.substr(found+1) == masterNodeName) {
                    masterNodeNameFullToFind = masterNodeNameFullToFind.substr(0, found+1) + foundMapping->second;
                }
            }
            // then update masterNodeNameToFind
            masterNodeNameToFind = foundMapping->second;
        }
    }
    // The following is probably useless: NodeGraphPrivate::pasteNode() only uses the node name, not the fully qualified name.
    // Let us still do that check.
    {
        std::map<std::string, std::string>::const_iterator foundMapping = oldNewScriptNamesMapping.find(masterNodeNameFull.empty() ? masterNodeName : masterNodeNameFull);
        if ( foundMapping != oldNewScriptNamesMapping.end() ) {
            masterNodeNameFullToFind = foundMapping->second;
        }
    }
    if (masterNodeNameFullToFind.empty()) {
        masterNodeNameFullToFind = masterNodeNameToFind;
    }
    for (NodesList::const_iterator it2 = allNodes.begin(); it2 != allNodes.end(); ++it2) {
        if ( (*it2)->getFullyQualifiedName() == masterNodeNameFullToFind ) {
            masterNode = *it2;
            break;
        }
    }
    if (!masterNode) {
        qDebug() << "Link slave/master for" << knob->getName().c_str() << "could not find master node" << masterNodeNameFullToFind.c_str() << "trying without the group name (Natron project files before 2.3.16)...";

        for (NodesList::const_iterator it2 = allNodes.begin(); it2 != allNodes.end(); ++it2) {
            if ( (*it2)->getScriptName() == masterNodeNameToFind ) {
                masterNode = *it2;
                qDebug() << "Got node" << (*it2)->getFullyQualifiedName().c_str();
                break;
            }
        }
    }
    if (!masterNode) {
        qDebug() << "Link slave/master for" << knob->getName().c_str() << "could not find master node" << masterNodeNameFullToFind.c_str() << '|' << masterNodeNameToFind.c_str();

        return KnobIPtr();
    }

    if ( !masterTrackName.empty() ) {
        TrackerContextPtr context = masterNode->getTrackerContext();
        if (context) {
            TrackMarkerPtr masterTrack = context->getMarkerByName(masterTrackName);
            if (!masterTrack) {
                qDebug() << "Link slave/master for" << knob->getName().c_str() << "could not find track" << masterNodeNameToFind.c_str() << '/' << masterTrackName.c_str();
            } else {
                KnobIPtr masterKnob = masterTrack->getKnobByName(masterKnobName);
                if (!masterKnob) {
                    qDebug() << "Link slave/master for" << knob->getName().c_str() << "cound not find knob in track" << masterNodeNameToFind.c_str()  << '/' << masterTrackName.c_str() << '/' << masterKnobName.c_str();
                }
                return masterKnob;
            }
        }
    } else {
        ///now that we have the master node, find the corresponding knob
        const std::vector<KnobIPtr> & otherKnobs = masterNode->getKnobs();
        for (std::size_t j = 0; j < otherKnobs.size(); ++j) {
            // The other knob doesn't need to be persistent (it may be a pushbutton)
            if (otherKnobs[j]->getName() == masterKnobName) {
                return otherKnobs[j];
            }
        }
        qDebug() << "Link slave/master for" << knob->getName().c_str() << "cound not find knob" << masterNodeNameToFind.c_str()  << '/' << masterTrackName.c_str() << '/' << masterKnobName.c_str();
    }

    qDebug() << "Link slave/master for" << knob->getName().c_str() << "failed to restore linkage" << masterNodeNameFullToFind.c_str() << '|' << masterNodeNameToFind.c_str()  << '/' << masterTrackName.c_str() << '/' << masterKnobName.c_str();

    return KnobIPtr();
}

/*
 * The one-way links a file may hold are those a subsystem makes between knobs of separate nodes, which
 * nothing recreates when the node is created: the Tracker's "Export" with "Link" slaves the CornerPin or
 * Transform it creates to knobs of the Tracker node. Every other one-way link is either recreated with
 * its node (the Tracker's internal nodes, which are not saved), kept by its own holder's serialization
 * (Roto items, tracks), never saved (MultiInstance), or a user link, which is a link group.
 */
bool
KnobI::isSavedOneWayLinkMaster(const KnobIPtr& master)
{
    EffectInstance* effect = dynamic_cast<EffectInstance*>(master->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();

    return node && node->getTrackerContext();
}

void
KnobI::restoreLinks(const NodesList& allNodes,
                    const std::map<std::string, std::string>& oldNewScriptNamesMapping,
                    bool throwOnFailure,
                    std::vector<std::string>* missingTargets)
{
    KnobIPtr thisKnob = shared_from_this();
    for (std::vector<Link>::const_iterator l = _links.begin(); l != _links.end(); ++l) {
        KnobIPtr linkedKnob = findMaster(thisKnob, allNodes, l->nodeNameFull, l->nodeName, l->trackName, l->knobName, oldNewScriptNamesMapping);
        if (!linkedKnob) {
            if (throwOnFailure) {
                throw std::runtime_error(std::string("KnobI::restoreLinks(): Could not restore link to node/knob/track ") + l->nodeName + '/' + l->knobName + '/' + l->trackName);
            }
            if (missingTargets) {
                const std::string& nodeName = l->nodeNameFull.empty() ? l->nodeName : l->nodeNameFull;
                missingTargets->push_back(nodeName + '.' + (l->trackName.empty() ? std::string() : l->trackName + '.') + l->knobName);
            }
            continue;
        }
        if (linkedKnob == thisKnob) {
            qDebug() << "Link for" << getName().c_str()
            << "failed to restore the following linkage:"
            << "node=" << l->nodeName.c_str()
            << "knob=" << l->knobName.c_str()
            << "track=" << l->trackName.c_str()
            << "because it returned the same Knob. Probably a pre-2.3.16 project with Group clones";
            if (throwOnFailure) {
                throw std::runtime_error(std::string("KnobI::restoreLinks(): Could not restore link to node/knob/track ") + l->nodeName + '/' + l->knobName + '/' + l->trackName + " because it returned the same Knob. Probably a pre-2.3.16 project with Group clones.");
            } else {
                continue;
            }
       } else if (l->dimension == -1) {
            setKnobAsAliasOfThis(linkedKnob, true);
       } else if (isSavedOneWayLinkMaster(linkedKnob)) {
           assert(l->slaveDimension >= 0);
           slaveTo(l->slaveDimension, linkedKnob, l->dimension);
       } else {
           qDebug() << "Link for" << getName().c_str() << "to" << l->nodeName.c_str() << '/' << l->knobName.c_str()
                    << "is a one-way link no part of Natron saves: links between knobs are link groups";
       }
    }
    _links.clear();
}

void
KnobI::onKnobSlavedTo(int dimension,
                      const KnobIPtr &  other,
                      int otherDimension)
{
    slaveToInternal(dimension, other, otherDimension, eValueChangedReasonUserEdited, false);
}

void
KnobI::unSlave(int dimension,
               bool copyState)
{
    unSlaveInternal(dimension, eValueChangedReasonNatronInternalEdited, copyState);
}

void
KnobI::onKnobUnSlaved(int dimension)
{
    unSlaveInternal(dimension, eValueChangedReasonUserEdited, true);
}

void
KnobI::removeAnimation(ViewSpec view,
                       int dimension)
{
    if ( canAnimate() ) {
        removeAnimationWithReason(view, dimension, eValueChangedReasonNatronInternalEdited);
    }
}

void
KnobI::onAnimationRemoved(ViewSpec view,
                          int dimension)
{
    if ( canAnimate() ) {
        removeAnimationWithReason(view, dimension, eValueChangedReasonUserEdited);
    }
}

KnobPagePtr
KnobI::getTopLevelPage() const
{
    KnobIPtr parentKnob = getParentKnob();
    KnobIPtr parentKnobTmp = parentKnob;

    while (parentKnobTmp) {
        KnobIPtr parent = parentKnobTmp->getParentKnob();
        if (!parent) {
            break;
        } else {
            parentKnobTmp = parent;
        }
    }

    ////find in which page the knob should be
    KnobPagePtr isTopLevelParentAPage = std::dynamic_pointer_cast<KnobPage>(parentKnobTmp);

    return isTopLevelParentAPage;
}

/***********************************KNOB HELPER******************************************/

///for each dimension, the dimension of the master this dimension is linked to, and a pointer to the master
typedef std::vector<std::pair<int, KnobIWPtr> > MastersMap;

///a curve for each dimension
typedef std::vector<CurvePtr> CurvesMap;

// The knobs a dimension was told to depend on (see KnobHelper::setReadDependencies()).
struct ReadTargets {
    struct Target {
        KnobIWPtr knob;
        int dimension;
        bool present; //< registered as a dependency, as neither it nor its node is deleted
        std::string itemPath; //< of the item it belongs to, when registered
    };

    std::vector<Target> targets;
    std::vector<QMetaObject::Connection> connections; //< to the nodes holding the targets

    void disconnectNodes()
    {
        for (const QMetaObject::Connection& connection : connections) {
            QObject::disconnect(connection);
        }
        connections.clear();
    }

    ~ReadTargets()
    {
        disconnectNodes();
    }
};

struct Expr
{
    std::string expression; //< the one modified by Natron
    std::string originalExpression; //< the one input by the user
    std::string exprInvalid;
    bool hasRet;
    ///The list of pair<knob, dimension> dpendencies for an expression
    std::list<std::pair<KnobIWPtr, int> > dependencies;

    // Nodes whose output metadata the expression reads. Metadata is not a knob, so these are
    // node-level edges: each node lists this knob among its metadata readers.
    std::list<NodeWPtr> metadataDependencies;

    // The curve nodes the expression reads through curveNet(), each with the pin read that keeps
    // it cooking. Only the main thread changes it, as the handles must die there.
    struct CurveRead {
        NodeWPtr source;
        CurveNetReadPins::ReaderPtr reader;
        std::shared_ptr<CurveNetReadPins::Handle> handle;
    };
    std::vector<CurveRead> curveReads;

    // Set when the expression reads the metadata of a node whose hash already folds this knob's
    // node's, or reads curves through curveNet() that depend on this knob: the expression is then
    // refused rather than evaluated.
    std::string readCycle;

    // The function the expression is evaluated by, so that an evaluation calls it rather than
    // compiling a script. A strong reference, only touched with the GIL held.
    PyObject* function;
    U64 functionGeneration;

    // Python the holder evaluates itself, whose reads are this dimension's dependencies while it
    // has no expression (see KnobHelper::setReadDependencyExpression()).
    std::string readDependencyExpression;

    // Null unless the dimension was given targets, which readDependencyExpression excludes. Only
    // the main thread changes it.
    std::unique_ptr<ReadTargets> readTargets;

    // The deactivated nodes, with the names they had, that alone made the expression invalid. Its
    // text, function and listeners were left as they were, so once they are all back under those
    // names nothing needs to run again.
    std::vector<std::pair<NodeWPtr, std::string>> missingNodes;

    Expr()
        : expression()
        , originalExpression()
        , exprInvalid()
        , hasRet(false)
        , function(0)
        , functionGeneration(0)
    {
    }
};

struct KnobHelperPrivate
{
    KnobHelper* publicInterface;

    // Detaching and re-adding a knob on the main thread rewrite this while render threads read it.
    std::atomic<KnobHolder*> holder;

    // Set once on the main thread and never cleared. holderLifetime is written before the release store
    // of holderLifetimeOwner, so a reader that acquires a non-null owner sees it complete, even when
    // the backfill runs after the knob already names its holder.
    // holderLifetimeOwner is the holder holderLifetime references, which the knob may have left since.
    std::atomic<KnobHolder*> holderLifetimeOwner { nullptr };
    std::weak_ptr<KnobHolder> holderLifetime;
    mutable QMutex labelMutex;
    std::string label; //< the text label that will be displayed  on the GUI
    std::string iconFilePath[2]; //< an icon to replace the label (one when checked, one when unchecked, for toggable buttons)
    std::string name; //< the knob can have a name different than the label displayed on GUI.
    //By default this is the same as label but can be set by calling setName().
    std::string originalName; //< the original name passed to setName() by the user

    // Gui related stuff
    bool newLine;
    bool addSeparator;
    int itemSpacing;

    // If this knob is supposed to be visible in the Viewer UI, this is the index at which it should be positioned
    int inViewerContextAddSeparator;
    int inViewerContextItemSpacing;
    int inViewerContextAddNewLine;
    std::string inViewerContextLabel;
    bool inViewerContextHasShortcut;
    KnobIWPtr parentKnob;
    mutable QMutex stateMutex; // protects IsSecret defaultIsSecret secretLocked enabled
    bool IsSecret, defaultIsSecret, secretLocked, inViewerContextSecret;
    std::vector<bool> enabled, defaultEnabled;
    bool CanUndo;
    QMutex evaluateOnChangeMutex;
    bool evaluateOnChange; //< if true, a value change will never trigger an evaluation
    bool IsPersistent; //will it be serialized?
    bool ReadByRenders; // can a render read its value?
    std::string tooltipHint;
    bool hintIsMarkdown;
    bool isAnimationEnabled;
    int dimension;
    /* the keys for a specific dimension*/
    CurvesMap curves;

    ////curve links
    ///A slave link CANNOT be master at the same time (i.e: if _slaveLinks[i] != NULL  then _masterLinks[i] == NULL )
    mutable QReadWriteLock mastersMutex; //< protects _masters & ignoreMasterPersistence & listeners
    MastersMap masters; //from what knob is slaved each curve if any
    // As everHadExpression, for masters.
    std::atomic<bool> everHadMaster { false };
    bool ignoreMasterPersistence; //< when true masters will not be serialized

    //Used when this knob is an alias of another knob. The other knob is set in "slaveForAlias"
    KnobIPtr slaveForAlias;

    // For each dimension, the two-way link group it is in, linked or not.
    mutable QMutex linkGroupsMutex;
    std::vector<KnobLinkGroupPtr> linkGroups;

    ///This is a list of all the knobs that have expressions/links to this knob.
    KnobI::ListenerDimsMap listeners;
    mutable QMutex animationLevelMutex;
    std::vector<AnimationLevelEnum> animationLevel; //< indicates for each dimension whether it is static/interpolated/onkeyframe
    bool declaredByPlugin; //< was the knob declared by a plug-in or added by Natron
    bool dynamicallyCreated; //< true if the knob was dynamically created by the user (either via python or via the gui)
    bool userKnob; //< true if it was created by the user and should be put into the "User" page

    ///Pointer to the ofx param overlay interact
    OfxParamOverlayInteractPtr customInteract;

    ///Pointer to the knobGui interface if it has any
    KnobGuiIWPtr gui;

    // Outlives the knob GUI, which a panel destroys and rebuilds whenever it recreates its knobs.
    bool dimensionsUnfoldedInGui;
    bool dimensionsInRowsInGui;
    bool hasDimensionsFoldState;
    mutable QMutex mustCloneGuiCurvesMutex;
    /// Set to true if gui curves were modified by the user instead of the real internal curves.
    /// If true then when finished rendering, the knob should clone the guiCurves into the internal curves.
    std::vector<bool> mustCloneGuiCurves;
    /// Whether anything but a link group write changed the GUI curve: only such a change is pushed back
    /// to the link groups when the GUI curve is copied to the internal one.
    std::vector<bool> guiCurveChangedOutsideLink;
    /// The thread writing a link group's curve to this knob, if one is.
    QThread* linkCurveWriter;
    std::vector<bool> mustCloneInternalCurves;

    ///Used by deQueueValuesSet to know whether we should clear expressions results or not
    std::vector<bool> mustClearExprResults;

    ///A blind handle to the ofx param, needed for custom overlay interacts
    void* ofxParamHandle;

    ///This is to deal with multi-instance effects such as the Tracker: instance specifics knobs are
    ///not shared between instances whereas non instance specifics are shared.
    bool isInstanceSpecific;
    std::vector<std::string> dimensionNames;
    mutable QMutex expressionMutex;
    std::vector<Expr> expressions;
    // Lets every value read skip the mutex on the many knobs that never had an expression. Never
    // cleared, so a reader needs no order between it and an expression being removed.
    std::atomic<bool> everHadExpression { false };
    mutable QMutex lastRandomHashMutex;
    mutable U32 lastRandomHash;

    ///Used to prevent recursive calls for expressions
    std::shared_ptr<TLSHolder<KnobHelper::KnobTLSData> > tlsData;
    mutable QMutex hasModificationsMutex;
    std::vector<bool> hasModifications;
    mutable QMutex valueChangedBlockedMutex;
    int valueChangedBlocked; // protected by valueChangedBlockedMutex
    int listenersNotificationBlocked; // protected by valueChangedBlockedMutex
    bool isClipPreferenceSlave;

    // Bumped by every invalidation. A memo is only valid for the generation read before its
    // computation started, so a change racing with a computation is never hidden by it.
    std::atomic<U64> contentGeneration;
    std::shared_ptr<std::atomic<U64>> contentGenerationObserver;
    mutable QMutex itemOwnerMutex; // protects itemOwner
    std::weak_ptr<KnobItemOwner> itemOwner;
    std::atomic<bool> hashExempt;
    mutable QMutex hashNamespaceMutex; // protects hashNamespace
    std::string hashNamespace;
    mutable QMutex contentHashMutex; // protects the 3 members below
    mutable std::vector<U64> contentDimensionHashes;
    mutable U64 contentHashesGeneration;
    mutable bool contentHashesValid;
    mutable QMutex contextReadSourcesMutex; // protects contextReadSources
    std::vector<ContextReadSourcePtr> contextReadSources;
    // Lets the read-set walk skip the mutex on the many knobs without a source.
    std::atomic<bool> hasContextReadSources { false };
    mutable QMutex driversMutex; // protects drivers
    std::vector<KnobDriverPtr> drivers;
    // Lets every value read skip the mutex on the many knobs without a driver.
    std::atomic<bool> hasDrivers { false };
    mutable QMutex valueOverridesMutex; // protects valueOverrides
    std::vector<KnobValueOverridePtr> valueOverrides;
    // Lets every value read skip the mutex on the many knobs without an override.
    std::atomic<bool> hasValueOverrides { false };
    mutable QMutex rfvReadsMutex; // protects the 2 members below
    // What the expressions read of the rfv object (see KnobHelper::getRFVExpressionReads()), and
    // the source registered with those reads, null while they are empty.
    RenderContextReadSet rfvReads;
    ContextReadSourcePtr rfvReadSource;
    mutable QMutex valueContextMemoMutex; // protects the 3 members below
    mutable U64 valueContextMemoGeneration = 0;
    mutable RenderContextReadSetConstPtr valueContextMemoReads; // null until computed
    mutable U64 valueContextMemoContentHash = 0;

    KnobHelperPrivate(KnobHelper* publicInterface_,
                      KnobHolder* holder_,
                      int dimension_,
                      const std::string& label_,
                      bool declaredByPlugin_)
        : publicInterface(publicInterface_)
        , holder(holder_)
        , labelMutex()
        , label(label_)
        , iconFilePath()
        , name(label_.c_str())
        , originalName(label_.c_str())
        , newLine(true)
        , addSeparator(false)
        , itemSpacing(0)
        , inViewerContextAddSeparator(false)
        , inViewerContextItemSpacing(5)
        , inViewerContextAddNewLine(false)
        , inViewerContextLabel()
        , inViewerContextHasShortcut(false)
        , parentKnob()
        , stateMutex()
        , IsSecret(false)
        , defaultIsSecret(false)
        , secretLocked(false)
        , inViewerContextSecret(false)
        , enabled(dimension_)
        , defaultEnabled(dimension_)
        , CanUndo(true)
        , evaluateOnChangeMutex()
        , evaluateOnChange(true)
        , IsPersistent(true)
        , ReadByRenders(true)
        , tooltipHint()
        , hintIsMarkdown(false)
        , isAnimationEnabled(true)
        , dimension(dimension_)
        , curves(dimension_)
        , mastersMutex()
        , masters(dimension_)
        , ignoreMasterPersistence(false)
        , slaveForAlias()
        , linkGroupsMutex()
        , linkGroups(dimension_)
        , listeners()
        , animationLevelMutex()
        , animationLevel(dimension_)
        , declaredByPlugin(declaredByPlugin_)
        , dynamicallyCreated(false)
        , userKnob(false)
        , customInteract()
        , gui()
        , dimensionsUnfoldedInGui(false)
        , dimensionsInRowsInGui(false)
        , hasDimensionsFoldState(false)
        , mustCloneGuiCurvesMutex()
        , mustCloneGuiCurves()
        , guiCurveChangedOutsideLink()
        , linkCurveWriter(NULL)
        , mustCloneInternalCurves()
        , mustClearExprResults()
        , ofxParamHandle(0)
        , isInstanceSpecific(false)
        , dimensionNames(dimension_)
        , expressionMutex()
        , expressions()
        , lastRandomHash(0)
        , tlsData()
        , hasModificationsMutex()
        , hasModifications()
        , valueChangedBlockedMutex()
        , valueChangedBlocked(0)
        , listenersNotificationBlocked(0)
        , isClipPreferenceSlave(false)
        , contentGeneration(0)
        , hashExempt(false)
        , contentHashMutex()
        , contentDimensionHashes()
        , contentHashesGeneration(0)
        , contentHashesValid(false)
    {
        tlsData = std::make_shared<TLSHolder<KnobHelper::KnobTLSData> >();
        if (holder_ && !holder_->canKnobsAnimate()) {
            isAnimationEnabled = false;
        }
        adoptHolderLifetime(holder_);

        mustCloneGuiCurves.resize(dimension);
        guiCurveChangedOutsideLink.resize(dimension);
        mustCloneInternalCurves.resize(dimension);
        mustClearExprResults.resize(dimension);
        expressions.resize(dimension);
        drivers.resize(dimension);
        valueOverrides.resize(dimension);
        hasModifications.resize(dimension);
        for (int i = 0; i < dimension_; ++i) {
            defaultEnabled[i] = enabled[i] = true;
            mustCloneGuiCurves[i] = false;
            guiCurveChangedOutsideLink[i] = false;
            mustCloneInternalCurves[i] = false;
            mustClearExprResults[i] = false;
            hasModifications[i] = false;
        }
    }

    void parseListenersFromExpression(int dimension);

    // Registers what expression reads as dependencies of the dimension. readOnly is for a source
    // the knob never evaluates: it is not run, a read that fails to resolve is skipped, and any
    // failure registers less rather than throwing.
    void parseListenersFromExpression(int dimension, const std::string& expression, bool readOnly);

    // Has every project variable the expression reads of rfv (see KnobHelper::getRFVExpressionReads())
    // listened to by this knob's dimension, once.
    void registerRFVListeners(int dimension, const std::string& expression);

    // Has every project variable reads names listened to by this knob's dimension, once.
    void registerRFVListeners(int dimension, const RenderContextReadSet& reads);

    // registerRFVListeners() for the variable the dimension's driver falls back to, if any.
    void registerDriverRFVListeners(int dimension);

    // Declares the siblings the expression names: in its code only when namesInCodeOnly, else also
    // in its strings and comments, where the parse for listeners finds the parameters read too.
    std::string declarePythonVariables(bool addTab, int dimension, const std::string& expression, bool namesInCodeOnly);

    void adoptHolderLifetime(KnobHolder* owner)
    {
        if (holderLifetimeOwner.load(std::memory_order_relaxed) || !owner) {
            return;
        }
        std::weak_ptr<KnobHolder> lifetime = owner->getLifetimeReference();
        if (lifetime.expired()) {
            return;
        }
        holderLifetime = std::move(lifetime);
        holderLifetimeOwner.store(owner, std::memory_order_release);
    }

    // The holder, and when a shared pointer owns it the reference that keeps it alive. A holder whose
    // last owner let go is reported as none.
    struct HeldHolder {
        KnobHolder* holder = 0;
        KnobHolderPtr pin;
    };

    HeldHolder pinHolder() const
    {
        HeldHolder held;
        KnobHolder* h = holder.load(std::memory_order_acquire);

        if (!h) {
            return held;
        }
        KnobHolder* owner = holderLifetimeOwner.load(std::memory_order_acquire);
        if (!owner) {
            held.holder = h;

            return held;
        }
        if (h == owner) {
            held.pin = holderLifetime.lock();
            if (held.pin) {
                held.holder = h;

                return held;
            }
            // A new effect may have been allocated where the knob's first one was freed. Only a
            // registered, still owned effect is accepted, so a dying holder stays reported as none.
            KnobHolder* registered = 0;
            EffectInstancePtr effect = EffectInstance::lockHolder(*publicInterface, &registered);
            if (effect) {
                held.holder = registered;
                held.pin = std::move(effect);
            }

            return held;
        }
        held.pin = EffectInstance::lockHolder(*publicInterface, &held.holder);

        return held;
    }

    bool shouldUseGuiCurve() const
    {
        const HeldHolder held = pinHolder();
        if (!held.holder) {
            return false;
        }

        return !held.holder->isSetValueCurrentlyPossible() && gui.lock();
    }

    NodePtr pinHolderNode() const
    {
        const HeldHolder held = pinHolder();
        const EffectInstance* effect = dynamic_cast<const EffectInstance*>(held.holder);

        return effect ? effect->getNode() : NodePtr();
    }
};

KnobHelper::KnobHelper(KnobHolder* holder,
                       const std::string &label,
                       int dimension,
                       bool declaredByPlugin)
    : _signalSlotHandler()
    , _imp( new KnobHelperPrivate(this, holder, dimension, label, declaredByPlugin) )
{
}

KnobHelper::~KnobHelper()
{
    leaveAllLinkGroups();
    std::size_t metadataDependencies = 0;
    for (std::size_t i = 0; i < _imp->expressions.size(); ++i) {
        metadataDependencies += _imp->expressions[i].metadataDependencies.size();
    }
    gExpressionMetadataDependencies.fetch_sub((int)metadataDependencies);
    KnobHelper::moveHashedMetadataSourcesGeneration();
    // Once Python is finalized its objects are gone with it.
    if (Py_IsInitialized()) {
        bool holdsFunction = false;
        for (std::size_t i = 0; i < _imp->expressions.size(); ++i) {
            holdsFunction |= (_imp->expressions[i].function != 0);
        }
        if (holdsFunction) {
            PythonGILLocker pgl;
            for (std::size_t i = 0; i < _imp->expressions.size(); ++i) {
                Py_CLEAR(_imp->expressions[i].function);
            }
        }
    }
}

void
KnobHelper::setHolder(KnobHolder* holder)
{
    KnobHolder* previous = _imp->holder.exchange(holder, std::memory_order_acq_rel);

    // A holder-wide memo trusts only its own knobs' invalidations, so both holders re-check.
    if (previous) {
        previous->bumpKnobsContentGeneration(this);
    }
    if (holder) {
        holder->bumpKnobsContentGeneration(this);
    }
}

void
KnobHelper::incrementExpressionRecursionLevel() const
{
    KnobDataTLSPtr tls = _imp->tlsData->getOrCreateTLSData();

    assert(tls);
    ++tls->expressionRecursionLevel;
}

void
KnobHelper::decrementExpressionRecursionLevel() const
{
    KnobDataTLSPtr tls = _imp->tlsData->getTLSData();

    assert(tls);
    assert(tls->expressionRecursionLevel > 0);
    --tls->expressionRecursionLevel;
}

bool
KnobHelper::isExpressionEvaluating(int dimension,
                                   ViewIdx view) const
{
    KnobDataTLSPtr tls = _imp->tlsData->getTLSData();

    if (!tls) {
        return false;
    }
    if (tls->expressionRecursionLevel > 0) {
        return true;
    }

    return std::find(tls->evaluating.begin(), tls->evaluating.end(), std::make_pair(dimension, (int)view)) != tls->evaluating.end();
}

void
KnobHelper::beginExpressionEvaluation(int dimension,
                                      ViewIdx view) const
{
    KnobDataTLSPtr tls = _imp->tlsData->getOrCreateTLSData();

    assert(tls);
    tls->evaluating.push_back(std::make_pair(dimension, (int)view));
}

void
KnobHelper::endExpressionEvaluation(int dimension,
                                    ViewIdx view) const
{
    KnobDataTLSPtr tls = _imp->tlsData->getTLSData();

    assert(tls);
    assert(!tls->evaluating.empty() && (tls->evaluating.back() == std::make_pair(dimension, (int)view)));
    Q_UNUSED(dimension);
    Q_UNUSED(view);
    tls->evaluating.pop_back();
}

namespace {

// The node a link group member belongs to: the node of its effect, or the tracker node of a track's knob.
NodePtr
linkMemberNode(const KnobI* knob)
{
    KnobHolder* holder = knob ? knob->getHolder() : 0;

    if (EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder)) {
        return isEffect->getNode();
    }
    if (TrackMarker* isMarker = dynamic_cast<TrackMarker*>(holder)) {
        TrackerContextPtr context = isMarker->getContext();

        return context ? context->getNode() : NodePtr();
    }

    return NodePtr();
}

// The node whose changes a reader of knob follows: the one of linkMemberNode(), or the node of
// the item the knob belongs to.
NodePtr
readTargetNode(const KnobI* knob)
{
    if (const NodePtr node = linkMemberNode(knob)) {
        return node;
    }
    const std::shared_ptr<KnobItemOwner> owner = KnobHelper::getItemOwner(knob);

    return owner ? owner->getItemNode() : NodePtr();
}

// Whether knob can be read: neither it, the item it belongs to nor their node is deleted.
bool
isReadTargetPresent(const KnobI* knob)
{
    KnobHolder* holder = knob ? knob->getHolder() : 0;
    const std::shared_ptr<KnobItemOwner> owner = KnobHelper::getItemOwner(knob);

    if (!holder && !owner) {
        return false;
    }
    if (owner) {
        const NodePtr node = owner->getItemNode();

        return node && node->isActivated() && owner->isItemInNode();
    }
    if (!dynamic_cast<EffectInstance*>(holder) && !dynamic_cast<TrackMarker*>(holder)) {
        return true;
    }
    const NodePtr node = linkMemberNode(knob);

    return node && node->isActivated();
}

// The item path of the item knob belongs to while it is part of its node, else empty.
std::string
readTargetItemPath(const KnobI* knob)
{
    const std::shared_ptr<KnobItemOwner> owner = KnobHelper::getItemOwner(knob);

    return (owner && owner->isItemInNode()) ? owner->getItemPath() : std::string();
}

bool
isNodeInside(NodePtr node,
             const Node& enclosing)
{
    while (node) {
        if (node.get() == &enclosing) {
            return true;
        }
        const NodeCollectionPtr collection = node->getGroup();
        NodeGroup* group = dynamic_cast<NodeGroup*>(collection.get());
        node = group ? group->getNode() : NodePtr();
    }

    return false;
}

// Adds the nodes of the live members of the link groups of the knob's given dimension (or of all of
// them for -1), the knob's own node included, to nodes.
void
collectLinkGroupNodes(const KnobI& knob,
                      int dimension,
                      NodesList* nodes)
{
    for (int i = 0; i < knob.getDimension(); ++i) {
        if ((dimension != -1) && (i != dimension)) {
            continue;
        }
        KnobLinkGroupPtr group = knob.getLinkGroup(i);
        if (!group) {
            continue;
        }
        std::vector<KnobLinkGroup::Member> members = group->getMembers();
        for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
            KnobIPtr member = it->knob.lock();
            NodePtr node = linkMemberNode(member.get());
            if (node && (std::find(nodes->begin(), nodes->end(), node) == nodes->end())) {
                nodes->push_back(node);
            }
        }
    }
}

void
emitNodesLinksChanged(const NodesList& nodes)
{
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        Q_EMIT(*it)->linksChanged();
    }
}

} // anon namespace

void
KnobHelper::deleteKnob()
{
    // The badges and link lines of every node that shared a group with this knob change.
    NodesList linkedNodes;
    collectLinkGroupNodes(*this, -1, &linkedNodes);

    // An alias of this knob, or the knob this one is an alias of, becomes an ordinary knob that keeps its value.
    KnobIPtr thisShared = shared_from_this();
    KnobsVec aliases = getAliasesOfThis();
    for (KnobsVec::const_iterator it = aliases.begin(); it != aliases.end(); ++it) {
        (*it)->setKnobAsAliasOfThis(thisShared, false);
    }
    KnobIPtr aliasMaster = getAliasMaster();
    if (aliasMaster) {
        setKnobAsAliasOfThis(aliasMaster, false);
    }

    // Before the expressions are cleared below, or the clearing would reach the linked knobs.
    leaveAllLinkGroups();
    emitNodesLinksChanged(linkedNodes);

    KnobI::ListenerDimsMap listenersCpy = _imp->listeners;
    std::vector<std::pair<KnobIPtr, int>> targetReaders;

    for (ListenerDimsMap::iterator it = listenersCpy.begin(); it != listenersCpy.end(); ++it) {
        KnobIPtr knob = it->first.lock();
        if (!knob) {
            continue;
        }
        KnobIPtr aliasKnob = knob->getAliasMaster();
        if (aliasKnob.get() == this) {
            knob->setKnobAsAliasOfThis(aliasKnob, false);
        }
        KnobHelper* isHelper = dynamic_cast<KnobHelper*>(knob.get());
        bool readsTargets = false;
        for (int i = 0; isHelper && !readsTargets && (i < knob->getDimension()); ++i) {
            readsTargets = isHelper->hasReadTargets(i);
        }
        for (int i = 0; i < knob->getDimension(); ++i) {
            if (isHelper) {
                // Restoring the nodes it was missing would not bring this parameter back.
                {
                    QMutexLocker k(&isHelper->_imp->expressionMutex);
                    isHelper->_imp->expressions[i].missingNodes.clear();
                }
                // While this knob still has its holder: unregistering reaches the listener's
                // holder with this knob as the master.
                isHelper->removeExpressionDependencies(i, this);
                if (isHelper->dropReadTarget(i, this)) {
                    targetReaders.push_back(std::make_pair(knob, i));
                }
            }
            if (readsTargets && knob->getExpression(i).empty()) {
                // There is no expression to flag, and nothing would ever clear the error.
                knob->unSlave(i, false);
                continue;
            }
            knob->setExpressionInvalid( i, false, tr("%1: parameter does not exist").arg( QString::fromUtf8( getName().c_str() ) ).toStdString() );
            knob->unSlave(i, false);
        }
    }
    for (std::vector<std::pair<KnobIPtr, int>>::const_iterator it = targetReaders.begin(); it != targetReaders.end(); ++it) {
        KnobHelper* reader = dynamic_cast<KnobHelper*>(it->first.get());
        reader->notifyReadDependenciesChanged(it->second, eKnobReadDependencyDeleted, std::string(), std::string());
    }

    // A master lists this knob as a listener until it is unslaved, as clearing the expressions below
    // does for their sources.
    for (int i = 0; i < getDimension(); ++i) {
        // Held until unSlave() returns: the master may otherwise expire while it is being detached.
        const std::pair<int, KnobIPtr> master = getMaster(i);
        if (master.second) {
            unSlave(i, false);
        }
    }

    KnobHolder* holder = getHolder();

    for (int i = 0; i < getDimension(); ++i) {
        std::unique_ptr<ReadTargets> targets;
        {
            QMutexLocker k(&_imp->expressionMutex);
            targets.swap(_imp->expressions[i].readTargets);
        }
        clearExpression(i, true);
    }

    resetParent();

    if (holder) {
        KnobGroup* isGrp =  dynamic_cast<KnobGroup*>(this);
        KnobPage* isPage = dynamic_cast<KnobPage*>(this);
        if (isGrp) {
            KnobsVec children = isGrp->getChildren();
            for (KnobsVec::iterator it = children.begin(); it != children.end(); ++it) {
                holder->deleteKnob(it->get(), true);
            }
        } else if (isPage) {
            KnobsVec children = isPage->getChildren();
            for (KnobsVec::iterator it = children.begin(); it != children.end(); ++it) {
                holder->deleteKnob(it->get(), true);
            }
        }

        EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
        if (effect) {
            if ( useHostOverlayHandle() ) {
                effect->getNode()->removePositionHostOverlay(this);
            }
            effect->getNode()->removeParameterFromPython( getName() );
        }
    }
    _signalSlotHandler.reset();
} // KnobHelper::deleteKnob

void
KnobHelper::setKnobGuiPointer(const KnobGuiIPtr& ptr)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->gui = ptr;
}

KnobGuiIPtr
KnobHelper::getKnobGuiPointer() const
{
    return _imp->gui.lock();
}

bool
KnobHelper::getAllDimensionVisible() const
{
    if ( getKnobGuiPointer() ) {
        return getKnobGuiPointer()->getAllDimensionsVisible();
    }

    return true;
}

void
KnobHelper::setDimensionsUnfoldedInGui(bool unfolded)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->dimensionsUnfoldedInGui = unfolded;
    if (!unfolded) {
        _imp->dimensionsInRowsInGui = false;
    }
    _imp->hasDimensionsFoldState = true;
}

void
KnobHelper::setDimensionsInRowsInGui(bool inRows)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->dimensionsInRowsInGui = inRows;
    if (inRows) {
        _imp->dimensionsUnfoldedInGui = true;
    }
    _imp->hasDimensionsFoldState = true;
}

bool
KnobHelper::getDimensionsInRowsInGui() const
{
    return _imp->dimensionsInRowsInGui;
}

bool
KnobHelper::getDimensionsUnfoldedInGui() const
{
    return _imp->dimensionsUnfoldedInGui;
}

bool
KnobHelper::hasDimensionsFoldState() const
{
    return _imp->hasDimensionsFoldState;
}

void
KnobHelper::restoreDimensionsUnfoldedInGui(bool unfolded,
                                           bool inRows)
{
    setDimensionsUnfoldedInGui(unfolded);
    setDimensionsInRowsInGui(unfolded && inRows);
    if (_signalSlotHandler) {
        _signalSlotHandler->s_dimensionsFoldStateRestored();
    }
}

#ifdef DEBUG
void
KnobHelper::debugHook()
{
    assert(true);
}

#endif

bool
KnobHelper::isDeclaredByPlugin() const
{
    return _imp->declaredByPlugin;
}

void
KnobHelper::setAsInstanceSpecific()
{
    _imp->isInstanceSpecific = true;
}

bool
KnobHelper::isInstanceSpecific() const
{
    return _imp->isInstanceSpecific;
}

void
KnobHelper::setDynamicallyCreated()
{
    _imp->dynamicallyCreated = true;
}

bool
KnobHelper::isDynamicallyCreated() const
{
    return _imp->dynamicallyCreated;
}

void
KnobHelper::setAsUserKnob(bool b)
{
    _imp->userKnob = b;
    _imp->dynamicallyCreated = b;
    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
    if (b && holder && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(holder, this);
    }
}

bool
KnobHelper::isUserKnob() const
{
    return _imp->userKnob;
}

void
KnobHelper::populate()
{
    KnobIPtr thisKnob = shared_from_this();
    KnobSignalSlotHandlerPtr handler = std::make_shared<KnobSignalSlotHandler>(thisKnob);

    setSignalSlotHandler(handler);

    KnobColor* isColor = dynamic_cast<KnobColor*>(this);
    KnobSeparator* isSep = dynamic_cast<KnobSeparator*>(this);
    KnobPage* isPage = dynamic_cast<KnobPage*>(this);
    KnobGroup* isGrp = dynamic_cast<KnobGroup*>(this);
    if (isPage || isGrp) {
        _imp->evaluateOnChange = false;
    }
    if (isSep) {
        _imp->IsPersistent = false;
    }
    for (int i = 0; i < _imp->dimension; ++i) {
        _imp->enabled[i] = true;
        if ( canAnimate() ) {
            _imp->curves[i] = std::make_shared<Curve>(this, i);
        }
        _imp->animationLevel[i] = eAnimationLevelNone;
        _imp->dimensionNames[i] = defaultKnobDimensionName(isColor != NULL, i);
    }
} // KnobHelper::populate

std::string
defaultKnobDimensionName(bool isColor,
                         int dimension)
{
    static const char* const kXYZW[] = { "x", "y", "z", "w" };
    static const char* const kRGBA[] = { "r", "g", "b", "a" };

    if ((dimension < 0) || (dimension > 3)) {
        return std::string();
    }

    return isColor ? kRGBA[dimension] : kXYZW[dimension];
}

std::string
KnobHelper::getDimensionName(int dimension) const
{
    assert( dimension < (int)_imp->dimensionNames.size() && dimension >= 0);

    return _imp->dimensionNames[dimension];
}

void
KnobHelper::setDimensionName(int dim,
                             const std::string & name)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->dimensionNames[dim] = name;
    if (_signalSlotHandler) {
        _signalSlotHandler->s_dimensionNameChanged(dim);
    }
}

template <typename T>
const std::string &
Knob<T>::typeName() const
{
    static std::string knobNoTypeName("NoType");

    return knobNoTypeName;
}

template <typename T>
bool
Knob<T>::canAnimate() const
{
    return false;
}

static void
invalidateMarkersOfEffect(KnobHolder* holder)
{
    if (!dynamic_cast<EffectInstance*>(holder)) {
        return;
    }
    AppInstancePtr app = holder->getApp();
    if (app) {
        app->invalidateNodeKeyframeIndicators();
    }
}

void
KnobHelper::setSignalSlotHandler(const KnobSignalSlotHandlerPtr & handler)
{
    _signalSlotHandler = handler;
}

namespace {
// The curve editor and dope sheet are the user's hands on keys; every other curve change is
// the host's own.
ValueChangedReasonEnum
valueReasonOfCurveChange(CurveChangeReason reason)
{
    switch (reason) {
    case eCurveChangeReasonCurveEditor:
    case eCurveChangeReasonDopeSheet:

        return eValueChangedReasonUserEdited;
    default:

        return eValueChangedReasonNatronInternalEdited;
    }
}
} // namespace

void
KnobHelper::deleteValuesAtTime(CurveChangeReason curveChangeReason,
                               const std::list<double>& times,
                               ViewSpec view,
                               int dimension, bool copyCurveValueAtTimeToInternalValue)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(curveChangeReason))) {
        return;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return;
    }
    if ( ( dimension > (int)_imp->curves.size() ) || (dimension < 0) ) {
        throw std::invalid_argument("KnobHelper::deleteValueAtTime(): Dimension out of range");
    }

    if ( times.empty() ) {
        return;
    }

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return;
    }
    CurvePtr curve;
    bool useGuiCurve = _imp->shouldUseGuiCurve();
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }

    assert(curve);

    // We are about to remove the last keyframe, ensure that the internal value of the knob is the one of the animation
    if (copyCurveValueAtTimeToInternalValue) {
        copyValuesFromCurve(dimension);
    }

    try {
        for (std::list<double>::const_iterator it = times.begin(); it != times.end(); ++it) {
            curve->removeKeyFrameWithTime(*it);
        }
    } catch (const std::exception & e) {
        //qDebug() << e.what();
    }

    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        assert(guiCurve);
        for (std::list<double>::const_iterator it = times.begin(); it != times.end(); ++it) {
            guiCurve->removeKeyFrameWithTime(*it);
        }
    }

    invalidateTimelineMarkers();

    //virtual portion
    for (std::list<double>::const_iterator it = times.begin(); it != times.end(); ++it) {
        keyframeRemoved_virtual(dimension, *it);
    }

    ValueChangedReasonEnum reason = eValueChangedReasonNatronInternalEdited;

    if (!useGuiCurve) {
        checkAnimationLevel(view, dimension);
        evaluateValueChange(dimension, *times.begin(), view, reason);
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(curveChangeReason, view, dimension);
    }


    if (_signalSlotHandler /* && reason != eValueChangedReasonUserEdited*/) {
        _signalSlotHandler->s_multipleKeyFramesRemoved(times, view, dimension, (int)reason);
    }
} // KnobHelper::deleteValuesAtTime

void
KnobHelper::deleteValueAtTime(CurveChangeReason curveChangeReason,
                              double time,
                              ViewSpec view,
                              int dimension, bool copyCurveValueAtTimeToInternalValue)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(curveChangeReason))) {
        return;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return;
    }
    if ( ( dimension > (int)_imp->curves.size() ) || (dimension < 0) ) {
        throw std::invalid_argument("KnobHelper::deleteValueAtTime(): Dimension out of range");
    }

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return;
    }

    CurvePtr curve;
    bool useGuiCurve = _imp->shouldUseGuiCurve();
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }

    assert(curve);

    // We are about to remove the last keyframe, ensure that the internal value of the knob is the one of the animation
    if (copyCurveValueAtTimeToInternalValue) {
        copyValuesFromCurve(dimension);
    }


    try {
        curve->removeKeyFrameWithTime(time);
    } catch (const std::exception & e) {
        //qDebug() << e.what();
    }

    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        assert(guiCurve);
        guiCurve->removeKeyFrameWithTime(time);
    }


    //virtual portion
    keyframeRemoved_virtual(dimension, time);

    ValueChangedReasonEnum reason = eValueChangedReasonNatronInternalEdited;

    if (!useGuiCurve) {
        checkAnimationLevel(view, dimension);
        evaluateValueChange(dimension, time, view, reason);
    }
    invalidateTimelineMarkers();

    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(curveChangeReason, view, dimension);
    }


    if (_signalSlotHandler /* && reason != eValueChangedReasonUserEdited*/) {
        _signalSlotHandler->s_keyFrameRemoved(time, view, dimension, (int)reason);
    }
} // KnobHelper::deleteValueAtTime

void
KnobHelper::onKeyFrameRemoved(double time,
                              ViewSpec view,
                              int dimension,
                              bool copyCurveValueAtTimeToInternalValue)
{
    deleteValueAtTime(eCurveChangeReasonInternal, time, view, dimension, copyCurveValueAtTimeToInternalValue);
}

bool
KnobHelper::moveValuesAtTime(CurveChangeReason reason,
                             ViewSpec view,
                             int dimension,
                             double dt,
                             double dv,
                             std::vector<KeyFrame>* keyframes)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(reason))) {
        return false;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    assert(keyframes);
    assert( QThread::currentThread() == qApp->thread() );
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    /*
       We write on the "GUI" curve if the engine is either:
       - using it
       - is still marked as different from the "internal" curve
     */

    bool useGuiCurve = _imp->shouldUseGuiCurve();

    for (std::size_t i = 0; i < keyframes->size(); ++i) {
        if ( !moveValueAtTimeInternal(useGuiCurve, (*keyframes)[i].getTime(), view, dimension, dt, dv, &(*keyframes)[i]) ) {
            return false;
        }
    }


    if (!useGuiCurve) {
        evaluateValueChange(dimension, getCurrentTime(), view, eValueChangedReasonNatronInternalEdited);
    } else {
        setGuiCurveHasChanged(view, dimension, true);
    }
    //notify that the gui curve has changed to redraw it
    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(reason, view, dimension);
    }

    return true;
}

bool
KnobHelper::moveValueAtTimeInternal(bool useGuiCurve,
                                    double time,
                                    ViewSpec view,
                                    int dimension,
                                    double dt,
                                    double dv,
                                    KeyFrame* newKey)
{
    CurvePtr curve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
    }
    assert(curve);

    if ( !curve->moveKeyFrameValueAndTime(time, dt, dv, newKey) ) {
        return false;
    }
    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        assert(guiCurve);
        guiCurve->moveKeyFrameValueAndTime(time, dt, dv, 0);
    }


    ///Make sure string animation follows up
    AnimatingKnobStringHelper* isString = dynamic_cast<AnimatingKnobStringHelper*>(this);
    std::string v;
    if (isString) {
        isString->stringFromInterpolatedValue(time, view, &v);
    }
    keyframeRemoved_virtual(dimension, time);
    if (isString) {
        double ret;
        isString->stringToKeyFrameValue(newKey->getTime(), view, v, &ret);
    }

    invalidateTimelineMarkers();

    if (_signalSlotHandler) {
        _signalSlotHandler->s_keyFrameMoved( view, dimension, time, newKey->getTime() );
    }

    return true;
}

bool
KnobHelper::moveValueAtTime(CurveChangeReason reason,
                            double time,
                            ViewSpec view,
                            int dimension,
                            double dt,
                            double dv,
                            KeyFrame* newKey)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(reason))) {
        return false;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    assert( QThread::currentThread() == qApp->thread() );
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    /*
       We write on the "GUI" curve if the engine is either:
       - using it
       - is still marked as different from the "internal" curve
     */
    bool useGuiCurve = _imp->shouldUseGuiCurve();

    KeyFrame localKey;
    if (!newKey) {
        newKey = &localKey;
    }
    if ( !moveValueAtTimeInternal(useGuiCurve, time, view, dimension, dt, dv, newKey) ) {
        return false;
    }

    if (!useGuiCurve) {
        evaluateValueChange(dimension, newKey->getTime(), view, eValueChangedReasonNatronInternalEdited);
    } else {
        setGuiCurveHasChanged(view, dimension, true);
    }
    //notify that the gui curve has changed to redraw it
    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(reason, view, dimension);
    }

    return true;
}

bool
KnobHelper::transformValuesAtTime(CurveChangeReason curveChangeReason,
                                  ViewSpec view,
                                  int dimension,
                                  const Transform::Matrix3x3& matrix,
                                  std::vector<KeyFrame>* keyframes)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(curveChangeReason))) {
        return false;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    assert( QThread::currentThread() == qApp->thread() );
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    bool useGuiCurve = _imp->shouldUseGuiCurve();

    for (std::size_t i = 0; i < keyframes->size(); ++i) {
        if ( !transformValueAtTimeInternal(useGuiCurve, (*keyframes)[i].getTime(), view, dimension, matrix, &(*keyframes)[i]) ) {
            return false;
        }
    }

    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(curveChangeReason, view, dimension);
    }

    if (!useGuiCurve) {
        evaluateValueChange(dimension, getCurrentTime(), view,  eValueChangedReasonNatronInternalEdited);
    } else {
        setGuiCurveHasChanged(view, dimension, true);
    }

    return true;
}

bool
KnobHelper::transformValueAtTimeInternal(bool useGuiCurve,
                                         double time,
                                         ViewSpec view,
                                         int dimension,
                                         const Transform::Matrix3x3& matrix,
                                         KeyFrame* newKey)
{
    CurvePtr curve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
    }
    assert(curve);

    KeyFrame k;
    int keyindex = curve->keyFrameIndex(time);
    if (keyindex == -1) {
        return false;
    }

    bool gotKey = curve->getKeyFrameWithIndex(keyindex, &k);
    if (!gotKey) {
        return false;
    }

    Transform::Point3D p;
    p.x = k.getTime();
    p.y = k.getValue();
    p.z = 1;

    p = Transform::matApply(matrix, p);


    if ( curve->areKeyFramesValuesClampedToIntegers() ) {
        p.y = std::floor(p.y + 0.5);
    } else if ( curve->areKeyFramesValuesClampedToBooleans() ) {
        p.y = p.y < 0.5 ? 0 : 1;
    }

    ///Make sure string animation follows up
    AnimatingKnobStringHelper* isString = dynamic_cast<AnimatingKnobStringHelper*>(this);
    std::string v;
    if (isString) {
        isString->stringFromInterpolatedValue(k.getValue(), view, &v);
    }
    keyframeRemoved_virtual(dimension, time);
    if (isString) {
        double ret;
        isString->stringToKeyFrameValue(p.x, view, v, &ret);
    }


    try {
        const KeyFrame moved = curve->setKeyFrameValueAndTime(p.x, p.y, keyindex, NULL);
        if (newKey) {
            *newKey = moved;
        }
    } catch (...) {
        return false;
    }

    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        try {
            guiCurve->setKeyFrameValueAndTime(p.x, p.y, keyindex, NULL);
        } catch (...) {
            return false;
        }
    }

    invalidateTimelineMarkers();

    if (_signalSlotHandler) {
        _signalSlotHandler->s_keyFrameMoved(view, dimension, time, p.x);
    }

    return true;
} // KnobHelper::transformValueAtTimeInternal

bool
KnobHelper::transformValueAtTime(CurveChangeReason curveChangeReason,
                                 double time,
                                 ViewSpec view,
                                 int dimension,
                                 const Transform::Matrix3x3& matrix,
                                 KeyFrame* newKey)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(curveChangeReason))) {
        return false;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    assert( QThread::currentThread() == qApp->thread() );
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }


    bool useGuiCurve = _imp->shouldUseGuiCurve();

    if ( !transformValueAtTimeInternal(useGuiCurve, time, view, dimension, matrix, newKey) ) {
        return false;
    }

    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(curveChangeReason, view, dimension);
    }

    if (!useGuiCurve) {
        evaluateValueChange(dimension, getCurrentTime(), view,  eValueChangedReasonNatronInternalEdited);
    } else {
        setGuiCurveHasChanged(view, dimension, true);
    }

    return true;
}

void
KnobHelper::cloneCurve(ViewSpec view,
                       int dimension,
                       const Curve& curve)
{
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );
    CurvePtr thisCurve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    bool useGuiCurve = _imp->shouldUseGuiCurve();
    if (!useGuiCurve) {
        thisCurve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        thisCurve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }
    assert(thisCurve);

    if (_signalSlotHandler) {
        _signalSlotHandler->s_animationAboutToBeRemoved(view, dimension);
        _signalSlotHandler->s_animationRemoved(view, dimension);
    }
    animationRemoved_virtual(dimension);
    thisCurve->clone(curve);
    invalidateTimelineMarkers();
    if (!useGuiCurve) {
        evaluateValueChange(dimension, getCurrentTime(), view,  eValueChangedReasonNatronInternalEdited);
        guiCurveCloneInternalCurve(eCurveChangeReasonInternal, view, dimension, eValueChangedReasonNatronInternalEdited);
    }

    if (_signalSlotHandler) {
        std::list<double> keysList;
        KeyFrameSet keys = thisCurve->getKeyFrames_mt_safe();
        for (KeyFrameSet::iterator it = keys.begin(); it != keys.end(); ++it) {
            keysList.push_back( it->getTime() );
        }
        if ( !keysList.empty() ) {
            _signalSlotHandler->s_multipleKeyFramesSet(keysList, view, dimension, (int)eValueChangedReasonNatronInternalEdited);
        }
    }
}

bool
KnobHelper::setInterpolationAtTime(CurveChangeReason reason,
                                   ViewSpec view,
                                   int dimension,
                                   double time,
                                   KeyframeTypeEnum interpolation,
                                   KeyFrame* newKey)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(reason))) {
        return false;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    assert( QThread::currentThread() == qApp->thread() );
    assert( dimension >= 0 && dimension < (int)_imp->curves.size() );

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    CurvePtr curve;
    bool useGuiCurve = _imp->shouldUseGuiCurve();
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }
    assert(curve);

    int keyIndex = curve->keyFrameIndex(time);
    if (keyIndex == -1) {
        return false;
    }

    const KeyFrame changed = curve->setKeyFrameInterpolation(interpolation, keyIndex);
    if (newKey) {
        *newKey = changed;
    }

    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        assert(guiCurve);
        guiCurve->setKeyFrameInterpolation(interpolation, keyIndex);
    }

    if (!useGuiCurve) {
        evaluateValueChange(dimension, time, view, eValueChangedReasonNatronInternalEdited);
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(reason, view, dimension);
    }

    if (_signalSlotHandler) {
        _signalSlotHandler->s_keyFrameInterpolationChanged(time, view, dimension);
    }

    return true;
}

bool
KnobHelper::setTangentsAtTime(CurveChangeReason reason,
                              ViewSpec view,
                              int dimension,
                              double time,
                              const KeyTangents& tangents,
                              KeyFrame* newKey)
{
    if (refusesDrivenEdit(dimension, valueReasonOfCurveChange(reason))) {
        return false;
    }
    assert( QThread::currentThread() == qApp->thread() );
    if ( ( dimension > (int)_imp->curves.size() ) || (dimension < 0) ) {
        throw std::invalid_argument("KnobHelper::setTangentsAtTime(): Dimension out of range");
    }

    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    CurvePtr curve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    bool useGuiCurve = _imp->shouldUseGuiCurve();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }

    assert(curve);

    int keyIndex = curve->keyFrameIndex(time);
    if (keyIndex == -1) {
        return false;
    }

    KeyFrame current;
    curve->getKeyFrameWithIndex(keyIndex, &current);
    const KeyframeTypeEnum interp = ((current.getInterpolation() == eKeyframeTypeBroken) || (tangents.left != tangents.right)) ? eKeyframeTypeBroken : eKeyframeTypeFree;

    // The interpolation goes first: leaving Free or Broken would reset the weights.
    curve->setKeyFrameInterpolation(interp, keyIndex);
    KeyFrame k = curve->setKeyFrameTangents(tangents.left, tangents.right, tangents.leftWeight, tangents.rightWeight, keyIndex);

    if (!useGuiCurve && hasGui) {
        CurvePtr guiCurve = hasGui->getCurve(view, dimension);
        assert(guiCurve);
        guiCurve->setKeyFrameInterpolation(interp, keyIndex);
        guiCurve->setKeyFrameTangents(tangents.left, tangents.right, tangents.leftWeight, tangents.rightWeight, keyIndex);
    }

    if (newKey) {
        *newKey = k;
    }

    if (!useGuiCurve) {
        evaluateValueChange(dimension, time, view, eValueChangedReasonNatronInternalEdited);
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_redrawGuiCurve(reason, view, dimension);
    }

    if (_signalSlotHandler) {
        _signalSlotHandler->s_derivativeMoved(time, view, dimension);
    }

    return true;
} // KnobHelper::setTangentsAtTime

void
KnobHelper::removeAnimationWithReason(ViewSpec view,
                                      int dimension,
                                      ValueChangedReasonEnum reason)
{
    if (refusesDrivenEdit(dimension, reason)) {
        return;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return;
    }
    assert(0 <= dimension);
    if ( (dimension < 0) || ( (int)_imp->curves.size() <= dimension ) ) {
        throw std::invalid_argument("KnobHelper::removeAnimationWithReason(): Dimension out of range");
    }


    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return;
    }

    CurvePtr curve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    bool useGuiCurve = _imp->shouldUseGuiCurve();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }

    if ( _signalSlotHandler && (reason != eValueChangedReasonUserEdited) ) {
        _signalSlotHandler->s_animationAboutToBeRemoved(view, dimension);
    }

    copyValuesFromCurve(dimension);

    assert(curve);
    if (curve) {
        curve->clearKeyFrames();
    }
    invalidateTimelineMarkers();

    if ( _signalSlotHandler && (reason != eValueChangedReasonUserEdited) ) {
        _signalSlotHandler->s_animationRemoved(view, dimension);
    }

    animationRemoved_virtual(dimension);

    if (!useGuiCurve) {
        //virtual portion
        evaluateValueChange(dimension, getCurrentTime(), view, reason);
        guiCurveCloneInternalCurve(eCurveChangeReasonInternal, view, dimension, reason);
    } else {
        if (_signalSlotHandler) {
            _signalSlotHandler->s_redrawGuiCurve(eCurveChangeReasonInternal, view, dimension);
        }
    }
} // KnobHelper::removeAnimationWithReason

void
KnobHelper::clearExpressionsResultsIfNeeded(std::map<int, ValueChangedReasonEnum>& modifiedDimensions)
{
    QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);

    for (int i = 0; i < getDimension(); ++i) {
        if (_imp->mustClearExprResults[i]) {
            clearExpressionsResults(i);
            _imp->mustClearExprResults[i] = false;
            modifiedDimensions.insert( std::make_pair(i, eValueChangedReasonNatronInternalEdited) );
        }
    }
}

void
KnobHelper::cloneInternalCurvesIfNeeded(std::map<int, ValueChangedReasonEnum>& modifiedDimensions)
{
    std::vector<int> dimensions;
    {
        QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
        for (int i = 0; i < getDimension(); ++i) {
            if (_imp->mustCloneInternalCurves[i]) {
                _imp->mustCloneInternalCurves[i] = false;
                dimensions.push_back(i);
            }
        }
    }
    // Unlocked: the clone emits redrawGuiCurve, whose slots may read this knob's clone flags.
    for (std::vector<int>::const_iterator it = dimensions.begin(); it != dimensions.end(); ++it) {
        guiCurveCloneInternalCurve(eCurveChangeReasonInternal, ViewIdx(0), *it, eValueChangedReasonNatronInternalEdited);
        modifiedDimensions.insert(std::make_pair(*it, eValueChangedReasonNatronInternalEdited));
    }
}

void
KnobHelper::setInternalCurveHasChanged(ViewSpec /*view*/,
                                       int dimension,
                                       bool changed)
{
    QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);

    _imp->mustCloneInternalCurves[dimension] = changed;
}

void
KnobHelper::cloneGuiCurvesIfNeeded(std::map<int, ValueChangedReasonEnum>& modifiedDimensions)
{
    if ( !canAnimate() ) {
        return;
    }

    QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
    for (int i = 0; i < getDimension(); ++i) {
        if (_imp->mustCloneGuiCurves[i]) {
            CurvePtr curve = _imp->curves[i];
            assert(curve);
            KnobGuiIPtr hasGui = getKnobGuiPointer();
            CurvePtr guicurve;
            if (hasGui) {
                guicurve = hasGui->getCurve(ViewIdx(0), i);
                assert(guicurve);
                curve->clone(*guicurve);
                invalidateTimelineMarkers();
            }

            _imp->mustCloneGuiCurves[i] = false;

            // A curve only link groups wrote already matches their state, so it is not pushed back.
            const ValueChangedReasonEnum reason = _imp->guiCurveChangedOutsideLink[i] ? eValueChangedReasonUserEdited : eValueChangedReasonSlaveRefresh;
            _imp->guiCurveChangedOutsideLink[i] = false;
            modifiedDimensions.insert(std::make_pair(i, reason));
        }
    }
}

void
KnobHelper::guiCurveCloneInternalCurve(CurveChangeReason curveChangeReason,
                                       ViewSpec view,
                                       int dimension,
                                       ValueChangedReasonEnum reason)
{
    if ( !canAnimate() ) {
        return;
    }
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    if (hasGui) {
        CurvePtr guicurve = hasGui->getCurve(view, dimension);
        assert(guicurve);
        guicurve->clone( *(_imp->curves[dimension]) );
        if ( _signalSlotHandler && (reason != eValueChangedReasonUserEdited) ) {
            _signalSlotHandler->s_redrawGuiCurve(curveChangeReason, view, dimension);
        }
    }
}

CurvePtr
KnobHelper::getGuiCurve(ViewSpec view,
                        int dimension,
                        bool byPassMaster) const
{
    if ( !canAnimate() ) {
        return CurvePtr();
    }

    std::pair<int, KnobIPtr> master = getMaster(dimension);
    if (!byPassMaster && master.second) {
        return master.second->getGuiCurve(view, master.first);
    }

    KnobGuiIPtr hasGui = getKnobGuiPointer();
    if (hasGui) {
        return hasGui->getCurve(view, dimension);
    } else {
        return CurvePtr();
    }
}

void
KnobHelper::setGuiCurveHasChanged(ViewSpec /*view*/,
                                  int dimension,
                                  bool changed)
{
    assert( dimension < (int)_imp->mustCloneGuiCurves.size() );
    QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
    _imp->mustCloneGuiCurves[dimension] = changed;
    if (!changed) {
        _imp->guiCurveChangedOutsideLink[dimension] = false;
    } else if (_imp->linkCurveWriter != QThread::currentThread()) {
        _imp->guiCurveChangedOutsideLink[dimension] = true;
    }
    k.unlock();
    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
    if (changed && holder && !holder->isSetValueCurrentlyPossible()) {
        holder->notifyValueQueued();
    }
}

bool
KnobHelper::hasGuiCurveChanged(ViewSpec /*view*/,
                               int dimension) const
{
    assert( dimension < (int)_imp->mustCloneGuiCurves.size() );
    QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);

    return _imp->mustCloneGuiCurves[dimension];
}

void
KnobHelper::discardGuiCurveChanges()
{
    std::vector<int> dimensions;
    {
        QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
        for (int i = 0; i < getDimension(); ++i) {
            if (_imp->mustCloneGuiCurves[i]) {
                _imp->mustCloneGuiCurves[i] = false;
                _imp->guiCurveChangedOutsideLink[i] = false;
                dimensions.push_back(i);
            }
        }
    }
    // Unlocked: the clone emits redrawGuiCurve, whose slots may read this knob's clone flags.
    for (std::vector<int>::const_iterator it = dimensions.begin(); it != dimensions.end(); ++it) {
        guiCurveCloneInternalCurve(eCurveChangeReasonInternal, ViewIdx(0), *it, eValueChangedReasonNatronInternalEdited);
    }
}

CurvePtr KnobHelper::getCurve(ViewSpec view,
                                              int dimension,
                                              bool byPassMaster) const
{
    if ( (dimension < 0) || ( dimension >= (int)_imp->curves.size() ) ) {
        return CurvePtr();
    }

    std::pair<int, KnobIPtr> master = getMaster(dimension);
    if (!byPassMaster && master.second) {
        return master.second->getCurve(view, master.first);
    }

    return _imp->curves[dimension];
}

bool
KnobHelper::isAnimated(int dimension,
                       ViewSpec view) const
{
    if ( !canAnimate() ) {
        return false;
    }
    CurvePtr curve = getCurve(view, dimension);
    assert(curve);

    return curve->isAnimated();
}

const std::vector<CurvePtr> &
KnobHelper::getCurves() const
{
    return _imp->curves;
}

int
KnobHelper::getDimension() const
{
    return _imp->dimension;
}

void
KnobHelper::beginChanges()
{
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    if (held.holder) {
        held.holder->beginChanges();
    }
}

void
KnobHelper::endChanges()
{
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    if (held.holder) {
        held.holder->endChanges();
    }
}

void
KnobHelper::blockValueChanges()
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    ++_imp->valueChangedBlocked;
}

void
KnobHelper::unblockValueChanges()
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    --_imp->valueChangedBlocked;
}

bool
KnobHelper::isValueChangesBlocked() const
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    return _imp->valueChangedBlocked > 0;
}

void
KnobHelper::blockListenersNotification()
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    ++_imp->listenersNotificationBlocked;
}

void
KnobHelper::unblockListenersNotification()
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    --_imp->listenersNotificationBlocked;
}

bool
KnobHelper::isListenersNotificationBlocked() const
{
    QMutexLocker k(&_imp->valueChangedBlockedMutex);

    return _imp->listenersNotificationBlocked > 0;
}

bool
KnobHelper::evaluateValueChangeInternal(int dimension,
                                        double time,
                                        ViewSpec view,
                                        ValueChangedReasonEnum reason,
                                        ValueChangedReasonEnum originalReason)
{
    AppInstancePtr app;
    // Once, so the begin/end bracket below stays on one holder, which it keeps alive: a render thread
    // setting a value reaches this.
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    KnobHolder* holder = held.holder;

    if (holder) {
        app = holder->getApp();
    }
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    bool refreshWidget = !app || hasAnimation() || time == app->getTimeLine()->currentFrame();

    /// For eValueChangedReasonTimeChanged we never call the instanceChangedAction and evaluate otherwise it would just throttle
    /// the application responsiveness
    onInternalValueChanged(dimension, time, view);

    // eValueChangedReasonSlaveRefresh is the reason link groups write members with: such a change came
    // from the group, including when it was queued during a render and is only applied now.
    if ((originalReason != eValueChangedReasonTimeChanged) && (originalReason != eValueChangedReasonSlaveRefresh)) {
        pushStateToLinkGroups(dimension, time, view, originalReason);
    }

    bool ret = false;
    if (((originalReason != eValueChangedReasonTimeChanged) || evaluateValueChangeOnTimeChange()) && holder) {
        holder->beginChanges();
        KnobIPtr thisShared = shared_from_this();
        assert(thisShared);
        holder->appendValueChange(thisShared, dimension, refreshWidget, time, view, originalReason, reason);
        ret |= holder->endChanges();
    }

    if (!holder) {
        computeHasModifications();
        if (refreshWidget && _signalSlotHandler) {
            _signalSlotHandler->s_valueChanged(view, dimension, (int)reason);
        }
        if ( !isListenersNotificationBlocked() ) {
            refreshListenersAfterValueChange(view, originalReason, dimension);
        }
        checkAnimationLevel(view, dimension);
    }

    return ret;
}

bool
KnobHelper::evaluateValueChange(int dimension,
                                double time,
                                ViewSpec view,
                                ValueChangedReasonEnum reason)
{
    return evaluateValueChangeInternal(dimension, time, view, reason, reason);
}

void
KnobHelper::setAddNewLine(bool newLine)
{
    _imp->newLine = newLine;
}

bool
KnobHelper::isNewLineActivated() const
{
    return _imp->newLine;
}

void
KnobHelper::setAddSeparator(bool addSep)
{
    _imp->addSeparator = addSep;
}

bool
KnobHelper::isSeparatorActivated() const
{
    return _imp->addSeparator;
}

void
KnobHelper::setSpacingBetweenItems(int spacing)
{
    _imp->itemSpacing = spacing;
}

int
KnobHelper::getSpacingBetweenitems() const
{
    return _imp->itemSpacing;
}

std::string
KnobHelper::getInViewerContextLabel() const
{
    QMutexLocker k(&_imp->labelMutex);

    return _imp->inViewerContextLabel;
}

void
KnobHelper::setInViewerContextLabel(const QString& label)
{
    {
        QMutexLocker k(&_imp->labelMutex);

        _imp->inViewerContextLabel = label.toStdString();
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_inViewerContextLabelChanged();
    }
}

void
KnobHelper::setInViewerContextCanHaveShortcut(bool haveShortcut)
{
    _imp->inViewerContextHasShortcut = haveShortcut;
}

bool
KnobHelper::getInViewerContextHasShortcut() const
{
    return _imp->inViewerContextHasShortcut;
}

void
KnobHelper::setInViewerContextItemSpacing(int spacing)
{
    _imp->inViewerContextItemSpacing = spacing;
}

int
KnobHelper::getInViewerContextItemSpacing() const
{
    return _imp->inViewerContextItemSpacing;
}

void
KnobHelper::setInViewerContextAddSeparator(bool addSeparator)
{
    _imp->inViewerContextAddSeparator = addSeparator;
}

bool
KnobHelper::getInViewerContextAddSeparator() const
{
    return _imp->inViewerContextAddSeparator;
}

void
KnobHelper::setInViewerContextNewLineActivated(bool activated)
{
    _imp->inViewerContextAddNewLine = activated;
}

bool
KnobHelper::getInViewerContextNewLineActivated() const
{
    return _imp->inViewerContextAddNewLine;
}

void
KnobHelper::setInViewerContextSecret(bool secret)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        _imp->inViewerContextSecret = secret;
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_viewerContextSecretChanged();
    }
}

bool
KnobHelper::getInViewerContextSecret() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->inViewerContextSecret;
}

void
KnobHelper::setEnabled(int dimension,
                       bool b)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        _imp->enabled[dimension] = b;
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_enabledChanged();
    }
}

void
KnobHelper::setDefaultEnabled(int dimension,
                              bool b)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        _imp->defaultEnabled[dimension] = b;
    }
    setEnabled(dimension, b);
}

void
KnobHelper::setAllDimensionsEnabled(bool b)
{
    bool changed = false;
    {
        QMutexLocker k(&_imp->stateMutex);
        for (U32 i = 0; i < _imp->enabled.size(); ++i) {
            if (b != _imp->enabled[i]) {
                _imp->enabled[i] = b;
                changed = true;
            }
        }
    }

    if (changed && _signalSlotHandler) {
        _signalSlotHandler->s_enabledChanged();
    }
}

void
KnobHelper::setDefaultAllDimensionsEnabled(bool b)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        for (U32 i = 0; i < _imp->enabled.size(); ++i) {
            _imp->defaultEnabled[i] = b;
        }
    }
    setAllDimensionsEnabled(b);
}

void
KnobHelper::setSecretByDefault(bool b)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        _imp->defaultIsSecret = b;
    }
    setSecret(b);
}

void
KnobHelper::setSecret(bool b)
{
    {
        QMutexLocker k(&_imp->stateMutex);
        if (_imp->secretLocked || _imp->IsSecret == b) {
            return;
        }
        _imp->IsSecret = b;
    }

    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
    ///the knob was revealed , refresh its gui to the current time
    if (!b && holder && holder->getApp()) {
        onTimeChanged(false, holder->getApp()->getTimeLine()->currentFrame());
    }
    // Not through invalidateTimelineMarkers(): a knob just made secret no longer counts as shown,
    // and that is the change the timeline has to pick up.
    invalidateMarkersOfEffect(holder);
    if (_signalSlotHandler) {
        _signalSlotHandler->s_secretChanged();
    }
}

int
KnobHelper::determineHierarchySize() const
{
    int ret = 0;
    KnobIPtr current = getParentKnob();

    while (current) {
        ++ret;
        current = current->getParentKnob();
    }

    return ret;
}

std::string
KnobHelper::getLabel() const
{
    QMutexLocker k(&_imp->labelMutex);

    return _imp->label;
}

void
KnobHelper::setLabel(const std::string& label)
{
    {
        QMutexLocker k(&_imp->labelMutex);
        _imp->label = label;
    }
    if (_signalSlotHandler) {
        _signalSlotHandler->s_labelChanged();
    }
}

void
KnobHelper::setIconLabel(const std::string& iconFilePath,
                         bool checked)
{
    QMutexLocker k(&_imp->labelMutex);
    int idx = !checked ? 0 : 1;

    _imp->iconFilePath[idx] = iconFilePath;
}

const std::string&
KnobHelper::getIconLabel(bool checked) const
{
    QMutexLocker k(&_imp->labelMutex);
    int idx = !checked ? 0 : 1;

    if ( !_imp->iconFilePath[idx].empty() ) {
        return _imp->iconFilePath[idx];
    }
    int otherIdx = !checked ? 1 : 0;

    return _imp->iconFilePath[otherIdx];
}

bool
KnobHelper::hasAnimation() const
{
    for (int i = 0; i < getDimension(); ++i) {
        if (getKeyFramesCount(ViewIdx(0), i) > 0) {
            return true;
        }
        if ( !getExpression(i).empty() ) {
            return true;
        }
    }

    return false;
}

static std::size_t
getMatchingParenthesisPosition(std::size_t openingParenthesisPos,
                               char openingChar,
                               char closingChar,
                               const std::string& str)
{
    assert(openingParenthesisPos < str.size() && str.at(openingParenthesisPos) == openingChar);

    int noOpeningParenthesisFound = 0;
    int i = openingParenthesisPos + 1;

    while ( i < (int)str.size() ) {
        if (str.at(i) == closingChar) {
            if (noOpeningParenthesisFound == 0) {
                break;
            } else {
                --noOpeningParenthesisFound;
            }
        } else if (str.at(i) == openingChar) {
            ++noOpeningParenthesisFound;
        }
        ++i;
    }
    if ( i >= (int)str.size() ) {
        return std::string::npos;
    }

    return i;
}

// Extract a list of parameters between two parentheses.
// This code looks very fragile.
// Whitespace handling was added, but it seems like anything that looks like a more
// complicated expression with operators would break (see https://github.com/NatronGitHub/Natron/issues/448).
static void
extractParameters(std::size_t startParenthesis,
                  std::size_t endParenthesis,
                  const std::string& str,
                  std::vector<std::string>* params)
{
    std::size_t i = startParenthesis + 1;
    int insideParenthesis = 0;

    while ( i < str.size() && (i < endParenthesis || insideParenthesis < 0) ) {
        std::string curParam;
        std::size_t prev_i = i;
        while ( i < str.size() && std::isspace( str.at(i) ) ) {
            ++i;
        }
        if ( i >= str.size() ) {
            break;
        }
        if (str.at(i) == '(') {
            ++insideParenthesis;
            ++i;
        } else if (str.at(i) == ')') {
            --insideParenthesis;
            ++i;
        }
        while ( i < str.size() && std::isspace( str.at(i) ) ) {
            ++i;
        }
        if ( i >= str.size() ) {
            break;
        }
        while ( i < str.size() && ((!std::isspace( str.at(i) ) && str.at(i) != ',') || insideParenthesis > 0) ) {
            curParam.push_back( str.at(i) );
            ++i;
            if (str.at(i) == '(') {
                ++insideParenthesis;
            } else if (str.at(i) == ')') {
                if (insideParenthesis > 0) {
                    --insideParenthesis;
                } else {
                    break;
                }
            }
        }
        while ( i < str.size() && std::isspace( str.at(i) ) ) {
            ++i;
        }
        if ( i >= str.size() ) {
            break;
        }
        if (str.at(i) == ',') {
            ++i;
        }
        if (i == prev_i) {
            assert(false && "this should not happen");
            // We didn't move, this is probably a bug.
            break;
        }
        if ( !curParam.empty() ) {
            params->push_back(curParam);
        }
    }
}

// The expression a method call starting at tokenStart is made on: the text from the start of
// the symbol up to the dot before tokenStart.
static std::string
callReceiver(const std::string& str,
             std::size_t tokenStart)
{
    int i = (int)tokenStart - 2;
    int nClosingParenthesisMet = 0;

    while (i >= 0) {
        if (str[i] == ')') {
            ++nClosingParenthesisMet;
        }
        if (std::isspace(str[i]) || (str[i] == '=') || (str[i] == '\n') || (str[i] == '\t') || (str[i] == '+') || (str[i] == '-') || (str[i] == '*') || (str[i] == '/') || (str[i] == '%') || ((str[i] == '(') && !nClosingParenthesisMet)) {
            break;
        }
        --i;
    }
    ++i;

    return str.substr(i, tokenStart - 1 - i);
}

static std::vector<bool> pythonCodeMask(const std::string& str);
static std::string methodCallReceiver(const std::string& str, const std::vector<bool>& code, std::size_t nameStart);

static bool
parseTokenFrom(int fromDim,
               int dimensionParamPos,
               bool returnsTuple,
               const std::string& str,
               const std::string& token,
               const std::vector<bool>& code,
               std::size_t inputPos,
               std::size_t* tokenStart,
               std::string* output)
{
    std::size_t pos;

//    std::size_t tokenSize;
    bool foundMatchingToken = false;

    while (!foundMatchingToken) {
        pos = str.find(token, inputPos);
        if (pos == std::string::npos) {
            return false;
        }

        *tokenStart = pos;
        pos += token.size();

        ///Find nearest opening parenthesis
        for (; pos < str.size(); ++pos) {
            if (str.at(pos) == '(') {
                foundMatchingToken = true;
                break;
            } else if (str.at(pos) != ' ') {
                //We didn't find a good token
                break;
            }
        }

        if ( pos >= str.size() ) {
            throw std::invalid_argument("Invalid expr");
        }

        if (!foundMatchingToken) {
            inputPos = pos;
        }
    }

    std::size_t endingParenthesis = getMatchingParenthesisPosition(pos, '(', ')',  str);
    if (endingParenthesis == std::string::npos) {
        throw std::invalid_argument("Invalid expr");
    }

    std::vector<std::string> params;
    ///If the function returns a tuple like get()[dimension], do not extract parameters
    if (!returnsTuple) {
        extractParameters(pos, endingParenthesis, str, &params);
    } else {
        //try to find the tuple
        std::size_t it = endingParenthesis + 1;
        while (it < str.size() && str.at(it) == ' ') {
            ++it;
        }
        if ( ( it < str.size() ) && (str.at(it) == '[') ) {
            ///we found a tuple
            std::size_t endingBracket = getMatchingParenthesisPosition(it, '[', ']',  str);
            if (endingBracket == std::string::npos) {
                throw std::invalid_argument("Invalid expr");
            }
            params.push_back( str.substr(it + 1, endingBracket - it - 1) );
        }
    }


    //The get() function does not always returns a tuple
    if ( params.empty() ) {
        params.push_back("-1");
    }
    if (dimensionParamPos == -1) {
        ++dimensionParamPos;
    }


    if ( (dimensionParamPos < 0) || ( (int)params.size() <= dimensionParamPos ) ) {
        throw std::invalid_argument("Invalid expr");
    }

    std::stringstream ss;
    /*
       When replacing the getValue() (or similar function) call by addAsDepdendencyOf
       the parameter prefixing the addAsDepdendencyOf will register itself its dimension params[dimensionParamPos] as a dependency of the expression
       at the "fromDim" dimension of thisParam
     */
    ss << ".addAsDependencyOf(" << fromDim << ",thisParam," <<  params[dimensionParamPos] << ")\n";
    std::string toInsert = ss.str();

    // tokenSize = endingParenthesis - tokenStart + 1;
    if ( (*tokenStart < 2) || (str[*tokenStart - 1] != '.') ) {
        throw std::invalid_argument("Invalid expr");
    }

    // String-aware first: a receiver such as scene().prim("/World/Cam") holds operators in its strings.
    const std::string receiver = methodCallReceiver(str, code, *tokenStart);
    output->append((receiver.empty() ? callReceiver(str, *tokenStart) : receiver) + toInsert);

    return true;
} // parseTokenFrom

static void maskFStringFields(const std::string& str, std::size_t begin, std::size_t end, std::vector<bool>* code);

// Clears in code the characters of str in [begin, end) that are part of a string literal or a
// comment rather than code.
static void
maskPythonCode(const std::string& str,
               std::size_t begin,
               std::size_t end,
               std::vector<bool>* code)
{
    std::size_t i = begin;

    while (i < end) {
        const char c = str[i];
        if (c == '#') {
            for (; (i < end) && (str[i] != '\n'); ++i) {
                (*code)[i] = false;
            }
            continue;
        }
        if ((c != '\'') && (c != '"')) {
            ++i;
            continue;
        }
        std::size_t prefixStart = i;
        while ((prefixStart > begin) && (i - prefixStart < 3) && (std::isalnum((unsigned char)str[prefixStart - 1]) || (str[prefixStart - 1] == '_'))) {
            --prefixStart;
        }
        const std::string prefix = str.substr(prefixStart, i - prefixStart);
        const bool isFString = (prefix.size() <= 2) && (prefix.find_first_not_of("rRbBfFuU") == std::string::npos) && (prefix.find_first_of("fF") != std::string::npos);
        const bool triple = (i + 2 < end) && (str[i + 1] == c) && (str[i + 2] == c);
        const std::size_t quoteSize = triple ? 3 : 1;
        std::size_t j = i + quoteSize;
        bool closed = false;
        while (j < end) {
            if (str[j] == '\\') {
                j += 2;
                continue;
            }
            if ((str[j] == c) && (!triple || ((j + 2 < end) && (str[j + 1] == c) && (str[j + 2] == c)))) {
                j += quoteSize;
                closed = true;
                break;
            }
            if (!triple && (str[j] == '\n')) {
                break;
            }
            ++j;
        }
        j = std::min(j, end);
        std::fill(code->begin() + i, code->begin() + j, false);
        if (isFString) {
            maskFStringFields(str, std::min(i + quoteSize, j), closed ? j - quoteSize : j, code);
        }
        i = j;
    }
}

// Sets back as code the expressions of the replacement fields of the f-string text in [begin, end):
// what lies between a single brace and its matching closing one, or the conversion or format spec
// starting at its first top-level '!' or ':', itself masked. A format spec is literal text but for
// the replacement fields nested in it. Doubled braces are literal text.
static void
maskFStringFields(const std::string& str,
                  std::size_t begin,
                  std::size_t end,
                  std::vector<bool>* code)
{
    std::size_t i = begin;

    while (i < end) {
        const char c = str[i];
        if ((c != '{') && (c != '}')) {
            ++i;
            continue;
        }
        if ((i + 1 < end) && (str[i + 1] == c)) {
            i += 2;
            continue;
        }
        if (c == '}') {
            ++i;
            continue;
        }
        std::size_t fieldEnd = i + 1;
        std::size_t expressionEnd = std::string::npos;
        int depth = 0;
        while (fieldEnd < end) {
            const char f = str[fieldEnd];
            if (expressionEnd != std::string::npos) {
                // A spec may hold quotes and brackets as fill or literal characters.
                if (f == '{') {
                    ++depth;
                } else if (f == '}') {
                    if (depth == 0) {
                        break;
                    }
                    --depth;
                }
                ++fieldEnd;
                continue;
            }
            if ((depth == 0) && ((f == ':') || ((f == '!') && ((fieldEnd + 1 >= end) || (str[fieldEnd + 1] != '='))))) {
                expressionEnd = fieldEnd;
                ++fieldEnd;
                continue;
            }
            if ((f == '\'') || (f == '"')) {
                std::size_t k = fieldEnd + 1;
                while ((k < end) && (str[k] != f)) {
                    ++k;
                }
                fieldEnd = std::min(k + 1, end);
                continue;
            }
            if ((f == '{') || (f == '(') || (f == '[')) {
                ++depth;
            } else if ((f == ')') || (f == ']')) {
                --depth;
            } else if (f == '}') {
                if (depth == 0) {
                    break;
                }
                --depth;
            }
            ++fieldEnd;
        }
        if (expressionEnd == std::string::npos) {
            expressionEnd = fieldEnd;
        }
        std::fill(code->begin() + i + 1, code->begin() + expressionEnd, true);
        maskPythonCode(str, i + 1, expressionEnd, code);
        if (expressionEnd < fieldEnd) {
            maskFStringFields(str, expressionEnd + 1, fieldEnd, code);
        }
        i = fieldEnd + 1;
    }
}

// For each character of the Python source str, whether it is code rather than part of a string
// literal or a comment. The replacement fields of an f-string are code.
static std::vector<bool>
pythonCodeMask(const std::string& str)
{
    std::vector<bool> code(str.size(), true);

    maskPythonCode(str, 0, str.size(), &code);

    return code;
}

static bool
isIdentifierCharacter(char c)
{
    return std::isalnum((unsigned char)c) || (c == '_');
}

// The [begin, end) ranges of str, code masked by code, holding the text of a string literal passed
// first to a getNode() call: a node path, whose dot-separated names refer to nodes as identifiers
// in code do, while any other string is left to mean what it says.
static std::vector<std::pair<std::size_t, std::size_t>>
getNodePathLiterals(const std::string& str,
                    const std::vector<bool>& code)
{
    static const std::string kGetNode("getNode");
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    std::size_t pos = str.find(kGetNode);

    while (pos != std::string::npos) {
        std::size_t i = pos + kGetNode.size();
        pos = str.find(kGetNode, i);
        if (!code[i - kGetNode.size()] || ((i - kGetNode.size() > 0) && isIdentifierCharacter(str[i - kGetNode.size() - 1]))) {
            continue;
        }
        while ((i < str.size()) && std::isblank((unsigned char)str[i])) {
            ++i;
        }
        if ((i >= str.size()) || (str[i] != '(')) {
            continue;
        }
        ++i;
        while ((i < str.size()) && std::isblank((unsigned char)str[i])) {
            ++i;
        }
        if ((i >= str.size()) || ((str[i] != '\'') && (str[i] != '"'))) {
            continue;
        }
        const char quote = str[i];
        const std::size_t begin = i + 1;
        std::size_t end = begin;
        while ((end < str.size()) && (str[end] != quote) && (str[end] != '\\') && (str[end] != '\n')) {
            ++end;
        }
        if ((end < str.size()) && (str[end] == quote)) {
            ranges.push_back(std::make_pair(begin, end));
        }
    }

    return ranges;
}

// The receiver of the method call whose name starts at nameStart in str, or an empty string if
// it is not a method call: the dotted names, calls and subscripts ending at the dot before the
// name, blanks allowed on either side of that dot.
static std::string
methodCallReceiver(const std::string& str,
                   const std::vector<bool>& code,
                   std::size_t nameStart)
{
    std::ptrdiff_t i = (std::ptrdiff_t)nameStart - 1;

    while ((i >= 0) && ((str[i] == ' ') || (str[i] == '\t'))) {
        --i;
    }
    if ((i < 0) || (str[i] != '.') || !code[i]) {
        return std::string();
    }
    --i;
    while ((i >= 0) && ((str[i] == ' ') || (str[i] == '\t'))) {
        --i;
    }
    const std::ptrdiff_t end = i + 1;
    int depth = 0;
    for (; i >= 0; --i) {
        const char c = str[i];
        if (!code[i]) {
            if (depth == 0) {
                break;
            }
            continue;
        }
        if ((c == ')') || (c == ']')) {
            ++depth;
        } else if ((c == '(') || (c == '[')) {
            if (depth == 0) {
                break;
            }
            --depth;
        } else if ((depth == 0) && !std::isalnum((unsigned char)c) && (c != '_') && (c != '.')) {
            break;
        }
    }
    if (depth != 0) {
        return std::string();
    }

    return str.substr(i + 1, end - (i + 1));
}

// Appends to output, for every "<receiver>.<token>(" call in the code of str, lines registering
// the receiver's output metadata as read by the expression at fromDim of thisParam. The receiver
// is only known once the lines run, so anything without the registering method, or failing to
// evaluate on its own, is skipped.
static void
extractMetadataReads(const std::string& str,
                     const std::vector<bool>& code,
                     const std::string& token,
                     int fromDim,
                     std::string* output)
{
    for (std::size_t pos = str.find(token); pos != std::string::npos; pos = str.find(token, pos + 1)) {
        if (!code[pos] || ((pos > 0) && (std::isalnum((unsigned char)str[pos - 1]) || (str[pos - 1] == '_')))) {
            continue;
        }
        std::size_t next = pos + token.size();
        while ((next < str.size()) && ((str[next] == ' ') || (str[next] == '\t'))) {
            ++next;
        }
        if ((next >= str.size()) || (str[next] != '(')) {
            continue;
        }
        const std::string receiver = methodCallReceiver(str, code, pos);
        if (receiver.empty()) {
            continue;
        }
        std::stringstream ss;
        ss << "try:\n"
           << "    getattr(" << receiver << ",'addMetadataAsDependencyOf',lambda *args: None)(" << fromDim << ",thisParam)\n"
           << "except Exception:\n"
           << "    pass\n";
        output->append(ss.str());
    }
}

// The paths given as a single string literal to the curveNet() calls in the code of str.
static std::vector<std::string>
extractCurveNetLiterals(const std::string& str,
                        const std::vector<bool>& code)
{
    static const std::string token = "curveNet";
    std::vector<std::string> paths;
    for (std::size_t pos = str.find(token); pos != std::string::npos; pos = str.find(token, pos + 1)) {
        const std::size_t after = pos + token.size();
        if (!code[pos] || ((pos > 0) && (isIdentifierCharacter(str[pos - 1]) || (str[pos - 1] == '.'))) || ((after < str.size()) && isIdentifierCharacter(str[after]))) {
            continue;
        }
        std::size_t next = after;
        while ((next < str.size()) && ((str[next] == ' ') || (str[next] == '\t'))) {
            ++next;
        }
        if ((next >= str.size()) || (str[next] != '(')) {
            continue;
        }
        ++next;
        while ((next < str.size()) && ((str[next] == ' ') || (str[next] == '\t'))) {
            ++next;
        }
        if ((next >= str.size()) || ((str[next] != '"') && (str[next] != '\''))) {
            continue;
        }
        const char quote = str[next];
        const std::size_t close = str.find(quote, next + 1);
        if (close == std::string::npos) {
            continue;
        }
        const std::string path = str.substr(next + 1, close - next - 1);
        // An escape or a concatenated literal makes the text something else than what it reads.
        std::size_t end = close + 1;
        while ((end < str.size()) && ((str[end] == ' ') || (str[end] == '\t'))) {
            ++end;
        }
        if ((path.find('\\') != std::string::npos) || (end >= str.size()) || ((str[end] != ',') && (str[end] != ')'))) {
            continue;
        }
        paths.push_back(path);
    }

    return paths;
}

static bool
extractAllOcurrences(const std::string& str,
                     const std::vector<bool>& code,
                     const std::string& token,
                     bool returnsTuple,
                     int dimensionParamPos,
                     int fromDim,
                     std::string* outputScript)
{
    std::size_t tokenStart;
    bool couldFindToken;

    try {
        couldFindToken = parseTokenFrom(fromDim, dimensionParamPos, returnsTuple, str, token, code, 0, &tokenStart, outputScript);
    } catch (...) {
        return false;
    }

    while (couldFindToken) {
        try {
            couldFindToken = parseTokenFrom(fromDim, dimensionParamPos, returnsTuple, str, token, code, tokenStart + 1, &tokenStart, outputScript);
        } catch (...) {
            return false;
        }
    }

    return true;
}

// Adds the identifiers in the Python source to names, those in its strings and comments too unless
// codeOnly, and returns whether the source can reach the local variables of its function other
// than by naming them: by evaluating text, by walking the stack or the frame of a running function,
// or by a module or non-ASCII character that could do either without the telltale name being
// written out. Strings and comments are always searched for those, as a name in a string can reach
// an attribute such as f_locals.
static bool
readExpressionNames(const std::string& source,
                    bool codeOnly,
                    std::unordered_set<std::string>* names)
{
    const std::vector<bool> code = codeOnly ? pythonCodeMask(source) : std::vector<bool>();
    static const std::unordered_set<std::string> kScopeInspectors = {
        "eval", "exec", "compile", "locals", "vars", "dir", "globals",
        "_getframe", "currentframe", "stack", "getouterframes", "getframeinfo", "trace",
        "f_locals", "f_back", "f_globals", "tb_frame", "gi_frame", "cr_frame", "ag_frame",
        "__globals__", "__builtins__", "__import__", "__subclasses__",
        "builtins", "importlib", "inspect", "sys", "gc", "traceback", "ctypes", "runpy", "pdb"
    };
    bool inspectsScope = false;
    std::size_t i = 0;

    while (i < source.size()) {
        if ((unsigned char)source[i] >= 0x80) {
            // Python folds look-alike characters in an identifier to its ASCII spelling.
            inspectsScope = true;
        }
        if (!isIdentifierCharacter(source[i])) {
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while ((end < source.size()) && isIdentifierCharacter(source[end])) {
            ++end;
        }
        std::string name = source.substr(i, end - i);
        const bool isCode = !codeOnly || code[i];
        i = end;
        inspectsScope = inspectsScope || (kScopeInspectors.find(name) != kScopeInspectors.end());
        if (isCode) {
            names->insert(std::move(name));
        }
    }

    return inspectsScope;
}

std::string
KnobHelperPrivate::declarePythonVariables(bool addTab,
                                          int dim,
                                          const std::string& expression,
                                          bool namesInCodeOnly)
{
    // Compiling an expression, as a loop's stop condition does, runs on render threads.
    const HeldHolder held = pinHolder();
    KnobHolder* holder = held.holder;
    if (!holder) {
        throw std::runtime_error("This parameter cannot have an expression");
    }

    std::string appID = holder->getApp()->getAppIDString();
    std::string tabStr = addTab ? "    " : "";
    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
    NodeCollectionPtr collection;
    NodeGroup* isParentGrp = nullptr;
    if (effect) {
        NodePtr node = effect->getNode();
        if (!node) {
            throw std::runtime_error("This parameter cannot have an expression");
        }

        collection = node->getGroup();
        if (!collection) {
            throw std::runtime_error("This parameter cannot have an expression");
        }
        isParentGrp = dynamic_cast<NodeGroup*>( collection.get() );
    }
    std::stringstream ss;
    if (appID != "app") {
        ss << tabStr << "app = " << appID << "\n";
    }

    //Define all nodes reachable through expressions in the scope


    //Define all nodes in the same group reachable by their bare script-name
    std::string collectionScriptName;
    if (isParentGrp) {
        collectionScriptName = isParentGrp->getNode()->getFullyQualifiedName();
    } else {
        collectionScriptName = appID;
    }
    if (collection) {
        // Each declaration is compiled with the expression, so declaring every sibling would make
        // setting one expression cost as much as the graph is large, and setting one per node
        // quadratic. The declarations are locals: only the expression's own text can name them,
        // unless it inspects its scope.
        std::unordered_set<std::string> mentioned;
        const bool declareAll = readExpressionNames(expression, namesInCodeOnly, &mentioned);
        if (effect) {
            mentioned.insert(effect->getNode()->getScriptName_mt_safe());
        }
        NodesList siblings;
        if (declareAll) {
            siblings = collection->getNodes();
        } else {
            collection->getActivatedNodesNamed(mentioned, &siblings);
        }
        for (NodesList::iterator it = siblings.begin(); it != siblings.end(); ++it) {
            if ( (*it)->isActivated() && !(*it)->getParentMultiInstance() ) {
                std::string scriptName = (*it)->getScriptName_mt_safe();
                if ( NATRON_PYTHON_NAMESPACE::isKeyword(scriptName) ) {
                    throw std::runtime_error(scriptName + " is a Python keyword");
                }
                std::string fullName = appID + "." + (*it)->getFullyQualifiedName();
                ss << tabStr << "if hasattr(";
                if (isParentGrp) {
                    ss << appID << ".";
                }
                ss << collectionScriptName << ",\"" <<  scriptName << "\"):\n";

                ss << tabStr << "    " << scriptName << " = " << fullName << "\n";
            }
        }
    }

    // Declared after the nodes, so that root, rfv, loop, loops, udim and curveNet always name the
    // project, the variables and the function.
    ss << tabStr << "root = " << appID << "\n";
    PyRFV::ensureDeclared();
    ss << tabStr << "rfv = " << PyRFV::kMainGlobalName << "\n";
    ss << tabStr << "loop = " << PyRFV::kMainLoopGlobalName << "\n";
    ss << tabStr << "loops = " << PyRFV::kMainLoopsGlobalName << "\n";
    ss << tabStr << "udim = " << PyRFV::kMainUdimGlobalName << "\n";
    PyCurveNet::ensureDeclared();
    ss << tabStr << "curveNet = " << PyCurveNet::kMainGlobalName << "\n";

    if (isParentGrp) {
        ss << tabStr << "thisGroup = " << appID << "." << collectionScriptName << "\n";
    } else {
        ss << tabStr << "thisGroup = " << appID << "\n";
    }
    if (effect) {
        NodePtr node = effect->getNode();
        assert(node);
        ss << tabStr << "thisNode = " << node->getScriptName_mt_safe() <<  "\n";
        ss << tabStr << "thisParam = thisNode." << name << "\n";
        ///Now define the variables in the scope
        ss << tabStr << "random = thisParam.random\n";
        ss << tabStr << "randomInt = thisParam.randomInt\n";
        ss << tabStr << "curve = thisParam.curve\n";
    }
    if (dynamic_cast<Project*>(holder)) {
        // Not appID.<name>: only declared parameters are attributes of the app, and this must
        // name every project parameter the expression can sit on.
        ss << tabStr << "thisParam = " << appID << ".getProjectParam('" << name << "')\n";
        ss << tabStr << "random = thisParam.random\n";
        ss << tabStr << "randomInt = thisParam.randomInt\n";
        ss << tabStr << "curve = thisParam.curve\n";
    }

    if (dimension != -1) {
        ss << tabStr << "dimension = " << dim << "\n";
    }

    //If this node is a group, also define all nodes inside the group, though they will be referencable via
    //thisNode.childname but also with <NodeName.childname>
    /*NodeGroup* isHolderGrp = dynamic_cast<NodeGroup*>(effect);
    if (isHolderGrp) {
        NodesList children = isHolderGrp->getNodes();
        for (NodesList::iterator it = children.begin(); it != children.end(); ++it) {
            if ( (*it)->isActivated() && !(*it)->getParentMultiInstance() && (*it)->isPartOfProject() ) {
                std::string scriptName = (*it)->getScriptName_mt_safe();
                std::string fullName = (*it)->getFullyQualifiedName();

                std::string nodeFullName = appID + "." + fullName;
                bool isAttrDefined;
                PyObject* obj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(nodeFullName, appPTR->getMainModule(), &isAttrDefined);
                Q_UNUSED(obj);
                if (isAttrDefined) {
                    ss << tabStr << "if hasattr(" << node->getScriptName_mt_safe() << ",\"" << scriptName << "\"):\n";
                    ss << tabStr << "    " << holderScriptName << "." << scriptName << " = " << nodeFullName << "\n";
                }
            }
        }
    }*/


    return ss.str();
} // KnobHelperPrivate::declarePythonVariables

namespace {
thread_local ExpressionReadRecorder* innermostExpressionReadRecorder = NULL;
} // anon namespace

ExpressionReadRecorder::ExpressionReadRecorder(const KnobI* evaluating,
                                               int evaluatingDimension,
                                               ViewIdx evaluatingView)
    : _outer(innermostExpressionReadRecorder)
    , _evaluating(evaluating)
    , _evaluatingDimension(evaluatingDimension)
    , _evaluatingView(evaluatingView)
    , _reads()
{
    innermostExpressionReadRecorder = this;
}

ExpressionReadRecorder::~ExpressionReadRecorder()
{
    innermostExpressionReadRecorder = _outer;
}

void
ExpressionReadRecorder::record(KnobI* knob,
                               int dimension,
                               ViewSpec view)
{
    ExpressionReadRecorder* recorder = innermostExpressionReadRecorder;
    if (!recorder || !knob) {
        return;
    }
    // Resolved here rather than by the caller: finding the current view costs every getValue().
    const int readView = view.isCurrent() ? (int)knob->getCurrentView() : (view.isAll() ? 0 : view.value());
    if ((knob == recorder->_evaluating) && (dimension == recorder->_evaluatingDimension) && (readView == recorder->_evaluatingView)) {
        return;
    }
    for (const Read& read : recorder->_reads) {
        if ((read.dimension == dimension) && (read.view == readView) && (read.knob.lock().get() == knob)) {
            return;
        }
    }
    KnobIWPtr weak = knob->weak_from_this();
    if (weak.expired()) {
        return;
    }
    const Read read = { weak, dimension, readView };
    recorder->_reads.push_back(read);
}

void
ExpressionReadRecorder::recordCurveRead(const NodePtr& source)
{
    ExpressionReadRecorder* recorder = innermostExpressionReadRecorder;
    if (!recorder || !source) {
        return;
    }
    for (const NodeWPtr& read : recorder->_curveReads) {
        if (read.lock() == source) {
            return;
        }
    }
    recorder->_curveReads.push_back(source);
}

void
KnobHelper::registerExpressionReads(int dimension,
                                    const ExpressionReadRecorder& recorder,
                                    bool deferred)
{
    registerExpressionReads(dimension, recorder.getReads(), deferred);

    const ExpressionReadRecorder::CurveReads& reads = recorder.getCurveReads();
    if (reads.empty() || (dimension < 0) || (dimension >= _imp->dimension)) {
        return;
    }
    std::vector<NodeWPtr> unknown;
    std::string expression;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        expression = expr.originalExpression;
        for (const NodeWPtr& read : reads) {
            const NodePtr source = read.lock();
            bool known = !source;
            for (std::size_t i = 0; !known && (i < expr.curveReads.size()); ++i) {
                known = expr.curveReads[i].source.lock() == source;
            }
            if (!known) {
                unknown.push_back(read);
            }
        }
    }
    if (unknown.empty() || expression.empty()) {
        return;
    }

    QCoreApplication* app = QCoreApplication::instance();
    const bool onMainThread = app && (QThread::currentThread() == app->thread());
    if (deferred || !onMainThread) {
        if (!app) {
            return;
        }
        const KnobIWPtr weakThis = weak_from_this();
        QMetaObject::invokeMethod(app, [weakThis, dimension, unknown, expression]() {
            const KnobIPtr knob = weakThis.lock();
            KnobHelper* helper = dynamic_cast<KnobHelper*>( knob.get() );
            if ( !helper || (helper->getExpression(dimension) != expression) ) {
                return;
            }
            for (const NodeWPtr& read : unknown) {
                helper->addCurveNetRead(dimension, read.lock());
            }
            std::string cycle;
            {
                QMutexLocker k(&helper->_imp->expressionMutex);
                cycle = helper->_imp->expressions[dimension].readCycle;
            }
            if (!cycle.empty()) {
                helper->clearExpressionsResults(dimension);
                helper->setExpressionInvalid(dimension, false, cycle);
                helper->invalidateContentHash();
            } }, Qt::QueuedConnection);

        return;
    }
    for (const NodeWPtr& read : unknown) {
        addCurveNetRead(dimension, read.lock());
    }
}

namespace {
bool
isInsideNode(NodePtr node,
             const NodePtr& container)
{
    for (; node; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        if (node == container) {
            return true;
        }
    }

    return false;
}

// Why dimension of knob, on holderNode (null off a node), must not read the curves of source.
std::string
curveReadCycle(const KnobI& knob,
               int dimension,
               const NodePtr& holderNode,
               const NodePtr& source)
{
    const NodePtr network = CurveNetKnobPaths::enclosingNetwork(source);
    const std::string path = CurveNetKnobPaths::dimensionPath(knob, dimension);
    const std::string reading = "curveNet() reading " + source->getFullyQualifiedName() + " from " + path + " forms a cycle: ";
    if (network && isInsideNode(holderNode, network)) {
        return reading + "the parameter is inside " + network->getFullyQualifiedName();
    }
    const AppInstancePtr app = source->getApp();
    const CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr;
    const NodePtr driver = drivers ? drivers->getDriver(knob, dimension) : NodePtr();
    if (driver && network && isInsideNode(driver, network)) {
        return reading + network->getFullyQualifiedName() + " drives the parameter";
    }
    if (source->hashDependsOn(nullptr, &knob, dimension)) {
        return reading + "the curves depend on the parameter";
    }

    return std::string();
}
} // anon namespace

void
KnobHelper::addCurveNetRead(int dimension,
                            const NodePtr& source)
{
    QCoreApplication* const qapp = QCoreApplication::instance();
    if (!source || (dimension < 0) || (dimension >= _imp->dimension) || !qapp || (QThread::currentThread() != qapp->thread())) {
        return;
    }
    const AppInstancePtr app = source->getApp();
    CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;
    if (!pins) {
        return;
    }
    {
        QMutexLocker k(&_imp->expressionMutex);
        for (const Expr::CurveRead& read : _imp->expressions[dimension].curveReads) {
            if (read.source.lock() == source) {
                return;
            }
        }
    }
    const std::string cycle = curveReadCycle(*this, dimension, _imp->pinHolderNode(), source);
    if (!cycle.empty()) {
        QMutexLocker k(&_imp->expressionMutex);
        _imp->expressions[dimension].readCycle = cycle;

        return;
    }

    const KnobIWPtr weakThis = weak_from_this();
    Expr::CurveRead read;
    read.source = source;
    read.reader = std::make_shared<CurveNetReadPins::Reader>([weakThis, dimension]() {
        const KnobIPtr knob = weakThis.lock();
        if (!knob) {
            return;
        }
        knob->clearExpressionsResults(dimension);
        knob->invalidateContentHash();
        knob->evaluateValueChange(dimension, knob->getCurrentTime(), ViewSpec::all(), eValueChangedReasonSlaveRefresh);
    });
    read.handle = pins->acquire(source, read.reader);
    {
        QMutexLocker k(&_imp->expressionMutex);
        _imp->expressions[dimension].curveReads.push_back(read);
    }
    clearExpressionsResults(dimension);
    invalidateContentHash();
    if (const NodePtr holderNode = _imp->pinHolderNode()) {
        holderNode->onKnobCurveNetReadsChanged();
    }
    // The read may close a loop through other knobs back to an exporter, which only the exports'
    // own walk finds.
    if (CurveNetExports* const exports = app->getCurveNetExports()) {
        exports->refreshAll();
    }
}

void
KnobHelper::getCurveNetReads(int dimension,
                             std::list<NodePtr>* sources) const
{
    if ((dimension < 0) || (dimension >= _imp->dimension)) {
        return;
    }
    QMutexLocker k(&_imp->expressionMutex);
    for (const Expr::CurveRead& read : _imp->expressions[dimension].curveReads) {
        if (const NodePtr source = read.source.lock()) {
            sources->push_back(source);
        }
    }
}

void
KnobHelper::registerExpressionReads(int dimension,
                                    const ExpressionReadRecorder::Reads& reads,
                                    bool deferred)
{
    if (reads.empty() || (dimension < 0) || (dimension >= _imp->dimension)) {
        return;
    }
    // Most evaluations read only known dependencies; those queue nothing.
    ExpressionReadRecorder::Reads unknown;
    std::string expression;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        expression = expr.originalExpression;
        for (const ExpressionReadRecorder::Read& read : reads) {
            const KnobIPtr source = read.knob.lock();
            if (!source) {
                continue;
            }
            bool known = false;
            for (const std::pair<KnobIWPtr, int>& dependency : expr.dependencies) {
                if ((dependency.first.lock() == source) && ((dependency.second == read.dimension) || (dependency.second == -1))) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                unknown.push_back(read);
            }
        }
    }
    if (unknown.empty() || expression.empty()) {
        return;
    }

    QCoreApplication* app = QCoreApplication::instance();
    const bool onMainThread = app && (QThread::currentThread() == app->thread());
    if (deferred || !onMainThread) {
        if (!app) {
            return;
        }
        const KnobIWPtr weakThis = weak_from_this();
        QMetaObject::invokeMethod(app, [weakThis, dimension, unknown, expression]() {
            const KnobIPtr knob = weakThis.lock();
            KnobHelper* helper = dynamic_cast<KnobHelper*>( knob.get() );
            if ( !helper || (helper->getExpression(dimension) != expression) ) {
                return;
            }
            helper->registerExpressionReads(dimension, unknown, false);
            helper->invalidateContentHash(); }, Qt::QueuedConnection);

        return;
    }

    const KnobIPtr thisKnob = shared_from_this();
    for (const ExpressionReadRecorder::Read& read : unknown) {
        const KnobIPtr source = read.knob.lock();
        if (!source) {
            continue;
        }
        const int sourceDimension = (read.dimension >= 0) && (read.dimension < source->getDimension()) ? read.dimension : -1;
        // The recorder already dropped a read of the dimension and view being evaluated: the
        // recursion guard answers it with the stored value, so no change of it is to follow.
        // Another dimension, or this one at another view, is an ordinary dependency.
        if ((source == thisKnob) && (sourceDimension == -1)) {
            continue;
        }
        source->addListener(true, dimension, sourceDimension, thisKnob, read.view);
    }
}

void
KnobHelperPrivate::registerRFVListeners(int dimension,
                                        const std::string& expression)
{
    // The project's variables are the values rfv falls back to (see PyRFV::getVariable()), so an
    // edit of one the expression reads reaches it as the edit of a parameter it reads does.
    registerRFVListeners(dimension, KnobHelper::getRFVExpressionReads(expression));
}

void
KnobHelperPrivate::registerDriverRFVListeners(int dimension)
{
    KnobDriverPtr driver;
    {
        QMutexLocker k(&driversMutex);
        if ((dimension >= 0) && (dimension < (int)drivers.size())) {
            driver = drivers[dimension];
        }
    }
    const std::string name = driver ? driver->getProjectVariableName() : std::string();
    if (name.empty()) {
        return;
    }
    RenderContextReadSet reads;
    reads.add(RenderContextName::plain(name));
    registerRFVListeners(dimension, reads);
}

void
KnobHelperPrivate::registerRFVListeners(int dimension,
                                        const RenderContextReadSet& reads)
{
    KnobHolder* holder = this->holder.load(std::memory_order_acquire);
    AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || reads.empty()) {
        return;
    }
    KnobIPtr thisKnob = publicInterface->shared_from_this();
    const std::vector<RFV::VariableDeclaration> declared = RFV::getDeclaredVariables(project.get());
    for (const RFV::VariableDeclaration& variable : declared) {
        if ((variable.knob == thisKnob) || (!reads.readsAll() && !reads.contains(RenderContextName::plain(variable.name)))) {
            continue;
        }
        // A listener is registered once: each registration also files a dependency of the expression.
        KnobI::ListenerDimsMap listeners;
        variable.knob->getListeners(listeners);
        KnobI::ListenerDimsMap::const_iterator found = listeners.find(thisKnob);
        if ((found != listeners.end()) && (dimension < (int)found->second.size()) && found->second[dimension].isListening && found->second[dimension].isExpr) {
            continue;
        }
        variable.knob->addListener(true, dimension, -1, thisKnob);
    }
}

void
KnobHelperPrivate::parseListenersFromExpression(int dimension)
{
    // Extract pointers to knobs referred to by the expression
    // Our heuristic is quite simple: we replace in the python code all calls to:
    //  - getValue
    //  - getValueAtTime
    //  - getDerivativeAtTime
    //  - getIntegrateFromTimeToTime
    //  - get
    //  And replace them by addAsDependencyOf(thisParam) which will register the parameters as a dependency of this parameter
    //  Calls to metadata, metadataKeys and scene likewise become addMetadataAsDependencyOf(thisParam) on the node they are made on.

    std::string expressionCopy;

    {
        QMutexLocker k(&expressionMutex);
        expressionCopy = expressions[dimension].originalExpression;
    }
    parseListenersFromExpression(dimension, expressionCopy, false);
}

void
KnobHelperPrivate::parseListenersFromExpression(int dimension,
                                                const std::string& expressionCopy,
                                                bool readOnly)
{
    registerRFVListeners(dimension, expressionCopy);

    std::string script;
    const std::vector<bool> code = pythonCodeMask(expressionCopy);

    if (!extractAllOcurrences(expressionCopy, code, "getValue", false, 0, dimension, &script)) {
        return;
    }

    if (!extractAllOcurrences(expressionCopy, code, "getValueAtTime", false, 1, dimension, &script)) {
        return;
    }

    if (!extractAllOcurrences(expressionCopy, code, "getDerivativeAtTime", false, 1, dimension, &script)) {
        return;
    }

    if (!extractAllOcurrences(expressionCopy, code, "getIntegrateFromTimeToTime", false, 2, dimension, &script)) {
        return;
    }

    if (!extractAllOcurrences(expressionCopy, code, "get", true, -1, dimension, &script)) {
        return;
    }

    if (readOnly) {
        // Each read on its own, so one naming something that does not exist leaves the others.
        std::string guarded;
        std::size_t begin = 0;
        while (begin < script.size()) {
            std::size_t end = script.find('\n', begin);
            if (end == std::string::npos) {
                end = script.size();
            }
            if (end > begin) {
                guarded += "try:\n    " + script.substr(begin, end - begin) + "\nexcept Exception:\n    pass\n";
            }
            begin = end + 1;
        }
        script.swap(guarded);
    }

    extractMetadataReads(expressionCopy, code, "metadata", dimension, &script);
    extractMetadataReads(expressionCopy, code, "metadataKeys", dimension, &script);
    extractMetadataReads(expressionCopy, code, "scene", dimension, &script);
    // Read whether or not an evaluation reaches the call, as the parameters the expression names are.
    for (const std::string& path : extractCurveNetLiterals(expressionCopy, code)) {
        PyCurveNet::Location location;
        std::string unresolved;
        if (PyCurveNet::resolve(publicInterface, path, &location, &unresolved) == PyCurveNet::ResolveResult::eResolved) {
            publicInterface->addCurveNetRead(dimension, location.node);
        }
    }

    std::string declarations;
    try {
        declarations = declarePythonVariables(false, dimension, expressionCopy, false);
    } catch (const std::exception& e) {
        if (!readOnly) {
            throw;
        }
        qDebug() << e.what();

        return;
    }
    std::stringstream body;
    body << "frame=0\n";
    body << "view=0\n";
    body << declarations << '\n';
    if (!readOnly) {
        body << expressionCopy << '\n';
    }
    body << script;

    // Run in a function, as the evaluation is: at module scope the node names would stay in
    // __main__, and an expression naming a removed node would then find its dead wrapper there
    // and validate, instead of failing with a NameError.
    static const char* const kFunctionName = "NatronRegisterExpressionListeners";
    std::stringstream ss;
    ss << "def " << kFunctionName << "():\n";
    std::string line;
    while (std::getline(body, line)) {
        ss << "    " << line << '\n';
    }
    ss << kFunctionName << "()\n";
    script = ss.str();
    ///This will register the listeners
    std::string error;
    bool ok;
    bool scenePending;
    {
        PyRFV::ExpressionScope rfvScope(publicInterface, 0., ViewIdx(0));
        // The parse runs the expression body: a scene read must not compose a stage on the main thread here.
        const SceneExpressionQuery::NonBlockingScope nonBlocking;
        const SceneExpressionQuery::PendingScope pending(publicInterface->getHolder());
        ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, NULL);
        scenePending = pending.isPending();
    }
    if ( !error.empty() ) {
        qDebug() << error.c_str();
    }
    if (readOnly) {
        return;
    }
    if (!ok && scenePending) {
        // The body may have failed on a pending scene read's placeholder value (None()[0]), so it
        // is judged when the read completes; the reads it makes are still registered.
        parseListenersFromExpression(dimension, expressionCopy, true);

        return;
    }
    assert(ok);
    if (!ok) {
        throw std::runtime_error("KnobHelperPrivate::parseListenersFromExpression(): interpretPythonScript(" + script + ") failed!");
    }
} // KnobHelperPrivate::parseListenersFromExpression

namespace {

// Holds a new reference until released, the GIL being held for its whole life.
class PyObjectRef {
    PyObject* _object;

public:
    PyObjectRef()
        : _object(0)
    {
    }

    ~PyObjectRef()
    {
        Py_XDECREF(_object);
    }

    void reset(PyObject* object)
    {
        Py_XDECREF(_object);
        _object = object;
    }

    PyObject* get() const
    {
        return _object;
    }

    PyObject* release()
    {
        PyObject* object = _object;
        _object = 0;

        return object;
    }
};

bool
isPythonIdentifierStart(char c)
{
    return c == '_' || ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'));
}

bool
isPythonIdentifierChar(char c)
{
    return isPythonIdentifierStart(c) || ((c >= '0') && (c <= '9'));
}

// A new reference to names[0].names[1]... from __main__, or null with no Python error set.
PyObject*
lookupMainAttributes(const std::vector<std::string>& names)
{
    // The first name is a global of __main__; builtins are left to the script.
    PyObject* object = PyDict_GetItemString(PyModule_GetDict(NATRON_PYTHON_NAMESPACE::getMainModule()), names[0].c_str());
    if (!object) {
        return 0;
    }
    Py_INCREF(object);
    for (std::size_t n = 1; n < names.size(); ++n) {
        PyObject* attr = PyObject_GetAttrString(object, names[n].c_str());
        Py_DECREF(object);
        if (!attr) {
            PyErr_Clear();

            return 0;
        }
        object = attr;
    }

    return object;
}

// The function an expression of the form "ret = a.b.c" names, found the way the script
// "ret = a.b.c(frame, view)" finds it from __main__, or null (with no Python error set) if the
// expression has another form or a name does not resolve.
PyObject*
resolveExpressionFunction(const std::string& expr)
{
    static const std::string retPrefix("ret = ");

    if (expr.compare(0, retPrefix.size(), retPrefix) != 0) {
        return 0;
    }
    std::vector<std::string> names;
    std::size_t i = retPrefix.size();
    for (;;) {
        if ((i >= expr.size()) || !isPythonIdentifierStart(expr[i])) {
            return 0;
        }
        std::size_t end = i + 1;
        while ((end < expr.size()) && isPythonIdentifierChar(expr[end])) {
            ++end;
        }
        names.push_back(expr.substr(i, end - i));
        if (end == expr.size()) {
            break;
        }
        if (expr[end] != '.') {
            return 0;
        }
        i = end + 1;
    }

    PyObject* object = lookupMainAttributes(names);
    if (!object) {
        return 0;
    }
    if (!PyCallable_Check(object)) {
        Py_DECREF(object);

        return 0;
    }

    return object;
}

std::string
pythonParameterPath(KnobHolder* holder,
                    const std::string& knobName)
{
    const std::string appID = holder->getApp()->getAppIDString();
    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
    if (effect) {
        NodePtr node = effect->getNode();
        assert(node);

        return appID + "." + node->getFullyQualifiedName() + "." + knobName;
    }

    return appID + "." + knobName;
}

std::vector<std::string>
splitPythonAttributePath(const std::string& path)
{
    std::vector<std::string> names;
    std::size_t start = 0;
    for (std::size_t dot = path.find('.'); dot != std::string::npos; dot = path.find('.', start)) {
        names.push_back(path.substr(start, dot - start));
        start = dot + 1;
    }
    names.push_back(path.substr(start));

    return names;
}

std::string
expressionFunctionName(int dimension)
{
    std::stringstream ss;
    ss << "expression" << dimension;

    return ss.str();
}

// (frame, view) as the script "f(<time>, <view>)" written by a std::ostream passes them: the
// time rounded to 6 significant digits, an int when it reads as one. Null when the time does
// not read as a number literal (inf, nan).
PyObject*
makeExpressionArguments(double time,
                        int view)
{
    std::ostringstream timeStream;
    timeStream << time;
    const std::string timeText = timeStream.str();
    const char* buf = timeText.c_str();
    const int n = (int)timeText.size();
    if (n == 0) {
        return 0;
    }
    bool isInt = true;
    for (int c = 0; c < n; ++c) {
        if (!((buf[c] >= '0') && (buf[c] <= '9')) && (buf[c] != '-')) {
            isInt = false;
        }
        if ((buf[c] == 'n') || (buf[c] == 'N') || (buf[c] == 'i') || (buf[c] == 'I')) {
            return 0;
        }
    }
    PyObject* frame;
    if (isInt) {
        frame = PyLong_FromString(buf, 0, 10);
    } else {
        // Read the way Python reads the literal.
        const double rounded = PyOS_string_to_double(buf, 0, 0);
        if ((rounded == -1.0) && PyErr_Occurred()) {
            return 0;
        }
        frame = PyFloat_FromDouble(rounded);
    }
    if (!frame) {
        return 0;
    }
    PyObject* viewObj = PyLong_FromLong(view);
    if (!viewObj) {
        Py_DECREF(frame);

        return 0;
    }
    PyObject* args = PyTuple_New(2);
    if (!args) {
        Py_DECREF(frame);
        Py_DECREF(viewObj);

        return 0;
    }
    PyTuple_SET_ITEM(args, 0, frame); // steals
    PyTuple_SET_ITEM(args, 1, viewObj);

    return args;
}

} // anon namespace

// Whether the single-line expression is an expression on its own, so that "return" gives what
// "ret = " assigns: not a statement, an assignment or an empty line, which only the latter takes.
// The GIL must be held.
static bool
isPythonExpression(const std::string& expression)
{
    PyObject* code = Py_CompileString(expression.c_str(), "<expression>", Py_eval_input);
    if (!code) {
        PyErr_Clear();

        return false;
    }
    Py_DECREF(code);

    return true;
}

std::string
KnobHelper::validateExpression(const std::string& expression,
                               int dimension,
                               bool hasRetVariable,
                               std::string* resultAsString)
{
    return validateExpressionInternal(expression, dimension, hasRetVariable, resultAsString, 0);
}

std::string
KnobHelper::validateExpressionInternal(const std::string& expression,
                                       int dimension,
                                       bool hasRetVariable,
                                       std::string* resultAsString,
                                       PyObject** function)
{

#ifdef NATRON_RUN_WITHOUT_PYTHON
    throw std::invalid_argument("NATRON_RUN_WITHOUT_PYTHON is defined");
#endif
    PythonGILLocker pgl;
    PyObjectRef definedFunction;

    if ( expression.empty() ) {
        throw std::invalid_argument("empty expression");;
    }

    std::string error;
#if 0
    // the following is OK to detect that there's no "return" in the expression,
    // but fails if the expression contains e.g. "thisGroup"
    // see https://github.com/NatronGitHub/Natron/issues/294

    ///Try to compile the expression and evaluate it, if it doesn't have a good syntax, throw an exception
    ///with the error.
    {
        // first check that the expression does not contain return
        EXPR_RECURSION_LEVEL();

        if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(expression, &error, 0) ) {
            throw std::runtime_error(error);
        }
    }
#endif

    std::string exprCpy = expression;
    bool returnsDirectly = false;

    //if !hasRetVariable the expression is expected to be single-line
    if (!hasRetVariable) {
        std::size_t foundNewLine = expression.find("\n");
        if (foundNewLine != std::string::npos) {
            throw std::invalid_argument("unexpected new line character \'\\n\'");
        }
        // Eval mode rejects leading blanks that the generated "return (" line tolerates.
        const std::size_t firstNonBlank = expression.find_first_not_of(" \t");
        returnsDirectly = isPythonExpression(firstNonBlank == std::string::npos ? expression : expression.substr(firstNonBlank));
        exprCpy.insert(0, returnsDirectly ? "    return (" : "    ret = ");
    } else {
        exprCpy.insert(0, "    ");
        std::size_t foundNewLine = exprCpy.find("\n");
        while (foundNewLine != std::string::npos) {
            exprCpy.insert(foundNewLine + 1, "    ");
            foundNewLine = exprCpy.find("\n", foundNewLine + 1);
        }
    }

    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    KnobHolder* holder = held.holder;
    if (!holder) {
        throw std::runtime_error("This parameter cannot have an expression");
    }

    const std::string exprFuncPrefix = pythonParameterPath(holder, getName()) + ".";
    const std::string exprFuncName = expressionFunctionName(dimension);

    // The parenthesis closes on its own line, after any comment ending the expression.
    exprCpy.append(returnsDirectly ? "\n    )\n" : "\n    return ret\n");

    ///Now define the thisNode variable

    std::stringstream ss;
    ss << "def "  << exprFuncName << "(frame, view):\n";
    ss << _imp->declarePythonVariables(true, dimension, expression, true);

    std::string script = ss.str();
    script.append(exprCpy);
    script.append(exprFuncPrefix + exprFuncName + " = " + exprFuncName);

    std::string funcExecScript = "ret = " + exprFuncPrefix + exprFuncName;

    ///Try to compile the expression and evaluate it, if it doesn't have a good syntax, throw an exception
    ///with the error.
   {
        EXPR_RECURSION_LEVEL();

        {
            std::stringstream callSs;
            callSs << '\n'
                   << funcExecScript << '(' << getCurrentTime() << ", " << getCurrentView() << ")\n";
            script.append(callSs.str());
        }
        bool evaluated;
        bool scenePending;
        {
            PyRFV::ExpressionScope rfvScope(this, getCurrentTime(), getCurrentView());
            // Validating runs on the editing thread: a scene read must not compose a stage there.
            const SceneExpressionQuery::NonBlockingScope nonBlocking;
            const SceneExpressionQuery::PendingScope pending(holder);
            evaluated = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, 0);
            scenePending = pending.isPending();
        }
        if (function && (evaluated || scenePending)) {
            // The script bound the function it defined to its name in __main__; a pending read
            // was made by its call, so the definition before it ran.
            PyObject* defined = PyDict_GetItemString(PyModule_GetDict(NATRON_PYTHON_NAMESPACE::getMainModule()), exprFuncName.c_str());
            if (defined) {
                Py_INCREF(defined);
                definedFunction.reset(defined);
            }
        }
        if (scenePending) {
            // A pending read's placeholder can fail where the real value would not, so the
            // result is judged by the expression's first evaluation once the read completes.
            if (function) {
                *function = definedFunction.release();
            }

            return funcExecScript;
        }
        if (!evaluated) {
            throw std::runtime_error(error);
        }

        PyObject *ret = PyObject_GetAttrString(NATRON_PYTHON_NAMESPACE::getMainModule(), "ret"); //get our ret variable created above

        if ( !ret || PyErr_Occurred() ) {
#ifdef DEBUG
            PyErr_Print();
#endif
            throw std::runtime_error("return value must be assigned to the \"ret\" variable");
        }


        KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(this);
        KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(this);
        KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(this);
        KnobStringBase* isString = dynamic_cast<KnobStringBase*>(this);
        if (isDouble) {
            double r = isDouble->pyObjectToType<double>(ret);
            *resultAsString = QString::number(r).toStdString();
        } else if (isInt) {
            int r = isInt->pyObjectToType<int>(ret);
            *resultAsString = QString::number(r).toStdString();
        } else if (isBool) {
            bool r = isBool->pyObjectToType<bool>(ret);
            *resultAsString = r ? "True" : "False";
        } else {
            assert(isString);
            if (PyUnicode_Check(ret) || PyBytes_Check(ret)) {
                *resultAsString = isString->pyObjectToType<std::string>(ret);
            } else {
                int index = 0;
                if ( PyFloat_Check(ret) ) {
                    index = std::floor( (double)PyFloat_AsDouble(ret) + 0.5 );
                } else if ( PyLong_Check(ret) ) {
                    index = (int)PyLong_AsLong(ret);
                } else if (PyObject_IsTrue(ret) == 1) {
                    index = 1;
                }

                const AnimatingKnobStringHelper* isStringAnimated = dynamic_cast<const AnimatingKnobStringHelper* >(this);
                if (!isStringAnimated) {
                    return std::string();
                }
                isStringAnimated->stringFromInterpolatedValue(index, ViewSpec::current(), resultAsString);
            }
        }
    }

    if (function) {
        *function = definedFunction.release();
    }

    return funcExecScript;
} // KnobHelper::validateExpressionInternal

bool
KnobHelper::checkInvalidExpressions()
{
    // A destroyed node's effect can outlive it while a render thread or a script still holds it.
    // Its knobs have no node to declare in an expression's scope and nothing will run them again.
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const EffectInstance* holderEffect = dynamic_cast<const EffectInstance*>(held.holder);
    if (holderEffect) {
        const NodePtr holderNode = holderEffect->getNode();
        if (!holderNode || !holderNode->hostsEffect(holderEffect)) {
            return true;
        }
    }
    int ndims = getDimension();
    std::vector<std::pair<std::string, bool> > exprToReapply(ndims);
    {
        QMutexLocker k(&_imp->expressionMutex);
        for (int i = 0; i < ndims; ++i) {
            if ( !_imp->expressions[i].exprInvalid.empty() ) {
                exprToReapply[i] = std::make_pair(_imp->expressions[i].originalExpression, _imp->expressions[i].hasRet);
            }
        }
    }
    bool isInvalid = false;

    for (int i = 0; i < ndims; ++i) {
        if (!exprToReapply[i].first.empty() && !restoreExpressionOfReturnedNodes(i)) {
            setExpressionInternal(i, exprToReapply[i].first, exprToReapply[i].second, true, false);
        }
        std::string err;
        if ( !isExpressionValid(i, &err) ) {
            isInvalid = true;
        }
    }

    return !isInvalid;
}

bool
KnobHelper::restoreExpressionOfReturnedNodes(int dimension)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return false;
#else
    KnobHolder* holder = getHolder();
    if (!holder || !holder->getApp()) {
        return false;
    }
    std::vector<std::pair<NodeWPtr, std::string>> missingNodes;
    std::string original;
    {
        QMutexLocker k(&_imp->expressionMutex);
        missingNodes = _imp->expressions[dimension].missingNodes;
        original = _imp->expressions[dimension].originalExpression;
    }
    if (missingNodes.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < missingNodes.size(); ++i) {
        NodePtr node = missingNodes[i].first.lock();
        if (!node || !node->isActivated() || (node->getFullyQualifiedName() != missingNodes[i].second)) {
            return false;
        }
    }

    PythonGILLocker pgl;
    PyObjectRef function;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& e = _imp->expressions[dimension];
        if (e.missingNodes.empty() || (e.originalExpression != original) || !e.function) {
            return false;
        }
        Py_INCREF(e.function);
        function.reset(e.function);
    }
    // The parameter's object may have been declared again while the expression was invalid.
    PyObjectRef parameter;
    parameter.reset(lookupMainAttributes(splitPythonAttributePath(pythonParameterPath(holder, getName()))));
    if (!parameter.get() || (PyObject_SetAttrString(parameter.get(), expressionFunctionName(dimension).c_str(), function.get()) != 0)) {
        PyErr_Clear();

        return false;
    }
    clearExpressionsResults(dimension);
    setExpressionInvalid(dimension, true, std::string());

    return true;
#endif
}

void
KnobHelper::setExpressionMissingNode(int dimension,
                                     const NodePtr& node,
                                     const std::string& error)
{
    if (!node || (dimension < 0) || (dimension >= getDimension())) {
        return;
    }
    const std::string nodeName = node->getFullyQualifiedName();
    bool wasInvalid = false;
    bool recorded = false;
    {
        QMutexLocker k(&_imp->expressionMutex);
        Expr& e = _imp->expressions[dimension];
        if (e.originalExpression.empty()) {
            return;
        }
        wasInvalid = !e.exprInvalid.empty();
        if (!wasInvalid) {
            e.missingNodes.clear();
        }
        // Already invalid for another reason, it still needs the record: a run while the node is
        // still reachable would otherwise make it valid again on the node's values.
        bool known = false;
        for (std::size_t i = 0; i < e.missingNodes.size(); ++i) {
            if (e.missingNodes[i].first.lock() == node) {
                known = true;
                break;
            }
        }
        if (!known) {
            e.missingNodes.push_back(std::make_pair(NodeWPtr(node), nodeName));
            recorded = true;
        }
    }
    // Results cached from the node would otherwise still be served in place of the knob's own value.
    clearExpressionsResults(dimension);
    setExpressionInvalid(dimension, false, error);
    if (wasInvalid && recorded) {
        // Indexed when it became invalid, before the node was recorded.
        const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
        const AppInstancePtr app = held.holder ? held.holder->getApp() : AppInstancePtr();
        if (app) {
            app->addInvalidExpressionKnob(shared_from_this());
        }
    }
}

void
KnobHelper::getExpressionMissingNodeNames(int dimension,
                                          std::set<std::string>* names) const
{
    if ((dimension < 0) || (dimension >= getDimension())) {
        return;
    }
    QMutexLocker k(&_imp->expressionMutex);
    const Expr& e = _imp->expressions[dimension];
    for (std::size_t i = 0; i < e.missingNodes.size(); ++i) {
        const std::string& fullName = e.missingNodes[i].second;
        const std::size_t dot = fullName.rfind('.');
        names->insert((dot == std::string::npos) ? fullName : fullName.substr(dot + 1));
    }
}

bool
KnobHelper::isExpressionValid(int dimension,
                              std::string* error) const
{
    int ndims = getDimension();

    if ( (dimension < 0) || (dimension >= ndims) ) {
        return false;
    }
    {
        QMutexLocker k(&_imp->expressionMutex);
        if (error) {
            *error = _imp->expressions[dimension].exprInvalid;
        }

        return _imp->expressions[dimension].exprInvalid.empty();
    }
}

void
KnobHelper::setExpressionInvalid(int dimension,
                                 bool valid,
                                 const std::string& error)
{
    int ndims = getDimension();

    if ( (dimension < 0) || (dimension >= ndims) ) {
        return;
    }
    // Every read of a failing expression lands here. Were a repeat counted as a content write, no
    // metadata derived while one runs could be stored, and each read of the node's hash or metadata
    // would derive it again with everything upstream of it.
    {
        QMutexLocker k(&_imp->expressionMutex);
        // A failed evaluation leaves the record: with a node it reads gone, failing is expected.
        if (valid) {
            _imp->expressions[dimension].missingNodes.clear();
        }
        const std::string& current = _imp->expressions[dimension].exprInvalid;
        if ((current == error) && (current.empty() == valid)) {
            return;
        }
    }
    KnobContentWrite write;
    bool wasValid;
    {
        QMutexLocker k(&_imp->expressionMutex);
        wasValid = _imp->expressions[dimension].exprInvalid.empty();
        _imp->expressions[dimension].exprInvalid = error;
    }
    invalidateContentHash();
    // A failing expression read lands here on a render thread.
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const AppInstancePtr app = held.holder ? held.holder->getApp() : AppInstancePtr();
    if (app) {
        if (wasValid && !valid) {
            app->addInvalidExpressionKnob(std::const_pointer_cast<KnobI>(shared_from_this()));
            if (_signalSlotHandler) {
                _signalSlotHandler->s_expressionChanged(dimension);
            }
        } else if (!wasValid && valid) {
            bool haveOtherExprInvalid = false;
            {
                QMutexLocker k(&_imp->expressionMutex);
                for (int i = 0; i < ndims; ++i) {
                    if (i != dimension) {
                        if (!_imp->expressions[i].exprInvalid.empty()) {
                            haveOtherExprInvalid = true;
                            break;
                        }
                    }
                }
            }
            if (!haveOtherExprInvalid) {
                app->removeInvalidExpressionKnob(this);
            }
            if (_signalSlotHandler) {
                _signalSlotHandler->s_expressionChanged(dimension);
            }
        }
    }
} // KnobHelper::setExpressionInvalid

void
KnobHelper::setExpressionInternal(int dimension,
                                  const std::string& expression,
                                  bool hasRetVariable,
                                  bool clearResults,
                                  bool failIfInvalid)
{
    KnobContentWrite write;
    if (!supportsExpressions()) {
        throw std::invalid_argument("This parameter does not support expressions");
    }
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    assert( dimension >= 0 && dimension < getDimension() );

    PythonGILLocker pgl;

    ///Clear previous expr
    clearExpression(dimension, clearResults);

    if ( expression.empty() ) {
        return;
    }

    bool hasReadDependencies;
    {
        QMutexLocker k(&_imp->expressionMutex);
        hasReadDependencies = !_imp->expressions[dimension].readDependencyExpression.empty() || _imp->expressions[dimension].readTargets;
    }
    if (hasReadDependencies) {
        // The expression's reads replace the read dependency source's until it is cleared.
        removeExpressionDependencies(dimension, NULL);
    }

    std::string exprResult;
    std::string exprCpy;
    std::string exprInvalid;
    PyObject* function = 0;
    const U64 functionGeneration = gExpressionFunctionsGeneration.load();
    ExpressionReadRecorder validationReads(this, dimension, getCurrentView());
    try {
        exprCpy = validateExpressionInternal(expression, dimension, hasRetVariable, &exprResult, &function);
    } catch (const std::exception &e) {
        exprInvalid = e.what();
        exprCpy = expression;
        if (failIfInvalid) {
            if (hasReadTargets(dimension)) {
                reregisterReadTargets(dimension);
            }
            throw;
        }
    }

    //Set internal fields

    {
        QMutexLocker k(&_imp->expressionMutex);
        _imp->expressions[dimension].hasRet = hasRetVariable;
        _imp->expressions[dimension].expression = exprCpy;
        _imp->expressions[dimension].originalExpression = expression;
        _imp->everHadExpression.store(true, std::memory_order_release);
        _imp->expressions[dimension].exprInvalid = exprInvalid;
        std::swap(function, _imp->expressions[dimension].function);
        // Without a function the first evaluation looks it up.
        _imp->expressions[dimension].functionGeneration = _imp->expressions[dimension].function ? functionGeneration : 0;
    }
    Py_XDECREF(function);

    if ( getHolder() ) {
        //Parse listeners of the expression, to keep track of dependencies to indicate them to the user.

        if ( exprInvalid.empty() ) {
            {
                EXPR_RECURSION_LEVEL();
                _imp->parseListenersFromExpression(dimension);
            }
            registerExpressionReads(dimension, validationReads, false);
            std::string readCycle;
            {
                QMutexLocker k(&_imp->expressionMutex);
                readCycle = _imp->expressions[dimension].readCycle;
            }
            if (!readCycle.empty()) {
                if (failIfInvalid) {
                    clearExpression(dimension, clearResults);
                    throw std::invalid_argument(readCycle);
                }
                setExpressionInvalid(dimension, false, readCycle);
            }
        } else {
            AppInstancePtr app = getHolder()->getApp();
            if (app) {
                app->addInvalidExpressionKnob( shared_from_this() );
            }
        }
    }

    onExpressionReplaced(dimension);

    //Notify the expr. has changed
    expressionChanged(dimension);
} // KnobHelper::setExpressionInternal

void
KnobHelper::replaceNodeNameInExpressionCode(int dimension,
                                            const std::string& oldName,
                                            const std::string& newName)
{
    if ((dimension < 0) || (dimension >= _imp->dimension) || oldName.empty()) {
        return;
    }
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(getHolder());
    if (!isEffect) {
        return;
    }
    const std::string expression = getExpression(dimension);
    if (expression.empty()) {
        return;
    }

    const std::vector<bool> code = pythonCodeMask(expression);
    const std::vector<std::pair<std::size_t, std::size_t>> paths = getNodePathLiterals(expression, code);
    const auto inPath = [&](std::size_t pos, std::size_t after) {
        for (std::size_t i = 0; i < paths.size(); ++i) {
            if ((pos >= paths[i].first) && (after <= paths[i].second)) {
                return ((pos == paths[i].first) || (expression[pos - 1] == '.')) && ((after == paths[i].second) || (expression[after] == '.'));
            }
        }

        return false;
    };
    std::string renamed;
    std::size_t copiedUpTo = 0;
    std::size_t pos = expression.find(oldName);
    while (pos != std::string::npos) {
        const std::size_t after = pos + oldName.size();
        const bool identifier = code[pos] && !((pos > 0) && isIdentifierCharacter(expression[pos - 1])) && !((after < expression.size()) && isIdentifierCharacter(expression[after]));
        if (!identifier && !inPath(pos, after)) {
            pos = expression.find(oldName, pos + 1);
            continue;
        }
        renamed.append(expression, copiedUpTo, pos - copiedUpTo);
        renamed.append(newName);
        copiedUpTo = after;
        pos = expression.find(oldName, after);
    }
    if (copiedUpTo == 0) {
        return;
    }
    renamed.append(expression, copiedUpTo, std::string::npos);

    const bool hasRetVar = isExpressionUsingRetVariable(dimension);
    isEffect->beginChanges();
    try {
        setExpression(dimension, renamed, hasRetVar, false);
    } catch (...) {
    }
    isEffect->endChanges(true);
}

std::string
renameKnobInExpressionCode(const std::string& expression,
                           const std::string& oldKnobName,
                           const std::string& newKnobName,
                           const std::set<std::string>& ownerNames)
{
    if (expression.empty() || oldKnobName.empty() || (oldKnobName == newKnobName) || ownerNames.empty()) {
        return expression;
    }
    const std::vector<bool> code = pythonCodeMask(expression);
    // The identifier ending just before position end, which must be code.
    const auto identifierBefore = [&](std::size_t end) {
        std::size_t begin = end;
        while ((begin > 0) && code[begin - 1] && isIdentifierCharacter(expression[begin - 1])) {
            --begin;
        }

        return expression.substr(begin, end - begin);
    };
    const auto isOwnerAttribute = [&](std::size_t dot) {
        return (dot > 0) && code[dot] && (expression[dot] == '.') && (ownerNames.count(identifierBefore(dot)) > 0);
    };
    static const std::string kGetParam("getParam(");

    std::string renamed;
    std::size_t copiedUpTo = 0;
    std::size_t pos = expression.find(oldKnobName);
    while (pos != std::string::npos) {
        const std::size_t after = pos + oldKnobName.size();
        bool rename = false;
        if (code[pos]) {
            // owner.oldKnobName as an attribute.
            rename = (pos > 0) && !((after < expression.size()) && isIdentifierCharacter(expression[after])) && isOwnerAttribute(pos - 1);
        } else if ((pos > 0) && (after < expression.size())) {
            // owner.getParam("oldKnobName"), the name being the whole literal.
            const char quote = expression[pos - 1];
            const std::size_t open = pos - 1;
            rename = ((quote == '"') || (quote == '\'')) && (expression[after] == quote) && (open >= kGetParam.size() + 1) && code[open - 1] && (expression.compare(open - kGetParam.size(), kGetParam.size(), kGetParam) == 0) && isOwnerAttribute(open - kGetParam.size() - 1);
        }
        if (!rename) {
            pos = expression.find(oldKnobName, pos + 1);
            continue;
        }
        renamed.append(expression, copiedUpTo, pos - copiedUpTo);
        renamed.append(newKnobName);
        copiedUpTo = after;
        pos = expression.find(oldKnobName, after);
    }
    if (copiedUpTo == 0) {
        return expression;
    }
    renamed.append(expression, copiedUpTo, std::string::npos);

    return renamed;
}

bool
KnobHelper::isExpressionUsingRetVariable(int dimension) const
{
    QMutexLocker k(&_imp->expressionMutex);

    return _imp->expressions[dimension].hasRet;
}

// The end of the identifier starting at begin in str, all of it code.
static std::size_t
identifierEnd(const std::string& str,
              const std::vector<bool>& code,
              std::size_t begin,
              std::size_t end)
{
    std::size_t i = begin;

    while ((i < end) && code[i] && isIdentifierCharacter(str[i])) {
        ++i;
    }

    return i;
}

static std::size_t
skipBlanks(const std::string& str,
           const std::vector<bool>& code,
           std::size_t begin,
           std::size_t end)
{
    std::size_t i = begin;

    while ((i < end) && code[i] && std::isblank((unsigned char)str[i])) {
        ++i;
    }

    return i;
}

// Whether expression gives one value at every time given that every knob it reads does: its code
// names only numbers, operators, keywords and value reads, written <owner>.<knob>.get() or
// <owner>.<knob>.getValue(<dimension>), of the knobs knobNames and the nodes ownerNames. Anything
// else makes it dependent, including every call of a bare name: expressions resolve those from
// __main__ on each call, where a user may rebind or make them stateful.
static bool
isExpressionCodeTimeIndependent(const std::string& expression,
                                bool hasRet,
                                const std::set<std::string>& knobNames,
                                const std::set<std::string>& ownerNames)
{
    static const std::set<std::string> kKeywordNames = {
        "and", "or", "not", "if", "else", "True", "False", "None"
    };
    static const std::set<std::string> kComponentNames = { "x", "y", "z", "w", "r", "g", "b", "a" };
    static const std::string kPunctuation("+-*/%()[],<>=!&|^~");

    const std::vector<bool> code = pythonCodeMask(expression);
    std::size_t begin = 0;
    std::size_t end = expression.size();

    if (hasRet) {
        // One statement, on one line: ret = <expression>.
        std::size_t statementBegin = std::string::npos;
        std::size_t lineBegin = 0;
        while (lineBegin < expression.size()) {
            std::size_t lineEnd = expression.find('\n', lineBegin);
            if (lineEnd == std::string::npos) {
                lineEnd = expression.size();
            }
            for (std::size_t i = lineBegin; i < lineEnd; ++i) {
                if (code[i] && !std::isspace((unsigned char)expression[i])) {
                    if (statementBegin != std::string::npos) {
                        return false;
                    }
                    statementBegin = i;
                    end = lineEnd;
                    break;
                }
            }
            lineBegin = lineEnd + 1;
        }
        if (statementBegin == std::string::npos) {
            return false;
        }
        const std::size_t nameEnd = identifierEnd(expression, code, statementBegin, end);
        if (expression.compare(statementBegin, nameEnd - statementBegin, "ret") != 0) {
            return false;
        }
        const std::size_t equal = skipBlanks(expression, code, nameEnd, end);
        if ((equal >= end) || (expression[equal] != '=') || ((equal + 1 < end) && (expression[equal + 1] == '='))) {
            return false;
        }
        begin = equal + 1;
    }

    // Whether the last token closed a value read, whose components may be named.
    bool afterRead = false;
    std::size_t i = begin;
    while (i < end) {
        const char c = expression[i];
        if (!code[i]) {
            while ((i < end) && !code[i]) {
                ++i;
            }
            afterRead = false;
            continue;
        }
        if (std::isspace((unsigned char)c)) {
            ++i;
            continue;
        }
        if (std::isdigit((unsigned char)c) || ((c == '.') && (i + 1 < end) && std::isdigit((unsigned char)expression[i + 1]))) {
            while ((i < end) && (std::isdigit((unsigned char)expression[i]) || (expression[i] == '.'))) {
                ++i;
            }
            if ((i < end) && ((expression[i] == 'e') || (expression[i] == 'E'))) {
                ++i;
                if ((i < end) && ((expression[i] == '+') || (expression[i] == '-'))) {
                    ++i;
                }
                while ((i < end) && std::isdigit((unsigned char)expression[i])) {
                    ++i;
                }
            }
            if ((i < end) && ((expression[i] == 'j') || (expression[i] == 'J'))) {
                ++i;
            }
            // An attribute of a number, as in 1..__class__, reaches past arithmetic.
            if ((i < end) && code[i] && (isIdentifierCharacter(expression[i]) || (expression[i] == '.'))) {
                return false;
            }
            afterRead = false;
            continue;
        }
        if (c == '.') {
            if (!afterRead) {
                return false;
            }
            const std::size_t nameEnd = identifierEnd(expression, code, i + 1, end);
            if (kComponentNames.count(expression.substr(i + 1, nameEnd - i - 1)) == 0) {
                return false;
            }
            i = nameEnd;
            if ((i < end) && code[i] && ((expression[i] == '(') || (expression[i] == '.'))) {
                return false;
            }
            afterRead = false;
            continue;
        }
        if (std::isalpha((unsigned char)c) || (c == '_')) {
            std::vector<std::string> chain;
            std::size_t j = i;
            for (;;) {
                const std::size_t nameEnd = identifierEnd(expression, code, j, end);
                if (nameEnd == j) {
                    return false;
                }
                chain.push_back(expression.substr(j, nameEnd - j));
                j = nameEnd;
                if ((j < end) && code[j] && (expression[j] == '.')) {
                    ++j;
                    continue;
                }
                break;
            }
            i = j;
            afterRead = false;
            if (chain.size() == 1) {
                // The prefix of a string literal other than an f-string, whose fields are code.
                if ((i < end) && ((expression[i] == '\'') || (expression[i] == '"')) && (chain[0].size() <= 2) && (chain[0].find_first_not_of("rRbBuU") == std::string::npos)) {
                    continue;
                }
                if (kKeywordNames.count(chain[0]) == 0) {
                    return false;
                }
                continue;
            }
            if ((chain.size() != 3) || ((chain[2] != "get") && (chain[2] != "getValue"))) {
                return false;
            }
            if ((chain[0] != "thisNode") && (chain[0] != "thisGroup") && (ownerNames.count(chain[0]) == 0)) {
                return false;
            }
            if (knobNames.count(chain[1]) == 0) {
                return false;
            }
            i = skipBlanks(expression, code, i, end);
            if ((i >= end) || (expression[i] != '(')) {
                return false;
            }
            i = skipBlanks(expression, code, i + 1, end);
            if (chain[2] == "getValue") {
                while ((i < end) && code[i] && std::isdigit((unsigned char)expression[i])) {
                    ++i;
                }
                i = skipBlanks(expression, code, i, end);
            }
            if ((i >= end) || !code[i] || (expression[i] != ')')) {
                return false;
            }
            ++i;
            afterRead = true;
            continue;
        }
        if (kPunctuation.find(c) == std::string::npos) {
            return false;
        }
        afterRead = false;
        ++i;
    }

    return true;
} // isExpressionCodeTimeIndependent

// Whether knob reads the same value at every time: nothing animates it or makes it read anything
// but itself.
static bool
isKnobValueTimeIndependent(const KnobIPtr& knob)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
    if (!helper || helper->hasDrivers() || helper->hasValueOverrides()) {
        return false;
    }
    bool hasExpression;
    bool readsOutsideKnob;
    helper->getContentHashDependencies(&hasExpression, &readsOutsideKnob);
    if (hasExpression || readsOutsideKnob) {
        return false;
    }
    for (int i = 0; i < helper->getDimension(); ++i) {
        if (helper->isAnimated(i, ViewSpec::all())) {
            return false;
        }
    }

    return true;
}

bool
KnobHelper::computeExpressionTimeIndependence(int dimension) const
{
    if ((dimension < 0) || (dimension >= _imp->dimension)) {
        return false;
    }
    std::string expression;
    bool hasRet;
    bool usable;
    std::list<std::pair<KnobIWPtr, int>> dependencies;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& e = _imp->expressions[dimension];
        expression = e.originalExpression;
        hasRet = e.hasRet;
        usable = !expression.empty() && e.exprInvalid.empty() && e.readCycle.empty() && e.metadataDependencies.empty() && e.curveReads.empty() && e.missingNodes.empty();
        dependencies = e.dependencies;
    }

    // Each knob is looked at with none of this knob's locks held.
    bool independent = usable;
    std::set<std::string> knobNames;
    std::set<std::string> ownerNames;
    for (std::list<std::pair<KnobIWPtr, int>>::const_iterator it = dependencies.begin(); independent && (it != dependencies.end()); ++it) {
        const KnobIPtr knob = it->first.lock();
        if (!knob || (knob.get() == this) || !isKnobValueTimeIndependent(knob)) {
            independent = false;
            break;
        }
        knobNames.insert(knob->getName());
        KnobHolderPtr pin;
        const KnobHelper* knobHelper = dynamic_cast<const KnobHelper*>(knob.get());
        const EffectInstance* owner = dynamic_cast<const EffectInstance*>(knobHelper ? knobHelper->pinHolder(&pin) : 0);
        if (owner) {
            ownerNames.insert(owner->getScriptName_mt_safe());
        }
    }

    return independent && isExpressionCodeTimeIndependent(expression, hasRet, knobNames, ownerNames);
} // KnobHelper::computeExpressionTimeIndependence

bool
KnobHelper::getExpressionDependencies(int dimension,
                                      std::list<std::pair<KnobIWPtr, int> >& dependencies) const
{
    QMutexLocker k(&_imp->expressionMutex);

    if ( !_imp->expressions[dimension].expression.empty() ) {
        dependencies = _imp->expressions[dimension].dependencies;

        return true;
    }

    return false;
}

void
KnobHelper::addMetadataDependency(int dimension,
                                  const NodePtr& node)
{
    if (!node || (dimension < 0) || (dimension >= _imp->dimension)) {
        return;
    }
    const NodePtr holderNode = _imp->pinHolderNode();
    const bool ownNode = holderNode == node;

    // Each hash would fold the other's last value, so every recompute would move both again.
    // A knob outside its node's hash can still be folded into another node's through an expression.
    const Node* foldingNode = (holderNode && holderNode->knobMetadataReadsFoldIntoHash(*this)) ? holderNode.get() : 0;
    if (!ownNode && node->hashDependsOn(foldingNode, this, dimension)) {
        QMutexLocker k(&_imp->expressionMutex);
        _imp->expressions[dimension].readCycle = "reading the metadata of " + node->getFullyQualifiedName() + " forms a cycle: its hash depends on " + (holderNode ? holderNode->getFullyQualifiedName() + "." : std::string()) + getName();

        return;
    }
    {
        QMutexLocker k(&_imp->expressionMutex);
        std::list<NodeWPtr>& dependencies = _imp->expressions[dimension].metadataDependencies;
        for (std::list<NodeWPtr>::const_iterator it = dependencies.begin(); it != dependencies.end(); ++it) {
            if (it->lock() == node) {
                return;
            }
        }
        dependencies.push_back(node);
    }
    gExpressionMetadataDependencies.fetch_add(1, std::memory_order_relaxed);
    moveHashedMetadataSourcesGeneration();
    // A render-hashed knob's own node drops its expression results on every hash change, which is
    // whenever its metadata can change but for Node::onMetadataChangedUnderSameHash(), which looks
    // at the node's own knobs; a knob outside the hash is cleared by nothing else.
    if (!ownNode || !isRenderHashed()) {
        node->addMetadataReader(shared_from_this(), dimension);
    }
}

bool
KnobHelper::anyExpressionReadsMetadata()
{
    return gExpressionMetadataDependencies.load() > 0;
}

U64
KnobHelper::getHashedMetadataSourcesGeneration()
{
    return gHashedMetadataSourcesGeneration.load();
}

void
KnobHelper::moveHashedMetadataSourcesGeneration()
{
    gHashedMetadataSourcesGeneration.fetch_add(1, std::memory_order_relaxed);
}

void
KnobHelper::restoreExpressionFunctions()
{
#ifndef NATRON_RUN_WITHOUT_PYTHON
    KnobHolder* holder = getHolder();
    if (!holder || !holder->getApp()) {
        return;
    }
    PythonGILLocker pgl;
    const int ndims = getDimension();
    for (int i = 0; i < ndims; ++i) {
        std::string original;
        bool hasRet = false;
        PyObjectRef function;
        {
            QMutexLocker k(&_imp->expressionMutex);
            const Expr& e = _imp->expressions[i];
            if (!e.exprInvalid.empty()) {
                continue;
            }
            original = e.originalExpression;
            hasRet = e.hasRet;
            Py_XINCREF(e.function);
            function.reset(e.function);
        }
        if (original.empty()) {
            continue;
        }
        if (function.get()) {
            PyObjectRef parameter;
            parameter.reset(lookupMainAttributes(splitPythonAttributePath(pythonParameterPath(holder, getName()))));
            if (parameter.get() && (PyObject_SetAttrString(parameter.get(), expressionFunctionName(i).c_str(), function.get()) == 0)) {
                continue;
            }
            PyErr_Clear();
        }
        setExpressionInternal(i, original, hasRet, false, false);
    }
#endif
}

void
KnobHelper::moveExpressionFunctionsGeneration()
{
    gExpressionFunctionsGeneration.fetch_add(1, std::memory_order_relaxed);
}

U64
KnobHelper::getExpressionFunctionsResolvedCount()
{
    return gExpressionFunctionsResolved.load();
}

U64
KnobHelper::getExpressionScriptsRunCount()
{
    return gExpressionScriptsRun.load();
}

U64
KnobHelper::getExpressionEvaluationCount()
{
    return gExpressionEvaluations.load();
}

U64
KnobHelper::getExpressionResultStoresDroppedByGeneration()
{
    return gExpressionResultStoresDroppedByGeneration.load();
}

U64
KnobHelper::getExpressionResultStoresDroppedByBindings()
{
    return gExpressionResultStoresDroppedByBindings.load();
}

U64
KnobHelper::getExpressionResultClears()
{
    return gExpressionResultClears.load();
}

void
KnobHelper::noteExpressionResultStoreDropped(bool byBindings)
{
    (byBindings ? gExpressionResultStoresDroppedByBindings : gExpressionResultStoresDroppedByGeneration).fetch_add(1, std::memory_order_relaxed);
}

void
KnobHelper::noteExpressionResultsCleared()
{
    gExpressionResultClears.fetch_add(1, std::memory_order_relaxed);
}

void
KnobHelper::settleHolderHash() const
{
    if (Node::isHashComputeInProgress()) {
        return;
    }
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const EffectInstance* effect = dynamic_cast<const EffectInstance*>(held.holder);
    if (effect) {
        (void)effect->getHash();
    }
}

void
KnobHelper::appendHashedMetadataSources(int dimension,
                                        std::vector<NodePtr>* sources,
                                        std::set<std::pair<const KnobI*, int>>* visited) const
{
    if ((dimension < 0) || (dimension >= getDimension()) || !visited->insert(std::make_pair(static_cast<const KnobI*>(this), dimension)).second) {
        return;
    }
    // Follows getDimensionContentHashRecursive(): the sources are the nodes whose hashes it folds.
    std::pair<int, KnobIPtr> master = getMaster(dimension);
    if (master.second && (master.first >= 0) && (master.first < master.second->getDimension())) {
        const KnobHelper* masterHelper = dynamic_cast<const KnobHelper*>(master.second.get());
        if (masterHelper) {
            masterHelper->appendHashedMetadataSources(master.first, sources, visited);
        }

        return;
    }

    std::list<std::pair<KnobIWPtr, int>> dependencies;
    std::list<NodeWPtr> metadataDependencies;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        if (expr.originalExpression.empty() && !expr.readTargets) {
            return;
        }
        dependencies = expr.dependencies;
        metadataDependencies = expr.metadataDependencies;
    }
    const NodePtr holderNode = _imp->pinHolderNode();
    for (std::list<NodeWPtr>::const_iterator it = metadataDependencies.begin(); it != metadataDependencies.end(); ++it) {
        NodePtr source = it->lock();
        if (source && (source != holderNode) && (std::find(sources->begin(), sources->end(), source) == sources->end())) {
            sources->push_back(source);
        }
    }
    for (std::list<std::pair<KnobIWPtr, int>>::const_iterator it = dependencies.begin(); it != dependencies.end(); ++it) {
        KnobIPtr dep = it->first.lock();
        const KnobHelper* depHelper = dynamic_cast<const KnobHelper*>(dep.get());
        if (depHelper) {
            depHelper->appendHashedMetadataSources(it->second, sources, visited);
        }
    }
}

bool
KnobHelper::expressionReadClosesMetadataCycle(int dimension,
                                              int readDimension,
                                              const KnobHelper* read,
                                              std::string* message) const
{
    if (!read || !anyExpressionReadsMetadata()) {
        return false;
    }
    std::vector<NodePtr> sources;
    std::set<std::pair<const KnobI*, int>> visited;
    read->appendHashedMetadataSources(readDimension, &sources, &visited);
    if (sources.empty()) {
        return false;
    }
    const NodePtr holderNode = _imp->pinHolderNode();
    const Node* foldingNode = (holderNode && holderNode->knobMetadataReadsFoldIntoHash(*this)) ? holderNode.get() : 0;
    for (std::vector<NodePtr>::const_iterator it = sources.begin(); it != sources.end(); ++it) {
        if ((it->get() == foldingNode) || (*it)->hashDependsOn(foldingNode, this, dimension)) {
            *message = "reading " + read->getName() + " forms a cycle: it reads the metadata of " + (*it)->getFullyQualifiedName() + ", whose hash depends on " + (holderNode ? holderNode->getFullyQualifiedName() + "." : std::string()) + getName();

            return true;
        }
    }

    return false;
}

void
KnobHelper::getMetadataDependencies(int dimension,
                                    std::list<NodePtr>* nodes) const
{
    QMutexLocker k(&_imp->expressionMutex);

    for (int i = 0; i < _imp->dimension; ++i) {
        if ((dimension != -1) && (dimension != i)) {
            continue;
        }
        const std::list<NodeWPtr>& dependencies = _imp->expressions[i].metadataDependencies;
        for (std::list<NodeWPtr>::const_iterator it = dependencies.begin(); it != dependencies.end(); ++it) {
            NodePtr node = it->lock();
            if (node) {
                nodes->push_back(node);
            }
        }
    }
}

void
KnobHelper::unregisterDriverRFVListener(int dimension,
                                        const std::string& name)
{
    std::string source;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        source = expr.originalExpression.empty() ? expr.readDependencyExpression : expr.originalExpression;
    }
    const RenderContextReadSet sourceReads = KnobHelper::getRFVExpressionReads(source);
    if (sourceReads.readsAll() || sourceReads.contains(RenderContextName::plain(name))) {
        return;
    }
    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
    AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return;
    }
    for (const RFV::VariableDeclaration& variable : RFV::getDeclaredVariables(project.get())) {
        if (variable.name != name) {
            continue;
        }
        bool isTarget = false;
        {
            QMutexLocker k(&_imp->expressionMutex);
            const Expr& expr = _imp->expressions[dimension];
            if (expr.originalExpression.empty() && expr.readTargets) {
                for (const ReadTargets::Target& target : expr.readTargets->targets) {
                    isTarget |= (target.knob.lock() == variable.knob);
                }
            }
        }
        if (!isTarget) {
            removeExpressionDependencies(dimension, variable.knob.get());
        }
    }
}

void
KnobHelper::removeExpressionDependencies(int dimension,
                                         const KnobI* dependency)
{
    KnobIPtr thisShared = shared_from_this();
    {
        std::list<std::pair<KnobIWPtr, int> > dependencies;
        {
            // The mutex addListener() and every reader of the list take.
            QMutexLocker kk(&_imp->expressionMutex);
            std::list<std::pair<KnobIWPtr, int>>& all = _imp->expressions[dimension].dependencies;
            for (std::list<std::pair<KnobIWPtr, int>>::iterator it = all.begin(); it != all.end();) {
                if (!dependency || (it->first.lock().get() == dependency)) {
                    dependencies.push_back(*it);
                    it = all.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (std::list<std::pair<KnobIWPtr, int> >::iterator it = dependencies.begin();
             it != dependencies.end(); ++it) {
            KnobIPtr otherKnob = it->first.lock();
            KnobHelper* other = dynamic_cast<KnobHelper*>( otherKnob.get() );
            // A driver destroyed first, as when a project reset or group teardown frees nodes in any
            // order, leaves an expired entry here: its listener record died with it, so there is
            // nothing left to unregister.
            if (!other) {
                continue;
            }
            if ( getHolder() ) {
                getHolder()->onKnobSlaved(thisShared, otherKnob, dimension, false, true);
            }

            // In place: a driver read by many knobs would otherwise copy all of its listeners for
            // each of them that stops reading it.
            QWriteLocker otherMastersLocker(&other->_imp->mastersMutex);
            ListenerDimsMap::iterator listener = other->_imp->listeners.find(thisShared);
            if (listener != other->_imp->listeners.end()) {
                assert(dimension < (int)listener->second.size());
                listener->second[dimension].stopListening();

                bool hasReference = false;
                for (std::size_t d = 0; d < listener->second.size(); ++d) {
                    if (listener->second[d].isListening) {
                        hasReference = true;
                        break;
                    }
                }
                if (!hasReference) {
                    other->_imp->listeners.erase(listener);
                }
            }
        }
    }
    if (!dependency) {
        std::list<NodeWPtr> metadataDependencies;
        {
            QMutexLocker k(&_imp->expressionMutex);
            metadataDependencies.swap(_imp->expressions[dimension].metadataDependencies);
        }
        for (std::list<NodeWPtr>::const_iterator it = metadataDependencies.begin(); it != metadataDependencies.end(); ++it) {
            NodePtr node = it->lock();
            if (node) {
                node->removeMetadataReader(this, dimension);
            }
        }
        gExpressionMetadataDependencies.fetch_sub((int)metadataDependencies.size());

        std::vector<Expr::CurveRead> curveReads;
        {
            QMutexLocker k(&_imp->expressionMutex);
            curveReads.swap(_imp->expressions[dimension].curveReads);
        }
        QCoreApplication* const app = QCoreApplication::instance();
        if (!curveReads.empty() && app && (QThread::currentThread() != app->thread())) {
            // The pin handles must die on the main thread.
            QMetaObject::invokeMethod(app, [curveReads]() mutable { curveReads.clear(); }, Qt::QueuedConnection);
        }
        if (!curveReads.empty()) {
            if (const NodePtr holderNode = _imp->pinHolderNode()) {
                holderNode->onKnobCurveNetReadsChanged();
            }
        }
    }
}

void
KnobHelper::registerReadDependencies(int dimension)
{
    std::string source;
    {
        QMutexLocker k(&_imp->expressionMutex);
        if (!_imp->expressions[dimension].originalExpression.empty()) {
            return;
        }
        source = _imp->expressions[dimension].readDependencyExpression;
    }
    const bool hasTargets = hasReadTargets(dimension);
    if ((source.empty() && !hasTargets) || !getHolder()) {
        return;
    }
    if (hasTargets) {
        registerReadTargets(dimension);
    } else {
        EXPR_RECURSION_LEVEL();
        _imp->parseListenersFromExpression(dimension, source, true);
    }
    // The cycle check refuses a metadata read closing a cycle; a source the knob never evaluates
    // simply does not depend on it.
    QMutexLocker k(&_imp->expressionMutex);
    _imp->expressions[dimension].readCycle.clear();
}

bool
KnobHelper::hasReadTargets(int dimension) const
{
    QMutexLocker k(&_imp->expressionMutex);

    return bool(_imp->expressions[dimension].readTargets);
}

void
KnobHelper::registerReadTargets(int dimension)
{
    std::vector<ReadTargets::Target> targets;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        if (!expr.readTargets) {
            return;
        }
        targets = expr.readTargets->targets;
    }
    const KnobIPtr thisShared = shared_from_this();
    std::vector<KnobIPtr> knobs;
    std::set<NodePtr> nodes;
    std::set<NodePtr> itemNodes;
    knobs.reserve(targets.size());
    for (ReadTargets::Target& target : targets) {
        knobs.push_back(target.knob.lock());
        target.present = isReadTargetPresent(knobs.back().get());
        target.itemPath = readTargetItemPath(knobs.back().get());
        const NodePtr node = readTargetNode(knobs.back().get());
        if (node) {
            nodes.insert(node);
            if (KnobHelper::getItemOwner(knobs.back().get())) {
                itemNodes.insert(node);
            }
        }
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].present) {
            knobs[i]->addListener(true, dimension, targets[i].dimension, thisShared);
        }
    }

    // linksChanged() follows every change of a node being activated, whereas deactivated() is not
    // emitted for a node that is being destroyed. Nor is linksChanged() if the node is gone by the
    // end of the InputEditBatch it was deferred to, which leaves destroyed().
    std::vector<QMetaObject::Connection> connections;
    if (_signalSlotHandler) {
        const KnobIWPtr weak = thisShared;
        const auto nodeChanged = [weak, dimension]() {
            const KnobIPtr knob = weak.lock();
            KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
            if (helper) {
                helper->onReadTargetNodeChanged(dimension);
            }
        };
        for (const NodePtr& node : nodes) {
            connections.push_back(QObject::connect(node.get(), &Node::linksChanged, _signalSlotHandler.get(), nodeChanged));
            connections.push_back(QObject::connect(node.get(), &QObject::destroyed, _signalSlotHandler.get(), nodeChanged));
        }
        for (const NodePtr& node : itemNodes) {
            connections.push_back(QObject::connect(node.get(), &Node::itemsChanged, _signalSlotHandler.get(), nodeChanged));
        }
    }
    QMutexLocker k(&_imp->expressionMutex);
    ReadTargets& registered = *_imp->expressions[dimension].readTargets;
    registered.targets.swap(targets);
    registered.connections.swap(connections);
}

void
KnobHelper::reregisterReadTargets(int dimension)
{
    std::vector<QMetaObject::Connection> connections;
    {
        QMutexLocker k(&_imp->expressionMutex);
        connections.swap(_imp->expressions[dimension].readTargets->connections);
    }
    for (const QMetaObject::Connection& connection : connections) {
        QObject::disconnect(connection);
    }
    KnobContentWrite write;
    removeExpressionDependencies(dimension, NULL);
    if (hasDrivers()) {
        _imp->registerDriverRFVListeners(dimension);
    }
    registerReadDependencies(dimension);
    invalidateContentHash();
}

void
KnobHelper::onReadTargetNodeChanged(int dimension)
{
    std::vector<ReadTargets::Target> targets;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        if (!expr.readTargets || !expr.originalExpression.empty()) {
            return;
        }
        targets = expr.readTargets->targets;
    }
    bool deleted = false;
    bool restored = false;
    std::string oldItemPath;
    std::string newItemPath;
    for (const ReadTargets::Target& target : targets) {
        const KnobIPtr knob = target.knob.lock();
        const bool present = isReadTargetPresent(knob.get());
        deleted |= target.present && !present;
        restored |= !target.present && present;
        const std::string itemPath = readTargetItemPath(knob.get());
        if (target.present && present && (itemPath != target.itemPath) && oldItemPath.empty()) {
            oldItemPath = target.itemPath;
            newItemPath = itemPath;
        }
    }
    const bool renamed = !oldItemPath.empty();
    if (!deleted && !restored && !renamed) {
        return;
    }
    reregisterReadTargets(dimension);
    if (deleted) {
        notifyReadDependenciesChanged(dimension, eKnobReadDependencyDeleted, std::string(), std::string());
    }
    if (restored) {
        notifyReadDependenciesChanged(dimension, eKnobReadDependencyRestored, std::string(), std::string());
    }
    if (renamed) {
        notifyReadDependenciesChanged(dimension, eKnobReadDependencyRenamed, oldItemPath, newItemPath);
    }
}

bool
KnobHelper::dropReadTarget(int dimension,
                           const KnobI* target)
{
    bool wasPresent = false;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        if (!expr.readTargets) {
            return false;
        }
        std::vector<ReadTargets::Target>& targets = expr.readTargets->targets;
        for (std::vector<ReadTargets::Target>::iterator it = targets.begin(); it != targets.end();) {
            if (it->knob.lock().get() == target) {
                wasPresent |= it->present;
                it = targets.erase(it);
            } else {
                ++it;
            }
        }
        if (!expr.originalExpression.empty()) {
            return false;
        }
    }
    if (wasPresent) {
        KnobContentWrite write;
        invalidateContentHash();
    }

    return wasPresent;
}

void
KnobHelper::notifyReadDependenciesChanged(int dimension,
                                          KnobReadDependencyChangeEnum change,
                                          const std::string& oldName,
                                          const std::string& newName)
{
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    if (!held.holder) {
        return;
    }
    const AppInstancePtr app = held.holder->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project && project->isProjectClosing()) {
        return;
    }
    held.holder->onReadDependenciesChanged(shared_from_this(), dimension, change, oldName, newName);
}

void
KnobHelper::notifyReadTargetsRenamed(const Node& node,
                                     const std::string& oldName,
                                     const std::string& newName)
{
    for (int i = 0; i < getDimension(); ++i) {
        std::vector<KnobIPtr> targets;
        {
            QMutexLocker k(&_imp->expressionMutex);
            const Expr& expr = _imp->expressions[i];
            if (!expr.readTargets || !expr.originalExpression.empty()) {
                continue;
            }
            for (const ReadTargets::Target& target : expr.readTargets->targets) {
                targets.push_back(target.knob.lock());
            }
        }
        for (const KnobIPtr& target : targets) {
            if (isNodeInside(readTargetNode(target.get()), node)) {
                notifyReadDependenciesChanged(i, eKnobReadDependencyRenamed, oldName, newName);
                break;
            }
        }
    }
}

void
KnobHelper::setReadDependencies(int dimension,
                                const std::vector<std::pair<KnobIPtr, int>>& targets)
{
    if ((dimension < 0) || (dimension >= getDimension())) {
        return;
    }
    std::unique_ptr<ReadTargets> replaced = std::make_unique<ReadTargets>();
    std::set<std::pair<const KnobI*, int>> seen;
    for (const std::pair<KnobIPtr, int>& target : targets) {
        const KnobIPtr& knob = target.first;
        if (!knob || (target.second < -1) || (target.second >= knob->getDimension())) {
            continue;
        }
        if ((knob.get() == this) && ((target.second == -1) || (target.second == dimension))) {
            continue;
        }
        if (seen.insert(std::make_pair(static_cast<const KnobI*>(knob.get()), target.second)).second) {
            replaced->targets.push_back(ReadTargets::Target { knob, target.second, false, std::string() });
        }
    }

    bool hadSource;
    bool hasExpression;
    {
        QMutexLocker k(&_imp->expressionMutex);
        Expr& expr = _imp->expressions[dimension];
        if (expr.readTargets) {
            const std::vector<ReadTargets::Target>& current = expr.readTargets->targets;
            const bool same = std::equal(current.begin(), current.end(), replaced->targets.begin(), replaced->targets.end(), [](const ReadTargets::Target& a, const ReadTargets::Target& b) {
                return (a.dimension == b.dimension) && (a.knob.lock() == b.knob.lock());
            });
            if (same) {
                return;
            }
        }
        expr.readTargets.swap(replaced);
        hadSource = !expr.readDependencyExpression.empty();
        expr.readDependencyExpression.clear();
        hasExpression = !expr.originalExpression.empty();
    }
    replaced.reset();
    if (hasExpression) {
        return;
    }
    reregisterReadTargets(dimension);
    if (hadSource) {
        refreshRFVReads();
    }
}

void
KnobHelper::setReadDependencyExpression(int dimension,
                                        const std::string& source)
{
    if ((dimension < 0) || (dimension >= getDimension())) {
        return;
    }
    bool hasExpression;
    std::unique_ptr<ReadTargets> replacedTargets;
    {
        QMutexLocker k(&_imp->expressionMutex);
        if (_imp->expressions[dimension].readDependencyExpression == source) {
            return;
        }
        _imp->expressions[dimension].readDependencyExpression = source;
        replacedTargets.swap(_imp->expressions[dimension].readTargets);
        hasExpression = !_imp->expressions[dimension].originalExpression.empty();
    }
    replacedTargets.reset();
    if (hasExpression) {
        return;
    }
    {
        KnobContentWrite write;
        PythonGILLocker pgl;
        removeExpressionDependencies(dimension, NULL);
        if (hasDrivers()) {
            _imp->registerDriverRFVListeners(dimension);
        }
        registerReadDependencies(dimension);
        invalidateContentHash();
    }
    refreshRFVReads();
}

static NodesList
nodesAndDescendants(const NodesList& nodes,
                    bool withDescendants)
{
    NodesList all;
    for (const NodePtr& node : nodes) {
        if (!node) {
            continue;
        }
        all.push_back(node);
        if (withDescendants) {
            if (NodeGroup* const group = node->isEffectGroup()) {
                group->getNodes_recursive(all, false);
            }
        }
    }

    return all;
}

void
KnobHelper::refreshReadDependencies(const NodesList& nodes,
                                    bool withDescendants)
{
    assert(QThread::currentThread() == qApp->thread());
    const NodesList all = nodesAndDescendants(nodes, withDescendants);
    for (const NodePtr& node : all) {
        const std::vector<KnobIPtr> knobs = node->getKnobs();
        for (const KnobIPtr& knob : knobs) {
            if (KnobHelper* const helper = dynamic_cast<KnobHelper*>(knob.get())) {
                helper->refreshReadDependencies();
            }
        }
    }
}

void
KnobHelper::refreshPastedReadDependencies(const NodesList& pasted,
                                          const std::map<std::string, std::string>& oldNewScriptNames)
{
    assert(QThread::currentThread() == qApp->thread());
    const NodesList all = nodesAndDescendants(pasted, true);
    for (const NodePtr& node : all) {
        if (const EffectInstancePtr effect = node->getEffectInstance()) {
            effect->onNodesPasted(oldNewScriptNames, all);
        }
    }
    refreshReadDependencies(pasted, true);
}

void
KnobHelper::refreshReadDependencies()
{
    for (int i = 0; i < getDimension(); ++i) {
        bool refresh;
        bool refreshTargets;
        {
            QMutexLocker k(&_imp->expressionMutex);
            refreshTargets = _imp->expressions[i].originalExpression.empty() && _imp->expressions[i].readTargets;
            refresh = _imp->expressions[i].originalExpression.empty() && !_imp->expressions[i].readDependencyExpression.empty();
        }
        if (refreshTargets) {
            reregisterReadTargets(i);
            notifyReadDependenciesChanged(i, eKnobReadDependencyRefreshed, std::string(), std::string());
        }
        if (!refresh) {
            continue;
        }
        KnobContentWrite write;
        PythonGILLocker pgl;
        removeExpressionDependencies(i, NULL);
        if (hasDrivers()) {
            _imp->registerDriverRFVListeners(i);
        }
        registerReadDependencies(i);
        invalidateContentHash();
    }
}

void
KnobHelper::clearExpression(int dimension,
                            bool clearResults)
{
    KnobContentWrite write;
    PythonGILLocker pgl;
    bool hadExpression;
    PyObject* function = 0;
    {
        QMutexLocker k(&_imp->expressionMutex);
        hadExpression = !_imp->expressions[dimension].originalExpression.empty();
        _imp->expressions[dimension].expression.clear();
        _imp->expressions[dimension].originalExpression.clear();
        _imp->expressions[dimension].exprInvalid.clear();
        _imp->expressions[dimension].readCycle.clear();
        _imp->expressions[dimension].missingNodes.clear();
        std::swap(function, _imp->expressions[dimension].function);
        _imp->expressions[dimension].functionGeneration = 0;
    }
    Py_XDECREF(function);
    // Without an expression, the dependencies are not one's to remove.
    if (hadExpression || !hasReadTargets(dimension)) {
        removeExpressionDependencies(dimension, NULL);
    }
    if (hadExpression) {
        moveHashedMetadataSourcesGeneration();
        onExpressionReplaced(dimension);
    }

    if (clearResults) {
        clearExpressionsResults(dimension);
    }

    if (hadExpression) {
        expressionChanged(dimension);
    }
} // KnobHelper::clearExpression

void
KnobHelper::expressionChanged(int dimension)
{
    // Clearing an expression drops every listener of its dimension, a driver's among them.
    if (hasDrivers()) {
        _imp->registerDriverRFVListeners(dimension);
    }
    registerReadDependencies(dimension);
    refreshRFVReads();
    invalidateContentHash();
    if (_signalSlotHandler) {
        _signalSlotHandler->s_expressionChanged(dimension);
    }
    computeHasModifications();

    // Setting or clearing an expression does not go through evaluateValueChange().
    pushStateToLinkGroups(dimension, getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited);

    // Nothing was announced while the expression stood in for the targets.
    if (hasReadTargets(dimension) && getExpression(dimension).empty()) {
        notifyReadDependenciesChanged(dimension, eKnobReadDependencyRefreshed, std::string(), std::string());
    }
}

static std::string
describePythonException(PyObject* type,
                        PyObject* value)
{
    PyObject* text = value ? PyObject_Str(value) : NULL;
    PyObject* typeName = type ? PyObject_GetAttrString(type, "__name__") : NULL;
    PyErr_Clear();
    const std::string what = (typeName ? NATRON_PYTHON_NAMESPACE::PyStringToStdString(typeName) : std::string("Error")) + (text ? (": " + NATRON_PYTHON_NAMESPACE::PyStringToStdString(text)) : std::string());
    Py_XDECREF(typeName);
    Py_XDECREF(text);

    return what;
}

static bool
catchErrors(PyObject* mainModule,
            std::string* error)
{
    PythonGILLocker pgl;

    if ( PyErr_Occurred() ) {
        PyObject* type = NULL;
        PyObject* value = NULL;
        PyObject* traceback = NULL;
        PyErr_Fetch(&type, &value, &traceback);
        PyErr_NormalizeException(&type, &value, &traceback);
        // An empty error means a valid expression, and PyErr_Print() leaves no text to read when
        // stderr is not catchErr: always in background mode, or if a script replaced sys.stderr.
        *error = describePythonException(type, value);
        PyErr_Restore(type, value, traceback);
        PyErr_Print();
        ///Gui session, do stdout, stderr redirection
        if ( PyObject_HasAttrString(mainModule, "catchErr") ) {
            PyObject* errCatcher = PyObject_GetAttrString(mainModule, "catchErr"); //get our catchOutErr created above, new ref
            PyObject *errorObj = 0;
            if (errCatcher) {
                errorObj = PyObject_GetAttrString(errCatcher, "value"); //get the  stderr from our catchErr object, new ref
                assert(errorObj);
                const std::string caught = NATRON_PYTHON_NAMESPACE::PyStringToStdString(errorObj);
                if (!caught.empty()) {
                    *error = caught;
                }
                PyObject* unicode = PyUnicode_FromString("");
                PyObject_SetAttrString(errCatcher, "value", unicode);
                Py_DECREF(errorObj);
                Py_DECREF(errCatcher);
            }
        }

        return false;
    }

    return true;
}

///The return value must be Py_DECRREF
/// The Python GIL must be held before calling this, so the the PyObject remains valid.
bool
KnobHelper::executeExpression(double time,
                              ViewIdx view,
                              int dimension,
                              PyObject** ret,
                              std::string* error) const
{
    gExpressionEvaluations.fetch_add(1, std::memory_order_relaxed);
    std::string expr;
    PyObject* function = 0;
    bool resolve = false;
    const U64 generation = gExpressionFunctionsGeneration.load();
    {
        QMutexLocker k(&_imp->expressionMutex);
        Expr& e = _imp->expressions[dimension];
        if (!e.readCycle.empty()) {
            *ret = 0;
            *error = e.readCycle;

            return false;
        }
        // Validation failed, so what is stored is the text as typed, not a call of a defined
        // function. Only a recheck can bring it back; running it would report a meaningless error.
        if (!e.exprInvalid.empty() && (e.expression == e.originalExpression)) {
            *ret = 0;
            *error = e.exprInvalid;

            return false;
        }
        // A deleted node stays reachable from Python until its deactivation ends, and a successful
        // run would mark the expression valid again. Only the node's return revives it.
        if (!e.exprInvalid.empty() && !e.missingNodes.empty()) {
            *ret = 0;
            *error = e.exprInvalid;

            return false;
        }
        expr = e.expression;
        if (e.functionGeneration == generation) {
            // Null when the lookup under this generation failed.
            function = e.function;
            Py_XINCREF(function);
        } else {
            resolve = true;
        }
    }
    PyObjectRef functionRef;
    functionRef.reset(function);

    if (resolve) {
        function = resolveExpressionFunction(expr);
        gExpressionFunctionsResolved.fetch_add(1, std::memory_order_relaxed);
        Py_XINCREF(function);
        functionRef.reset(function);
        PyObject* previous = function;
        {
            QMutexLocker k(&_imp->expressionMutex);
            Expr& e = _imp->expressions[dimension];
            // Unless the expression was replaced meanwhile.
            if (e.expression == expr) {
                std::swap(previous, e.function);
                e.functionGeneration = generation;
            } else {
                previous = 0;
                Py_XDECREF(function);
            }
        }
        Py_XDECREF(previous);
    }

    // The arguments the script below would pass: the time as written by a stream, so a Python
    // int when that reads as one.
    PyObjectRef args;
    if (function) {
        args.reset(makeExpressionArguments(time, view));
        if (!args.get()) {
            PyErr_Clear();
        }
    }

    const ExpressionTimeScope timeScope(time);
    PyRFV::ExpressionScope rfvScope(this, time, view);

    if (function && args.get()) {
        PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
        PyErr_Clear();
        *ret = PyObject_Call(function, args.get(), 0);
        if (!*ret) {
            catchErrors(mainModule, error);

            return false;
        }

        return true;
    }

    gExpressionScriptsRun.fetch_add(1, std::memory_order_relaxed);
    std::stringstream ss;

    ss << expr << '(' << time << ", " << view << ")\n";

    return executeExpression(ss.str(), ret, error);
}


/// The return value must be Py_DECRREF
/// The expression must put its result in the Python variable named "ret"
/// The Python GIL must be held before calling this, so the the PyObject remains valid.
bool
KnobHelper::executeExpression(const std::string& expr,
                              PyObject** ret,
                              std::string* error)
{
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check());  // Not available prior to Python 3.4
#endif

    //returns a new ref, this function's documentation is not clear onto what it returns...
    //https://docs.python.org/2/c-api/veryhigh.html
    PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    PyObject* globalDict = PyModule_GetDict(mainModule);

    PyErr_Clear();

    PyObject* v = PyRun_String(expr.c_str(), Py_file_input, globalDict, 0);
    Py_XDECREF(v);

    *ret = 0;

    if ( !catchErrors(mainModule, error) ) {
        return false;
    }
    *ret = PyObject_GetAttrString(mainModule, "ret"); //get our ret variable created above
    if (!*ret) {
        // Do not forget to empty the error stream using catchError, even if we know the error,
        // for subsequent expression evaluations.
        if ( catchErrors(mainModule, error) ) {
            *error = "Missing 'ret' attribute";
        }

        return false;
    }
    if ( !catchErrors(mainModule, error) ) {
        return false;
    }

    return true;
}

static std::string
fetchPythonError()
{
    std::string what = "the expression could not be evaluated";
    if (PyErr_Occurred()) {
        PyObject* type = NULL;
        PyObject* value = NULL;
        PyObject* traceback = NULL;
        PyErr_Fetch(&type, &value, &traceback);
        PyErr_NormalizeException(&type, &value, &traceback);
        what = describePythonException(type, value);
        Py_XDECREF(type);
        Py_XDECREF(value);
        Py_XDECREF(traceback);
        PyErr_Clear();
    }

    return what;
}

PyObject*
KnobHelper::compileExpressionSource(const std::string& source,
                                    const std::string& sourceName,
                                    const std::vector<std::string>& parameters,
                                    std::string* error) const
{
    PythonGILLocker pgl;

    if (source.find('\n') != std::string::npos) {
        *error = "unexpected new line character";

        return NULL;
    }
    // Compiled on its own first, so that a syntax error points at the source's own line rather
    // than at the function wrapping it.
    PyErr_Clear();
    PyObject* code = Py_CompileString(source.c_str(), sourceName.c_str(), Py_eval_input);
    if (!code) {
        *error = fetchPythonError();

        return NULL;
    }
    Py_DECREF(code);
    std::string declarations;
    try {
        declarations = _imp->declarePythonVariables(true, 0, source, false);
    } catch (const std::exception& e) {
        *error = e.what();

        return NULL;
    }
    // A parameter wins over a declared name, such as loop, of the same name.
    if (!parameters.empty()) {
        std::stringstream kept;
        std::stringstream lines(declarations);
        std::string line;
        while (std::getline(lines, line)) {
            const std::size_t first = line.find_first_not_of(' ');
            bool shadowed = false;
            for (std::size_t i = 0; !shadowed && (first != std::string::npos) && (i < parameters.size()); ++i) {
                shadowed = (line.compare(first, parameters[i].size() + 3, parameters[i] + " = ") == 0);
            }
            // A node declaration is the second line of an if: keep the if valid.
            kept << (shadowed ? line.substr(0, first) + "pass" : line) << "\n";
        }
        declarations = kept.str();
    }
    static const char* const kFunctionName = "NatronKnobExpressionSource";
    std::stringstream ss;
    ss << "def " << kFunctionName << "(frame, view";
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        ss << ", " << parameters[i];
    }
    ss << "):\n"
       << declarations << "    return (" << source << "\n    )\n";

    PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    PyObject* globalDict = PyModule_GetDict(mainModule);
    PyErr_Clear();
    PyObject* v = PyRun_String(ss.str().c_str(), Py_file_input, globalDict, 0);
    if (!v) {
        *error = fetchPythonError();

        return NULL;
    }
    Py_DECREF(v);
    PyObject* function = PyDict_GetItemString(globalDict, kFunctionName); // borrowed
    if (!function) {
        *error = "the expression could not be compiled";

        return NULL;
    }
    Py_INCREF(function);
    PyDict_DelItemString(globalDict, kFunctionName);

    return function;
}

bool
KnobHelper::callExpressionFunction(PyObject* function,
                                   double time,
                                   ViewIdx view,
                                   PyObject* arguments,
                                   PyObject** ret,
                                   std::string* error) const
{
    *ret = 0;
    PyObject* frameValue = PyFloat_FromDouble(time);
    PyObject* viewValue = PyLong_FromLong((long)view);
    PyObject* head = (frameValue && viewValue) ? PyTuple_Pack(2, frameValue, viewValue) : NULL;
    Py_XDECREF(frameValue);
    Py_XDECREF(viewValue);
    PyObject* all = head ? (arguments ? PySequence_Concat(head, arguments) : head) : NULL;
    if (all != head) {
        Py_XDECREF(head);
    }
    if (!all) {
        *error = fetchPythonError();

        return false;
    }
    {
        const ExpressionTimeScope timeScope(time);
        PyRFV::ExpressionScope rfvScope(this, time, view);
        PyErr_Clear();
        *ret = PyObject_CallObject(function, all);
    }
    Py_DECREF(all);
    if (!*ret) {
        *error = fetchPythonError();

        return false;
    }

    return true;
}

std::string
KnobHelper::getExpression(int dimension) const
{
    if (dimension == -1) {
        dimension = 0;
    }
    if (!_imp->everHadExpression.load(std::memory_order_acquire)) {
        return std::string();
    }
    QMutexLocker k(&_imp->expressionMutex);

    return _imp->expressions[dimension].originalExpression;
}

KnobHolder*
KnobHelper::getHolder() const
{
    return _imp->holder.load(std::memory_order_acquire);
}

KnobHolder*
KnobHelper::pinHolder(KnobHolderPtr* pin) const
{
    KnobHelperPrivate::HeldHolder held = _imp->pinHolder();

    *pin = std::move(held.pin);

    return held.holder;
}

void
KnobHelper::setAnimationEnabled(bool val)
{
    if ( !canAnimate() ) {
        return;
    }
    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
    if (holder && !holder->canKnobsAnimate()) {
        return;
    }
    _imp->isAnimationEnabled = val;
}

bool
KnobHelper::isAnimationEnabled() const
{
    return canAnimate() && _imp->isAnimationEnabled;
}

void
KnobHelper::setName(const std::string & name,
                    bool throwExceptions)
{
    // Node hashes cover knob names, so every way out of a rename must move the holder's
    // generation; a variable is declared under its name, so it must retake the declarations too.
    struct InvalidateOnExit {
        KnobHelper* knob;
        ~InvalidateOnExit()
        {
            knob->invalidateContentHash();
            KnobGroup* parent = dynamic_cast<KnobGroup*>(knob->getParentKnob().get());
            if (parent && parent->isRFVGroup() && knob->getHolder()) {
                RFV::refreshDeclarationSnapshot(knob->getHolder());
            }
        }
    } invalidateOnExit = { this };

    _imp->originalName = name;
    _imp->name = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name);
    // A sublabel only echoes values the node already hashes, and plugins rewrite it from their
    // actions: in the hash it would only re-key the node under a render.
    if ((_imp->name == kNatronOfxParamStringSublabelName) && !_imp->hashExempt.exchange(true)) {
        moveHashedMetadataSourcesGeneration();
    }

    if ( !getHolder() ) {
        return;
    }
    //Try to find a duplicate
    int no = 1;
    bool foundItem;
    std::string finalName;
    do {
        std::stringstream ss;
        ss << _imp->name;
        if (no > 1) {
            ss << no;
        }
        finalName = ss.str();
        if ( getHolder()->getOtherKnobByName(finalName, this) ) {
            foundItem = true;
        } else {
            foundItem = false;
        }
        ++no;
    } while (foundItem);

    EffectInstance* effect = dynamic_cast<EffectInstance*>(_imp->holder.load(std::memory_order_acquire));
    if (effect) {
        NodePtr node = effect->getNode();
        std::string effectScriptName = node->getScriptName_mt_safe();
        if ( !effectScriptName.empty() ) {
            std::string newPotentialQualifiedName = node->getApp()->getAppIDString() +  node->getFullyQualifiedName();
            newPotentialQualifiedName += '.';
            newPotentialQualifiedName += finalName;

            bool isAttrDefined = false;
            PyObject* obj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(newPotentialQualifiedName, appPTR->getMainModule(), &isAttrDefined);
            Q_UNUSED(obj);
            if (isAttrDefined) {
                QString message = tr("A Python attribute with the name %1 already exists.").arg(QString::fromUtf8(newPotentialQualifiedName.c_str()));
                if (throwExceptions) {
                    throw std::runtime_error( message.toStdString() );
                } else {
                    appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(getName().c_str()), QDateTime::currentDateTime(), message );
                    std::cerr << message.toStdString() << std::endl;

                    return;
                }
            }
        }
    }
    _imp->name = finalName;
} // KnobHelper::setName

const std::string &
KnobHelper::getName() const
{
    return _imp->name;
}

const std::string &
KnobHelper::getOriginalName() const
{
    return _imp->originalName;
}

void
KnobHelper::resetParent()
{
    KnobIPtr parent = _imp->parentKnob.lock();

    if (parent) {
        KnobGroup* isGrp =  dynamic_cast<KnobGroup*>( parent.get() );
        KnobPage* isPage = dynamic_cast<KnobPage*>( parent.get() );
        if (isGrp) {
            isGrp->removeKnob(this);
        } else if (isPage) {
            isPage->removeKnob(this);
        } else {
            assert(false);
        }
        _imp->parentKnob.reset();
    }
}

void
KnobHelper::setParentKnob(KnobIPtr knob)
{
    _imp->parentKnob = knob;
}

KnobIPtr
KnobHelper::getParentKnob() const
{
    return _imp->parentKnob.lock();
}

bool
KnobHelper::getIsSecret() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->IsSecret;
}

bool
KnobHelper::getIsSecretRecursive() const
{
    if ( getIsSecret() ) {
        return true;
    }
    KnobIPtr parent = getParentKnob();
    if (parent) {
        return parent->getIsSecretRecursive();
    }

    return false;
}

void
KnobHelper::setSecretLocked(bool locked)
{
    QMutexLocker k(&_imp->stateMutex);

    _imp->secretLocked = locked;
}

bool
KnobHelper::isSecretLocked() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->secretLocked;
}

bool
KnobHelper::getDefaultIsSecret() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->defaultIsSecret;
}

void
KnobHelper::setIsFrozen(bool frozen)
{
    if (_signalSlotHandler) {
        _signalSlotHandler->s_setFrozen(frozen);
    }
}

bool
KnobHelper::isEnabled(int dimension) const
{
    assert( 0 <= dimension && dimension < getDimension() );

    QMutexLocker k(&_imp->stateMutex);

    return _imp->enabled[dimension];
}

bool
KnobHelper::isDefaultEnabled(int dimension) const
{
    assert( 0 <= dimension && dimension < getDimension() );

    QMutexLocker k(&_imp->stateMutex);

    return _imp->defaultEnabled[dimension];
}

void
KnobHelper::setDirty(bool d)
{
    if (_signalSlotHandler) {
        _signalSlotHandler->s_setDirty(d);
    }
}

void
KnobHelper::setEvaluateOnChange(bool b)
{
    KnobPage* isPage = dynamic_cast<KnobPage*>(this);
    KnobGroup* isGrp = dynamic_cast<KnobGroup*>(this);

    if (isPage || isGrp) {
        b = false;
    }
    {
        QMutexLocker k(&_imp->evaluateOnChangeMutex);
        _imp->evaluateOnChange = b;
    }
    // isRenderHashed() reads this flag.
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();
    if (_signalSlotHandler) {
        _signalSlotHandler->s_evaluateOnChangeChanged(b);
    }
}

bool
KnobHelper::getIsPersistent() const
{
    return _imp->IsPersistent;
}

bool
KnobHelper::isReadByRenders() const
{
    return _imp->ReadByRenders;
}

void
KnobHelper::setReadByRenders(bool b)
{
    _imp->ReadByRenders = b;
}

void
KnobHelper::setIsPersistent(bool b)
{
    _imp->IsPersistent = b;
    // isRenderHashed() reads this flag.
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();
}

void
KnobHelper::setCanUndo(bool val)
{
    _imp->CanUndo = val;
}

bool
KnobHelper::getCanUndo() const
{
    return _imp->CanUndo;
}

void
KnobHelper::setIsMetadataSlave(bool slave)
{
    _imp->isClipPreferenceSlave = slave;
}

bool
KnobHelper::getIsMetadataSlave() const
{
    return _imp->isClipPreferenceSlave;
}

void
KnobHelper::setHashExempt(bool exempt)
{
    _imp->hashExempt = exempt;
    // isRenderHashed() moved, which changes the knob set a holder-wide digest covers.
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();
}

bool
KnobHelper::isHashExempt() const
{
    return _imp->hashExempt;
}

void
KnobHelper::setHashNamespace(const std::string& hashNamespace)
{
    {
        QMutexLocker k(&_imp->hashNamespaceMutex);
        _imp->hashNamespace = hashNamespace;
    }
    // Moves the knob between the node hash and a namespace digest.
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();
}

std::string
KnobHelper::getHashNamespace() const
{
    QMutexLocker k(&_imp->hashNamespaceMutex);

    return _imp->hashNamespace;
}

bool
KnobHelper::isRenderHashed() const
{
    if (!isContentHashed() || isHashExempt()) {
        return false;
    }

    return getIsPersistent() || getEvaluateOnChange();
}

bool
KnobHelper::getEvaluateOnChange() const
{
    QMutexLocker k(&_imp->evaluateOnChangeMutex);

    return _imp->evaluateOnChange;
}

void
KnobHelper::setHintToolTip(const std::string & hint)
{
    _imp->tooltipHint = hint;
    if (_signalSlotHandler) {
        _signalSlotHandler->s_helpChanged();
    }
}

const std::string &
KnobHelper::getHintToolTip() const
{
    return _imp->tooltipHint;
}

bool
KnobHelper::isHintInMarkdown() const
{
    return _imp->hintIsMarkdown;
}

void
KnobHelper::setHintIsMarkdown(bool b)
{
    _imp->hintIsMarkdown = b;
}

void
KnobHelper::setCustomInteract(const OfxParamOverlayInteractPtr & interactDesc)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->customInteract = interactDesc;
}

OfxParamOverlayInteractPtr KnobHelper::getCustomInteract() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->customInteract;
}

void
KnobHelper::swapOpenGLBuffers()
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->swapOpenGLBuffers();
    }
}

void
KnobHelper::redraw()
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->redraw();
    }
}

void
KnobHelper::getViewportSize(double &width,
                            double &height) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->getViewportSize(width, height);
    } else {
        width = 0;
        height = 0;
    }
}

void
KnobHelper::getPixelScale(double & xScale,
                          double & yScale) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->getPixelScale(xScale, yScale);
    } else {
        xScale = 0;
        yScale = 0;
    }
}

#ifdef OFX_EXTENSIONS_NATRON
double
KnobHelper::getScreenPixelRatio() const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        return hasGui->getScreenPixelRatio();
    } else {
        return 1.;
    }
}
#endif

void
KnobHelper::getBackgroundColour(double &r,
                                double &g,
                                double &b) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->getBackgroundColour(r, g, b);
    } else {
        r = 0;
        g = 0;
        b = 0;
    }
}

int
KnobHelper::getWidgetFontHeight() const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        return hasGui->getWidgetFontHeight();
    }

    return 0;
}

int
KnobHelper::getStringWidthForCurrentFont(const std::string& string) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        return hasGui->getStringWidthForCurrentFont(string);
    }

    return 0;
}

void
KnobHelper::toWidgetCoordinates(double *x,
                                double *y) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->toWidgetCoordinates(x, y);
    }
}

void
KnobHelper::toCanonicalCoordinates(double *x,
                                   double *y) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->toCanonicalCoordinates(x, y);
    }
}

RectD
KnobHelper::getViewportRect() const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        return hasGui->getViewportRect();
    } else {
        return RectD();
    }
}

void
KnobHelper::getCursorPosition(double& x,
                              double& y) const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        return hasGui->getCursorPosition(x, y);
    } else {
        x = 0;
        y = 0;
    }
}

void
KnobHelper::saveOpenGLContext()
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->saveOpenGLContext();
    }
}

void
KnobHelper::restoreOpenGLContext()
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->restoreOpenGLContext();
    }
}

bool
KnobI::shouldDrawOverlayInteract() const
{
    // If there is one dimension disabled, don't draw it
    int nDims = getDimension();
    for (int i = 0; i < nDims; ++i) {
        if (!isEnabled(i)) {
            return false;
        }
    }

    // If this knob is secret, don't draw it
    if (getIsSecretRecursive()) {
        return false;
    }
    
    KnobPagePtr page = getTopLevelPage();
    if (!page) {
        return false;
    }
    // Only draw overlays for knobs in the current page
    return page->isEnabled(0);
}

void
KnobHelper::setOfxParamHandle(void* ofxParamHandle)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->ofxParamHandle = ofxParamHandle;
}

void*
KnobHelper::getOfxParamHandle() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->ofxParamHandle;
}

bool
KnobHelper::isMastersPersistenceIgnored() const
{
    QReadLocker l(&_imp->mastersMutex);

    return _imp->ignoreMasterPersistence;
}

void
KnobHelper::copyAnimationToClipboard() const
{
    KnobGuiIPtr hasGui = getKnobGuiPointer();

    if (hasGui) {
        hasGui->copyAnimationToClipboard(-1);
    }
}

bool
KnobHelper::slaveToInternal(int dimension,
                            const KnobIPtr & other,
                            int otherDimension,
                            ValueChangedReasonEnum reason,
                            bool ignoreMasterPersistence)
{
    if (IsolatedJob::refusesWrite(this)) {
        return false;
    }
    KnobContentWrite write;
    assert(other.get() != this);
    assert( 0 <= dimension && dimension < (int)_imp->masters.size() );

    if (other->getMaster(otherDimension).second.get() == this) {
        //avoid recursion
        return false;
    }
    // This dimension's content hash follows the master's, so the master's metadata reads land in
    // the hash of this knob's node as an expression read of the master would.
    std::string cycle;
    if (expressionReadClosesMetadataCycle(dimension, otherDimension, dynamic_cast<const KnobHelper*>(other.get()), &cycle)) {
        qDebug() << cycle.c_str();

        return false;
    }
    {
        QWriteLocker l(&_imp->mastersMutex);
        if ( _imp->masters[dimension].second.lock() ) {
            return false;
        }
        _imp->ignoreMasterPersistence = ignoreMasterPersistence;
        _imp->masters[dimension].second = other;
        _imp->masters[dimension].first = otherDimension;
        _imp->everHadMaster.store(true, std::memory_order_release);
    }
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();

    KnobHelper* masterKnob = dynamic_cast<KnobHelper*>( other.get() );
    assert(masterKnob);
    if (!masterKnob) {
        return false;
    }

    if (masterKnob->_signalSlotHandler && _signalSlotHandler) {
        QObject::connect( masterKnob->_signalSlotHandler.get(), SIGNAL(keyFrameSet(double,ViewSpec,int,int,bool)),
                          _signalSlotHandler.get(), SLOT(onMasterKeyFrameSet(double,ViewSpec,int,int,bool)), Qt::UniqueConnection );
        QObject::connect( masterKnob->_signalSlotHandler.get(), SIGNAL(keyFrameRemoved(double,ViewSpec,int,int)),
                          _signalSlotHandler.get(), SLOT(onMasterKeyFrameRemoved(double,ViewSpec,int,int)), Qt::UniqueConnection );
        QObject::connect( masterKnob->_signalSlotHandler.get(), SIGNAL(keyFrameMoved(ViewSpec,int,double,double)),
                          _signalSlotHandler.get(), SLOT(onMasterKeyFrameMoved(ViewSpec,int,double,double)), Qt::UniqueConnection );
        QObject::connect( masterKnob->_signalSlotHandler.get(), SIGNAL(animationRemoved(ViewSpec,int)),
                          _signalSlotHandler.get(), SLOT(onMasterAnimationRemoved(ViewSpec,int)), Qt::UniqueConnection );
    }

    bool hasChanged = cloneAndCheckIfChanged(other.get(), dimension, otherDimension);

    //Do not disable buttons when they are slaved
    KnobButton* isBtn = dynamic_cast<KnobButton*>(this);
    if (!isBtn) {
        setEnabled(dimension, false);
    }

    if (_signalSlotHandler) {
        ///Notify we want to refresh
        if (reason == eValueChangedReasonNatronInternalEdited && _signalSlotHandler) {
            _signalSlotHandler->s_knobSlaved(dimension, true);
        }
    }

    if (hasChanged) {
        evaluateValueChange(dimension, getCurrentTime(), ViewIdx(0), reason);
    } else if (isBtn) {
        //For buttons, don't evaluate or the instanceChanged action of the button will be called,
        //just refresh the hasModifications flag so it gets serialized
        isBtn->computeHasModifications();
        //force the aliased parameter to be persistent if it's not, otherwise it will not be saved
        isBtn->setIsPersistent(true);
    }

    ///Register this as a listener of the master
    if (masterKnob) {
        masterKnob->addListener( false, dimension, otherDimension, shared_from_this() );
    }

    return true;
} // KnobHelper::slaveTo

std::pair<int, KnobIPtr> KnobHelper::getMaster(int dimension) const
{
    assert( dimension >= 0 && dimension < (int)_imp->masters.size() );
    if (!_imp->everHadMaster.load(std::memory_order_acquire)) {
        return std::pair<int, KnobIPtr>(0, KnobIPtr());
    }
    QReadLocker l(&_imp->mastersMutex);
    std::pair<int, KnobIPtr> ret = std::make_pair( _imp->masters[dimension].first, _imp->masters[dimension].second.lock() );

    return ret;
}

void
KnobHelper::resetMaster(int dimension)
{
    KnobContentWrite write;
    assert(dimension >= 0);
    {
        QWriteLocker l(&_imp->mastersMutex);
        _imp->masters[dimension].second.reset();
        _imp->masters[dimension].first = -1;
        _imp->ignoreMasterPersistence = false;
    }
    moveHashedMetadataSourcesGeneration();
    invalidateContentHash();
}

bool
KnobHelper::isSlave(int dimension) const
{
    assert(dimension >= 0);
    QReadLocker l(&_imp->mastersMutex);

    return bool( _imp->masters[dimension].second.lock() );
}

void
KnobHelper::checkAnimationLevel(ViewSpec view,
                                int dimension)
{
    bool changed = false;
    // Edits made from a render thread, and endChanges() there, reach this.
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const AppInstancePtr app = held.holder ? held.holder->getApp() : AppInstancePtr();

    for (int i = 0; i < _imp->dimension; ++i) {
        if ( (i == dimension) || (dimension == -1) ) {
            AnimationLevelEnum level = eAnimationLevelNone;

            if (canAnimate() && isAnimated(i, view) && getExpression(i).empty() && app) {
                CurvePtr c = getCurve(view, i);
                double time = app->getTimeLine()->currentFrame();
                if (c->getKeyFramesCount() > 0) {
                    KeyFrame kf;
                    int nKeys = c->getNKeyFramesInRange(time, time + 1);
                    if (nKeys > 0) {
                        level = eAnimationLevelOnKeyframe;
                    } else {
                        level = eAnimationLevelInterpolatedValue;
                    }
                } else {
                    level = eAnimationLevelNone;
                }
            } else {
                level = eAnimationLevelNone;
            }
            {
                QMutexLocker l(&_imp->animationLevelMutex);
                assert( dimension < (int)_imp->animationLevel.size() );
                if (_imp->animationLevel[i] != level) {
                    changed = true;
                    _imp->animationLevel[i] = level;
                }
            }
        }
    }

    KnobGuiIPtr hasGui = getKnobGuiPointer();
    if ( changed && _signalSlotHandler && hasGui && !hasGui->isGuiFrozenForPlayback() ) {
        _signalSlotHandler->s_animationLevelChanged(view, dimension );
    }
}

AnimationLevelEnum
KnobHelper::getAnimationLevel(int dimension) const
{
    ///if the knob is slaved to another knob, returns the other knob value
    std::pair<int, KnobIPtr> master = getMaster(dimension);

    if (master.second) {
        //Make sure it is refreshed
        master.second->checkAnimationLevel(ViewSpec(0), master.first);

        return master.second->getAnimationLevel(master.first);
    }

    QMutexLocker l(&_imp->animationLevelMutex);
    if ( dimension > (int)_imp->animationLevel.size() ) {
        throw std::invalid_argument("Knob::getAnimationLevel(): Dimension out of range");
    }

    return _imp->animationLevel[dimension];
}

void
KnobHelper::deleteAnimationConditional(double time,
                                       ViewSpec view,
                                       int dimension,
                                       ValueChangedReasonEnum reason,
                                       bool before)
{
    if (refusesDrivenEdit(dimension, reason)) {
        return;
    }
    if (IsolatedJob::refusesWrite(this)) {
        return;
    }
    if (!_imp->curves[dimension]) {
        return;
    }
    assert( 0 <= dimension && dimension < getDimension() );

    CurvePtr curve;
    KnobGuiIPtr hasGui = getKnobGuiPointer();
    bool useGuiCurve = _imp->shouldUseGuiCurve();

    if (!useGuiCurve) {
        curve = _imp->curves[dimension];
    } else {
        assert(hasGui);
        curve = hasGui->getCurve(view, dimension);
        setGuiCurveHasChanged(view, dimension, true);
    }

    std::list<int> keysRemoved;
    if (before) {
        curve->removeKeyFramesBeforeTime(time, &keysRemoved);
    } else {
        curve->removeKeyFramesAfterTime(time, &keysRemoved);
    }

    if (!useGuiCurve) {
        checkAnimationLevel(view, dimension);
        guiCurveCloneInternalCurve(eCurveChangeReasonInternal, view, dimension, reason);
        evaluateValueChange(dimension, time, view, reason);
    }

    invalidateTimelineMarkers();
}

void
KnobHelper::deleteAnimationBeforeTime(double time,
                                      ViewSpec view,
                                      int dimension,
                                      ValueChangedReasonEnum reason)
{
    deleteAnimationConditional(time, view, dimension, reason, true);
}

void
KnobHelper::deleteAnimationAfterTime(double time,
                                     ViewSpec view,
                                     int dimension,
                                     ValueChangedReasonEnum reason)
{
    deleteAnimationConditional(time, view, dimension, reason, false);
}

bool
KnobHelper::getKeyFrameTime(ViewSpec view,
                            int index,
                            int dimension,
                            double* time) const
{
    assert( 0 <= dimension && dimension < getDimension() );
    if ( !isAnimated(dimension, view) ) {
        return false;
    }
    CurvePtr curve = getCurve(view, dimension); //< getCurve will return the master's curve if any
    assert(curve);
    KeyFrame kf;
    bool ret = curve->getKeyFrameWithIndex(index, &kf);
    if (ret) {
        *time = kf.getTime();
    }

    return ret;
}

bool
KnobHelper::getLastKeyFrameTime(ViewSpec view,
                                int dimension,
                                double* time) const
{
    assert( 0 <= dimension && dimension < getDimension() );
    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    CurvePtr curve = getCurve(view, dimension);  //< getCurve will return the master's curve if any
    assert(curve);
    *time = curve->getMaximumTimeCovered();

    return true;
}

bool
KnobHelper::getFirstKeyFrameTime(ViewSpec view,
                                 int dimension,
                                 double* time) const
{
    return getKeyFrameTime(view, 0, dimension, time);
}

int
KnobHelper::getKeyFramesCount(ViewSpec view,
                              int dimension) const
{
    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return 0;
    }

    CurvePtr curve = getCurve(view, dimension);  //< getCurve will return the master's curve if any
    assert(curve);

    return curve->getKeyFramesCount();   //< getCurve will return the master's curve if any
}

bool
KnobHelper::getNearestKeyFrameTime(ViewSpec view,
                                   int dimension,
                                   double time,
                                   double* nearestTime) const
{
    assert( 0 <= dimension && dimension < getDimension() );
    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return false;
    }

    CurvePtr curve = getCurve(view, dimension);  //< getCurve will return the master's curve if any
    assert(curve);
    KeyFrame kf;
    bool ret = curve->getNearestKeyFrameWithTime(time, &kf);
    if (ret) {
        *nearestTime = kf.getTime();
    }

    return ret;
}

int
KnobHelper::getKeyFrameIndex(ViewSpec view,
                             int dimension,
                             double time) const
{
    assert( 0 <= dimension && dimension < getDimension() );
    if ( !canAnimate() || !isAnimated(dimension, view) ) {
        return -1;
    }

    CurvePtr curve = getCurve(view, dimension);  //< getCurve will return the master's curve if any
    assert(curve);

    return curve->keyFrameIndex(time);
}

namespace {

// The knob refreshListenersAfterValueChange() is notifying: the refresh its own notification
// asks for is part of the pass already under way.
thread_local const KnobHelper* tListenersRefreshKnob = 0;
std::atomic<U64> gListenerRefreshes { 0 };

class ListenersRefreshKnobScope {
    const KnobHelper* const _previous;

public:
    explicit ListenersRefreshKnobScope(const KnobHelper* knob)
        : _previous(tListenersRefreshKnob)
    {
        tListenersRefreshKnob = knob;
    }

    ~ListenersRefreshKnobScope()
    {
        tListenersRefreshKnob = _previous;
    }
};

struct ListenerRefresh {
    KnobIPtr knob; // Null for the knob the change started at.
    KnobHelper* helper;
    double time;
    // The dimension arguments with which it is reached; -1 for all.
    std::set<int> arrivals;
    std::vector<std::size_t> children;
    std::set<std::size_t> childSet;
    // (master, dimension, master dimension) of the non-expression links to clone from.
    std::set<std::tuple<std::size_t, int, int>> clones;
    int pendingParents;
    bool done;

    ListenerRefresh()
        : knob()
        , helper(0)
        , time(0.)
        , arrivals()
        , children()
        , childSet()
        , clones()
        , pendingParents(0)
        , done(false)
    {
    }
};

} // anon namespace

U64
KnobHelper::getListenerRefreshCount()
{
    return gListenerRefreshes.load();
}

void
KnobHelper::refreshListenersAfterValueChange(ViewSpec view,
                                             ValueChangedReasonEnum reason,
                                             int dimension)
{
    if (tListenersRefreshKnob == this) {
        return;
    }

    // Every knob reached from this one, each refreshed once after the ones it is reached from,
    // instead of once per path to it.
    std::vector<ListenerRefresh> refreshes(1);
    refreshes[0].helper = this;
    refreshes[0].arrivals.insert(dimension);
    // The knob the change started at is entered again if it listens to itself, one dimension
    // reading another.
    std::map<const KnobHelper*, std::size_t> indices;
    std::deque<std::size_t> toExpand(1, 0);
    std::vector<bool> queued(1, true);

    while (!toExpand.empty()) {
        const std::size_t master = toExpand.front();
        toExpand.pop_front();
        queued[master] = false;
        KnobHelper* masterKnob = refreshes[master].helper;
        const std::set<int> arrivals = refreshes[master].arrivals;

        ListenerDimsMap listeners;
        masterKnob->getListeners(listeners);
        if (listeners.empty()) {
            continue;
        }
        const double time = masterKnob->getCurrentTime();
        for (ListenerDimsMap::iterator it = listeners.begin(); it != listeners.end(); ++it) {
            KnobIPtr slave = it->first.lock();
            KnobHelper* slaveKnob = dynamic_cast<KnobHelper*>(slave.get());
            if (!slaveKnob) {
                continue;
            }
            std::vector<int> matched;
            for (std::size_t i = 0; i < it->second.size(); ++i) {
                if (it->second[i].isListening && it->second[i].listensTo(arrivals)) {
                    matched.push_back((int)i);
                }
            }
            if (matched.empty()) {
                continue;
            }

            std::size_t index;
            std::map<const KnobHelper*, std::size_t>::iterator found = indices.find(slaveKnob);
            if (found != indices.end()) {
                index = found->second;
            } else {
                index = refreshes.size();
                indices[slaveKnob] = index;
                refreshes.push_back(ListenerRefresh());
                queued.push_back(false);
                refreshes[index].knob = slave;
                refreshes[index].helper = slaveKnob;
                refreshes[index].time = time;
            }
            ListenerRefresh& refresh = refreshes[index];
            for (std::size_t m = 0; m < matched.size(); ++m) {
                if (!it->second[matched[m]].isExpr) {
                    ///We still want to clone the master's dimension because otherwise we couldn't edit the curve e.g in the curve editor
                    ///For example we use it for roto knobs where selected beziers have their knobs slaved to the gui knobs
                    const std::vector<std::pair<int, int>>& targets = it->second[matched[m]].targets;
                    for (std::size_t t = 0; t < targets.size(); ++t) {
                        refresh.clones.insert(std::make_tuple(master, matched[m], targets[t].first));
                    }
                }
            }
            if ((index != master) && refreshes[master].childSet.insert(index).second) {
                refreshes[master].children.push_back(index);
                ++refresh.pendingParents;
            }
            const int arrival = (matched.size() > 1) ? -1 : matched.front();
            if (refresh.arrivals.insert(arrival).second && !queued[index] && !slaveKnob->isListenersNotificationBlocked()) {
                queued[index] = true;
                toExpand.push_back(index);
            }
        }
    }

    if (refreshes.size() == 1) {
        return;
    }

    // The clear resets each classification: the next read classifies against the knobs' current animation.
    for (std::size_t r = 1; r < refreshes.size(); ++r) {
        for (int i = 0; i < refreshes[r].helper->getDimension(); ++i) {
            refreshes[r].helper->clearExpressionsResults(i);
        }
    }

    std::vector<std::size_t> ready(1, 0);
    std::size_t next = 1;
    for (;;) {
        std::size_t r;
        if (!ready.empty()) {
            r = ready.back();
            ready.pop_back();
        } else {
            // What is left is reached through a cycle: in the order found.
            while ((next < refreshes.size()) && refreshes[next].done) {
                ++next;
            }
            if (next == refreshes.size()) {
                break;
            }
            r = next;
        }
        refreshes[r].done = true;
        if (r != 0) {
            ListenerRefresh& refresh = refreshes[r];
            // A clone also refreshes the knob's listeners, which this pass does.
            const ListenersRefreshKnobScope scope(refresh.helper);
            for (std::set<std::tuple<std::size_t, int, int>>::const_iterator it = refresh.clones.begin(); it != refresh.clones.end(); ++it) {
                refresh.helper->clone(refreshes[std::get<0>(*it)].helper, std::get<1>(*it), std::get<2>(*it));
            }
            const int dimChanged = (refresh.arrivals.size() == 1) ? *refresh.arrivals.begin() : -1;
            ++gListenerRefreshes;
            refresh.helper->evaluateValueChangeInternal(dimChanged, refresh.time, view, eValueChangedReasonSlaveRefresh, reason);
        }
        // Reversed so the first listener is refreshed first.
        const std::vector<std::size_t>& children = refreshes[r].children;
        for (std::vector<std::size_t>::const_reverse_iterator it = children.rbegin(); it != children.rend(); ++it) {
            if (!refreshes[*it].done && (--refreshes[*it].pendingParents == 0)) {
                ready.push_back(*it);
            }
        }
    }
} // KnobHelper::refreshListenersAfterValueChange

void
KnobHelper::cloneExpressions(KnobI* other,
                             int dimension,
                             int otherDimension)
{
    assert( (int)_imp->expressions.size() == getDimension() );
    assert( (dimension == otherDimension) || (dimension != -1) );
    try {
        if (dimension == -1) {
            int dims = std::min( getDimension(), other->getDimension() );
            for (int i = 0; i < dims; ++i) {
                std::string expr = other->getExpression(i);
                bool hasRet = other->isExpressionUsingRetVariable(i);
                if ( !expr.empty() ) {
                    setExpression(i, expr, hasRet, false);
                }
            }
        } else {
            if (otherDimension == -1) {
                otherDimension = dimension;
            }
            assert( dimension >= 0 && dimension < getDimension() &&
                    otherDimension >= 0 && otherDimension < other->getDimension() );
            std::string expr = other->getExpression(otherDimension);
            bool hasRet = other->isExpressionUsingRetVariable(otherDimension);
            if ( !expr.empty() ) {
                setExpression(dimension, expr, hasRet, false);
            }
        }
    } catch (...) {
        ///ignore errors
    }
}

bool
KnobHelper::cloneExpressionsAndCheckIfChanged(KnobI* other,
                                              int dimension,
                                              int otherDimension)
{
    assert( (int)_imp->expressions.size() == getDimension() );
    assert( (dimension == otherDimension) || (dimension != -1) );
    assert(other);
    bool ret = false;
    try {
        int dims = std::min( getDimension(), other->getDimension() );
        for (int i = 0; i < dims; ++i) {
            if ( (i == dimension) || (dimension == -1) ) {
                std::string expr = other->getExpression(i);
                bool hasRet = other->isExpressionUsingRetVariable(i);
                if ( !expr.empty() && ( (expr != _imp->expressions[i].originalExpression) || (hasRet != _imp->expressions[i].hasRet) ) ) {
                    setExpression(i, expr, hasRet, false);
                    ret = true;
                }
            }
        }
    } catch (...) {
        ///ignore errors
    }

    return ret;
}

void
KnobHelper::cloneOneCurve(KnobI* other,
                          int offset,
                          const RangeD* range,
                          int dimension,
                          int otherDimension)
{
    assert( dimension >= 0 && dimension < getDimension() &&
            otherDimension >= 0 && otherDimension < other->getDimension() );
    CurvePtr thisCurve = getCurve(ViewIdx(0), dimension, true);
    CurvePtr otherCurve = other->getCurve(ViewIdx(0), otherDimension, true);
    if (thisCurve && otherCurve) {
        if (!range) {
            thisCurve->clone(*otherCurve);
        } else {
            thisCurve->clone(*otherCurve, offset, range);
        }
        invalidateTimelineMarkers();
    }
    // Each side's own GUI curve, as for the internal curves: through a master, a slaved source
    // would hand back the GUI curve being refreshed, and the clone would leave it stale.
    CurvePtr guiCurve = getGuiCurve(ViewIdx(0), dimension, true);
    CurvePtr otherGuiCurve = other->getGuiCurve(ViewIdx(0), otherDimension, true);
    if (guiCurve) {
        if (otherGuiCurve) {
            if (!range) {
                guiCurve->clone(*otherGuiCurve);
            } else {
                guiCurve->clone(*otherGuiCurve, offset, range);
            }
        } else {
            if (otherCurve) {
                if (!range) {
                    guiCurve->clone(*otherCurve);
                } else {
                    guiCurve->clone(*otherCurve, offset, range);
                }
            }
        }
    }
    checkAnimationLevel(ViewIdx(0), dimension);
}

void
KnobHelper::cloneCurves(KnobI* other,
                        int offset,
                        const RangeD* range,
                        int dimension,
                        int otherDimension)
{
    assert( (dimension == otherDimension) || (dimension != -1) );
    assert(other);
    if (dimension == -1) {
        int dimMin = std::min( getDimension(), other->getDimension() );
        for (int i = 0; i < dimMin; ++i) {
            cloneOneCurve(other, offset, range, i, i);
        }
    } else {
        if (otherDimension == -1) {
            otherDimension = dimension;
        }
        cloneOneCurve(other, offset, range, dimension, otherDimension);
    }
}

bool
KnobHelper::cloneOneCurveAndCheckIfChanged(KnobI* other,
                                           bool updateGui,
                                           int dimension,
                                           int otherDimension)
{
    assert( dimension >= 0 && dimension < getDimension() &&
            otherDimension >= 0 && otherDimension < other->getDimension() );
    bool cloningCurveChanged = false;
    CurvePtr thisCurve = getCurve(ViewIdx(0), dimension, true);
    CurvePtr otherCurve = other->getCurve(ViewIdx(0), otherDimension, true);
    KeyFrameSet oldKeys;
    if (thisCurve && otherCurve) {
        if (updateGui) {
            oldKeys = thisCurve->getKeyFrames_mt_safe();
        }
        cloningCurveChanged |= thisCurve->cloneAndCheckIfChanged(*otherCurve);
    }

    CurvePtr guiCurve = getGuiCurve(ViewIdx(0), dimension, true);
    CurvePtr otherGuiCurve = other->getGuiCurve(ViewIdx(0), otherDimension, true);
    // A source with no curve at all cannot animate: the internal curve above is left as it is, and so is
    // the GUI curve, which must keep mirroring it.
    if (guiCurve) {
        if (otherGuiCurve) {
            cloningCurveChanged |= guiCurve->cloneAndCheckIfChanged(*otherGuiCurve);
        } else if (otherCurve) {
            cloningCurveChanged |= guiCurve->cloneAndCheckIfChanged(*otherCurve);
        }
    }

    if (cloningCurveChanged) {
        invalidateTimelineMarkers();
    }

    if (updateGui && cloningCurveChanged) {
        // Indicate that old keyframes are removed

        std::list<double> oldKeysList;
        for (KeyFrameSet::iterator it = oldKeys.begin(); it != oldKeys.end(); ++it) {
            oldKeysList.push_back( it->getTime() );
        }
        if ( !oldKeysList.empty() && _signalSlotHandler) {
            _signalSlotHandler->s_multipleKeyFramesRemoved(oldKeysList, ViewSpec::all(), dimension, (int)eValueChangedReasonNatronInternalEdited);
        }

        // Indicate new keyframes

        std::list<double> keysList;
        KeyFrameSet keys;
        if (thisCurve) {
            keys = thisCurve->getKeyFrames_mt_safe();
        }
        for (KeyFrameSet::iterator it = keys.begin(); it != keys.end(); ++it) {
            keysList.push_back( it->getTime() );
        }
        if ( !keysList.empty() && _signalSlotHandler) {
            _signalSlotHandler->s_multipleKeyFramesSet(keysList, ViewSpec::all(), dimension, (int)eValueChangedReasonNatronInternalEdited);
        }
        checkAnimationLevel(ViewIdx(0), dimension);
    } else if (!updateGui) {
        checkAnimationLevel(ViewIdx(0), dimension);
    }

    return cloningCurveChanged;
} // KnobHelper::cloneOneCurveAndCheckIfChanged

bool
KnobHelper::cloneCurvesAndCheckIfChanged(KnobI* other,
                                         bool updateGui,
                                         int dimension,
                                         int otherDimension)
{
    assert( (dimension == otherDimension) || (dimension != -1) );
    assert(other);
    assert( (dimension == otherDimension) || (dimension != -1) );
    assert(other);
    bool hasChanged = false;
    if (dimension == -1) {
        int dimMin = std::min( getDimension(), other->getDimension() );
        for (int i = 0; i < dimMin; ++i) {
            hasChanged |= cloneOneCurveAndCheckIfChanged(other, updateGui, i, i);
        }
    } else {
        if (otherDimension == -1) {
            otherDimension = dimension;
        }
        assert( dimension >= 0 && dimension < getDimension() &&
                otherDimension >= 0 && otherDimension < other->getDimension() );
        hasChanged |= cloneOneCurveAndCheckIfChanged(other, updateGui, dimension, otherDimension);
    }

    return hasChanged;
}

//The knob in parameter will "listen" to this knob. Hence this knob is a dependency of the knob in parameter.
void
KnobHelper::addListener(const bool isExpression,
                        const int listenerDimension,
                        const int listenedToDimension,
                        const KnobIPtr& listener,
                        const int listenedToView)
{
    assert( listenedToDimension == -1 || (listenedToDimension >= 0 && listenedToDimension < _imp->dimension) );
    KnobHelper* listenerIsHelper = dynamic_cast<KnobHelper*>( listener.get() );
    assert(listenerIsHelper);
    if (!listenerIsHelper) {
        return;
    }
    if (isExpression) {
        std::string cycle;
        if (listenerIsHelper->expressionReadClosesMetadataCycle(listenerDimension, listenedToDimension, this, &cycle)) {
            QMutexLocker k(&listenerIsHelper->_imp->expressionMutex);
            listenerIsHelper->_imp->expressions[listenerDimension].readCycle = cycle;

            return;
        }
    }
    KnobIPtr thisShared = shared_from_this();
    if (listenerIsHelper->_signalSlotHandler && _signalSlotHandler) {
        //Notify the holder one of its knob is now slaved
        if ( listenerIsHelper->getHolder() ) {
            listenerIsHelper->getHolder()->onKnobSlaved(listener, thisShared, listenerDimension, true, isExpression);
        }
    }

    // If this knob is already a dependency of the knob, add it to its dimension vector
    {
        QWriteLocker l(&_imp->mastersMutex);
        ListenerDimsMap::iterator foundListening = _imp->listeners.find(listener);
        if ( foundListening != _imp->listeners.end() ) {
            ListenerDim& dim = foundListening->second[listenerDimension];
            // A link follows one dimension of its master; only expression reads accumulate.
            if (!dim.isListening || !isExpression || (dim.isExpr != isExpression)) {
                dim.targets.clear();
            }
            dim.isListening = true;
            dim.isExpr = isExpression;
            dim.addTarget(listenedToDimension, listenedToView);
        } else {
            std::vector<ListenerDim>& dims = _imp->listeners[listener];
            dims.resize( listener->getDimension() );
            dims[listenerDimension].isListening = true;
            dims[listenerDimension].isExpr = isExpression;
            dims[listenerDimension].addTarget(listenedToDimension, listenedToView);
        }
    }

    if (isExpression) {
        QMutexLocker k(&listenerIsHelper->_imp->expressionMutex);
        assert(listenerDimension >= 0 && listenerDimension < listenerIsHelper->_imp->dimension);
        listenerIsHelper->_imp->expressions[listenerDimension].dependencies.push_back( std::make_pair(thisShared, listenedToDimension) );
    }
    if (isExpression) {
        moveHashedMetadataSourcesGeneration();
    }
}

void
KnobHelper::removeListener(KnobI* listener,
                           int listenerDimension)
{
    KnobHelper* listenerHelper = dynamic_cast<KnobHelper*>(listener);

    assert(listenerHelper);
    Q_UNUSED(listenerHelper);

    QWriteLocker l(&_imp->mastersMutex);
    for (ListenerDimsMap::iterator it = _imp->listeners.begin(); it != _imp->listeners.end(); ++it) {
        if (it->first.lock().get() == listener) {
            it->second[listenerDimension].stopListening();

            bool hasDimensionListening = false;
            for (std::size_t i = 0; i < it->second.size(); ++i) {
                if (it->second[i].isListening) {
                    hasDimensionListening = true;
                    break;
                }
            }
            if (!hasDimensionListening) {
                _imp->listeners.erase(it);
            }
            break;
        }
    }
}

void
KnobHelper::getListeners(KnobI::ListenerDimsMap & listeners) const
{
    QReadLocker l(&_imp->mastersMutex);

    listeners = _imp->listeners;
}

double
KnobHelper::getCurrentTime() const
{
    if (tExpressionTimeDepth > 0) {
        return tExpressionTime;
    }

    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    KnobHolder* holder = held.holder;

    return holder && holder->getApp() ? holder->getCurrentTime() : 0;
}

bool
KnobHelper::getExpressionEvaluationTime(double* time)
{
    if (tExpressionTimeDepth <= 0) {
        return false;
    }
    *time = tExpressionTime;

    return true;
}

ViewIdx
KnobHelper::getCurrentView() const
{
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    KnobHolder* holder = held.holder;

    return ( holder && holder->getApp() ) ? holder->getCurrentView() : ViewIdx(0);
}

double
KnobHelper::random(double min,
                   double max,
                   double time,
                   unsigned int seed) const
{
    randomSeed(time, seed);

    return random(min, max);
}

double
KnobHelper::random(double min,
                   double max) const
{
    QMutexLocker k(&_imp->lastRandomHashMutex);

    _imp->lastRandomHash = hashFunction(_imp->lastRandomHash);

    return ( (double)_imp->lastRandomHash / (double)0x100000000LL ) * (max - min)  + min;
}

int
KnobHelper::randomInt(int min,
                      int max,
                      double time,
                      unsigned int seed) const
{
    randomSeed(time, seed);

    return randomInt(min, max);
}

int
KnobHelper::randomInt(int min,
                      int max) const
{
    return (int)random( (double)min, (double)max );
}

struct alias_cast_float
{
    alias_cast_float()
        : raw(0)
    {
    };                          // initialize to 0 in case sizeof(T) < 8

    union
    {
        U32 raw;
        float data;
    };
};

void
KnobHelper::randomSeed(double time,
                       unsigned int seed) const
{
    U64 hash = 0;
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();

    if (held.holder) {
        EffectInstance* effect = dynamic_cast<EffectInstance*>(held.holder);
        if (effect) {
            hash = effect->getHash();
        }
    }
    U32 hash32 = (U32)hash;
    hash32 += seed;

    alias_cast_float ac;
    ac.data = (float)time;
    hash32 += ac.raw;

    QMutexLocker k(&_imp->lastRandomHashMutex);
    _imp->lastRandomHash = hash32;
}

bool
KnobHelper::hasModifications() const
{
    QMutexLocker k(&_imp->hasModificationsMutex);

    for (int i = 0; i < _imp->dimension; ++i) {
        if (_imp->hasModifications[i]) {
            return true;
        }
    }

    return false;
}

bool
KnobHelper::hasModificationsForSerialization() const
{
    bool enabledChanged = false;
    bool defValueChanged = false;
    for (int i = 0; i < getDimension(); ++i) {
        if ( isEnabled(i) != isDefaultEnabled(i) ) {
            enabledChanged = true;
        }
        if (hasDefaultValueChanged(i)) {
            defValueChanged = true;
        }
    }

    return hasModifications() ||
           getIsSecret() != getDefaultIsSecret() || enabledChanged || defValueChanged;
}

bool
KnobHelper::hasModifications(int dimension) const
{
    if ( (dimension < 0) || (dimension >= _imp->dimension) ) {
        throw std::invalid_argument("KnobHelper::hasModifications: Dimension out of range");
    }
    QMutexLocker k(&_imp->hasModificationsMutex);

    return _imp->hasModifications[dimension];
}

bool
KnobHelper::setHasModifications(int dimension,
                                bool value,
                                bool lock)
{
    assert(dimension >= 0 && dimension < _imp->dimension);
    bool ret;
    if (lock) {
        QMutexLocker k(&_imp->hasModificationsMutex);
        ret = _imp->hasModifications[dimension] != value;
        _imp->hasModifications[dimension] = value;
    } else {
        assert( !_imp->hasModificationsMutex.tryLock() );
        ret = _imp->hasModifications[dimension] != value;
        _imp->hasModifications[dimension] = value;
    }

    return ret;
}

void
KnobHolder::getUserPages(std::list<KnobPage*>& userPages) const {
    const KnobsVec& knobs = getKnobs();

    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ( (*it)->isUserKnob() ) {
            KnobPage* isPage = dynamic_cast<KnobPage*>( it->get() );
            if (isPage) {
                userPages.push_back(isPage);
            }
        }
    }
}

KnobIPtr
KnobHelper::createDuplicateOnHolder(KnobHolder* otherHolder,
                                    const KnobPagePtr& page,
                                    const KnobGroupPtr& group,
                                    int indexInParent,
                                    bool makeAlias,
                                    const std::string& newScriptName,
                                    const std::string& newLabel,
                                    const std::string& newToolTip,
                                    bool refreshParams,
                                    bool isUserKnob)
{
    ///find-out to which node that master knob belongs to
    if ( !otherHolder || !getHolder()->getApp() ) {
        return KnobIPtr();
    }

    KnobHolder* holder = getHolder();
    EffectInstance* otherIsEffect = dynamic_cast<EffectInstance*>(otherHolder);
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder);
    KnobBool* isBool = dynamic_cast<KnobBool*>(this);
    KnobInt* isInt = dynamic_cast<KnobInt*>(this);
    KnobDouble* isDbl = dynamic_cast<KnobDouble*>(this);
    KnobChoice* isChoice = dynamic_cast<KnobChoice*>(this);
    KnobColor* isColor = dynamic_cast<KnobColor*>(this);
    KnobString* isString = dynamic_cast<KnobString*>(this);
    KnobFile* isFile = dynamic_cast<KnobFile*>(this);
    KnobOutputFile* isOutputFile = dynamic_cast<KnobOutputFile*>(this);
    KnobPath* isPath = dynamic_cast<KnobPath*>(this);
    KnobLayers* isLayers = dynamic_cast<KnobLayers*>(this);
    KnobRenderVars* isRenderVars = dynamic_cast<KnobRenderVars*>(this);
    KnobChannelSet* isChannelSet = dynamic_cast<KnobChannelSet*>(this);
    KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(this);
    KnobChannelSelect* isChannelSelect = dynamic_cast<KnobChannelSelect*>(this);
    KnobShuffleMap* isShuffleMap = dynamic_cast<KnobShuffleMap*>(this);
    KnobGroup* isGrp = dynamic_cast<KnobGroup*>(this);
    KnobPage* isPage = dynamic_cast<KnobPage*>(this);
    KnobButton* isBtn = dynamic_cast<KnobButton*>(this);
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>(this);


    //Ensure there is a user page
    KnobPagePtr destPage;
    if (page) {
        destPage = page;
    } else {
        if (otherIsEffect) {
            std::list<KnobPage*> userPages;
            otherIsEffect->getUserPages(userPages);
            if (userPages.empty()) {
                destPage = otherIsEffect->getOrCreateUserPageKnob();
            } else {
                destPage = std::dynamic_pointer_cast<KnobPage>(userPages.front()->shared_from_this());
            }

        }
    }

    KnobIPtr output;
    if (isBool) {
        KnobBoolPtr newKnob = otherHolder->createBoolKnob(newScriptName, newLabel, isUserKnob);
        output = newKnob;
    } else if (isInt) {
        KnobIntPtr newKnob = otherHolder->createIntKnob(newScriptName, newLabel, getDimension(), isUserKnob);
        newKnob->setMinimumsAndMaximums( isInt->getMinimums(), isInt->getMaximums() );
        newKnob->setDisplayMinimumsAndMaximums( isInt->getDisplayMinimums(), isInt->getDisplayMaximums() );
        if ( isInt->isSliderDisabled() ) {
            newKnob->disableSlider();
        }
        output = newKnob;
    } else if (isDbl) {
        KnobDoublePtr newKnob = otherHolder->createDoubleKnob(newScriptName, newLabel, getDimension(), isUserKnob);
        newKnob->setSpatial( isDbl->getIsSpatial() );
        if ( isDbl->isRectangle() ) {
            newKnob->setAsRectangle();
        }
        for (int i = 0; i < getDimension(); ++i) {
            newKnob->setValueIsNormalized( i, isDbl->getValueIsNormalized(i) );
        }
        if ( isDbl->isSliderDisabled() ) {
            newKnob->disableSlider();
        }
        newKnob->setMinimumsAndMaximums( isDbl->getMinimums(), isDbl->getMaximums() );
        newKnob->setDisplayMinimumsAndMaximums( isDbl->getDisplayMinimums(), isDbl->getDisplayMaximums() );
        output = newKnob;
    } else if (isChoice) {
        KnobChoicePtr newKnob = otherHolder->createChoiceKnob(newScriptName, newLabel, isUserKnob);
        if (!makeAlias) {
            newKnob->populateChoices( isChoice->getEntries_mt_safe() );
        }
        output = newKnob;
    } else if (isColor) {
        KnobColorPtr newKnob = otherHolder->createColorKnob(newScriptName, newLabel, getDimension(), isUserKnob);
        newKnob->setMinimumsAndMaximums( isColor->getMinimums(), isColor->getMaximums() );
        newKnob->setDisplayMinimumsAndMaximums( isColor->getDisplayMinimums(), isColor->getDisplayMaximums() );
        output = newKnob;
    } else if (isString) {
        KnobStringPtr newKnob = otherHolder->createStringKnob(newScriptName, newLabel, isUserKnob);
        if ( isString->isLabel() ) {
            newKnob->setAsLabel();
        }
        if ( isString->isCustomKnob() ) {
            newKnob->setAsCustom();
        }
        if ( isString->isMultiLine() ) {
            newKnob->setAsMultiLine();
        }
        if ( isString->usesRichText() ) {
            newKnob->setUsesRichText(true);
        }
        newKnob->setPreferredRows(isString->getPreferredRows());
        output = newKnob;
    } else if (isFile) {
        KnobFilePtr newKnob = otherHolder->createFileKnob(newScriptName, newLabel, isUserKnob);
        if ( isFile->isInputImageFile() ) {
            newKnob->setAsInputImage();
        }
        output = newKnob;
    } else if (isOutputFile) {
        KnobOutputFilePtr newKnob = otherHolder->createOuptutFileKnob(newScriptName, newLabel, isUserKnob);
        if ( isOutputFile->isOutputImageFile() ) {
            newKnob->setAsOutputImageFile();
        }
        output = newKnob;
    } else if (isPath) {
        KnobPathPtr newKnob = otherHolder->createPathKnob(newScriptName, newLabel, isUserKnob);
        if ( isPath->isMultiPath() ) {
            newKnob->setMultiPath(true);
        }
        output = newKnob;
    } else if (isLayers) {
        KnobLayersPtr newKnob = AppManager::createKnob<KnobLayers>(otherHolder, newLabel, getDimension(), false);
        newKnob->setAsUserKnob(isUserKnob);
        output = newKnob;
    } else if (isRenderVars) {
        KnobRenderVarsPtr newKnob = AppManager::createKnob<KnobRenderVars>(otherHolder, newLabel, getDimension(), false);
        newKnob->setAsUserKnob(isUserKnob);
        output = newKnob;
    } else if (isChannelSet) {
        KnobChannelSetPtr newKnob = otherHolder->createChannelSetKnob(newScriptName, newLabel, isUserKnob);
        output = newKnob;
    } else if (isLayerSelect) {
        KnobLayerSelectPtr newKnob = otherHolder->createLayerSelectKnob(newScriptName, newLabel, isLayerSelect->getWithChannelButtons(), isUserKnob);
        newKnob->setAllowNone(isLayerSelect->getAllowNone());
        newKnob->setAllowAll(isLayerSelect->getAllowAll());
        newKnob->setAllLabel(isLayerSelect->getAllLabel());
        output = newKnob;
    } else if (isChannelSelect) {
        KnobChannelSelectPtr newKnob = otherHolder->createChannelSelectKnob(newScriptName, newLabel, isUserKnob);
        output = newKnob;
    } else if (isShuffleMap) {
        KnobShuffleMapPtr newKnob = AppManager::createKnob<KnobShuffleMap>(otherHolder, newLabel, getDimension(), false);
        newKnob->setAsUserKnob(isUserKnob);
        output = newKnob;
    } else if (isGrp) {
        KnobGroupPtr newKnob = otherHolder->createGroupKnob(newScriptName, newLabel, isUserKnob);
        if ( isGrp->isTab() ) {
            newKnob->setAsTab();
        }
        output = newKnob;
    } else if (isPage) {
        KnobPagePtr newKnob = otherHolder->createPageKnob(newScriptName, newLabel, isUserKnob);
        output = newKnob;
    } else if (isBtn) {
        KnobButtonPtr newKnob = otherHolder->createButtonKnob(newScriptName, newLabel, isUserKnob);
        output = newKnob;
    } else if (isParametric) {
        KnobParametricPtr newKnob = otherHolder->createParametricKnob(newScriptName, newLabel, isParametric->getDimension(), isUserKnob);
        output = newKnob;
        newKnob->setMinimumsAndMaximums( isParametric->getMinimums(), isParametric->getMaximums() );
        newKnob->setDisplayMinimumsAndMaximums( isParametric->getDisplayMinimums(), isParametric->getDisplayMaximums() );
    }
    if (!output) {
        return KnobIPtr();
    }
    for (int i = 0; i < getDimension(); ++i) {
        output->setDimensionName( i, getDimensionName(i) );
    }
    output->setName(newScriptName, true);
    output->cloneDefaultValues(this);
    output->clone(this);
    if ( canAnimate() ) {
        output->setAnimationEnabled( isAnimationEnabled() );
    }
    output->setEvaluateOnChange( getEvaluateOnChange() );
    output->setHintToolTip(newToolTip);
    output->setAddNewLine(true);
    if (group) {
        if (indexInParent == -1) {
            group->addKnob(output);
        } else {
            group->insertKnob(indexInParent, output);
        }
    } else if (destPage) {
        if (indexInParent == -1) {
            destPage->addKnob(output);
        } else {
            destPage->insertKnob(indexInParent, output);
        }
    }
    if (isUserKnob && otherIsEffect) {
        otherIsEffect->getNode()->declarePythonFields();
    }
    if (!makeAlias && otherIsEffect && isEffect) {
        NodeCollectionPtr collec;
        collec = isEffect->getNode()->getGroup();

        NodeGroup* isCollecGroup = dynamic_cast<NodeGroup*>( collec.get() );
        std::stringstream ss;
        if (isCollecGroup) {
            ss << "thisGroup." << newScriptName;
        } else {
            ss << "app." << otherIsEffect->getNode()->getFullyQualifiedName() << "." << newScriptName;
        }
        if (output->getDimension() > 1) {
            ss << ".get()[dimension]";
        } else {
            ss << ".get()";
        }

        try {
            std::string script = ss.str();
            for (int i = 0; i < getDimension(); ++i) {
                clearExpression(i, true);
                setExpression(i, script, false, false);
            }
        } catch (...) {
        }
    } else {
        setKnobAsAliasOfThis(output, true);
    }
    if (refreshParams) {
        otherHolder->recreateUserKnobs(true);
    }

    return output;
} // KnobHelper::createDuplicateOnNode

bool
KnobI::areTypesCompatibleForSlave(KnobI* lhs,
                                  KnobI* rhs)
{
    if ( lhs->typeName() == rhs->typeName() ) {
        return true;
    }

    //These are compatible types
    KnobInt* lhsIsInt = dynamic_cast<KnobInt*>(lhs);
    KnobInt* rhsIsInt = dynamic_cast<KnobInt*>(rhs);
    KnobDouble* lhsIsDouble = dynamic_cast<KnobDouble*>(lhs);
    KnobColor* lhsIsColor = dynamic_cast<KnobColor*>(lhs);
    KnobDouble* rhsIsDouble = dynamic_cast<KnobDouble*>(rhs);
    KnobColor* rhsIsColor = dynamic_cast<KnobColor*>(rhs);
    if ( (lhsIsDouble || lhsIsColor || lhsIsInt) && (rhsIsColor || rhsIsDouble || rhsIsInt) ) {
        return true;
    }

    /*  KnobChoice* lhsIsChoice = dynamic_cast<KnobChoice*>(lhs);
       KnobChoice* rhsIsChoice = dynamic_cast<KnobChoice*>(rhs);
       if (lhsIsChoice || rhsIsChoice) {
          return false;
       }
     */


    return false;
}

/**
 * @brief Makes the calling thread the one copying a group's state while in scope, unless it already is
 * or another thread is, and makes the copies other threads requested meanwhile before it lets go.
 **/
class KnobLinkGroupSyncLocker {
public:
    explicit KnobLinkGroupSyncLocker(const KnobLinkGroupPtr& group,
                                     const KnobLinkGroup::SyncRequest* request = 0)
        : _group(group)
        , _state(group->beginSync(request))
    {
    }

    ~KnobLinkGroupSyncLocker()
    {
        if (_state == KnobLinkGroup::eSyncStateAcquired) {
            KnobHelper::finishLinkGroupSync(_group);
        }
    }

    bool isLocked() const
    {
        return _state == KnobLinkGroup::eSyncStateAcquired;
    }

private:
    KnobLinkGroupPtr _group;
    KnobLinkGroup::SyncStateEnum _state;
};

void
KnobHelper::setLinkGroupInternal(int dimension,
                                 const KnobLinkGroupPtr& group)
{
    QMutexLocker k(&_imp->linkGroupsMutex);

    _imp->linkGroups[dimension] = group;
}

KnobLinkGroupPtr
KnobHelper::getLinkGroup(int dimension) const
{
    QMutexLocker k(&_imp->linkGroupsMutex);

    if ((dimension < 0) || (dimension >= (int)_imp->linkGroups.size())) {
        return KnobLinkGroupPtr();
    }

    return _imp->linkGroups[dimension];
}

bool
KnobHelper::isLinked(int dimension) const
{
    KnobLinkGroupPtr group = getLinkGroup(dimension);

    return group && group->isMemberLinked(this, dimension);
}

bool
KnobHelper::isLinkPermanent(int dimension) const
{
    KnobLinkGroupPtr group = getLinkGroup(dimension);

    return group && group->isPermanent();
}

bool
KnobHelper::hasRelinkableGroups() const
{
    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (group && !group->isMemberLinked(this, i)) {
            return true;
        }
    }

    return false;
}

std::vector<KnobLinkedDimension>
KnobHelper::getLinkedKnobs() const
{
    std::vector<KnobLinkedDimension> ret;

    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (!group || !group->isMemberLinked(this, i)) {
            continue;
        }
        std::vector<KnobLinkGroup::Member> members = group->getMembers();
        for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
            if (!it->linked || ((it->key == this) && (it->dimension == i))) {
                continue;
            }
            KnobIPtr knob = it->knob.lock();
            if (!knob) {
                continue;
            }
            KnobLinkedDimension d;
            d.dimension = i;
            d.knob = knob;
            d.otherDimension = it->dimension;
            ret.push_back(d);
        }
    }

    return ret;
}

void
KnobHelper::dissolveLinkGroupIfAlone(const KnobLinkGroupPtr& group)
{
    if (group->getLiveMembersCount() > 1) {
        return;
    }
    std::vector<KnobLinkGroup::Member> members = group->clearMembers();
    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        KnobIPtr knob = it->knob.lock();
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (!helper) {
            continue;
        }
        QMutexLocker k(&helper->_imp->linkGroupsMutex);
        if ((it->dimension < (int)helper->_imp->linkGroups.size()) && (helper->_imp->linkGroups[it->dimension] == group)) {
            helper->_imp->linkGroups[it->dimension].reset();
        }
    }
    notifyLinkMembers(members);
}

void
KnobHelper::notifyLinkGroupMembers(const KnobLinkGroupPtr& group)
{
    if (group) {
        notifyLinkMembers(group->getMembers());
    }
}

void
KnobHelper::notifyLinkMembers(const std::vector<KnobLinkGroup::Member>& members)
{
    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        KnobIPtr knob = it->knob.lock();
        KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (handler) {
            handler->s_linkChanged();
        }
        // A saved knob holds its link group, so a change of group or of being linked in it is an
        // edit of the knob even when no value changes.
        if (knob && GraphEditRecorder::isActive()) {
            GraphEditRecorder::onKnobContentChanged(knob.get());
        }
    }
}

void
KnobHelper::leaveLinkGroup(int dimension)
{
    KnobLinkGroupPtr group;
    {
        QMutexLocker k(&_imp->linkGroupsMutex);
        if ((dimension < 0) || (dimension >= (int)_imp->linkGroups.size())) {
            return;
        }
        group.swap(_imp->linkGroups[dimension]);
    }
    if (!group) {
        return;
    }
    group->removeMember(this, dimension);
    dissolveLinkGroupIfAlone(group);
    // This knob may be in its destructor: the caller notifies it if it must.
    notifyLinkGroupMembers(group);
}

void
KnobHelper::leaveAllLinkGroups()
{
    int nDims;
    {
        QMutexLocker k(&_imp->linkGroupsMutex);
        nDims = (int)_imp->linkGroups.size();
    }
    for (int i = 0; i < nDims; ++i) {
        leaveLinkGroup(i);
    }
}

/**
 * @brief Marks the curve setters this thread calls on a knob as link group writes while in scope.
 **/
class LinkCurveWriteMarker {
public:
    explicit LinkCurveWriteMarker(KnobHelperPrivate* imp)
        : _imp(imp)
    {
        QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
        _previous = _imp->linkCurveWriter;
        _imp->linkCurveWriter = QThread::currentThread();
    }

    ~LinkCurveWriteMarker()
    {
        QMutexLocker k(&_imp->mustCloneGuiCurvesMutex);
        _imp->linkCurveWriter = _previous;
    }

private:
    KnobHelperPrivate* _imp;
    QThread* _previous;
};

bool
KnobHelper::writeLinkCurveFrom(KnobI* state,
                               int dimension,
                               ValueChangedReasonEnum reason)
{
    if (!canAnimate()) {
        return false;
    }
    if (!_imp->holder.load(std::memory_order_acquire)) {
        // Nothing renders with a knob that has no holder, and the key setters need one.
        return cloneCurvesAndCheckIfChanged(state, true, dimension, 0);
    }
    LinkCurveWriteMarker marker(_imp.get());
    // While the holder renders, the curve setters write the GUI curve, which the render does not read,
    // and dequeueValuesSet() copies it to the internal curve afterwards: compare against that curve.
    CurvePtr thisCurve = _imp->shouldUseGuiCurve() ? getGuiCurve(ViewIdx(0), dimension) : getCurve(ViewIdx(0), dimension, true);
    if (!thisCurve) {
        return false;
    }
    CurvePtr stateCurve = state->getCurve(ViewIdx(0), 0, true);
    KeyFrameSet stateKeys;
    if (stateCurve) {
        stateKeys = stateCurve->getKeyFrames_mt_safe();
    }
    KeyFrameSet thisKeys = thisCurve->getKeyFrames_mt_safe();

    if (stateKeys.empty()) {
        if (thisKeys.empty()) {
            return false;
        }
        removeAnimationWithReason(ViewSpec::all(), dimension, reason);

        return true;
    }

    bool changed = false;
    for (KeyFrameSet::const_iterator it = thisKeys.begin(); it != thisKeys.end(); ++it) {
        KeyFrame k;
        if (!stateCurve->getKeyFrameWithTime(it->getTime(), &k)) {
            deleteValueAtTime(eCurveChangeReasonInternal, it->getTime(), ViewSpec::all(), dimension, false);
            changed = true;
        }
    }
    // An integer or boolean curve keeps whole values and constant interpolation whatever it is given.
    const bool clampedToIntegers = thisCurve->areKeyFramesValuesClampedToIntegers();
    const bool clampedToBooleans = thisCurve->areKeyFramesValuesClampedToBooleans();
    for (KeyFrameSet::const_iterator it = stateKeys.begin(); it != stateKeys.end(); ++it) {
        KeyFrame key = *it;
        if (clampedToIntegers) {
            key.setValue(std::floor(key.getValue() + 0.5));
        } else if (clampedToBooleans) {
            key.setValue(key.getValue() != 0. ? 1. : 0.);
        }
        KeyFrame existing;
        if (thisCurve->getKeyFrameWithTime(key.getTime(), &existing) && (existing.getValue() == key.getValue())) {
            if (clampedToIntegers || clampedToBooleans) {
                continue;
            }
            // The curve derives the tangents of the other interpolations itself.
            const KeyframeTypeEnum interp = key.getInterpolation();
            const bool userTangents = (interp == eKeyframeTypeFree) || (interp == eKeyframeTypeBroken);
            if ((existing.getInterpolation() == interp) && (!userTangents || ((existing.getLeftDerivative() == key.getLeftDerivative()) && (existing.getRightDerivative() == key.getRightDerivative()) && (existing.getLeftWeight() == key.getLeftWeight()) && (existing.getRightWeight() == key.getRightWeight())))) {
                continue;
            }
        }
        ignore_result(setKeyFrame(key, ViewSpec::all(), dimension, reason));
        changed = true;
    }

    return changed;
} // KnobHelper::writeLinkCurveFrom

bool
KnobHelper::adoptLinkGroupState(const KnobLinkGroupPtr& group,
                                int dimension,
                                double time,
                                ViewSpec view,
                                ValueChangedReasonEnum reason)
{
    KnobHelperPtr state = group->getStateKnob();
    bool changed = false;
    // Changes that no setter below evaluates.
    bool mustEvaluate = false;
    // Loaded once so the begin/end bracket stays on one holder.
    KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);

    if (holder) {
        holder->beginChanges();
    }

    if (supportsExpressions()) {
        bool hasRet = false;
        std::string expr = group->getExpression(&hasRet);
        if ((expr != getExpression(dimension)) || (!expr.empty() && (hasRet != isExpressionUsingRetVariable(dimension)))) {
            if (expr.empty()) {
                clearExpression(dimension, true);
            } else {
                try {
                    setExpression(dimension, expr, hasRet, false);
                } catch (...) {
                }
            }
            mustEvaluate = true;
        }
    }

    // A choice's active entry follows its index through onInternalValueChanged(), so it comes with the
    // value below. The other extra data (parametric curves, animated string values) has no setter that
    // defers while rendering; each is held behind its own lock, which the render's reads also take.
    if (!dynamic_cast<KnobChoice*>(this) && cloneExtraDataAndCheckIfChanged(state.get(), dimension, 0)) {
        mustEvaluate = true;
    }

    changed |= writeLinkCurveFrom(state.get(), dimension, reason);
    changed |= writeLinkValueFrom(state.get(), dimension, reason);

    if (mustEvaluate) {
        evaluateValueChange(dimension, time, view, reason);
    }

    if (holder) {
        holder->endChanges();
    }

    return changed || mustEvaluate;
} // KnobHelper::adoptLinkGroupState

void
KnobHelper::pushStateToLinkGroups(int dimension,
                                  double time,
                                  ViewSpec view,
                                  ValueChangedReasonEnum reason)
{
    std::vector<std::pair<int, KnobLinkGroupPtr>> groups;
    {
        QMutexLocker k(&_imp->linkGroupsMutex);
        for (int i = 0; i < (int)_imp->linkGroups.size(); ++i) {
            if (_imp->linkGroups[i] && ((dimension == -1) || (dimension == i))) {
                groups.push_back(std::make_pair(i, _imp->linkGroups[i]));
            }
        }
    }
    if (groups.empty()) {
        return;
    }

    for (std::size_t i = 0; i < groups.size(); ++i) {
        const int dim = groups[i].first;
        const KnobLinkGroupPtr& group = groups[i].second;
        if (!group->isMemberLinked(this, dim)) {
            continue;
        }
        KnobLinkGroup::SyncRequest request;
        request.knob = weak_from_this();
        request.dimension = dim;
        request.time = time;
        request.view = view;
        request.reason = reason;
        KnobLinkGroupSyncLocker locker(group, &request);
        if (!locker.isLocked()) {
            continue;
        }
        copyStateToLinkGroup(group, dim, time, view, reason);
    }
} // KnobHelper::pushStateToLinkGroups

void
KnobHelper::copyStateToLinkGroup(const KnobLinkGroupPtr& group,
                                 int dimension,
                                 double time,
                                 ViewSpec view,
                                 ValueChangedReasonEnum reason)
{
    // A button press changes no value, but must still reach the linked buttons.
    const bool alwaysEvaluate = dynamic_cast<KnobButton*>(this) != 0;

    group->getStateKnob()->copyLinkStateFrom(this, 0, dimension, false);
    group->setExpression(getExpression(dimension), isExpressionUsingRetVariable(dimension));

    std::vector<KnobLinkGroup::Member> members = group->getMembers();
    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        if (!it->linked || ((it->key == this) && (it->dimension == dimension))) {
            continue;
        }
        KnobIPtr knob = it->knob.lock();
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (!helper) {
            continue;
        }
        if (!helper->adoptLinkGroupState(group, it->dimension, time, view, eValueChangedReasonSlaveRefresh) && alwaysEvaluate) {
            helper->evaluateValueChangeInternal(it->dimension, time, view, eValueChangedReasonSlaveRefresh, reason);
        }
    }
}

void
KnobHelper::finishLinkGroupSync(const KnobLinkGroupPtr& group)
{
    KnobLinkGroup::SyncRequest next;

    while (group->endSync(&next)) {
        // Another thread's member changed while this thread copied the group's state: its change was
        // left to this thread, and goes to the group and the other members now.
        KnobIPtr knob = next.knob.lock();
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (helper && (helper->getLinkGroup(next.dimension) == group) && group->isMemberLinked(helper, next.dimension)) {
            helper->copyStateToLinkGroup(group, next.dimension, next.time, next.view, next.reason);
        }
        next = KnobLinkGroup::SyncRequest();
    }
}

bool
KnobHelper::linkDimensionTo(int dimension,
                            const KnobIPtr& other,
                            int otherDimension)
{
    KnobHelper* otherHelper = dynamic_cast<KnobHelper*>(other.get());

    if (!otherHelper || (dimension < 0) || (dimension >= getDimension()) || (otherDimension < 0) || (otherDimension >= other->getDimension())) {
        return false;
    }
    if ((otherHelper == this) && (otherDimension == dimension)) {
        return false;
    }

    KnobLinkGroupPtr group = other->getLinkGroup(otherDimension);
    if (group && !group->isMemberLinked(otherHelper, otherDimension)) {
        // other kept its own state when it unlinked: the link starts from that state, in a new group.
        otherHelper->leaveLinkGroup(otherDimension);
        group.reset();
    }

    KnobLinkGroupPtr current = getLinkGroup(dimension);
    if (current && (current == group) && group->isMemberLinked(this, dimension)) {
        return true;
    }
    if (current && (current != group)) {
        leaveLinkGroup(dimension);
    }

    if (!group) {
        group = KnobLinkGroup::create(other);
        if (!group) {
            return false;
        }
        group->getStateKnob()->copyLinkStateFrom(otherHelper, 0, otherDimension, false);
        group->setExpression(other->getExpression(otherDimension), other->isExpressionUsingRetVariable(otherDimension));
        group->addMember(other, otherDimension);
        otherHelper->setLinkGroupInternal(otherDimension, group);
    }
    group->addMember(shared_from_this(), dimension);
    setLinkGroupInternal(dimension, group);

    {
        // The knob's own changes while it adopts the group's state must not push back to the group.
        KnobLinkGroupSyncLocker locker(group);
        ignore_result(adoptLinkGroupState(group, dimension, getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited));
    }
    notifyLinkGroupMembers(group);

    return true;
} // KnobHelper::linkDimensionTo

bool
KnobHelper::linkTo(int thisDimension,
                   const KnobIPtr& other,
                   int otherDimension)
{
    if (!other || !isTypeCompatible(other)) {
        return false;
    }
    bool ret = false;
    if (thisDimension == -1) {
        int nDims = (otherDimension == -1) ? std::min(getDimension(), other->getDimension()) : getDimension();
        for (int i = 0; i < nDims; ++i) {
            ret |= linkDimensionTo(i, other, otherDimension == -1 ? i : otherDimension);
        }
    } else {
        ret = linkDimensionTo(thisDimension, other, otherDimension == -1 ? thisDimension : otherDimension);
    }

    return ret;
}

bool
KnobHelper::linkAsAlias(const KnobIPtr& other)
{
    if (!linkTo(-1, other, -1)) {
        return false;
    }
    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (group && group->isMemberLinked(this, i)) {
            group->setMemberAlias(this, i, true);
            notifyLinkGroupMembers(group);
        }
    }

    return true;
}

bool
KnobHelper::unlinkFromGroups()
{
    bool ret = false;

    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (group && !group->isPermanent() && group->isMemberLinked(this, i)) {
            group->setMemberLinked(this, i, false);
            notifyLinkGroupMembers(group);
            ret = true;
        }
    }

    return ret;
}

bool
KnobHelper::relinkToGroups()
{
    bool ret = false;

    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (!group || group->isMemberLinked(this, i)) {
            continue;
        }
        group->setMemberLinked(this, i, true);
        ret = true;
        {
            KnobLinkGroupSyncLocker locker(group);
            ignore_result(adoptLinkGroupState(group, i, getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited));
        }
        notifyLinkGroupMembers(group);
    }

    return ret;
}

void
KnobHelper::leaveLinkGroups(int dimension)
{
    // The badges and link lines of every node that shared a group with this knob change.
    NodesList affectedNodes;
    collectLinkGroupNodes(*this, dimension, &affectedNodes);
    bool left = false;

    for (int i = 0; i < getDimension(); ++i) {
        if (((dimension == -1) || (i == dimension)) && getLinkGroup(i)) {
            leaveLinkGroup(i);
            left = true;
        }
    }
    if (left && _signalSlotHandler) {
        _signalSlotHandler->s_linkChanged();
    }
    if (left) {
        if (GraphEditRecorder::isActive()) {
            GraphEditRecorder::onKnobContentChanged(this);
        }
        emitNodesLinksChanged(affectedNodes);
    }
}

namespace {

/*
 * The group the knob dimension a saved link group id names is in, when that group still has a member on
 * the project, or on an active node that is not one of the restored nodes: the group of the knob a copy
 * was made from. The id is "node.knob.dimension" or "node/track.knob.dimension", the node name fully
 * qualified, or "@project.knob.dimension" for a project knob.
 */
KnobLinkGroupPtr
findOriginalLinkGroup(const std::string& id,
                      const AppInstancePtr& app,
                      const NodesList& restoredNodes,
                      KnobHelperPtr* originalKnob)
{
    if (!app) {
        return KnobLinkGroupPtr();
    }
    const std::size_t dimensionDot = id.rfind('.');
    if ((dimensionDot == std::string::npos) || (dimensionDot == 0)) {
        return KnobLinkGroupPtr();
    }
    const std::size_t knobDot = id.rfind('.', dimensionDot - 1);
    if ((knobDot == std::string::npos) || (knobDot == 0)) {
        return KnobLinkGroupPtr();
    }
    int dimension = -1;
    try {
        dimension = std::stoi(id.substr(dimensionDot + 1));
    } catch (const std::exception&) {
        return KnobLinkGroupPtr();
    }
    const std::string knobName = id.substr(knobDot + 1, dimensionDot - knobDot - 1);
    const std::string owner = id.substr(0, knobDot);
    const std::size_t slash = owner.find('/');
    const std::string nodeName = owner.substr(0, slash);

    KnobIPtr knob;
    if (owner == kKnobLinkGroupProjectOwner) {
        ProjectPtr project = app->getProject();
        knob = project ? project->getKnobByName(knobName) : KnobIPtr();
    } else {
        NodePtr node = app->getNodeByFullySpecifiedName(nodeName);
        if (!node || (std::find(restoredNodes.begin(), restoredNodes.end(), node) != restoredNodes.end())) {
            return KnobLinkGroupPtr();
        }
        if (slash == std::string::npos) {
            knob = node->getKnobByName(knobName);
        } else {
            TrackerContextPtr tracker = node->getTrackerContext();
            TrackMarkerPtr marker = tracker ? tracker->getMarkerByName(owner.substr(slash + 1)) : TrackMarkerPtr();
            knob = marker ? marker->getKnobByName(knobName) : KnobIPtr();
        }
    }
    KnobHelperPtr helper = std::dynamic_pointer_cast<KnobHelper>(knob);
    if (!helper || (dimension < 0) || (dimension >= helper->getDimension())) {
        return KnobLinkGroupPtr();
    }
    KnobLinkGroupPtr group = helper->getLinkGroup(dimension);
    if (!group) {
        return KnobLinkGroupPtr();
    }

    // A group whose members are all deleted, or are all being restored, is not one to join.
    const std::vector<KnobLinkGroup::Member> members = group->getMembers();
    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        KnobIPtr member = it->knob.lock();
        NodePtr memberNode = linkMemberNode(member.get());
        const bool onProject = member && dynamic_cast<Project*>(member->getHolder());
        if (onProject || (memberNode && memberNode->isActivated() && (std::find(restoredNodes.begin(), restoredNodes.end(), memberNode) == restoredNodes.end()))) {
            *originalKnob = helper;

            return group;
        }
    }

    return KnobLinkGroupPtr();
} // findOriginalLinkGroup

} // anon namespace

void
KnobHelper::restoreLinkGroups(const NodesList& nodes,
                              bool joinExistingGroups,
                              const KnobsVec& otherKnobs)
{
    NodesList allNodes;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!*it) {
            continue;
        }
        allNodes.push_back(*it);
        NodeGroupPtr isGroup = std::dynamic_pointer_cast<NodeGroup>((*it)->getEffectInstance());
        if (isGroup) {
            isGroup->getNodes_recursive(allNodes, false);
        }
    }

    struct StoredMember {
        KnobHelperPtr knob;
        int dimension;
        bool linked;
        bool nodeLink;
    };
    std::map<std::string, std::vector<StoredMember>> stored;
    const auto takeStoredGroups = [&stored](const KnobsVec& knobs) {
        for (KnobsVec::const_iterator k = knobs.begin(); k != knobs.end(); ++k) {
            const std::vector<StoredLinkGroup> groups = (*k)->takeStoredLinkGroups();
            KnobHelperPtr helper = std::dynamic_pointer_cast<KnobHelper>(*k);
            if (!helper) {
                continue;
            }
            for (std::vector<StoredLinkGroup>::const_iterator g = groups.begin(); g != groups.end(); ++g) {
                StoredMember m;
                m.knob = helper;
                m.dimension = g->dimension;
                m.linked = g->linked;
                m.nodeLink = g->nodeLink;
                stored[g->id].push_back(m);
            }
        }
    };
    for (NodesList::const_iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
        KnobsVec knobs = (*it)->getKnobs();
        TrackerContextPtr tracker = (*it)->getTrackerContext();
        if (tracker) {
            std::vector<TrackMarkerPtr> markers;
            tracker->getAllMarkers(&markers);
            for (std::vector<TrackMarkerPtr>::const_iterator m = markers.begin(); m != markers.end(); ++m) {
                const KnobsVec markerKnobs = (*m)->getKnobs_mt_safe();
                knobs.insert(knobs.end(), markerKnobs.begin(), markerKnobs.end());
            }
        }
        takeStoredGroups(knobs);
    }
    // Every group is rebuilt once all of its members are collected, so a group is restored the same
    // whether a node knob or a project knob holds its first member.
    takeStoredGroups(otherKnobs);

    // Knob link changes do not emit Node::linksChanged(): the nodes that gained links are told at the end.
    NodesList linkedNodes;
    for (std::map<std::string, std::vector<StoredMember>>::const_iterator it = stored.begin(); it != stored.end(); ++it) {
        const std::vector<StoredMember>& members = it->second;

        // Copies join the group of the knobs they were copied from while it is still there.
        KnobHelperPtr anchorKnob;
        const StoredMember* anchor = 0;
        KnobLinkGroupPtr group;
        if (joinExistingGroups) {
            const AppInstancePtr app = members.front().knob->getHolder() ? members.front().knob->getHolder()->getApp() : AppInstancePtr();
            group = findOriginalLinkGroup(it->first, app, allNodes, &anchorKnob);
        }
        if (!group && (members.size() < 2)) {
            // Its other members were not saved with it (a single copied node, a preset): nothing to link to.
            continue;
        }
        if (!group) {
            // A preset or user knobs restored onto knobs that kept their groups leaves those groups alone.
            const KnobLinkGroupPtr current = members.front().knob->getLinkGroup(members.front().dimension);
            bool together = (bool)current;
            for (std::size_t i = 1; together && i < members.size(); ++i) {
                together = (members[i].knob->getLinkGroup(members[i].dimension) == current);
            }
            if (together) {
                continue;
            }
        }

        // A member an alias was restored onto already is in the group that alias forms, which holds the
        // state the alias restored: the other members join that group, whichever was restored first.
        std::size_t anchorIndex = members.size();
        for (std::size_t i = 0; !group && i < members.size(); ++i) {
            KnobLinkGroupPtr g = members[i].knob->getLinkGroup(members[i].dimension);
            if (g && g->isPermanent()) {
                anchorIndex = i;
                group = g;
            }
        }
        if (!group) {
            // The group starts from the state of a member that was linked when saved; unlinked members
            // keep their own state, as they did when saved.
            anchorIndex = 0;
            for (std::size_t i = 0; i < members.size(); ++i) {
                if (members[i].linked) {
                    anchorIndex = i;
                    break;
                }
            }
            const StoredMember& seed = members[anchorIndex];
            group = KnobLinkGroup::create(seed.knob);
            if (!group) {
                continue;
            }
            group->getStateKnob()->copyLinkStateFrom(seed.knob.get(), 0, seed.dimension, false);
            group->setExpression(seed.knob->getExpression(seed.dimension), seed.knob->isExpressionUsingRetVariable(seed.dimension));
        }
        if (anchorIndex < members.size()) {
            anchor = &members[anchorIndex];
            anchorKnob = anchor->knob;
        }

        std::vector<const StoredMember*> joined;
        for (std::size_t i = 0; i < members.size(); ++i) {
            const StoredMember& m = members[i];
            if ((&m != anchor) && !m.knob->isTypeCompatible(anchorKnob)) {
                continue;
            }
            const KnobLinkGroupPtr memberGroup = m.knob->getLinkGroup(m.dimension);
            if (memberGroup && (memberGroup != group) && memberGroup->isPermanent()) {
                // Leaving it would break the alias that made it permanent.
                continue;
            }
            NodePtr node = linkMemberNode(m.knob.get());
            if (node && (std::find(linkedNodes.begin(), linkedNodes.end(), node) == linkedNodes.end())) {
                linkedNodes.push_back(node);
            }
            if (memberGroup == group) {
                group->setMemberNodeLink(m.knob.get(), m.dimension, m.nodeLink);
                continue;
            }
            m.knob->leaveLinkGroup(m.dimension);
            group->addMember(m.knob, m.dimension);
            group->setMemberLinked(m.knob.get(), m.dimension, m.linked);
            group->setMemberNodeLink(m.knob.get(), m.dimension, m.nodeLink);
            m.knob->setLinkGroupInternal(m.dimension, group);
            joined.push_back(&m);
        }
        if (group->getLiveMembersCount() < 2) {
            dissolveLinkGroupIfAlone(group);
            continue;
        }

        {
            // The members' own changes while they adopt the group's state must not push back to the group.
            KnobLinkGroupSyncLocker locker(group);
            for (std::size_t i = 0; i < joined.size(); ++i) {
                if (joined[i]->linked && (joined[i] != anchor)) {
                    ignore_result(joined[i]->knob->adoptLinkGroupState(group, joined[i]->dimension, joined[i]->knob->getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited));
                }
            }
        }
        notifyLinkGroupMembers(group);
    }

    for (NodesList::const_iterator it = linkedNodes.begin(); it != linkedNodes.end(); ++it) {
        (*it)->emitLinksChanged(NodesList());
    }
} // KnobHelper::restoreLinkGroups

KnobsVec
KnobHelper::getAliasesOfThis() const
{
    KnobsVec ret;

    for (int i = 0; i < getDimension(); ++i) {
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (!group || !group->isPermanent()) {
            continue;
        }
        std::vector<KnobLinkGroup::Member> members = group->getMembers();
        for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
            KnobIPtr knob = it->knob.lock();
            if (knob && (knob.get() != this) && (knob->getAliasMaster().get() == this) && (std::find(ret.begin(), ret.end(), knob) == ret.end())) {
                ret.push_back(knob);
            }
        }
    }

    return ret;
}

int
KnobI::getPasteSourceDimension(int dimension,
                               int targetDimension,
                               int fromDimension,
                               int fromDimensionCount)
{
    if (fromDimension != -1) {
        return fromDimension;
    }
    if (fromDimensionCount == 1) {
        return 0;
    }
    if (dimension < fromDimensionCount) {
        return dimension;
    }

    return (targetDimension == -1) ? -1 : 0;
}

bool
KnobI::isAliasKnob(const KnobI* knob)
{
    if (!knob) {
        return false;
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (knob->isLinkPermanent(i)) {
            return true;
        }
    }

    return false;
}

bool
KnobHelper::pasteFrom(const KnobIPtr& other,
                      KnobClipBoardType type,
                      int fromDimension,
                      int targetDimension)
{
    if (!other || !KnobI::areTypesCompatibleForSlave(other.get(), this)) {
        return false;
    }
    if ((type == eKnobClipBoardTypeCopyLink) && isAliasKnob(other.get())) {
        return false;
    }
    if ((type == eKnobClipBoardTypeCopyAnim) && !isAnimationEnabled()) {
        return false;
    }
    if ((fromDimension < -1) || (fromDimension >= other->getDimension()) || (targetDimension < -1) || (targetDimension >= getDimension())) {
        return false;
    }

    KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(this);
    KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(this);
    KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(this);
    KnobStringBase* isString = dynamic_cast<KnobStringBase*>(this);
    KnobIntBase* isFromInt = dynamic_cast<KnobIntBase*>(other.get());
    KnobBoolBase* isFromBool = dynamic_cast<KnobBoolBase*>(other.get());
    KnobDoubleBase* isFromDouble = dynamic_cast<KnobDoubleBase*>(other.get());
    KnobStringBase* isFromString = dynamic_cast<KnobStringBase*>(other.get());

    bool ret = false;
    beginChanges();
    for (int i = 0; i < getDimension(); ++i) {
        if ((targetDimension != -1) && (i != targetDimension)) {
            continue;
        }
        const int src = getPasteSourceDimension(i, targetDimension, fromDimension, other->getDimension());
        if (src == -1) {
            continue;
        }
        // The expression would overwrite a pasted value or curve at once.
        if ((type != eKnobClipBoardTypeCopyLink) && !getExpression(i).empty()) {
            continue;
        }
        // Passed so that an animated target gets a key at the current frame, as a typed value does.
        KeyFrame newKey;
        switch (type) {
        case eKnobClipBoardTypeCopyAnim: {
            CurvePtr fromCurve = other->getCurve(ViewIdx(0), src);
            if (fromCurve) {
                cloneCurve(ViewIdx(0), i, *fromCurve);
                ret = true;
            }
            break;
        }
        case eKnobClipBoardTypeCopyValue: {
            if (isInt && isFromInt) {
                isInt->setValue(isFromInt->getValue(src), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else if (isInt && isFromDouble) {
                isInt->setValue((int)std::floor(isFromDouble->getValue(src) + 0.5), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else if (isDouble && isFromDouble) {
                isDouble->setValue(isFromDouble->getValue(src), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else if (isDouble && isFromInt) {
                isDouble->setValue((double)isFromInt->getValue(src), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else if (isBool && isFromBool) {
                isBool->setValue(isFromBool->getValue(src), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else if (isString && isFromString) {
                isString->setValue(isFromString->getValue(src), ViewIdx(0), i, eValueChangedReasonNatronInternalEdited, &newKey);
            } else {
                break;
            }
            ret = true;
            break;
        }
        case eKnobClipBoardTypeCopyLink: {
            if (!isLinkPermanent(i) && linkTo(i, other, src)) {
                ret = true;
            }
            break;
        }
        } // switch
    }
    endChanges();

    return ret;
} // KnobHelper::pasteFrom

bool
KnobHelper::setKnobAsAliasOfThis(const KnobIPtr& master,
                                 bool doAlias)
{
    // Sanity check
    if (!master || (master->getDimension() != getDimension()) || (master->typeName() != typeName())) {
        return false;
    }

    /*
       For choices, copy exactly the menu entries because they have to be the same
     */
    if (doAlias) {
        master->onKnobAboutToAlias(shared_from_this());
    }
    // Set first, so that getAliasesOfThis() finds this knob when the link notifies its members.
    {
        QWriteLocker k(&_imp->mastersMutex);
        if (doAlias) {
            _imp->slaveForAlias = master;
        } else {
            _imp->slaveForAlias.reset();
        }
    }
    beginChanges();
    for (int i = 0; i < getDimension(); ++i) {
        if (isSlave(i)) {
            unSlave(i, false);
        }
    }
    bool ok = true;
    if (doAlias) {
        ok = linkAsAlias(master);
    } else {
        for (int i = 0; i < getDimension(); ++i) {
            KnobLinkGroupPtr group = getLinkGroup(i);
            if (group && group->isPermanent() && group->hasMember(master.get(), i)) {
                leaveLinkGroups(i);
            }
        }
    }
    if (ok) {
        for (int i = 0; i < getDimension(); ++i) {
            master->setDimensionName(i, getDimensionName(i));
        }
        handleSignalSlotsForAliasLink(master, doAlias);
    }

    endChanges();

    if (!ok) {
        QWriteLocker k(&_imp->mastersMutex);
        _imp->slaveForAlias.reset();
    }

    return ok;
}

KnobIPtr
KnobHelper::getAliasMaster() const
{
    QReadLocker k(&_imp->mastersMutex);

    return _imp->slaveForAlias;
}

void
KnobI::appendContentHash(ContentHasher& h) const
{
    h.appendU64(getContentHash());
}

U64
KnobHelper::getContentHash() const
{
    ContentHasher h;
    const int nDims = getDimension();

    h.appendI64(nDims);
    for (int i = 0; i < nDims; ++i) {
        h.appendU64(getDimensionContentHash(i));
    }
    appendUnmemoizedContentHash(h);

    return h.finalize();
}

namespace {
// Calls whose result changes between runs or machines without any knob changing. "frame" and the
// time argument are deliberately absent: a content hash is time-independent.
const char* const kVolatileExpressionTokens[] = {
    "random", "time.", "datetime", "os.", "sys.", "open(", "uuid", "getpass", "subprocess", "socket"
};

bool
expressionIsVolatile(const std::string& expr)
{
    for (const char* token : kVolatileExpressionTokens) {
        if (expr.find(token) != std::string::npos) {
            return true;
        }
    }

    return false;
}
} // namespace

U64
KnobHelper::getDimensionContentHash(int dimension) const
{
    ContentHashPass pass;

    return getDimensionContentHashRecursive(dimension, pass);
}

U64
KnobHelper::getDimensionContentHashRecursive(int dimension,
                                             ContentHashPass& pass) const
{
    if ((dimension < 0) || (dimension >= getDimension())) {
        return 0;
    }
    // Memoised here rather than below the override, so an entry always holds the hash with the
    // override folded in.
    const std::pair<const KnobHelper*, int> key(this, dimension);
    const std::map<std::pair<const KnobHelper*, int>, U64>::const_iterator found = pass.finished.find(key);
    if (found != pass.finished.end()) {
        return found->second;
    }
    const U64 markersBefore = pass.cycleMarkers;

    // The override wins over the link and everything else, but before it has a value the knob
    // reads as without it, so what lies below still counts.
    U64 hash;
    const KnobValueOverridePtr valueOverride = getValueOverride(dimension);
    if (valueOverride) {
        ContentHasher h;
        h.appendBool(true);
        valueOverride->appendContentHash(h);
        if (valueOverride->isAdditive()) {
            h.appendBool(true);
        }
        h.appendU64(getDimensionContentHashBelowOverride(dimension, pass));
        hash = h.finalize();
    } else {
        hash = getDimensionContentHashBelowOverride(dimension, pass);
    }

    // A walk that met no cycle marker reached no knob on the path, so its result holds on any
    // path and is kept for the rest of the pass: without it, a chain whose knobs each read the
    // previous ones twice is walked once per path through it.
    if (pass.cycleMarkers == markersBefore) {
        pass.finished[key] = hash;
    }

    return hash;
}

U64
KnobHelper::getDimensionContentHashBelowOverride(int dimension,
                                                 ContentHashPass& pass) const
{
    std::pair<int, KnobIPtr> master = getMaster(dimension);
    if (master.second && (master.first >= 0) && (master.first < master.second->getDimension())) {
        const KnobHelper* masterHelper = dynamic_cast<const KnobHelper*>(master.second.get());
        if (masterHelper) {
            return masterHelper->getDimensionContentHashRecursive(master.first, pass);
        }

        return master.second->getDimensionContentHash(master.first);
    }

    const U64 own = getOwnDimensionContentHash(dimension);

    std::list<std::pair<KnobIWPtr, int>> dependencies;
    std::list<NodeWPtr> metadataDependencies;
    std::vector<NodeWPtr> curveSources;
    bool isVolatile;
    {
        QMutexLocker k(&_imp->expressionMutex);
        const Expr& expr = _imp->expressions[dimension];
        // Without an expression, the dependencies are the project variables a driver falls back
        // to and the reads of a read dependency source.
        const std::string& source = expr.originalExpression.empty() ? expr.readDependencyExpression : expr.originalExpression;
        if (source.empty() && expr.dependencies.empty()) {
            return own;
        }
        dependencies = expr.dependencies;
        metadataDependencies = expr.metadataDependencies;
        for (const Expr::CurveRead& read : expr.curveReads) {
            curveSources.push_back(read.source);
        }
        isVolatile = !source.empty() && expressionIsVolatile(source);
    }
    if (dependencies.empty() && metadataDependencies.empty() && curveSources.empty() && !isVolatile) {
        return own;
    }

    // A knob reached again while its own hash is being built closes a cycle; a fixed marker keeps
    // the result deterministic. Removing the entry on the way out keeps shared dependencies exact.
    const std::pair<const KnobHelper*, int> key(this, dimension);
    if (!pass.path.insert(key).second) {
        ++pass.cycleMarkers;

        return 1;
    }

    ContentHasher h;
    h.appendU64(own);
    h.appendBool(isVolatile);
    if (isVolatile) {
        h.appendSessionSalt();
    }
    for (std::list<std::pair<KnobIWPtr, int>>::const_iterator it = dependencies.begin(); it != dependencies.end(); ++it) {
        KnobIPtr dep = it->first.lock();
        if (!dep) {
            h.appendBool(false);
            continue;
        }
        h.appendBool(true);
        h.appendI64(it->second);
        const KnobHelper* depHelper = dynamic_cast<const KnobHelper*>(dep.get());
        // -1 reads every dimension (a whole-value get(), a project variable read through rfv).
        const int firstDim = (it->second < 0) ? 0 : it->second;
        const int endDim = (it->second < 0) ? dep->getDimension() : (it->second + 1);
        for (int d = firstDim; d < endDim; ++d) {
            h.appendU64(depHelper ? depHelper->getDimensionContentHashRecursive(d, pass)
                                  : dep->getDimensionContentHash(d));
        }
    }
    // A node's metadata is a function of its hash, and of its revision when it changes under the
    // same hash. The holder's own node hash is left out: it folds this one in, and its metadata
    // already follows the rest of its hash. A revision only counts within this session.
    const NodePtr holderNode = _imp->pinHolderNode();
    for (std::list<NodeWPtr>::const_iterator it = metadataDependencies.begin(); it != metadataDependencies.end(); ++it) {
        NodePtr source = it->lock();
        h.appendBool(bool(source));
        if (!source) {
            continue;
        }
        const U64 revision = source->getMetadataRevision();
        h.appendU64(revision);
        if (revision != 0) {
            h.appendSessionSalt();
        }
        if (source != holderNode) {
            h.appendU64(source->getHashValue());
        }
    }
    // The set read is the pinned one, never the node's current hash, so that the value an
    // evaluation reads and the hash it is kept under come from the same cook.
    for (const NodeWPtr& weakSource : curveSources) {
        const NodePtr source = weakSource.lock();
        const AppInstancePtr app = source ? source->getApp() : AppInstancePtr();
        const CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;
        h.appendBool(bool(pins));
        if (!pins) {
            continue;
        }
        const CurveNetReadPins::PinConstPtr pin = pins->pin(source);
        h.appendU64(pin->cookHash);
        h.appendU64(pin->serial);
    }
    pass.path.erase(key);

    return h.finalize();
}

namespace {
// The low bits count writes in flight, the rest count writes begun. One word, so a single load
// sees both at the same instant.
const U64 kContentWritesInFlightMask = (U64(1) << 24) - 1;
const U64 kContentWriteBegun = U64(1) << 24;

std::atomic<U64>&
contentWriteState()
{
    static std::atomic<U64> state(0);

    return state;
}

// A write open on the waiting thread cannot end while that thread waits.
thread_local int tContentWritesOpenHere = 0;
}

KnobContentWrite::KnobContentWrite()
    : _open(true)
{
    contentWriteState().fetch_add(kContentWriteBegun + 1);
    ++tContentWritesOpenHere;
}

KnobContentWrite::~KnobContentWrite()
{
    finish();
}

void
KnobContentWrite::finish()
{
    if (_open) {
        _open = false;
        contentWriteState().fetch_sub(1);
        --tContentWritesOpenHere;
    }
}

U64
KnobContentWrite::snapshot()
{
    return contentWriteState().load();
}

bool
KnobContentWrite::isSettled(U64 snapshot)
{
    return ((snapshot & kContentWritesInFlightMask) == 0) && (contentWriteState().load() == snapshot);
}

bool
KnobContentWrite::noneInFlight()
{
    return (contentWriteState().load() & kContentWritesInFlightMask) == 0;
}

bool
KnobContentWrite::awaitNoneInFlight(U64 limitMicroseconds)
{
    if (noneInFlight()) {
        return true;
    }
    if (tContentWritesOpenHere > 0) {
        return false;
    }
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(limitMicroseconds);
    for (;;) {
        std::this_thread::yield();
        if (noneInFlight()) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
    }
}

namespace {
std::atomic<bool> contentInvalidationHookOn(false);

struct ContentInvalidationHookSlot {
    std::mutex mutex;
    std::shared_ptr<const KnobHelper::ContentInvalidationHook> hook;
};

// Deliberately leaked, so a write during static destruction finds it.
ContentInvalidationHookSlot&
contentInvalidationHookSlot()
{
    static ContentInvalidationHookSlot* slot = new ContentInvalidationHookSlot;

    return *slot;
}
}

void
KnobHelper::setContentInvalidationHookForTesting(const ContentInvalidationHook& hook)
{
    ContentInvalidationHookSlot& slot = contentInvalidationHookSlot();
    std::lock_guard<std::mutex> l(slot.mutex);

    slot.hook = hook ? std::make_shared<const ContentInvalidationHook>(hook) : std::shared_ptr<const ContentInvalidationHook>();
    contentInvalidationHookOn.store(bool(hook));
}

namespace {
thread_local PluginEditsDeferral* tPluginEditsDeferral = NULL;
}

PluginEditsDeferral::PluginEditsDeferral()
    : _previous(tPluginEditsDeferral)
    , _refused(0)
{
    tPluginEditsDeferral = this;
}

PluginEditsDeferral::~PluginEditsDeferral()
{
    tPluginEditsDeferral = _previous;
}

bool
PluginEditsDeferral::refuse()
{
    if (!tPluginEditsDeferral) {
        return false;
    }
    ++tPluginEditsDeferral->_refused;

    return true;
}

void
KnobHelper::invalidateContentHash()
{
    if (contentInvalidationHookOn.load(std::memory_order_relaxed)) {
        std::shared_ptr<const ContentInvalidationHook> hook;
        {
            ContentInvalidationHookSlot& slot = contentInvalidationHookSlot();
            std::lock_guard<std::mutex> l(slot.mutex);
            hook = slot.hook;
        }
        // Called unlocked: a hook may hold this thread while others write knobs.
        if (hook) {
            (*hook)(this);
        }
    }
    _imp->contentGeneration.fetch_add(1, std::memory_order_acq_rel);
    if (_imp->contentGenerationObserver) {
        _imp->contentGenerationObserver->fetch_add(1, std::memory_order_acq_rel);
    }
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    KnobHolder* holder = held.holder;
    if (holder) {
        holder->bumpKnobsContentGeneration(this);
        if (GraphEditRecorder::isActive()) {
            GraphEditRecorder::onKnobContentChanged(this);
        }
    }

    // A knob reading this one through an expression or a master link hashes it live, so its
    // holder's generation stays put; the holder is told directly, and so on down the chain.
    KnobI::ListenerDimsMap listeners;
    getListeners(listeners);
    if (listeners.empty()) {
        return;
    }
    std::set<const KnobI*> visited;
    visited.insert(this);
    std::vector<KnobIPtr> toVisit;
    for (;;) {
        for (KnobI::ListenerDimsMap::const_iterator it = listeners.begin(); it != listeners.end(); ++it) {
            KnobIPtr listener = it->first.lock();
            if (listener && visited.insert(listener.get()).second) {
                toVisit.push_back(listener);
            }
        }
        if (toVisit.empty()) {
            break;
        }
        KnobIPtr listener = toVisit.back();
        toVisit.pop_back();
        const KnobHelper* listenerHelper = dynamic_cast<const KnobHelper*>(listener.get());
        KnobHolderPtr listenerPin;
        KnobHolder* listenerHolder = listenerHelper ? listenerHelper->pinHolder(&listenerPin) : 0;
        if (listenerHolder) {
            listenerHolder->onKnobContentChanged(listener.get());
        }
        listeners.clear();
        listener->getListeners(listeners);
    }
}

void
KnobHelper::recordHeldWrite()
{
    if (_imp->holder.load(std::memory_order_acquire) && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobContentChanged(this);
    }
}

namespace {

// The reads of an expression scan, fixed once made, widened when asked by what the project
// variables they name read in turn. A change of the scan replaces the source; a change of a
// variable's expression or of the project's declarations invalidates the reads.
class RFVExpressionReadSource
    : public ContextReadSource {
public:
    RFVExpressionReadSource(const RenderContextReadSet& reads,
                            const ProjectWPtr& project)
        : _reads(reads)
        , _project(project)
    {
    }

    virtual void appendContextReads(RenderContextReadSet* reads) const OVERRIDE FINAL
    {
        RenderContextReadSet own = _reads;
        const ProjectPtr project = _project.lock();
        if (project) {
            RFV::appendProjectVariableReads(*project, &own);
        }
        reads->merge(own);
    }

private:
    const RenderContextReadSet _reads;
    const ProjectWPtr _project;
};

bool
isPythonBlank(char c)
{
    return (c == ' ') || (c == '\t');
}

std::size_t
skipPythonBlanks(const std::string& str,
                 std::size_t pos)
{
    while ((pos < str.size()) && isPythonBlank(str[pos])) {
        ++pos;
    }

    return pos;
}

// Whether the code at pos is name itself: not part of a longer identifier, nor an attribute of
// another object.
bool
isBareNameAt(const std::string& expression,
             const std::vector<bool>& code,
             std::size_t pos,
             std::size_t size)
{
    const std::size_t after = pos + size;
    if (!code[pos] || ((pos > 0) && isIdentifierCharacter(expression[pos - 1])) || ((after < expression.size()) && isIdentifierCharacter(expression[after]))) {
        return false;
    }
    std::size_t before = pos;
    while ((before > 0) && isPythonBlank(expression[before - 1])) {
        --before;
    }

    return !((before > 0) && (expression[before - 1] == '.') && code[before - 1]);
}

// The attribute read at pos, as in .<attribute>, and the position after it; npos if there is
// none.
std::size_t
attributeAt(const std::string& expression,
            const std::vector<bool>& code,
            std::size_t pos,
            std::string* attribute)
{
    const std::size_t n = expression.size();
    const std::size_t dot = skipPythonBlanks(expression, pos);
    if ((dot >= n) || !code[dot] || (expression[dot] != '.')) {
        return std::string::npos;
    }
    const std::size_t begin = skipPythonBlanks(expression, dot + 1);
    std::size_t end = begin;
    while ((end < n) && isIdentifierCharacter(expression[end])) {
        ++end;
    }
    if ((end == begin) || std::isdigit((unsigned char)expression[begin])) {
        return std::string::npos;
    }
    *attribute = expression.substr(begin, end - begin);

    return end;
}

bool
readsLoopVariables(const RenderContextReadSet& reads)
{
    if (reads.readsAll()) {
        return true;
    }
    static const std::string kLoopsPrefix("loops.");
    for (const RenderContextName& name : reads.names()) {
        if ((name.ns == RenderContextName::loop(std::string()).ns) || (name.ns.compare(0, kLoopsPrefix.size(), kLoopsPrefix) == 0)) {
            return true;
        }
    }

    return false;
}
} // anonymous namespace

RenderContextReadSet
KnobHelper::getRFVExpressionReads(const std::string& expression)
{
    static const std::string kRFV("rfv");
    static const std::string kLoop("loop");
    static const std::string kLoops("loops");
    static const std::string kUdim("udim");
    RenderContextReadSet reads;
    const std::vector<bool> code = pythonCodeMask(expression);
    const std::size_t n = expression.size();

    for (std::size_t pos = expression.find(kRFV); pos != std::string::npos; pos = expression.find(kRFV, pos + 1)) {
        if (!isBareNameAt(expression, code, pos, kRFV.size())) {
            continue;
        }
        const std::size_t after = pos + kRFV.size();
        std::string attribute;
        if (attributeAt(expression, code, after, &attribute) != std::string::npos) {
            // rfv.<name>
            reads.add(RenderContextName::plain(attribute));
            continue;
        }
        std::size_t i = skipPythonBlanks(expression, after);
        if ((i < n) && code[i] && ((expression[i] == '(') || (expression[i] == '['))) {
            // rfv('<name>') or rfv['<name>'], with either quote, and a plain literal only: a
            // prefixed, triple-quoted or escaped string, a second argument or a computed key
            // makes the name unknown.
            const char close = (expression[i] == '(') ? ')' : ']';
            const std::size_t open = skipPythonBlanks(expression, i + 1);
            if ((open < n) && ((expression[open] == '\'') || (expression[open] == '"'))) {
                const char quote = expression[open];
                std::size_t end = open + 1;
                while ((end < n) && (expression[end] != quote) && (expression[end] != '\\') && (expression[end] != '\n')) {
                    ++end;
                }
                if ((end < n) && (expression[end] == quote)) {
                    const std::size_t closing = skipPythonBlanks(expression, end + 1);
                    if ((closing < n) && code[closing] && (expression[closing] == close)) {
                        reads.add(RenderContextName::plain(expression.substr(open + 1, end - open - 1)));
                        continue;
                    }
                }
            }
        }
        // Any other use, such as passing the object on or reading a computed name, may read
        // any variable.
        reads.setReadsAll();

        return reads;
    }

    // loop.<variable>; any other use of loop may read any of its variables.
    for (std::size_t pos = expression.find(kLoop); pos != std::string::npos; pos = expression.find(kLoop, pos + 1)) {
        if (!isBareNameAt(expression, code, pos, kLoop.size())) {
            continue;
        }
        std::string variable;
        if (attributeAt(expression, code, pos + kLoop.size(), &variable) != std::string::npos) {
            reads.add(RenderContextName::loop(variable));
        } else {
            for (const std::string& name : LoopBlocks::allVariables()) {
                reads.add(RenderContextName::loop(name));
            }
        }
    }

    // loops.<name>.<variable>, or every variable of loops.<name>; any other use of loops may
    // read any loop's.
    for (std::size_t pos = expression.find(kLoops); pos != std::string::npos; pos = expression.find(kLoops, pos + 1)) {
        if (!isBareNameAt(expression, code, pos, kLoops.size())) {
            continue;
        }
        std::string loopName;
        const std::size_t afterName = attributeAt(expression, code, pos + kLoops.size(), &loopName);
        if (afterName == std::string::npos) {
            reads.setReadsAll();

            return reads;
        }
        std::string variable;
        if (attributeAt(expression, code, afterName, &variable) != std::string::npos) {
            reads.add(RenderContextName::loops(loopName, variable));
        } else {
            for (const std::string& name : LoopBlocks::allVariables()) {
                reads.add(RenderContextName::loops(loopName, name));
            }
        }
    }

    // udim.<variable>; any other use of udim may read the tile.
    for (std::size_t pos = expression.find(kUdim); pos != std::string::npos; pos = expression.find(kUdim, pos + 1)) {
        if (!isBareNameAt(expression, code, pos, kUdim.size())) {
            continue;
        }
        std::string variable;
        if (attributeAt(expression, code, pos + kUdim.size(), &variable) != std::string::npos) {
            reads.add(RenderContextName(RenderContextName::udimTile().ns, variable));
        } else {
            reads.add(RenderContextName::udimTile());
        }
    }

    return reads;
} // KnobHelper::getRFVExpressionReads

RenderContextReadSet
KnobHelper::getRFVReadSet() const
{
    QMutexLocker k(&_imp->rfvReadsMutex);

    return _imp->rfvReads;
}

void
KnobHelper::refreshRFVReads()
{
    std::vector<std::string> expressions;
    {
        QMutexLocker k(&_imp->expressionMutex);
        for (std::size_t i = 0; i < _imp->expressions.size(); ++i) {
            const Expr& expr = _imp->expressions[i];
            // A read dependency source, evaluated by the holder, reads the context as an expression would.
            const std::string& source = expr.originalExpression.empty() ? expr.readDependencyExpression : expr.originalExpression;
            if (!source.empty()) {
                expressions.push_back(source);
            }
        }
    }
    RenderContextReadSet reads;
    for (const std::string& expression : expressions) {
        reads.merge(getRFVExpressionReads(expression));
    }

    ContextReadSourcePtr previous;
    ContextReadSourcePtr source;
    {
        QMutexLocker k(&_imp->rfvReadsMutex);
        if (reads == _imp->rfvReads) {
            return;
        }
        _imp->rfvReads = reads;
        previous = _imp->rfvReadSource;
        if (!reads.empty()) {
            KnobHolder* holder = _imp->holder.load(std::memory_order_acquire);
            const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
            source = std::make_shared<RFVExpressionReadSource>(reads, app ? ProjectWPtr(app->getProject()) : ProjectWPtr());
        }
        _imp->rfvReadSource = source;
    }
    if (previous) {
        removeContextReadSource(previous);
    }
    if (source) {
        addContextReadSource(source);
    }
}

void
KnobHelper::refreshRFVListeners()
{
    if (!_imp->holder.load(std::memory_order_acquire)) {
        return;
    }
    std::vector<std::pair<int, std::string>> expressions;
    {
        QMutexLocker k(&_imp->expressionMutex);
        for (std::size_t i = 0; i < _imp->expressions.size(); ++i) {
            const Expr& expr = _imp->expressions[i];
            const std::string& source = expr.originalExpression.empty() ? expr.readDependencyExpression : expr.originalExpression;
            if (!source.empty()) {
                expressions.push_back(std::make_pair((int)i, source));
            }
        }
    }
    for (const std::pair<int, std::string>& expression : expressions) {
        _imp->registerRFVListeners(expression.first, expression.second);
    }
    if (hasDrivers()) {
        for (int i = 0; i < getDimension(); ++i) {
            _imp->registerDriverRFVListeners(i);
        }
    }
}

void
KnobHelper::setContentGenerationObserver(const std::shared_ptr<std::atomic<U64>>& generation)
{
    _imp->contentGenerationObserver = generation;
}

void
KnobHelper::setItemOwner(const std::weak_ptr<KnobItemOwner>& owner)
{
    QMutexLocker k(&_imp->itemOwnerMutex);
    _imp->itemOwner = owner;
}

std::shared_ptr<KnobItemOwner>
KnobHelper::getItemOwner(const KnobI* knob)
{
    if (const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(knob)) {
        QMutexLocker k(&helper->_imp->itemOwnerMutex);
        if (const std::shared_ptr<KnobItemOwner> owner = helper->_imp->itemOwner.lock()) {
            return owner;
        }
    }
    KnobHolder* const holder = knob ? knob->getHolder() : 0;
    if (!dynamic_cast<KnobItemOwner*>(holder)) {
        return std::shared_ptr<KnobItemOwner>();
    }

    return std::dynamic_pointer_cast<KnobItemOwner>(holder->getLifetimeReference().lock());
}

void
KnobHelper::addContextReadSource(const ContextReadSourcePtr& source)
{
    if (!source) {
        return;
    }
    {
        QMutexLocker k(&_imp->contextReadSourcesMutex);
        _imp->contextReadSources.push_back(source);
        _imp->hasContextReadSources.store(true);
    }
    invalidateRenderContextReads();
}

void
KnobHelper::removeContextReadSource(const ContextReadSourcePtr& source)
{
    {
        QMutexLocker k(&_imp->contextReadSourcesMutex);
        std::vector<ContextReadSourcePtr>& sources = _imp->contextReadSources;
        std::vector<ContextReadSourcePtr>::iterator it = std::find(sources.begin(), sources.end(), source);
        if (it == sources.end()) {
            return;
        }
        sources.erase(it);
        _imp->hasContextReadSources.store(!sources.empty());
    }
    invalidateRenderContextReads();
}

bool
KnobHelper::hasContextReadSources() const
{
    return _imp->hasContextReadSources.load();
}

RenderContextReadSet
KnobHelper::getContextReadSet() const
{
    RenderContextReadSet reads;

    if (!_imp->hasContextReadSources.load()) {
        return reads;
    }
    std::vector<ContextReadSourcePtr> sources;
    {
        QMutexLocker k(&_imp->contextReadSourcesMutex);
        sources = _imp->contextReadSources;
    }
    // Outside the mutex: a source may read other knobs to answer.
    for (const ContextReadSourcePtr& source : sources) {
        source->appendContextReads(&reads);
    }

    return reads;
}

namespace {

// Set while this thread gathers what an expression reads: a source answering it may read knobs
// whose expressions would ask again.
thread_local bool t_expressionReadSetQuery = false;

/**
 * @brief What the value of knob reads of the render context: the reads of its own sources and of
 * every knob its expressions and links read, transitively, and the upstream read-sets of the nodes
 * whose metadata those expressions read.
 **/
RenderContextReadSet
expressionContextReads(const KnobI* knob)
{
    RenderContextReadSet reads;
    std::set<const KnobI*> seenKnobs;
    std::set<const Node*> seenNodes;
    std::vector<const KnobI*> pending(1, knob);
    // Keeps the knobs reached through weak references alive while they are walked.
    std::vector<KnobIPtr> held;

    while (!pending.empty()) {
        const KnobI* current = pending.back();
        pending.pop_back();
        if (!current || !seenKnobs.insert(current).second) {
            continue;
        }
        if (current->hasContextReadSources()) {
            reads.merge(current->getContextReadSet());
        }
        for (int i = 0, n = current->getDimension(); i < n; ++i) {
            std::list<std::pair<KnobIWPtr, int>> dependencies;
            if (current->getExpressionDependencies(i, dependencies)) {
                for (const std::pair<KnobIWPtr, int>& dependency : dependencies) {
                    KnobIPtr dependencyKnob = dependency.first.lock();
                    if (dependencyKnob) {
                        pending.push_back(dependencyKnob.get());
                        held.push_back(std::move(dependencyKnob));
                    }
                }
            }
            std::pair<int, KnobIPtr> master = current->getMaster(i);
            if (master.second) {
                pending.push_back(master.second.get());
                held.push_back(std::move(master.second));
            }
        }
        std::list<NodePtr> metadataSources;
        current->getMetadataDependencies(-1, &metadataSources);
        for (const NodePtr& source : metadataSources) {
            if (source && seenNodes.insert(source.get()).second) {
                const RenderContextReadSetConstPtr sourceReads = source->getUpstreamContextReadSet();
                if (sourceReads) {
                    reads.merge(*sourceReads);
                }
            }
        }
    }

    return reads;
}
} // anonymous namespace

bool
KnobHelper::getExpressionContextKey(U64* key,
                                    RenderContextPtr* context) const
{
    *key = 0;
    if (context) {
        context->reset();
    }
    const bool ownSources = _imp->hasContextReadSources.load();
    if (!ownSources && !renderContextsInUse()) {
        return false;
    }
    // Nested in a gathering, only the knob's own sources count.
    RenderContextReadSet reads;
    if (t_expressionReadSetQuery) {
        if (!ownSources) {
            return false;
        }
        reads = getContextReadSet();
    } else {
        t_expressionReadSetQuery = true;
        reads = expressionContextReads(this);
        t_expressionReadSetQuery = false;
    }
    if (!ownSources && reads.empty()) {
        return false;
    }
    // A knob not on a node, such as a project variable's, reads under the context rfv gives its
    // expression: one result per context, rather than the first one's for all.
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const EffectInstance* effect = dynamic_cast<const EffectInstance*>(held.holder);
    RenderContextPtr current = effect ? effect->getCurrentRenderContext() : PyRFV::getProjectExpressionContext();
    // Outside a render, loop and loops read the enclosing loops' preview iteration: one result per
    // preview, so that changing it is seen.
    if (!current && effect && !effect->isRenderingTLS() && readsLoopVariables(reads)) {
        current = PyRFV::getLoopPreviewContext(this);
    }
    if (current && !current->isEmpty()) {
        const RenderContextPtr kept = current->restrictTo(reads);
        *key = kept ? kept->hash() : 0;
        if (context && (*key != 0)) {
            *context = kept;
        }
    }

    return true;
}

bool
KnobHelper::canHaveDriver() const
{
    if (dynamic_cast<const KnobChoice*>(this) || dynamic_cast<const KnobParametric*>(this)) {
        return false;
    }

    return dynamic_cast<const KnobIntBase*>(this) || dynamic_cast<const KnobDoubleBase*>(this);
}

bool
KnobHelper::setDriver(int dimension,
                      const KnobDriverPtr& driver)
{
    if ((dimension < 0) || (dimension >= getDimension()) || (driver && !canHaveDriver())) {
        return false;
    }
    KnobDriverPtr previous;
    {
        KnobContentWrite write;
        {
            QMutexLocker k(&_imp->driversMutex);
            previous = _imp->drivers[dimension];
            if (previous == driver) {
                return true;
            }
            _imp->drivers[dimension] = driver;
            bool any = false;
            for (const KnobDriverPtr& d : _imp->drivers) {
                any = any || bool(d);
            }
            _imp->hasDrivers.store(any);
        }
        // A read source is held mutable by the knob, though a driver never changes.
        if (previous) {
            removeContextReadSource(std::const_pointer_cast<KnobDriver>(previous));
        }
        if (driver) {
            addContextReadSource(std::const_pointer_cast<KnobDriver>(driver));
        }
        const std::string previousName = previous ? previous->getProjectVariableName() : std::string();
        if (!previousName.empty() && (!driver || (driver->getProjectVariableName() != previousName))) {
            unregisterDriverRFVListener(dimension, previousName);
        }
        invalidateContentHash();
    }
    if (driver) {
        _imp->registerDriverRFVListeners(dimension);
    }
    invalidateTimelineMarkers();
    evaluateValueChange(dimension, getCurrentTime(), ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    if (_signalSlotHandler) {
        _signalSlotHandler->s_driverChanged(dimension);
    }

    return true;
}

bool
KnobHelper::canHaveValueOverride() const
{
    return dynamic_cast<const KnobIntBase*>(this) || dynamic_cast<const KnobDoubleBase*>(this) || dynamic_cast<const KnobBoolBase*>(this);
}

bool
KnobHelper::setValueOverride(int dimension,
                             const KnobValueOverridePtr& valueOverride)
{
    if ((dimension < 0) || (dimension >= getDimension()) || (valueOverride && !canHaveValueOverride())) {
        return false;
    }
    {
        KnobContentWrite write;
        {
            QMutexLocker k(&_imp->valueOverridesMutex);
            if (_imp->valueOverrides[dimension] == valueOverride) {
                return true;
            }
            _imp->valueOverrides[dimension] = valueOverride;
            bool any = false;
            for (const KnobValueOverridePtr& o : _imp->valueOverrides) {
                any = any || bool(o);
            }
            _imp->hasValueOverrides.store(any);
        }
        invalidateContentHash();
    }
    checkAnimationLevel(ViewSpec::all(), dimension);
    evaluateValueChange(dimension, getCurrentTime(), ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    if (_signalSlotHandler) {
        _signalSlotHandler->s_valueOverrideChanged(dimension);
    }

    return true;
}

KnobValueOverridePtr
KnobHelper::getValueOverride(int dimension) const
{
    if (!_imp->hasValueOverrides.load()) {
        return KnobValueOverridePtr();
    }
    QMutexLocker k(&_imp->valueOverridesMutex);
    if ((dimension < 0) || (dimension >= (int)_imp->valueOverrides.size())) {
        return KnobValueOverridePtr();
    }

    return _imp->valueOverrides[dimension];
}

bool
KnobHelper::hasValueOverrides() const
{
    return _imp->hasValueOverrides.load();
}

bool
KnobHelper::refreshesOnTimeChange(int dimension) const
{
    const int dims = getDimension();
    for (int i = 0; i < dims; ++i) {
        if ((dimension != -1) && (dimension != i)) {
            continue;
        }
        const KnobValueOverridePtr valueOverride = getValueOverride(i);
        if (valueOverride && valueOverride->variesOverTime()) {
            return true;
        }
        if ((!valueOverride || valueOverride->isAdditive()) && (isAnimated(i, ViewIdx(0)) || !getExpression(i).empty())) {
            return true;
        }
    }

    return false;
}

namespace {
bool
isUserEditReason(const KnobHolder* holder,
                 ValueChangedReasonEnum reason)
{
    if ((reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited)) {
        return true;
    }

    // A plug-in's overlay drag writes with the plug-in reason; counting every plug-in write
    // would also catch the plug-in's own bookkeeping of its parameters.
    return (reason == eValueChangedReasonPluginEdited) && holder && holder->isDoingInteractAction();
}
}

bool
KnobHelper::getAdditiveEditOffset(int dimension,
                                  ValueChangedReasonEnum reason,
                                  double time,
                                  double* offset) const
{
    if (!_imp->hasValueOverrides.load() || !isUserEditReason(getHolder(), reason)) {
        return false;
    }
    const KnobValueOverridePtr valueOverride = getValueOverride(dimension);

    return valueOverride && valueOverride->isAdditive() && valueOverride->valueAt(time, offset);
}

bool
KnobHelper::refusesDrivenEdit(int dimension,
                              ValueChangedReasonEnum reason)
{
    if (!_imp->hasValueOverrides.load()) {
        return false;
    }
    if (!isUserEditReason(getHolder(), reason)) {
        return false;
    }
    int refused = -1;
    {
        QMutexLocker k(&_imp->valueOverridesMutex);
        int nDims = (int)_imp->valueOverrides.size();
        for (int i = 0; i < nDims; ++i) {
            // An additive override leaves the own value showing through, so editing it is allowed.
            if (((dimension < 0) || (i == dimension)) && _imp->valueOverrides[i] && !_imp->valueOverrides[i]->isAdditive()) {
                refused = i;
                break;
            }
        }
    }
    if (refused < 0) {
        return false;
    }
    KnobHolder* holder = getHolder();
    if (holder && (QThread::currentThread() == qApp->thread())) {
        holder->onDrivenEditRefused(this, refused);
    }

    return true;
}

std::string
KnobHelper::getDrivenEditMessage(int dimension) const
{
    std::string knobName = getName();
    std::string driverName;
    KnobHolder* holder = getHolder();
    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
    if (effect && effect->getNode()) {
        knobName = effect->getNode()->getFullyQualifiedName() + "." + knobName;
    }
    if (holder && holder->getApp() && (QThread::currentThread() == qApp->thread())) {
        CurveNetKnobDrivers* drivers = holder->getApp()->getCurveNetKnobDrivers();
        NodePtr driver = drivers ? drivers->getDriver(*this, dimension) : NodePtr();
        if (driver) {
            driverName = driver->getFullyQualifiedName();
        }
    }
    if (driverName.empty()) {
        return knobName + " is driven by a network; edit it in the network or turn the export off";
    }

    return knobName + " is driven by " + driverName + "; edit it in the network or turn the export off";
}

bool
KnobHelper::showsKeysOnTimeline() const
{
    return !getIsSecret() && getIsPersistent() && canAnimate() && !dynamic_cast<const KnobFile*>(this);
}

void
KnobHelper::invalidateTimelineMarkers() const
{
    if (showsKeysOnTimeline()) {
        invalidateMarkersOfEffect(getHolder());
    }
}

void
KnobHelper::appendDriverKeyTimes(const KnobDriver& driver,
                                 std::list<SequenceTime>* times)
{
    std::list<double> keyTimes;
    driver.appendRangeKeyTimes(&keyTimes);
    for (std::list<double>::const_iterator it = keyTimes.begin(); it != keyTimes.end(); ++it) {
        times->push_back((SequenceTime)*it);
    }
}

void
KnobHelper::getDriverKeyTimes(std::list<SequenceTime>* times) const
{
    const int dims = getDimension();
    for (int i = 0; i < dims; ++i) {
        const KnobDriverPtr driver = getDriver(i);
        if (driver) {
            appendDriverKeyTimes(*driver, times);
        }
    }
}

RenderContextReadSet
KnobHelper::getDriverReadSet() const
{
    RenderContextReadSet reads;

    if (!_imp->hasDrivers.load()) {
        return reads;
    }
    QMutexLocker k(&_imp->driversMutex);
    for (const KnobDriverPtr& driver : _imp->drivers) {
        if (driver) {
            driver->appendContextReads(&reads);
        }
    }

    return reads;
}

KnobDriverPtr
KnobHelper::getDriver(int dimension) const
{
    if (!_imp->hasDrivers.load()) {
        return KnobDriverPtr();
    }
    QMutexLocker k(&_imp->driversMutex);
    if ((dimension < 0) || (dimension >= (int)_imp->drivers.size())) {
        return KnobDriverPtr();
    }

    return _imp->drivers[dimension];
}

bool
KnobHelper::hasDrivers() const
{
    return _imp->hasDrivers.load();
}

bool
KnobHelper::hasAnimatedDriver() const
{
    if (!_imp->hasDrivers.load()) {
        return false;
    }
    QMutexLocker k(&_imp->driversMutex);
    for (const KnobDriverPtr& driver : _imp->drivers) {
        if (driver && driver->isAnimated()) {
            return true;
        }
    }

    return false;
}

bool
KnobHelper::getDriverValue(double time,
                           ViewIdx view,
                           int dimension,
                           double* value) const
{
    if (!_imp->hasDrivers.load()) {
        return false;
    }
    const KnobDriverPtr driver = getDriver(dimension);
    if (!driver) {
        return false;
    }
    const KnobHelperPrivate::HeldHolder held = _imp->pinHolder();
    const EffectInstance* effect = dynamic_cast<const EffectInstance*>(held.holder);
    if (!effect) {
        return false;
    }

    const AppInstancePtr app = effect->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return driver->evaluate(effect->getCurrentRenderContext(), project.get(), time, view, value);
}

RenderContextReadSet
KnobHelper::getValueContextReads() const
{
    const bool nested = t_expressionReadSetQuery;
    t_expressionReadSetQuery = true;
    RenderContextReadSet reads;
    try {
        reads = expressionContextReads(this);
    } catch (...) {
        t_expressionReadSetQuery = nested;
        throw;
    }
    t_expressionReadSetQuery = nested;

    return reads;
}

void
KnobHelper::getMemoizedValueContext(RenderContextReadSetConstPtr* reads,
                                    U64* contentHash) const
{
    // Read before the walk and the hash, so that a change landing during them leaves the memo
    // stale.
    const U64 generation = getRenderContextReadsGeneration();
    {
        QMutexLocker k(&_imp->valueContextMemoMutex);
        if (_imp->valueContextMemoReads && (_imp->valueContextMemoGeneration == generation)) {
            if (reads) {
                *reads = _imp->valueContextMemoReads;
            }
            if (contentHash) {
                *contentHash = _imp->valueContextMemoContentHash;
                if (ContentHasher::isSalted(*contentHash)) {
                    ContentHasher::noteSalted();
                }
            }

            return;
        }
    }
    const RenderContextReadSetConstPtr computedReads = std::make_shared<const RenderContextReadSet>(getValueContextReads());
    U64 computedHash;
    {
        ContentHasher::SaltScope salt;
        computedHash = getContentHash();
        computedHash = ContentHasher::withSaltFlag(computedHash, salt.salted());
    }
    if (ContentHasher::isSalted(computedHash)) {
        ContentHasher::noteSalted();
    }
    {
        QMutexLocker k(&_imp->valueContextMemoMutex);
        _imp->valueContextMemoGeneration = generation;
        _imp->valueContextMemoReads = computedReads;
        _imp->valueContextMemoContentHash = computedHash;
    }
    if (reads) {
        *reads = computedReads;
    }
    if (contentHash) {
        *contentHash = computedHash;
    }
}

void
KnobHelper::getContentHashDependencies(bool* hasExpression,
                                       bool* readsOutsideKnob) const
{
    const int nDims = getDimension();

    *hasExpression = false;
    bool hasDependencies = false;
    {
        QMutexLocker k(&_imp->expressionMutex);
        for (int i = 0; i < nDims; ++i) {
            if (!_imp->expressions[i].originalExpression.empty()) {
                *hasExpression = true;
                break;
            }
            hasDependencies = hasDependencies || !_imp->expressions[i].dependencies.empty();
        }
    }
    bool hasMaster = false;
    {
        QReadLocker k(&_imp->mastersMutex);
        for (int i = 0; i < nDims; ++i) {
            if (_imp->masters[i].second.lock()) {
                hasMaster = true;
                break;
            }
        }
    }
    *readsOutsideKnob = *hasExpression || hasDependencies || hasMaster || hasValueOverrides() || hasUnmemoizedContentHash();
}

U64
KnobHelper::getOwnDimensionContentHash(int dimension) const
{
    const U64 generation = _imp->contentGeneration.load(std::memory_order_acquire);
    {
        QMutexLocker k(&_imp->contentHashMutex);
        if (_imp->contentHashesValid && (_imp->contentHashesGeneration == generation)) {
            return _imp->contentDimensionHashes[dimension];
        }
    }

    const int nDims = getDimension();
    const bool hashed = isContentHashed();
    std::vector<U64> hashes(nDims);
    ContentHasher h;
    for (int i = 0; i < nDims; ++i) {
        h.reset();
        if (!hashed) {
            hashes[i] = h.finalize();
            continue;
        }
        // An animated dimension reads its curve, never its static value, and a project saves the
        // curve's value in place of the static one, so hashing it would change the hash on reload.
        CurvePtr curve = _imp->curves[i];
        const bool animated = curve && curve->isAnimated();
        appendValueContentHash(h, i, !animated);

        h.appendBool(bool(curve));
        if (curve) {
            curve->appendContentHash(h);
        }

        {
            QMutexLocker k(&_imp->expressionMutex);
            const Expr& expr = _imp->expressions[i];
            h.appendString(expr.originalExpression);
            // clearExpression() leaves hasRet behind, so it only counts while there is an expression.
            if (!expr.originalExpression.empty()) {
                h.appendBool(expr.hasRet);
                h.appendBool(expr.exprInvalid.empty());
            }
        }

        {
            QMutexLocker k(&_imp->driversMutex);
            const KnobDriverPtr& driver = _imp->drivers[i];
            h.appendBool(bool(driver));
            if (driver) {
                driver->appendContentHash(h);
            }
        }

        appendExtraContentHash(h, i);
        hashes[i] = h.finalize();
    }

    {
        QMutexLocker k(&_imp->contentHashMutex);
        if (!_imp->contentHashesValid || (_imp->contentHashesGeneration <= generation)) {
            _imp->contentDimensionHashes = hashes;
            _imp->contentHashesGeneration = generation;
            _imp->contentHashesValid = true;
        }
    }

    return hashes[dimension];
}

void
KnobHelper::getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                                  std::set<NodePtr>* metadataSources) const
{
    std::set<const KnobHelper*> visited;
    std::vector<KnobIPtr> held;
    getAllExpressionDependenciesRecursive(nodes, metadataSources, &visited, &held);
}

void
KnobHelper::getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                                  std::set<NodePtr>* metadataSources,
                                                  std::set<const KnobHelper*>* visitedKnobs,
                                                  std::vector<KnobIPtr>* heldKnobs) const
{
    // A walk with a visited set: a dimension reading another dimension of its own knob makes the
    // knob its own dependency, and knobs reading each other form a cycle.
    std::set<const KnobHelper*>& visited = *visitedKnobs;
    std::vector<KnobIPtr>& held = *heldKnobs;
    std::vector<const KnobHelper*> pending(1, this);

    while (!pending.empty()) {
        const KnobHelper* current = pending.back();
        pending.pop_back();
        if (!visited.insert(current).second) {
            continue;
        }
        std::set<KnobIPtr> deps;
        {
            QMutexLocker k(&current->_imp->expressionMutex);
            for (int i = 0; i < current->_imp->dimension; ++i) {
                for (std::list<std::pair<KnobIWPtr, int>>::const_iterator it = current->_imp->expressions[i].dependencies.begin();
                     it != current->_imp->expressions[i].dependencies.end(); ++it) {
                    KnobIPtr knob = it->first.lock();
                    if (knob) {
                        deps.insert(knob);
                    }
                }
            }
        }
        {
            QReadLocker k(&current->_imp->mastersMutex);
            for (int i = 0; i < current->_imp->dimension; ++i) {
                KnobIPtr master = current->_imp->masters[i].second.lock();
                if (master) {
                    deps.insert(master);
                }
            }
        }

        for (std::set<KnobIPtr>::iterator it = deps.begin(); it != deps.end(); ++it) {
            const KnobHelper* depHelper = dynamic_cast<const KnobHelper*>(it->get());
            KnobHolderPtr pin;
            KnobHolder* holder = depHelper ? depHelper->pinHolder(&pin) : (*it)->getHolder();
            EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
            NodePtr node;
            if (effect) {
                node = effect->getNode();
            } else {
                // A track's parameter: the track belongs to its tracker node.
                TrackMarker* marker = dynamic_cast<TrackMarker*>(holder);
                TrackerContextPtr tracker = marker ? marker->getContext() : TrackerContextPtr();
                node = tracker ? tracker->getNode() : NodePtr();
            }
            if (!effect && !node) {
                continue;
            }
            nodes.insert(node);
            if (depHelper && !visited.count(depHelper)) {
                pending.push_back(depHelper);
                held.push_back(*it);
            }
        }

        std::list<NodePtr> metadataNodes;
        current->getMetadataDependencies(-1, &metadataNodes);
        nodes.insert(metadataNodes.begin(), metadataNodes.end());
        if (metadataSources) {
            metadataSources->insert(metadataNodes.begin(), metadataNodes.end());
        }
    }
}

/***************************KNOB HOLDER******************************************/

struct KnobHolder::KnobHolderPrivate
{
    AppInstanceWPtr app;
    QMutex knobsMutex;
    std::vector<KnobIPtr> knobs;
    bool knobsInitialized;
    bool isInitializingKnobs;
    std::vector<KnobIWPtr> knobsWithViewerUI;

    ///Count how many times an overlay needs to be redrawn for the instanceChanged/penMotion/penDown etc... actions
    ///to just redraw it once when the recursion level is back to 0
    QMutex overlayRedrawStackMutex;
    int overlayRedrawStack;
    bool isDequeingValuesSet;
    mutable QMutex paramsEditLevelMutex;
    KnobHolder::MultipleParamsEditEnum paramsEditLevel;
    int paramsEditRecursionLevel;
    mutable QMutex evaluationBlockedMutex;
    int evaluationBlocked;

    //Set in the begin/endChanges block
    bool canCurrentlySetValue;
    KnobChanges knobChanged;
    int nbSignificantChangesDuringEvaluationBlock;
    int nbChangesDuringEvaluationBlock;
    int nbChangesRequiringMetadataRefresh;
    // An abort asked for inside a nested bracket, run when the outermost one ends.
    bool abortAtEndOfChanges = false;
    QMutex knobsFrozenMutex;
    bool knobsFrozen;
    DockablePanelI* settingsPanel;
    std::atomic<U64> knobsContentGeneration { 0 };
    std::atomic<U64> knobListGeneration { 0 };
    UndoGesture undoGesture;
    mutable QMutex rfvDeclarationsMutex; // protects rfvDeclarations
    RFVDeclarationsConstPtr rfvDeclarations;

    KnobHolderPrivate(const AppInstancePtr& appInstance_)
        : app(appInstance_)
        , knobsMutex()
        , knobs()
        , knobsInitialized(false)
        , isInitializingKnobs(false)
        , overlayRedrawStackMutex()
        , overlayRedrawStack(0)
        , isDequeingValuesSet(false)
        , paramsEditLevel(eMultipleParamsEditOff)
        , paramsEditRecursionLevel(0)
        , evaluationBlockedMutex()
        , evaluationBlocked(0)
        , canCurrentlySetValue(true)
        , knobChanged()
        , nbSignificantChangesDuringEvaluationBlock(0)
        , nbChangesDuringEvaluationBlock(0)
        , nbChangesRequiringMetadataRefresh(0)
        , knobsFrozenMutex()
        , knobsFrozen(false)
        , settingsPanel(0)

    {
    }

    KnobHolderPrivate(const KnobHolderPrivate& other)
        : app(other.app)
        , knobsMutex()
        , knobs(other.knobs)
        , knobsInitialized(other.knobsInitialized)
        , isInitializingKnobs(other.isInitializingKnobs)
        , overlayRedrawStackMutex()
        , overlayRedrawStack(0)
        , isDequeingValuesSet(other.isDequeingValuesSet)
        , paramsEditLevel(other.paramsEditLevel)
        , paramsEditRecursionLevel(other.paramsEditRecursionLevel)
        , evaluationBlockedMutex()
        , evaluationBlocked(0)
        , canCurrentlySetValue(other.canCurrentlySetValue)
        , knobChanged()
        , nbSignificantChangesDuringEvaluationBlock(0)
        , nbChangesDuringEvaluationBlock(0)
        , nbChangesRequiringMetadataRefresh(0)
        , knobsFrozenMutex()
        , knobsFrozen(false)
        , settingsPanel(other.settingsPanel)
    {

    }
};

KnobHolder::KnobHolder(const AppInstancePtr& appInstance)
    : QObject()
    , _imp( new KnobHolderPrivate(appInstance) )
{
    QObject::connect( this, SIGNAL(doEndChangesOnMainThread()), this, SLOT(onDoEndChangesOnMainThreadTriggered()) );
    QObject::connect( this, SIGNAL(doEvaluateOnMainThread(bool,bool)), this,
                      SLOT(onDoEvaluateOnMainThread(bool,bool)) );
    QObject::connect( this, SIGNAL(doValueChangeOnMainThread(KnobI*,int,double,ViewSpec,bool)), this,
                      SLOT(onDoValueChangeOnMainThread(KnobI*,int,double,ViewSpec,bool)) );
}

KnobHolder::KnobHolder(const KnobHolder& other)
: QObject()
, _imp (new KnobHolderPrivate(*other._imp))
{
    QObject::connect( this, SIGNAL( doEndChangesOnMainThread() ), this, SLOT( onDoEndChangesOnMainThreadTriggered() ) );
    QObject::connect( this, SIGNAL( doEvaluateOnMainThread(bool, bool) ), this,
                     SLOT( onDoEvaluateOnMainThread(bool, bool) ) );
    QObject::connect( this, SIGNAL( doValueChangeOnMainThread(KnobI*, int, double, ViewSpec, bool) ), this,
                     SLOT( onDoValueChangeOnMainThread(KnobI*, int, double, ViewSpec, bool) ) );
}

KnobHolder::~KnobHolder()
{
    detachKnobs();
}

void
KnobHolder::detachKnobs()
{
    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        KnobHelper* helper = dynamic_cast<KnobHelper*>( _imp->knobs[i].get() );
        assert(helper);
        if (helper) {
            KnobHolder* expected = this;
            helper->_imp->holder.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
        }
    }
}

void
KnobHolder::adoptKnobLifetimes()
{
    QMutexLocker k(&_imp->knobsMutex);
    for (KnobsVec::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobHelper* helper = dynamic_cast<KnobHelper*>(it->get());
        if (helper && (helper->_imp->holder.load(std::memory_order_acquire) == this)) {
            helper->_imp->adoptHolderLifetime(this);
        }
    }
}

void
KnobHolder::attachKnob(KnobI* knob)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob);
    if (!helper) {
        return;
    }
    // A render clone adds the knobs it shares with its original, which stays their holder.
    KnobHolder* current = helper->_imp->holder.load(std::memory_order_acquire);
    if (!current || (current == this)) {
        helper->_imp->adoptHolderLifetime(this);
    }
    KnobHolder* expected = 0;
    helper->_imp->holder.compare_exchange_strong(expected, this, std::memory_order_acq_rel);
}

void
KnobHolder::addKnobToViewerUI(const KnobIPtr& knob)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->knobsWithViewerUI.push_back(knob);
}

bool
KnobHolder::isInViewerUIKnob(const KnobIPtr& knob) const
{
    for (std::vector<KnobIWPtr>::const_iterator it = _imp->knobsWithViewerUI.begin(); it!=_imp->knobsWithViewerUI.end(); ++it) {
        KnobIPtr p = it->lock();
        if (p == knob) {
            return true;
        }
    }
    return false;
}

KnobsVec
KnobHolder::getViewerUIKnobs() const
{
    assert( QThread::currentThread() == qApp->thread() );
    KnobsVec ret;
    for (std::vector<KnobIWPtr>::const_iterator it = _imp->knobsWithViewerUI.begin(); it != _imp->knobsWithViewerUI.end(); ++it) {
        KnobIPtr k = it->lock();
        if (k) {
            ret.push_back(k);
        }
    }

    return ret;
}

void
KnobHolder::setIsInitializingKnobs(bool b)
{
    QMutexLocker k(&_imp->knobsMutex);

    _imp->isInitializingKnobs = b;
}

bool
KnobHolder::isInitializingKnobs() const
{
    QMutexLocker k(&_imp->knobsMutex);

    return _imp->isInitializingKnobs;
}

void
KnobHolder::addKnob(const KnobIPtr& k)
{
    assert( QThread::currentThread() == qApp->thread() );
    QMutexLocker kk(&_imp->knobsMutex);
    for (KnobsVec::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        if (*it == k) {
            return;
        }
    }
    _imp->knobs.push_back(k);
    attachKnob(k.get());
    _imp->knobListGeneration.fetch_add(1, std::memory_order_acq_rel);
    bumpKnobsContentGeneration(k.get());
    KnobHelper::moveHashedMetadataSourcesGeneration();
    if (k->isUserKnob() && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(this, k.get());
    }
}

void
KnobHolder::insertKnob(int index,
                       const KnobIPtr& k)
{
    if (index < 0) {
        return;
    }
    QMutexLocker kk(&_imp->knobsMutex);
    for (KnobsVec::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        if (*it == k) {
            return;
        }
    }
    if ( index >= (int)_imp->knobs.size() ) {
        _imp->knobs.push_back(k);
    } else {
        KnobsVec::iterator it = _imp->knobs.begin();
        std::advance(it, index);
        _imp->knobs.insert(it, k);
    }
    attachKnob(k.get());
    _imp->knobListGeneration.fetch_add(1, std::memory_order_acq_rel);
    bumpKnobsContentGeneration(k.get());
    KnobHelper::moveHashedMetadataSourcesGeneration();
    if (k->isUserKnob() && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(this, k.get());
    }
}

void
KnobHolder::removeKnobFromList(const KnobI* knob)
{
    QMutexLocker kk(&_imp->knobsMutex);

    for (KnobsVec::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        if (it->get() == knob) {
            _imp->knobs.erase(it);
            _imp->knobListGeneration.fetch_add(1, std::memory_order_acq_rel);
            bumpKnobsContentGeneration(knob);
            KnobHelper::moveHashedMetadataSourcesGeneration();
            if (knob->isUserKnob() && GraphEditRecorder::isActive()) {
                GraphEditRecorder::onKnobListChanged(this, knob);
            }
            // ~KnobHolder only clears the knobs it still lists, and another owner may keep this one
            // alive past it; insertKnob() and addKnob() attach it again.
            const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knob);
            if (helper) {
                KnobHolder* expected = this;
                helper->_imp->holder.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
            }

            return;
        }
    }
}

U64
KnobHolder::getKnobsContentGeneration() const
{
    return _imp->knobsContentGeneration.load(std::memory_order_acquire);
}

U64
KnobHolder::getKnobListGeneration() const
{
    return _imp->knobListGeneration.load(std::memory_order_acquire);
}

void
KnobHolder::bumpKnobsContentGeneration(const KnobI* knob)
{
    _imp->knobsContentGeneration.fetch_add(1, std::memory_order_acq_rel);
    onKnobContentChanged(knob);
}

RFVDeclarationsConstPtr
KnobHolder::getRFVDeclarationSnapshot() const
{
    QMutexLocker k(&_imp->rfvDeclarationsMutex);

    return _imp->rfvDeclarations;
}

void
KnobHolder::setRFVDeclarationSnapshot(const RFVDeclarationsConstPtr& declarations)
{
    // The previous snapshot is released outside the mutex: it may hold the last reference to a
    // variable the holder no longer declares.
    RFVDeclarationsConstPtr previous;
    {
        QMutexLocker k(&_imp->rfvDeclarationsMutex);
        previous = _imp->rfvDeclarations;
        _imp->rfvDeclarations = declarations;
    }
}

void
KnobHolder::setPanelPointer(DockablePanelI* gui)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->settingsPanel = gui;
}

void
KnobHolder::discardPanelPointer()
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->settingsPanel = 0;
}

void
KnobHolder::recreateUserKnobs(bool keepCurPageIndex)
{
    assert( QThread::currentThread() == qApp->thread() );
    onUserKnobsChanged();
    // onUserKnobsChanged() may have moved, renamed or replaced variables.
    RFV::refreshDeclarationSnapshot(this);
    if (_imp->settingsPanel) {
        _imp->settingsPanel->recreateUserKnobs(keepCurPageIndex);
        EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
        if (isEffect) {
            isEffect->getNode()->declarePythonFields();
        }
    }
}

void
KnobHolder::recreateKnobs(bool keepCurPageIndex)
{
    assert( QThread::currentThread() == qApp->thread() );
    if (_imp->settingsPanel) {
        _imp->settingsPanel->refreshGuiForKnobsChanges(keepCurPageIndex);
        EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
        if (isEffect) {
            isEffect->getNode()->declarePythonFields();
        }
    }
}

void
KnobHolder::deleteKnob(KnobI* knob,
                       bool alsoDeleteGui)
{
    assert( QThread::currentThread() == qApp->thread() );

    KnobsVec knobs;
    {
        QMutexLocker k(&_imp->knobsMutex);
        knobs = _imp->knobs;
    }
    KnobIPtr sharedKnob;
    KnobIPtr formerParent;
    std::set<std::string> recheckNames;
    for (KnobsVec::iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (it->get() == knob) {
            formerParent = (*it)->getParentKnob();
            if (getApp()) {
                recheckNames.insert(knob->getName());
                EffectInstance* effect = dynamic_cast<EffectInstance*>(this);
                NodePtr node = effect ? effect->getNode() : NodePtr();
                if (node) {
                    recheckNames.insert(node->getScriptName_mt_safe());
                }
            }
            (*it)->deleteKnob();
            sharedKnob = *it;
            break;
        }
    }

    {
        QMutexLocker k(&_imp->knobsMutex);
        for (KnobsVec::iterator it2 = _imp->knobs.begin(); it2 != _imp->knobs.end(); ++it2) {
            if (it2->get() == knob) {
                _imp->knobs.erase(it2);
                _imp->knobListGeneration.fetch_add(1, std::memory_order_acq_rel);
                break;
            }
        }
    }
    bumpKnobsContentGeneration(knob);
    KnobHelper::moveHashedMetadataSourcesGeneration();
    if (sharedKnob && sharedKnob->isUserKnob() && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(this, sharedKnob.get(), formerParent);
    }

    if (alsoDeleteGui && _imp->settingsPanel) {
        _imp->settingsPanel->deleteKnobGui(sharedKnob);
    }

    // ~KnobHolder only clears the knobs it still lists, and another owner may keep this one alive
    // past it.
    KnobHelper* helper = dynamic_cast<KnobHelper*>(sharedKnob.get());
    if (helper) {
        KnobHolder* expected = this;
        helper->_imp->holder.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
    }

    // Only once the knob has left the list and its Python attribute is gone, or the recheck would
    // bind the listeners straight back to it.
    if (!recheckNames.empty() && getApp()) {
        getApp()->recheckInvalidExpressionsReferencing(recheckNames);
    }
}

bool
KnobHolder::moveKnobOneStepUp(KnobI* knob)
{
    if ( !knob->isUserKnob() && !dynamic_cast<KnobPage*>(knob) ) {
        return false;
    }
    KnobIPtr parent = knob->getParentKnob();
    KnobGroup* parentIsGrp = dynamic_cast<KnobGroup*>( parent.get() );
    KnobPage* parentIsPage = dynamic_cast<KnobPage*>( parent.get() );

    //the knob belongs to a group/page , change its index within the group instead
    bool moveOk = false;
    if (!parent) {
        moveOk = true;
    }
    try {
        if (parentIsGrp) {
            moveOk = parentIsGrp->moveOneStepUp(knob);
        } else if (parentIsPage) {
            moveOk = parentIsPage->moveOneStepUp(knob);
        }
    } catch (const std::exception& e) {
        qDebug() << e.what();
        assert(false);

        return false;
    }

    if (moveOk) {
        QMutexLocker k(&_imp->knobsMutex);
        int prevInPage = -1;
        if (parent) {
            for (U32 i = 0; i < _imp->knobs.size(); ++i) {
                if (_imp->knobs[i].get() == knob) {
                    if (prevInPage != -1) {
                        KnobIPtr tmp = _imp->knobs[prevInPage];
                        _imp->knobs[prevInPage] = _imp->knobs[i];
                        _imp->knobs[i] = tmp;
                    }
                    break;
                } else {
                    if ( _imp->knobs[i]->isUserKnob() && (_imp->knobs[i]->getParentKnob() == parent) ) {
                        prevInPage = i;
                    }
                }
            }
        } else {
            bool foundPrevPage = false;
            for (U32 i = 0; i < _imp->knobs.size(); ++i) {
                if (_imp->knobs[i].get() == knob) {
                    if (prevInPage != -1) {
                        KnobIPtr tmp = _imp->knobs[prevInPage];
                        _imp->knobs[prevInPage] = _imp->knobs[i];
                        _imp->knobs[i] = tmp;
                        foundPrevPage = true;
                    }
                    break;
                } else {
                    if ( !_imp->knobs[i]->getParentKnob() ) {
                        prevInPage = i;
                    }
                }
            }
            if (!foundPrevPage) {
                moveOk = false;
            }
        }
    }

    if (moveOk && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(this, knob);
    }

    return moveOk;
} // KnobHolder::moveKnobOneStepUp

bool
KnobHolder::moveKnobOneStepDown(KnobI* knob)
{
    if ( !knob->isUserKnob() && !dynamic_cast<KnobPage*>(knob) ) {
        return false;
    }
    KnobIPtr parent = knob->getParentKnob();
    KnobGroup* parentIsGrp = dynamic_cast<KnobGroup*>( parent.get() );
    KnobPage* parentIsPage = dynamic_cast<KnobPage*>( parent.get() );

    //the knob belongs to a group/page , change its index within the group instead
    bool moveOk = false;
    if (!parent) {
        moveOk = true;
    }
    try {
        if (parentIsGrp) {
            moveOk = parentIsGrp->moveOneStepDown(knob);
        } else if (parentIsPage) {
            moveOk = parentIsPage->moveOneStepDown(knob);
        }
    } catch (const std::exception& e) {
        qDebug() << e.what();
        assert(false);

        return false;
    }

    QMutexLocker k(&_imp->knobsMutex);
    int foundIndex = -1;
    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        if (_imp->knobs[i].get() == knob) {
            foundIndex = i;
            break;
        }
    }
    assert(foundIndex != -1);
    if (foundIndex < 0) {
        return false;
    }
    if (moveOk) {
        //The knob (or page) could be moved inside the group/page, just move it down
        if (parent) {
            for (int i = foundIndex + 1; i < (int)_imp->knobs.size(); ++i) {
                if ( _imp->knobs[i]->isUserKnob() && (_imp->knobs[i]->getParentKnob() == parent) ) {
                    KnobIPtr tmp = _imp->knobs[foundIndex];
                    _imp->knobs[foundIndex] = _imp->knobs[i];
                    _imp->knobs[i] = tmp;
                    break;
                }
            }
        } else {
            bool foundNextPage = false;
            for (int i = foundIndex + 1; i < (int)_imp->knobs.size(); ++i) {
                if ( !_imp->knobs[i]->getParentKnob() ) {
                    KnobIPtr tmp = _imp->knobs[foundIndex];
                    _imp->knobs[foundIndex] = _imp->knobs[i];
                    _imp->knobs[i] = tmp;
                    foundNextPage = true;
                    break;
                }
            }

            if (!foundNextPage) {
                moveOk = false;
            }
        }
    }

    if (moveOk && GraphEditRecorder::isActive()) {
        GraphEditRecorder::onKnobListChanged(this, knob);
    }

    return moveOk;
} // KnobHolder::moveKnobOneStepDown

KnobPagePtr
KnobHolder::getUserPageKnob() const
{
    {
        QMutexLocker k(&_imp->knobsMutex);
        for (KnobsVec::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
            if (!(*it)->isUserKnob() || (*it)->isDeclaredByPlugin()) {
                continue;
            }
            KnobPagePtr isPage = std::dynamic_pointer_cast<KnobPage>(*it);
            if (isPage) {
                return isPage;
            }
        }
    }

    return KnobPagePtr();
}

KnobPagePtr
KnobHolder::getOrCreateUserPageKnob()
{
    KnobPagePtr ret = getUserPageKnob();

    if (ret) {
        return ret;
    }
    ret = AppManager::createKnob<KnobPage>(this, tr(NATRON_USER_MANAGED_KNOBS_PAGE_LABEL), 1, false);
    ret->setAsUserKnob(true);
    ret->setName(NATRON_USER_MANAGED_KNOBS_PAGE);


    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobIntPtr
KnobHolder::createIntKnob(const std::string& name,
                          const std::string& label,
                          int dimension,
                          bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobInt>(existingKnob);
    }
    KnobIntPtr ret = AppManager::createKnob<KnobInt>(this, label, dimension, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobDoublePtr
KnobHolder::createDoubleKnob(const std::string& name,
                             const std::string& label,
                             int dimension,
                             bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobDouble>(existingKnob);
    }
    KnobDoublePtr ret = AppManager::createKnob<KnobDouble>(this, label, dimension, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobColorPtr
KnobHolder::createColorKnob(const std::string& name,
                            const std::string& label,
                            int dimension,
                            bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobColor>(existingKnob);
    }
    KnobColorPtr ret = AppManager::createKnob<KnobColor>(this, label, dimension, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobBoolPtr
KnobHolder::createBoolKnob(const std::string& name,
                           const std::string& label,
                           bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobBool>(existingKnob);
    }
    KnobBoolPtr ret = AppManager::createKnob<KnobBool>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobChoicePtr
KnobHolder::createChoiceKnob(const std::string& name,
                             const std::string& label,
                             bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobChoice>(existingKnob);
    }
    KnobChoicePtr ret = AppManager::createKnob<KnobChoice>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobButtonPtr
KnobHolder::createButtonKnob(const std::string& name,
                             const std::string& label,
                             bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobButton>(existingKnob);
    }
    KnobButtonPtr ret = AppManager::createKnob<KnobButton>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobSeparatorPtr
KnobHolder::createSeparatorKnob(const std::string& name,
                                const std::string& label,
                                bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobSeparator>(existingKnob);
    }
    KnobSeparatorPtr ret = AppManager::createKnob<KnobSeparator>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

//Type corresponds to the Type enum defined in StringParamBase in Parameter.h
KnobStringPtr
KnobHolder::createStringKnob(const std::string& name,
                             const std::string& label,
                             bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobString>(existingKnob);
    }
    KnobStringPtr ret = AppManager::createKnob<KnobString>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobFilePtr
KnobHolder::createFileKnob(const std::string& name,
                           const std::string& label,
                           bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobFile>(existingKnob);
    }
    KnobFilePtr ret = AppManager::createKnob<KnobFile>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobOutputFilePtr
KnobHolder::createOuptutFileKnob(const std::string& name,
                                 const std::string& label,
                                 bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobOutputFile>(existingKnob);
    }
    KnobOutputFilePtr ret = AppManager::createKnob<KnobOutputFile>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobPathPtr
KnobHolder::createPathKnob(const std::string& name,
                           const std::string& label,
                           bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobPath>(existingKnob);
    }
    KnobPathPtr ret = AppManager::createKnob<KnobPath>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobChannelSetPtr
KnobHolder::createChannelSetKnob(const std::string& name,
                                 const std::string& label,
                                 bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobChannelSet>(existingKnob);
    }
    KnobChannelSetPtr ret = AppManager::createKnob<KnobChannelSet>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobLayerSelectPtr
KnobHolder::createLayerSelectKnob(const std::string& name,
                                  const std::string& label,
                                  bool withChannelButtons,
                                  bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobLayerSelect>(existingKnob);
    }
    KnobLayerSelectPtr ret = AppManager::createKnob<KnobLayerSelect>(this, label, 1, false);
    ret->setName(name);
    ret->setWithChannelButtons(withChannelButtons);
    ret->setAsUserKnob(userKnob);
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobChannelSelectPtr
KnobHolder::createChannelSelectKnob(const std::string& name,
                                    const std::string& label,
                                    bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobChannelSelect>(existingKnob);
    }
    KnobChannelSelectPtr ret = AppManager::createKnob<KnobChannelSelect>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobGroupPtr
KnobHolder::createGroupKnob(const std::string& name,
                            const std::string& label,
                            bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobGroup>(existingKnob);
    }
    KnobGroupPtr ret = AppManager::createKnob<KnobGroup>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobPagePtr
KnobHolder::createPageKnob(const std::string& name,
                           const std::string& label,
                           bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobPage>(existingKnob);
    }
    KnobPagePtr ret = AppManager::createKnob<KnobPage>(this, label, 1, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

KnobParametricPtr
KnobHolder::createParametricKnob(const std::string& name,
                                 const std::string& label,
                                 int nbCurves,
                                 bool userKnob)
{
    KnobIPtr existingKnob = getKnobByName(name);

    if (existingKnob) {
        return std::dynamic_pointer_cast<KnobParametric>(existingKnob);
    }
    KnobParametricPtr ret = AppManager::createKnob<KnobParametric>(this, label, nbCurves, false);
    ret->setName(name);
    ret->setAsUserKnob(userKnob);
    /*KnobPagePtr pageknob = getOrCreateUserPageKnob();
       Q_UNUSED(pageknob);*/
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    if (isEffect && userKnob) {
        isEffect->getNode()->declarePythonFields();
    }

    return ret;
}

void
KnobHolder::onDoEvaluateOnMainThread(bool significant,
                                     bool refreshMetadata)
{
    assert( QThread::currentThread() == qApp->thread() );
    evaluate(significant, refreshMetadata);
}

void
KnobHolder::abortViewerRendersForChange()
{
    {
        QMutexLocker l(&_imp->evaluationBlockedMutex);
        // The bracket of the change being made counts once: more means it is nested in another,
        // whose end aborts once for every change made inside it, instead of a walk to the
        // outputs below this holder per change.
        if (_imp->evaluationBlocked > 1) {
            _imp->abortAtEndOfChanges = true;

            return;
        }
    }
    abortViewerRendersForEdit();
}

void
KnobHolder::incrHashAndEvaluate(bool isSignificant,
                                bool refreshMetadata)
{
    onSignificantEvaluateAboutToBeCalled(0);
    evaluate(isSignificant, refreshMetadata);
}

void
KnobHolder::onDoEndChangesOnMainThreadTriggered()
{
    assert( QThread::currentThread() == qApp->thread() );
    endChanges();
}

void
KnobHolder::notifyInputsChangedDuringBlock()
{
    QMutexLocker l(&_imp->evaluationBlockedMutex);

    ++_imp->nbSignificantChangesDuringEvaluationBlock;
    ++_imp->nbChangesDuringEvaluationBlock;
}

bool
KnobHolder::endChanges(bool discardRendering)
{
    bool isMT = QThread::currentThread() == qApp->thread();

    if ( !isMT && !canHandleEvaluateOnChangeInOtherThread() ) {
        Q_EMIT doEndChangesOnMainThread();

        return true;
    }

    // A caller holding the effect, or its node, may outlive the node's teardown. The effect's
    // callbacks and evaluation assume a node that still has it, so the bracket only closes.
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(this);
    const NodePtr effectNode = isEffect ? isEffect->getNode() : NodePtr();
    if (isEffect && (!effectNode || !effectNode->hasEffectAttached())) {
        QMutexLocker l(&_imp->evaluationBlockedMutex);
        _imp->knobChanged.clear();
        if (_imp->evaluationBlocked > 0) {
            --_imp->evaluationBlocked;
        }
        if (_imp->evaluationBlocked == 0) {
            _imp->abortAtEndOfChanges = false;
            _imp->nbSignificantChangesDuringEvaluationBlock = 0;
            _imp->nbChangesDuringEvaluationBlock = 0;
            _imp->nbChangesRequiringMetadataRefresh = 0;
        }

        return false;
    }

    // Every holder the change reaches through its listeners ends its changes inside this one.
    Node::ValueChangeCascade cascade;

    bool thisChangeSignificant = false;
    bool thisBracketHadChange = false;
    KnobChanges knobChanged;
    {
        QMutexLocker l(&_imp->evaluationBlockedMutex);

        knobChanged = _imp->knobChanged;
        for (KnobChanges::iterator it = knobChanged.begin(); it != knobChanged.end(); ++it) {
            if ( it->knob->getEvaluateOnChange() ) {
                thisChangeSignificant = true;
            }

            if ( !it->valueChangeBlocked && it->knob->getIsMetadataSlave() ) {
                ++_imp->nbChangesRequiringMetadataRefresh;
            }
        }
        if (thisChangeSignificant) {
            ++_imp->nbSignificantChangesDuringEvaluationBlock;
        }
        if ( !knobChanged.empty() ) {
            ++_imp->nbChangesDuringEvaluationBlock;
            thisBracketHadChange = true;
        }

        _imp->knobChanged.clear();
    }
    KnobIPtr firstKnobChanged;
    ValueChangedReasonEnum firstKnobReason = eValueChangedReasonNatronGuiEdited;
    if ( !knobChanged.empty() ) {
        firstKnobChanged = knobChanged.begin()->knob;
        firstKnobReason = knobChanged.begin()->reason;
    }
    bool isChangeDueToTimeChange = firstKnobReason == eValueChangedReasonTimeChanged;
    bool isLoadingProject = false;
    if ( getApp() ) {
        isLoadingProject = getApp()->getProject()->isLoadingProject();
    }

    // If the node is currently modifying its input, do not ask for a render
    // because at then end of the inputChanged handler, it will ask for a refresh
    // and a rebuild of the inputs tree.
    const bool duringInputChangeAction = isMT && effectNode && effectNode->duringInputChangedAction();

    // Increment hash only if significant
    if (thisChangeSignificant && thisBracketHadChange && !isLoadingProject && !duringInputChangeAction && !isChangeDueToTimeChange) {
        onSignificantEvaluateAboutToBeCalled( firstKnobChanged.get() );
    }

    bool guiFrozen = firstKnobChanged ? getApp() && firstKnobChanged->getKnobGuiPointer() && firstKnobChanged->getKnobGuiPointer()->isGuiFrozenForPlayback() : false;

    // Call instanceChanged on each knob
    bool ret = false;
    for (KnobChanges::iterator it = knobChanged.begin(); it != knobChanged.end(); ++it) {
        if (it->knob && !it->valueChangeBlocked && !isLoadingProject) {
            if ( !it->originatedFromMainThread && !canHandleEvaluateOnChangeInOtherThread() ) {
                Q_EMIT doValueChangeOnMainThread(it->knob.get(), it->originalReason, it->time, it->view, it->originatedFromMainThread);
            } else {
                ret |= onKnobValueChanged_public(it->knob.get(), it->originalReason, it->time, it->view, it->originatedFromMainThread);
            }
        }

        it->knob->computeHasModifications();

        int dimension = -1;
        if (it->dimensionChanged.size() == 1) {
            dimension = *it->dimensionChanged.begin();
        }
        if (!guiFrozen) {
            KnobSignalSlotHandlerPtr handler = it->knob->getSignalSlotHandler();
            if (handler) {
                handler->s_valueChanged(it->view, dimension, it->reason);
            }
            it->knob->checkAnimationLevel(it->view, dimension);
        }

        if ( !it->valueChangeBlocked && !it->knob->isListenersNotificationBlocked() && firstKnobReason != eValueChangedReasonTimeChanged) {
            it->knob->refreshListenersAfterValueChange(it->view, it->originalReason, dimension);
        }
    }

    int evaluationBlocked;
    bool hasHadSignificantChange = false;
    bool hasHadAnyChange = false;
    bool mustRefreshMetadata = false;

    bool mustAbort = false;
    {
        QMutexLocker l(&_imp->evaluationBlockedMutex);
        if (_imp->evaluationBlocked > 0) {
            --_imp->evaluationBlocked;
        }
        evaluationBlocked = _imp->evaluationBlocked;
        if (evaluationBlocked == 0) {
            mustAbort = _imp->abortAtEndOfChanges;
            _imp->abortAtEndOfChanges = false;
            if (_imp->nbSignificantChangesDuringEvaluationBlock) {
                hasHadSignificantChange = true;
            }
            if (_imp->nbChangesRequiringMetadataRefresh) {
                mustRefreshMetadata = true;
            }
            if (_imp->nbChangesDuringEvaluationBlock) {
                hasHadAnyChange = true;
            }
            _imp->nbSignificantChangesDuringEvaluationBlock = 0;
            _imp->nbChangesDuringEvaluationBlock = 0;
            _imp->nbChangesRequiringMetadataRefresh = 0;
        }
    }

    if (mustAbort) {
        abortViewerRendersForEdit();
    }

    // Call getClipPreferences & render
    if ( hasHadAnyChange && !discardRendering && !isLoadingProject && !duringInputChangeAction && !isChangeDueToTimeChange && (evaluationBlocked == 0) ) {
        if (!isMT) {
            Q_EMIT doEvaluateOnMainThread(hasHadSignificantChange, mustRefreshMetadata);
        } else {
            evaluate(hasHadSignificantChange, mustRefreshMetadata);
        }
    }

    return ret;
} // KnobHolder::endChanges

void
KnobHolder::onDoValueChangeOnMainThread(KnobI* knob,
                                        int reason,
                                        double time,
                                        ViewSpec view,
                                        bool originatedFromMT)
{
    assert( QThread::currentThread() == qApp->thread() );
    onKnobValueChanged_public(knob, (ValueChangedReasonEnum)reason, time, view, originatedFromMT);
}

void
KnobHolder::appendValueChange(const KnobIPtr& knob,
                              int dimension,
                              bool refreshGui,
                              double time,
                              ViewSpec view,
                              ValueChangedReasonEnum originalReason,
                              ValueChangedReasonEnum reason)
{
    if ( isInitializingKnobs() ) {
        return;
    }
    {
        QMutexLocker l(&_imp->evaluationBlockedMutex);
        KnobChange* foundChange = 0;
        for (KnobChanges::iterator it = _imp->knobChanged.begin(); it != _imp->knobChanged.end(); ++it) {
            if (it->knob == knob) {
                foundChange = &*it;
                break;
            }
        }
        if (!foundChange) {
            KnobChange p;
            _imp->knobChanged.push_back(p);
            foundChange = &_imp->knobChanged.back();
        }
        assert(foundChange);

        foundChange->reason = reason;
        foundChange->originalReason = originalReason;
        foundChange->originatedFromMainThread = QThread::currentThread() == qApp->thread();
        foundChange->refreshGui |= refreshGui;
        foundChange->time = time;
        foundChange->view = view;
        foundChange->knob = knob;
        foundChange->valueChangeBlocked = knob->isValueChangesBlocked();
        if (dimension == -1) {
            for (int i = 0; i < knob->getDimension(); ++i) {
                foundChange->dimensionChanged.insert(i);
            }
        } else {
            foundChange->dimensionChanged.insert(dimension);
        }

        if ( !foundChange->valueChangeBlocked && knob->getIsMetadataSlave() ) {
            ++_imp->nbChangesRequiringMetadataRefresh;
        }

        if ( knob->getEvaluateOnChange() ) {
            ++_imp->nbSignificantChangesDuringEvaluationBlock;
        }
        ++_imp->nbChangesDuringEvaluationBlock;

        //We do not call instanceChanged now since the hash did not change!
        //Make sure to call it after

        /*if (reason == eValueChangedReasonTimeChanged) {
            return;
           }*/
    }
} // KnobHolder::appendValueChange

void
KnobHolder::beginChanges()
{
    /*
     * Start a begin/end block, actually blocking all evaluations (renders) but not value changed callback.
     */
    bool canSet = canSetValue();
    QMutexLocker l(&_imp->evaluationBlockedMutex);

    ++_imp->evaluationBlocked;
    if (_imp->evaluationBlocked == 1) {
        _imp->canCurrentlySetValue = canSet;
    }
    //std::cout <<"INCR: " << _imp->evaluationBlocked << std::endl;
}

bool
KnobHolder::isEvaluationBlocked() const
{
    QMutexLocker l(&_imp->evaluationBlockedMutex);

    return _imp->evaluationBlocked > 0;
}

bool
KnobHolder::isSetValueCurrentlyPossible() const
{
    {
        QMutexLocker l(&_imp->evaluationBlockedMutex);
        if (_imp->evaluationBlocked > 0) {
            return _imp->canCurrentlySetValue;
        }
    }

    return canSetValue();
}

void
KnobHolder::getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                                  std::set<NodePtr>* metadataSources) const
{
    QMutexLocker k(&_imp->knobsMutex);

    std::set<const KnobHelper*> visited;
    std::vector<KnobIPtr> held;
    for (KnobsVec::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(it->get());
        if (helper) {
            helper->getAllExpressionDependenciesRecursive(nodes, metadataSources, &visited, &held);
        } else {
            (*it)->getAllExpressionDependenciesRecursive(nodes, metadataSources);
        }
    }
}

void
KnobHolder::beginUndoGesture()
{
    _imp->undoGesture.begin();
}

void
KnobHolder::endUndoGesture()
{
    _imp->undoGesture.end();
}

quint64
KnobHolder::getUndoGestureKey() const
{
    return _imp->undoGesture.key();
}

KnobHolder::MultipleParamsEditEnum
KnobHolder::getMultipleParamsEditLevel() const
{
    QMutexLocker l(&_imp->paramsEditLevelMutex);

    return _imp->paramsEditLevel;
}

void
KnobHolder::setMultipleParamsEditLevel(KnobHolder::MultipleParamsEditEnum level)
{
    QMutexLocker l(&_imp->paramsEditLevelMutex);

    if ( appPTR->isBackground() ) {
        _imp->paramsEditLevel = KnobHolder::eMultipleParamsEditOff;
    } else {
        if (level == KnobHolder::eMultipleParamsEditOff) {
            if (_imp->paramsEditRecursionLevel > 0) {
                --_imp->paramsEditRecursionLevel;
            }
            if (_imp->paramsEditRecursionLevel == 0) {
                _imp->paramsEditLevel = KnobHolder::eMultipleParamsEditOff;
            }
            endChanges();
        } else if (level == KnobHolder::eMultipleParamsEditOn) {
            _imp->paramsEditLevel = level;
        } else {
            assert(level == KnobHolder::eMultipleParamsEditOnCreateNewCommand);
            beginChanges();
            if (_imp->paramsEditLevel == KnobHolder::eMultipleParamsEditOff) {
                _imp->paramsEditLevel = KnobHolder::eMultipleParamsEditOnCreateNewCommand;
            }
            ++_imp->paramsEditRecursionLevel;
        }
    }
}

AppInstancePtr
KnobHolder::getApp() const
{
    return _imp->app.lock();
}

void
KnobHolder::initializeKnobsPublic()
{
    {
        InitializeKnobsFlag_RAII __isInitializingKnobsFlag__(this);
        initializeKnobs();
    }
    _imp->knobsInitialized = true;
}

void
KnobHolder::refreshAfterTimeChange(bool isPlayback,
                                   double time)
{
    assert( QThread::currentThread() == qApp->thread() );
    AppInstancePtr app = getApp();
    if ( !app || app->isGuiFrozen() ) {
        return;
    }
    for (std::size_t i = 0; i < _imp->knobs.size(); ++i) {
        _imp->knobs[i]->onTimeChanged(isPlayback, time);
    }
    refreshExtraStateAfterTimeChanged(isPlayback, time);
}

void
KnobHolder::refreshAfterTimeChangeOnlyKnobsWithTimeEvaluation(double time)
{
    assert( QThread::currentThread() == qApp->thread() );
    for (std::size_t i = 0; i < _imp->knobs.size(); ++i) {
        if ( _imp->knobs[i]->evaluateValueChangeOnTimeChange() ) {
            _imp->knobs[i]->onTimeChanged(false, time);
        }
    }
}

void
KnobHolder::refreshInstanceSpecificKnobsOnly(bool isPlayback,
                                             double time)
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( !getApp() || getApp()->isGuiFrozen() ) {
        return;
    }
    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        if ( _imp->knobs[i]->isInstanceSpecific() ) {
            _imp->knobs[i]->onTimeChanged(isPlayback, time);
        }
    }
}

KnobIPtr
KnobHolder::getKnobByName(const std::string & name) const
{
    QMutexLocker k(&_imp->knobsMutex);

    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        if (_imp->knobs[i]->getName() == name) {
            return _imp->knobs[i];
        }
    }

    return KnobIPtr();
}

// Same as getKnobByName expect that if we find the caller, we skip it
KnobIPtr
KnobHolder::getOtherKnobByName(const std::string & name,
                               const KnobI* caller) const
{
    QMutexLocker k(&_imp->knobsMutex);

    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        if (_imp->knobs[i].get() == caller) {
            continue;
        }
        if (_imp->knobs[i]->getName() == name) {
            return _imp->knobs[i];
        }
    }

    return KnobIPtr();
}

const std::vector<KnobIPtr> &
KnobHolder::getKnobs() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->knobs;
}

std::vector<KnobIPtr>
KnobHolder::getKnobs_mt_safe() const
{
    QMutexLocker k(&_imp->knobsMutex);

    return _imp->knobs;
}

void
KnobHolder::beginKnobsValuesChanged_public(ValueChangedReasonEnum reason)
{
    ///cannot run in another thread.
    assert( QThread::currentThread() == qApp->thread() );

    RECURSIVE_ACTION();
    beginKnobsValuesChanged(reason);
}

void
KnobHolder::endKnobsValuesChanged_public(ValueChangedReasonEnum reason)
{
    ///cannot run in another thread.
    assert( QThread::currentThread() == qApp->thread() );

    RECURSIVE_ACTION();
    endKnobsValuesChanged(reason);
}

bool
KnobHolder::onKnobValueChanged_public(KnobI* k,
                                      ValueChangedReasonEnum reason,
                                      double time,
                                      ViewSpec view,
                                      bool originatedFromMainThread)
{
    ///cannot run in another thread.
    assert( QThread::currentThread() == qApp->thread() );
    if (!_imp->knobsInitialized) {
        return false;
    }
    RECURSIVE_ACTION();

    return onKnobValueChanged(k, reason, time, view, originatedFromMainThread);
}

void
KnobHolder::checkIfRenderNeeded()
{
    ///cannot run in another thread.
    assert( QThread::currentThread() == qApp->thread() );
    if ( (getRecursionLevel() == 0) ) {
        endChanges();
    }
}

void
KnobHolder::incrementRedrawNeededCounter()
{
    {
        QMutexLocker k(&_imp->overlayRedrawStackMutex);
        ++_imp->overlayRedrawStack;
    }
}

bool
KnobHolder::checkIfOverlayRedrawNeeded()
{
    {
        QMutexLocker k(&_imp->overlayRedrawStackMutex);
        bool ret = _imp->overlayRedrawStack > 0;
        _imp->overlayRedrawStack = 0;

        return ret;
    }
}

void
KnobHolder::restoreDefaultValues()
{
    assert( QThread::currentThread() == qApp->thread() );

    beginChanges();

    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        KnobButton* isBtn = dynamic_cast<KnobButton*>( _imp->knobs[i].get() );
        KnobSeparator* isSeparator = dynamic_cast<KnobSeparator*>( _imp->knobs[i].get() );

        ///Don't restore buttons and the node label
        if ( ( !isBtn || isBtn->getIsCheckable() ) && !isSeparator && (_imp->knobs[i]->getName() != kUserLabelKnobName) ) {
            for (int d = 0; d < _imp->knobs[i]->getDimension(); ++d) {
                _imp->knobs[i]->resetToDefaultValue(d);
            }
        }
    }
    endChanges();
}

void
KnobHolder::setKnobsFrozen(bool frozen)
{
    {
        QMutexLocker l(&_imp->knobsFrozenMutex);
        if (frozen == _imp->knobsFrozen) {
            return;
        }
        _imp->knobsFrozen = frozen;
    }
    KnobsVec knobs = getKnobs_mt_safe();

    for (U32 i = 0; i < knobs.size(); ++i) {
        knobs[i]->setIsFrozen(frozen);
    }
}

bool
KnobHolder::areKnobsFrozen() const
{
    QMutexLocker l(&_imp->knobsFrozenMutex);

    return _imp->knobsFrozen;
}

bool
KnobHolder::isDequeueingValuesSet() const
{
    {
        QMutexLocker k(&_imp->overlayRedrawStackMutex);

        return _imp->isDequeingValuesSet;
    }
}

bool
KnobHolder::dequeueValuesSet()
{
    assert( QThread::currentThread() == qApp->thread() );
    beginChanges();
    {
        QMutexLocker k(&_imp->overlayRedrawStackMutex);
        _imp->isDequeingValuesSet = true;
    }
    bool ret = false;
    for (U32 i = 0; i < _imp->knobs.size(); ++i) {
        // A value callback can start a render on this thread without waiting for the dequeue: the
        // knobs not reached yet keep their queues until it ends, as they would for any other render.
        if (!canSetValue()) {
            break;
        }
        ret |= _imp->knobs[i]->dequeueValuesSet(false);
    }
    {
        QMutexLocker k(&_imp->overlayRedrawStackMutex);
        _imp->isDequeingValuesSet = false;
    }
    endChanges();

    return ret;
}

double
KnobHolder::getCurrentTime() const
{
    return getApp() ? getApp()->getTimeLine()->currentFrame() : 0;
}

namespace {
typedef std::set<std::pair<const KnobI*, int>> VisitedDimensions;

// Walks the dimension and its masters, each (knob, dimension) once per getHasAnimation() call: a
// chain several knobs share is walked once, and a master cycle ends.
bool
knobDimensionVariesWithTime(KnobIPtr knob,
                            int dimension,
                            VisitedDimensions* visited)
{
    while (knob) {
        if (!visited->insert(std::make_pair(knob.get(), dimension)).second) {
            return false;
        }
        if (!knob->getExpression(dimension).empty()) {
            return true;
        }
        const std::pair<int, KnobIPtr> master = knob->getMaster(dimension);
        // A slaved dimension reads its master's curve, which the next step inspects.
        if (!master.second && knob->canAnimate()) {
            const CurvePtr curve = knob->getCurve(ViewIdx(0), dimension, true);
            if (curve && !curve->isConstant()) {
                return true;
            }
        }
        knob = master.second;
        dimension = master.first;
    }

    return false;
}
} // namespace

void
KnobHolder::onDrivenEditRefused(KnobI* knob,
                                int dimension)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob);
    AppInstancePtr app = getApp();
    if (!helper || !app) {
        return;
    }
    app->showStatusMessage(QString::fromUtf8(helper->getDrivenEditMessage(dimension).c_str()));
}

bool
KnobHolder::getHasAnimation() const
{
    const KnobsVec knobs = getKnobs_mt_safe();
    VisitedDimensions visited;

    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        // A driver's variable may be bound to an animated knob, or come from a context that
        // changes with the frame.
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(it->get());
        if (helper && (helper->hasDrivers() || helper->hasValueOverrides())) {
            return true;
        }
        for (int d = 0; d < (*it)->getDimension(); ++d) {
            if (knobDimensionVariesWithTime(*it, d, &visited)) {
                return true;
            }
        }
    }

    return false;
}

/***************************STRING ANIMATION******************************************/
void
AnimatingKnobStringHelper::cloneExtraData(KnobI* other,
                                          int /*dimension*/,
                                          int /*otherDimension*/)
{
    KnobContentWrite write;
    AnimatingKnobStringHelper* isAnimatedString = dynamic_cast<AnimatingKnobStringHelper*>(other);

    if (isAnimatedString) {
        _animation->clone( isAnimatedString->getAnimation() );
        invalidateContentHash();
    }
}

bool
AnimatingKnobStringHelper::cloneExtraDataAndCheckIfChanged(KnobI* other,
                                                           int /*dimension*/,
                                                           int /*otherDimension*/)
{
    KnobContentWrite write;
    AnimatingKnobStringHelper* isAnimatedString = dynamic_cast<AnimatingKnobStringHelper*>(other);

    if (isAnimatedString) {
        bool changed = _animation->cloneAndCheckIfChanged(isAnimatedString->getAnimation());
        if (changed) {
            invalidateContentHash();
        }

        return changed;
    }

    return false;
}

void
AnimatingKnobStringHelper::cloneExtraData(KnobI* other,
                                          double offset,
                                          const RangeD* range,
                                          int /*dimension*/,
                                          int /*otherDimension*/)
{
    KnobContentWrite write;
    AnimatingKnobStringHelper* isAnimatedString = dynamic_cast<AnimatingKnobStringHelper*>(other);

    if (isAnimatedString) {
        _animation->clone(isAnimatedString->getAnimation(), offset, range);
        invalidateContentHash();
    }
}

AnimatingKnobStringHelper::AnimatingKnobStringHelper(KnobHolder* holder,
                                                     const std::string &description,
                                                     int dimension,
                                                     bool declaredByPlugin)
    : KnobStringBase(holder, description, dimension, declaredByPlugin)
    , _animation( new StringAnimationManager(this) ) // scoped_ptr
{
}

AnimatingKnobStringHelper::~AnimatingKnobStringHelper()
{
}

void
AnimatingKnobStringHelper::stringToKeyFrameValue(double time,
                                                 ViewSpec /*view*/,
                                                 const std::string & v,
                                                 double* returnValue)
{
    KnobContentWrite write;
    _animation->insertKeyFrame(time, v, returnValue);
    invalidateContentHash();
}

void
AnimatingKnobStringHelper::stringFromInterpolatedValue(double interpolated,
                                                       ViewSpec view,
                                                       std::string* returnValue) const
{
    assert( !view.isAll() );
    Q_UNUSED(view);
    _animation->stringFromInterpolatedIndex(interpolated, returnValue);
}

void
AnimatingKnobStringHelper::animationRemoved_virtual(int /*dimension*/)
{
    KnobContentWrite write;
    _animation->clearKeyFrames();
    invalidateContentHash();
}

void
AnimatingKnobStringHelper::keyframeRemoved_virtual(int /*dimension*/,
                                                   double time)
{
    KnobContentWrite write;
    _animation->removeKeyFrame(time);
    invalidateContentHash();
}

std::string
AnimatingKnobStringHelper::getStringAtTime(double time,
                                           ViewSpec view,
                                           int dimension)
{
    std::string ret;

    // assert(!view.isAll());
    // assert(!view.isCurrent()); // not yet implemented
    if ( _animation->hasCustomInterp() ) {
        bool succeeded = false;
        try {
            succeeded = _animation->customInterpolation(time, &ret);
        } catch (...) {
        }

        if (!succeeded) {
            return getValue(dimension, view);
        } else {
            return ret;
        }
    }

    return ret;
}

void
AnimatingKnobStringHelper::setCustomInterpolation(customParamInterpolationV1Entry_t func,
                                                  void* ofxParamHandle)
{
    _animation->setCustomInterpolation(func, ofxParamHandle);
}

void
AnimatingKnobStringHelper::loadAnimation(const std::map<int, std::string> & keyframes)
{
    KnobContentWrite write;
    _animation->load(keyframes);
    invalidateContentHash();
}

void
AnimatingKnobStringHelper::appendExtraContentHash(ContentHasher& h,
                                                  int /*dimension*/) const
{
    std::map<int, std::string> keyframes;
    _animation->save(&keyframes);
    h.appendU64(keyframes.size());
    for (std::map<int, std::string>::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
        h.appendI64(it->first);
        h.appendString(it->second);
    }
}

void
AnimatingKnobStringHelper::saveAnimation(std::map<int, std::string>* keyframes) const
{
    _animation->save(keyframes);
}

/***************************KNOB EXPLICIT TEMPLATE INSTANTIATION******************************************/


template class Knob<int>;
template class Knob<double>;
template class Knob<bool>;
template class Knob<std::string>;

void
removeKnobLinks(const KnobIPtr& knob)
{
    KnobIPtr aliasMaster = knob->getAliasMaster();
    if (aliasMaster) {
        knob->setKnobAsAliasOfThis(aliasMaster, false);
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (knob->isSlave(i)) {
            knob->unSlave(i, false);
        }
        // Two-way links go too; aliases of this knob stay, as its alias master link did above.
        if (knob->getLinkGroup(i) && !knob->isLinkPermanent(i)) {
            knob->leaveLinkGroups(i);
        }
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Knob.cpp"
