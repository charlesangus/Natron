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

#include "Gui.h"

#include <cassert>
#include <stdexcept>

#include <QDebug>
#include <QtGlobal> // for Q_OS_*
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QAction>
#include <QCloseEvent>
#include <QKeySequence>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QApplication> // qApp
#include <QDesktopServices>
#include <QMenuBar>
#include <QUrl>

#include "Engine/LiveSession/SessionRemoteEdits.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

#include "Global/StrUtils.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/CurveEditor.h"
#include "Gui/DopeSheetEditor.h"
#include "Gui/EditModeController.h"
#include "Gui/EditModeHoldTracker.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiPrivate.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/Menu.h"
#include "Gui/NodeGraph.h"
#include "Gui/PhotoLibraryPanel.h"
#include "Gui/ProjectGui.h"
#include "Gui/RenderStatsDialog.h"
#include "Gui/ThemedIcon.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

static QIcon
menuIcon(const char* lucideName)
{
    // Menus draw icons at the style's small icon size; the themed icon renders at whatever
    // size is asked for, so this is only its nominal size.
    const int nominalSize = 16;

    return ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/") + QString::fromUtf8(lucideName) + QString::fromUtf8(".svg"), nominalSize);
}

Gui::Gui(const GuiAppInstancePtr& app,
         QWidget* parent)
#ifndef __NATRON_WIN32__
    : QMainWindow(parent)
#else
    : DocumentWindow(parent)
#endif
    , SerializableWindow()
    , _imp( new GuiPrivate(app, this) )

{

    QObject::connect( this, SIGNAL(doDialog(int,QString,QString,bool,StandardButtons,int)), this,
                      SLOT(onDoDialog(int,QString,QString,bool,StandardButtons,int)) );
    QObject::connect( this, SIGNAL(doDialogWithStopAskingCheckbox(int,QString,QString,bool,StandardButtons,int)), this,
                      SLOT(onDoDialogWithStopAskingCheckbox(int,QString,QString,bool,StandardButtons,int)) );
    QObject::connect(app.get(), SIGNAL(pluginsPopulated()), this, SLOT(rebuildNodesToolBox()));
    QObject::connect(appPTR, SIGNAL(nodesMenuRebuilt()), this, SLOT(rebuildNodesToolBox()));
    QObject::connect( qApp, SIGNAL(focusChanged(QWidget*,QWidget*)), this, SLOT(onFocusChanged(QWidget*,QWidget*)) );
    QObject::connect (this, SIGNAL(s_showLogOnMainThread()), this, SLOT(onShowLogOnMainThreadReceived()));

    setAcceptDrops(true);

    setAttribute(Qt::WA_DeleteOnClose, true);

#ifdef Q_OS_DARWIN
     QObject::connect( appPTR, SIGNAL(dockClicked()), this, SLOT(dockClicked()) );
#endif
#ifdef DEBUG
    qDebug() << "Gui::Gui()" << (void*)(this);
#endif
}

Gui::~Gui()
{
#ifdef DEBUG
    qDebug() << "Gui::~Gui()" << (void*)(this);
#endif
    // Commands hold nodes; they must go while the graphs they refer to still exist.
    _imp->undoHistory->clear();
    _imp->_nodeGraphArea->invalidateAllNodesParenting();
    delete _imp->_errorLog;
    delete _imp->_projectGui;
    _imp->_viewerTabs.clear();
}

bool
Gui::isLeftToolBarDisplayedOnMouseHoverOnly() const
{
    return _imp->leftToolBarDisplayedOnHoverOnly;
}

void
Gui::setLeftToolBarDisplayedOnMouseHoverOnly(bool b)
{
    _imp->leftToolBarDisplayedOnHoverOnly = b;
    QPoint p = QCursor::pos();

    if (b) {
        _imp->refreshLeftToolBarVisibility( mapFromGlobal(p) );
    } else {
        _imp->_toolBox->show();
    }
}

void
Gui::refreshLeftToolBarVisibility(const QPoint & globalPos)
{
    _imp->refreshLeftToolBarVisibility( mapFromGlobal(globalPos) );
}

void
Gui::setLeftToolBarVisible(bool visible)
{
    _imp->_toolBox->setVisible(visible);
}

bool
Gui::closeProject()
{
    bool ret = abortProject(true, true, true);

    ///When closing a project we can remove the ViewerCache from memory and put it on disk
    ///since we're not sure it will be used right away
    appPTR->clearPlaybackCache();

    return ret;
}

void
Gui::reloadProject()
{
    ProjectPtr proj = getApp()->getProject();

    if ( !proj->hasProjectBeenSavedByUser() ) {
        Notifications::error(tr("Reload project").toStdString(), tr("This project has not been saved yet").toStdString());

        return;
    }
    QString filename = proj->getProjectFilename();
    QString projectPath = proj->getProjectPath();
    StrUtils::ensureLastPathSeparator(projectPath);

    if (proj->isLoadedFromFolder()) {
        // The bundle named by the project may not exist yet; the folder is what was opened.
        const QString extension = QLatin1Char('.') + QString::fromUtf8(NATRON_PROJECT_FILE_EXT);
        if (filename.endsWith(extension)) {
            filename.chop(extension.size());
        }
    }
    projectPath.append(filename);

    if ( !abortProject(false, true, true) ) {
        return;
    }

    AppInstancePtr appInstance = openProjectInternal(projectPath.toStdString(), false);
    Q_UNUSED(appInstance);
}

void
Gui::setGuiAboutToClose(bool about)
{
    ///don't show dialogs when about to close, otherwise we could enter in a deadlock situation
    {
        QMutexLocker l(&_imp->aboutToCloseMutex);
        _imp->_aboutToClose = about;
    }
}

void
Gui::notifyGuiClosing()
{
    //Invalidates the Gui* pointer on most widgets to avoid attempts to dereference it in most events
    _imp->notifyGuiClosing();
}

bool
Gui::abortProject(bool quitApp,
                  bool warnUserIfSaveNeeded,
                  bool blocking,
                  bool keepLayout)
{
    GuiAppInstancePtr app = getApp();

    // Reached from the event loop of a save waiting on the main thread, closing would destroy
    // the project under that save.
    if (app && app->getProject()->isSavingOnMainThread()) {
        return false;
    }

    // stop viewers before anything else
    std::list<ViewerTab*> viewers = getViewersList();
    for (std::list<ViewerTab*>::iterator it = viewers.begin(); it != viewers.end(); ++it) {
        (*it)->abortRendering(false);
    }

    // A joined client's work is in the host's project, so there is nothing of its own to save.
    const bool joined = app && (app->getLiveSessionState() == AppInstance::LiveSessionState::eJoined);
    if (app && app->getProject()->hasNodes() && warnUserIfSaveNeeded && !joined) {
        int ret = saveWarning();
        if (ret == 0) {
            if ( !saveProject() ) {
                return false;
            }
        } else if (ret == 1) {
            app->getProject()->removeLastAutosave();
        } else if (ret == 2) {
            return false;
        }
    }
    _imp->saveGuiGeometry();

    // Opening a file dialog's preview leaves a removal of its viewer in the history, whose
    // destruction would destroy the viewer, without waiting for its renders, inside an open dialog.
    if (app && !quitApp) {
        app->resetPreviewProvider();
    }
    // Commands hold nodes, so the history goes before the project destroys them.
    _imp->undoHistory->clear();
    if (quitApp) {
        if (app) {
            app->quit();
        }
    } else {
        {
            // we do not need this list anymore, avoid using it
            QMutexLocker k(&_imp->openedPanelsMutex);
            _imp->openedPanels.clear();
        }

        setGuiAboutToClose(true);
        if (app) {
            if (app->getLiveSessionState() != AppInstance::LiveSessionState::eNone) {
                FlagSetter leaving(true, &_imp->leavingLiveSession);
                app->leaveLiveSession(tr("The project was closed, which ended your part in the live session."));
            }
            if (!blocking) {
                app->getProject()->reset(false /*aboutToQuit*/, false /*blocking*/);
            } else {
                app->getProject()->closeProject_blocking(false);
            }
        }
        centerAllNodeGraphsWithTimer();
        if (!keepLayout) {
            restoreDefaultLayoutUnlessKept();
        }
        setGuiAboutToClose(false);
    }

    return true;
}

void
Gui::toggleFullScreen()
{
    QWidget* activeWin = qApp->activeWindow();

    if (!activeWin) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        activateWindow();
#else
        qApp->setActiveWindow(this);
#endif
        activeWin = this;
    }

    if ( activeWin->isFullScreen() ) {
        activeWin->showNormal();
    } else {
        activeWin->showFullScreen();
    }
}

void
Gui::closeEvent(QCloseEvent* e)
{
    assert(e);
    GuiAppInstancePtr app = getApp();
    if ( app && app->isClosing() ) {
        e->ignore();
    } else if (app && app->getProject()->isSavingOnMainThread()) {
        // The window manager asked while a save waits on the main thread; closing now would
        // destroy the project under it, and dropping the request would leave the user's close
        // unanswered.
        e->ignore();
        if (!_imp->closeAfterSave) {
            _imp->closeAfterSave = true;
            QObject::connect(app->getProject().get(), &Project::mainThreadSavesEnded, this, [this]() {
                _imp->closeAfterSave = false;
                close(); }, Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
        }
    } else {
        if ( !abortProject(true, true, true) ) {
            e->ignore();

            return;
        }
        e->accept();
    }
}

NodeGuiPtr
Gui::createNodeGUI(NodePtr node,
                   const CreateNodeArgs& args)
{
    assert(_imp->_nodeGraphArea);

    NodeCollectionPtr group = node->getGroup();
    NodeGraph* graph;
    if (group) {
        NodeGraphI* graph_i = group->getNodeGraph();
        assert(graph_i);
        graph = dynamic_cast<NodeGraph*>(graph_i);
        assert(graph);
    } else {
        graph = _imp->_nodeGraphArea;
    }
    if (!graph) {
        throw std::logic_error("");
    }
    NodeGuiPtr nodeGui = graph->createNodeGUI(node, args);
    QObject::connect(node.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onNodeNameChanged(QString)));
    assert(nodeGui);
    if (_imp->_curveEditor) {
        _imp->_curveEditor->addCurveNetwork(nodeGui);
    }

    return nodeGui;
}

void
Gui::addNodeGuiToCurveEditor(const NodeGuiPtr &node)
{
    _imp->_curveEditor->addNode(node);
}

void
Gui::removeNodeGuiFromCurveEditor(const NodeGuiPtr& node)
{
    _imp->_curveEditor->removeNode( node.get() );
}

void
Gui::addNodeGuiToDopeSheetEditor(const NodeGuiPtr &node)
{
    _imp->_dopeSheetEditor->addNode(node);
}

void
Gui::removeNodeGuiFromDopeSheetEditor(const NodeGuiPtr &node)
{
    _imp->_dopeSheetEditor->removeNode( node.get() );
}

void
Gui::createViewerGui(NodePtr viewer)
{
    // A builder's Viewer gets a pane only once its graph opens (see scheduleGraphViewerTabSync()),
    // so making builders opens no tabs.
    const bool inBuilderGraph = dynamic_cast<NetworkBuilder*>(viewer->getGroup().get()) != 0;
    TabWidget* where = 0;

    if (!inBuilderGraph) {
        where = _imp->_nextViewerTabPlace;
        if (!where) {
            where = getAnchor();
        } else {
            _imp->_nextViewerTabPlace = NULL; // < resetting next viewer anchor to default
        }
        assert(where);
    }

    ViewerInstance* v = viewer->isEffectViewer();
    assert(v);

    const bool remoteEdit = LiveSession::RemoteApply::isApplying();
    ViewerTab* tab = addNewViewerTab(v, where, !remoteEdit);
    if (inBuilderGraph) {
        watchGraphViewerTab(tab);
    }
    NodeGraph* graph = 0;
    NodeCollectionPtr collection = viewer->getGroup();
    if (!collection) {
        return;
    }
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( collection.get() );
    if (isGrp) {
        NodeGraphI* graph_i = isGrp->getNodeGraph();
        assert(graph_i);
        graph = dynamic_cast<NodeGraph*>(graph_i);
    } else {
        graph = getNodeGraph();
    }
    assert(graph);
    if (!graph) {
        throw std::logic_error("");
    }
    if (!remoteEdit) {
        graph->setLastSelectedViewer(tab);
    }
}

const NodesGuiList &
Gui::getSelectedNodes() const
{
    assert(_imp->_nodeGraphArea);

    return _imp->_nodeGraphArea->getSelectedNodes();
}

void
Gui::createGui()
{
    setupUi();

    ///post a fake event so the qt handlers are called and the proper widget receives the focus
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    QPointF pos(QCursor::pos());
    QMouseEvent e(QEvent::MouseMove, mapFromGlobal(pos), pos, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#else
    QMouseEvent e(QEvent::MouseMove, QCursor::pos(), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#endif
    qApp->sendEvent(this, &e);
}

bool
Gui::eventFilter(QObject *target,
                 QEvent* e)
{
    if (_imp->_aboutToClose) {
        return true;
    }
    if ( dynamic_cast<QInputEvent*>(e) ) {
        /*Make top level instance this instance since it receives all
           user inputs.*/
        GuiAppInstancePtr app = getApp();
        if (app) {
            appPTR->setAsTopLevelInstance( app->getAppID() );
        }
    }

    return QMainWindow::eventFilter(target, e);
}

void
Gui::createMenuActions()
{
    _imp->menubar = new QMenuBar(this);
    setMenuBar(_imp->menubar);

    _imp->menuFile = new Menu(tr("File"), _imp->menubar);
    _imp->menuRecentFiles = new Menu(tr("Open Recent"), _imp->menuFile);
    _imp->menuEdit = new Menu(tr("Edit"), _imp->menubar);
    _imp->menuLayout = new Menu(tr("Layout"), _imp->menubar);
    _imp->menuDisplay = new Menu(tr("Display"), _imp->menubar);
    _imp->menuRender = new Menu(tr("Render"), _imp->menubar);
    _imp->viewersMenu = new Menu(tr("Viewer(s)"), _imp->menuDisplay);
    _imp->viewerInputsMenu = new Menu(tr("Connect to A Side"), _imp->viewersMenu);
    _imp->viewerInputsBMenu = new Menu(tr("Connect to B Side"), _imp->viewersMenu);
    _imp->viewersViewMenu = new Menu(tr("View"), _imp->viewersMenu);
    _imp->cacheMenu = new Menu(tr("Cache"), _imp->menubar);
    _imp->menuHelp = new Menu(tr("Help"), _imp->menubar);


    _imp->actionNew_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionNewProject, kShortcutDescActionNewProject, this);
    _imp->actionNew_project->setIcon(menuIcon("file-plus"));
    QObject::connect( _imp->actionNew_project, SIGNAL(triggered()), this, SLOT(newProject()) );

    _imp->actionOpen_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionOpenProject, kShortcutDescActionOpenProject, this);
    _imp->actionOpen_project->setIcon(menuIcon("folder-open"));
    QObject::connect( _imp->actionOpen_project, SIGNAL(triggered()), this, SLOT(openProject()) );

    _imp->actionClose_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionCloseProject, kShortcutDescActionCloseProject, this);
    _imp->actionClose_project->setIcon(menuIcon("file-x"));
    QObject::connect( _imp->actionClose_project, SIGNAL(triggered()), this, SLOT(closeProject()) );

    _imp->actionReload_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionReloadProject, kShortcutDescActionReloadProject, this);
    _imp->actionReload_project->setIcon(menuIcon("refresh-cw"));
    QObject::connect( _imp->actionReload_project, SIGNAL(triggered()), this, SLOT(reloadProject()) );

    _imp->actionSave_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionSaveProject, kShortcutDescActionSaveProject, this);
    _imp->actionSave_project->setIcon(menuIcon("save"));
    QObject::connect( _imp->actionSave_project, SIGNAL(triggered()), this, SLOT(saveProject()) );

    _imp->actionSaveAs_project = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionSaveAsProject, kShortcutDescActionSaveAsProject, this);
    _imp->actionSaveAs_project->setIcon(menuIcon("save-all"));
    QObject::connect( _imp->actionSaveAs_project, SIGNAL(triggered()), this, SLOT(saveProjectAs()) );

    _imp->actionExportAsGroup = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionExportProject, kShortcutDescActionExportProject, this);
    _imp->actionExportAsGroup->setIcon(menuIcon("package"));
    QObject::connect( _imp->actionExportAsGroup, SIGNAL(triggered()), this, SLOT(exportProjectAsGroup()) );

    _imp->actionSaveAndIncrementVersion = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionSaveAndIncrVersion, kShortcutDescActionSaveAndIncrVersion, this);
    QObject::connect( _imp->actionSaveAndIncrementVersion, SIGNAL(triggered()), this, SLOT(saveAndIncrVersion()) );

    _imp->actionVersionUpTake = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionVersionUpTake, kShortcutDescActionVersionUpTake, this);
    _imp->actionVersionUpTake->setVisible(false);
    _imp->actionVersionUpTake->setEnabled(false);
    QObject::connect(_imp->actionVersionUpTake, SIGNAL(triggered()), this, SLOT(versionUpTake()));

    _imp->actionSaveAsTake = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionSaveAsTake, kShortcutDescActionSaveAsTake, this);
    _imp->actionSaveAsTake->setVisible(false);
    _imp->actionSaveAsTake->setEnabled(false);
    QObject::connect(_imp->actionSaveAsTake, SIGNAL(triggered()), this, SLOT(saveAsTake()));

    _imp->actionHostLiveSession = new QAction(tr("Host Live Session..."), this);
    _imp->actionHostLiveSession->setObjectName(QString::fromUtf8("actionHostLiveSession"));
    QObject::connect(_imp->actionHostLiveSession, SIGNAL(triggered()), this, SLOT(hostLiveSession()));
    _imp->actionJoinLiveSession = new QAction(tr("Join Live Session..."), this);
    _imp->actionJoinLiveSession->setObjectName(QString::fromUtf8("actionJoinLiveSession"));
    QObject::connect(_imp->actionJoinLiveSession, SIGNAL(triggered()), this, SLOT(joinLiveSession()));
    _imp->actionLeaveLiveSession = new QAction(tr("Leave Session"), this);
    _imp->actionLeaveLiveSession->setObjectName(QString::fromUtf8("actionLeaveLiveSession"));
    _imp->actionLeaveLiveSession->setEnabled(false);
    QObject::connect(_imp->actionLeaveLiveSession, SIGNAL(triggered()), this, SLOT(leaveLiveSession()));

    // Window shortcuts on this Gui's own windows, like the color trackball action below: with two
    // projects open, two application shortcuts on Ctrl+Z would be ambiguous and neither would
    // fire. registerFloatingWindow() adds them to each floating pane so it undoes its own project.
    // Text fields still consume Ctrl+Z through ShortcutOverride.
    _imp->actionUndo = new QAction(tr("Undo"), this);
    _imp->actionUndo->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Z));
    _imp->actionUndo->setShortcutContext(Qt::WindowShortcut);
    _imp->actionUndo->setEnabled(false);
    QObject::connect(_imp->actionUndo, &QAction::triggered, _imp->undoHistory, [this]() { _imp->undoHistory->undo(); });

    _imp->actionRedo = new QAction(tr("Redo"), this);
    _imp->actionRedo->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z));
    _imp->actionRedo->setShortcutContext(Qt::WindowShortcut);
    _imp->actionRedo->setEnabled(false);
    QObject::connect(_imp->actionRedo, &QAction::triggered, _imp->undoHistory, [this]() { _imp->undoHistory->redo(); });
    addAction(_imp->actionUndo);
    addAction(_imp->actionRedo);

    QObject::connect(_imp->undoHistory, &UndoHistory::changed, this, &Gui::onUndoHistoryChanged);

    _imp->actionPreferences = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionPreferences, kShortcutDescActionPreferences, this);
    _imp->actionPreferences->setMenuRole(QAction::PreferencesRole);
    QObject::connect( _imp->actionPreferences, SIGNAL(triggered()), this, SLOT(showSettings()) );

    _imp->actionExit = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionQuit, kShortcutDescActionQuit, this);
    _imp->actionExit->setMenuRole(QAction::QuitRole);
    _imp->actionExit->setIcon(menuIcon("log-out"));
    QObject::connect( _imp->actionExit, SIGNAL(triggered()), appPTR, SLOT(exitAppWithSaveWarning()) );

    _imp->actionProject_settings = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionProjectSettings, kShortcutDescActionProjectSettings, this);
    _imp->actionProject_settings->setIcon(menuIcon("file-cog"));
    QObject::connect( _imp->actionProject_settings, SIGNAL(triggered()), this, SLOT(setVisibleProjectSettingsPanel()) );

    _imp->actionShowErrorLog = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionShowErrorLog, kShortcutDescActionShowErrorLog, this);
    QObject::connect( _imp->actionShowErrorLog, SIGNAL(triggered()), this, SLOT(showErrorLog()) );

    _imp->actionNewViewer = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionNewViewer, kShortcutDescActionNewViewer, this);
    QObject::connect( _imp->actionNewViewer, SIGNAL(triggered()), this, SLOT(createNewViewer()) );


#ifdef __NATRON_WIN32__
    _imp->actionShowWindowsConsole = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionShowWindowsConsole, kShortcutDescActionShowWindowsConsole, this);
    _imp->actionShowWindowsConsole->setShortcutContext(Qt::ApplicationShortcut);
    QObject::connect( _imp->actionShowWindowsConsole, SIGNAL(triggered()), this, SLOT(onShowApplicationConsoleActionTriggered()) );
#endif

    _imp->actionFullScreen = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionFullscreen, kShortcutDescActionFullscreen, this);
    _imp->actionFullScreen->setIcon(menuIcon("fullscreen"));
    _imp->actionFullScreen->setShortcutContext(Qt::ApplicationShortcut);
    QObject::connect( _imp->actionFullScreen, SIGNAL(triggered()), this, SLOT(toggleFullScreen()) );

    _imp->actionClearDiskCache = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionClearDiskCache, kShortcutDescActionClearDiskCache, this);
    QObject::connect( _imp->actionClearDiskCache, SIGNAL(triggered()), appPTR, SLOT(clearDiskCache()) );

    _imp->actionClearPlayBackCache = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionClearPlaybackCache, kShortcutDescActionClearPlaybackCache, this);
    QObject::connect( _imp->actionClearPlayBackCache, SIGNAL(triggered()), appPTR, SLOT(clearPlaybackCache()) );

    _imp->actionClearNodeCache = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionClearNodeCache, kShortcutDescActionClearNodeCache, this);
    QObject::connect( _imp->actionClearNodeCache, SIGNAL(triggered()), appPTR, SLOT(clearNodeCache()) );
    GuiAppInstancePtr app = getApp();
    if (app) {
        QObject::connect( _imp->actionClearNodeCache, SIGNAL(triggered()), app.get(), SLOT(clearOpenFXPluginsCaches()) );
    }

    _imp->actionClearPluginsLoadingCache = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionClearPluginsLoadCache, kShortcutDescActionClearPluginsLoadCache, this);
    QObject::connect( _imp->actionClearPluginsLoadingCache, SIGNAL(triggered()), appPTR, SLOT(clearPluginsLoadedCache()) );

    _imp->actionClearAllCaches = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionClearAllCaches, kShortcutDescActionClearAllCaches, this);
    QObject::connect( _imp->actionClearAllCaches, SIGNAL(triggered()), appPTR, SLOT(clearAllCaches()) );

    _imp->actionFreeGpuMemory = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionFreeGpuMemory, kShortcutDescActionFreeGpuMemory, this);
    QObject::connect(_imp->actionFreeGpuMemory, SIGNAL(triggered()), appPTR, SLOT(freeGpuMemory()));

    _imp->actionShowAboutWindow = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionShowAbout, kShortcutDescActionShowAbout, this);
    _imp->actionShowAboutWindow->setMenuRole(QAction::AboutRole);
    QObject::connect( _imp->actionShowAboutWindow, SIGNAL(triggered()), this, SLOT(showAbout()) );

    _imp->renderAllWriters = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionRenderAll, kShortcutDescActionRenderAll, this);
    QObject::connect( _imp->renderAllWriters, SIGNAL(triggered()), this, SLOT(renderAllWriters()) );

    _imp->renderSelectedNode = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionRenderSelected, kShortcutDescActionRenderSelected, this);
    QObject::connect( _imp->renderSelectedNode, SIGNAL(triggered()), this, SLOT(renderSelectedNode()) );

    _imp->enableRenderStats = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionEnableRenderStats, kShortcutDescActionEnableRenderStats, this);
    _imp->enableRenderStats->setCheckable(true);
    _imp->enableRenderStats->setChecked(false);
    QObject::connect( _imp->enableRenderStats, SIGNAL(triggered()), this, SLOT(onEnableRenderStatsActionTriggered()) );

    _imp->actionToggleInteractive = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionToggleInteractive, kShortcutDescActionToggleInteractive, this);
    _imp->actionToggleInteractive->setCheckable(true);
    _imp->actionToggleInteractive->setChecked(!appPTR->getCurrentSettings()->getRenderOnEditingFinishedOnly());
    QObject::connect(_imp->actionToggleInteractive, SIGNAL(triggered()), this, SLOT(onToggleInteractiveActionTriggered()));
    QObject::connect(appPTR->getCurrentSettings().get(), SIGNAL(settingChanged(KnobI*)), this, SLOT(syncInteractiveActionWithSettings()));

    for (int c = 0; c < NATRON_MAX_RECENT_FILES; ++c) {
        _imp->actionsOpenRecentFile[c] = new QAction(this);
        _imp->actionsOpenRecentFile[c]->setVisible(false);
        connect( _imp->actionsOpenRecentFile[c], SIGNAL(triggered()), this, SLOT(openRecentFile()) );
    }

    const char* descs[NATRON_CONNECT_INPUT_NB] = {
        kShortcutDescActionConnectViewerToInput1,
        kShortcutDescActionConnectViewerToInput2,
        kShortcutDescActionConnectViewerToInput3,
        kShortcutDescActionConnectViewerToInput4,
        kShortcutDescActionConnectViewerToInput5,
        kShortcutDescActionConnectViewerToInput6,
        kShortcutDescActionConnectViewerToInput7,
        kShortcutDescActionConnectViewerToInput8,
        kShortcutDescActionConnectViewerToInput9,
        kShortcutDescActionConnectViewerToInput10,
        kShortcutDescActionConnectViewerBToInput1,
        kShortcutDescActionConnectViewerBToInput2,
        kShortcutDescActionConnectViewerBToInput3,
        kShortcutDescActionConnectViewerBToInput4,
        kShortcutDescActionConnectViewerBToInput5,
        kShortcutDescActionConnectViewerBToInput6,
        kShortcutDescActionConnectViewerBToInput7,
        kShortcutDescActionConnectViewerBToInput8,
        kShortcutDescActionConnectViewerBToInput9,
        kShortcutDescActionConnectViewerBToInput10
    };
    const char* ids[NATRON_CONNECT_INPUT_NB] = {
        kShortcutIDActionConnectViewerToInput1,
        kShortcutIDActionConnectViewerToInput2,
        kShortcutIDActionConnectViewerToInput3,
        kShortcutIDActionConnectViewerToInput4,
        kShortcutIDActionConnectViewerToInput5,
        kShortcutIDActionConnectViewerToInput6,
        kShortcutIDActionConnectViewerToInput7,
        kShortcutIDActionConnectViewerToInput8,
        kShortcutIDActionConnectViewerToInput9,
        kShortcutIDActionConnectViewerToInput10,
        kShortcutIDActionConnectViewerBToInput1,
        kShortcutIDActionConnectViewerBToInput2,
        kShortcutIDActionConnectViewerBToInput3,
        kShortcutIDActionConnectViewerBToInput4,
        kShortcutIDActionConnectViewerBToInput5,
        kShortcutIDActionConnectViewerBToInput6,
        kShortcutIDActionConnectViewerBToInput7,
        kShortcutIDActionConnectViewerBToInput8,
        kShortcutIDActionConnectViewerBToInput9,
        kShortcutIDActionConnectViewerBToInput10
    };


    for (int i = 0; i < NATRON_CONNECT_INPUT_NB; ++i) {
        _imp->actionConnectInput[i] = new ActionWithShortcut(kShortcutGroupGlobal, ids[i], descs[i], this);
        _imp->actionConnectInput[i]->setData( i % (NATRON_CONNECT_INPUT_NB / 2) );
        _imp->actionConnectInput[i]->setShortcutContext(Qt::WidgetShortcut);
        if (i < NATRON_CONNECT_INPUT_NB / 2) {
            QObject::connect( _imp->actionConnectInput[i], SIGNAL(triggered()), this, SLOT(connectAInput()) );
        } else {
            QObject::connect( _imp->actionConnectInput[i], SIGNAL(triggered()), this, SLOT(connectBInput()) );
        }
    }

    _imp->actionImportLayout = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionImportLayout, kShortcutDescActionImportLayout, this);
    QObject::connect( _imp->actionImportLayout, SIGNAL(triggered()), this, SLOT(importLayout()) );

    _imp->actionExportLayout = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionExportLayout, kShortcutDescActionExportLayout, this);
    QObject::connect( _imp->actionExportLayout, SIGNAL(triggered()), this, SLOT(exportLayout()) );

    _imp->actionRestoreDefaultLayout = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionDefaultLayout, kShortcutDescActionDefaultLayout, this);
    QObject::connect( _imp->actionRestoreDefaultLayout, SIGNAL(triggered()), this, SLOT(restoreDefaultLayout()) );

    _imp->actionPrevTab = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionPrevTab, kShortcutDescActionPrevTab, this);
    QObject::connect( _imp->actionPrevTab, SIGNAL(triggered()), this, SLOT(onPrevTabTriggered()) );
    _imp->actionNextTab = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionNextTab, kShortcutDescActionNextTab, this);
    QObject::connect( _imp->actionNextTab, SIGNAL(triggered()), this, SLOT(onNextTabTriggered()) );
    _imp->actionCloseTab = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionCloseTab, kShortcutDescActionCloseTab, this);
    QObject::connect( _imp->actionCloseTab, SIGNAL(triggered()), this, SLOT(onCloseTabTriggered()) );

    // A window shortcut on this Gui's own windows (the main window here, each floating window
    // as registerFloatingWindow() adds it), not an application one: every open project has its
    // own Gui and action, and two application shortcuts on one key are ambiguous, so neither
    // would fire. The action has no menu home; the per-row target button shows it in the UI.
    _imp->actionEditMode = new ActionWithShortcut(kShortcutGroupGlobal, kShortcutIDActionEditMode, kShortcutDescActionEditMode, this);
    _imp->actionEditMode->setShortcutContext(Qt::WindowShortcut);
    // Held, the shortcut opens the pie; repeats would read as fresh taps.
    _imp->actionEditMode->setAutoRepeat(false);
    QObject::connect(_imp->actionEditMode, SIGNAL(triggered()), this, SLOT(onEditModeActionTriggered()));
    addAction(_imp->actionEditMode);
    // Every binding the user gave the action both engages the mode and, let through the mode's
    // own app-wide filter, exits it. QAction::changed() keeps this current across a rebind.
    {
        ActionWithShortcut* action = _imp->actionEditMode;
        EditModeController* mode = EditModeController::instanceFor(this);
        auto syncBindings = [action, mode]() {
            QList<QKeySequence> bindings;
            const std::list<QKeySequence> bound = appPTR->getKeySequenceForAction(QString::fromUtf8(kShortcutGroupGlobal), QString::fromUtf8(kShortcutIDActionEditMode));

            for (std::list<QKeySequence>::const_iterator it = bound.begin(); it != bound.end(); ++it) {
                if (!it->isEmpty()) {
                    bindings << *it;
                }
            }
            if (bindings.isEmpty()) {
                bindings = action->shortcuts();
            }
            if (action->shortcuts() != bindings) {
                action->setShortcuts(bindings);
            }
            mode->setPassThroughShortcuts(bindings);
        };
        QObject::connect(action, &QAction::changed, action, syncBindings);
        syncBindings();

        EditModeHoldTracker* tracker = mode->getHoldTracker();

        QObject::connect(tracker, &EditModeHoldTracker::tapped, this, [this](const QPoint& origin) {
            toggleEditModeAt(origin);
        });
        QObject::connect(tracker, &EditModeHoldTracker::held, mode, [mode](const QPoint& origin, const QPoint& pointer) {
            mode->openPie(origin, pointer);
        });
        QObject::connect(tracker, &EditModeHoldTracker::released, this, [this, mode](const QPoint& origin) {
            if (mode->releasePie() == EditModeController::ePieReleaseCentre) {
                engageEditModeAt(origin);
            }
        });
        QObject::connect(tracker, &EditModeHoldTracker::cancelled, mode, [mode]() {
            mode->cancelPie();
        });
    }

    _imp->menubar->addAction( _imp->menuFile->menuAction() );
    _imp->menubar->addAction( _imp->menuEdit->menuAction() );
    _imp->menubar->addAction( _imp->menuLayout->menuAction() );
    _imp->menubar->addAction( _imp->menuDisplay->menuAction() );
    _imp->menubar->addAction( _imp->menuRender->menuAction() );
    _imp->menubar->addAction( _imp->cacheMenu->menuAction() );
    _imp->menubar->addAction( _imp->menuHelp->menuAction() );

#ifdef __APPLE__
    _imp->menuFile->addAction(_imp->actionShowAboutWindow);
#endif

    _imp->menuFile->addAction(_imp->actionNew_project);
    _imp->menuFile->addAction(_imp->actionOpen_project);
    _imp->menuFile->addAction( _imp->menuRecentFiles->menuAction() );
    updateRecentFileActions();
    for (int c = 0; c < NATRON_MAX_RECENT_FILES; ++c) {
        _imp->menuRecentFiles->addAction(_imp->actionsOpenRecentFile[c]);
    }

    _imp->menuFile->addAction(_imp->actionReload_project);
    _imp->menuFile->addSeparator();
    _imp->menuFile->addAction(_imp->actionClose_project);
    _imp->menuFile->addAction(_imp->actionSave_project);
    _imp->menuFile->addAction(_imp->actionSaveAs_project);
    _imp->menuFile->addAction(_imp->actionSaveAndIncrementVersion);
    _imp->menuFile->addAction(_imp->actionVersionUpTake);
    _imp->menuFile->addAction(_imp->actionSaveAsTake);
    _imp->menuFile->addAction(_imp->actionExportAsGroup);
    _imp->menuFile->addSeparator();
    {
        QAction* importTemplateAction = new QAction(tr("Import Template..."), this);
        importTemplateAction->setObjectName(QString::fromUtf8("actionImportTemplate"));
        QObject::connect(importTemplateAction, SIGNAL(triggered()), this, SLOT(importTemplate()));

        QAction* defineTemplateAction = new QAction(tr("Define Template"), this);
        defineTemplateAction->setObjectName(QString::fromUtf8("actionDefineTemplate"));
        QObject::connect(defineTemplateAction, SIGNAL(triggered()), this, SLOT(defineTemplate()));
        _imp->menuFile->addAction(defineTemplateAction);
        _imp->menuFile->addAction(importTemplateAction);

        _imp->menuUpdateFromTemplate = new Menu(tr("Update Template to Latest"), _imp->menuFile);
        _imp->menuUpdateFromTemplate->setObjectName(QString::fromUtf8("menuUpdateFromTemplate"));
        QObject::connect(_imp->menuUpdateFromTemplate, SIGNAL(aboutToShow()), this, SLOT(onUpdateFromTemplateMenuAboutToShow()));
        _imp->menuFile->addAction(_imp->menuUpdateFromTemplate->menuAction());
        onUpdateFromTemplateMenuAboutToShow();

        QAction* compareAction = new QAction(tr("Compare with File..."), this);
        compareAction->setObjectName(QString::fromUtf8("actionCompareWithFile"));
        QObject::connect(compareAction, SIGNAL(triggered()), this, SLOT(compareWithFile()));
        _imp->menuFile->addAction(compareAction);
    }
    _imp->menuFile->addAction(_imp->actionHostLiveSession);
    _imp->menuFile->addAction(_imp->actionJoinLiveSession);
    _imp->menuFile->addAction(_imp->actionLeaveLiveSession);
    _imp->menuFile->addSeparator();
    _imp->menuFile->addAction(_imp->actionExit);

    _imp->menuEdit->addAction(_imp->actionUndo);
    _imp->menuEdit->addAction(_imp->actionRedo);
    _imp->menuEdit->addSeparator();
    {
        _imp->menuEdit->setToolTipsVisible(true);
        QAction* makeINode = new QAction(tr("Make I-Node"), _imp->menuEdit);
        QAction* makeBaseNode = new QAction(tr("Make Base Node"), _imp->menuEdit);
        _imp->menuEdit->addAction(makeINode);
        _imp->menuEdit->addAction(makeBaseNode);
        _imp->menuEdit->addSeparator();
        QObject::connect(_imp->menuEdit, &QMenu::aboutToShow, this, [this, makeINode, makeBaseNode]() {
            NodeGraph* graph = getLastSelectedGraph() ? getLastSelectedGraph() : getNodeGraph();
            QString reason = tr("No node graph is selected.");
            makeINode->setEnabled(graph && graph->canMakeINodeFromSelection(&reason));
            makeINode->setToolTip(makeINode->isEnabled()
                                      ? tr("Replace the node by its I-variant, or wrap the selection in a Map Blend loop.")
                                      : reason);
            reason = tr("No node graph is selected.");
            makeBaseNode->setEnabled(graph && graph->canMakeBaseNodeFromSelection(&reason));
            makeBaseNode->setToolTip(makeBaseNode->isEnabled() ? tr("Replace the I-node by its base node.") : reason);
        });
        QObject::connect(makeINode, &QAction::triggered, this, [this]() {
            NodeGraph* graph = getLastSelectedGraph() ? getLastSelectedGraph() : getNodeGraph();
            if (graph) {
                graph->makeINodeFromSelection();
            }
        });
        QObject::connect(makeBaseNode, &QAction::triggered, this, [this]() {
            NodeGraph* graph = getLastSelectedGraph() ? getLastSelectedGraph() : getNodeGraph();
            if (graph) {
                graph->makeBaseNodeFromSelection();
            }
        });
    }
    _imp->menuEdit->addAction(_imp->actionPreferences);
    QAction* outputRecipes = new QAction(tr("Output Recipes..."), this);
    outputRecipes->setObjectName(QString::fromLatin1("actionOutputRecipes"));
    QObject::connect(outputRecipes, &QAction::triggered, this, &Gui::showOutputRecipes);
    _imp->menuEdit->addAction(outputRecipes);

    _imp->menuLayout->addAction(_imp->actionImportLayout);
    _imp->menuLayout->addAction(_imp->actionExportLayout);
    _imp->menuLayout->addAction(_imp->actionRestoreDefaultLayout);
    _imp->menuLayout->addAction(_imp->actionPrevTab);
    _imp->menuLayout->addAction(_imp->actionNextTab);
    _imp->menuLayout->addAction(_imp->actionCloseTab);

    _imp->menuDisplay->addAction(_imp->actionNewViewer);
    _imp->menuDisplay->addAction( _imp->viewersMenu->menuAction() );
    _imp->viewersMenu->addAction( _imp->viewerInputsMenu->menuAction() );
    _imp->viewersMenu->addAction( _imp->viewerInputsBMenu->menuAction() );
    _imp->viewersMenu->addAction( _imp->viewersViewMenu->menuAction() );
    for (int i = 0; i < NATRON_CONNECT_INPUT_NB; ++i) {
        if ( i < (NATRON_CONNECT_INPUT_NB / 2) ) {
            _imp->viewerInputsMenu->addAction(_imp->actionConnectInput[i]);
        } else {
            _imp->viewerInputsBMenu->addAction(_imp->actionConnectInput[i]);
        }
    }

    _imp->menuDisplay->addAction(_imp->actionProject_settings);
    _imp->menuDisplay->addAction(_imp->actionShowErrorLog);
    QAction* actionShowMessages = new QAction(tr("Messages"), _imp->menuDisplay);
    actionShowMessages->setObjectName(QString::fromUtf8("actionShowMessages"));
    QObject::connect(actionShowMessages, &QAction::triggered, this, [this]() {
        showMessagesPanel();
    });
    _imp->menuDisplay->addAction(actionShowMessages);
#ifdef __NATRON_WIN32__
    _imp->menuDisplay->addAction(_imp->actionShowWindowsConsole);
#endif

    _imp->menuDisplay->addSeparator();
    _imp->menuDisplay->addAction(_imp->actionFullScreen);

    _imp->menuRender->addAction(_imp->renderAllWriters);
    _imp->menuRender->addAction(_imp->renderSelectedNode);
    _imp->menuRender->addAction(_imp->enableRenderStats);
    _imp->menuRender->addAction(_imp->actionToggleInteractive);

    _imp->cacheMenu->addAction(_imp->actionClearDiskCache);
    _imp->cacheMenu->addAction(_imp->actionClearPlayBackCache);
    _imp->cacheMenu->addAction(_imp->actionClearNodeCache);
    _imp->cacheMenu->addAction(_imp->actionClearAllCaches);
    _imp->cacheMenu->addAction(_imp->actionFreeGpuMemory);
    _imp->cacheMenu->addSeparator();
    _imp->cacheMenu->addAction(_imp->actionClearPluginsLoadingCache);

    // Help menu
    _imp->actionHelpDocumentation = new QAction(this);
    _imp->actionHelpDocumentation->setText( tr("Documentation") );
    _imp->menuHelp->addAction(_imp->actionHelpDocumentation);
    QObject::connect( _imp->actionHelpDocumentation, SIGNAL(triggered()), this, SLOT(openHelpDocumentation()) );

    _imp->actionHelpWebsite = new QAction(this);
    _imp->actionHelpWebsite->setText( tr("Website") );
    _imp->menuHelp->addAction(_imp->actionHelpWebsite);
    QObject::connect( _imp->actionHelpWebsite, SIGNAL(triggered()), this, SLOT(openHelpWebsite()) );

    _imp->actionHelpForum = new QAction(this);
    _imp->actionHelpForum->setText( tr("Forum") );
    _imp->menuHelp->addAction(_imp->actionHelpForum);
    QObject::connect( _imp->actionHelpForum, SIGNAL(triggered()), this, SLOT(openHelpForum()) );

    _imp->actionHelpIssues = new QAction(this);
    _imp->actionHelpIssues->setText( tr("Issues") );
    _imp->menuHelp->addAction(_imp->actionHelpIssues);
    QObject::connect( _imp->actionHelpIssues, SIGNAL(triggered()), this, SLOT(openHelpIssues()) );

#ifndef __APPLE__
    _imp->menuHelp->addSeparator();
    _imp->menuHelp->addAction(_imp->actionShowAboutWindow);
#endif

    ///Create custom menu
    const std::list<PythonUserCommand> & commands = appPTR->getUserPythonCommands();
    for (std::list<PythonUserCommand>::const_iterator it = commands.begin(); it != commands.end(); ++it) {
        addMenuEntry(it->grouping, it->pythonFunction, it->key, it->modifiers);
    }
} // createMenuActions

void
Gui::openHelpWebsite()
{
    QDesktopServices::openUrl( QUrl( QString::fromUtf8(NATRON_WEBSITE_URL) ) );
}

void
Gui::openHelpForum()
{
    QDesktopServices::openUrl( QUrl( QString::fromUtf8(NATRON_FORUM_URL) ) );
}

void
Gui::openHelpIssues()
{
    QDesktopServices::openUrl( QUrl( QString::fromUtf8(NATRON_ISSUE_TRACKER_URL) ) );
}

void
Gui::openHelpDocumentation()
{
    int serverPort = appPTR->getDocumentationServerPort();

    QString localUrl = QString::fromUtf8("http://localhost:") + QString::number(serverPort);
#ifdef NATRON_DOCUMENTATION_ONLINE
    int docSource = appPTR->getCurrentSettings()->getDocumentationSource();
    QString remoteUrl = QString::fromUtf8(NATRON_DOCUMENTATION_ONLINE);
    if ( (serverPort == 0) && (docSource == 0) ) {
        docSource = 1;
    }

    switch (docSource) {
    case 0:
        QDesktopServices::openUrl( QUrl(localUrl) );
        break;
    case 1:
        QDesktopServices::openUrl( QUrl(remoteUrl) );
        break;
    case 2:
        Notifications::info(tr("Missing documentation").toStdString(), tr("Missing documentation, please go to settings and select local or online documentation source.").toStdString(), true);
        break;
    }
#else
    QDesktopServices::openUrl( QUrl(localUrl) );
#endif
}

#ifdef Q_OS_DARWIN
void
Gui::dockClicked()
{
    raise();
    show();
    setWindowState( (windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
}
#endif

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Gui.cpp"
