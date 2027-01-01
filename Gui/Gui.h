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

#ifndef Gui_Gui_h
#define Gui_Gui_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QtGlobal> // for Q_OS_*
#include <QMainWindow>
#include <QUrl>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"

#include "Engine/ScriptObject.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"

#include "Gui/SerializableWindow.h"
#ifdef __NATRON_WIN32__
#include "Gui/FileTypeMainWindow_win.h"
#endif
#include "Gui/RegisteredTabs.h"
#include "Gui/GuiFwd.h"

#include "Serialization/SerializationFwd.h"

#define kMainSplitterObjectName "ToolbarSplitter"

NATRON_NAMESPACE_ENTER

namespace ProjectMerge {
struct ChangeSummary;
enum class UpdateStatus;
}

class LiveSessionPresenceTracker;
class LiveSessionUsersPanel;

struct GuiPrivate;

class Gui
#ifndef __NATRON_WIN32__
    : public QMainWindow
#else
    : public DocumentWindow
#endif
      , public SerializableWindow
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    friend class PanelWidget;

    explicit Gui(const GuiAppInstancePtr& app,
                 QWidget* parent = nullptr);

    Gui(const Gui&) = delete;

    Gui& operator=(const Gui&) = delete;

    virtual ~Gui() OVERRIDE;

    /**
     * @brief Creates the whole gui. Must be called only once after the Gui object has been created.
     **/
    void createGui();

    NodeGuiPtr createNodeGUI(NodePtr node,
                             const CreateNodeArgs& args);

    void addNodeGuiToCurveEditor(const NodeGuiPtr &node);

    void removeNodeGuiFromCurveEditor(const NodeGuiPtr& node);

    void addNodeGuiToDopeSheetEditor(const NodeGuiPtr &node);
    void removeNodeGuiFromDopeSheetEditor(const NodeGuiPtr& node);

    const NodesGuiList & getSelectedNodes() const;

    void createViewerGui(NodePtr viewer);

    void createGroupGui(const NodePtr& group, const CreateNodeArgs& args);

    void addGroupGui(NodeGraph* tab, TabWidget* where);

    void removeGroupGui(NodeGraph* tab, bool deleteData);


    void setLastSelectedGraph(NodeGraph* graph);

    NodeGraph* getLastSelectedGraph() const;

    /**
     * @brief Rebuilds the left toolbar if the last selected graph calls for other buttons: inside a
     * network builder, one button per target of the builder listing its node types, and one for
     * Backdrop, Dot and Input; anywhere else, one button per grouping of the nodes menu.
     **/
    void refreshNodesToolBoxContext();

    /**
     * @brief Queues refreshNodesToolBoxContext() when graph is the last selected one, for a node
     * created, removed or brought back in it: a builder then refuses or takes other node types.
     * Queued because a node being removed is still active while its GUI hears of it.
     **/
    void refreshNodesToolBoxContextLater(NodeGraph* graph);

    void setActiveViewer(ViewerTab* viewer);
    ViewerTab* getActiveViewer() const;

    // Makes the viewer of node current in its pane and the active viewer. Does nothing for a null
    // node, one without a viewer tab, or while following another user.
    void showLiveSessionPersonalViewer(const NodePtr& node);

    // Every viewer tab that was made active or given the click focus, most recent first.
    std::list<ViewerTab*> getViewersByRecentFocus() const;
    NodeCollectionPtr getLastSelectedNodeCollection() const;

    /**
     * @brief Calling this will force the next viewer to be created in the given pane.
     **/
    void setNextViewerAnchor(TabWidget* where);

    /**
     * @brief Returns the pane where all viewers are created by default is none was specified via
     * setNextViewerAnchor. It is also the pane that receives all tabs that are moved due to a pane being closed.
     **/
    TabWidget* getAnchor() const;

    /*Called internally by the viewer node. It adds
       a new Viewer tab GUI and returns a pointer to it.
       With no where, the tab is made hidden and in no pane.*/
    ViewerTab* addNewViewerTab(ViewerInstance* node, TabWidget* where, bool makeCurrent = true);

    void addViewerTab(ViewerTab* tab, TabWidget* where);

    /*Called internally by the viewer node when
       it gets deleted. This removes the
       associated GUI. It may also be called from the TabWidget
       that wants to close. The deleteData flag tells whether we actually want
       to destroy the tab/node or just hide them.*/
    void removeViewerTab(ViewerTab* tab, bool initiatedFromNode, bool deleteData);

    /**
     * @brief The graph a Viewer inside a material builder or shader Group belongs to: its tab is
     * in a pane only while that graph's tab is. Null for any other Viewer.
     **/
    NodeGraph* getGraphOfGraphViewer(const ViewerTab* tab) const;

    /**
     * @brief Brings every graph Viewer's tab in line with its graph on the next event loop pass:
     * a graph that opened shows its Viewer's tab beside the current viewer, a closed one hides it.
     **/
    void scheduleGraphViewerTabSync();

    // Has widget, a builder's graph or its Viewer's tab, call scheduleGraphViewerTabSync() whenever
    // it moves into or out of a pane.
    void watchGraphViewerTab(QWidget* widget);

    Histogram* addNewHistogram();

    void removeHistogram(Histogram* h);

    const std::list<Histogram*> & getHistograms() const;
    std::list<Histogram*> getHistograms_mt_safe() const;

    void maximize(TabWidget* what);

    void minimize();

    static void loadStyleSheet();

    /**
     * @brief The undo history every project edit made in this window is recorded in.
     **/
    UndoHistory* getUndoHistory() const;

    /**
     * @brief An error dialog with title and text customizable
     **/
    void errorDialog(const std::string & title, const std::string & text, bool useHtml);

    void errorDialog(const std::string & title,
                     const std::string & text,
                     bool* stopAsking,
                     bool useHtml);


    void warningDialog(const std::string & title, const std::string & text, bool useHtml);

    void warningDialog(const std::string & title,
                       const std::string & text,
                       bool* stopAsking,
                       bool useHtml);

    void informationDialog(const std::string & title, const std::string & text, bool useHtml);

    void informationDialog(const std::string & title,
                           const std::string & message,
                           bool* stopAsking,
                           bool useHtml);

    StandardButtonEnum questionDialog(const std::string & title,
                                      const std::string & message,
                                      bool useHtml,
                                      StandardButtons buttons = StandardButtons(eStandardButtonYes | eStandardButtonNo),
                                      StandardButtonEnum defaultButton = eStandardButtonNoButton);

    StandardButtonEnum questionDialog(const std::string & title,
                                      const std::string & message,
                                      bool useHtml,
                                      StandardButtons buttons,
                                      StandardButtonEnum defaultButton,
                                      bool* stopAsking);


    /**
     * @brief Selects the given node on the node graph, wiping any previous selection.
     **/
    void selectNode(const NodeGuiPtr& node);

    GuiAppInstancePtr getApp() const;

    void updateViewsActions(int viewsCount);

    static QKeySequence keySequenceForView(ViewIdx v);

    /*set the curve editor as the active widget of its pane*/
    void setCurveEditorOnTop();

    ///Make the layout of the application as it is the first time Natron is opened
    void createDefaultLayout1();

    ///Make the layout according to the serialization.
    void restoreLayout(bool wipePrevious, const Serialization::GuiLayoutSerialization& layoutSerialization);

    /**
     * @brief Fills serialization with the layout of the application: the main window, then the
     * floating windows, each with the splitters and panes or the settings panel it holds.
     **/
    void toSerialization(Serialization::GuiLayoutSerialization* serialization);

    const std::list<TabWidget*> & getPanes() const;
    std::list<TabWidget*> getPanes_mt_safe() const;

    int getPanesCount() const;

    /**
     * @brief If baseName is already used by another pane or it is empty,this function will return a new pane name that is not already
     * used by another pane. Otherwise it will return baseName.
     **/
    QString getAvailablePaneName( const QString & baseName = QString() ) const;

    void registerPane(TabWidget* pane);
    void unregisterPane(TabWidget* pane);

    void registerTab(PanelWidget* tab, ScriptObject* obj);
    void unregisterTab(PanelWidget* tab);

    void registerFloatingWindow(FloatingWidget* window);
    void unregisterFloatingWindow(FloatingWidget* window);


    void registerSplitter(Splitter* s);
    void unregisterSplitter(Splitter* s);

    void registerPyPanel(NATRON_PYTHON_NAMESPACE::PyPanel* panel, const std::string& pythonFunction);
    void unregisterPyPanel(NATRON_PYTHON_NAMESPACE::PyPanel* panel);

    std::map<NATRON_PYTHON_NAMESPACE::PyPanel*, std::string> getPythonPanels() const;


    /**
     * @brief MT-Safe
     **/
    std::list<FloatingWidget*> getFloatingWindows() const;


    /*Returns a valid tab if a tab with a matching name has been
       found. Otherwise returns NULL.*/
    PanelWidget* findExistingTab(const std::string & name) const;
    void findExistingTab(const std::string & name, PanelWidget** w, ScriptObject** o) const;

    void appendTabToDefaultViewerPane(PanelWidget* tab, ScriptObject* obj);

    /**
     * @brief Get the central of the application, it is either 1 TabWidget or a Splitter.
     * We don't take into account the splitter separating the left toolbar and the central widget.
     * That left splitter is called kMainSplitterObjectName for that reason.
     *
     * Mt-safe
     **/
    QWidget* getCentralWidget() const;
    std::string popOpenFileDialog(bool sequenceDialog,
                                  const std::vector<std::string>& initialfilters, const std::string& initialDir,
                                  bool allowRelativePaths,
                                  std::optional<std::pair<int, int>>* frameRange = nullptr);
    std::string popSaveFileDialog(bool sequenceDialog, const std::vector<std::string>& initialfilters, const std::string& initialDir,
                                  bool allowRelativePaths, const std::string& suggestedFileName = std::string());
    std::string openImageSequenceDialog(std::optional<std::pair<int, int>>* frameRange = nullptr);
    std::string saveImageSequenceDialog();

    void setDraftRenderEnabled(bool b);

    bool isDraftRenderEnabled() const;

    /*Refresh all previews if the project's preview mode is auto*/
    void refreshAllPreviews();

    /*force a refresh on all previews no matter what*/
    void forceRefreshAllPreviews();

    void startDragPanel(PanelWidget* panel);

    PanelWidget* stopDragPanel(QSize* initialSize);

    bool isDraggingPanel() const;

    // Whether the layout is being torn down and made again, when panes defer showing their tabs.
    bool isRebuildingLayout() const;

    void updateRecentFileActions();

    static QPixmap screenShot(QWidget* w);

    void setColorPickersColor(double r, double g, double b, double a);

    void registerNewColorPicker(KnobColorPtr knob);

    void removeColorPicker(KnobColorPtr knob);

    void clearColorPickers();

    void registerNewPositionPicker(KnobDoublePtr knob);

    void removePositionPicker(KnobDoublePtr knob);

    void setPositionPickersPosition(double x, double y);

    bool hasPickers() const;

    void initProjectGuiKnobs();

    void updateViewersViewsMenu(const std::vector<std::string>& viewNames);

    void setViewersCurrentView(ViewIdx view);

    const std::list<ViewerTab*> & getViewersList() const;
    std::list<ViewerTab*> getViewersList_mt_safe() const;

    void setMasterSyncViewer(ViewerTab* master);
    ViewerTab* getMasterSyncViewer() const;

    void activateViewerTab(ViewerInstance* viewer);

    void deactivateViewerTab(ViewerInstance* viewer);

    ViewerTab* getViewerTabForInstance(ViewerInstance* node) const;
    const NodesGuiList & getVisibleNodes() const;
    NodesGuiList getVisibleNodes_mt_safe() const;

    void deselectAllNodes() const;

    void onRenderStarted(const QString & sequenceName,
                         int firstFrame, int lastFrame, int frameStep,
                         bool canPause,
                         OutputEffectInstance* writer,
                         const ProcessHandlerPtr & process);

    void onRenderRestarted(OutputEffectInstance* writer,
                           const ProcessHandlerPtr & process);

    NodeGraph* getNodeGraph() const;
    CurveEditor* getCurveEditor() const;
    DopeSheetEditor * getDopeSheetEditor() const;
    ScriptEditor* getScriptEditor() const;
    ProgressPanel* getProgressPanel() const;

    // The first Scene Graph panel, "sceneGraph", which closing only hides.
    SceneGraphPanel* getSceneGraphPanel() const;

    GeoSpreadsheetPanel* getGeoSpreadsheetPanel() const;

    // The Library panel, "photoLibrary", which closing only hides.
    PhotoLibraryPanel* getPhotoLibraryPanel() const;

    // Shows the Library panel in the pane of the first viewer, or the first pane when there is none.
    void ensurePhotoLibraryVisible();

    AssetGalleryPanel* getAssetGalleryPanel() const;

    RenderCataloguePanel* getRenderCataloguePanel() const;

    /**
     * @brief The Toggle Render Catalogue View action on tab, the active viewer when null. Without a
     * catalogue panel it can still take the A side off a snapshot back to the live input.
     **/
    void toggleRenderCatalogueView(ViewerTab* tab);

    MessagesPanel* getMessagesPanel() const;

    // A further Scene Graph panel following the active viewer, not yet in a pane. scriptName, a
    // layout's sceneGraph<N> with N >= 2, is used when no tab has it; otherwise the lowest free N is.
    SceneGraphPanel* addNewSceneGraphPanel(const std::string& scriptName = std::string());

    // Destroys a panel addNewSceneGraphPanel made; the first panel is never destroyed.
    void removeSceneGraphPanel(SceneGraphPanel* panel);

    // Whether name is a script name addNewSceneGraphPanel can give, sceneGraph<N> with N >= 2.
    static bool isExtraSceneGraphScriptName(const std::string& name);

    // Whether panel is one addNewSceneGraphPanel made.
    bool isExtraSceneGraphPanel(const PanelWidget* panel) const;

    // Every Scene Graph panel, the first one first.
    std::list<SceneGraphPanel*> getSceneGraphPanels() const;

    // Brings up a Scene Graph panel following viewer, the first that does or a new one in the
    // first pane other than the viewer's, and reveals paths in it. With the viewer's pane the only
    // one, the panel is added there but not raised over the viewer. A pin is never changed.
    // Returns the panel, null if there is no pane to show it in.
    SceneGraphPanel* showPrimsInSceneGraph(ViewerTab* viewer, const QStringList& paths);

    // Destroys the panels addNewSceneGraphPanel made that are in no pane.
    void removeSceneGraphPanelsOutsidePanes();

    LiveSessionUsersPanel* getLiveSessionUsersPanel() const;

    LiveSessionPresenceTracker* getLiveSessionPresenceTracker() const;

    /**
     * @brief Tells the live session, if any, that this user's selection or open panels may differ.
     **/
    void notifyLocalPresenceChanged();
    QVBoxLayout* getPropertiesLayout() const;
    PropertiesBinWrapper* getPropertiesBin() const;

    enum PropertiesPaneStateEnum {
        eShown,
        eHiddenTab,
        eNotInLayout
    };

    // eHiddenTab: the pane sits in a tab widget but another tab is in front of it.
    // eNotInLayout: the pane is in no tab widget (closed or never placed).
    PropertiesPaneStateEnum getPropertiesPaneState() const;

    // Makes the Properties tab current in its tab widget and raises the window holding it when floating.
    void revealPropertiesPane();

    // Shows the panel in a floating window, raising it; a panel that already floats stays floating.
    // A window that is not already showing is placed beside anchorGlobalPos (the cursor when null),
    // right of it when that fits on the screen holding it, left otherwise, and kept on that screen.
    void showPanelFloating(DockablePanel* panel, const QPoint& anchorGlobalPos = QPoint(), bool forcePlacement = false, const QRect& avoidGlobalRect = QRect());
    const RegisteredTabs & getRegisteredTabs() const;

    void updateLastSequenceOpenedPath(const QString & path);

    void updateLastSequenceSavedPath(const QString & path);

    void updateLastSavedProjectPath(const QString& project);

    void updateLastOpenedProjectPath(const QString& project);

    void setUndoRedoStackLimit(int limit);

    /**
     * @brief Set the viewer interface for a plug-in to be the one of the node n to be active on all viewers,
     * creating the node's interface on a viewer that has none yet.
     **/
    void setNodeViewerInterface(const NodeGuiPtr& n);

    /**
     * @brief Removes the interface for this node of any viewer
     * @bool permanently If true, the interface will be destroyed instead of hidden
     **/
    void removeNodeViewerInterface(const NodeGuiPtr& n, bool permanently);

    void progressStart(const NodePtr& node, const std::string &message, const std::string &messageid, bool canCancel = true);

    void progressEnd(const NodePtr& node);

    bool progressUpdate(const NodePtr& node, double t);

    PanelWidget* ensureProgressPanelVisible();

    // Makes the Messages panel the current tab of its pane, moving it to the node graph's pane when it is in none.
    void showMessagesPanel();
    void ensureScriptEditorVisible();

    /*Useful function that saves on disk the image in png format.
       The name of the image will be the hash key of the image.*/
    static void debugImage( const Image* image, const RectI& roi, const QString & filename = QString() );

    void addVisibleDockablePanel(DockablePanel* panel);
    void removeVisibleDockablePanel(DockablePanel* panel);

    void notifyPanelForegroundChanged() const;

    const std::list<DockablePanel*>& getVisiblePanels() const;
    std::list<DockablePanel*> getVisiblePanels_mt_safe() const;
    void setToolButtonMenuOpened(QToolButton* button);
    QToolButton* getToolButtonMenuOpened() const;

    void connectViewersToViewerCache();

    void disconnectViewersFromViewerCache();

    void checkNumberOfNonFloatingPanes();

    AppInstancePtr openProject(const std::string& filename) WARN_UNUSED_RETURN;

    bool isGUIFrozen() const;

    void addShortcut(BoundAction* action);

    const QString& getLastLoadProjectDirectory() const;
    const QString& getLastSaveProjectDirectory() const;
    const QString& getLastPluginDirectory() const;

    void updateLastPluginDirectory(const QString& str);


    /**
     * @brief Returns in nodes all the nodes that can draw an overlay in their order of appearance in the properties bin.
     **/
    void getNodesEntitledForOverlays(NodesList& nodes) const;

    /**
     * @brief Like getNodesEntitledForOverlays, for the overlay images: a node needs no overlay
     * interact or draw list to offer them, so the interact-based list leaves out nodes that only have images.
     **/
    void getNodesEntitledForOverlayImages(NodesList& nodes) const;

    bool isLeftToolBarDisplayedOnMouseHoverOnly() const;

    void setLeftToolBarDisplayedOnMouseHoverOnly(bool b);

    void refreshLeftToolBarVisibility(const QPoint& globalPos);

    void setLeftToolBarVisible(bool visible);

    /**
     * @brief Sets what the left toolbar's buttons offer, saves it in the settings and rebuilds the
     * toolbar. A mode whose grouping has no submenu shows the Universal buttons.
     **/
    void setToolbarMode(ToolbarModeEnum mode);
    ToolbarModeEnum getToolbarMode() const;

    // "universal", "usd" or "geometry", as saved in the settings and taken by Python.
    static std::string toolbarModeName(ToolbarModeEnum mode);
    static bool toolbarModeFromName(const std::string& name, ToolbarModeEnum* mode);

    void redrawAllViewers();

    void renderAllViewers(bool canAbort);

    void abortAllViewers();

    void centerAllNodeGraphsWithTimer();

    void onProjectNodesRestoredInNodeGraphs();

    void setLastEnteredTabWidget(TabWidget* tab);

    TabWidget* getLastEnteredTabWidget() const;

    void appendToScriptEditor(const std::string& str);

    void printAutoDeclaredVariable(const std::string& str);

    void exportGroupAsPythonScript(NodeCollection* collection);

    void addMenuEntry(const QString& menuGrouping, const std::string& pythonFunction, Qt::Key key, const Qt::KeyboardModifiers& modifiers);

    void setTripleSyncEnabled(bool enabled);
    bool isTripleSyncEnabled() const;

    void setDopeSheetTreeWidth(int width);
    void setCurveEditorTreeWidth(int width);


    void centerOpenedViewersOn(SequenceTime left, SequenceTime right);

    bool isAboutToClose() const;

    void setRenderStatsEnabled(bool enabled);
    bool areRenderStatsEnabled() const;

    RenderStatsDialog* getRenderStatsDialog() const;
    RenderStatsDialog* getOrCreateRenderStatsDialog();

#ifdef __NATRON_WIN32__
    /**
     * @param filePath file that was selected in the explorer
     */
    virtual void ddeOpenFile(const QString& filePath) OVERRIDE FINAL;
#endif


    AppInstancePtr createNewProject();

    /**
     * @brief Close project right away, without any user interaction.
     * @param quitApp If true, the application will exit, otherwise the main window will stay active.
     * @param keepLayout If true, the panes stay as they are instead of going back to the default layout.
     **/
    bool abortProject(bool quitApp, bool warnUserIfSaveNeeded, bool blocking, bool keepLayout = false);

    void setGuiAboutToClose(bool about);

    void notifyGuiClosing();

    /*
     * @brief To be called by "main widgets" such as NodeGraph, Viewer etc... to determine if focus stealing is possible to have
     * mouse position dependent shortcuts without the user actually clicking.
     */
    static bool isFocusStealingPossible();
    PanelWidget* getCurrentPanelFocus() const;

    /*
     * @brief The panel that key presses are routed to: the one under the mouse pointer while no text field
     * is being edited, otherwise (or when the pointer is over no panel) the click-focus panel.
     */
    PanelWidget* getKeyRoutingPanel() const;
    PanelWidget* getKeyReleaseRoutingPanel(int key) const;

    void setLastKeyPressVisitedClickFocus(bool visited);
    void setLastKeyUpVisitedClickFocus(bool visited);
    // A viewer passing a modifier key event on to the Gui calls this first, so that the Gui does not
    // hand the same press or release to a viewer's overlays a second time. Only that event matches:
    // a mark left by an event that never reached the Gui is ignored.
    void setModifierKeyEventViewer(ViewerTab* viewer, const QKeyEvent* event);

    /// Handle the viewer keys separately: use the nativeVirtualKey so that they work
    /// on any keyboard, including French AZERTY (where numbers are shifted)
    static int handleNativeKeys(int key, quint32 nativeScanCode, quint32 nativeVirtualKey) WARN_UNUSED_RETURN;

    void setApplicationConsoleActionVisible(bool visible);

    bool saveProjectAs(const std::string& filename);

    static void fileSequencesFromUrls(const QList<QUrl>& urls, std::vector<SequenceParsing::SequenceFromFilesPtr>* sequences);

    void handleOpenFilesFromUrls(const QList<QUrl>& urls, const QPoint& globalPos);

    static void setQMessageBoxAppropriateFont(QMessageBox* widget);

    // Replaces the platform's severity icon with Natron's themed glyph.
    static void setQMessageBoxThemedIcon(QMessageBox* widget);

    void updateAboutWindowLibrariesVersion();

protected:

    // Reimplemented Protected Functions

    //bool event(QEvent* event) OVERRIDE;

    bool eventFilter(QObject *target, QEvent* e) OVERRIDE;

Q_SIGNALS:


    void doDialog(int type, const QString & title, const QString & content, bool useHtml, StandardButtons buttons, int defaultB);

    void doDialogWithStopAskingCheckbox(int type, const QString & title, const QString & content, bool useHtml, StandardButtons buttons, int defaultB);

    ///emitted when a viewer changes its name or is deleted/added
    void viewersChanged();

    void activeViewerChanged();

    // A node graph's selection changed, emitted once per return to the event loop.
    void nodeSelectionChanged();

    // A node or a connection of a node graph came or went.
    void nodeGraphTopologyChanged();

    // A settings panel was opened or closed.
    void settingsPanelsChanged();

    void s_doProgressStartOnMainThread(KnobHolder* effect, const QString &message, const QString &messageid, bool canCancel);

    void s_doProgressEndOnMainThread(KnobHolder* effect);

    void s_doProgressUpdateOnMainThread(KnobHolder* effect, double t);

    void s_showLogOnMainThread();

    // Emitted when getGraphComparison() changes, or goes away.
    void graphComparisonChanged();

public Q_SLOTS:

    void onShowLogOnMainThreadReceived();

    ///Called whenever the time changes on the timeline
    void renderViewersAndRefreshKnobsAfterTimelineTimeChange(SequenceTime time, int reason);

    void onTimelineTimeAboutToChange();

    void reloadStylesheet();

    ///Close the project instance, asking questions to the user and leaving the main window intact
    bool closeProject();

    //Same as close + open same project to discard unsaved changes
    void reloadProject();
    void toggleFullScreen();
    void closeEvent(QCloseEvent* e) OVERRIDE;
    void newProject();
    void openProject();
    bool saveProject();
    bool saveProjectAs();
    void exportProjectAsGroup();
    void saveAndIncrVersion();
    void versionUpTake();
    void saveAsTake();

    /**
     * @brief Asks for a template file and imports it into the graph last worked in.
     **/
    void importTemplate();

    /**
     * @brief Makes a template of the nodes selected in the graph last worked in, or of all its
     * nodes without an origin when none is selected, as one undo step, and opens the panel of
     * its template node to name it and set its publish folder.
     **/
    void defineTemplate();

    /**
     * @brief Asks for a project file and compares the open project with it.
     **/
    void compareWithFile();

    void hostLiveSession();
    void joinLiveSession();
    void leaveLiveSession();
    void onLiveSessionChanged();
    void onLiveSessionMessage(const QString& message);
    void onLiveSessionEnded(const QString& reason);

    void autoSave();

    void createNewViewer();

    void connectAInput();
    void connectBInput();

    void connectInput(int inputNb, bool isASide);
    void connectAInput(int inputNb);
    void connectBInput(int inputNb);


    void showView0();
    void showView1();
    void showView2();
    void showView3();
    void showView4();
    void showView5();
    void showView6();
    void showView7();
    void showView8();
    void showView9();

    void onDoDialog(int type, const QString & title, const QString & content, bool useHtml, StandardButtons buttons, int defaultB);

    void onDoDialogWithStopAskingCheckbox(int type, const QString & title, const QString & content, bool useHtml, StandardButtons buttons, int defaultB);
    /*Returns a code from the save dialog:
     * -1  = unrecognized code
     * 0 = Save
     * 1 = Discard
     * 2 = Cancel or Escape
     **/
    int saveWarning();

    void setVisibleProjectSettingsPanel(bool minimized = false);

    void putSettingsPanelFirst(DockablePanel* panel);

    // Opens the node's settings panel, creating it if need be, and puts it first in the properties bin.
    void showNodeSettingsPanel(const NodeGuiPtr& node);

    void buildTabFocusOrderPropertiesBin();

    void rebuildNodesToolBox();

    void onUndoHistoryChanged();

    void showSettings();

    void showAbout();

    void showErrorLog();

    void openRecentFile();

    void onProjectNameChanged(const QString & filePath, bool modified);

    /// Shows Version Up and Save As Take, and the image, take and version in the window title, while the project is a photo take.
    void updateTakeUi();

    void onNodeNameChanged(const QString & name);

    void onViewerImageChanged(int texIndex, bool hasImageBackend);

    void renderAllWriters();

    void renderSelectedNode();

    void onEnableRenderStatsActionTriggered();

    void onToggleInteractiveActionTriggered();

    void syncInteractiveActionWithSettings();

    void onMaxVisibleDockablePanelChanged(int maxPanels);

    void clearAllVisiblePanels();

    void minimizeMaximizeAllPanels(bool clicked);

    void onMaxPanelsSpinBoxValueChanged(double val);

    void exportLayout();

    void importLayout();

    void restoreDefaultLayout();

    void onFreezeUIButtonClicked(bool clicked);

    void refreshAllTimeEvaluationParams(bool onlyTimeEvaluationKnobs);

    void onPropertiesScrolled();

    void onNextTabTriggered();

    void onPrevTabTriggered();

    void onCloseTabTriggered();

    /**
     * @brief Ctrl+E, application-wide: hands the press to the Edit Mode's hold tracker, which
     * answers a tap with toggleEditModeAt() and a hold with the Edit Mode pie.
     **/
    void onEditModeActionTriggered();

    /**
     * @brief Exits the Edit Mode if it is engaged, else resolves its target under globalPos and
     * engages it, or does nothing when there is none.
     **/
    void toggleEditModeAt(const QPoint& globalPos);

    /**
     * @brief Engages the Edit Mode on the knob a tap would target with the mode off, or moves an
     * engaged mode onto it; never exits. Does nothing when there is no such knob.
     **/
    void engageEditModeAt(const QPoint& globalPos);

    void onUserCommandTriggered();

    void onFocusChanged(QWidget* old, QWidget*);

    void onShowApplicationConsoleActionTriggered();

    void openHelpWebsite();
    void openHelpForum();
    void openHelpIssues();
    void openHelpDocumentation();

#ifdef Q_OS_DARWIN
    void dockClicked();
#endif

    void onUpdateFromTemplateMenuAboutToShow();
    void onUpdateFromTemplateActionTriggered();

    // Gives each node the count of its merge conflicts as a badge, clearing those that have none left.
    void refreshMergeConflictBadges();

    // A loaded project replaces the graph the comparison was made against, and makes the nodes to badge.
    void onProjectLoadedForMerge();

public:
    /**
     * @brief Writes the template import templateKey as its next version in its publish folder.
     * A refusal is reported in the status bar.
     **/
    void publishTemplate(const std::string& templateKey);

    /**
     * @brief Previews the update of the template import templateKey to the newest version with
     * the template's ID in its publish folder, as updateTemplateFromPath() does.
     **/
    void updateTemplateToLatest(const std::string& templateKey);

    /**
     * @brief updateTemplateToLatest() with the version the template node's Target Version picks,
     * or the newest when no scan of the publish folder has finished yet.
     **/
    void updateTemplateToTarget(const std::string& templateKey);

    /**
     * @brief updateTemplateToLatest() with a file the user picks, starting in the publish folder.
     **/
    void updateTemplateFromFile(const std::string& templateKey);

    /**
     * @brief Shows what merging the file at path into the project would change as the node
     * graph's comparison, the update pending until applyTemplateUpdate() or until the comparison
     * goes. Only a template ID mismatch asks before previewing. An update that changes nothing is
     * made at once, since it only records the file; that and errors are reported in the status bar.
     **/
    void updateTemplateFromPath(const std::string& templateKey,
                                const QString& path);

    /**
     * @brief updateTemplateFromPath() without the question a template ID mismatch asks: returns
     * eUpdated when the update is pending, eUpToDate when it was made at once, and the other
     * statuses, with error set, when nothing happened. Mismatches are refused unless allowMismatch.
     **/
    ProjectMerge::UpdateStatus previewTemplateUpdate(const std::string& templateKey,
                                                     const QString& path,
                                                     bool allowMismatch,
                                                     QString* error);

    /**
     * @brief Makes the pending update as one undo step, reports the outcome in the status bar,
     * and shows and saves the change report of an update that changed the graph. False when no
     * update is pending.
     **/
    bool applyTemplateUpdate();
    bool hasPendingTemplateUpdate() const;

    /**
     * @brief Whether Apply Update leaves the knob named knob of the node nodeId as it is now,
     * instead of giving it what the update merged. False when no update is pending.
     **/
    bool isKnobKeptInUpdate(const std::string& nodeId,
                            const std::string& knob) const;

    // Sets what isKnobKeptInUpdate() answers for the pending update; does nothing without one.
    void setKnobKeptInUpdate(const std::string& nodeId,
                             const std::string& knob,
                             bool keep);

    /**
     * @brief Whether Apply Update turns down its change to the node the comparison shows as
     * nodeId: a ghost of a node it adds stays out, a live node it removes stays. False when no
     * update is pending.
     **/
    bool isNodeKeptInUpdate(const std::string& nodeId) const;

    // Sets what isNodeKeptInUpdate() answers for the pending update; does nothing without one, or
    // for a node the update neither adds nor removes.
    void setNodeKeptInUpdate(const std::string& nodeId,
                             bool keep);

    /**
     * @brief The report of the last update applied, and the file it was appended to, empty when
     * the project was never saved.
     **/
    QString getTemplateUpdateReport() const;
    QString getTemplateUpdateReportPath() const;

    /**
     * @brief Whether the last update applied is still the newest step of the undo history, and
     * undoing it then: the update is undone as one step and the entry it appended to the report
     * file is taken out again when the file has not changed since. False when it is not the
     * newest step.
     **/
    bool canUndoTemplateUpdate() const;
    bool undoTemplateUpdate();

    /**
     * @brief Tags nodes as members of the template import templateKey, or takes them out of it,
     * as one undo step.
     **/
    void addToTemplate(const std::string& templateKey, const NodesList& nodes);
    void removeFromTemplate(const std::string& templateKey, const NodesList& nodes);

    /**
     * @brief Takes nodes out of the templates they are members of, by template key, as one undo
     * step.
     **/
    void removeFromTemplates(const std::map<std::string, NodesList>& nodesByTemplate);

    /**
     * @brief addToTemplate() and removeFromTemplates() on the selection of the graph last
     * selected; nodes already in, or not in, the template are left as they are.
     **/
    void addSelectionToTemplate(const std::string& templateKey);
    void removeSelectionFromTemplate(const std::string& templateKey);

    /**
     * @brief Makes the members of the template import templateKey ordinary nodes and removes its
     * template node, as one undo step.
     **/
    void detachTemplate(const std::string& templateKey);

    /**
     * @brief Compares the nodes of the template import templateKey with its stored base.
     **/
    void compareWithTemplateBase(const std::string& templateKey);

    /**
     * @brief The comparison the node graph shows, or null for none. Main thread only.
     **/
    const ProjectMerge::ChangeSummary* getGraphComparison() const;

    // Gives the live project the compared version's whole state as one undo step; false with
    // error set when it failed or changed nothing.
    typedef std::function<bool(QString* error)> ComparisonTakeAll;

    /**
     * @brief description names the version compared with, as the merge bar shows it. takeAll, when
     * given, is what the merge bar's Take All runs; it stays with the comparison while it is made
     * again against the same version.
     **/
    void setGraphComparison(const ProjectMerge::ChangeSummary& summary,
                            const QString& description = QString(),
                            const ComparisonTakeAll& takeAll = ComparisonTakeAll());
    void clearGraphComparison();
    QString getGraphComparisonDescription() const;

    // Whether the comparison shown was given a Take All.
    bool canTakeAllFromGraphComparison() const;
    bool takeAllFromGraphComparison(QString* error);

    /**
     * @brief Makes the comparison again, after an edit of the project, while it is still one
     * against source (see ProjectMerge::ChangeSummary::source); does nothing otherwise.
     **/
    void recompareGraphComparison(const std::shared_ptr<const Serialization::ProjectSerialization>& source);

    // What the merge bar calls the comparison with the base of the template import templateKey.
    static QString templateBaseDescription(const ProjectPtr& project,
                                           const std::string& templateKey);

private:
    void syncGraphViewerTabs();

    void showGraphViewerTab(ViewerTab* tab);

    void hideGraphViewerTab(ViewerTab* tab);

    void setCurrentPanelFocus(PanelWidget* widget);

    void noteViewerFocused(ViewerTab* viewer);

    AppInstancePtr openProjectInternal(const std::string & absoluteFileName, bool attemptToLoadAutosave) WARN_UNUSED_RETURN;

    void setupUi();

    void wipeLayout();

    void createDefaultLayoutInternal(bool wipePrevious);

    // Records the layout once it has settled as the default, for a reset to know it was kept.
    void noteDefaultLayout();

    void restoreDefaultLayoutUnlessKept();

    void createMenuActions();

    virtual void moveEvent(QMoveEvent* e) OVERRIDE FINAL;
    //virtual bool event(QEvent* e) OVERRIDE FINAL;
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void dragLeaveEvent(QDragLeaveEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;
    std::unique_ptr<GuiPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_Gui_h
