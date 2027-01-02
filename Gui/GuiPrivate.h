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

#ifndef Gui_GuiPrivate_h
#define Gui_GuiPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QByteArray>
#include <QCoreApplication>
#include <QDialog>
#include <QIcon>
#include <QMessageBox>
#include <QMutex>
#include <QPointer>
#include <QSize>
#include <QToolBar>
#include <QUndoCommand>
#include <QWaitCondition>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/Enums.h"

#include "Gui/GuiDefines.h"
#include "Gui/GuiFwd.h"
#include "Gui/LogWindow.h"

#include "Engine/ProjectMerge.h"
#include "Gui/RegisteredTabs.h"

#define kPropertiesBinName "properties"

NATRON_NAMESPACE_ENTER

class LiveSessionStatus;
class LiveSessionPresenceTracker;
class LiveSessionUsersPanel;

#define NATRON_CONNECT_INPUT_NB (2 * 10)

struct GuiPrivate
{
    Q_DECLARE_TR_FUNCTIONS(Gui)

public:
    Gui* _gui; //< ptr to the public interface
    mutable QMutex _isInDraftModeMutex;
    bool _isInDraftMode; //< true if the user is actively moving the cursor on the timeline or a slider. False on mouse release.
    GuiAppInstanceWPtr _appInstance; //< ptr to the appInstance

    ///Dialogs handling members
    QWaitCondition _uiUsingMainThreadCond; //< used with _uiUsingMainThread
    int _uiUsingMainThread; //< true when the Gui is showing a dialog in the main thread
    mutable QMutex _uiUsingMainThreadMutex; //< protects _uiUsingMainThread
    StandardButtonEnum _lastQuestionDialogAnswer; //< stores the last question answer
    bool _lastStopAskingAnswer;

    // The project window's single undo history and the Edit menu actions that walk it.
    UndoHistory* undoHistory;
    QAction* actionUndo;
    QAction* actionRedo;

    ///all the splitters used to separate the "panes" of the application
    mutable QMutex _splittersMutex;
    std::list<Splitter*> _splitters;
    mutable QMutex _pyPanelsMutex;
    std::map<NATRON_PYTHON_NAMESPACE::PyPanel*, std::string> _userPanels;
    bool _isTripleSyncEnabled;
    mutable QMutex areRenderStatsEnabledMutex;
    bool areRenderStatsEnabled;

    ///all the menu actions
    ActionWithShortcut *actionNew_project;
    ActionWithShortcut *actionOpen_project;
    ActionWithShortcut *actionClose_project;
    ActionWithShortcut *actionReload_project;
    ActionWithShortcut *actionSave_project;
    ActionWithShortcut *actionSaveAs_project;
    ActionWithShortcut *actionExportAsGroup;
    ActionWithShortcut *actionSaveAndIncrementVersion;
    ActionWithShortcut* actionVersionUpTake;
    ActionWithShortcut* actionSaveAsTake;
    QAction* actionHostLiveSession;
    QAction* actionJoinLiveSession;
    QAction* actionLeaveLiveSession;
    LiveSessionStatus* liveSessionStatus; //< created with the first session
    bool leavingLiveSession; //< the user asked to leave: no need to say the session ended
    ActionWithShortcut *actionPreferences;
    ActionWithShortcut *actionExit;
    ActionWithShortcut *actionProject_settings;
    ActionWithShortcut *actionShowErrorLog;
    ActionWithShortcut *actionNewViewer;
    ActionWithShortcut *actionFullScreen;
#ifdef __NATRON_WIN32__
    ActionWithShortcut *actionShowWindowsConsole;
#endif
    ActionWithShortcut *actionClearDiskCache;
    ActionWithShortcut *actionClearPlayBackCache;
    ActionWithShortcut *actionClearNodeCache;
    ActionWithShortcut *actionClearPluginsLoadingCache;
    ActionWithShortcut *actionClearAllCaches;
    ActionWithShortcut* actionFreeGpuMemory;
    ActionWithShortcut *actionShowAboutWindow;
    QAction *actionsOpenRecentFile[NATRON_MAX_RECENT_FILES];
    ActionWithShortcut *renderAllWriters;
    ActionWithShortcut *renderSelectedNode;
    ActionWithShortcut *enableRenderStats;
    ActionWithShortcut* actionToggleInteractive;
    ActionWithShortcut* actionConnectInput[NATRON_CONNECT_INPUT_NB];
    ActionWithShortcut* actionImportLayout;
    ActionWithShortcut* actionExportLayout;
    ActionWithShortcut* actionRestoreDefaultLayout;
    ActionWithShortcut* actionNextTab;
    ActionWithShortcut* actionPrevTab;
    ActionWithShortcut* actionCloseTab;
    ActionWithShortcut* actionEditMode;
    QAction* actionHelpWebsite;
    QAction* actionHelpForum;
    QAction* actionHelpIssues;
    QAction* actionHelpDocumentation;

    ///the main "central" widget
    QWidget *_centralWidget;
    QHBoxLayout* _mainLayout; //< its layout

    ///strings that remember for project save/load and writers/reader dialog where
    ///the user was the last time.
    QString _lastLoadSequenceOpenedDir;
    QString _lastLoadProjectOpenedDir;
    // The default layout's panes, splits and tabs as last made, which is what a reset that keeps the
    // layout must find unchanged; empty until it has settled once.
    std::string defaultLayoutStructure;
    // The tabs of each of its panes, by pane name, for a reset that closes the panes added since.
    std::map<std::string, std::list<std::string>> defaultPaneTabs;
    // While set, adding or removing a tab leaves which tab a pane shows to the rebuild's end.
    bool rebuildingLayout = false;
    // Bumped by every layout made, so a snapshot queued for an earlier one is dropped.
    unsigned int layoutGeneration = 0;
    QString _lastSaveSequenceOpenedDir;
    QString _lastSaveProjectOpenedDir;
    QString _lastPluginDir;

    // this one is a ptr to others TabWidget.
    //It tells where to put the viewer when making a new one
    // If null it places it on default tab widget
    TabWidget* _nextViewerTabPlace;

    ///the splitter separating the gui and the left toolbar
    Splitter* _leftRightSplitter;

    ///a list of ptrs to all the viewer tabs.
    mutable QRecursiveMutex _viewerTabsMutex;

    std::list<ViewerTab*> _viewerTabs;

    ///Used when all viewers are synchronized to determine which one triggered the sync
    ViewerTab* _masterSyncViewer;
    ViewerTab* _activeViewer;
    std::list<QPointer<ViewerTab>> _viewerFocusHistory;

    // See Gui::scheduleGraphViewerTabSync(). A graph Viewer's tab is shown only when its graph
    // opens, so one the user closed stays closed until the graph closes and opens again.
    QObject* graphViewerTabWatcher = nullptr;
    bool graphViewerTabSyncQueued = false;
    std::set<ViewerTab*> graphViewerTabsWithOpenGraph;
    // The tab current in the pane a graph Viewer's tab was shown in, made current again when it hides.
    std::map<ViewerTab*, std::pair<QPointer<QWidget>, PanelWidget*>> graphViewerTabPreviousCurrent;

    ///a list of ptrs to all histograms
    mutable QMutex _histogramsMutex;
    std::list<Histogram*> _histograms;
    int _nextHistogramIndex; //< for giving a unique name to histogram tabs

    ///The node graph (i.e: the view of the scene)
    NodeGraph* _nodeGraphArea;
    NodeGraph* _lastFocusedGraph;
    std::list<NodeGraph*> _groups;

    ///The curve editor.
    CurveEditor *_curveEditor;
    ProgressPanel* _progressPanel;
    SceneGraphPanel* _sceneGraphPanel;
    // The nodes last given a merge conflict badge.
    std::set<std::string> mergeConflictBadged;
    Menu* menuUpdateFromTemplate;
    std::shared_ptr<ProjectMerge::ChangeSummary> graphComparison;
    QString graphComparisonDescription;
    std::function<bool(QString* error)> graphComparisonTakeAll;

    // An update shown as the graph comparison, made by Apply Update while that comparison, by its
    // source, is the one shown.
    struct PendingTemplateUpdate {
        std::string templateKey;
        QString path;
        bool allowMismatch = false;
        std::shared_ptr<const Serialization::ProjectSerialization> source;
        std::shared_ptr<const Serialization::ProjectSerialization> baseline;
        // The knobs the user chose to keep as they are, whatever the update gives them.
        ProjectMerge::KnobPins keepOurs;
        // The node changes the user turned down.
        ProjectMerge::NodePins keepNodes;
    };
    std::optional<PendingTemplateUpdate> pendingTemplateUpdate;
    QPointer<QDialog> templateUpdateReportDialog;
    QString templateUpdateReport;
    QString templateUpdateReportPath;
    // The undo entry of the last update applied, until another entry becomes the newest done one.
    // Never compared again once cleared, so a later command at the same address is not taken for it.
    const QUndoCommand* templateUpdateCommand = nullptr;

    // What the last update appended to its report file, which Undo Update takes back out.
    struct TemplateReportAppend {
        QString path;
        qint64 offset = 0;
        QByteArray text;
    };
    std::optional<TemplateReportAppend> templateUpdateReportAppend;
    GeoSpreadsheetPanel* _geoSpreadsheetPanel;
    PhotoLibraryPanel* _photoLibraryPanel;
    AssetGalleryPanel* _assetGalleryPanel;
    RenderCataloguePanel* _renderCataloguePanel;
    MessagesPanel* _messagesPanel;
    std::list<SceneGraphPanel*> _extraSceneGraphPanels;
    LiveSessionPresenceTracker* _liveSessionPresence;
    LiveSessionUsersPanel* _liveSessionUsersPanel;

    // The dope sheet
    DopeSheetEditor *_dopeSheetEditor;

    ///the left toolbar
    QToolBar* _toolBox;

    /// the toolbox's buttons, one per grouping of the nodes menu
    std::vector<QAction*> _nodesToolBoxActions;

    // What the toolbox's buttons were built for; see nodesToolBoxContext().
    std::string _nodesToolBoxContext;

    ToolbarModeEnum _toolbarMode;
    // Stays at the top of the toolbox across rebuilds; its menu has one action per mode.
    QToolButton* _toolbarModeButton;
    std::vector<QAction*> _toolbarModeActions;
    std::set<ToolbarModeEnum> _toolbarModeFallbackWarned;
    // The saved mode shows the Universal buttons because its category has no submenus.
    bool _toolbarModeFallback;
    // Checked in the mode menu while the toolbox lists a network's node types, which have a mode
    // of their own the user does not pick; hidden elsewhere.
    QAction* _networkModeAction;
    // The network mode's name and icon, empty outside a network.
    QString _networkModeLabel;
    QIcon _networkModeIcon;

    ///holds the properties dock
    PropertiesBinWrapper *_propertiesBin;
    QScrollArea* _propertiesScrollArea;
    QWidget* _propertiesContainer;

    ///the vertical layout for the properties dock container.
    QVBoxLayout *_layoutPropertiesBin;
    Button* _clearAllPanelsButton;
    Button* _minimizeAllPanelsButtons;
    SpinBox* _maxPanelsOpenedSpinBox;
    QMutex _isGUIFrozenMutex;
    bool _isGUIFrozen;

    ///The menu bar and all the menus
    QMenuBar *menubar;
    Menu *menuFile;
    Menu *menuRecentFiles;
    Menu *menuEdit;
    Menu *menuLayout;
    Menu *menuDisplay;
    Menu *menuRender;
    Menu *viewersMenu;
    Menu *viewerInputsMenu;
    Menu *viewerInputsBMenu;
    Menu *viewersViewMenu;
    Menu *cacheMenu;
    Menu *menuHelp;


    ///all TabWidget's : used to know what to hide/show for fullscreen mode
    mutable QMutex _panesMutex;
    std::list<TabWidget*> _panes;
    mutable QMutex _floatingWindowMutex;
    std::list<FloatingWidget*> _floatingWindows;

    ///All the tabs used in the TabWidgets (used for d&d purpose)
    RegisteredTabs _registeredTabs;

    ///The user preferences window
    PreferencesPanel* _settingsGui;

    ///The project Gui (stored in the properties pane)
    ProjectGui* _projectGui;

    ///The error log window
    LogWindow* _errorLog;

    ///ptr to the currently dragged tab for d&d purpose.
    PanelWidget* _currentlyDraggedPanel;
    QSize _currentlyDraggedPanelInitialSize;

    ///The "About" window.
    AboutWindow* _aboutWindow;

    ///list of the currently opened property panels
    mutable QMutex openedPanelsMutex;
    std::list<DockablePanel*> openedPanels;
    QToolButton* _toolButtonMenuOpened;
    QMutex aboutToCloseMutex;
    bool _aboutToClose;
    // A window close refused while the project was saving, to ask for again once it is done.
    bool closeAfterSave;
    bool leftToolBarDisplayedOnHoverOnly;
    ScriptEditor* _scriptEditor;
    TabWidget* _lastEnteredTabWidget;

    ///Menu entries added by the user
    std::map<ActionWithShortcut*, std::string> pythonCommands;
    RenderStatsDialog* statsDialog;
    PanelWidget* currentPanelFocus;
    // The panel each held key's press went to, so the release reaches the same panel after the pointer moved. The widget guard tells a panel closed meanwhile.
    std::map<int, std::pair<PanelWidget*, QPointer<QWidget>>> keyPressTargets;

    //To prevent recursion when we forward an uncaught event to the click focus widget
    int currentPanelFocusEventRecursion;
    bool keyPressEventHasVisitedFocusWidget;
    bool keyUpEventHasVisitedFocusWidget;
    // The viewer the modifier key event Gui is handling went through, if any, and that event.
    ViewerTab* modifierKeyEventViewer;
    const QKeyEvent* modifierKeyEvent;
    int modifierKeyEventType;
    int modifierKeyEventKey;
    bool applicationConsoleVisible;

    GuiPrivate(const GuiAppInstancePtr& app,
               Gui* gui);

    void restoreGuiGeometry();

    void saveGuiGeometry();

    void addToolButton(QAction* groupingMenuAction);

    QToolButton* addToolButton(const QIcon& icon, const QString& label);

    // Adds a button per target listing its network node types by category, or, for a network of
    // one target, a button per category; only those of pluginIds when set, and one for Backdrop.
    // Sets the network mode the mode button shows.
    void addNetworkToolButtons(const std::vector<std::string>& targets,
                               const std::optional<std::vector<std::string>>& pluginIds,
                               bool withInputNode);

    // Empty for the nodes menu's buttons; otherwise names the targets of the builder whose graph
    // was last selected, which it writes to *targets, and the node types it takes when it refuses
    // some, which it writes to *pluginIds (see TabMenuBridge::networkFilterOf()).
    std::string nodesToolBoxContext(std::vector<std::string>* targets,
                                    std::optional<std::vector<std::string>>* pluginIds,
                                    bool* withInputNode) const;

    void rebuildNodesToolBox();

    // One button per submenu of the mode's grouping, then one for the nodes directly in it.
    // False, with nothing added, when the grouping is missing or has no submenu.
    bool addToolbarModeToolButtons(QMenu* nodesMenu);

    // Reads the saved mode and adds the mode button at the top of the toolbox.
    void createToolbarModeButton();

    void refreshToolbarModeButton();

    void refreshNodesToolBoxContext();

    ///Creates the properties bin and appends it as a tab to the propertiesPane TabWidget
    void createPropertiesBinGui();

    void notifyGuiClosing();

    ///Must be called absolutely before createPropertiesBinGui
    void createNodeGraphGui();

    void createCurveEditorGui();

    void createDopeSheetGui();

    void createScriptEditorGui();

    void createProgressPanelGui();

    void createSceneGraphPanelGui();

    void createLiveSessionUsersPanelGui();
    void createGeoSpreadsheetPanelGui();

    void createPhotoLibraryPanelGui();
    void createAssetGalleryPanelGui();
    void createRenderCataloguePanelGui();

    void createMessagesPanelGui();

    ///If there's only 1 non-floating pane in the main window, return it, otherwise returns NULL
    TabWidget* getOnly1NonFloatingPane(int & count) const;

    void refreshLeftToolBarVisibility(const QPoint & p);

    QAction* findActionRecursive(int i, QWidget* widget, const QStringList & grouping);

    ///True= yes overwrite
    bool checkProjectLockAndWarn(const QString& projectPath, const QString& projectName);
};

NATRON_NAMESPACE_EXIT

#endif // Gui_GuiPrivate_h
