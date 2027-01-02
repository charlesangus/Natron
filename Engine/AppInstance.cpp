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
#undef Py_LIMITED_API  // Needed for PyRun_SimpleString
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "AppInstance.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring> // strlen
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QPointer>
#include <QSettings>
#include <QStringList>
#include <QTextStream>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QtConcurrentMap> // QtCore on Qt4, QtConcurrent on Qt5

// ofxhPropertySuite.h:565:37: warning: 'this' pointer cannot be null in well-defined C++ code; comparison may be assumed to always evaluate to true [-Wtautological-undefined-compare]
// clang-format off
CLANG_DIAG_OFF(unknown-pragmas)
CLANG_DIAG_OFF(tautological-undefined-compare) // appeared in clang 3.5
#include <ofxhImageEffect.h>
CLANG_DIAG_ON(tautological-undefined-compare)
CLANG_DIAG_ON(unknown-pragmas)
// clang-format on

#include <SequenceParsing.h> // removePath

#include "Global/QtCompat.h" // removeFileExtension
#include "Global/PythonUtils.h"

#include "Engine/AbortWatchdog.h"
#include "Engine/BlockingBackgroundRender.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileDownloader.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/GroupOutput.h"
#include "Engine/KnobFile.h"
#include "Engine/LiveSession/SessionClient.h"
#include "Engine/LiveSession/SessionHost.h"
#include "Engine/LiveSession/SessionPersonalViewer.h"
#include "Engine/LiveSession/SessionPresence.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/ReadTimeDomainKnobs.h"
#include "Engine/Nodes/Merge/Dissolve.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Merge/Switch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Plugin.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/ProjectTemplate.h"
#include "Engine/RFV.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewerInstance.h"

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

FlagSetter::FlagSetter(bool initialValue,
                       bool* p)
    : p(p)
    , lock(0)
{
    *p = initialValue;
}

FlagSetter::FlagSetter(bool initialValue,
                       bool* p,
                       QMutex* mutex)
    : p(p)
    , lock(mutex)
{
    lock->lock();
    *p = initialValue;
    lock->unlock();
}

FlagSetter::~FlagSetter()
{
    if (lock) {
        lock->lock();
    }
    *p = !*p;
    if (lock) {
        lock->unlock();
    }
}

FlagIncrementer::FlagIncrementer(int* p)
    : p(p)
    , lock(0)
{
    *p = *p + 1;
}

FlagIncrementer::FlagIncrementer(int* p,
                                 QMutex* mutex)
    : p(p)
    , lock(mutex)
{
    lock->lock();
    *p = *p + 1;
    lock->unlock();
}

FlagIncrementer::~FlagIncrementer()
{
    if (lock) {
        lock->lock();
    }
    *p = *p - 1;
    if (lock) {
        lock->unlock();
    }
}

struct RenderQueueItem
{
    AppInstance::RenderWork work;
    QString sequenceName;
    QString savePath;
    ProcessHandlerPtr process;
};

struct AppInstancePrivate
{
    Q_DECLARE_TR_FUNCTIONS(AppInstance)

public:
    AppInstance* _publicInterface;
    ProjectPtr _currentProject; //< ptr to the project
    std::unique_ptr<CurveNetCookScheduler> curveNetCookScheduler;
    std::unique_ptr<CurveNetKnobDrivers> curveNetKnobDrivers;
    std::unique_ptr<CurveNetReadPins> curveNetReadPins;
    std::unique_ptr<CurveNetExports> curveNetExports;
    int _appID; //< the unique ID of this instance (or window)
    std::atomic<const Node*> _viewerActiveForRenders { nullptr };
    mutable QMutex creatingGroupMutex;

    //When a pyplug is created
    int _creatingGroup;
    // True when a pyplug is being created internally without being shown to the user
    bool _creatingInternalNode;

    //When a node is created, it gets appended to this list (since for a PyPlug more than 1 node can be created)
    std::list<NodePtr> _creatingNodeQueue;

    //When a node tree is created
    int _creatingTree;

    // The toolset scripts running, each of which also counts in _creatingGroup and _creatingTree.
    int _runningToolsets;
    mutable QMutex draftEditsMutex;
    std::list<NodeWPtr> draftEdits;
    mutable QMutex renderQueueMutex;
    std::list<RenderQueueItem> renderQueue, activeRenders;
    // Files saved for render processes that a task may still restart from, guarded by renderQueueMutex.
    QStringList renderSaveFiles;
    mutable QMutex invalidExprKnobsMutex;
    // Knobs with an invalid expression, indexed by the names their invalid expressions mention
    // so that a change rechecks only those that may mention it. Those whose names cannot be
    // read from the text are rechecked on every change.
    struct InvalidExprEntry {
        KnobIWPtr knob;
        std::set<std::string> names;
        bool always;

        InvalidExprEntry()
            : knob()
            , names()
            , always(false)
        {
        }
    };

    std::map<const KnobI*, InvalidExprEntry> invalidExprKnobs;
    std::unordered_map<std::string, std::set<const KnobI*>> invalidExprKnobsByName;
    std::set<const KnobI*> invalidExprKnobsAlways;
    U64 invalidExprRechecks;
    int invalidExprRecheckBatchDepth;
    std::set<std::string> invalidExprRecheckBatchNames;

    void unindexInvalidExpressionKnob(const KnobI* knob, const InvalidExprEntry& entry)
    {
        for (std::set<std::string>::const_iterator it = entry.names.begin(); it != entry.names.end(); ++it) {
            std::unordered_map<std::string, std::set<const KnobI*>>::iterator found = invalidExprKnobsByName.find(*it);
            if (found != invalidExprKnobsByName.end()) {
                found->second.erase(knob);
                if (found->second.empty()) {
                    invalidExprKnobsByName.erase(found);
                }
            }
        }
        invalidExprKnobsAlways.erase(knob);
    }

    void indexInvalidExpressionKnob(const KnobI* knob, const InvalidExprEntry& entry)
    {
        std::map<const KnobI*, InvalidExprEntry>::iterator found = invalidExprKnobs.find(knob);
        if (found != invalidExprKnobs.end()) {
            unindexInvalidExpressionKnob(knob, found->second);
            found->second = entry;
        } else {
            invalidExprKnobs.insert(std::make_pair(knob, entry));
        }
        for (std::set<std::string>::const_iterator it = entry.names.begin(); it != entry.names.end(); ++it) {
            invalidExprKnobsByName[*it].insert(knob);
        }
        if (entry.always) {
            invalidExprKnobsAlways.insert(knob);
        }
    }

    void eraseInvalidExpressionKnob(const KnobI* knob)
    {
        std::map<const KnobI*, InvalidExprEntry>::iterator found = invalidExprKnobs.find(knob);
        if (found != invalidExprKnobs.end()) {
            unindexInvalidExpressionKnob(knob, found->second);
            invalidExprKnobs.erase(found);
        }
    }

    ProjectBeingLoadedInfo projectBeingLoaded;

    AppInstance::NodeCreationContext creationContext;

    std::shared_ptr<UndoRecorderI> undoRecorder;
    int replayingUndo;
    int applyingGraphOps;

    // The project knobs declared as attributes of the app object, by name.
    std::map<std::string, KnobIWPtr> pythonProjectParams;

    bool quitRequested = false; //< quit() or quitNow() has been called, main thread only

    std::unique_ptr<TakeName> currentTake;
    // Weak, so switching or closing the Library's catalog releases its file lock even while windows that
    // opened a take from it stay open.
    std::weak_ptr<PhotoCatalog> photoCatalog;

    AppInstancePrivate(int appID,
                       AppInstance* app)

        : _publicInterface(app)
        , _currentProject()
        , _appID(appID)
        , creatingGroupMutex()
        , _creatingGroup(0)
        , _creatingInternalNode(false)
        , _creatingNodeQueue()
        , _creatingTree(0)
        , _runningToolsets(0)
        , renderQueueMutex()
        , renderQueue()
        , activeRenders()
        , renderSaveFiles()
        , invalidExprKnobsMutex()
        , invalidExprKnobs()
        , invalidExprKnobsByName()
        , invalidExprKnobsAlways()
        , invalidExprRechecks(0)
        , invalidExprRecheckBatchDepth(0)
        , projectBeingLoaded()
        , creationContext()
        , undoRecorder()
        , replayingUndo(0)
        , applyingGraphOps(0)
        , pythonProjectParams()
    {
    }

    void applyNodeCreationContext(const Plugin* plugin, CreateNodeArgs& args);

    // The collection a node made from args goes in once applyNodeCreationContext() ran, null for
    // the project.
    NodeCollectionPtr creationCollectionOf(const CreateNodeArgs& args) const;

    // Whether the user may create plugin, which is not user creatable, where args put it.
    bool hostsInternalPlugin(const Plugin& plugin, const CreateNodeArgs& args) const;

    void declareCurrentAppVariable_Python();


    void executeCommandLinePythonCommands(const CLArgs& args);

    bool validateRenderOptions(const AppInstance::RenderWork& w,
                               int* firstFrame,
                               int* lastFrame,
                               int* frameStep);

    void getSequenceNameFromWriter(const OutputEffectInstance* writer, QString* sequenceName);

    void startRenderingFullSequence(bool blocking, const RenderQueueItem& writerWork);

    // Starts a render already in activeRenders.
    void launchRender(const RenderQueueItem& item);

    // Whether item may start beside the active renders, under renderQueueMutex. A render in a
    // separate process waits for every other render; one in this process waits only for the
    // others in this process, so a foreground render never waits behind a background one while
    // its dialog blocks the interface.
    bool canStartNow(const RenderQueueItem& item) const;

    void makeRenderProcess(RenderQueueItem* item);

    void startOrQueueRenders(bool blocking, std::list<RenderQueueItem> items);

    // Owned. A session's object is only deleted through scheduleDeletion(): the session may end
    // from one of its signals, or while it runs the event loop.
    SessionHost* sessionHost = nullptr;
    SessionClient* sessionClient = nullptr;
    QString sessionAddress;
    QString sessionDisplayName;
    NodeWPtr personalViewer;

    void forgetPersonalViewer(bool quiet);

    void onClientLeft(SessionClient* client, const QString& reason);

    // Ends the session without telling the app's listeners, which are going away.
    void endLiveSessionQuietly();
};

void
AppInstancePrivate::forgetPersonalViewer(bool quiet)
{
    sessionDisplayName.clear();
    const bool had = !personalViewer.expired();
    personalViewer.reset();
    if (had && !quiet) {
        Q_EMIT _publicInterface->liveSessionPersonalViewerChanged();
    }
}

void
AppInstancePrivate::onClientLeft(SessionClient* client,
                                 const QString& reason)
{
    if (client != sessionClient) {
        return;
    }
    sessionClient = nullptr;
    sessionAddress.clear();
    client->disconnect(_publicInterface);
    client->scheduleDeletion();
    forgetPersonalViewer(false);
    if (_currentProject->getLiveSessionRole() == Project::LiveSessionRole::eClient) {
        _currentProject->detachFromLiveSession();
    }
    Q_EMIT _publicInterface->liveSessionEnded(reason);
    Q_EMIT _publicInterface->liveSessionChanged();
}

void
AppInstancePrivate::endLiveSessionQuietly()
{
    if (sessionClient) {
        SessionClient* client = sessionClient;
        sessionClient = nullptr;
        client->disconnect(_publicInterface);
        client->leave(QString());
        client->scheduleDeletion();
    }
    if (sessionHost) {
        SessionHost* host = sessionHost;
        sessionHost = nullptr;
        host->disconnect(_publicInterface);
        host->stop();
        host->scheduleDeletion();
    }
    sessionAddress.clear();
    forgetPersonalViewer(true);
}

AppInstance::AppInstance(int appID)
    : QObject()
    , _imp( new AppInstancePrivate(appID, this) )
{
    _imp->curveNetCookScheduler.reset(new CurveNetCookScheduler(this));
    _imp->curveNetKnobDrivers.reset(new CurveNetKnobDrivers);
    _imp->curveNetReadPins.reset(new CurveNetReadPins(_imp->curveNetCookScheduler.get()));
    _imp->curveNetExports.reset(new CurveNetExports(this));
}

AppInstance::~AppInstance()
{
    _imp->endLiveSessionQuietly();
    _imp->curveNetExports.reset();
    _imp->curveNetReadPins.reset();
    _imp->curveNetCookScheduler.reset();
    _imp->curveNetKnobDrivers.reset();
    _imp->_currentProject->clearNodesBlocking();
}

CurveNetCookScheduler*
AppInstance::getCurveNetCookScheduler() const
{
    return _imp->curveNetCookScheduler.get();
}

CurveNetKnobDrivers*
AppInstance::getCurveNetKnobDrivers() const
{
    return _imp->curveNetKnobDrivers.get();
}

CurveNetReadPins*
AppInstance::getCurveNetReadPins() const
{
    return _imp->curveNetReadPins.get();
}

CurveNetExports*
AppInstance::getCurveNetExports() const
{
    return _imp->curveNetExports.get();
}

const ProjectBeingLoadedInfo&
AppInstance::getProjectBeingLoadedInfo() const
{
    assert(QThread::currentThread() == qApp->thread());
    return _imp->projectBeingLoaded;
}

void
AppInstance::setProjectBeingLoadedInfo(const ProjectBeingLoadedInfo& info)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->projectBeingLoaded = info;
}

void
AppInstance::noteDraftEdit(const NodePtr& node)
{
    if (!node) {
        return;
    }
    QMutexLocker k(&_imp->draftEditsMutex);
    for (const NodeWPtr& edit : _imp->draftEdits) {
        if (edit.lock() == node) {
            return;
        }
    }
    _imp->draftEdits.push_back(node);
}

void
AppInstance::clearDraftEdits()
{
    QMutexLocker k(&_imp->draftEditsMutex);
    _imp->draftEdits.clear();
}

bool
AppInstance::draftAppliesToEdits() const
{
    const std::list<NodePtr> edits = getDraftEdits();
    if (edits.empty()) {
        return true;
    }
    for (const NodePtr& node : edits) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (!effect || !effect->isPointOp()) {
            return true;
        }
    }

    return false;
}

std::list<NodePtr>
AppInstance::getDraftEdits() const
{
    std::list<NodePtr> edits;
    QMutexLocker k(&_imp->draftEditsMutex);
    for (const NodeWPtr& edit : _imp->draftEdits) {
        if (const NodePtr node = edit.lock()) {
            edits.push_back(node);
        }
    }

    return edits;
}

const std::list<NodePtr>&
AppInstance::getNodesBeingCreated() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->_creatingNodeQueue;
}

std::list<NodePtr>
AppInstance::getViewerNodesByRecentActivity() const
{
    std::list<NodePtr> viewers;
    const NodePtr active = getActiveViewerNode();
    if (active) {
        viewers.push_back(active);
    }

    return viewers;
}

void
AppInstance::setViewerActiveForRenders(const Node* viewer)
{
    _imp->_viewerActiveForRenders.store(viewer, std::memory_order_relaxed);
}

bool
AppInstance::isViewerActiveForRenders(const Node* viewer) const
{
    const Node* active = _imp->_viewerActiveForRenders.load(std::memory_order_relaxed);

    return !active || (active == viewer);
}

NodePtr
AppInstance::getActiveViewerNode() const
{
    ViewerInstance* last = getLastViewerUsingTimeline();
    NodePtr node = last ? last->getNode() : NodePtr();
    if (node) {
        return node;
    }
    ProjectPtr project = getProject();
    const NodesList nodes = project ? project->getNodes() : NodesList();
    for (const NodePtr& candidate : nodes) {
        if (candidate && candidate->isEffectViewer() && candidate->isActivated()) {
            return candidate;
        }
    }

    return NodePtr();
}

bool
AppInstance::isCreatingNodeTree() const
{
    QMutexLocker k(&_imp->creatingGroupMutex);

    return _imp->_creatingTree;
}

void
AppInstance::setUndoRecorder(const std::shared_ptr<UndoRecorderI>& recorder)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->undoRecorder = recorder;
}

std::shared_ptr<UndoRecorderI>
AppInstance::getUndoRecorder() const
{
    return _imp->undoRecorder;
}

std::shared_ptr<UndoRecorderI>
AppInstance::getRecordingUndoRecorder() const
{
    if (!_imp->undoRecorder || (QThread::currentThread() != qApp->thread())) {
        return std::shared_ptr<UndoRecorderI>();
    }
    if (_imp->replayingUndo) {
        return std::shared_ptr<UndoRecorderI>();
    }
    {
        // A toolset's network is the user's edit, unlike a loaded project or a PyPlug's contents;
        // anything those build from within a toolset still counts beyond the toolset's own share.
        QMutexLocker k(&_imp->creatingGroupMutex);
        if ((_imp->_creatingTree > _imp->_runningToolsets) || (_imp->_creatingGroup > _imp->_runningToolsets)) {
            return std::shared_ptr<UndoRecorderI>();
        }
    }
    if (_imp->_currentProject && (_imp->_currentProject->isLoadingProject() || _imp->_currentProject->isProjectClosing())) {
        return std::shared_ptr<UndoRecorderI>();
    }
    if (!_imp->undoRecorder->isRecording()) {
        return std::shared_ptr<UndoRecorderI>();
    }

    return _imp->undoRecorder;
}

void
AppInstance::setReplayingUndo(bool replaying)
{
    assert(QThread::currentThread() == qApp->thread());
    if (replaying) {
        ++_imp->replayingUndo;
    } else if (_imp->replayingUndo > 0) {
        --_imp->replayingUndo;
    }
}

bool
AppInstance::isReplayingUndo() const
{
    return _imp->replayingUndo > 0;
}

void
AppInstance::setApplyingGraphOps(bool applying)
{
    assert(QThread::currentThread() == qApp->thread());
    if (applying) {
        ++_imp->applyingGraphOps;
    } else if (_imp->applyingGraphOps > 0) {
        --_imp->applyingGraphOps;
    }
}

bool
AppInstance::isApplyingGraphOps() const
{
    return _imp->applyingGraphOps > 0;
}

void
AppInstance::setIsCreatingNodeTree(bool b)
{
    QMutexLocker k(&_imp->creatingGroupMutex);

    if (b) {
        ++_imp->_creatingTree;
    } else {
        if (_imp->_creatingTree >= 1) {
            --_imp->_creatingTree;
        } else {
            _imp->_creatingTree = 0;
        }
    }
}

void
AppInstance::checkForNewVersion() const
{
    FileDownloader* downloader = new FileDownloader( QUrl( QString::fromUtf8(NATRON_LATEST_VERSION_URL) ), false );
    QObject::connect( downloader, SIGNAL(downloaded()), this, SLOT(newVersionCheckDownloaded()) );
    QObject::connect( downloader, SIGNAL(error()), this, SLOT(newVersionCheckError()) );

    ///make the call blocking
    QEventLoop loop;

    connect( downloader->getReply(), SIGNAL(finished()), &loop, SLOT(quit()) );
    loop.exec();
}

//return -1 if a < b, 0 if a == b and 1 if a > b
//Returns -2 if not understood
static
int
compareDevStatus(const QString& a,
                 const QString& b)
{
    if ( ( a == QString::fromUtf8(NATRON_DEVELOPMENT_DEVEL) ) || ( a == QString::fromUtf8(NATRON_DEVELOPMENT_SNAPSHOT) ) ) {
        //Do not try updates when update available is a dev build
        return -1;
    } else if ( ( b == QString::fromUtf8(NATRON_DEVELOPMENT_DEVEL) ) || ( b == QString::fromUtf8(NATRON_DEVELOPMENT_SNAPSHOT) ) ) {
        //This is a dev build, do not try updates
        return -1;
    } else if ( a == QString::fromUtf8(NATRON_DEVELOPMENT_ALPHA) ) {
        if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_ALPHA) ) {
            return 0;
        } else {
            return -1;
        }
    } else if ( a == QString::fromUtf8(NATRON_DEVELOPMENT_BETA) ) {
        if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_ALPHA) ) {
            return 1;
        } else if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_BETA) ) {
            return 0;
        } else {
            return -1;
        }
    } else if ( a == QString::fromUtf8(NATRON_DEVELOPMENT_RELEASE_CANDIDATE) ) {
        if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_ALPHA) ) {
            return 1;
        } else if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_BETA) ) {
            return 1;
        } else if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_RELEASE_CANDIDATE) ) {
            return 0;
        } else {
            return -1;
        }
    } else if ( a == QString::fromUtf8(NATRON_DEVELOPMENT_RELEASE_STABLE) ) {
        if ( b == QString::fromUtf8(NATRON_DEVELOPMENT_RELEASE_STABLE) ) {
            return 0;
        } else {
            return 1;
        }
    }
    assert(false);

    return -2;
}

void
AppInstance::newVersionCheckDownloaded()
{
    FileDownloader* downloader = qobject_cast<FileDownloader*>( sender() );

    assert(downloader);

    QString extractedFileVersionStr, extractedSoftwareVersionStr, extractedDevStatusStr, extractedBuildNumberStr;
    QString fileVersionTag( QString::fromUtf8("File version: ") );
    QString softwareVersionTag( QString::fromUtf8("Software version: ") );
    QString devStatusTag( QString::fromUtf8("Development status: ") );
    QString buildNumberTag( QString::fromUtf8("Build number: ") );
    QString data( QString::fromUtf8( downloader->downloadedData() ) );
    QTextStream ts(&data);

    while ( !ts.atEnd() ) {
        QString line = ts.readLine();
        if ( line.startsWith( QChar::fromLatin1('#') ) || line.startsWith( QChar::fromLatin1('\n') ) ) {
            continue;
        }

        if ( line.startsWith(fileVersionTag) ) {
            int i = fileVersionTag.size();
            while ( i < line.size() && !line.at(i).isSpace() ) {
                extractedFileVersionStr.push_back( line.at(i) );
                ++i;
            }
        } else if ( line.startsWith(softwareVersionTag) ) {
            int i = softwareVersionTag.size();
            while ( i < line.size() && !line.at(i).isSpace() ) {
                extractedSoftwareVersionStr.push_back( line.at(i) );
                ++i;
            }
        } else if ( line.startsWith(devStatusTag) ) {
            int i = devStatusTag.size();
            while ( i < line.size() && !line.at(i).isSpace() ) {
                extractedDevStatusStr.push_back( line.at(i) );
                ++i;
            }
        } else if ( line.startsWith(buildNumberTag) ) {
            int i = buildNumberTag.size();
            while ( i < line.size() && !line.at(i).isSpace() ) {
                extractedBuildNumberStr.push_back( line.at(i) );
                ++i;
            }
        }
    }

    downloader->deleteLater();


    if ( extractedFileVersionStr.isEmpty() || (extractedFileVersionStr.toInt() < NATRON_LAST_VERSION_FILE_VERSION) ) {
        //The file cannot be decoded here
        return;
    }


    QStringList versionDigits = extractedSoftwareVersionStr.split( QChar::fromLatin1('.') );

    ///we only understand 3 digits formed version numbers
    if (versionDigits.size() != 3) {
        return;
    }


    int buildNumber = extractedBuildNumberStr.toInt();
    int major = versionDigits[0].toInt();
    int minor = versionDigits[1].toInt();
    int revision = versionDigits[2].toInt();
    const QString currentDevStatus = QString::fromUtf8(NATRON_DEVELOPMENT_STATUS);
    int devStatCompare = compareDevStatus(extractedDevStatusStr, currentDevStatus);
    int versionEncoded = NATRON_VERSION_ENCODE(major, minor, revision);
    bool hasUpdate = false;

    if ( (versionEncoded > NATRON_VERSION_ENCODED) ||
         ( ( versionEncoded == NATRON_VERSION_ENCODED) &&
           ( ( devStatCompare > 0) || ( ( devStatCompare == 0) && ( buildNumber > NATRON_BUILD_NUMBER) ) ) ) ) {
        if (devStatCompare == 0) {
            if ( ( buildNumber > NATRON_BUILD_NUMBER) && ( versionEncoded == NATRON_VERSION_ENCODED) ) {
                hasUpdate = true;
            } else if (versionEncoded > NATRON_VERSION_ENCODED) {
                hasUpdate = true;
            }
        } else {
            hasUpdate = true;
        }
    }
    if (hasUpdate) {
        const QString popen = QString::fromUtf8("<p>");
        const QString pclose = QString::fromUtf8("</p>");
        QString text =  popen
               + tr("Updates for %1 are now available for download.")
               .arg( QString::fromUtf8(NATRON_APPLICATION_NAME) )
               + pclose
               + popen
               + tr("You are currently using %1 version %2 - %3.")
               .arg( QString::fromUtf8(NATRON_APPLICATION_NAME) )
               .arg( QString::fromUtf8(NATRON_VERSION_STRING) )
               .arg( QString::fromUtf8(NATRON_DEVELOPMENT_STATUS) )
               + pclose
               + popen
               + tr("The latest version of %1 is version %4 - %5.")
               .arg( QString::fromUtf8(NATRON_APPLICATION_NAME) )
               .arg(extractedSoftwareVersionStr)
               .arg(extractedDevStatusStr)
               + pclose
               + popen
               + tr("You can download it from %1.")
               .arg( QString::fromUtf8("<a href=\"https://natrongithub.github.io/#download\">"
                                       "natrongithub.github.io</a>") )
               + pclose;
        Notifications::info(tr("New version").toStdString(), text.toStdString(), true);
    }
} // AppInstance::newVersionCheckDownloaded

void
AppInstance::newVersionCheckError()
{
    ///Nothing to do,
    FileDownloader* downloader = qobject_cast<FileDownloader*>( sender() );

    assert(downloader);
    downloader->deleteLater();
}

void
AppInstance::getWritersWorkForCL(const CLArgs& cl,
                                 std::list<AppInstance::RenderWork>& requests)
{
    const std::list<CLArgs::WriterArg>& writers = cl.getWriterArgs();

    for (std::list<CLArgs::WriterArg>::const_iterator it = writers.begin(); it != writers.end(); ++it) {
        NodePtr writerNode;
        if (!it->mustCreate) {
            std::string writerName = it->name.toStdString();
            writerNode = getNodeByFullySpecifiedName(writerName);

            if (!writerNode) {
                QString s = tr("%1 does not belong to the project file. Please enter a valid Write node script-name.").arg(it->name);
                throw std::invalid_argument( s.toStdString() );
            } else {
                if ( !writerNode->isOutputNode() ) {
                    QString s = tr("%1 is not an output node! It cannot render anything.").arg(it->name);
                    throw std::invalid_argument( s.toStdString() );
                }
                if (writerNode->isEffectViewer()) {
                    QString s = tr("%1 is a Viewer, which cannot render without the GUI.").arg(it->name);
                    throw std::invalid_argument(s.toStdString());
                }
            }

            if ( !it->filename.isEmpty() ) {
                KnobIPtr fileKnob = writerNode->getKnobByName(kOfxImageEffectFileParamName);
                if (fileKnob) {
                    KnobOutputFile* outFile = dynamic_cast<KnobOutputFile*>( fileKnob.get() );
                    if (outFile) {
                        outFile->setValue( it->filename.toStdString() );
                    }
                }
            }
        } else {
            CreateNodeArgs args(PLUGINID_NATRON_WRITE, getProject());
            args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
            args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            writerNode = createWriter( it->filename.toStdString(), args );
            if (!writerNode) {
                throw std::runtime_error( tr("Failed to create writer for %1.").arg(it->filename).toStdString() );
            }

            //Connect the writer to the corresponding Output node input
            NodePtr output = getProject()->getNodeByFullySpecifiedName( it->name.toStdString() );
            if (!output) {
                throw std::invalid_argument( tr("%1 is not the name of a valid Output node of the script").arg(it->name).toStdString() );
            }
            GroupOutput* isGrpOutput = dynamic_cast<GroupOutput*>( output->getEffectInstance().get() );
            if (!isGrpOutput) {
                throw std::invalid_argument( tr("%1 is not the name of a valid Output node of the script").arg(it->name).toStdString() );
            }
            NodePtr outputInput = output->getRealInput(0);
            if (outputInput) {
                writerNode->connectInput(outputInput, 0);
            }
        }

        assert(writerNode);
        OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>( writerNode->getEffectInstance().get() );

        if ( cl.hasFrameRange() ) {
            const std::list<std::pair<int, std::pair<int, int> > >& frameRanges = cl.getFrameRanges();
            for (std::list<std::pair<int, std::pair<int, int> > >::const_iterator it2 = frameRanges.begin(); it2 != frameRanges.end(); ++it2) {
                AppInstance::RenderWork r( effect, it2->second.first, it2->second.second, it2->first, cl.areRenderStatsEnabled() );
                requests.push_back(r);
            }
        } else {
            AppInstance::RenderWork r( effect, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), std::numeric_limits<int>::min(), cl.areRenderStatsEnabled() );
            requests.push_back(r);
        }
    }
} // AppInstance::getWritersWorkForCL

void
AppInstancePrivate::executeCommandLinePythonCommands(const CLArgs& args)
{
    UndoSuppressGuard noUndo(_publicInterface->shared_from_this());
    const std::list<std::string>& commands = args.getPythonCommands();

    for (std::list<std::string>::const_iterator it = commands.begin(); it != commands.end(); ++it) {
        std::string err;
        std::string output;
        bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(*it, &err, &output);
        if (!ok) {
            const QString sp( QString::fromUtf8(" ") );
            QString m = tr("Failed to execute the following Python command:") + sp +
                        QString::fromUtf8( it->c_str() ) + sp +
                        tr("Error:") + sp +
                        QString::fromUtf8( err.c_str() );
            throw std::runtime_error( m.toStdString() );
        } else if ( !output.empty() ) {
            std::cout << output << std::endl;
        }
    }
}

void
AppInstance::executeCommandLinePythonCommands(const CLArgs& args)
{
    _imp->executeCommandLinePythonCommands(args);
}

void
AppInstance::load(const CLArgs& cl,
                  bool makeEmptyInstance)
{
    // Initialize the knobs of the project before loading anything else.
    assert(!_imp->_currentProject); // < This function may only be called once per AppInstance
    _imp->_currentProject = Project::create( shared_from_this() );
    _imp->_currentProject->initializeKnobsPublic();

    loadInternal(cl, makeEmptyInstance);
}

void
AppInstance::loadInternal(const CLArgs& cl,
                          bool makeEmptyInstance)
{
    try {
        declareCurrentAppVariable_Python();
    } catch (const std::exception& e) {
        throw std::runtime_error( e.what() );
    }

    if (makeEmptyInstance) {
        return;
    }

    executeCommandLinePythonCommands(cl);

    QString exportDocPath = cl.getExportDocsPath();
    if ( !exportDocPath.isEmpty() ) {
        exportDocs(exportDocPath);

        return;
    }

    ///if the app is a background project autorun and the project name is empty just throw an exception.
    if ( ( (appPTR->getAppType() == AppManager::eAppTypeBackgroundAutoRun) ||
           ( appPTR->getAppType() == AppManager::eAppTypeBackgroundAutoRunLaunchedFromGui) ) ) {
        const QString& scriptFilename =  cl.getScriptFilename();

        if ( scriptFilename.isEmpty() ) {
            // cannot start a background process without a file
            throw std::invalid_argument( tr("Project file name is empty.").toStdString() );
        }


        QFileInfo info(scriptFilename);
        if ( !info.exists() ) {
            throw std::invalid_argument( tr("%1: No such file.").arg(scriptFilename).toStdString() );
        }

        std::list<AppInstance::RenderWork> writersWork;

        if (info.suffix() == QString::fromUtf8("py")) {
            ///Load the python script
            loadPythonScript(info);
        } else {
            // Anything else is a bundle, a folder or a project.yaml; the loader explains what it
            // refuses.
            // A file saved for this render process stays: the app that saved it may restart the
            // render from it, and deletes it itself.
            if (!_imp->_currentProject->loadProject(info.path(), info.fileName())) {
                throw std::invalid_argument(tr("Project file loading failed.").toStdString());
            }
        }

        // exec the python script specified via --onload
        const QString& extraOnProjectCreatedScript = cl.getDefaultOnProjectLoadedScript();
        if ( !extraOnProjectCreatedScript.isEmpty() ) {
            QFileInfo cbInfo(extraOnProjectCreatedScript);
            if ( cbInfo.exists() ) {
                loadPythonScript(cbInfo);
            }
        }


        getWritersWorkForCL(cl, writersWork);


        ///Set reader parameters if specified from the command-line
        const std::list<CLArgs::ReaderArg>& readerArgs = cl.getReaderArgs();
        for (std::list<CLArgs::ReaderArg>::const_iterator it = readerArgs.begin(); it != readerArgs.end(); ++it) {
            std::string readerName = it->name.toStdString();
            NodePtr readNode = getNodeByFullySpecifiedName(readerName);

            if (!readNode) {
                std::string exc( tr("%1 does not belong to the project file. Please enter a valid Read node script-name.").arg( QString::fromUtf8( readerName.c_str() ) ).toStdString() );
                throw std::invalid_argument(exc);
            } else {
                if ( !readNode->getEffectInstance()->isReader() ) {
                    std::string exc( tr("%1 is not a Read node! It cannot render anything.").arg( QString::fromUtf8( readerName.c_str() ) ).toStdString() );
                    throw std::invalid_argument(exc);
                }
            }

            if ( it->filename.isEmpty() ) {
                std::string exc( tr("%1: Filename specified is empty but [-i] or [--reader] was passed to the command-line.").arg( QString::fromUtf8( readerName.c_str() ) ).toStdString() );
                throw std::invalid_argument(exc);
            }
            KnobIPtr fileKnob = readNode->getKnobByName(kOfxImageEffectFileParamName);
            if (fileKnob) {
                KnobFile* outFile = dynamic_cast<KnobFile*>( fileKnob.get() );
                if (outFile) {
                    outFile->setValue( it->filename.toStdString() );
                }
            }
        }

        ///launch renders
        if ( !writersWork.empty() ) {
            startWritersRendering(eRenderModeBlocking, writersWork);
        } else {
            std::list<std::string> writers;
            startWritersRenderingFromNames(cl.areRenderStatsEnabled(), eRenderModeBlocking, writers, cl.getFrameRanges());
        }
    } else if (appPTR->getAppType() == AppManager::eAppTypeInterpreter) {
        QFileInfo info( cl.getScriptFilename() );
        if ( info.exists() ) {
            if ( info.suffix() == QString::fromUtf8("py") ) {
                loadPythonScript(info);
            } else {
                if ( !_imp->_currentProject->loadProject( info.path(), info.fileName() ) ) {
                    throw std::invalid_argument( tr("Project file loading failed.").toStdString() );
                }
            }
        }

        // exec the python script specified via --onload
        const QString& extraOnProjectCreatedScript = cl.getDefaultOnProjectLoadedScript();
        if ( !extraOnProjectCreatedScript.isEmpty() ) {
            QFileInfo cbInfo(extraOnProjectCreatedScript);
            if ( cbInfo.exists() ) {
                loadPythonScript(cbInfo);
            }
        }


        appPTR->launchPythonInterpreter();
    } else {
        execOnProjectCreatedCallback();

        // exec the python script specified via --onload
        const QString& extraOnProjectCreatedScript = cl.getDefaultOnProjectLoadedScript();
        if ( !extraOnProjectCreatedScript.isEmpty() ) {
            QFileInfo cbInfo(extraOnProjectCreatedScript);
            if ( cbInfo.exists() ) {
                loadPythonScript(cbInfo);
            }
        }
    }
} // AppInstance::load

bool
AppInstance::loadPythonScript(const QFileInfo& file)
{
    UndoSuppressGuard noUndo(shared_from_this());
    std::string addToPythonPath("sys.path.append(\"");

    addToPythonPath += file.path().toStdString();
    addToPythonPath += "\")\n";

    std::string err;
    bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(addToPythonPath, &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("AppInstance::loadPythonScript(" + file.path().toStdString() + "): interpretPythonScript(" + addToPythonPath + " failed!");
    }

    std::string s = "app = app1\nroot = app\n";
    ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(s, &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("AppInstance::loadPythonScript(" + file.path().toStdString() + "): interpretPythonScript(" + s + " failed!");
    }

    QFile f( file.absoluteFilePath() );
    if ( !f.open(QIODevice::ReadOnly) ) {
        return false;
    }
    QTextStream ts(&f);
    QString content = ts.readAll();
    bool hasCreateInstance = content.contains( QString::fromUtf8("def createInstance") );
    /*
       The old way of doing it was

        QString hasCreateInstanceScript = QString("import sys\n"
        "import %1\n"
        "ret = True\n"
        "if not hasattr(%1,\"createInstance\") or not hasattr(%1.createInstance,\"__call__\"):\n"
        "    ret = False\n").arg(filename);


        ok = interpretPythonScript(hasCreateInstanceScript.toStdString(), &err, 0);


       which is wrong because it will try to import the script first.
       But we in the case of regular scripts, we allow the user to access externally declared variables such as "app", "app1" etc...
       and this would not be possible if the script was imported. Importing the module would then fail because it could not
       find the variables and the script could not be executed.
     */

    if (hasCreateInstance) {
        QString moduleName = file.fileName();
        int lastDotPos = moduleName.lastIndexOf( QChar::fromLatin1('.') );
        if (lastDotPos != -1) {
            moduleName = moduleName.left(lastDotPos);
        }

        std::stringstream ss;
        ss << "import " << moduleName.toStdString() << '\n';
        ss << moduleName.toStdString() << ".createInstance(app,app)";

        std::string output;
        FlagIncrementer flag(&_imp->_creatingGroup, &_imp->creatingGroupMutex);
        CreatingNodeTreeFlag_RAII createNodeTree( shared_from_this() );
        if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(ss.str(), &err, &output) ) {
            if ( !err.empty() ) {
                Notifications::error(tr("Python").toStdString(), err);
            }

            return false;
        } else {
            if ( !output.empty() ) {
                if ( appPTR->isBackground() ) {
                    std::cout << output << std::endl;
                } else {
                    appendToScriptEditor(output);
                }
            }
        }

        getProject()->forceComputeInputDependentDataOnAllTrees();
    } else {
        PythonGILLocker pgl;

        PyRun_SimpleString( content.toStdString().c_str() );

        PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
        std::string error;
        ///Gui session, do stdout, stderr redirection
        PyObject *errCatcher = 0;

        if ( PyObject_HasAttrString(mainModule, "catchErr") ) {
            errCatcher = PyObject_GetAttrString(mainModule, "catchErr"); //get our catchOutErr created above, new ref
        }

        PyErr_Print(); //make python print any errors

        PyObject *errorObj = 0;
        if (errCatcher) {
            errorObj = PyObject_GetAttrString(errCatcher, "value"); //get the  stderr from our catchErr object, new ref
            assert(errorObj);
            error = NATRON_PYTHON_NAMESPACE::PyStringToStdString(errorObj);
            PyObject* unicode = PyUnicode_FromString("");
            PyObject_SetAttrString(errCatcher, "value", unicode);
            Py_DECREF(errorObj);
            Py_DECREF(errCatcher);
        }

        if ( !error.empty() ) {
            QString message( QString::fromUtf8("Failed to load ") );
            message.append( file.absoluteFilePath() );
            message.append( QString::fromUtf8(": ") );
            message.append( QString::fromUtf8( error.c_str() ) );
            appendToScriptEditor( message.toStdString() );
        }
    }

    return true;
} // AppInstance::loadPythonScript

class AddCreateNode_RAII
{
    AppInstancePrivate* _imp;
    NodePtr _node;

public:


    AddCreateNode_RAII(AppInstancePrivate* imp,
                       const NodePtr& node)
        : _imp(imp)
        , _node(node)
    {
        if (node) {
            _imp->_creatingNodeQueue.push_back(node);
        }
    }

    virtual ~AddCreateNode_RAII()
    {
        std::list<NodePtr>::iterator found = std::find(_imp->_creatingNodeQueue.begin(), _imp->_creatingNodeQueue.end(), _node);

        if ( found != _imp->_creatingNodeQueue.end() ) {
            _imp->_creatingNodeQueue.erase(found);
        }
    }
};

NodePtr
AppInstance::createNodeFromPythonModule(Plugin* plugin,
                                        const CreateNodeArgs& args)

{
    /*If the plug-in is a toolset, execute the toolset script and don't actually create a node*/
    bool istoolsetScript = plugin->getToolsetScript();
    NodePtr node;

    Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
    NodeCollectionPtr group = args.getProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer);
    {
        FlagIncrementer fs(&_imp->_creatingGroup, &_imp->creatingGroupMutex);
        if (_imp->_creatingGroup == 1) {
            bool createGui = !args.getProperty<bool>(kCreateNodeArgsPropNoNodeGUI) && !args.getProperty<bool>(kCreateNodeArgsPropOutOfProject);
            _imp->_creatingInternalNode = !createGui;
        }
        CreatingNodeTreeFlag_RAII createNodeTree( shared_from_this() );
        NodePtr containerNode;
        if (!istoolsetScript) {
            CreateNodeArgs groupArgs = args;
            groupArgs.setProperty<std::string>(kCreateNodeArgsPropPluginID,PLUGINID_NATRON_GROUP);
            groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
            containerNode = createNode(groupArgs);
            if (!containerNode) {
                return containerNode;
            }

            if (!serialization && args.getProperty<std::string>(kCreateNodeArgsPropNodeInitialName).empty()) {
                std::string containerName;
                try {
                    if (group) {
                        group->initNodeName(plugin->getLabelWithoutSuffix().toStdString(), &containerName);
                    }
                    containerNode->setScriptName(containerName);
                } catch (...) {
                }
            }
        }

        AddCreateNode_RAII creatingNode_raii(_imp.get(), containerNode);
        std::string containerFullySpecifiedName;
        if (containerNode) {
            containerFullySpecifiedName = containerNode->getFullyQualifiedName();
        }


        QString moduleName;
        QString modulePath;
        plugin->getPythonModuleNameAndPath(&moduleName, &modulePath);

        if ( containerNode && !moduleName.isEmpty() ) {
            setGroupLabelIDAndVersion(containerNode, modulePath, moduleName);
        }

        int appID = getAppID() + 1;
        std::stringstream ss;
        ss << moduleName.toStdString();
        ss << ".createInstance(app" << appID;
        if (istoolsetScript) {
            ss << ",\"\"";
        } else {
            ss << ", app" << appID << "." << containerFullySpecifiedName;
        }
        ss << ")\n";
        std::string err;
        std::string output;
        // The nodes a group's script builds undo with the container's creation, not one by one. A
        // toolset has no container, so its nodes are recorded into the creation's step instead,
        // which needs the recorder to tell its build from a PyPlug's.
        std::unique_ptr<UndoSuppressGuard> noUndo;
        std::unique_ptr<FlagIncrementer> runningToolset;
        if (istoolsetScript) {
            runningToolset.reset(new FlagIncrementer(&_imp->_runningToolsets, &_imp->creatingGroupMutex));
        } else {
            noUndo.reset(new UndoSuppressGuard(shared_from_this()));
        }
        if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(ss.str(), &err, &output) ) {
            // The notification alone is lost when nobody reads it, as in a scripted session.
            std::cerr << "Error running " << moduleName.toStdString() << ".createInstance: " << err << std::endl;
            Notifications::error(tr("Group plugin creation error").toStdString(), err);
            if (containerNode) {
                containerNode->destroyNode(false, false);
            }

            return node;
        } else {
            if ( !output.empty() ) {
                appendToScriptEditor(output);
            }
            node = containerNode;
        }
        if (istoolsetScript) {
            return NodePtr();
        }

        // If there's a serialization, restore the serialization of the group node because the Python script probably overridden any state
        if (serialization) {
            containerNode->fromSerialization(*serialization);
        }
    } //FlagSetter fs(true,&_imp->_creatingGroup,&_imp->creatingGroupMutex);

    ///Now that the group is created and all nodes loaded, autoconnect the group like other nodes.
    bool autoConnect = args.getProperty<bool>(kCreateNodeArgsPropAutoConnect);
    onGroupCreationFinished(node, serialization, autoConnect);

    return node;
} // AppInstance::createNodeFromPythonModule

void
AppInstance::setGroupLabelIDAndVersion(const NodePtr& node,
                                       const QString& pythonModulePath,
                                       const QString &pythonModule)
{
    assert(node);
    if (!node) {
        throw std::logic_error(__func__);
    }
    std::string pluginID, pluginLabel, iconFilePath, pluginGrouping, description;
    unsigned int version;
    bool istoolset;

    if ( NATRON_PYTHON_NAMESPACE::getGroupInfos(pythonModulePath.toStdString(), pythonModule.toStdString(), &pluginID, &pluginLabel, &iconFilePath, &pluginGrouping, &description, &istoolset, &version) ) {
        QString groupingStr = QString::fromUtf8( pluginGrouping.c_str() );
        QStringList groupingSplits = groupingStr.split( QLatin1Char('/') );
        std::list<std::string> stdGrouping;
        for (QStringList::iterator it = groupingSplits.begin(); it != groupingSplits.end(); ++it) {
            stdGrouping.push_back( it->toStdString() );
        }

        node->setPluginIDAndVersionForGui(stdGrouping, pluginLabel, pluginID, description, iconFilePath, version);
        node->setPluginPythonModule( QString( pythonModulePath + pythonModule + QString::fromUtf8(".py") ).toStdString() );
    }
}

NodePtr
AppInstance::createReader(const std::string& filename,
                          CreateNodeArgs& args)
{
    args.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, filename);
    args.setProperty<bool>(kCreateNodeArgsPropNewFileReader, true);
    const std::string readerID = appPTR->getReaderPluginIDForFile(filename, getProject());
    if (!readerID.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropPluginID, readerID);
    }
    std::string canonicalFilename = filename;
    getProject()->canonicalizePath(canonicalFilename);

    int firstFrame, lastFrame;
    Node::getOriginalFrameRangeForReader(std::string(), canonicalFilename, &firstFrame, &lastFrame);
    std::vector<int> originalRange(2);
    originalRange[0] = firstFrame;
    originalRange[1] = lastFrame;
    args.addParamDefaultValueN<int>(kReaderParamNameOriginalFrameRange, originalRange);

    return createNode(args);
}

NodePtr
AppInstance::createWriter(const std::string& filename,
                          CreateNodeArgs& args,
                          int firstFrame,
                          int lastFrame)
{
    args.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, filename);
    if ( (firstFrame != std::numeric_limits<int>::min()) && (lastFrame != std::numeric_limits<int>::max()) ) {
        args.addParamDefaultValue<int>("frameRange", 2);
        args.addParamDefaultValue<int>("firstFrame", firstFrame);
        args.addParamDefaultValue<int>("lastFrame", lastFrame);
    }

    return createNode(args);
}

NodePtr
AppInstance::createWriterFor(const NodePtr& source,
                             CreateNodeArgs& args)
{
    NodePtr writer = createWriter(std::string(), args);

    if (writer && source) {
        writer->connectInput(source, 0);
    }

    return writer;
}

static std::string removeTrailingDigits(const std::string& str)
{
    if (str.empty()) {
        return std::string();
    }
    std::size_t i = str.size() - 1;
    while (i > 0 && std::isdigit(str[i])) {
        --i;
    }

    if (i == 0) {
        // Name only consists of digits
        return std::string();
    }

    return str.substr(0, i + 1);
}

/**
 * @brief An inspector node is like a viewer node with hidden inputs that unfolds one after another.
 * This functions returns the number of inputs to use for inspectors or 0 for a regular node.
 **/
static bool
isEntitledForInspector(Plugin* plugin,
                       OFX::Host::ImageEffect::Descriptor* ofxDesc)
{
    if ( ( plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_VIEWER) ) ||
         ( plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_ROTOPAINT) ) ||
         ( plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_ROTO) ) ) {
        return true;
    }

    // The native nodes that took over the IDs of OpenFX plug-ins the rule below makes inspectors,
    // so that their inputs show and connect as they did, and the native Switch, whose 64 numbered
    // inputs the rule would make one too.
    if ((plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_DISSOLVE)) || (plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_SWITCH))) {
        return true;
    }
    // The Merge node, whose A inputs unfold one after another.
    if (plugin->getPluginID() == QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE)) {
        return true;
    }

    if (!ofxDesc) {
        return false;
    }

    // Find the number of inputs that share the same basename

    int nInputsWithSameBasename = 0;

    std::string baseInputName;

    // We need a boolean here because the baseInputName may be empty in the case input names only contain numbers
    bool baseInputNameSet = false;

    const std::vector<OFX::Host::ImageEffect::ClipDescriptor*>& clips = ofxDesc->getClipsByOrder();
    int nInputs = 0;
    for (std::vector<OFX::Host::ImageEffect::ClipDescriptor*>::const_iterator it = clips.begin(); it != clips.end(); ++it) {
        if ( !(*it)->isOutput() ) {
            ++nInputs;
            if (!baseInputNameSet) {
                baseInputName = removeTrailingDigits((*it)->getName());
                baseInputNameSet = true;
                nInputsWithSameBasename = 1;
            } else {
                std::string thisBaseName = removeTrailingDigits((*it)->getName());
                if (thisBaseName == baseInputName) {
                    ++nInputsWithSameBasename;
                }
            }
        }
    }
    return nInputs > 4 && nInputsWithSameBasename >= 4;

}

void
AppInstance::setNodeCreationContext(const NodeCollectionPtr& collection,
                                    double x,
                                    double y)
{
    _imp->creationContext.collection = collection;
    _imp->creationContext.x = x;
    _imp->creationContext.y = y;
    _imp->creationContext.positionPending = (bool)collection;
}

void
AppInstance::clearNodeCreationContext()
{
    _imp->creationContext = NodeCreationContext();
}

AppInstance::NodeCreationContext
AppInstance::getNodeCreationContext() const
{
    return _imp->creationContext;
}

void
AppInstance::restoreNodeCreationContext(const NodeCreationContext& context)
{
    _imp->creationContext = context;
}

NodeCollectionPtr
AppInstance::getNodeCreationContextCollection() const
{
    return _imp->creationContext.collection.lock();
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Plug-ins' internal nodes are created out of the project, with no collection.
bool
takesNodeCreationContext(const CreateNodeArgs& args)
{
    return !args.getProperty<bool>(kCreateNodeArgsPropOutOfProject) && !args.getProperty<bool>(kCreateNodeArgsPropNoNodeGUI) && !args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

NodeCollectionPtr
AppInstancePrivate::creationCollectionOf(const CreateNodeArgs& args) const
{
    NodeCollectionPtr collection = args.getProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer);

    if (collection || !takesNodeCreationContext(args)) {
        return collection;
    }

    return _publicInterface->getNodeCreationContextCollection();
}

bool
AppInstancePrivate::hostsInternalPlugin(const Plugin& plugin,
                                        const CreateNodeArgs& args) const
{
    if (!plugin.getIsForInternalUseOnly() || !plugin.isActivated() || plugin.getIsDeprecated()) {
        return false;
    }
    // Network node types are for internal use only, which keeps them out of the main graph's
    // menus; a network builder's graph is where every user path creates its targets' types.
    const NodeCollectionPtr collection = creationCollectionOf(args);
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(collection.get());

    return builder && builder->hostsPlugin(plugin.getPluginID().toStdString());
}

void
AppInstancePrivate::applyNodeCreationContext(const Plugin* plugin,
                                             CreateNodeArgs& args)
{
    NodeCollectionPtr collection = _publicInterface->getNodeCreationContextCollection();

    if (!collection || !takesNodeCreationContext(args)) {
        return;
    }
    NodeCollectionPtr argsGroup = args.getProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer);
    if (!argsGroup) {
        argsGroup = collection;
        args.setProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer, collection);
    }
    // A toolset creates no node of its own, so the position is kept for the first node its script creates.
    if (!creationContext.positionPending || (argsGroup != collection) || plugin->getToolsetScript()) {
        return;
    }
    const double unset = std::numeric_limits<int>::min();
    if ((args.getProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 0) != unset) || (args.getProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 1) != unset)) {
        return;
    }
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, creationContext.x, 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, creationContext.y, 1);
    creationContext.positionPending = false;
}

// A Group without its Output or Input is not a usable group, so its creation fails as a whole.
static void
abortGroupInitialNodes(const NodePtr& group,
                       const char* childPluginID,
                       bool isSilentCreation)
{
    const QString text = AppInstance::tr("ERROR: The group %1 could not create its %2 node and was not created.")
                             .arg(QString::fromUtf8(group->getScriptName_mt_safe().c_str()))
                             .arg(QString::fromUtf8(childPluginID));
    std::cerr << text.toStdString() << std::endl;
    appPTR->writeToErrorLog_mt_safe(AppInstance::tr("Node creation"), QDateTime::currentDateTime(), text);
    group->destroyNode(true, false);
    if (!isSilentCreation) {
        Notifications::error(AppInstance::tr("Error while creating node").toStdString(), text.toStdString(), false, false);
    }
}

NodePtr
AppInstance::createNodeInternal(CreateNodeArgs& args,
                                CreateNodeStatusEnum* status)
{
    GraphEditRecorder::CreationScope creationScope(this);
    CreateNodeStatusEnum localStatus;
    if (!status) {
        status = &localStatus;
    }
    *status = eCreateNodeStatusFailed;

    NodePtr node;
    Plugin* plugin = 0;
    QString findId;

    Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
    bool trustPluginID = args.getProperty<bool>(kCreateNodeArgsPropTrustPluginID);
    QString argsPluginID = QString::fromUtf8(args.getProperty<std::string>(kCreateNodeArgsPropPluginID).c_str());
    int versionMajor = args.getProperty<int>(kCreateNodeArgsPropPluginVersion, 0);
    int versionMinor = args.getProperty<int>(kCreateNodeArgsPropPluginVersion, 1);

    //Roto has moved to a built-in plugin
    if ((!trustPluginID || serialization) && (argsPluginID == QString::fromUtf8(PLUGINID_OFX_ROTO))) {
        findId = QString::fromUtf8(PLUGINID_NATRON_ROTO);
    } else {
        findId = argsPluginID;
    }

    bool isSilentCreation = args.getProperty<bool>(kCreateNodeArgsPropSilent);

    // The file is picked before the node exists so that a deep image creates a DeepRead rather than a Read.
    std::optional<std::pair<int, int>> pickedFrameRange;
    if (!serialization && !isSilentCreation && !isBackground() && (argsPluginID == QString::fromUtf8(PLUGINID_NATRON_READ)) && !args.getProperty<bool>(kCreateNodeArgsPropOutOfProject) && !args.getProperty<bool>(kCreateNodeArgsPropNoNodeGUI)) {
        const std::string fileParam(kOfxImageEffectFileParamName);
        const std::vector<std::string> defaultParams = args.getPropertyN<std::string>(kCreateNodeArgsPropNodeInitialParamValues);
        const std::string valueProp = std::string(kCreateNodeArgsPropParamValue) + "_" + fileParam;
        const bool hasFile = std::find(defaultParams.begin(), defaultParams.end(), fileParam) != defaultParams.end() && !args.getProperty<std::string>(valueProp).empty();
        if (!hasFile) {
            const std::string picked = openImageFileDialog(&pickedFrameRange);
            if (picked.empty()) {
                return node;
            }
            args.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, picked);
            const std::string readerID = appPTR->getReaderPluginIDForFile(picked, getProject());
            if (!readerID.empty()) {
                findId = QString::fromStdString(readerID);
            }
        }
    }

    try {
        plugin = appPTR->getPluginBinary(findId, versionMajor, versionMinor, false);
    } catch (const std::exception&) {
        plugin = 0;
    }

    if (!plugin) {
        *status = eCreateNodeStatusPluginNotFound;
        return node;
    }

    bool allowUserCreatablePlugins = args.getProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins);
    if (!plugin->getIsUserCreatable() && !allowUserCreatablePlugins && !_imp->hostsInternalPlugin(*plugin, args)) {
        //The plug-in should not be instantiable by the user
        qDebug() << "Attempt to create" << argsPluginID << "which is not user creatable";

        return node;
    }

    {
        // A network builder's graph holds network nodes only, so a compositing node is refused on
        // every path: menus, scripts, paste and project load.
        const NodeCollectionPtr target = _imp->creationCollectionOf(args);
        const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(target.get());
        if (builder && !builder->acceptsPlugin(plugin->getPluginID().toStdString())) {
            *status = eCreateNodeStatusRefused;
            const std::string title("Cannot create node");
            const std::string message = tr("A network builder holds network nodes only: %1 cannot be created inside it.").arg(argsPluginID).toStdString();
            std::cerr << message << std::endl;
            if (!isSilentCreation) {
                Notifications::error(title, message);
            }

            return node;
        }
        std::string refusal;
        if (builder && builder->refusesNewNode(plugin->getPluginID().toStdString(), &refusal)) {
            *status = eCreateNodeStatusRefused;
            std::cerr << refusal << std::endl;
            if (!isSilentCreation) {
                Notifications::error("Cannot create node", refusal);
            }

            return node;
        }
    }

    _imp->applyNodeCreationContext(plugin, args);

    /*
       If the plug-in is a PyPlug create it with createNodeFromPythonModule() except in the following situations:
       - The user speicifed in the Preferences that he/she prefers loading PyPlugs from their serialization in the .ntpz
       file rather than load the Python script
       - The user is copy/pasting in which case we don't want to run the Python code which could override modifications
       made by the user on the original node
     */
    const QString& pythonModule = plugin->getPythonModule();
    if ( !pythonModule.isEmpty() ) {
        bool disableLoadFromScript = args.getProperty<bool>(kCreateNodeArgsPropDoNotLoadPyPlugFromScript);
        if (!disableLoadFromScript) {
            try {
                node = createNodeFromPythonModule(plugin, args);
                if (node) {
                    *status = eCreateNodeStatusCreated;
                }
                return node;
            } catch (const std::exception& e) {
                if (!isSilentCreation) {
                    Notifications::error(tr("Plugin error").toStdString(),
                                         tr("Cannot create PyPlug:").toStdString() + e.what());
                } else {
                    std::cerr << tr("Cannot create PyPlug").toStdString() + ": " + e.what() << std::endl;
                }
                return node;
            }
        } else {
            plugin = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_GROUP), -1, -1, false);
            assert(plugin);
        }
    }

    std::string foundPluginID = plugin->getPluginID().toStdString();
    ContextEnum ctx;
    OFX::Host::ImageEffect::Descriptor* ofxDesc = plugin->getOfxDesc(&ctx);

    if (!ofxDesc) {
        OFX::Host::ImageEffect::ImageEffectPlugin* ofxPlugin = plugin->getOfxPlugin();
        if (ofxPlugin) {
            try {
                //  Should this method be in AppManager?
                // ofxDesc = appPTR->getPluginContextAndDescribe(ofxPlugin, &ctx);
                ofxDesc = appPTR->getPluginContextAndDescribe(ofxPlugin, &ctx);
            } catch (const std::exception& e) {
                if (!isSilentCreation) {
                    Notifications::error(tr("Error while creating node").toStdString(), tr("Failed to create an instance of %1:").arg(argsPluginID).toStdString() + '\n' + e.what());
                } else {
                    std::cerr << tr("Failed to create an instance of %1:").arg(argsPluginID).toStdString() + '\n' + e.what() << std::endl;
                }
                return NodePtr();
            }

            assert(ofxDesc);
            plugin->setOfxDesc(ofxDesc, ctx);
        }
    }

    NodeCollectionPtr argsGroup = args.getProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer);
    if (!argsGroup) {
        argsGroup = getProject();
    }

    bool useInspector = isEntitledForInspector(plugin, ofxDesc);

    if (!useInspector) {
        node = std::make_shared<Node>(shared_from_this(), argsGroup, plugin);
    } else {
        node = std::make_shared<InspectorNode>(shared_from_this(), argsGroup, plugin);
    }




    AddCreateNode_RAII creatingNode_raii(_imp.get(), node);

    {
        ///Furnace plug-ins don't handle using the thread pool
        SettingsPtr settings = appPTR->getCurrentSettings();
        if ( !isSilentCreation && foundPluginID.rfind("uk.co.thefoundry.furnace", 0) != std::string::npos &&
             ( settings->useGlobalThreadPool() || ( settings->getNumberOfParallelRenders() != 1) ) ) {
            StandardButtonEnum reply = Dialogs::questionDialog(tr("Warning").toStdString(),
                                                               tr("The settings of the application are currently set to use "
                                                                  "the global thread-pool for rendering effects.\n"
                                                                  "The Foundry Furnace "
                                                                  "is known not to work well when this setting is checked.\n"
                                                                  "Would you like to turn it off?").toStdString(), false);
            if (reply == eStandardButtonYes) {
                settings->setUseGlobalThreadPool(false);
                settings->setNumberOfParallelRenders(1);
            }
        }

        // If this is a stereo plug-in, check that the project has been set for multi-view
        if (!isSilentCreation) {
            const QStringList& grouping = plugin->getGrouping();
            if ( !grouping.isEmpty() && ( grouping[0] == QString::fromUtf8(PLUGIN_GROUP_MULTIVIEW) ) ) {
                int nbViews = getProject()->getProjectViewsCount();
                if (nbViews < 2) {
                    StandardButtonEnum reply = Dialogs::questionDialog(tr("Multi-View").toStdString(),
                                                                       tr("Using a multi-view node requires the project settings to be setup "
                                                                          "for multi-view.\n"
                                                                          "Would you like to setup the project for stereo?").toStdString(), false);
                    if (reply == eStandardButtonYes) {
                        getProject()->setupProjectForStereo();
                    }
                }
            }
        }
    }


    //if (args.addToProject) {
    //Add the node to the project before loading it so it is present when the python script that registers a variable of the name
    //of the node works
    if (argsGroup) {
        argsGroup->addNode(node);
    }
    //}
    assert(node);
    try {
        NodeCreationStageLog::Scope stage("engineCreateNode");
        node->load(args);
    } catch (const std::exception & e) {
        // Torn down while still owned, as a deleted node is: its destructor can no longer hand the
        // node out to the group and viewers the teardown updates.
        node->destroyNode(true, false);
        if (argsGroup) {
            argsGroup->removeNode(node.get());
        }
        std::string error( e.what() );
        if ( !error.empty() ) {
            std::string title("Error while creating node");
            std::string message = title + " " + foundPluginID + ": " + e.what();
            std::cerr << message.c_str() << std::endl;
            if (!isSilentCreation) {
                Notifications::error(title, message);
            }
        }

        return NodePtr();
    }
    if (pickedFrameRange) {
        ReadTimeDomainKnobs::limitToFrames(node->getEffectInstance().get(), pickedFrameRange->first, pickedFrameRange->second);
    }

    NodePtr multiInstanceParent = node->getParentMultiInstance();


    // _imp->_creatingInternalNode will be set to false if we created a pyPlug with the flag args.createGui = false
    bool createGui = !_imp->_creatingInternalNode;
    bool argsNoNodeGui = args.getProperty<bool>(kCreateNodeArgsPropNoNodeGUI);
    if (argsNoNodeGui) {
        createGui = false;
    }
    if (createGui) {
        try {
            createNodeGui(node, multiInstanceParent, args);
        } catch (const std::exception& e) {
            node->destroyNode(true, false);
            if (!isSilentCreation) {
                std::string title("Error while creating node");
                std::string message = title + " " + foundPluginID + ": " + e.what();
                qDebug() << message.c_str();
                Notifications::error(title, message);
            }
            return NodePtr();
        }
    }

    NodeGroupPtr isGrp = std::dynamic_pointer_cast<NodeGroup>( node->getEffectInstance()->shared_from_this() );

    if (isGrp) {
        bool autoConnect = args.getProperty<bool>(kCreateNodeArgsPropAutoConnect);
        bool createInitialNodes = !args.getProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes);
        if (serialization) {
            if (serialization && !serialization->pythonModule.empty()) {
                QString pythonModulePath = QString::fromUtf8((serialization->pythonModule.c_str()));
                QString moduleName;
                QString modulePath;
                int foundLastSlash = pythonModulePath.lastIndexOf( QChar::fromLatin1('/') );
                if (foundLastSlash != -1) {
                    modulePath = pythonModulePath.mid(0, foundLastSlash + 1);
                    moduleName = pythonModulePath.remove(0, foundLastSlash + 1);
                }
                QtCompat::removeFileExtension(moduleName);
                setGroupLabelIDAndVersion(node, modulePath, moduleName);
            }
            onGroupCreationFinished(node, serialization, autoConnect);
        } else if (createInitialNodes && !serialization && createGui && !_imp->_creatingGroup && (isGrp->getPluginID() == PLUGINID_NATRON_GROUP)) {
            //if the node is a group and we're not loading the project, create one input and one output
            NodePtr input, output;

            {
                CreateNodeArgs args(PLUGINID_NATRON_OUTPUT, isGrp);
                args.setProperty(kCreateNodeArgsPropAutoConnect, false);
                args.setProperty(kCreateNodeArgsPropAddUndoRedoCommand, false);
                args.setProperty(kCreateNodeArgsPropSettingsOpened, false);
                output = createNode(args);
                if (!output) {
                    abortGroupInitialNodes(node, PLUGINID_NATRON_OUTPUT, isSilentCreation);

                    return NodePtr();
                }
            }
            {
                CreateNodeArgs args(PLUGINID_NATRON_INPUT, isGrp);
                args.setProperty(kCreateNodeArgsPropAutoConnect, false);
                args.setProperty(kCreateNodeArgsPropAddUndoRedoCommand, false);
                args.setProperty(kCreateNodeArgsPropSettingsOpened, false);
                input = createNode(args);
                if (!input) {
                    abortGroupInitialNodes(node, PLUGINID_NATRON_INPUT, isSilentCreation);

                    return NodePtr();
                }
            }
            if ( input && output && !output->getInput(0) ) {
                output->connectInput(input, 0);

                double x, y;
                output->getPosition(&x, &y);
                y -= 100;
                input->setPosition(x, y);
            }
            onGroupCreationFinished(node, serialization, autoConnect);

            ///Now that the group is created and all nodes loaded, autoconnect the group like other nodes.
        } else if (createInitialNodes && createGui && !_imp->_creatingGroup) {
            NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(isGrp.get());
            if (builder) {
                builder->populateNewGraph();
                onNetworkBuilderPopulated(node, serialization, autoConnect);
            }
        }
    }

    *status = eCreateNodeStatusCreated;
    return node;
} // createNodeInternal

NodePtr
AppInstance::createNode(CreateNodeArgs & args)
{
    // A node the user creates is one undo step together with whatever its creation callback edits.
    std::unique_ptr<UndoStepGuard> step;
    if (args.getProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand)) {
        step.reset(new UndoStepGuard(shared_from_this(), std::string()));
    }

    NodePtr node;
    {
        NodeCreationStageLog::Scope stage("createNode");
        node = createNodeInternal(args);
    }
    if (step) {
        NodeCreationStageLog::Scope stage("undoStepCommit");
        step.reset();
    }
    if (node && args.getProperty<bool>(kCreateNodeArgsPropNewFileReader)) {
        KnobFile::refreshStaleStampsOfNodes(NodesList(1, node));
    }

    return node;
}

NodePtr
AppInstance::createNodeOrMissingPluginPlaceholder(CreateNodeArgs& args,
                                                  bool* isPlaceholder)
{
    *isPlaceholder = false;

    const std::string pluginID = args.getProperty<std::string>(kCreateNodeArgsPropPluginID);
    const int majorVersion = args.getProperty<int>(kCreateNodeArgsPropPluginVersion, 0);
    const int minorVersion = args.getProperty<int>(kCreateNodeArgsPropPluginVersion, 1);
    CreateNodeStatusEnum status;
    NodePtr node = createNodeInternal(args, &status);

    if (node) {
        return node;
    }

    if (status == eCreateNodeStatusRefused) {
        return node;
    }

    // createNodeInternal() only matches plug-in IDs regardless of case for the projects known to
    // have been saved with lowercase IDs, but any file may carry one.
    if (status == eCreateNodeStatusPluginNotFound) {
        Plugin* plugin = 0;
        try {
            plugin = appPTR->getPluginBinary(QString::fromUtf8(pluginID.c_str()).toLower(), majorVersion, minorVersion, true);
        } catch (const std::exception&) {
            plugin = 0;
        }
        const std::string canonicalID = plugin ? plugin->getPluginID().toStdString() : std::string();
        if (!canonicalID.empty() && (canonicalID != pluginID)) {
            args.setProperty<std::string>(kCreateNodeArgsPropPluginID, canonicalID);
            node = createNodeInternal(args, &status);
            if (node) {
                return node;
            }
        }
    }

    const Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
    const QString nodeName = serialization ? QString::fromUtf8(serialization->scriptName.c_str()) : QString();
    QString text;
    if (status == eCreateNodeStatusPluginNotFound) {
        text = tr("ERROR: The node %1 uses the plug-in %2 version %3.%4, which is not installed.");
    } else {
        text = tr("ERROR: The node %1 could not be created with the plug-in %2 version %3.%4.");
    }
    text = text.arg(nodeName).arg(QString::fromUtf8(pluginID.c_str())).arg(majorVersion).arg(minorVersion);
    text += QLatin1Char(' ') + tr("It is kept as a placeholder and saved unchanged.");
    appPTR->writeToErrorLog_mt_safe(tr("Project"), QDateTime::currentDateTime(), text);

    node = createMissingPluginPlaceholder(args);
    *isPlaceholder = bool(node);

    return node;
}

NodePtr
AppInstance::createMissingPluginPlaceholder(CreateNodeArgs& args)
{
    assert(args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization));
    args.setProperty<std::string>(kCreateNodeArgsPropPluginID, PLUGINID_NATRON_MISSING_PLUGIN);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, -1, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, -1, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

    return createNodeInternal(args);
}

int
AppInstance::getAppID() const
{
    return _imp->_appID;
}

void
AppInstance::exportDocs(const QString path)
{
    if ( !path.isEmpty() ) {
        QStringList groups;
        // Group ordering is set at every place in the code where GROUP_ORDER appears in the comments
        groups << QString::fromUtf8(PLUGIN_GROUP_IMAGE);
        groups << QString::fromUtf8(PLUGIN_GROUP_RAW);
        groups << QString::fromUtf8(PLUGIN_GROUP_PAINT);
        groups << QString::fromUtf8(PLUGIN_GROUP_TIME);
        groups << QString::fromUtf8(PLUGIN_GROUP_CHANNEL);
        groups << QString::fromUtf8(PLUGIN_GROUP_COLOR);
        groups << QString::fromUtf8(PLUGIN_GROUP_FILTER);
        groups << QString::fromUtf8(PLUGIN_GROUP_KEYER);
        groups << QString::fromUtf8(PLUGIN_GROUP_MERGE);
        groups << QString::fromUtf8(PLUGIN_GROUP_TRANSFORM);
        groups << QString::fromUtf8(PLUGIN_GROUP_3D);
        groups << QString::fromUtf8(PLUGIN_GROUP_USD);
        groups << QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_ROOT);
        groups << QString::fromUtf8(PLUGIN_GROUP_PYRO);
        groups << QString::fromUtf8(PLUGIN_GROUP_PARTICLES);
        groups << QString::fromUtf8(PLUGIN_GROUP_DEEP);
        groups << QString::fromUtf8(PLUGIN_GROUP_METADATA);
        groups << QString::fromUtf8(PLUGIN_GROUP_LOOP);
        groups << QString::fromUtf8(PLUGIN_GROUP_RFV);
        groups << QString::fromUtf8(PLUGIN_GROUP_MULTIVIEW);
        groups << QString::fromUtf8(PLUGIN_GROUP_OTHER);
        groups << QString::fromUtf8("Extra"); // openfx-arena
        QVector<QStringList> plugins;

        // Generate a MD for each plugin
        // IMPORTANT: this code is *very* similar to DocumentationManager::handler(...) is section "_group.html"
        std::list<std::string> pluginIDs = appPTR->getPluginIDs();
        for (std::list<std::string>::iterator it = pluginIDs.begin(); it != pluginIDs.end(); ++it) {
            QString pluginID = QString::fromUtf8( it->c_str() );
            if ( !pluginID.isEmpty() ) {
                Plugin* plugin = 0;
                QString pluginID = QString::fromUtf8( it->c_str() );
                plugin = appPTR->getPluginBinary(pluginID, -1, -1, false);
                if ( plugin && !plugin->getIsDeprecated() && ( !plugin->getIsForInternalUseOnly() || plugin->isReader() || plugin->isWriter() ) ) {
                    QStringList groups = plugin->getGrouping();
                    groups << groups.at(0);
                    QStringList plugList;
                    plugList << plugin->getGrouping().at(0) << pluginID << Plugin::makeLabelWithoutSuffix( plugin->getPluginLabel() );
                    plugins << plugList;
                    CreateNodeArgs args( pluginID.toStdString(), NodeCollectionPtr() );
                    args.setProperty(kCreateNodeArgsPropNoNodeGUI, true);
                    args.setProperty(kCreateNodeArgsPropOutOfProject, true);
                    args.setProperty(kCreateNodeArgsPropSilent, true);
                    qDebug() << pluginID;
                    // IMPORTANT: this code is *very* similar to DocumentationManager::handler(...) is section "_plugin.html"
                    NodePtr node = createNode(args);
                    if (node) {
                        QDir mdDir(path);
                        if ( !mdDir.exists() ) {
                            mdDir.mkpath(path);
                        }

                        mdDir.mkdir(QLatin1String("plugins"));
                        mdDir.cd(QLatin1String("plugins"));

                        QFile imgFile( plugin->getIconFilePath() );
                        if ( imgFile.exists() ) {
                            QString dstPath = mdDir.absolutePath() + QString::fromUtf8("/") + pluginID + QString::fromUtf8(".png");
                            if (QFile::exists(dstPath)) {
                                QFile::remove(dstPath);
                            }
                            if ( !imgFile.copy(dstPath) ) {
                                std::cout << "ERROR: failed to copy image: " << imgFile.fileName().toStdString() << std::endl;
                            }
                        }

                        QString md = node->makeDocumentation(false);
                        QFile mdFile( mdDir.absolutePath() + QString::fromUtf8("/") + pluginID + QString::fromUtf8(".md") );
                        if ( mdFile.open(QIODevice::Text | QIODevice::WriteOnly) ) {
                            QTextStream out(&mdFile);
                            out << md;
                            mdFile.close();
                        } else {
                            std::cout << "ERROR: failed to write to file: " << mdFile.fileName().toStdString() << std::endl;
                        }
                    }
                }
            }
        }

        // Generate RST for plugin groups
        // IMPORTANT: this code is *very* similar to DocumentationManager::handler in the "_group.html" section
        groups.removeDuplicates();
        QString groupMD;
        groupMD.append( QString::fromUtf8(".. ") + tr("Do not edit this file! It is generated automatically by %1 itself.").arg ( QString::fromUtf8( NATRON_APPLICATION_NAME) ) + QString::fromUtf8("\n\n") );
        groupMD.append( QString::fromUtf8(".. _reference-guide:\n\n") );
        groupMD.append( tr("Reference Guide") );
        groupMD.append( QString::fromUtf8("\n============================================================\n\n") );
        groupMD.append( tr("The first section in this manual describes the various options available from the %1 preference settings. The next section gives the documentation for the various environment variables that may be used to control %1's behavior. It is followed by one section for each node group in %1.")
                       .arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ) + QLatin1Char(' ') + tr("Node groups are available by clicking on buttons in the left toolbar, or by right-clicking the mouse in the Node Graph area.") /*+ QLatin1Char(' ') + tr("Please note that documentation is also generated automatically for third-party OpenFX plugins.")*/ );
        groupMD.append( QString::fromUtf8("\n\n") );
        //groupMD.append( QString::fromUtf8("Contents:\n\n") );
        groupMD.append( QString::fromUtf8(".. toctree::\n") );
        groupMD.append( QString::fromUtf8("    :maxdepth: 1\n\n") );
        groupMD.append( QString::fromUtf8("    _prefs.rst\n") );
        groupMD.append( QString::fromUtf8("    _environment.rst\n") );

        Q_FOREACH(const QString &group, groups) {
            QString plugMD;

            plugMD.append( QString::fromUtf8(".. ") + tr("Do not edit this file! It is generated automatically by %1 itself.").arg ( QString::fromUtf8( NATRON_APPLICATION_NAME) ) + QString::fromUtf8("\n\n") );
            plugMD.append( tr("%1 nodes").arg( tr( group.toUtf8().constData() ) ) );
            plugMD.append( QString::fromUtf8("\n============================================================\n\n") );
            plugMD.append( tr("The following sections contain documentation about every node in the %1 group.").arg( tr( group.toUtf8().constData() ) ) + QLatin1Char(' ') + tr("Node groups are available by clicking on buttons in the left toolbar, or by right-clicking the mouse in the Node Graph area.") /*+ QLatin1Char(' ') + tr("Please note that documentation is also generated automatically for third-party OpenFX plugins.")*/ );
            plugMD.append( QString::fromUtf8("\n\n") );
            //plugMD.append( QString::fromUtf8("Contents:\n\n") );
            plugMD.append( QString::fromUtf8(".. toctree::\n") );
            plugMD.append( QString::fromUtf8("    :maxdepth: 1\n\n") );

            QMap<QString, QString> pluginsOrderedByLabel; // use a map so that it gets sorted by label
            Q_FOREACH(const QStringList &currPlugin, plugins) {
                if (currPlugin.size() == 3) {
                    if ( group == currPlugin.at(0) ) {
                        pluginsOrderedByLabel[currPlugin.at(2)] = currPlugin.at(1);
                    }
                }
            }
            for (QMap<QString, QString>::const_iterator i = pluginsOrderedByLabel.constBegin();
                 i != pluginsOrderedByLabel.constEnd();
                 ++i) {
                const QString& plugID = i.value();
                //const QString& plugName = i.key();
                plugMD.append( QString::fromUtf8("    plugins/") + plugID + QString::fromUtf8(".rst\n") );
            }

            groupMD.append( QString::fromUtf8("    _group") + group + QString::fromUtf8(".rst\n") );

            QFile plugFile( path + QString::fromUtf8("/_group") + group + QString::fromUtf8(".rst") );
            plugMD.append( QString::fromUtf8("\n") );
            if ( plugFile.open(QIODevice::Text | QIODevice::WriteOnly | QIODevice::Truncate) ) {
                QTextStream out(&plugFile);
                out << plugMD;
                plugFile.close();
            }
        }

        // Generate RST for plugins ToC
        QFile groupFile( path + QString::fromUtf8("/_group.rst") );
        groupMD.append( QString::fromUtf8("\n") );
        if ( groupFile.open(QIODevice::Text | QIODevice::WriteOnly | QIODevice::Truncate) ) {
            QTextStream out(&groupFile);
            out << groupMD;
            groupFile.close();
        }

        // Generate MD for settings
        SettingsPtr settings = appPTR->getCurrentSettings();
        QString prefsMD = settings->makeHTMLDocumentation(false);
        QFile prefsFile( path + QString::fromUtf8("/_prefs.md") );
        if ( prefsFile.open(QIODevice::Text | QIODevice::WriteOnly | QIODevice::Truncate) ) {
            QTextStream out(&prefsFile);
            out << prefsMD;
            prefsFile.close();
        }
    }
} // AppInstance::exportDocs

NodePtr
AppInstance::getNodeByFullySpecifiedName(const std::string & name) const
{
    return _imp->_currentProject->getNodeByFullySpecifiedName(name);
}

ProjectPtr
AppInstance::getProject() const
{
    return _imp->_currentProject;
}

TimeLinePtr
AppInstance::getTimeLine() const
{
    return _imp->_currentProject->getTimeLine();
}

void
AppInstance::errorDialog(const std::string & title,
                         const std::string & message,
                         bool /*useHtml*/) const
{
    std::cout << "ERROR: " << title + ": " << message << std::endl;
}

void
AppInstance::errorDialog(const std::string & title,
                         const std::string & message,
                         bool* stopAsking,
                         bool /*useHtml*/) const
{
    std::cout << "ERROR: " << title + ": " << message << std::endl;

    *stopAsking = false;
}

void
AppInstance::warningDialog(const std::string & title,
                           const std::string & message,
                           bool /*useHtml*/) const
{
    std::cout << "WARNING: " << title + ": " << message << std::endl;
}

void
AppInstance::warningDialog(const std::string & title,
                           const std::string & message,
                           bool* stopAsking,
                           bool /*useHtml*/) const
{
    std::cout << "WARNING: " << title + ": " << message << std::endl;

    *stopAsking = false;
}

void
AppInstance::informationDialog(const std::string & title,
                               const std::string & message,
                               bool /*useHtml*/) const
{
    std::cout << "INFO: " << title + ": " << message << std::endl;
}

void
AppInstance::informationDialog(const std::string & title,
                               const std::string & message,
                               bool* stopAsking,
                               bool /*useHtml*/) const
{
    std::cout << "INFO: " << title + ": " << message << std::endl;

    *stopAsking = false;
}

StandardButtonEnum
AppInstance::questionDialog(const std::string & title,
                            const std::string & message,
                            bool /*useHtml*/,
                            StandardButtons /*buttons*/,
                            StandardButtonEnum /*defaultButton*/) const
{
    std::cout << "QUESTION: " << title + ": " << message << std::endl;

    return eStandardButtonYes;
}

void
AppInstance::triggerAutoSave()
{
    _imp->_currentProject->triggerAutoSave();
}

void
AppInstance::startWritersRenderingFromNames(bool enableRenderStats,
                                            RenderModeEnum mode,
                                            const std::list<std::string>& writers,
                                            const std::list<std::pair<int, std::pair<int, int>>>& frameRanges)
{
    std::list<RenderWork> renderers;

    if ( !writers.empty() ) {
        for (std::list<std::string>::const_iterator it = writers.begin(); it != writers.end(); ++it) {
            const std::string& writerName = *it;
            NodePtr node = getNodeByFullySpecifiedName(writerName);

            if (!node) {
                std::string exc(writerName);
                exc.append( tr(" does not belong to the project file. Please enter a valid Write node script-name.").toStdString() );
                throw std::invalid_argument(exc);
            } else {
                if ( !node->isOutputNode() ) {
                    std::string exc(writerName);
                    exc.append( tr(" is not an output node! It cannot render anything.").toStdString() );
                    throw std::invalid_argument(exc);
                }
                if (node->isEffectViewer()) {
                    std::string exc(writerName);
                    exc.append(tr(" is a Viewer, which cannot render without the GUI.").toStdString());
                    throw std::invalid_argument(exc);
                }

                if (node->isNodeDisabledAtAllTimes() || !node->isActivated()) {
                    continue;
                }
                OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>( node->getEffectInstance().get() );
                assert(effect);

                for (std::list<std::pair<int, std::pair<int, int> > >::const_iterator it2 = frameRanges.begin(); it2 != frameRanges.end(); ++it2) {
                    RenderWork w(effect, it2->second.first, it2->second.second, it2->first, enableRenderStats);
                    renderers.push_back(w);
                }

                if ( frameRanges.empty() ) {
                    RenderWork r(effect, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), std::numeric_limits<int>::min(), enableRenderStats);
                    renderers.push_back(r);
                }
            }
        }
    } else {
        //start rendering for all writers found in the project
        std::list<OutputEffectInstance*> writers;
        getProject()->getWriters(&writers);

        for (std::list<OutputEffectInstance*>::const_iterator it2 = writers.begin(); it2 != writers.end(); ++it2) {
            assert(*it2);
            if (*it2) {

                if ((*it2)->getNode()->isNodeDisabledAtAllTimes() || !(*it2)->getNode()->isActivated()) {
                    continue;
                }

                for (std::list<std::pair<int, std::pair<int, int> > >::const_iterator it3 = frameRanges.begin(); it3 != frameRanges.end(); ++it3) {
                    RenderWork w(*it2, it3->second.first, it3->second.second, it3->first, enableRenderStats);
                    renderers.push_back(w);
                }

                if ( frameRanges.empty() ) {
                    RenderWork r(*it2, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), std::numeric_limits<int>::min(), enableRenderStats);
                    renderers.push_back(r);
                }
            }
        }
    }


    if ( renderers.empty() ) {
        throw std::invalid_argument("Project file is missing a writer node. This project cannot render anything.");
    }

    startWritersRendering(mode, renderers);
} // AppInstance::startWritersRenderingFromNames

void
AppInstance::startWritersRendering(RenderModeEnum mode,
                                   const std::list<RenderWork>& writers)
{
    if ( writers.empty() ) {
        return;
    }

    const bool blocking = (mode == eRenderModeBlocking) || appPTR->isBackground();
    const bool renderInSeparateProcess = !blocking && (mode == eRenderModeBackground);

    // Asked for from an event loop the running save spun on this thread: the render save would
    // have to wait for a save that cannot end before this call returns. A render that does not
    // block its caller can start once the save is over.
    if (renderInSeparateProcess && getProject()->isSavingOnCurrentThread()) {
        QTimer::singleShot(0, this, [this, mode, writers]() {
            startWritersRendering(mode, writers);
        });

        return;
    }

    // The main thread is held while a blocking render runs, and only the main thread publishes the
    // sets driven values are read from: a frame waiting on one would wait until aborted.
    if (blocking) {
        std::string error;
        const ProjectPtr project = getProject();
        const bool ready = _imp->curveNetExports->waitForDrivenValues([project]() { return project->isProjectClosing(); }, &error);
        if (!ready) {
            const QString message = error.empty() ? tr("Nothing was rendered: the wait for the curves that drive parameters was cancelled.")
                                                  : tr("Nothing was rendered: the curves that drive parameters failed to cook. %1").arg(QString::fromUtf8(error.c_str()));
            appPTR->writeToErrorLog_mt_safe(tr("Render"), QDateTime::currentDateTime(), message);
            appPTR->setRenderFailed();

            return;
        }
    }

    std::list<RenderQueueItem> itemsToQueue;
    for (std::list<RenderWork>::const_iterator it = writers.begin(); it != writers.end(); ++it) {
        if (it->writer->getNode()->isNodeDisabledAtAllTimes() || !it->writer->getNode()->isActivated()) {
            continue;
        }
        RenderQueueItem item;
        item.work = *it;
        if ( !_imp->validateRenderOptions(item.work, &item.work.firstFrame, &item.work.lastFrame, &item.work.frameStep) ) {
            continue;;
        }
        _imp->getSequenceNameFromWriter(it->writer, &item.sequenceName);

        if (renderInSeparateProcess) {
            // One file per render, kept until its task can no longer restart: a queued or
            // restarted render may start long after the others, and still renders the project
            // as it was saved here.
            if (!getProject()->saveForRenderProcess(&item.savePath)) {
                appPTR->writeToErrorLog_mt_safe(tr("Render"), QDateTime::currentDateTime(),
                                                tr("%1 was not rendered: the project could not be saved for the render process.").arg(item.sequenceName));
                continue;
            }
            {
                QMutexLocker k(&_imp->renderQueueMutex);
                _imp->renderSaveFiles.push_back(item.savePath);
            }
            _imp->makeRenderProcess(&item);
        } else {
            QObject::connect(item.work.writer->getRenderEngine().get(), SIGNAL(renderFinished(int)), this, SLOT(onQueuedRenderFinished(int)), Qt::UniqueConnection);
            // renderFinished() is emitted from the OutputSchedulerThread, not this app's thread, and in
            // background mode nothing ever pumps this app's event loop to deliver a queued connection, so
            // a direct connection is the only way the exit status is guaranteed to observe the result.
            QObject::connect(item.work.writer->getRenderEngine().get(), SIGNAL(renderFinished(int)), this, SLOT(onRenderFinishedForExitStatus(int)), Qt::ConnectionType(Qt::DirectConnection | Qt::UniqueConnection));
        }

        bool canPause = !item.work.writer->isVideoWriter();

        if (!it->isRestart) {
            notifyRenderStarted(item.sequenceName, item.work.firstFrame, item.work.lastFrame, item.work.frameStep, canPause, item.work.writer, item.process);
        } else {
            notifyRenderRestarted(item.work.writer, item.process);
        }
        itemsToQueue.push_back(item);
    }
    _imp->startOrQueueRenders(blocking, itemsToQueue);
} // AppInstance::startWritersRendering

void
AppInstancePrivate::makeRenderProcess(RenderQueueItem* item)
{
    item->process = std::make_shared<ProcessHandler>(item->savePath, item->work.writer, item->work.firstFrame, item->work.lastFrame, item->work.frameStep);
    QObject::connect(item->process.get(), SIGNAL(processFinished(int)), _publicInterface, SLOT(onBackgroundRenderProcessFinished()));
    // Queued because retiring can destroy the handler that is still emitting; the weak pointer
    // keeps a later handler at the same address from being taken for this one.
    const std::weak_ptr<ProcessHandler> weakProcess = item->process;
    OutputEffectInstance* writer = item->work.writer;
    const QString writerName = QString::fromUtf8(writer->getScriptName_mt_safe().c_str());
    AppInstance* app = _publicInterface;
    QObject::connect(item->process.get(), &ProcessHandler::processFailedToStart, _publicInterface, [weakProcess, writer, writerName, app]() { app->retireFailedRenderProcess(writer, weakProcess, writerName); }, Qt::QueuedConnection);
}

void
AppInstancePrivate::startOrQueueRenders(bool blocking,
                                        std::list<RenderQueueItem> items)
{
    if (items.empty()) {
        return;
    }

    if (blocking) {
        // blocking call, we don't want this function to return pre-maturely, in which case it would kill the app
        // Each item's thread only waits for its render, so it must not hold one of the global pool's threads, which
        // the Task graph scheduler runs the frames' work on: with a pool of one, that render would never start.
        QThreadPool waitingPool;
        waitingPool.setMaxThreadCount(std::max(1, (int)items.size()));
        QtConcurrent::blockingMap(&waitingPool, items, [&](RenderQueueItem item) {
            startRenderingFullSequence(true, item);
            appPTR->getAppTLS()->cleanupTLSForThread();
        });
    } else {
        bool isQueuingEnabled = appPTR->getCurrentSettings()->isRenderQueuingEnabled();
        if (isQueuingEnabled) {
            std::list<RenderQueueItem> toStart;
            {
                QMutexLocker k(&renderQueueMutex);
                for (std::list<RenderQueueItem>::const_iterator it = items.begin(); it != items.end(); ++it) {
                    if (canStartNow(*it)) {
                        activeRenders.push_back(*it);
                        toStart.push_back(*it);
                    } else {
                        renderQueue.push_back(*it);
                    }
                }
            }
            for (std::list<RenderQueueItem>::const_iterator it = toStart.begin(); it != toStart.end(); ++it) {
                launchRender(*it);
            }
        } else {
            for (std::list<RenderQueueItem>::const_iterator it = items.begin(); it != items.end(); ++it) {
                startRenderingFullSequence(false, *it);
            }
        }
    }
} // AppInstancePrivate::startOrQueueRenders

bool
AppInstance::restartBackgroundRender(const RenderWork& work,
                                     const QString& savePath)
{
    if (!work.writer || savePath.isEmpty() || !QFile::exists(savePath)) {
        return false;
    }
    RenderQueueItem item;
    item.work = work;
    item.work.isRestart = true;
    if (!_imp->validateRenderOptions(item.work, &item.work.firstFrame, &item.work.lastFrame, &item.work.frameStep)) {
        return false;
    }
    _imp->getSequenceNameFromWriter(work.writer, &item.sequenceName);
    item.savePath = savePath;
    {
        QMutexLocker k(&_imp->renderQueueMutex);
        if (!_imp->renderSaveFiles.contains(savePath)) {
            _imp->renderSaveFiles.push_back(savePath);
        }
    }
    _imp->makeRenderProcess(&item);
    notifyRenderRestarted(item.work.writer, item.process);

    std::list<RenderQueueItem> items;
    items.push_back(item);
    _imp->startOrQueueRenders(false, items);

    return true;
}

void
AppInstance::releaseRenderSaveFile(const QString& savePath)
{
    if (savePath.isEmpty()) {
        return;
    }
    {
        QMutexLocker k(&_imp->renderQueueMutex);
        if (!_imp->renderSaveFiles.removeOne(savePath)) {
            return;
        }
    }
    QFile::remove(savePath);
}

bool
AppInstance::isRenderActiveOrQueued(const OutputEffectInstance* writer) const
{
    QMutexLocker k(&_imp->renderQueueMutex);

    for (const RenderQueueItem& item : _imp->activeRenders) {
        if (item.work.writer == writer) {
            return true;
        }
    }
    for (const RenderQueueItem& item : _imp->renderQueue) {
        if (item.work.writer == writer) {
            return true;
        }
    }

    return false;
}

ProcessHandlerPtr
AppInstance::getRenderProcess(const OutputEffectInstance* writer) const
{
    QMutexLocker k(&_imp->renderQueueMutex);

    for (const RenderQueueItem& item : _imp->activeRenders) {
        if ((item.work.writer == writer) && item.process) {
            return item.process;
        }
    }
    for (const RenderQueueItem& item : _imp->renderQueue) {
        if ((item.work.writer == writer) && item.process) {
            return item.process;
        }
    }

    return ProcessHandlerPtr();
}

void
AppInstance::renderForeground(const std::list<RenderWork>& writers)
{
    startWritersRendering(eRenderModeBlocking, writers);
}

namespace {
// The nodes whose render starts a QueuedEditsFlush holds while it applies their queue, innermost
// last. Only touched on the main thread.
std::vector<NodePtr>&
flushHeldNodes()
{
    static std::vector<NodePtr> nodes;

    return nodes;
}

void
collectRenderedNodes(const std::list<AppInstance::RenderWork>& writers,
                     std::vector<NodePtr>* nodes)
{
    std::set<Node*> walked;
    std::list<NodePtr> toWalk;
    for (std::list<AppInstance::RenderWork>::const_iterator it = writers.begin(); it != writers.end(); ++it) {
        if (it->writer) {
            toWalk.push_back(it->writer->getNode());
        }
    }

    // Only a node's parameters are read through an expression, so its inputs are not walked,
    // except for a node whose metadata a parameter reads, since that follows from its inputs.
    std::set<NodePtr> readByKnobs;
    std::set<NodePtr> metadataSources;
    while (!toWalk.empty()) {
        NodePtr node = toWalk.front();
        toWalk.pop_front();
        if (!node || !walked.insert(node.get()).second) {
            continue;
        }
        nodes->push_back(node);
        EffectInstancePtr effect = node->getEffectInstance();
        if (effect) {
            metadataSources.clear();
            effect->getAllExpressionDependenciesRecursive(readByKnobs, &metadataSources);
            toWalk.insert(toWalk.end(), metadataSources.begin(), metadataSources.end());
        }
        NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getGroup());
        if (group) {
            toWalk.push_back(group->getNode());
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            // The real input keeps a group in the walk, the redirected one steps into it or out of
            // a GroupInput. The inputs a queued connection change will commit are walked too.
            toWalk.push_back(node->getRealInput(i));
            toWalk.push_back(node->getInput(i));
            toWalk.push_back(node->getRealGuiInput(i));
            toWalk.push_back(node->getGuiInput(i));
        }
    }

    for (std::set<NodePtr>::const_iterator it = readByKnobs.begin(); it != readByKnobs.end(); ++it) {
        if (*it && (walked.find(it->get()) == walked.end())) {
            walked.insert(it->get());
            nodes->push_back(*it);
        }
    }
}

bool
isWriterRenderingDownstream(const NodePtr& node)
{
    std::list<OutputEffectInstance*> outputs;
    node->hasOutputNodesConnected(&outputs);
    for (std::list<OutputEffectInstance*>::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        if (!dynamic_cast<ViewerInstance*>(*it) && (*it)->isDoingSequentialRender()) {
            return true;
        }
    }

    return false;
}

// A render that is not asked to abort, such as a Write's frame, may rightly take far longer than
// an aborted one is given to end, so the wait for it is this many times as long.
const int kUnabortedRenderWaitFactor = 60;

// Called with the node's render starts held, so the renders it waits for are the ones that
// already hold the node, and their number only falls, apart from an aborted render that passes
// the hold on its way out. The window restarts only when that number reaches a new low, so the
// whole wait is at most one window per render holding the node when it began. On a timeout,
// *windowMs is the window that ran out.
bool
waitForNodeRendersToEnd(const NodePtr& node,
                        bool abortViewers,
                        qint64* windowMs)
{
    int fewestHolders = node->getNRendersHoldingNode();
    if (fewestHolders == 0) {
        return true;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    if (abortViewers && effect) {
        effect->abortViewerRendersForEdit();
    }
    const qint64 abortedWindowMs = AbortWatchdog::getTimeoutMs();
    const qint64 unabortedWindowMs = abortedWindowMs * kUnabortedRenderWaitFactor;
    QElapsedTimer sinceProgress;
    sinceProgress.start();
    for (;;) {
        const int holders = node->getNRendersHoldingNode();
        if (holders == 0) {
            return true;
        }
        if (holders < fewestHolders) {
            fewestHolders = holders;
            sinceProgress.restart();
        }
        *windowMs = (abortViewers && !isWriterRenderingDownstream(node)) ? abortedWindowMs : unabortedWindowMs;
        if (sinceProgress.elapsed() > *windowMs) {
            return false;
        }
        QThread::msleep(1);
    }
}

bool
applyQueuedEdits(const NodePtr& node,
                 std::string* error)
{
    bool outputsOnly = false;
    if (!node->hasQueuedActions(&outputsOnly) || node->isDequeuingActions()) {
        return true;
    }
    node->holdRenderStartsWhileRendering();
    // As in dequeueActions(), an output edit alone aborts no viewer render: their current frames
    // are waited for instead.
    qint64 windowMs = 0;
    const bool idle = waitForNodeRendersToEnd(node, !outputsOnly, &windowMs);
    if (idle) {
        flushHeldNodes().push_back(node);
        node->dequeueActions();
        flushHeldNodes().pop_back();
    }
    node->releaseRenderStartsForEdit();
    if (!idle) {
        *error = AppInstance::tr("Nothing was rendered: a render of %1 made no progress for %2 ms, so the edits made to it before the render could not be applied.")
                     .arg(QString::fromUtf8(node->getFullyQualifiedName().c_str()))
                     .arg(windowMs)
                     .toStdString();
    }

    return idle;
}
} // namespace

QueuedEditsFlush::QueuedEditsFlush(const std::list<AppInstance::RenderWork>& writers)
    : _suspendedHolds()
    , _error()
{
    if (!qApp || (QThread::currentThread() != qApp->thread())) {
        return;
    }

    // Called from a callback of an outer flush's dequeueActions(): the render about to start
    // reads the nodes that flush holds on other threads, which would wait for it forever.
    _suspendedHolds.swap(flushHeldNodes());
    for (std::vector<NodePtr>::const_iterator it = _suspendedHolds.begin(); it != _suspendedHolds.end(); ++it) {
        (*it)->releaseRenderStartsForEdit();
    }

    // Applying one node's edits can queue another's, through its callbacks, so the tree is walked
    // twice.
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<NodePtr> nodes;
        collectRenderedNodes(writers, &nodes);
        for (std::vector<NodePtr>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            if (!applyQueuedEdits(*it, &_error)) {
                appPTR->writeToErrorLog_mt_safe(AppInstance::tr("Render"), QDateTime::currentDateTime(), QString::fromUtf8(_error.c_str()));
                appPTR->setRenderFailed();

                return;
            }
        }
    }
}

QueuedEditsFlush::~QueuedEditsFlush()
{
    for (std::vector<NodePtr>::const_iterator it = _suspendedHolds.begin(); it != _suspendedHolds.end(); ++it) {
        (*it)->holdRenderStartsWhileRendering();
    }
    if (!_suspendedHolds.empty()) {
        flushHeldNodes().swap(_suspendedHolds);
    }
}

void
AppInstancePrivate::getSequenceNameFromWriter(const OutputEffectInstance* writer,
                                              QString* sequenceName)
{
    ///get the output file knob to get the name of the sequence
    const DiskCacheNode* isDiskCache = dynamic_cast<const DiskCacheNode*>(writer);

    assert(writer);
    if (!writer) {
        throw std::logic_error(__func__);
    }
    if (isDiskCache) {
        *sequenceName = tr("Caching");
    } else {
        *sequenceName = QString();
        KnobIPtr fileKnob = writer->getKnobByName(kOfxImageEffectFileParamName);
        if (fileKnob) {
            KnobStringBase* isString = dynamic_cast<KnobStringBase*>( fileKnob.get() );
            assert(isString);
            if (isString) {
                *sequenceName = QString::fromUtf8( isString->getValue().c_str() );
            }
        }
    }
}

bool
AppInstancePrivate::validateRenderOptions(const AppInstance::RenderWork& w,
                                          int* firstFrame,
                                          int* lastFrame,
                                          int* frameStep)
{
    ///validate the frame range to render
    if ( (w.firstFrame == std::numeric_limits<int>::min()) || (w.lastFrame == std::numeric_limits<int>::max()) ) {
        double firstFrameD, lastFrameD;
        w.writer->getFrameRange_public(w.writer->getHash(), &firstFrameD, &lastFrameD, true);
        if ( (firstFrameD == std::numeric_limits<int>::min()) || (lastFrameD == std::numeric_limits<int>::max()) ) {
            _publicInterface->getFrameRange(&firstFrameD, &lastFrameD);
        }

        if (firstFrameD > lastFrameD) {
            Notifications::error(w.writer->getNode()->getLabel_mt_safe(),
                                 tr("First frame index in the sequence is greater than the last frame index.").toStdString());

            return false;
        }
        *firstFrame = (int)firstFrameD;
        *lastFrame = (int)lastFrameD;
    } else {
        *firstFrame = w.firstFrame;
        *lastFrame = w.lastFrame;
    }

    if ( (w.frameStep == std::numeric_limits<int>::max()) || (w.frameStep == std::numeric_limits<int>::min()) ) {
        ///Get the frame step from the frame step parameter of the Writer
        *frameStep = w.writer->getNode()->getFrameStepKnobValue();
    } else {
        *frameStep = std::max(1, w.frameStep);
    }

    return true;
}

void
AppInstancePrivate::startRenderingFullSequence(bool blocking,
                                               const RenderQueueItem& w)
{
    if (blocking) {
        BlockingBackgroundRender backgroundRender(w.work.writer);
        backgroundRender.blockingRender(w.work.useRenderStats, w.work.firstFrame, w.work.lastFrame, w.work.frameStep); //< doesn't return before rendering is finished
        return;
    }


    {
        QMutexLocker k(&renderQueueMutex);
        activeRenders.push_back(w);
    }
    launchRender(w);
}

void
AppInstancePrivate::launchRender(const RenderQueueItem& item)
{
    if (item.process) {
        item.process->startProcess();
    } else {
        item.work.writer->renderFullSequence(false, item.work.useRenderStats, NULL, item.work.firstFrame, item.work.lastFrame, item.work.frameStep);
    }
}

bool
AppInstancePrivate::canStartNow(const RenderQueueItem& item) const
{
    if (item.process) {
        return activeRenders.empty();
    }
    for (std::list<RenderQueueItem>::const_iterator it = activeRenders.begin(); it != activeRenders.end(); ++it) {
        if (!it->process) {
            return false;
        }
    }

    return true;
}

void
AppInstance::onQueuedRenderFinished(int /*retCode*/)
{
    RenderEngine* engine = qobject_cast<RenderEngine*>( sender() );

    if (!engine) {
        return;
    }
    OutputEffectInstancePtr effect = engine->getOutput();
    if (!effect) {
        return;
    }
    startNextQueuedRender(effect.get(), 0);
}

void
AppInstance::onRenderFinishedForExitStatus(int retCode)
{
    if (retCode != 0) {
        appPTR->setRenderFailed();
    }
}

void
AppInstance::removeRenderFromQueue(OutputEffectInstance* writer)
{
    QMutexLocker k(&_imp->renderQueueMutex);

    for (std::list<RenderQueueItem>::iterator it = _imp->renderQueue.begin(); it != _imp->renderQueue.end(); ++it) {
        if (it->work.writer == writer) {
            _imp->renderQueue.erase(it);
            break;
        }
    }
}

void
AppInstance::startNextQueuedRender(OutputEffectInstance* finishedWriter,
                                   const ProcessHandler* finishedProcess)
{
    std::list<RenderQueueItem> toStart;

    // Do not make the process die under the mutex otherwise we may deadlock
    ProcessHandlerPtr processDying;
    {
        QMutexLocker k(&_imp->renderQueueMutex);
        // Matched on the process too: a paused render process may end after its restart began,
        // and must neither end the restart nor start the next render early.
        bool finishedActive = false;
        for (std::list<RenderQueueItem>::iterator it = _imp->activeRenders.begin(); it != _imp->activeRenders.end(); ++it) {
            if ((it->work.writer == finishedWriter) && (it->process.get() == finishedProcess)) {
                processDying = it->process;
                _imp->activeRenders.erase(it);
                finishedActive = true;
                break;
            }
        }
        if (finishedActive) {
            // In queue order, every render that may now start.
            std::list<RenderQueueItem>::iterator it = _imp->renderQueue.begin();
            while (it != _imp->renderQueue.end()) {
                if (_imp->canStartNow(*it)) {
                    _imp->activeRenders.push_back(*it);
                    toStart.push_back(*it);
                    it = _imp->renderQueue.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    processDying.reset();

    for (std::list<RenderQueueItem>::const_iterator it = toStart.begin(); it != toStart.end(); ++it) {
        _imp->launchRender(*it);
    }
}

void
AppInstance::retireFailedRenderProcess(OutputEffectInstance* writer,
                                       const std::weak_ptr<ProcessHandler>& process,
                                       const QString& writerName)
{
    {
        const ProcessHandlerPtr handler = process.lock();
        if (handler) {
            startNextQueuedRender(writer, handler.get());
        }
    }
    Notifications::error(writerName.toStdString(), tr("The render process failed to start.").toStdString());
}

void
AppInstance::onBackgroundRenderProcessFinished()
{
    ProcessHandler* proc = qobject_cast<ProcessHandler*>( sender() );
    OutputEffectInstance* effect = 0;

    if (proc) {
        effect = proc->getWriter();
    }
    if (effect) {
        startNextQueuedRender(effect, proc);
    }
}

void
AppInstance::getFrameRange(double* first,
                           double* last) const
{
    return _imp->_currentProject->getFrameRange(first, last);
}

void
AppInstance::clearOpenFXPluginsCaches()
{
    NodesList activeNodes;

    // Inactive nodes keep their caches too: reactivating one must not replay stale results.
    _imp->_currentProject->getNodes_recursive(activeNodes, false);

    for (NodesList::iterator it = activeNodes.begin(); it != activeNodes.end(); ++it) {
        (*it)->purgeAllInstancesCaches();
    }
    // A purge only touches its own node, and a refresh downstream of each would revisit the
    // nodes they share once per purged node; one pass over the project visits each node once,
    // after its inputs.
    _imp->_currentProject->forceComputeInputDependentDataOnAllTrees();
}

void
AppInstance::clearAllLastRenderedImages()
{
    NodesList activeNodes;

    _imp->_currentProject->getNodes_recursive(activeNodes, false);

    for (NodesList::iterator it = activeNodes.begin(); it != activeNodes.end(); ++it) {
        (*it)->clearLastRenderedImage();
    }
}

void
AppInstance::aboutToQuit()
{
    // The other peers are told before the project goes.
    _imp->endLiveSessionQuietly();

    ///Clear nodes now, not in the destructor of the project as
    ///deleting nodes might reference the project.
    _imp->_currentProject->reset(true /*aboutToQuit*/, /*blocking*/true);

    // A scene job that already started still holds its node and reads this app through it.
    if (!SceneWorker::retireApp(shared_from_this(), 5000)) {
        std::cerr << "A scene job of a closed project still runs after 5 s; the project stays in memory until Natron exits." << std::endl;
    }

    // Queued renders never start now, no task can restart, and a running render process dies
    // with this app, possibly before loading its file.
    QStringList savePaths;
    {
        QMutexLocker k(&_imp->renderQueueMutex);
        savePaths.swap(_imp->renderSaveFiles);
        _imp->renderQueue.clear();
    }
    for (const QString& savePath : savePaths) {
        QFile::remove(savePath);
    }
}

bool
AppInstance::isQuitRequested() const
{
    return _imp->quitRequested;
}

void
AppInstance::quit()
{
    // A second quit while the first still waits for the renders would close the instance twice.
    if (_imp->quitRequested) {
        return;
    }
    _imp->quitRequested = true;
    appPTR->quit( shared_from_this() );
}

void
AppInstance::quitNow()
{
    _imp->quitRequested = true;
    appPTR->quitNow( shared_from_this() );
}

void
AppInstance::declareCurrentAppVariable_Python()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    /// define the app variable
    std::stringstream ss;

    ss << "app" << _imp->_appID + 1 << " = " << NATRON_ENGINE_PYTHON_MODULE_NAME << ".natron.getInstance(" << _imp->_appID << ") \n";
    if (appPTR->isBackground() && _imp->_appID == 0) {
        ss << "app = app1\n";
        ss << "root = app\n";
    }
    std::string script = ss.str();
    std::string err;
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("AppInstance::declareCurrentAppVariable_Python() failed!");
    }

    declareProjectParamsToPython();
}

std::string
AppInstance::declareProjectParamsToPython()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return std::string();
#endif
    const std::string appID = getAppIDString();
    std::map<std::string, KnobIWPtr>& declared = _imp->pythonProjectParams;
    std::map<std::string, KnobIPtr> current;
    const KnobsVec& knobs = _imp->_currentProject->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (!RFV::isDeclaredOnApp(**it)) {
            continue;
        }
        const std::string& name = (*it)->getName();
        if (NATRON_PYTHON_NAMESPACE::isKeyword(name)) {
            throw std::runtime_error(name + " is a Python keyword");
        }
        current[name] = *it;
    }

    std::stringstream ss;
    for (std::map<std::string, KnobIWPtr>::iterator it = declared.begin(); it != declared.end();) {
        if (current.find(it->first) == current.end()) {
            ss << "try:\n    del " << appID << "." << it->first << "\nexcept AttributeError:\n    pass\n";
            declared.erase(it++);
        } else {
            ++it;
        }
    }
    for (std::map<std::string, KnobIPtr>::const_iterator it = current.begin(); it != current.end(); ++it) {
        std::map<std::string, KnobIWPtr>::iterator found = declared.find(it->first);
        if ((found != declared.end()) && (found->second.lock() == it->second)) {
            continue;
        }
        ss << appID << "." << it->first << " = " << appID << ".getProjectParam('" << it->first << "')\n";
        declared[it->first] = it->second;
    }

    std::string script = ss.str();
    if (script.empty()) {
        return script;
    }
    std::string err;
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        throw std::runtime_error("Declaring the project parameters in Python failed: " + err);
    }

    return script;
}

void
AppInstance::refreshProjectParamsInPython()
{
    try {
        const std::string script = declareProjectParamsToPython();
        if (!script.empty() && !appPTR->isBackground()) {
            printAutoDeclaredVariable(script);
        }
    } catch (const std::exception& e) {
        qDebug() << e.what();
    }
}

double
AppInstance::getProjectFrameRate() const
{
    return _imp->_currentProject->getProjectFrameRate();
}

bool
AppInstance::isCreatingPythonGroup() const
{
    QMutexLocker k(&_imp->creatingGroupMutex);

    return _imp->_creatingGroup;
}

bool
AppInstance::isCreatingPythonGroupContents() const
{
    QMutexLocker k(&_imp->creatingGroupMutex);

    return _imp->_creatingGroup > _imp->_runningToolsets;
}

void
AppInstance::appendToScriptEditor(const std::string& str)
{
    std::cout << str <<  std::endl;
}

void
AppInstance::printAutoDeclaredVariable(const std::string& /*str*/)
{
}

void
AppInstance::execOnProjectCreatedCallback()
{
    UndoSuppressGuard noUndo(shared_from_this());
    std::string cb = appPTR->getCurrentSettings()->getOnProjectCreatedCB();

    if ( cb.empty() ) {
        return;
    }


    std::vector<std::string> args;
    std::string error;
    try {
        NATRON_PYTHON_NAMESPACE::getFunctionArguments(cb, &error, &args);
    } catch (const std::exception& e) {
        appendToScriptEditor( std::string("Failed to get signature of onProjectCreated callback: ")
                              + e.what() );

        return;
    }

    if ( !error.empty() ) {
        appendToScriptEditor("Failed to get signature of onProjectCreated callback: " + error);

        return;
    }

    std::string signatureError;
    signatureError.append("The on project created callback supports the following signature(s):\n");
    signatureError.append("- callback(app)");
    if (args.size() != 1) {
        appendToScriptEditor("Wrong signature of onProjectCreated callback: " + signatureError);

        return;
    }
    if (args[0] != "app") {
        appendToScriptEditor("Wrong signature of onProjectCreated callback: " + signatureError);

        return;
    }
    std::string script = moduleCallbackScript(cb + "(" + getAppIDString() + ")");
    std::string err;
    std::string output;
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, &output) ) {
        appendToScriptEditor("Failed to run onProjectCreated callback: " + err);
    } else {
        if ( !output.empty() ) {
            appendToScriptEditor(output);
        }
    }
} // AppInstance::execOnProjectCreatedCallback

bool
AppInstance::rebindsAppVariable() const
{
    return !isBackground();
}

std::string
AppInstance::getAppIDString() const
{
    if ( appPTR->isBackground() ) {
        // `app` is the first background app's alias; a later one has only its own variable.
        if (getAppID() == 0) {
            return "app";
        }

        return "app" + std::to_string(getAppID() + 1);
    } else {
        QString appID =  QString( QString::fromUtf8("app%1") ).arg(getAppID() + 1);

        return appID.toStdString();
    }
}

std::string
AppInstance::moduleCallbackScript(const std::string& statement) const
{
    const std::string appID = getAppIDString();
    if (appID == "app") {
        return "\n" + statement + "\n";
    }
    if (!appPTR->isBackground() && !rebindsAppVariable()) {
        return "\n" + statement + "\n";
    }
    std::string script = "app = " + appID + "\nroot = " + appID + "\n";
    if (!appPTR->isBackground()) {
        return script + statement + "\n";
    }

    // The first app's own node declarations run `app.<name>`, so the alias must come back even
    // when the callback raises; the exception still propagates to the caller unchanged.
    return script + "try:\n    " + statement + "\nfinally:\n    app = app1\n    root = app\n";
}

void
AppInstance::onGroupCreationFinished(const NodePtr& node,
                                     const Serialization::NodeSerializationPtr& serialization, bool /*autoConnect*/)
{
    assert(node);
    if (!node) {
        throw std::logic_error(__func__);
    }

    // If the node is a PyPlug we might have set in the Python scripts the Mask and Optional knobs of the GroupInput
    // nodes, but nothing updated the inputs since we were loading the PyPlug, ensure they are up to date.
    node->initializeInputs();
    if ( !_imp->_currentProject->isLoadingProject() && !serialization ) {
        NodeGroup* isGrp = node->isEffectGroup();
        assert(isGrp);
        if (!isGrp) {
            return;
        }

        isGrp->forceComputeInputDependentDataOnAllTrees();
    }
}

void
AppInstance::onNetworkBuilderPopulated(const NodePtr& node,
                                       const Serialization::NodeSerializationPtr& serialization, bool autoConnect)
{
    AppInstance::onGroupCreationFinished(node, serialization, autoConnect);
}

bool
AppInstance::saveTemp(const std::string& filename)
{
    std::string outFile = filename;
    std::string path = SequenceParsing::removePath(outFile);
    ProjectPtr project = getProject();

    return project->saveProject_imp(QString::fromUtf8( path.c_str() ), QString::fromUtf8( outFile.c_str() ), false, false, 0);
}

bool
AppInstance::save(const std::string& filename)
{
    if (getLiveSessionState() == LiveSessionState::eJoined) {
        return requestLiveSessionSave();
    }
    ProjectPtr project = getProject();

    if ( project->hasProjectBeenSavedByUser() ) {
        QString projectFilename = project->getProjectFilename();
        QString projectPath = project->getProjectPath();

        return project->saveProject(projectPath, projectFilename, 0);
    } else {
        return saveAs(filename);
    }
}

bool
AppInstance::saveAs(const std::string& filename)
{
    if (_imp->sessionClient) {
        leaveLiveSession(tr("You left the live session to save your own copy of the project."));
    }
    std::string outFile = filename;
    std::string path = SequenceParsing::removePath(outFile);

    return getProject()->saveProject(QString::fromUtf8( path.c_str() ), QString::fromUtf8( outFile.c_str() ), 0);
}

bool
AppInstance::hostLiveSession(const QString& bindAddress,
                             quint16 port,
                             const QString& displayName,
                             QString* error)
{
    if (getLiveSessionState() != LiveSessionState::eNone) {
        if (error) {
            *error = tr("This project is already in a live session: leave it first.");
        }

        return false;
    }
    const QString hostName = displayName.trimmed();
    if (hostName.isEmpty()) {
        if (error) {
            *error = tr("The Display Name is empty: host with a Display Name.");
        }

        return false;
    }
    SessionHost* host = new SessionHost(shared_from_this());
    if (!host->start(bindAddress, port, hostName, error)) {
        delete host;

        return false;
    }
    _imp->sessionHost = host;
    _imp->sessionAddress = QString::fromUtf8("%1:%2").arg(bindAddress.isEmpty() ? QString::fromUtf8("0.0.0.0") : bindAddress).arg(host->serverPort());
    QObject::connect(host, &SessionHost::peerCountChanged, this, [this](int) { Q_EMIT liveSessionChanged(); });
    // Queued: a bye or dropped connection can be handled while a peer's edit is being applied,
    // when the deletion would be taken for that peer's.
    QPointer<SessionHost> hostGuard(host);
    QObject::connect(host, &SessionHost::peerLeft, this, [this, hostGuard](const QString& name) {
        if (!hostGuard) {
            return;
        }
        if ((_imp->sessionHost == hostGuard) && (name.trimmed() != _imp->sessionDisplayName)) {
            LiveSession::removePersonalViewer(shared_from_this(), name);
        }
        hostGuard->releaseName(name); }, Qt::QueuedConnection);
    QObject::connect(host, &SessionHost::sessionMessage, this, &AppInstance::liveSessionMessage);
    QObject::connect(host, &SessionHost::remoteNodesEdited, this, &AppInstance::liveSessionRemoteEdit);
    forwardPresence(host->presence());
    _imp->_currentProject->setLiveSessionRole(Project::LiveSessionRole::eHost, QString());
    _imp->sessionDisplayName = hostName;
    Q_EMIT liveSessionChanged();
    ensureLiveSessionPersonalViewer(true);

    return true;
}

void
AppInstance::joinLiveSession(const QString& host,
                             quint16 port,
                             const QString& displayName)
{
    if (getLiveSessionState() != LiveSessionState::eNone) {
        leaveLiveSession(QString());
    }
    SessionClient* client = new SessionClient(shared_from_this());
    _imp->sessionClient = client;
    _imp->sessionAddress = QString::fromUtf8("%1:%2").arg(host).arg(port);
    _imp->sessionDisplayName = displayName;
    QObject::connect(client, &SessionClient::joined, this, [this, host]() {
        ProjectPtr project = _imp->_currentProject;
        project->setLiveSessionRole(Project::LiveSessionRole::eClient, tr("Live: %1 @ %2").arg(project->getProjectFilename(), host));
        Q_EMIT liveSessionChanged();
    });
    // Queued: both signals come while the host's project is being applied, when nothing done is
    // this user's own edit, and the personal viewer is.
    QPointer<SessionClient> joinedClient(client);
    auto ensureJoinedViewer = [this, joinedClient]() {
        if (joinedClient && (_imp->sessionClient == joinedClient) && (getLiveSessionState() == LiveSessionState::eJoined)) {
            ensureLiveSessionPersonalViewer(false);
        }
    };
    QObject::connect(client, &SessionClient::joined, this, ensureJoinedViewer, Qt::QueuedConnection);
    QObject::connect(client, &SessionClient::projectReloaded, this, ensureJoinedViewer, Qt::QueuedConnection);
    QObject::connect(client, &SessionClient::sessionMessage, this, &AppInstance::liveSessionMessage);
    QObject::connect(client, &SessionClient::remoteNodesEdited, this, &AppInstance::liveSessionRemoteEdit);
    forwardPresence(client->presence());
    QObject::connect(client, &SessionClient::left, this, [this, client](const QString& reason) { _imp->onClientLeft(client, reason); });
    client->connectToHost(host, port, displayName);
    Q_EMIT liveSessionChanged();
}

void
AppInstance::leaveLiveSession(const QString& reason)
{
    if (SessionClient* client = _imp->sessionClient) {
        // left() ends it through onClientLeft().
        client->leave(reason);
        if (_imp->sessionClient == client) {
            _imp->onClientLeft(client, reason);
        }

        return;
    }
    if (SessionHost* host = _imp->sessionHost) {
        _imp->sessionHost = nullptr;
        _imp->sessionAddress.clear();
        host->disconnect(this);
        host->stop();
        host->scheduleDeletion();
        _imp->forgetPersonalViewer(false);
        _imp->_currentProject->setLiveSessionRole(Project::LiveSessionRole::eNone, QString());
        Q_EMIT liveSessionEnded(reason.isEmpty() ? tr("You stopped hosting the live session.") : reason);
        Q_EMIT liveSessionChanged();
    }
}

bool
AppInstance::requestLiveSessionSave()
{
    if (getLiveSessionState() != LiveSessionState::eJoined) {
        return false;
    }
    _imp->sessionClient->requestSave();

    return true;
}

void
AppInstance::forwardPresence(SessionPresence* presence)
{
    QObject::connect(presence, &SessionPresence::usersChanged, this, &AppInstance::liveSessionUsersChanged);
    QObject::connect(presence, &SessionPresence::userChanged, this, &AppInstance::liveSessionPresenceChanged);
    QObject::connect(presence, &SessionPresence::viewerChanged, this, &AppInstance::liveSessionViewerChanged);
}

void
AppInstance::ensureLiveSessionPersonalViewer(bool claimUnowned)
{
    NodePtr viewer = LiveSession::ensurePersonalViewer(shared_from_this(), _imp->sessionDisplayName, claimUnowned);
    _imp->personalViewer = viewer;
    Q_EMIT liveSessionPersonalViewerChanged();
}

NodePtr
AppInstance::getLiveSessionPersonalViewer() const
{
    return _imp->personalViewer.lock();
}

SessionPresence*
AppInstance::getLiveSessionPresence() const
{
    if (_imp->sessionHost) {
        return _imp->sessionHost->presence();
    }
    if (_imp->sessionClient) {
        return _imp->sessionClient->presence();
    }

    return nullptr;
}

AppInstance::LiveSessionState
AppInstance::getLiveSessionState() const
{
    if (_imp->sessionHost) {
        return LiveSessionState::eHosting;
    }
    if (_imp->sessionClient) {
        return (_imp->sessionClient->state() == SessionClient::State::eJoined) ? LiveSessionState::eJoined : LiveSessionState::eConnecting;
    }

    return LiveSessionState::eNone;
}

int
AppInstance::getLiveSessionPeerCount() const
{
    return _imp->sessionHost ? _imp->sessionHost->peerCount() : 0;
}

QString
AppInstance::getLiveSessionAddress() const
{
    return _imp->sessionAddress;
}

SessionHost*
AppInstance::getLiveSessionHost() const
{
    return _imp->sessionHost;
}

SessionClient*
AppInstance::getLiveSessionClient() const
{
    return _imp->sessionClient;
}

AppInstancePtr
AppInstance::loadProject(const std::string& filename)
{
    Project::OpenTarget target;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromUtf8(filename.c_str()), &target, &refusal)) {
        Notifications::error(tr("Project loader").toStdString(), refusal.toStdString());

        return AppInstancePtr();
    }

    leaveLiveSession(tr("Opening another project ended your part in the live session."));

    //We are in background mode, there can only be 1 instance active, wipe the current project
    ProjectPtr project = getProject();
    project->resetProject();

    bool ok = project->loadProject(QString(), target.source);
    if (ok) {
        return shared_from_this();
    }

    project->resetProject();

    return AppInstancePtr();
}

bool
AppInstance::getCurrentTake(TakeName* take) const
{
    const ProjectPtr project = getProject();
    if (!project) {
        return false;
    }
    const std::string file = (project->getProjectPath() + project->getProjectFilename()).toStdString();
    if (file.empty()) {
        return false;
    }
    if (_imp->currentTake && std::filesystem::path(_imp->currentTake->format()).lexically_normal() == std::filesystem::path(file).lexically_normal()) {
        *take = *_imp->currentTake;

        return true;
    }

    return parseTakeProjectFile(file, take);
}

void
AppInstance::setCurrentTake(const TakeName& take)
{
    _imp->currentTake.reset(new TakeName(take));
}

std::shared_ptr<PhotoCatalog>
AppInstance::getPhotoCatalog() const
{
    return _imp->photoCatalog.lock();
}

void
AppInstance::setPhotoCatalog(const std::shared_ptr<PhotoCatalog>& catalog)
{
    _imp->photoCatalog = catalog;
}

///Close the current project but keep the window
bool
AppInstance::resetProject()
{
    // A script run from the event loop of a waiting save would reset the project under it.
    if (getProject()->isSavingOnMainThread()) {
        return false;
    }
    leaveLiveSession(tr("The project was closed, which ended your part in the live session."));
    getProject()->reset(false /*aboutToQuit*/, true /*blocking*/);

    return true;
}

///Reset + close window, quit if last window
bool
AppInstance::closeProject()
{
    // A script run from the event loop of a waiting save would destroy the project under it.
    if (getProject()->isSavingOnMainThread()) {
        return false;
    }
    _imp->endLiveSessionQuietly();
    getProject()->reset(true/*aboutToQuit*/, true /*blocking*/);
    quit();

    return true;
}

///Opens a new project
AppInstancePtr
AppInstance::newProject()
{
    CLArgs cl;
    AppInstancePtr app = appPTR->newAppInstance(cl, false);

    return app;
}

namespace {

bool
isNameStart(char c)
{
    return c == '_' || ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'));
}

bool
isNameChar(char c)
{
    return isNameStart(c) || ((c >= '0') && (c <= '9'));
}

// Names that let an expression reach nodes or parameters other than through their names in its
// text, or read state other than names.
bool
nameReachesAnything(const std::string& name)
{
    static const char* const prefixes[] = {
        "getInput", "getOutput", "metadata", 0
    };
    static const char* const names[] = {
        "getNode", "getNodes", "getChildren", "getattr", "globals", "locals", "eval", "exec", "rfv", 0
    };

    for (int i = 0; prefixes[i]; ++i) {
        if (name.compare(0, std::strlen(prefixes[i]), prefixes[i]) == 0) {
            return true;
        }
    }
    for (int i = 0; names[i]; ++i) {
        if (name == names[i]) {
            return true;
        }
    }

    return false;
}

// The identifiers in the knob's invalid expressions, quoted ones included, with thisNode and
// thisParam read as the name of the knob's node, and the names of the deactivated nodes that made
// them invalid, which an expression can reach through code not in its text.
void
readInvalidExpressionNames(const KnobIPtr& knob,
                           std::set<std::string>* names,
                           bool* always)
{
    std::string ownerName;
    {
        EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
        NodePtr node = effect ? effect->getNode() : NodePtr();
        if (node) {
            ownerName = node->getScriptName_mt_safe();
        }
    }
    *always = false;
    for (int d = 0; d < knob->getDimension(); ++d) {
        if (knob->isExpressionValid(d, 0)) {
            continue;
        }
        knob->getExpressionMissingNodeNames(d, names);
        const std::string expr = knob->getExpression(d);
        std::size_t i = 0;
        while (i < expr.size()) {
            if (!isNameStart(expr[i])) {
                // Skip the rest of a number such as 1e5 so its letters are not read as a name.
                if ((expr[i] >= '0') && (expr[i] <= '9')) {
                    while ((i < expr.size()) && isNameChar(expr[i])) {
                        ++i;
                    }
                } else {
                    ++i;
                }
                continue;
            }
            std::size_t end = i + 1;
            while ((end < expr.size()) && isNameChar(expr[end])) {
                ++end;
            }
            const std::string name = expr.substr(i, end - i);
            i = end;
            if (nameReachesAnything(name)) {
                *always = true;
            } else if ((name == "thisNode") || (name == "thisParam")) {
                if (!ownerName.empty()) {
                    names->insert(ownerName);
                }
            } else {
                names->insert(name);
            }
        }
    }
    if (names->empty()) {
        *always = true;
    }
}

} // anon namespace

void
AppInstance::addInvalidExpressionKnob(const KnobIPtr& knob)
{
    if (!knob) {
        return;
    }
    AppInstancePrivate::InvalidExprEntry entry;
    entry.knob = knob;
    readInvalidExpressionNames(knob, &entry.names, &entry.always);

    QMutexLocker k(&_imp->invalidExprKnobsMutex);
    _imp->indexInvalidExpressionKnob(knob.get(), entry);
}

void
AppInstance::removeInvalidExpressionKnob(const KnobI* knob)
{
    QMutexLocker k(&_imp->invalidExprKnobsMutex);

    _imp->eraseInvalidExpressionKnob(knob);
}

void
AppInstance::recheckInvalidExpressions()
{
    recheckInvalidExpressionsInternal(0);
}

void
AppInstance::recheckInvalidExpressionsReferencing(const std::set<std::string>& names)
{
    if ((_imp->invalidExprRecheckBatchDepth > 0) && (QThread::currentThread() == qApp->thread())) {
        _imp->invalidExprRecheckBatchNames.insert(names.begin(), names.end());

        return;
    }
    recheckInvalidExpressionsInternal(&names);
}

void
AppInstance::beginInvalidExpressionRecheckBatch()
{
    assert(QThread::currentThread() == qApp->thread());
    ++_imp->invalidExprRecheckBatchDepth;
}

void
AppInstance::endInvalidExpressionRecheckBatch()
{
    assert(QThread::currentThread() == qApp->thread());
    if (--_imp->invalidExprRecheckBatchDepth > 0) {
        return;
    }
    std::set<std::string> names;
    names.swap(_imp->invalidExprRecheckBatchNames);
    if (!names.empty()) {
        recheckInvalidExpressionsInternal(&names);
    }
}

void
AppInstance::recheckInvalidExpressionsInternal(const std::set<std::string>* names)
{
    if (getProject()->isProjectClosing()) {
        return;
    }
    // Every node made, put back or renamed comes through here.
    if (CurveNetExports* const exports = getCurveNetExports()) {
        exports->onNodesChanged();
    }
    std::vector<std::pair<const KnobI*, KnobIPtr>> knobs;
    {
        QMutexLocker k(&_imp->invalidExprKnobsMutex);
        std::set<const KnobI*> selected;
        if (names) {
            selected = _imp->invalidExprKnobsAlways;
            for (std::set<std::string>::const_iterator it = names->begin(); it != names->end(); ++it) {
                std::unordered_map<std::string, std::set<const KnobI*>>::const_iterator found = _imp->invalidExprKnobsByName.find(*it);
                if (found != _imp->invalidExprKnobsByName.end()) {
                    selected.insert(found->second.begin(), found->second.end());
                }
            }
        } else {
            for (std::map<const KnobI*, AppInstancePrivate::InvalidExprEntry>::const_iterator it = _imp->invalidExprKnobs.begin(); it != _imp->invalidExprKnobs.end(); ++it) {
                selected.insert(it->first);
            }
        }
        for (std::set<const KnobI*>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
            std::map<const KnobI*, AppInstancePrivate::InvalidExprEntry>::const_iterator found = _imp->invalidExprKnobs.find(*it);
            if (found != _imp->invalidExprKnobs.end()) {
                knobs.push_back(std::make_pair(*it, found->second.knob.lock()));
                if (knobs.back().second) {
                    ++_imp->invalidExprRechecks;
                }
            }
        }
    }

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        const KnobIPtr& knob = knobs[i].second;
        if (knob && !knob->checkInvalidExpressions()) {
            // Its expressions were set again: index it by what they mention now.
            addInvalidExpressionKnob(knob);
        } else {
            QMutexLocker k(&_imp->invalidExprKnobsMutex);
            std::map<const KnobI*, AppInstancePrivate::InvalidExprEntry>::iterator found = _imp->invalidExprKnobs.find(knobs[i].first);
            // Unless another knob took the address since.
            if ((found != _imp->invalidExprKnobs.end()) && (found->second.knob.lock() == knob)) {
                _imp->eraseInvalidExpressionKnob(knobs[i].first);
            }
        }
    }
}

U64
AppInstance::getInvalidExpressionRechecksCount() const
{
    QMutexLocker k(&_imp->invalidExprKnobsMutex);

    return _imp->invalidExprRechecks;
}

bool
AppInstance::runTemplateEdit(const QString& /*text*/,
                             const std::function<bool(TemplateEdit*)>& edit)
{
    TemplateEdit templateEdit;

    return edit(&templateEdit);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AppInstance.cpp"
