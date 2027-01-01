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

#ifndef NATRON_GUI_VIEWERTAB_H
#define NATRON_GUI_VIEWERTAB_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Global/GlobalDefines.h"
#include "Global/KeySymbols.h" // Key
#include "Global/QtCompat.h"

#include "Engine/EngineFwd.h"
#include "Engine/RenderStats.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewportSelection.h"

#include "Gui/GuiFwd.h"
#include "Gui/HeldOverlayPress.h"
#include "Gui/PanelWidget.h"

#include <functional>
#include <optional>

#include <QEnterEvent>
#include <QList>
#include <QSize>

NATRON_NAMESPACE_ENTER

typedef std::map<NodePtr, NodeRenderStats > RenderStatsMap;

struct ViewerTabPrivate;
class SceneViewport;
class ViewerTab
    : public QWidget, public PanelWidget
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:


    explicit ViewerTab(const std::list<NodeGuiPtr> & existingNodesContext,
                       const std::list<NodeGuiPtr>& activePluginsContext,
                       Gui* gui,
                       ViewerInstance* node,
                       QWidget* parent = 0);

    virtual ~ViewerTab() OVERRIDE;


    ViewerInstance* getInternalNode() const;
    void discardInternalNodePointer();

    ViewerGL* getViewer() const;

    // A pen event of the 3D view for the overlays on its surfaces; whether one took it.
    bool onSceneOverlayPen(const SceneOverlayPenEvent& event);

    // The view of a scene input, created the first time the active input is a scene; null before.
    SceneViewport* getSceneViewport() const;

    // Starts reselecting node's geometry group in the scene view; false when there is no scene view yet.
    bool reselectGroupOf(const NodePtr& node);

    // Whether the tab shows the scene view rather than the 2D viewer.
    bool isShowingScene() const;

    // Whether this tab shows a frame other than frame: an image of the 2D viewer's A or B, or the geometry
    // in the scene view. A USD stage is not per frame: the scene view draws it at every frame it moves to.
    bool showsFrameOtherThan(int frame) const;

    // Stops playback in every viewer, as Pause and Stop do, and leaves each viewer showing the frame its
    // timeline was on at that moment, once its playback has stopped.
    void pausePlayback();

    // Renders the timeline's frame in every viewer not busy rendering that shows another frame, such as
    // after an abort cut the render of the frame the timeline had moved to.
    void renderTimelineFrameWhereStale();

    // The node whose scene the scene view shows, the viewer's input A; null when none.
    NodePtr getSceneViewedNode() const;

    void setCurrentView(ViewIdx view);

    ViewIdx getCurrentView() const;

    void seek(SequenceTime time);

    virtual void notifyGuiClosing() OVERRIDE FINAL;
    virtual void onPanelMadeCurrent() OVERRIDE FINAL;

    /**
     *@brief Tells all the nodes in the grpah to draw their overlays
     **/
    /*All the overlay methods are forwarding calls to the default node instance*/
    void drawOverlays(double time, const RenderScale & renderScale) const;

    /**
     * @brief Sends a press to the overlays. When an overlay the press would reach cannot map the
     * pen yet because its map is preparing, the press is held instead: held is set, the press
     * counts as taken, and the motions and release that follow go to queueHeldPenEvent() until
     * the map is ready and the gesture is replayed, or the hold is dropped.
     **/
    bool notifyOverlaysPenDown(const RenderScale& renderScale, PenType pen, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool* held = nullptr);

    /**
     * @brief Takes a motion, or the release when release is true, of a gesture whose press was
     * held. False when no press is held nor its gesture swallowed any more: the event is then
     * handled as usual.
     **/
    bool queueHeldPenEvent(bool release, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp);

    // Every press or double click on the viewer begins here: it drops a held press, and the new
    // one is handled as usual, and it clears the last press path.
    void cancelHeldPenForPress();

    // Drops a held press because a key other than a modifier alone was pressed, or is about to be
    // matched as a shortcut; the key is handled as usual.
    void cancelHeldPenForKeyEvent(const QKeyEvent* e);

    // Drops a held press because a key was pressed or the viewer lost focus.
    void cancelHeldPenForKey();

    // Whether a press waits for its overlay's pen map.
    bool hasHeldOverlayPress() const;

    /**
     * @brief Whether every overlay mapped through a chain that may take a press, including one
     * drawn while another node holds its viewer slot, has its chain
     * and inverse prepared for the current state at the current frame and view. Starts preparing
     * the chains that are not. While false, a press is still mapped, and so not held, where the
     * map last prepared for the same legs, frame and view stands in for the one preparing.
     **/
    bool isOverlayPenMapReady();

    // Whether node's overlay takes pen events in this viewer: false while another node holds its
    // viewer tool slot, as a curve host's does while another curve host's panel is the active one.
    bool overlayTakesPenEvents(const NodePtr& node);

    /**
     * @brief The viewer's selection rectangle rect, in the viewed node's canonical space, as
     * node's overlay tests its points against it: each point goes through the matrix, warp chain
     * or surface the overlay is drawn through. None when the overlay takes no pen events here,
     * is not placed or is retimed at the current frame, or its map is not prepared yet (which
     * starts preparing it).
     **/
    std::optional<ViewportSelection> overlayViewportSelection(const NodePtr& node, const RectD& rect);

    // The path the last press that arrived at the overlays took, before any replay.
    OverlayPressPath lastOverlayPressPath() const;

    /**
     * @brief Whether an active overlay takes an Alt+left press at pos, which would otherwise pan
     * the viewer. Asked before the pan so the press can go to notifyOverlaysPenDown instead.
     **/
    bool overlaysClaimAltPenDown(const QPointF& pos, double timestamp);

    /**
     * @brief Tells the active overlays which modifiers are held at a press, before any of them
     * sees it.
     **/
    void notifyOverlaysPenDownModifiers(Qt::KeyboardModifiers modifiers);

    bool notifyOverlaysPenDoubleClick(const RenderScale & renderScale, const QPointF & viewportPos, const QPointF & pos);

    bool notifyOverlaysPenMotion(const RenderScale & renderScale, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp);

    bool notifyOverlaysPenUp(const RenderScale & renderScale, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp);

    bool notifyOverlaysWheel(const RenderScale& renderScale, const QPointF& viewportPos, const QPointF& pos, double delta, const Qt::KeyboardModifiers& mods);

    bool notifyOverlaysKeyDown(const RenderScale & renderScale, QKeyEvent* e);

    bool notifyOverlaysKeyUp(const RenderScale & renderScale, QKeyEvent* e);

    bool notifyOverlaysKeyRepeat(const RenderScale & renderScale, QKeyEvent* e);

    bool notifyOverlaysFocusGained(const RenderScale & renderScale);

    bool notifyOverlaysFocusLost(const RenderScale & renderScale);

    /**
     * @brief Accepts a ShortcutOverride event whose key triggers a viewer-context shortcut of an
     * active node, so the key reaches keyPressEvent instead of a global action.
     **/
    bool claimShortcutOverride(QKeyEvent* e);

    /**
     * @brief Whether e is the key that opens the node-creation menu, which the viewer's image
     * answers as the node graph does.
     **/
    bool isTabMenuKey(const QKeyEvent* e) const;

    /**
     * @brief Opens the node-creation menu at the pointer over the node graph that holds the viewer
     * node, for the graph's selection, as Tab does in the node graph.
     **/
    void launchTabMenu();

private:
    // The overlay node's frame and position for a pointer event at pos, and whether a hold sets
    // that frame; false when the event must not reach it.
    // pending is set when the event cannot reach it only because its pen map is preparing.
    bool overlayTimeAndPosition(const NodePtr& node, const QPointF& pos, double* time, bool* held, QPointF* transformPos, bool keepBehind = false, bool* pending = nullptr);

    // The overlay node's frame for an event without a position, and whether a hold sets it;
    // editable refuses a retimed overlay.
    bool overlayTime(const NodePtr& node, bool editable, double* time, bool* held);

    bool notifyOverlaysPenDown_internal(const NodePtr& node, const RenderScale& renderScale, PenType pen, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, bool* pending);

    // Offers a press the overlays taking pen events declined to node, drawn while another node
    // holds its viewer slot, through node's own map, where it picks something node draws.
    bool notifyFallThroughOverlayPenDown(const NodePtr& node, const RenderScale& renderScale, PenType pen, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, Qt::KeyboardModifiers modifiers, bool* pending);

    // Runs the press dispatch; with replaying, a press still pending is reported in held and
    // pendingNode rather than starting a hold. With passOnAfter, only the overlays after it are
    // offered the press, and one whose map is pending declines it.
    bool dispatchOverlaysPenDown(const RenderScale& renderScale, PenType pen, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, Qt::KeyboardModifiers modifiers, bool replaying, const NodePtr& passOnAfter, bool* held, NodePtr* pendingNode);

    // Starts holding a press for node's pen map.
    void holdOverlayPress(const NodePtr& node, PenType pen, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, Qt::KeyboardModifiers modifiers);

    // Makes node the overlay the held press waits for, re-checked when its legs' maps change.
    void watchHeldPressNode(const NodePtr& node);

    // Re-checks the held press's map and replays or drops the gesture as the hold decides.
    void recheckHeldPenPress();

    // Ends the hold's re-checks and the pen-down the held press set.
    void endHeldPenPress(bool endPenDown);

    // fellThrough sends the motion to node even while another node holds its viewer slot.
    bool notifyOverlaysPenMotion_internal(const NodePtr& node, const RenderScale& renderScale, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, bool fellThrough = false);
    bool notifyOverlaysKeyDown_internal(const NodePtr& node, const RenderScale & renderScale, Key k,
                                        KeyboardModifiers km, Qt::Key qKey, const Qt::KeyboardModifiers& mods);

    KnobIPtr findNodeViewerContextShortcut(const NodePtr& node, Qt::Key qKey, const Qt::KeyboardModifiers& mods,
                                           NodeViewerContextPtr* contextOut);

    bool checkNodeViewerContextShortcuts(const NodePtr& node, Qt::Key qKey, const Qt::KeyboardModifiers& mods);

    bool notifyOverlaysKeyRepeat_internal(const NodePtr& node, const RenderScale & renderScale, Key k,
                                          KeyboardModifiers km, Qt::Key qKey, const Qt::KeyboardModifiers& mods);

public:
    /**
     * @brief Runs apply, which sets knobs of the viewer node, as one entry of the project's undo
     * history. Edits carrying the same non-zero gestureKey (one drag) fold into one entry.
     **/
    void editViewerKnobs(const QString& text, const std::function<void()>& apply, quint64 gestureKey = 0);

    // Whether a plain left drag in the viewer turns the shader view's lights: a lit shader node is shown.
    bool canDragShaderLights() const WARN_UNUSED_RETURN;
    // Starts a drag of the shader view's lights from their current values; its edits are one undo entry.
    void beginShaderLightsDrag();
    /**
     * @brief Sets Light Rotation and Light Tilt from their values at the drag's start, by the pointer's
     * travel since the press in widget pixels: right turns the lights, down tilts them, Tilt clamped to ±90.
     **/
    void dragShaderLights(double dx, double dy);
    // Closes the drag's undo entry and turns its draft rendering off; does nothing with no drag open.
    void endShaderLightsDrag();
    // Sets Light Rotation and Light Tilt to 0 as one undo entry, or leaves them when both already are.
    void resetShaderLights();

    // Undoable writes of a wipe handle or RoI drag to the viewer node's knobs.
    void commitWipeControls(const QPointF& center, double mixAmount, double angle);
    void commitUserRoI(const RectD& roi);

    // Sets the wipe handle on the viewer node's knobs without an undo entry.
    void setWipeControls(const QPointF& center, double mixAmount, double angle);

    // The setters below set the viewer node's knobs directly, without an undo entry, the way any
    // caller other than a toolbar widget changes the viewer.
    bool isClippedToProject() const;

    /**
     * @brief The display, view and look shown in the menus; look is empty for "None".
     **/
    void getDisplayTransform(std::string* display, std::string* view, std::string* look) const;

    void setUserRoIEnabled(bool b);

    void setUserRoI(const RectD & r);

    void setClipToProject(bool b);

    void setFullFrameProcessing(bool fullFrame);

    bool isFullFrameProcessingEnabled() const;

    /**
     * @brief Sets the display, view and look. A name the config lacks is kept and shown as
     * missing while the viewer renders with the fallback of ViewerInstance::getResolvedDisplayTransform().
     **/
    void setDisplayTransform(const std::string& display, const std::string& view, const std::string& look);

    void setGain(double d);

    double getGain() const;

    void setGamma(double gamma);

    double getGamma() const;

    static std::string getChannelsString(DisplayChannelsEnum c);
    std::string getChannelsString() const;

    DisplayChannelsEnum getChannels() const;

    void setChannels(const std::string & channelsStr);

private:
    // An undoable edit of the display channels.
    void setDisplayChannels(int index, bool setBothInputs);

    // Writes the display channels knobs, inside an edit.
    void writeDisplayChannels(int index, bool setBothInputs);

    /**
     * @brief Switches the display channels to A when the chosen layer (or colour view) has a
     * single channel, and back to RGB when leaving such a layer if the switch to A was automatic.
     * Writes the knobs, inside an edit.
     **/
    void autoSwitchDisplayChannelsForLayer(const ImageLayerDesc& chosen);

    void setGainFromToolbar(double fstop, quint64 gestureKey);
    void setGammaFromToolbar(double gamma, quint64 gestureKey);

    void writeUserRoIKnobs(const RectD& r);

public:
    void setMipmapLevel(unsigned int level);

    unsigned int getMipmapLevel() const;

    void setRenderScaleActivated(bool act);

    bool getRenderScaleActivated() const;

    void setZoomOrPannedSinceLastFit(bool enabled);

    bool getZoomOrPannedSinceLastFit() const;

    /**
     * @brief Creates a new viewer interface context for this node. This is not shared among viewers.
     **/
    void createNodeViewerInterface(const NodeGuiPtr& n);

    /**
     * @brief Set the current viewer interface for a given plug-in to be the one of the given node
     **/
    void setPluginViewerInterface(const NodeGuiPtr& n);

    /**
     * @brief Removes the interface associated to the given node.
     * @param permanently The interface is destroyed instead of being hidden
     * @param setAnotherFromSamePlugin If true, if another node of the same plug-in is a candidate for a viewer interface, it will replace the existing
     * viewer interface for this plug-in
     **/
    void removeNodeViewerInterface(const NodeGuiPtr& n, bool permanently, bool setAnotherFromSamePlugin);

    /**
     * @brief Get the list of all nodes that have a user interface created on this viewer (but not necessarily displayed)
     * and a list for each plug-in of the active node.
     **/
    void getNodesViewerInterface(std::list<NodeGuiPtr>* nodesWithUI,
                                 std::list<NodeGuiPtr>* perPluginActiveUI) const;

    /**
     * @brief Called to refresh the current selected tool on the toolbar
     **/
    void updateSelectedToolForNode(const QString& toolID, const NodeGuiPtr& node);

    /**
     * @brief The frame a hold shows node's overlay at, for its toolbar buttons to act at; false
     * when the overlay is hidden or not held.
     **/
    bool heldOverlayTimeOf(const NodePtr& node, double* time);

    ViewerCompositingOperatorEnum getCompositingOperator() const;

    ViewerCompositingOperatorEnum getCompositingOperatorPrevious() const;

    void setCompositingOperator(ViewerCompositingOperatorEnum op);

    bool isFPSLocked() const;

    void connectToViewerCache();

    void disconnectFromViewerCache();

    void clearTimelineCacheLine();

    void refreshTimelineCacheLineIfStale();

    bool isInfobarVisible() const;
    bool isTopToolbarVisible() const;
    bool isPlayerVisible() const;
    bool isTimelineVisible() const;
    bool isLeftToolbarVisible() const;
    bool isRightToolbarVisible() const;

    ///Not MT-safe
    void setAsFileDialogViewer();
    bool isFileDialogViewer() const;

    void setCustomTimeline(const TimeLinePtr& timeline);
    TimeLinePtr getTimeLine() const;

    bool isCheckerboardEnabled() const;
    void setCheckerboardEnabled(bool enabled);

    double getDesiredFps() const;
    void setDesiredFps(double fps);

    /// Called by ViewerGL when the image changes to refresh the info bar. A non-empty kindLabel
    ///("RAW mosaic") replaces the layer and depth.
    void setImageFormat(int textureIndex, const ImageLayerDesc& components, ImageBitDepthEnum depth, const QString& kindLabel = QString());

    void redrawGLWidgets();

    void getTimelineBounds(int* left, int* right) const;

    void setTimelineBounds(int left, int right);

    void centerOn(SequenceTime left, SequenceTime right);

    ///Calls setTimelineBounds + set the frame range line edit
    void setFrameRange(int left, int right);

    void setFrameRangeEdited(bool edited);

    void setPlaybackMode(PlaybackModeEnum mode);

    PlaybackModeEnum getPlaybackMode() const;

    /**
     * @brief Relists the layer and alpha channel menus from the inputs' layers at this viewer's
     * current frame and view and shows the viewer node's layer and alpha channel in them. One the
     * inputs lack shows as an unlisted entry; the knobs are never written.
     **/
    void refreshLayerAndAlphaChannelComboBox();

    // Same, at the given frame of this viewer's timeline.
    void refreshLayerAndAlphaChannelComboBoxAtTime(double time);

    void setProjection(double zoomLeft, double zoomBottom, double zoomFactor, double zoomAspectRatio);

    bool isViewersSynchroEnabled() const;

    void synchronizeOtherViewersProjection();

    void centerOn_tripleSync(SequenceTime left, SequenceTime right);

    void zoomIn();
    void zoomOut();

    void refresh(bool enableRenderStats);

    void connectToInput(int inputNb, bool isASide);
    void connectToAInput(int inputNb);
    void connectToBInput(int inputNb);

    bool isPickerEnabled() const;
    void setPickerEnabled(bool enabled);

    void onMousePressCalledInViewer();

    void updateViewsMenu(const std::vector<std::string>& viewNames);

    void getActiveInputs(int* a, int* b) const;

    /**
     * @brief Shows catalogue snapshots as the A and B sides in one undoable edit. An empty id leaves
     * that side as it is. Setting B turns the wipe on when no operator is chosen.
     **/
    void setSnapshotSides(const std::string& a, const std::string& b);

    // Shows nothing on the B side, input or snapshot.
    void stopComparing();

    /**
     * @brief Stops showing a catalogue snapshot on side (0 for A, 1 for B, -1 for both) in one
     * undoable edit. For both sides the compositing operator, a wipe say, is turned off too, so
     * the viewer shows the live input alone.
     **/
    void showLiveInput(int side);

    /**
     * @brief Shows input inputNb on a side as setActiveInputAndRefresh() does. The snapshot that
     * side stops showing is cleared as an undoable edit first.
     **/
    void showActiveInput(int inputNb, bool isASide);

    void setViewerPaused(bool paused, bool allInputs);

    void toggleViewerPauseMode(bool allInputs);

    bool isViewerPaused(int texIndex) const;

    void setInfoBarAndViewerResolution(const RectI& rect, const RectD& canonicalRect, double par, int texIndex);

Q_SIGNALS:

    // The tab switched between the scene view and the 2D viewer.
    void sceneViewChanged();

    // The scene view shows another node, or none, as its input was reconnected or disconnected.
    void sceneViewedNodeChanged();

public Q_SLOTS:

    // Shows the scene view or the 2D viewer, whichever the active input's data kind needs, and
    // makes wipe unavailable while either input is a scene.
    void onActiveInputDataKindChanged();

    // Hands the scene the viewer evaluated for textureIndex to the scene view.
    void onSceneEvaluated(int textureIndex);

    void onPauseViewerButtonClicked(bool clicked);

    void onPlaybackInButtonClicked();
    void onPlaybackOutButtonClicked();
    void onPlaybackInSpinboxValueChanged(double value);
    void onPlaybackOutSpinboxValueChanged(double value);

    void onZoomComboboxCurrentIndexChanged(int index);

    void toggleStartForward();
    void toggleStartBackward();

    void startPause(bool);
    void abortRendering(bool keepOldestRender = true);
    void startBackward(bool);
    void previousFrame();
    void nextFrame();
    void previousIncrement();
    void nextIncrement();
    void firstFrame();
    void lastFrame();
    void centerViewer();
    void togglePlaybackMode();
    void onViewerChannelsChanged(int);
    void onFullFrameButtonToggle(bool);
    void onAutoProxyButtonToggle(bool);
    void onClipToProjectButtonToggle(bool);
    void onTimeLineTimeChanged(SequenceTime time, int);
    void onCurrentTimeSpinBoxChanged(double);
    /*Updates the comboBox according to the real zoomFactor. Value is in % */
    void updateZoomComboBox(int value);

    void onRenderScaleComboIndexChanged(int index);

    /*makes the viewer black*/
    void disconnectViewer();

    void refresh();

    void onViewsComboboxChanged(int index);

    void onEnableViewerRoIButtonToggle(bool);

    void onCreateNewRoIPressed();

    void onRenderScaleButtonClicked(bool checked);

    void onDisplayTransformComboBoxChanged(int index);

    void onProjectColorConfigChanged();

    void onCompositingOperatorIndexChanged(int index);

    void onFirstInputMenuChanged(int menuIndex);

    void onSecondInputMenuChanged(int menuIndex);

    void switchInputAAndB();

    /// index is an input of the Viewer, or -1 for none.
    void setInputA(int index);

    void setInputB(int index);

    void onActiveInputsChanged();

    void onInputNameChanged(int inputNb, const QString & name);

    void onInputChanged(int inputNb);

    void onCanSetFPSClicked(bool toggled);
    void onCanSetFPSLabelClicked(bool toggled);
    void setFPSLocked(bool fpsLocked);

    void onTimelineBoundariesChanged(SequenceTime, SequenceTime);

    void setLeftToolbarVisible(bool visible);
    void setRightToolbarVisible(bool visible);
    void setTopToolbarVisible(bool visible);
    void setPlayerVisible(bool visible);
    void setTimelineVisible(bool visible);
    void setInfobarVisible(bool visible);


    void toggleInfobarVisbility();
    void togglePlayerVisibility();
    void toggleTimelineVisibility();
    void toggleLeftToolbarVisiblity();
    void toggleRightToolbarVisibility();
    void toggleTopToolbarVisibility();

    void showAllToolbars();
    void hideAllToolbars();

    void onCheckerboardButtonClicked();

    void onMapSiblingOverlaysButtonClicked(bool mapped);

    void onPickerButtonClicked(bool);

    void onView3DButtonClicked(bool checked);

    void onSpinboxFpsChanged(double fps);

    void onEngineStopped();
    void onEngineStarted(bool forward);
    void showPausedFrameOnceStopped();

    void onSetDownPlaybackButtonsTimeout();

    void onViewerStaleChanged(bool stale);
    void onSceneOutOfDateChanged(bool outOfDate);
    // A newer image reached the shown view while it stays stale: the cue's delay starts again.
    void onViewerStaleProgressed();
    void onSceneProgressed();
    // Feeds the timing the viewer's staleness, or'ed with the 3D view's while it is shown.
    void applyStaleCueInput();

    /**
     * @brief Gathers the overlays of the nodes whose images reach the shown scene's surfaces, maps
     * them onto the surfaces off this thread and hands the 3D view those mapped so far.
     **/
    void refreshSceneOverlays();
    void onStaleCueTimeout();
    // Pushes the timing's visibility to the selected style and re-arms the timer at its next deadline.
    void refreshStaleCue();

    void refreshViewerRenderingState();

    void setTurboButtonDown(bool down);

    void onClipPreferencesChanged();

    void onAvailableComponentsChanged();

    void onInternalNodeLabelChanged(const QString& name);
    void onInternalNodeScriptNameChanged(const QString& name);

    void onAlphaChannelComboChanged(int index);
    void onLayerComboChanged(int index);

    void onGammaToggled(bool clicked);

    void onGammaSliderValueChanged(double value);

    void onGammaSpinBoxValueChanged(double value);

    void onGainToggled(bool clicked);

    void onGainSliderChanged(double v);

    void onGainSpinBoxValueChanged(double value);

    void onGammaSliderEditingFinished(bool hasMovedOnce);
    void onGainSliderEditingFinished(bool hasMovedOnce);

    void onSyncViewersButtonPressed(bool clicked);

    void onRenderStatsAvailable(int time, ViewIdx view, double wallTime, const RenderStatsMap& stats);

    void nextLayer();
    void previousLayer();

    void previousView();
    void nextView();

    void toggleTripleSync(bool toggled);

public:
    // The checkable Tool Bar, Display Bar and Top Bar actions, which show the 3D view's bars.
    QList<QAction*> getViewerBarToggleActions() const;

private Q_SLOTS:

    void onViewerKnobValueChanged(ViewSpec view, int dimension, int reason);

    void onProjectLoaded();

    void onMaxSamplesBoxChanged(double value);

    void onRefinementPausedButtonClicked(bool paused);

    void onRenderEverythingButtonClicked(bool on);

    void onRenderRegionButtonClicked(bool on);

    // Shows the 3D view's bars as the view kind and the user's bar flags ask, and the top bar's
    // progressive controls only for a progressive renderer.
    void refreshSceneRenderRow();

    void refreshRefineSamplesLabel();

    // Records the bar flags of the current view kind from the toggle actions and saves them.
    void onViewerBarToggled();
    void onApplyCameraExposureButtonClicked(bool apply);

    // Shows the camera exposure the 3D view read last, and whether there is one to apply.
    void refreshCameraExposureControls();

private:
    // Renders the timeline's frame in this tab if it is not playing or doing partial updates and shows another.
    // Unless afterAbort, a current-frame render still running is taken to bring the frame.
    void renderTimelineFrameIfStale(bool afterAbort);
    // Drops every viewer's pending return to its paused frame, as playback starts again.
    void forgetPausedFrames();

    // Takes the bar flags the viewer node was loaded with.
    void loadViewerBars();
    // Checks the bar toggle actions from the flags of the current view kind.
    void refreshViewerBarActions();
    // Adds the bar toggles and the geometry display toggles to the 3D view's context menu.
    void extendSceneContextMenu(QMenu* menu);
    // Builds the 3D view and its tools, hidden, unless they exist.
    void createSceneViewport();
    /**
     * @brief Once the layout has run, asks the nearest vertical splitter holding this tab for the
     * height the shown side bars need to list every button, so a pane the user never sized opens
     * with them unfolded. Waits for the tab to be shown if it is not.
     **/
    void requestRoomForSceneBars();
    void makeRoomForSceneBars();

    // Shows the viewer node's knobs in the widgets and in the GL viewer, with no widget signal.
    void refreshFromViewerKnob(const std::string& name);
    void refreshAllFromViewerKnobs();
    void refreshColorControlsFromKnobs();
    void refreshCompositingOperatorFromKnob();
    void refreshInputMenusFromKnobs();
    void refreshFpsFromKnobs();
    void refreshFrameRangeFromKnobs();
    void refreshProcessingButtonsFromKnobs();
    void refreshWipeAndRoIFromKnobs();
    void refreshViewsMenuFromKnob();
    // Also hands Max Samples and Refinement Paused to the scene view.
    void refreshSceneRenderFromKnobs();
    void refreshMapSiblingOverlaysFromKnob();

    // Checked and enabled from the viewer's effective display and whether input A can switch.
    void refreshView3DButton();

    // The top bar's plate controls from the Plate Enabled, Plate Input and Plate Opacity knobs.
    void refreshPlateControls();

    // Builds the shader view row, hidden, and wires its controls to the viewer's knobs.
    void createShaderViewRow();
    /**
     * @brief Shows the shader view row while input A is a shader node, with its controls from the
     * viewer's knobs: Renderer enabled for a MaterialX node, Environment and the light controls for a
     * lit one.
     **/
    void refreshShaderViewRow();
    // Opens a file dialog for the Environment knob.
    void browseShaderViewEnvironment();
    // The Viewer Process toggle's state, enabled state and tooltip from the viewer's Viewer Process knobs.
    void refreshViewerProcessButton();

    // The fps playback runs at: the input's or the project's while the fps is locked.
    double getLockedFps() const;

    /**
     * @brief Hands the scene the viewer last evaluated for A to the scene view at @p frame. With
     * @p onlyNewGeometry, geometry is handed over only when the viewer has geometry evaluated at
     * @p frame it has not shown yet, so the frames playback evaluates ahead wait for the timeline.
     **/
    void showEvaluatedScene(int frame,
                            bool onlyNewGeometry);

    void abortViewersAndRefresh();

    /**
     * @brief Refills the Display/View/Look menus from the project's config and shows the viewer
     * node's names: an empty one as the name the viewer resolves it to, one the config lacks as
     * an unlisted entry. Emits no signal.
     **/
    void refreshDisplayTransformMenus();

    // The input index whose menu entry reads text, -1 for none.
    int inputForMenuIndex(int menuIndex) const;
    int menuIndexForInput(int inputNb) const;
    // The catalogue snapshots follow the inputs in the A/B menus.
    std::string snapshotForMenuIndex(int menuIndex) const;
    int menuIndexForSnapshot(const std::string& entryId) const;
    void bindCatalogueMenus();
    void refreshSnapshotMenuEntries();
    void rebuildInputMenus();

    // Gives the scene viewport the menus' display and view, as the GL viewer has them.
    void refreshSceneDisplayTransform();

    void editFrameRange(const QString& text, int first, int last, quint64 gestureKey);

    // Writes the RoI enable knob; an RoI never set takes the one the viewer draws.
    void writeUserRoIEnabled(bool enabled);

    void onPickerButtonClickedInternal(ViewerTab* caller, bool);

    void manageTimelineSlot(bool disconnectPrevious, const TimeLinePtr& timeline);

    void manageSlotsForInfoWidget(int textureIndex, bool connect);

    virtual bool eventFilter(QObject *target, QEvent* e) OVERRIDE FINAL;
    virtual bool event(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual QSize minimumSizeHint() const OVERRIDE FINAL;
    virtual QSize sizeHint() const OVERRIDE FINAL;
    std::unique_ptr<ViewerTabPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VIEWERTAB_H
