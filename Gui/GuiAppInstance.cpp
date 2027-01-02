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

#include "GuiAppInstance.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QInputDialog>
#include <QMutex>
#include <QPointer>
#include <QSettings>
#include <QStatusBar>
#include <QStringList>
#include <QTimer>
#include <QWindow>

#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Plugin.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/Settings.h"
#include "Engine/StartupGLDiag.h"
#include "Engine/TemplateNode.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Global/QtCompat.h"
#include "Global/StrUtils.h"

#include "Serialization/NodeSerialization.h"

#include "Gui/BackdropGui.h"
#include "Gui/ForegroundTaskDialog.h"
#include "Gui/GeoSpreadsheetPanel.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/KnobGuiFile.h"
#include "Gui/LoopBlockOverlay.h"
#include "Gui/MergeConflictResolve.h"
#include "Gui/MultiInstancePanel.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PhotoLibraryPanel.h"
#include "Gui/ProgressPanel.h"
#include "Gui/PythonUndoRecorder.h"
#include "Gui/SceneGraphPanel.h"
#include "Gui/SceneNodeStageSource.h"
#include "Gui/ScriptEditor.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/SplashScreen.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {

// Logs a checkpoint at the main window's first Expose and first UpdateRequest,
// which is where Qt builds its compositor pipelines and flushes the backing
// store, then removes itself.
class FirstExposeCheckpoint : public QObject {
public:
    explicit FirstExposeCheckpoint(QWindow* window)
        : QObject(window)
    {
        window->installEventFilter(this);
    }

    bool eventFilter(QObject* watched,
                     QEvent* event) override
    {
        if (!_exposeSeen && (event->type() == QEvent::Expose)) {
            _exposeSeen = true;
            report("first-expose");
        } else if (!_updateSeen && (event->type() == QEvent::UpdateRequest)) {
            _updateSeen = true;
            report("first-update-request");
        }
        if (_exposeSeen && _updateSeen) {
            watched->removeEventFilter(this);
        }

        return false;
    }

private:
    static void report(const char* name)
    {
        StartupGLDiag::checkpoint((std::string(name) + ":before").c_str());
        const std::string after = std::string(name) + ":after";
        QTimer::singleShot(0, [after]() { StartupGLDiag::checkpoint(after.c_str()); });
    }

    bool _exposeSeen = false;
    bool _updateSeen = false;
};

void
loadingStatusCheckpoint(const QString& status)
{
    if (!StartupGLDiag::enabled()) {
        return;
    }
    const QByteArray name = QByteArray("setLoadingStatus:") + status.toUtf8();
    StartupGLDiag::checkpoint(name.constData());
}

} // anonymous namespace

struct RotoPaintData
{
    NodePtr rotoPaintNode;
    RotoStrokeItemPtr stroke;
    bool isPainting;
    bool turboAlreadyActiveBeforePainting;

    ///The last mouse event tick bounding box, to render the least possible
    RectD lastStrokeMovementBbox;

    ///The index of the points/stroke we have rendered
    int lastStrokeIndex, multiStrokeIndex;

    ///The last points of the mouse event
    std::list<std::pair<Point, double> > lastStrokePoints;

    ///Used for the rendering algorithm to know where we stopped along the path
    double distToNextIn, distToNextOut;

    //The image used to render the currently drawn stroke mask
    ImagePtr strokeImage;

    RotoPaintData()
        : rotoPaintNode()
        , stroke()
        , isPainting(false)
        , turboAlreadyActiveBeforePainting(false)
        , lastStrokeMovementBbox()
        , lastStrokeIndex(-1)
        , multiStrokeIndex(0)
        , lastStrokePoints()
        , distToNextIn(0)
        , distToNextOut(0)
        , strokeImage()
    {
    }
};

struct KnobDnDData
{
    KnobIWPtr source;
    int sourceDimension;
    QDrag* drag;
};

struct GuiAppInstancePrivate
{
    Gui* _gui; //< ptr to the Gui interface
    bool _isClosing;

    //////////////
    ////This one is a little tricky:
    ////If the GUI is showing a dialog, then when the exec loop of the dialog returns, it will
    ////immediately process events that were triggered meanwhile. That means that if the dialog
    ////is popped after a request made inside a plugin action, then it may trigger another action
    ////like, say, overlay focus gain on the viewer. If this boolean is true we then don't do any
    ////check on the recursion level of actions. This is a limitation of using the main "qt" thread
    ////as the main "action" thread.
    int _showingDialog;
    mutable QMutex _showingDialogMutex;
    FileDialogPreviewProviderPtr _previewProvider;
    mutable QMutex lastTimelineViewerMutex;
    NodePtr lastTimelineViewer;
    LoadProjectSplashScreen* loadProjectSplash;
    std::string declareAppAndParamsString;
    int overlayRedrawRequests;
    mutable QMutex rotoDataMutex;
    RotoPaintData rotoData;
    // Roto shape and tracker marks, which their panels add and remove themselves.
    std::list<SequenceTime> timelineKeyframes, timelineUserKeys;
    // One sorted, duplicate-free set per owning panel.
    std::map<const void*, std::vector<SequenceTime>> panelKeys;
    std::map<const void*, std::vector<std::pair<double, double>>> panelDrivenFrames;
    std::map<Node*, NodeWPtr> nodesShownOnTimeline;
    // Sorted, without duplicates, derived from nodesShownOnTimeline.
    std::vector<SequenceTime> nodeKeys;
    std::atomic<bool> nodeKeysDirty;
    std::atomic<bool> nodeKeysRefreshQueued;
    bool nodeKeysChangedSinceSignal;
    bool panelForegroundRefreshQueued;
    KnobDnDData knobDnd;
    CurveNetExports::Subscription curveExportsSubscription;
    CurveNetKnobDrivers::Subscription curveDriversSubscription;
    // The nodes holding the knobs exports drove at the last refresh of their lines.
    std::vector<NodeGuiWPtr> curveExportLineNodes;
    bool curveExportLinesRefreshQueued;

    GuiAppInstancePrivate()
        : _gui(NULL)
        , _isClosing(false)
        , _showingDialog(0)
        , _showingDialogMutex()
        , _previewProvider()
        , lastTimelineViewerMutex()
        , lastTimelineViewer()
        , loadProjectSplash(0)
        , declareAppAndParamsString()
        , overlayRedrawRequests(0)
        , rotoDataMutex()
        , rotoData()
        , timelineKeyframes()
        , timelineUserKeys()
        , panelKeys()
        , panelDrivenFrames()
        , nodesShownOnTimeline()
        , nodeKeys()
        , nodeKeysDirty(false)
        , nodeKeysRefreshQueued(false)
        , nodeKeysChangedSinceSignal(false)
        , panelForegroundRefreshQueued(false)
        , knobDnd()
        , curveExportsSubscription()
        , curveDriversSubscription()
        , curveExportLineNodes()
        , curveExportLinesRefreshQueued(false)
    {
        _previewProvider = std::make_shared<FileDialogPreviewProvider>();
        rotoData.turboAlreadyActiveBeforePainting = false;
    }

    static DockablePanel* settingsPanelOf(const NodePtr& node)
    {
        NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());

        return nodeGui ? nodeGui->getSettingPanel() : 0;
    }

    static void collectShownKnobKeyframes(const NodePtr& node,
                                          std::list<SequenceTime>* keys)
    {
        NodePtr parent = node->getParentMultiInstance();
        DockablePanel* panel = settingsPanelOf(parent ? parent : node);
        if (!panel || !panel->isInForeground()) {
            return;
        }
        if (parent) {
            // A child instance's knobs are edited through its parent's table, not on a page.
            node->getAllKnobsKeyframes(keys);

            return;
        }
        // The RotoPanel publishes the selected items' own keys; a proxy keeps the last-shown item's
        // curves after the selection changes, and holds keys that reach no item through a layer.
        RotoCurveContextPtr curveContext = node->getCurveContext();
        node->getAllKnobsKeyframes(keys, [panel, curveContext](const KnobIPtr& knob) {
            return panel->isKnobOnVisiblePage(knob) && !(curveContext && curveContext->isItemProxyKnob(knob));
        });
    }

    void refreshNodeKeysIfDirty()
    {
        if (!nodeKeysDirty.exchange(false)) {
            return;
        }
        std::list<SequenceTime> keys;
        for (std::map<Node*, NodeWPtr>::iterator it = nodesShownOnTimeline.begin(); it != nodesShownOnTimeline.end();) {
            NodePtr node = it->second.lock();
            if (!node) {
                it = nodesShownOnTimeline.erase(it);
                continue;
            }
            if (node->isActivated()) {
                collectShownKnobKeyframes(node, &keys);
            }
            ++it;
        }
        std::vector<SequenceTime> sorted(keys.begin(), keys.end());
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        if (sorted != nodeKeys) {
            nodeKeys.swap(sorted);
            nodeKeysChangedSinceSignal = true;
        }
    }

    std::vector<SequenceTime> sortedKeysWithExtras()
    {
        refreshNodeKeysIfDirty();
        std::vector<SequenceTime> keys = nodeKeys;
        keys.insert(keys.end(), timelineKeyframes.begin(), timelineKeyframes.end());
        for (std::map<const void*, std::vector<SequenceTime>>::const_iterator it = panelKeys.begin(); it != panelKeys.end(); ++it) {
            keys.insert(keys.end(), it->second.begin(), it->second.end());
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

        return keys;
    }
};

GuiAppInstance::GuiAppInstance(int appID)
    : AppInstance(appID)
    , _imp(new GuiAppInstancePrivate)

{
#ifdef DEBUG
    qDebug() << "GuiAppInstance()" << (void*)(this);
#endif
    // Both registries: an export's override and its declared driver each change on their own
    // turn of the event loop, and a node's line needs both.
    if (CurveNetExports* exports = getCurveNetExports()) {
        _imp->curveExportsSubscription = exports->subscribe([this]() { scheduleCurveExportLinesRefresh(); });
    }
    if (CurveNetKnobDrivers* drivers = getCurveNetKnobDrivers()) {
        _imp->curveDriversSubscription = drivers->subscribe([this](const std::vector<CurveNetKnobDrivers::Dimension>&) { scheduleCurveExportLinesRefresh(); });
    }
}

void
GuiAppInstance::scheduleCurveExportLinesRefresh()
{
    if (_imp->curveExportLinesRefreshQueued) {
        return;
    }
    _imp->curveExportLinesRefreshQueued = true;
    QTimer::singleShot(0, this, [this]() {
        _imp->curveExportLinesRefreshQueued = false;
        if (_imp->_isClosing) {
            return;
        }
        Q_EMIT curveNetDrivesChanged();
        std::vector<NodeGuiWPtr> previous;
        previous.swap(_imp->curveExportLineNodes);
        std::set<const NodeGui*> refreshed;
        for (std::vector<NodeGuiWPtr>::const_iterator it = previous.begin(); it != previous.end(); ++it) {
            NodeGuiPtr nodeGui = it->lock();
            if (nodeGui && refreshed.insert(nodeGui.get()).second) {
                nodeGui->scheduleLinkLinesRefresh();
            }
        }
        CurveNetExports* exports = getCurveNetExports();
        const std::vector<CurveNetExports::Driven> driven = exports ? exports->getDriven() : std::vector<CurveNetExports::Driven>();
        std::set<const NodeGui*> kept;
        for (std::vector<CurveNetExports::Driven>::const_iterator it = driven.begin(); it != driven.end(); ++it) {
            // The Groups enclosing the owner draw its line when the export is outside them.
            for (NodePtr node = it->owner; node;) {
                NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
                if (nodeGui && kept.insert(nodeGui.get()).second) {
                    _imp->curveExportLineNodes.push_back(nodeGui);
                    if (refreshed.insert(nodeGui.get()).second) {
                        nodeGui->scheduleLinkLinesRefresh();
                    }
                }
                NodeGroupPtr enclosing = std::dynamic_pointer_cast<NodeGroup>(node->getGroup());
                node = enclosing ? enclosing->getNode() : NodePtr();
            }
        }
    });
}

ViewerInstance*
FileDialogPreviewProvider::getLiveViewer() const
{
    if (!viewerUI || !viewerNodeInternal || !viewerNode) {
        return 0;
    }

    return viewerUI->getInternalNode();
}

static void
destroyPreviewNodes(FileDialogPreviewProvider& provider)
{
    // An open file dialog shows the viewer in its layout. Destroying the node only schedules the
    // tab's deletion, so the dialog would keep laying out, and on close delete, a tab its Gui still
    // lists and its viewer effect still draws into.
    if (provider.viewerUI && provider.viewerUI->parentWidget()) {
        provider.viewerUI->abortRendering(false);
        SequenceFileDialog* dialog = qobject_cast<SequenceFileDialog*>(provider.viewerUI->window());
        if (!dialog || !dialog->releasePreviewViewer()) {
            provider.viewerUI->hide();
            provider.viewerUI->setParent(NULL);
        }
    }
    if (provider.viewerNodeInternal) {
        // Destroying the node also removes and schedules the deletion of its tab.
        provider.viewerNodeInternal->destroyNode(true, false);
    }
    provider.viewerNodeInternal.reset();
    provider.viewerNode.reset();
    provider.viewerUI.clear();

    for (std::map<std::string, NodePtr>::iterator it = provider.readerNodes.begin(); it != provider.readerNodes.end(); ++it) {
        if (it->second) {
            it->second->destroyNode(true, false);
        }
    }
    provider.readerNodes.clear();
}

void
GuiAppInstance::resetPreviewProvider()
{
    // Cleared in place: an open file dialog shares this provider and recreates the viewer lazily.
    if (_imp->_previewProvider) {
        destroyPreviewNodes(*_imp->_previewProvider);
    } else {
        _imp->_previewProvider = std::make_shared<FileDialogPreviewProvider>();
    }
}

void
GuiAppInstance::deletePreviewProvider()
{
    if (_imp->_previewProvider) {
        destroyPreviewNodes(*_imp->_previewProvider);
        _imp->_previewProvider.reset();
    }
}

void
GuiAppInstance::aboutToQuit()
{
#ifdef DEBUG
    qDebug() << "GuiAppInstance::aboutToQuit()" << (void*)(this);
#endif
    deletePreviewProvider();

    if (_imp->_gui) {
        ///don't show dialogs when about to close, otherwise we could enter in a deadlock situation
        _imp->_gui->setGuiAboutToClose(true);

        _imp->_gui->notifyGuiClosing();

        // The recorder records into the window's history, which goes with the window.
        setUndoRecorder(UndoRecorderPtr());
        if (_imp->_gui->getUndoHistory()) {
            _imp->_gui->getUndoHistory()->setReplayHook(std::function<void(bool)>());
        }

        // The scene stages of closed panels still stopping: none may evaluate a node the project
        // reset destroys.
        SceneNodeStageSource::joinReaped();
        AppInstance::aboutToQuit();

        _imp->_isClosing = true;
        _imp->_gui->hide();
        _imp->_gui->close();
        _imp->_gui->deleteLater();

        // Make sure all events are processed
        qApp->processEvents();
        // Make sure all deleteLater calls are reached
        qApp->sendPostedEvents(0, QEvent::DeferredDelete);
        // Those the panels just destroyed handed over.
        SceneNodeStageSource::joinReaped();

        _imp->_gui = 0;
    }
}

GuiAppInstance::~GuiAppInstance()
{
#ifdef DEBUG
    qDebug() << "~GuiAppInstance()" << (void*)(this);
#endif
}

bool
GuiAppInstance::isClosing() const
{
    return !_imp || _imp->_isClosing;
}

void
GuiAppInstance::loadInternal(const CLArgs& cl,
                             bool makeEmptyInstance)
{
    if (getAppID() == 0) {
        appPTR->setLoadingStatus( tr("Creating user interface...") );
    }

    try {
        declareCurrentAppVariable_Python();
    } catch (const std::exception& e) {
        throw std::runtime_error( e.what() );
    }

    GuiAppInstancePtr thisShared = std::dynamic_pointer_cast<GuiAppInstance>( shared_from_this() );
    assert(thisShared);
    _imp->_gui = new Gui(thisShared);
    StartupGLDiag::checkpoint("createGui:before");
    _imp->_gui->createGui();
    StartupGLDiag::checkpoint("createGui:after");

    {
        UndoHistory* history = _imp->_gui->getUndoHistory();
        setUndoRecorder(std::make_shared<PythonUndoRecorder>(history, thisShared));
        AppInstanceWPtr app = thisShared;
        history->setReplayHook([app](bool replaying) {
            AppInstancePtr locked = app.lock();
            if (locked) {
                locked->setReplayingUndo(replaying);
            }
        });
    }

    printAutoDeclaredVariable(_imp->declareAppAndParamsString);

    Q_EMIT pluginsPopulated();

    // Before the project is created, so onProjectCreated callbacks defined in initGui.py exist.
    StartupGLDiag::checkpoint("runInitGuiScripts:before");
    appPTR->runInitGuiScripts();
    StartupGLDiag::checkpoint("runInitGuiScripts:after");

    ///show the gui
    StartupGLDiag::checkpoint("show:before");
    _imp->_gui->show();
    StartupGLDiag::checkpoint("show:after");
    if (StartupGLDiag::enabled()) {
        if (QWindow* window = _imp->_gui->windowHandle()) {
            new FirstExposeCheckpoint(window);
        } else {
            StartupGLDiag::checkpoint("show:no-window-handle");
        }
    }

    SettingsPtr nSettings = appPTR->getCurrentSettings();
    QObject::connect( getProject().get(), SIGNAL(formatChanged(Format)), this, SLOT(projectFormatChanged(Format)) );
    QObject::connect(this, &AppInstance::liveSessionPersonalViewerChanged, this, [this]() {
        if (Gui* gui = _imp->_gui) {
            gui->showLiveSessionPersonalViewer(getLiveSessionPersonalViewer());
        }
    });

    {
        QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );
        if ( !settings.contains( QString::fromUtf8("checkForUpdates") ) ) {
            StandardButtonEnum reply = Dialogs::questionDialog(tr("Updates").toStdString(),
                                                               tr("Do you want %1 to check for updates "
                                                                  "on launch of the application?").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ).toStdString(), false);
            bool checkForUpdates = reply == eStandardButtonYes;
            nSettings->setCheckUpdatesEnabled(checkForUpdates);
        }

        if ( nSettings->isCheckForUpdatesEnabled() ) {
            appPTR->setLoadingStatus( tr("Checking if updates are available...") );
            loadingStatusCheckpoint(tr("Checking if updates are available..."));
            checkForNewVersion();
        }
    }

    /// Create auto-save dir if it does not exists
    QDir dir = Project::autoSavesDir();
    dir.mkpath( QString::fromUtf8(".") );
    if (getAppID() == 0) {
        // Render saves of renders that never started or never loaded them, left by a Natron that
        // quit or crashed.
        Project::removeStaleRenderSaves();
    }

    if (getAppID() == 0) {
        QString missingOpenGLError;
        if ( !appPTR->hasOpenGLForRequirements(eOpenGLRequirementsTypeViewer, &missingOpenGLError) ) {
            throw std::runtime_error( missingOpenGLError.toStdString() );
        }
    }

    if (makeEmptyInstance) {
        return;
    }

    executeCommandLinePythonCommands(cl);

    /// If this is the first instance of the software, try to load an autosave
    if ( (getAppID() == 0) && cl.getScriptFilename().isEmpty() ) {
        if ( findAndTryLoadUntitledAutoSave() ) {
            ///if we successfully loaded an autosave ignore the specified project in the launch args.
            return;
        }
    }


    QFileInfo info( cl.getScriptFilename() );

    if ( cl.getScriptFilename().isEmpty() || !info.exists() ) {
        getProject()->createViewer();
        execOnProjectCreatedCallback();

        const QString& imageFile = cl.getImageFilename();
        if ( !imageFile.isEmpty() ) {
            handleFileOpenEvent( imageFile.toStdString() );
        }
    } else {
        if ( info.suffix() == QString::fromUtf8("py") ) {
            appPTR->setLoadingStatus( tr("Loading script: ") + cl.getScriptFilename() );
            loadingStatusCheckpoint(tr("Loading script: ") + cl.getScriptFilename());

            ///If this is a Python script, execute it
            loadPythonScript(info);
            execOnProjectCreatedCallback();
        } else {
            Project::OpenTarget target;
            QString refusal;
            if (Project::classifyOpenTarget(cl.getScriptFilename(), &target, &refusal)) {
                appPTR->setLoadingStatus(tr("Loading project: ") + target.source);
                loadingStatusCheckpoint(tr("Loading project: ") + target.source);
                getProject()->loadProject(QString(), target.source);
                /// remove any file open event that might have occurred
                appPTR->setFileToOpen(QString());
            } else {
                Notifications::error(tr("Invalid file").toStdString(), refusal.toStdString());
                getProject()->createViewer();
                execOnProjectCreatedCallback();
            }
        }
    }

    const QString& extraOnProjectCreatedScript = cl.getDefaultOnProjectLoadedScript();
    if ( !extraOnProjectCreatedScript.isEmpty() ) {
        QFileInfo cbInfo(extraOnProjectCreatedScript);
        if ( cbInfo.exists() ) {
            loadPythonScript(cbInfo);
        }
    }
} // load

bool
GuiAppInstance::findAndTryLoadUntitledAutoSave()
{
    if ( !appPTR->getCurrentSettings()->isAutoSaveEnabledForUnsavedProjects() ) {
        return false;
    }

    QDir savesDir( Project::autoSavesDir() );
    QStringList entries = savesDir.entryList(QDir::Files | QDir::NoDotAndDotDot);
    QStringList foundAutosaves;
    for (int i = 0; i < entries.size(); ++i) {
        const QString & entry = entries.at(i);
        if (Project::autoSaveProjectNameLength(entry) == -1) {
            continue;
        }

        foundAutosaves << entry;
    }
    if ( foundAutosaves.empty() ) {
        return false;
    }

    QString text = tr("An auto-saved project was found with no associated project file.\n"
                      "Would you like to restore it?\n"
                      "Clicking No will remove this auto-save.");

    StandardButtonEnum ret = Dialogs::questionDialog(tr("Auto-save").toStdString(),
                                                     text.toStdString(), false, StandardButtons(eStandardButtonYes | eStandardButtonNo),
                                                     eStandardButtonYes);
    if ( (ret == eStandardButtonNo) || (ret == eStandardButtonEscape) ) {
        Project::clearAutoSavesDir();

        return false;
    }

    for (int i = 0; i < foundAutosaves.size(); ++i) {
        const QString& autoSaveFileName = foundAutosaves[i];
        if (i == 0) {
            //Load the first one into the current instance of Natron, then open-up new instances
            if ( !getProject()->loadProject(savesDir.path() + QLatin1Char('/'), autoSaveFileName, true) ) {
                return false;
            }
        } else {
            CLArgs cl;
            AppInstancePtr newApp = appPTR->newAppInstance(cl, false);
            if ( !newApp->getProject()->loadProject(savesDir.path() + QLatin1Char('/'), autoSaveFileName, true) ) {
                return false;
            }
        }
    }

    return true;
} // findAndTryLoadAutoSave

bool
GuiAppInstance::joinSelectedTemplate(const NodePtr& node,
                                     const NodesList& graphNodes,
                                     const NodesGuiList& selectedNodes)
{
    if (selectedNodes.empty()) {
        return false;
    }
    const ProjectPtr project = getProject();
    const LoopBlockOverlay::TemplateHulls hulls = LoopBlockOverlay::templateHulls(graphNodes, project);
    // Every selected node must belong to the template: a node made from a mixed selection is
    // as likely meant for the graph around the template as for the template itself.
    std::optional<std::set<std::string>> common;
    for (const NodeGuiPtr& gui : selectedNodes) {
        const NodePtr selected = gui->getNode();
        if (!selected || selected->isBackdropNode()) {
            continue;
        }
        const std::set<std::string> keys = LoopBlockOverlay::templatesOf(selected, hulls);
        if (!common) {
            common = keys;
        } else {
            std::set<std::string> both;
            std::set_intersection(common->begin(), common->end(), keys.begin(), keys.end(), std::inserter(both, both.end()));
            common->swap(both);
        }
        if (common->empty()) {
            return false;
        }
    }
    if (!common || (common->size() != 1) || !project->hasTemplateImport(*common->begin())) {
        return false;
    }

    return project->addToTemplate(*common->begin(), node, 0);
}

void
GuiAppInstance::joinTemplate(const NodePtr& node,
                             const NodeGuiPtr& nodeGui,
                             NodeGraph* graph,
                             const NodesGuiList& selectedNodes)
{
    if (node->isBackdropNode() || dynamic_cast<TemplateNode*>(node->getEffectInstance().get())) {
        return;
    }
    const ProjectPtr project = getProject();
    if (!project || project->isLoadingProject() || isCreatingNodeTree() || isApplyingGraphOps() || project->getTemplateImports().empty()) {
        return;
    }
    NodesList graphNodes;
    for (const NodeGuiPtr& gui : graph->getAllActiveNodes()) {
        const NodePtr graphNode = gui->getNode();
        if (graphNode && (graphNode != node)) {
            graphNodes.push_back(graphNode);
        }
    }
    if (joinSelectedTemplate(node, graphNodes, selectedNodes)) {
        return;
    }
    const QPointF centre = nodeGui->mapToScene(nodeGui->boundingRect().center());
    const std::string key = LoopBlockOverlay::templateHullAt(graphNodes, project, centre);
    if (!key.empty() && project->hasTemplateImport(key)) {
        project->addToTemplate(key, node, 0);
    }
}

void
GuiAppInstance::createNodeGui(const NodePtr &node,
                              const NodePtr& parentMultiInstance,
                              const CreateNodeArgs& args)
{
    NodeCreationStageLog::Scope createStage("createNodeGui");
    NodeCollectionPtr group = node->getGroup();
    NodeGraph* graph;

    if (group) {
        NodeGraphI* graph_i = group->getNodeGraph();
        assert(graph_i);
        graph = dynamic_cast<NodeGraph*>(graph_i);
        assert(graph);
    } else {
        graph = _imp->_gui->getNodeGraph();
    }
    if (!graph) {
        throw std::logic_error("");
    }

    Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);
    // Only a node placed next to the selection reads it; copying it for each node of a paste
    // costs the selection's size per pasted node.
    NodesGuiList selectedNodes;
    if (!serialization) {
        selectedNodes = graph->getSelectedNodes();
    }
    // Lays out the name and edges once, after every input, label and selection change below has
    // arrived, and before positioning, which reads the laid-out size. A backdrop's own creation
    // reads its name's height.
    std::optional<NodeRefreshBatch> refreshBatch;
    if (!serialization && !node->isBackdropNode()) {
        refreshBatch.emplace(graph);
    }
    NodeGuiPtr nodegui;
    {
        NodeCreationStageLog::Scope stage("nodeGraphItem");
        nodegui = _imp->_gui->createNodeGUI(node, args);
    }
    assert(nodegui);

    followTrackingInModal(node);
    _imp->_gui->refreshNodesToolBoxContextLater(graph);

    if (parentMultiInstance && nodegui) {
        nodegui->hideGui();


        NodeGuiIPtr parentNodeGui_i = parentMultiInstance->getNodeGui();
        assert(parentNodeGui_i);
        nodegui->setParentMultiInstance( std::dynamic_pointer_cast<NodeGui>(parentNodeGui_i) );
    }

    bool isViewer = node->isEffectViewer() != 0;
    if (isViewer) {
        NodeCreationStageLog::Scope stage("viewerGui");
        _imp->_gui->createViewerGui(node);
    }

    NodeGroup* isGroup = node->isEffectGroup();
    if ( isGroup && isGroup->isSubGraphUserVisible() ) {
        NodeCreationStageLog::Scope stage("groupGui");
        _imp->_gui->createGroupGui(node, args);
    }

    ///Don't initialize inputs if it is a multi-instance child since it is not part of  the graph
    if (!parentMultiInstance) {
        NodeCreationStageLog::Scope stage("inputsAndEdges");
        nodegui->initializeInputs();

        // This node's own GUI may have appeared after an existing output's edge already tried
        // (and failed) to source from it, e.g. while restoring nodes out of order. Ask each
        // existing output to refresh its edges now, the same way NodeGui::showGui() does.
        const NodesWList& outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                output->doRefreshEdgesGUI();
            }
        }
    }

    if ( !serialization && !isViewer ) {
        ///we make sure we can have a clean preview.
        {
            NodeCreationStageLog::Scope stage("preview");
            node->computePreviewImage(getTimeLine()->currentFrame());
        }
        {
            NodeCreationStageLog::Scope stage("autosave");
            triggerAutoSave();
        }
    }

    if (refreshBatch) {
        NodeCreationStageLog::Scope stage("nameAndEdges");
        refreshBatch.reset();
    }

    // NodeGui::initialize already placed a node whose serialization holds a position.
    const bool hasStoredPosition = serialization && serialization->layout.hasPosition;
    if (node->getParentMultiInstanceName().empty() && !hasStoredPosition) {
        NodeCreationStageLog::Scope stage("positioning");
        bool autoConnect = args.getProperty<bool>(kCreateNodeArgsPropAutoConnect);

        if ( selectedNodes.empty() || serialization) {
            autoConnect = false;
        }
        // A node declining the selected one is still placed beside it.
        const bool connectToSelected = !autoConnect || (selectedNodes.size() != 1) || node->getEffectInstance()->acceptsAutoConnectWith(selectedNodes.front()->getNode());
        double xPosHint = serialization ? std::numeric_limits<int>::min() : args.getProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 0);
        double yPosHint = serialization ? std::numeric_limits<int>::min() : args.getProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 1);
        if ( (xPosHint != std::numeric_limits<int>::min()) && (yPosHint != std::numeric_limits<int>::min()) && (!autoConnect) ) {
            QPointF pos = nodegui->mapToParent( nodegui->mapFromScene( QPointF(xPosHint, yPosHint) ) );
            nodegui->refreshPosition( pos.x(), pos.y(), true );
        } else {
            BackdropGui* isBd = dynamic_cast<BackdropGui*>( nodegui.get() );
            if (!isBd) {
                NodeGuiPtr selectedNode;
                if ( !serialization && (selectedNodes.size() == 1) ) {
                    selectedNode = selectedNodes.front();
                    BackdropGui* isBackdropGui = dynamic_cast<BackdropGui*>( selectedNode.get() );
                    if (isBackdropGui) {
                        selectedNode.reset();
                    }
                }
                nodegui->getDagGui()->moveNodesForIdealPosition(nodegui, selectedNode, autoConnect, connectToSelected);
            }
        }
    }

    if (!serialization && !parentMultiInstance && args.getProperty<bool>(kCreateNodeArgsPropAutoConnect)) {
        NodeCreationStageLog::Scope stage("templateJoin");
        joinTemplate(node, nodegui, graph, selectedNodes);
    }
} // createNodeGui

std::string
GuiAppInstance::openImageFileDialog(std::optional<std::pair<int, int>>* frameRange)
{
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    std::string ret = _imp->_gui->openImageSequenceDialog(frameRange);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }

    return ret;
}

int
GuiAppInstance::chooseItemDialog(const std::string& title,
                                 const std::string& label,
                                 const std::vector<std::string>& items)
{
    if (!_imp->_gui || items.empty()) {
        return -1;
    }
    QStringList list;
    for (std::vector<std::string>::const_iterator it = items.begin(); it != items.end(); ++it) {
        list.push_back(QString::fromUtf8(it->c_str()));
    }
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    bool ok = false;
    const QString chosen = QInputDialog::getItem(_imp->_gui, QString::fromUtf8(title.c_str()), QString::fromUtf8(label.c_str()), list, 0, false, &ok);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }

    return ok ? list.indexOf(chosen) : -1;
}

std::string
GuiAppInstance::saveImageFileDialog()
{
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    std::string ret =  _imp->_gui->saveImageSequenceDialog();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }

    return ret;
}

Gui*
GuiAppInstance::getGui() const
{
    return _imp->_gui;
}

bool
GuiAppInstance::shouldRefreshPreview() const
{
    return !_imp->_gui->isDraftRenderEnabled();
}

void
GuiAppInstance::errorDialog(const std::string & title,
                            const std::string & message,
                            bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->errorDialog(title, message, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

void
GuiAppInstance::errorDialog(const std::string & title,
                            const std::string & message,
                            bool* stopAsking,
                            bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->errorDialog(title, message, stopAsking, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

void
GuiAppInstance::warningDialog(const std::string & title,
                              const std::string & message,
                              bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->warningDialog(title, message, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

void
GuiAppInstance::warningDialog(const std::string & title,
                              const std::string & message,
                              bool* stopAsking,
                              bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->warningDialog(title, message, stopAsking, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

void
GuiAppInstance::informationDialog(const std::string & title,
                                  const std::string & message,
                                  bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->informationDialog(title, message, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

void
GuiAppInstance::informationDialog(const std::string & title,
                                  const std::string & message,
                                  bool* stopAsking,
                                  bool useHtml) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->informationDialog(title, message, stopAsking, useHtml);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }
}

StandardButtonEnum
GuiAppInstance::questionDialog(const std::string & title,
                               const std::string & message,
                               bool useHtml,
                               StandardButtons buttons,
                               StandardButtonEnum defaultButton) const
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return eStandardButtonIgnore;
    }
    StandardButtonEnum ret =  _imp->_gui->questionDialog(title, message, useHtml, buttons, defaultButton);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }

    return ret;
}

StandardButtonEnum
GuiAppInstance::questionDialog(const std::string & title,
                               const std::string & message,
                               bool useHtml,
                               StandardButtons buttons,
                               StandardButtonEnum defaultButton,
                               bool* stopAsking)
{
    appPTR->hideSplashScreen();
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        ++_imp->_showingDialog;
    }
    if (!_imp->_gui) {
        return eStandardButtonIgnore;
    }
    StandardButtonEnum ret =  _imp->_gui->questionDialog(title, message, useHtml, buttons, defaultButton, stopAsking);
    {
        QMutexLocker l(&_imp->_showingDialogMutex);
        --_imp->_showingDialog;
    }

    return ret;
}

bool
GuiAppInstance::isShowingDialog() const
{
    QMutexLocker l(&_imp->_showingDialogMutex);

    return _imp->_showingDialog > 0;
}

void
GuiAppInstance::onProjectNodesRestored()
{
    if (!_imp->_gui) {
        return;
    }
    _imp->_gui->onProjectNodesRestoredInNodeGraphs();
    // Every node of every sub-graph, so a Group's own pipes are repainted right after load too.
    NodesList allNodes;
    getProject()->getNodes_recursive(allNodes, true);
    for (NodesList::const_iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
        NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui());
        if (nodeGui) {
            nodeGui->refreshEdges();
            nodeGui->refreshKnobLinks();
        }
    }
    _imp->_gui->centerAllNodeGraphsWithTimer();
}

void
GuiAppInstance::aboutToDestroyProjectNodes()
{
    // The preview nodes live in the project's collection, so the reset would destroy them under
    // the provider, which would then render a viewer that is gone on the next format change.
    // Quitting has already deleted the provider and needs no new one.
    if (_imp->_previewProvider) {
        resetPreviewProvider();
    }
    if (_imp->_gui) {
        const std::list<SceneGraphPanel*> panels = _imp->_gui->getSceneGraphPanels();
        for (SceneGraphPanel* panel : panels) {
            panel->releaseNodeStages();
        }
        if (GeoSpreadsheetPanel* geoPanel = _imp->_gui->getGeoSpreadsheetPanel()) {
            geoPanel->releaseNodes();
        }
        if (PhotoLibraryPanel* library = _imp->_gui->getPhotoLibraryPanel()) {
            library->closeLoupe(false);
        }
    }
    SceneNodeStageSource::stopAll();
    SceneNodeStageSource::joinReaped();
}

void
GuiAppInstance::setupViewersForViews(const std::vector<std::string>& viewNames)
{
    _imp->_gui->updateViewersViewsMenu(viewNames);
}

void
GuiAppInstance::setViewersCurrentView(ViewIdx view)
{
    _imp->_gui->setViewersCurrentView(view);
}

void
GuiAppInstance::notifyRenderStarted(const QString & sequenceName,
                                    int firstFrame,
                                    int lastFrame,
                                    int frameStep,
                                    bool canPause,
                                    OutputEffectInstance* writer,
                                    const ProcessHandlerPtr & process)
{
    _imp->_gui->onRenderStarted(sequenceName, firstFrame, lastFrame, frameStep, canPause, writer, process);
}

void
GuiAppInstance::notifyRenderRestarted( OutputEffectInstance* writer,
                                       const ProcessHandlerPtr & process)
{
    _imp->_gui->onRenderRestarted(writer, process);
}

namespace {
// The modal shown while one node's job runs. Releasing it on destruction lets the dialog close
// should the job go away mid-run.
struct HeldModal {
    ForegroundTaskDialogPtr dialog;

    void release()
    {
        if (dialog) {
            ForegroundTaskDialogPtr d = dialog;
            dialog.reset();
            d->release();
        }
    }

    ~HeldModal()
    {
        release();
    }
};
} // anonymous namespace

void
GuiAppInstance::followTrackingInModal(const NodePtr& node)
{
    TrackerContextPtr context = node ? node->getTrackerContext() : TrackerContextPtr();
    if (!context) {
        return;
    }
    // Hooked here rather than in the tracker's settings panel so that tracking started from
    // Python, with no panel ever opened, is blocked the same way.
    std::shared_ptr<HeldModal> modal = std::make_shared<HeldModal>();
    NodeWPtr weakNode = node;
    TrackerContextWPtr weakContext = context;
    QObject::connect(context.get(), &TrackerContext::trackingStarted, this, [this, modal, weakNode, weakContext](int /*step*/) {
        modal->release();
        NodePtr n = weakNode.lock();
        Gui* gui = getGui();
        ProgressPanel* panel = gui ? gui->getProgressPanel() : 0;
        if (!n || !panel) {
            return;
        }
        // The tracker starts its progress task before it reports that tracking started.
        ProgressTaskInfoPtr task = panel->getTaskForNode(n);
        if (!task) {
            return;
        }
        ForegroundTaskDialog::Texts texts;
        texts.title = tr("Tracking");
        texts.taskFormat = tr("Tracking %1");
        texts.failureFormat = tr("Tracking %1 failed.");
        texts.failureTitle = tr("Tracking");
        std::vector<ForegroundTaskDialog::TaskDesc> tasks(1);
        tasks[0].label = QString::fromUtf8(n->getLabel().c_str());
        tasks[0].task = task;
        // Held until the tracker reports that the whole job has stopped: Cancel ends the progress
        // task at once, while the tracking thread may still be writing keyframes, and after the
        // frame loop the tracker solves for its transform under a progress task of its own.
        // trackingJobFinished comes once that solve has written its last value.
        modal->dialog = ForegroundTaskDialog::show(gui, texts, tasks, true);
        if (modal->dialog) {
            // Otherwise the tracker only learns of the cancel from its next progress report,
            // which it throttles, and tracks more frames meanwhile.
            modal->dialog->setOnCancel([weakContext]() {
                TrackerContextPtr c = weakContext.lock();
                if (c) {
                    c->abortTracking();
                }
            });
        }
    });
    QObject::connect(context.get(), &TrackerContext::trackingJobFinished, this, [modal]() {
        modal->release();
    });
} // GuiAppInstance::followTrackingInModal

std::shared_ptr<void>
GuiAppInstance::showProgressModal(const NodePtr& node,
                                  const std::string& title,
                                  const std::function<void()>& onCancel)
{
    Gui* gui = getGui();
    ProgressPanel* panel = gui ? gui->getProgressPanel() : 0;
    ProgressTaskInfoPtr task = (node && panel) ? panel->getTaskForNode(node) : ProgressTaskInfoPtr();
    if (!task) {
        return std::shared_ptr<void>();
    }
    const QString qtitle = QString::fromUtf8(title.c_str());
    ForegroundTaskDialog::Texts texts;
    texts.title = qtitle;
    texts.taskFormat = qtitle + QString::fromUtf8(": %1");
    texts.failureFormat = tr("%1 failed.");
    texts.failureTitle = qtitle;
    std::vector<ForegroundTaskDialog::TaskDesc> tasks(1);
    tasks[0].label = QString::fromUtf8(node->getLabel().c_str());
    tasks[0].task = task;
    std::shared_ptr<HeldModal> modal = std::make_shared<HeldModal>();
    modal->dialog = ForegroundTaskDialog::show(gui, texts, tasks, true);
    if (!modal->dialog) {
        return std::shared_ptr<void>();
    }
    if (onCancel) {
        modal->dialog->setOnCancel(onCancel);
    }

    return modal;
}

void
GuiAppInstance::renderForeground(const std::list<RenderWork>& writers)
{
    Gui* gui = _imp->_gui;
    ProgressPanel* panel = gui ? gui->getProgressPanel() : 0;

    // A writer that fails validation or is disabled gets no new task, so its node may still carry
    // a task from an earlier render; remembering those tells a stale task from a new one. A
    // restart reuses its task, so for it only the render's presence in the queue tells.
    std::vector<ProgressTaskInfoPtr> previousTasks;
    for (std::list<RenderWork>::const_iterator it = writers.begin(); it != writers.end(); ++it) {
        NodePtr node = it->writer ? it->writer->getNode() : NodePtr();
        previousTasks.push_back((panel && node && !it->isRestart) ? panel->getTaskForNode(node) : ProgressTaskInfoPtr());
    }

    // A writer that started before another threw is still rendering, so it is followed below.
    // The error is shown only once those tasks are marked foreground and followed by the
    // progress dialog, since the error dialog's event loop can run their signals and timers.
    std::string startError;
    try {
        startWritersRendering(eRenderModeForeground, writers);
    } catch (const std::exception& e) {
        startError = e.what();
    }

    std::vector<ForegroundTaskDialog::TaskDesc> tasks;
    if (panel) {
        std::size_t index = 0;
        for (std::list<RenderWork>::const_iterator it = writers.begin(); it != writers.end(); ++it, ++index) {
            NodePtr node = it->writer ? it->writer->getNode() : NodePtr();
            if (!node || !isRenderActiveOrQueued(it->writer)) {
                continue;
            }
            ProgressTaskInfoPtr task = panel->getTaskForNode(node);
            if (!task || (task == previousTasks[index])) {
                continue;
            }
            ForegroundTaskDialog::TaskDesc desc;
            desc.label = QString::fromUtf8(node->getLabel_mt_safe().c_str());
            desc.task = task;
            tasks.push_back(desc);
        }
    }

    if (!startError.empty()) {
        const std::string title = tr("Render").toStdString();
        QTimer::singleShot(0, this, [title, startError]() {
            Dialogs::errorDialog(title, startError);
        });
    }

    ForegroundTaskDialog::Texts texts;
    texts.title = tr("Rendering");
    texts.taskFormat = tr("Rendering %1 (%2 of %3)");
    texts.failureFormat = tr("Rendering %1 failed.");
    texts.failureTitle = tr("Render");
    ForegroundTaskDialog::show(gui, texts, tasks);
} // GuiAppInstance::renderForeground

void
GuiAppInstance::setUndoRedoStackLimit(int limit)
{
    _imp->_gui->setUndoRedoStackLimit(limit);
}

void
GuiAppInstance::progressStart(const NodePtr& node,
                              const std::string &message,
                              const std::string &messageid,
                              bool canCancel)
{
    _imp->_gui->progressStart(node, message, messageid, canCancel);
}

void
GuiAppInstance::progressEnd(const NodePtr& node)
{
    _imp->_gui->progressEnd(node);
}

bool
GuiAppInstance::progressUpdate(const NodePtr& node,
                               double t)
{
    bool ret =  _imp->_gui->progressUpdate(node, t);

    return ret;
}

void
GuiAppInstance::onMaxPanelsOpenedChanged(int maxPanels)
{
    _imp->_gui->onMaxVisibleDockablePanelChanged(maxPanels);
}

void
GuiAppInstance::onRenderQueuingChanged(bool queueingEnabled)
{
    _imp->_gui->getProgressPanel()->onRenderQueuingSettingChanged(queueingEnabled);
}

void
GuiAppInstance::connectViewersToViewerCache()
{
    if (_imp->_gui) {
        _imp->_gui->connectViewersToViewerCache();
    }
}

void
GuiAppInstance::disconnectViewersFromViewerCache()
{
    if (_imp->_gui) {
        _imp->_gui->disconnectViewersFromViewerCache();
    }
}

FileDialogPreviewProviderPtr
GuiAppInstance::getPreviewProvider() const
{
    return _imp->_previewProvider;
}

void
GuiAppInstance::projectFormatChanged(const Format& /*f*/)
{
    ViewerInstance* viewer = _imp->_previewProvider ? _imp->_previewProvider->getLiveViewer() : 0;
    if (viewer) {
        viewer->renderCurrentFrame(true);
    }
}

bool
GuiAppInstance::isGuiFrozen() const
{
    return _imp->_gui ? _imp->_gui->isGUIFrozen() : false;
}

void
GuiAppInstance::clearViewersLastRenderedTexture()
{
    std::list<ViewerTab*> tabs = _imp->_gui->getViewersList_mt_safe();

    for (std::list<ViewerTab*>::const_iterator it = tabs.begin(); it != tabs.end(); ++it) {
        (*it)->getViewer()->clearLastRenderedTexture();
    }
}

void
GuiAppInstance::redrawAllViewers()
{
    _imp->_gui->redrawAllViewers();
}

void
GuiAppInstance::appendToScriptEditor(const std::string& str)
{
    _imp->_gui->appendToScriptEditor(str);
}

void
GuiAppInstance::printAutoDeclaredVariable(const std::string& str)
{
    if (_imp->_gui) {
        _imp->_gui->printAutoDeclaredVariable(str);
    }
}

void
GuiAppInstance::setLastViewerUsingTimeline(const NodePtr& node)
{
    if (!node) {
        QMutexLocker k(&_imp->lastTimelineViewerMutex);
        _imp->lastTimelineViewer.reset();

        return;
    }
    if ( node->isEffectViewer() ) {
        bool changed = false;
        {
            QMutexLocker k(&_imp->lastTimelineViewerMutex);
            changed = (_imp->lastTimelineViewer != node);
            _imp->lastTimelineViewer = node;
        }
        if (changed) {
            RFV::scheduleReaderRefresh(std::const_pointer_cast<AppInstance>(shared_from_this()));
        }
    }
}

ViewerInstance*
GuiAppInstance::getLastViewerUsingTimeline() const
{
    QMutexLocker k(&_imp->lastTimelineViewerMutex);

    if (!_imp->lastTimelineViewer) {
        return 0;
    }

    return _imp->lastTimelineViewer->isEffectViewer();
}

std::list<NodePtr>
GuiAppInstance::getViewerNodesByRecentActivity() const
{
    std::list<NodePtr> viewers;
    const NodePtr active = getActiveViewerNode();
    if (active) {
        viewers.push_back(active);
    }
    const std::list<ViewerTab*> focused = _imp->_gui ? _imp->_gui->getViewersByRecentFocus() : std::list<ViewerTab*>();
    for (ViewerTab* tab : focused) {
        ViewerInstance* viewer = tab ? tab->getInternalNode() : 0;
        const NodePtr node = viewer ? viewer->getNode() : NodePtr();
        if (node && (std::find(viewers.begin(), viewers.end(), node) == viewers.end())) {
            viewers.push_back(node);
        }
    }

    return viewers;
}

NodePtr
GuiAppInstance::getActiveViewerNode() const
{
    ViewerTab* tab = _imp->_gui ? _imp->_gui->getActiveViewer() : 0;
    ViewerInstance* viewer = tab ? tab->getInternalNode() : 0;
    NodePtr node = viewer ? viewer->getNode() : NodePtr();

    return node ? node : AppInstance::getActiveViewerNode();
}

void
GuiAppInstance::discardLastViewerUsingTimeline()
{
    QMutexLocker k(&_imp->lastTimelineViewerMutex);

    _imp->lastTimelineViewer.reset();
}

void
GuiAppInstance::declareCurrentAppVariable_Python()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    std::string appIDStr = getAppIDString();
    /// define the app variable
    std::stringstream ss;

    ss << appIDStr << " = " << NATRON_GUI_PYTHON_MODULE_NAME << ".natron.getGuiInstance(" << getAppID() << ") \n";
    // The global root follows the global app, which scripts and callbacks rebind; a later window
    // must not take it from the first.
    if (getAppID() == 0) {
        ss << "root = " << appIDStr << "\n";
    }

    std::string script = ss.str();
    std::string err;
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0);
    if (!ok) {
        throw std::runtime_error("GuiAppInstance::declareCurrentAppVariable_Python() failed!");
    }
    _imp->declareAppAndParamsString = script + declareProjectParamsToPython();
}

void
GuiAppInstance::createLoadProjectSplashScreen(const QString& projectFile)
{
    QCoreApplication::processEvents();
    if (_imp->loadProjectSplash) {
        return;
    }
    _imp->loadProjectSplash = new LoadProjectSplashScreen(projectFile);
    _imp->loadProjectSplash->setAttribute(Qt::WA_DeleteOnClose, 0);
}

void
GuiAppInstance::updateProjectLoadStatus(const QString& str)
{
    if (!_imp->loadProjectSplash) {
        return;
    }
    _imp->loadProjectSplash->updateText(str);
}

void
GuiAppInstance::showStatusMessage(const QString& message)
{
    Gui* gui = getGui();

    if (gui && gui->statusBar()) {
        gui->statusBar()->showMessage(message, 5000);
    }
}

void
GuiAppInstance::runTemplateNodeAction(const NodePtr& templateNode,
                                      const std::string& templateKey,
                                      TemplateNodeActionEnum action)
{
    // The buttons call this from the template node's knobChanged(), and Detach deletes that node.
    const NodeWPtr weakNode = templateNode;
    QPointer<Gui> gui(getGui());
    if (!gui) {
        return;
    }
    QTimer::singleShot(0, gui.data(), [gui, weakNode, templateKey, action]() {
        if (!gui || !weakNode.lock()) {
            return;
        }
        switch (action) {
        case eTemplateNodeActionPublish:
            gui->publishTemplate(templateKey);
            break;
        case eTemplateNodeActionUpdateToLatest:
            gui->updateTemplateToLatest(templateKey);
            break;
        case eTemplateNodeActionUpdateFromFile:
            gui->updateTemplateFromFile(templateKey);
            break;
        case eTemplateNodeActionCompareWithBase:
            gui->compareWithTemplateBase(templateKey);
            break;
        case eTemplateNodeActionDetach:
            gui->detachTemplate(templateKey);
            break;
        case eTemplateNodeActionUpdateToTarget:
            gui->updateTemplateToTarget(templateKey);
            break;
        case eTemplateNodeActionAddSelected:
            gui->addSelectionToTemplate(templateKey);
            break;
        case eTemplateNodeActionRemoveSelected:
            gui->removeSelectionFromTemplate(templateKey);
            break;
        }
    });
}

bool
GuiAppInstance::runTemplateEdit(const QString& text,
                                const std::function<bool(TemplateEdit*)>& edit)
{
    Gui* gui = getGui();
    if (!gui) {
        return AppInstance::runTemplateEdit(text, edit);
    }

    return MergeConflictResolve::runTemplateEdit(gui, 0, text, edit);
}

void
GuiAppInstance::closeLoadProjectSplashScreen()
{
    if (_imp->loadProjectSplash) {
        _imp->loadProjectSplash->hide();
        _imp->loadProjectSplash->close();
        _imp->loadProjectSplash->deleteLater();
        _imp->loadProjectSplash = 0;
    }
}

void
GuiAppInstance::renderAllViewers(bool canAbort)
{
    _imp->_gui->renderAllViewers(canAbort);
}

void
GuiAppInstance::refreshAllPreviews()
{
    getProject()->refreshPreviews();
}

void
GuiAppInstance::abortAllViewers()
{
    _imp->_gui->abortAllViewers();
}

void
GuiAppInstance::reloadStylesheet()
{
    if (_imp->_gui) {
        _imp->_gui->reloadStylesheet();
    }
}

void
GuiAppInstance::queueRedrawForAllViewers()
{
    assert( QThread::currentThread() == qApp->thread() );
    ++_imp->overlayRedrawRequests;
}

int
GuiAppInstance::getOverlayRedrawRequestsCount() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->overlayRedrawRequests;
}

void
GuiAppInstance::clearOverlayRedrawRequests()
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->overlayRedrawRequests = 0;
}

void
GuiAppInstance::setNodeGraphSelection(const NodesList& nodes)
{
    NodeGraph* graph = 0;
    NodesGuiList guis;
    for (const NodePtr& node : nodes) {
        NodeGuiPtr gui = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
        if (!gui) {
            continue;
        }
        if (!graph) {
            graph = gui->getDagGui();
        }
        if (gui->getDagGui() == graph) {
            guis.push_back(gui);
        }
    }
    if (graph) {
        graph->setSelection(guis);
    }
}

void
GuiAppInstance::onGroupCreationFinished(const NodePtr& node,
                                        const Serialization::NodeSerializationPtr& serialization, bool autoConnect)
{
    NodeGuiIPtr node_gui_i = node->getNodeGui();
    if (autoConnect && !serialization && node_gui_i) {
        NodeGraph* graph = 0;
        NodeCollectionPtr collection = node->getGroup();
        assert(collection);
        NodeGroup* isGrp = dynamic_cast<NodeGroup*>( collection.get() );
        if (isGrp) {
            NodeGraphI* graph_i = isGrp->getNodeGraph();
            assert(graph_i);
            graph = dynamic_cast<NodeGraph*>(graph_i);
        } else {
            graph = _imp->_gui->getNodeGraph();
        }
        assert(graph);
        if (!graph) {
            throw std::logic_error("");
        }
        NodesGuiList selectedNodes = graph->getSelectedNodes();
        NodeGuiPtr selectedNode;
        if ( !selectedNodes.empty() ) {
            selectedNode = selectedNodes.front();
            if ( dynamic_cast<BackdropGui*>( selectedNode.get() ) ) {
                selectedNode.reset();
            }
        }
        NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node_gui_i);
        graph->moveNodesForIdealPosition(nodeGui, selectedNode, true);
    }
 
    AppInstance::onGroupCreationFinished(node, serialization, autoConnect);

    /*std::list<ViewerInstance* > viewers;
       node->hasViewersConnected(&viewers);
       for (std::list<ViewerInstance* >::iterator it2 = viewers.begin(); it2 != viewers.end(); ++it2) {
        (*it2)->renderCurrentFrame(false);
       }*/
}

void
GuiAppInstance::onNetworkBuilderPopulated(const NodePtr& node,
                                          const Serialization::NodeSerializationPtr& serialization, bool autoConnect)
{
    AppInstance::onNetworkBuilderPopulated(node, serialization, autoConnect);

    // createNodeGui() placed the builder, and auto-connected it under the same rule, before it had
    // any inputs, so only the selected node's connection to them is left.
    NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
    if (!autoConnect || serialization || !nodeGui) {
        return;
    }
    NodeGraph* graph = nodeGui->getDagGui();
    if (!graph) {
        return;
    }
    const NodesGuiList selectedNodes = graph->getSelectedNodes();
    if (selectedNodes.size() != 1) {
        return;
    }
    graph->connectLateInputsToSelection(nodeGui, selectedNodes.front());
}

bool
GuiAppInstance::isDraftRenderEnabled() const
{
    return _imp->_gui ? _imp->_gui->isDraftRenderEnabled() : false;
}

void
GuiAppInstance::setDraftRenderEnabled(bool b)
{
    if (_imp->_gui) {
        _imp->_gui->setDraftRenderEnabled(b);
    }
}

void
GuiAppInstance::setUserIsPainting(const NodePtr& rotopaintNode,
                                  const RotoStrokeItemPtr& stroke,
                                  bool isPainting)
{
    {
        QMutexLocker k(&_imp->rotoDataMutex);
        bool newStroke = stroke != _imp->rotoData.stroke;
        if ( isPainting && ( (rotopaintNode != _imp->rotoData.rotoPaintNode) || newStroke ) ) {
            _imp->rotoData.strokeImage.reset();
        }

        _imp->rotoData.isPainting = isPainting;
        if (isPainting) {
            _imp->rotoData.rotoPaintNode = rotopaintNode;
            _imp->rotoData.stroke = stroke;
        }

        //Reset the index if the stroke is different
        if (newStroke) {
            _imp->rotoData.lastStrokeIndex = -1;
            _imp->rotoData.multiStrokeIndex = 0;
        }

        if (rotopaintNode) {
            _imp->rotoData.turboAlreadyActiveBeforePainting = _imp->_gui->isGUIFrozen();
        }
    }
}

void
GuiAppInstance::getActiveRotoDrawingStroke(NodePtr* node,
                                           RotoStrokeItemPtr* stroke,
                                           bool *isPainting) const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    *node = _imp->rotoData.rotoPaintNode;
    *stroke = _imp->rotoData.stroke;
    *isPainting = _imp->rotoData.isPainting;
}

bool
GuiAppInstance::isRenderStatsActionChecked() const
{
    return _imp->_gui->areRenderStatsEnabled();
}

bool
GuiAppInstance::save(const std::string& filename)
{
    if ( filename.empty() ) {
        ProjectPtr project = getProject();
        // A joined client's file is the host's, which saveProject() asks the host to save.
        if (project->hasProjectBeenSavedByUser() || (getLiveSessionState() == LiveSessionState::eJoined)) {
            return _imp->_gui->saveProject();
        } else {
            return _imp->_gui->saveProjectAs();
        }
    } else {
        return _imp->_gui->saveProjectAs(filename);
    }
}

bool
GuiAppInstance::saveAs(const std::string& filename)
{
    return _imp->_gui->saveProjectAs(filename);
}

AppInstancePtr
GuiAppInstance::loadProject(const std::string& filename)
{
    return _imp->_gui->openProject(filename);
}

///Close the current project but keep the window
bool
GuiAppInstance::resetProject()
{
    return _imp->_gui->abortProject(false, true, true);
}

bool
GuiAppInstance::resetProjectKeepingLayout()
{
    return _imp->_gui->abortProject(false, true, true, true);
}

///Reset + close window, quit if last window
bool
GuiAppInstance::closeProject()
{
    return _imp->_gui->abortProject(true, true, true);
}

///Opens a new window
AppInstancePtr
GuiAppInstance::newProject()
{
    return _imp->_gui->createNewProject();
}

void
GuiAppInstance::handleFileOpenEvent(const std::string &filename)
{
    QString fileCopy( QString::fromUtf8( filename.c_str() ) );

    fileCopy.replace( QLatin1Char('\\'), QLatin1Char('/') );
    const QFileInfo info(fileCopy);
    QString ext = QtCompat::removeFileExtension(fileCopy);
    if ((ext == QString::fromUtf8(NATRON_PROJECT_FILE_EXT)) || (ext == QString::fromUtf8("ntp")) || info.isDir() || (info.fileName() == Project::folderProjectFileName())) {
        // openProject() reports a refused or failed project itself.
        AppInstancePtr app = getGui()->openProject(filename);
        Q_UNUSED(app);
    } else {
        appPTR->handleImageFileOpenRequest(filename);
    }
}

void*
GuiAppInstance::getOfxHostOSHandle() const
{
    if (!_imp->_gui) {
        return (void*)0;
    }
    WId ret = _imp->_gui->winId();

    return (void*)ret;
}

void
GuiAppInstance::updateLastPaintStrokeData(int newAge,
                                          const std::list<std::pair<Point, double> >& points,
                                          const RectD& lastPointsBbox,
                                          int strokeIndex)
{
    {
        QMutexLocker k(&_imp->rotoDataMutex);
        // A new item or a new sub-stroke of it starts its dab spacing at its own first point.
        const bool starting = (_imp->rotoData.lastStrokeIndex == -1) || (strokeIndex != _imp->rotoData.multiStrokeIndex);
        _imp->rotoData.lastStrokePoints = points;
        _imp->rotoData.lastStrokeMovementBbox = lastPointsBbox;
        _imp->rotoData.lastStrokeIndex = newAge;
        _imp->rotoData.distToNextIn = starting ? 0. : _imp->rotoData.distToNextOut;
        _imp->rotoData.multiStrokeIndex = strokeIndex;
    }
}

void
GuiAppInstance::getLastPaintStrokePoints(std::list<std::list<std::pair<Point, double> > >* strokes,
                                         int* strokeIndex) const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    strokes->push_back(_imp->rotoData.lastStrokePoints);
    *strokeIndex = _imp->rotoData.multiStrokeIndex;
}

int
GuiAppInstance::getStrokeLastIndex() const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    return _imp->rotoData.lastStrokeIndex;
}

void
GuiAppInstance::getStrokeAndMultiStrokeIndex(RotoStrokeItemPtr* stroke,
                                             int* strokeIndex) const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    *stroke = _imp->rotoData.stroke;
    *strokeIndex = _imp->rotoData.multiStrokeIndex;
}

void
GuiAppInstance::getRenderStrokeData(RectD* lastStrokeMovementBbox,
                                    std::list<std::pair<Point, double> >* lastStrokeMovementPoints,
                                    double *distNextIn,
                                    ImagePtr* strokeImage) const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    *lastStrokeMovementBbox = _imp->rotoData.lastStrokeMovementBbox;
    *lastStrokeMovementPoints = _imp->rotoData.lastStrokePoints;
    *distNextIn = _imp->rotoData.distToNextIn;
    *strokeImage = _imp->rotoData.strokeImage;
}

void
GuiAppInstance::updateStrokeImage(const ImagePtr& image,
                                  double distNextOut,
                                  bool setDistNextOut)
{
    QMutexLocker k(&_imp->rotoDataMutex);

    _imp->rotoData.strokeImage = image;
    if (setDistNextOut) {
        _imp->rotoData.distToNextOut = distNextOut;
    }
}

RectD
GuiAppInstance::getLastPaintStrokeBbox() const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    return _imp->rotoData.lastStrokeMovementBbox;
}

RectD
GuiAppInstance::getPaintStrokeWholeBbox() const
{
    QMutexLocker k(&_imp->rotoDataMutex);

    if (!_imp->rotoData.stroke) {
        return RectD();
    }

    return _imp->rotoData.stroke->getWholeStrokeRoDWhilePainting();
}

void
GuiAppInstance::removeAllKeyframesIndicators()
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    bool wasEmpty = _imp->timelineKeyframes.empty() && _imp->nodeKeys.empty() && _imp->panelKeys.empty();
    _imp->timelineKeyframes.clear();
    _imp->panelKeys.clear();
    _imp->nodesShownOnTimeline.clear();
    _imp->nodeKeys.clear();
    if (!wasEmpty) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::setNodeShownOnTimeline(const NodePtr& node,
                                       bool shown)
{
    /// runs only in the main thread
    assert(QThread::currentThread() == qApp->thread());

    if (shown) {
        _imp->nodesShownOnTimeline[node.get()] = node;
    } else {
        _imp->nodesShownOnTimeline.erase(node.get());
    }
    invalidateNodeKeyframeIndicators();
}

void
GuiAppInstance::invalidateNodeKeyframeIndicators()
{
    _imp->nodeKeysDirty.store(true);
    if (_imp->nodeKeysRefreshQueued.exchange(true)) {
        return;
    }
    // Not a timer: this can run on a render thread, where a timer of this object cannot be started.
    QMetaObject::invokeMethod(this, [this]() {
        // Cleared before the dirty flag is read, so an invalidation arriving during the rebuild
        // queues another pass rather than being lost.
        _imp->nodeKeysRefreshQueued.store(false);
        _imp->refreshNodeKeysIfDirty();
        if (_imp->nodeKeysChangedSinceSignal) {
            _imp->nodeKeysChangedSinceSignal = false;
            Q_EMIT keyframeIndicatorsChanged();
        } }, Qt::QueuedConnection);
}

void
GuiAppInstance::onPanelForegroundChanged()
{
    assert(QThread::currentThread() == qApp->thread());

    if (_imp->panelForegroundRefreshQueued) {
        return;
    }
    _imp->panelForegroundRefreshQueued = true;
    // Queued, so that the panel layout has settled when the foreground panels are read.
    QMetaObject::invokeMethod(this, [this]() {
        _imp->panelForegroundRefreshQueued = false;
        _imp->nodeKeysDirty.store(true);
        _imp->refreshNodeKeysIfDirty();
        if (_imp->nodeKeysChangedSinceSignal) {
            _imp->nodeKeysChangedSinceSignal = false;
            Q_EMIT keyframeIndicatorsChanged();
        }
        Q_EMIT panelForegroundChanged(); }, Qt::QueuedConnection);
}

void
GuiAppInstance::setPanelKeyframeIndicators(const void* owner,
                                           const std::vector<SequenceTime>& keys)
{
    assert(QThread::currentThread() == qApp->thread());

    std::vector<SequenceTime> sorted(keys);
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

    std::map<const void*, std::vector<SequenceTime>>::iterator it = _imp->panelKeys.find(owner);
    if (it != _imp->panelKeys.end()) {
        if (it->second == sorted) {
            return;
        }
        if (sorted.empty()) {
            _imp->panelKeys.erase(it);
        } else {
            it->second.swap(sorted);
        }
    } else {
        if (sorted.empty()) {
            return;
        }
        _imp->panelKeys.insert(std::make_pair(owner, sorted));
    }
    Q_EMIT keyframeIndicatorsChanged();
}

void
GuiAppInstance::clearPanelKeyframeIndicators(const void* owner)
{
    assert(QThread::currentThread() == qApp->thread());

    if (_imp->panelKeys.erase(owner) > 0) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::setPanelDrivenFrames(const void* owner,
                                     const std::vector<std::pair<double, double>>& spans)
{
    assert(QThread::currentThread() == qApp->thread());

    if (spans.empty()) {
        clearPanelDrivenFrames(owner);

        return;
    }
    std::vector<std::pair<double, double>>& stored = _imp->panelDrivenFrames[owner];
    if (stored == spans) {
        return;
    }
    stored = spans;
    Q_EMIT drivenFramesChanged();
}

void
GuiAppInstance::clearPanelDrivenFrames(const void* owner)
{
    assert(QThread::currentThread() == qApp->thread());

    if (_imp->panelDrivenFrames.erase(owner) > 0) {
        Q_EMIT drivenFramesChanged();
    }
}

std::vector<std::pair<double, double>>
GuiAppInstance::getDrivenFrames() const
{
    std::vector<std::pair<double, double>> spans;
    for (std::map<const void*, std::vector<std::pair<double, double>>>::const_iterator it = _imp->panelDrivenFrames.begin(); it != _imp->panelDrivenFrames.end(); ++it) {
        spans.insert(spans.end(), it->second.begin(), it->second.end());
    }

    return spans;
}

void
GuiAppInstance::addKeyframeIndicator(SequenceTime time)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    _imp->timelineKeyframes.push_back(time);
    Q_EMIT keyframeIndicatorsChanged();
}

void
GuiAppInstance::addMultipleKeyframeIndicatorsAdded(const std::list<SequenceTime> & keys,
                                                   bool emitSignal)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    _imp->timelineKeyframes.insert( _imp->timelineKeyframes.begin(), keys.begin(), keys.end() );
    if (!keys.empty() && emitSignal) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::removeKeyFrameIndicator(SequenceTime time)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    std::list<SequenceTime>::iterator it = std::find(_imp->timelineKeyframes.begin(), _imp->timelineKeyframes.end(), time);
    if ( it != _imp->timelineKeyframes.end() ) {
        _imp->timelineKeyframes.erase(it);
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::removeMultipleKeyframeIndicator(const std::list<SequenceTime> & keys,
                                                bool emitSignal)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    for (std::list<SequenceTime>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        std::list<SequenceTime>::iterator it2 = std::find(_imp->timelineKeyframes.begin(), _imp->timelineKeyframes.end(), *it);
        if ( it2 != _imp->timelineKeyframes.end() ) {
            _imp->timelineKeyframes.erase(it2);
        }
    }
    if (!keys.empty() && emitSignal) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::removeAllUserKeyframesIndicators()
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    bool wasEmpty = _imp->timelineUserKeys.empty();
    _imp->timelineUserKeys.clear();
    if (!wasEmpty) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::addUserKeyframeIndicator(SequenceTime time)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    _imp->timelineUserKeys.push_back(time);
    Q_EMIT keyframeIndicatorsChanged();
}

void
GuiAppInstance::addUserMultipleKeyframeIndicatorsAdded(const std::list<SequenceTime> & keys,
                                                       bool emitSignal)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    _imp->timelineUserKeys.insert( _imp->timelineUserKeys.begin(), keys.begin(), keys.end() );
    if (!keys.empty() && emitSignal) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::removeUserKeyFrameIndicator(SequenceTime time)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    std::list<SequenceTime>::iterator it = std::find(_imp->timelineUserKeys.begin(), _imp->timelineUserKeys.end(), time);
    if ( it != _imp->timelineUserKeys.end() ) {
        _imp->timelineUserKeys.erase(it);
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::removeUserMultipleKeyframeIndicator(const std::list<SequenceTime> & keys,
                                                    bool emitSignal)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    for (std::list<SequenceTime>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        std::list<SequenceTime>::iterator it2 = std::find(_imp->timelineUserKeys.begin(), _imp->timelineUserKeys.end(), *it);
        if ( it2 != _imp->timelineUserKeys.end() ) {
            _imp->timelineUserKeys.erase(it2);
        }
    }
    if (!keys.empty() && emitSignal) {
        Q_EMIT keyframeIndicatorsChanged();
    }
}

void
GuiAppInstance::getUserKeyframes(std::list<SequenceTime>* keys) const
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    *keys = _imp->timelineUserKeys;
}

void
GuiAppInstance::addNodesKeyframesToTimeline(const std::list<Node*> & nodes)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    std::list<Node*>::const_iterator next = nodes.begin();
    if ( next != nodes.end() ) {
        ++next;
    }
    for (std::list<Node*>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->showKeyframesOnTimeline( next == nodes.end() );

        // increment for next iteration
        if ( next != nodes.end() ) {
            ++next;
        }
    } // for()
}

void
GuiAppInstance::addNodeKeyframesToTimeline(Node* node)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    node->showKeyframesOnTimeline(true);
}

void
GuiAppInstance::removeNodesKeyframesFromTimeline(const std::list<Node*> & nodes)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    std::list<Node*>::const_iterator next = nodes.begin();
    if ( next != nodes.end() ) {
        ++next;
    }
    for (std::list<Node*>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->hideKeyframesFromTimeline( next == nodes.end() );

        // increment for next iteration
        if ( next != nodes.end() ) {
            ++next;
        }
    } // for(it)
}

void
GuiAppInstance::removeNodeKeyframesFromTimeline(Node* node)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    node->hideKeyframesFromTimeline(true);
}

void
GuiAppInstance::getKeyframes(std::list<SequenceTime>* keys) const
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    _imp->refreshNodeKeysIfDirty();
    *keys = _imp->timelineKeyframes;
    keys->insert(keys->end(), _imp->nodeKeys.begin(), _imp->nodeKeys.end());
    for (std::map<const void*, std::vector<SequenceTime>>::const_iterator it = _imp->panelKeys.begin(); it != _imp->panelKeys.end(); ++it) {
        keys->insert(keys->end(), it->second.begin(), it->second.end());
    }
}

void
GuiAppInstance::goToPreviousKeyframe()
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    const std::vector<SequenceTime> keys = _imp->sortedKeysWithExtras();
    TimeLinePtr timeline = getProject()->getTimeLine();
    SequenceTime currentFrame = timeline->currentFrame();
    std::vector<SequenceTime>::const_iterator lowerBound = std::lower_bound(keys.begin(), keys.end(), currentFrame);
    if (lowerBound != keys.begin()) {
        --lowerBound;
        timeline->seekFrame(*lowerBound, true, NULL, eTimelineChangeReasonPlaybackSeek);
    }
}

void
GuiAppInstance::goToNextKeyframe()
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    const std::vector<SequenceTime> keys = _imp->sortedKeysWithExtras();
    TimeLinePtr timeline = getProject()->getTimeLine();
    SequenceTime currentFrame = timeline->currentFrame();
    std::vector<SequenceTime>::const_iterator upperBound = std::upper_bound(keys.begin(), keys.end(), currentFrame);
    if (upperBound != keys.end()) {
        timeline->seekFrame(*upperBound, true, NULL, eTimelineChangeReasonPlaybackSeek);
    }
}

void
GuiAppInstance::setKnobDnDData(QDrag* drag,
                               const KnobIPtr& knob,
                               int dimension)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->knobDnd.source = knob;
    _imp->knobDnd.sourceDimension = dimension;
    _imp->knobDnd.drag = drag;
}

void
GuiAppInstance::getKnobDnDData(QDrag** drag,
                               KnobIPtr* knob,
                               int* dimension) const
{
    assert( QThread::currentThread() == qApp->thread() );
    *knob = _imp->knobDnd.source.lock();
    *dimension = _imp->knobDnd.sourceDimension;
    *drag = _imp->knobDnd.drag;
}

void
GuiAppInstance::reloadScriptEditorFonts()
{
    _imp->_gui->getScriptEditor()->reloadFont();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_GuiAppInstance.cpp"
