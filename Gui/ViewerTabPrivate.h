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

#ifndef Gui_ViewerTabPrivate_h
#define Gui_ViewerTabPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QElapsedTimer>
#include <QMutex>
#include <QPointF>
#include <QTimer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

class QAction;

#include "Global/Enums.h"

#include "Engine/EngineFwd.h"
#include "Engine/Knob.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayPath.h"
#include "Engine/OverlaySurfaceDraw.h"
#include "Engine/ScenePayload.h"
#include "Engine/UndoGesture.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Serialization/NodeSerialization.h"

#include "Gui/ComboBox.h"
#include "Gui/GuiFwd.h"
#include "Gui/HeldOverlayPress.h"
#include "Gui/NodeViewerContext.h"
#include "Gui/ViewerStaleCueTiming.h"

NATRON_NAMESPACE_ENTER

class RenderCatalogue;

namespace SceneSelectionActions {
class ReselectSession;
}

class SceneBreadcrumbBar;
class SceneDisplayBar;
class SceneToolBar;
class SceneTopBar;
class SceneViewport;

// A held overlay is drawn and edited at the held frame, so getCurrentTime(), which knob reads and
// auto-keying use, must answer that frame during its draw and events. Any other overlay is left on
// the timeline's time, whatever time its handlers are passed.
class HeldOverlayTimeScope {
public:
    HeldOverlayTimeScope(EffectInstance* effect, bool held, double time, ViewIdx view);
    ~HeldOverlayTimeScope();

    HeldOverlayTimeScope(const HeldOverlayTimeScope&) = delete;
    HeldOverlayTimeScope& operator=(const HeldOverlayTimeScope&) = delete;

private:
    struct Scope;
    std::unique_ptr<Scope> _scope;
};

struct ViewerTabPrivate
{
    struct InputName
    {
        QString name;
        NodeWPtr input;
    };

    typedef std::map<int, InputName> InputNamesMap;

    ViewerTab* publicInterface;

    /*OpenGL viewer*/
    ViewerGL* viewer;
    QWidget* viewerContainer;
    QHBoxLayout* viewerLayout;
    QWidget* viewerSubContainer;
    QVBoxLayout* viewerSubContainerLayout;
    // Beside viewer in viewerSubContainerLayout; one of the two is visible.
    SceneViewport* sceneViewport;
    // Above sceneViewport, shown and hidden with it.
    SceneBreadcrumbBar* sceneBreadcrumbBar;
    // The node the scene view last showed: loads asked for on another node's scene are dropped.
    NodeWPtr sceneLoadsNode;
    bool sceneCookErrorShown = false;
    // The node the scene view last showed, for sceneViewedNodeChanged().
    NodeWPtr sceneViewedNode;
    // The scene last handed to sceneViewport, empty after an error or a clear.
    ScenePayload sceneHandedOver;
    // Reselect for the scene view; null until the scene view exists.
    std::shared_ptr<SceneSelectionActions::ReselectSession> reselect;
    // Over sceneViewport's top-left corner; null until the scene view exists.
    GeoGroupList* groupList = nullptr;
    QVBoxLayout* mainLayout;

    /*Viewer Settings*/
    QWidget *firstSettingsRow, *secondSettingsRow;
    // The 3D view's bars: tools on the left, display on the right, menus and render controls on top.
    SceneToolBar* sceneToolBar;
    SceneDisplayBar* sceneDisplayBar;
    SceneTopBar* sceneTopBar;
    // The side bars were shown and their room has not been asked for yet.
    bool sceneBarsRoomPending;
    // The top bar's progressive render controls, kept here for the slots that read them.
    SpinBox* maxSamplesBox;
    Button* refinementPausedButton;
    Button* renderEverythingButton;
    Button* renderRegionButton;
    Label* refineSamplesLabel;
    // Under the second row, shown while input A is a shader node; its widgets are named by the knobs they show.
    QWidget* shaderViewRow = nullptr;
    ComboBox* shaderViewShape = nullptr;
    Label* shaderViewRendererLabel = nullptr;
    ComboBox* shaderViewRenderer = nullptr;
    ComboBox* shaderViewResolution = nullptr;
    SpinBox* shaderViewSamples = nullptr;
    SpinBox* shaderViewUdimTile = nullptr;
    QCheckBox* shaderViewUdimAll = nullptr;
    // Says UDIM All applies to the Tile, while it is on with another shape.
    Label* shaderViewUdimNote = nullptr;
    SpinBox* shaderViewSize = nullptr;
    Label* shaderViewEnvironmentLabel = nullptr;
    LineEdit* shaderViewEnvironment = nullptr;
    Button* shaderViewEnvironmentBrowse = nullptr;
    Label* shaderViewRotationLabel = nullptr;
    SpinBox* shaderViewRotation = nullptr;
    Label* shaderViewTiltLabel = nullptr;
    SpinBox* shaderViewTilt = nullptr;
    Button* shaderViewResetLights = nullptr;
    // Whether a plain drag turns the lights, as the shader view row last showed.
    bool shaderLightsDraggable = false;
    // A drag of the shader view's lights in the viewer: its undo gesture, whether it turned draft
    // rendering on, and the values it started from.
    UndoGesture shaderLightsGesture;
    bool shaderLightsDraft = false;
    double shaderLightsRotationOnPress = 0.;
    double shaderLightsTiltOnPress = 0.;
    // Which bars the user shows, saved with the viewer; the 2D flags apply while it shows an image.
    Serialization::ViewerBarsSerialization bars;
    QAction* toggleToolBarAction;
    QAction* toggleDisplayBarAction;
    QAction* toggleTopBarAction;

    /*1st row*/
    //ComboBox* viewerLayers;
    ComboBox* layerChoice;
    ComboBox* alphaChannelChoice;
    // The time and view the layer menus were last listed at, so that a menu index picked later
    // maps into the same list even if the timeline moved meanwhile.
    double layerMenuTime;
    ViewIdx layerMenuView;
    ChannelsComboBox* viewerChannels;
    bool viewerChannelsAutoswitchedToAlpha;
    ComboBox* zoomCombobox;
    Button* syncViewerButton;
    Button* centerViewerButton;
    Button* clipToProjectFormatButton;
    Button* fullFrameProcessingButton;
    Button* enableViewerRoI;
    Button* refreshButton;
    Button* pauseButton;
    QIcon iconRefreshOff, iconRefreshOn;
    Button* activateRenderScale;
    ComboBox* renderScaleCombo;
    Button* autoProxyButton;
    Label* firstInputLabel;
    ComboBox* firstInputImage;
    Label* compositingOperatorLabel;
    ComboBox* compositingOperator;
    Label* secondInputLabel;
    ComboBox* secondInputImage;

    /*2nd row*/
    Button* toggleGainButton;
    SpinBox* gainBox;
    ScaleSliderQWidget* gainSlider;
    // Apply Camera Exposure, and the exposure of the camera the 3D view looks through.
    Button* applyCameraExposureButton;
    Label* cameraExposureLabel;
    SpinBox* gammaBox;
    Button* toggleGammaButton;
    ScaleSliderQWidget* gammaSlider;
    ComboBox* viewerDisplay;
    ComboBox* viewerView;
    ComboBox* viewerLook; // item 0 is "None"
    Button* viewerProcessButton;
    bool populatingDisplayTransform; // set while the three menus above are refilled, so their signals are ignored
    ProjectColorManagementPtr colorManagement;
    int configChangedCallbackId;
    Button* checkerboardButton;
    Button* mapSiblingOverlaysButton;
    Button* pickerButton;
    Button* view3DButton = NULL;
    ComboBox* viewsComboBox;
    // The bar shows and hides its widgets itself, so the views box leaves it through this.
    QAction* viewsComboStandIn;
    /*Info*/
    InfoViewerWidget* infoWidget[2];


    /*TimeLine buttons*/
    QWidget* playerButtonsContainer;
    SpinBox* currentFrameBox;
    Button* firstFrame_Button;
    Button* previousKeyFrame_Button;
    Button* play_Backward_Button;
    Button* previousFrame_Button;
    Button* nextFrame_Button;
    Button* play_Forward_Button;
    Button* nextKeyFrame_Button;
    Button* lastFrame_Button;
    Button* previousIncrement_Button;
    SpinBox* incrementSpinBox;
    Button* nextIncrement_Button;
    Button* playbackMode_Button;
    Button* playBackInputButton;
    SpinBox* playBackInputSpinbox;
    Button* playBackOutputButton;
    SpinBox* playBackOutputSpinbox;
    mutable QMutex playbackModeMutex;
    PlaybackModeEnum playbackMode;
    Button* tripleSyncButton;
    QCheckBox* canEditFpsBox;
    ClickableLabel* canEditFpsLabel;
    SpinBox* fpsBox;
    ComboBox* timeFormat;
    Button* turboButton;
    QTimer mustSetUpPlaybackButtonsTimer;
    // The timeline frame this tab's playback was paused on, until it has stopped and shows that frame.
    std::optional<int> pausedFrame;

    ViewerStaleCueTiming staleCueTiming;
    // The inputs applyStaleCueInput() combines: the viewer node's last staleChanged() and the 3D
    // view's last outOfDateChanged().
    bool viewerNodeStale = false;
    bool sceneOutOfDate = false;
    // Fires at the timing's next deadline; never runs while the stale cue style is Off.
    QTimer staleCueTimer;
    QElapsedTimer staleCueClock;

    /*frame seeker*/
    TimeLineGui* timeLineGui;
    // Open while the timeline's bounds are dragged, so the drag is one undo entry.
    UndoGesture timelineBoundsGesture;

    // This is all nodes that have a viewer context
    typedef std::map<NodeGuiWPtr, NodeViewerContextPtr, std::owner_less<NodeGuiWPtr>> NodeViewerContextsMap;
    NodeViewerContextsMap nodesContext;

    /*
       Tells for a given viewer slot (see getViewerSlot()), which nodes is currently activated in the viewer interface
     */
    struct PluginViewerContext
    {
        std::string slot;
        NodeGuiWPtr currentNode;
        NodeViewerContextPtr currentContext;
    };


    // This is the current active context for each plug-in
    // We don't use a map because we need to retain the insertion order for each plug-in
    std::list<PluginViewerContext> currentNodeContext;
    InputNamesMap inputNamesMap;
    // The catalogue entries with an image, listed in the A/B menus after the inputs: id and name.
    std::vector<std::pair<std::string, QString>> menuSnapshots;
    std::weak_ptr<RenderCatalogue> menuCatalogue;
    // The last operator other than None, which toggling the wipe brings back.
    ViewerCompositingOperatorEnum compOperatorPrevious;
    ViewerInstance* viewerNode; // < pointer to the internal node
    QMetaObject::Connection projectLoadedConnection;
    mutable QMutex visibleToolbarsMutex; //< protects the 4 bool below
    bool infobarVisible;
    bool playerVisible;
    bool timelineVisible;
    bool leftToolbarVisible;
    bool rightToolbarVisible;
    bool topToolbarVisible;
    bool isFileDialogViewer;
    // The fps playback runs at: the desiredFps knob, or the input's or project's while locked.
    mutable QMutex fpsMutex;
    double fps;

    bool hasPenDown;
    bool hasCaughtPenMotionWhileDragging;

    // The overlay that took the last pen-down and where it was then: it gets the pen-up even if
    // the drag hid it.
    NodeWPtr penDownOverlay;
    OverlayPathResult penDownPlacement;

    // Whether penDownOverlay took the press from behind another node's viewer slot: it then gets
    // the drag before the slot's holder, and takes the slot at pen up.
    bool penDownFellThrough = false;

    mutable OverlayPathCache overlayPathCache;

    // A press held while the pen map of the overlay it is for prepares, with what it needs to be
    // replayed: the node, the viewer frame and view it was made at, its pen type and modifiers.
    // The timer re-checks the map while a press is held, as do the leg nodes' map signals.
    HeldOverlayPress heldPress;
    NodeWPtr heldPressNode;
    double heldPressTime = 0.;
    int heldPressView = 0;
    PenType heldPressPen = ePenTypeLMB;
    Qt::KeyboardModifiers heldPressModifiers;
    QTimer* heldPressTimer = nullptr;
    std::vector<QMetaObject::Connection> heldPressConnections;
    OverlayPressPath lastPressPath = OverlayPressPath::None;

    // Which pen map placed the pen in the last overlayTimeAndPosition() that succeeded; Direct
    // when it needed none.
    OverlayPressPath penPlacedBy = OverlayPressPath::Direct;

    // Per overlay node placed through a non-linear chain, where the pen last mapped back to: the
    // seeds and fold choice for the next event, the position held while a drag is unmappable, the
    // pixel scale handed to key events, and the legs last prepared for the pen.
    struct PenInverse {
        // The last mapping, at time and view.
        bool valid = false;
        double time = 0.;
        int view = 0;
        Point position;
        std::vector<Point> seeds;
        bool hasPixelScale = false;
        double pixelScaleX = 1.;
        double pixelScaleY = 1.;
        // The current drag mapped at least once, so its position stands in while the pen is unmappable.
        bool dragMapped = false;
        // The chain last asked to prepare for the pen, and the legs last found prepared.
        OverlayPointMap::OverlayMapChain requested;
        OverlayPointMap::OverlayMapChain preparedChain;
        OverlayPointMap::PreparedOverlayMapChainConstPtr forward;
        OverlayPointMap::PreparedOverlayMapChainConstPtr inverse;
        double preparedTime = 0.;
        int preparedView = 0;
    };
    std::map<NodeWPtr, PenInverse, std::owner_less<NodeWPtr>> penInverses;

    // Per overlay node drawn through a scene, the last surface path found prepared, which stands in
    // while the path of an edited node prepares, as each edit makes a new one.
    struct HeldSurfacePath {
        OverlayPointMap::PreparedSurfacePathConstPtr path;
        EffectInstanceWPtr consumer;
        EffectInstanceWPtr render;
        double consumerTime = 0.;
        double renderTime = 0.;
        int view = 0;
    };
    mutable std::map<NodeWPtr, HeldSurfacePath, std::owner_less<NodeWPtr>> heldSurfacePaths;

    // While the 3D view is shown, what is gathered of the overlays on its surfaces: one entry per
    // draw list of a node, by the node and the list's place among those it drew.
    QTimer* sceneOverlayTimer = nullptr;
    struct SceneOverlayEntry {
        NodeWPtr node;
        std::unique_ptr<OverlaySurfaceDraw::Mapper> mapper;
        OverlaySurfaceDraw::MappedConstPtr shown;
        OverlayDrawState state;
        bool used = false;
        // What shown lacks is still being mapped.
        bool pending = false;
    };
    std::map<std::pair<const Node*, int>, SceneOverlayEntry> sceneOverlays;
    // What was last handed to the 3D view, so an unchanged gathering hands nothing.
    std::vector<const void*> sceneOverlaysPosted;
    std::vector<float> sceneOverlayColorsPosted;
    bool sceneOverlaysPendingPosted = false;
    // The node whose overlay took the 3D view's drag under way, with its placement and last position.
    NodeWPtr scenePenNode;
    OverlayPathResult scenePenPlacement;
    QPointF scenePenPosition;
    bool scenePenHasScale = false;
    double scenePenScaleX = 1.;
    double scenePenScaleY = 1.;

    /**
     * @brief The surface path of route for node's overlay as prepared, or the one held for node on
     * the same nodes and times. Never prepares on this thread: a missing path is prepared on the
     * pool, and null is returned until one is.
     **/
    OverlayPointMap::PreparedSurfacePathConstPtr surfacePathOf(const NodePtr& node,
                                                               const OverlaySurfaceRoute& route,
                                                               ViewIdx view) const;

    /**
     * @brief Maps pos, in the viewed node's canonical space, back across the surfaces of
     * placement's route into node's overlay space, and sets the viewer's pixel scale override to
     * the local scale there. As mapPenThroughChain(), time is the viewer's frame, a drag's last
     * position stands in while pos is unmappable, and a false return sets pending when the path is
     * still being prepared on the pool or waits on an image.
     **/
    bool mapPenThroughSurface(const NodePtr& node,
                              const OverlayPathResult& placement,
                              double time,
                              ViewIdx view,
                              const QPointF& pos,
                              QPointF* overlayPos,
                              bool* pending);

    // Records a pen mapping of node at time and view, with its pixel scale when hasScale.
    void notePenMapped(const NodePtr& node,
                       double time,
                       ViewIdx view,
                       const Point& position,
                       bool hasScale,
                       double scaleX,
                       double scaleY);

    // The held state of node, or null.
    const PenInverse* penInverseOf(const NodePtr& node) const;

    // A pen press starts a gesture: no position of an earlier one is held into it.
    void beginPenGesture();

    void endPenGesture();

    ViewerTabPrivate(ViewerTab* publicInterface,
                     ViewerInstance* node);

    template <typename K>
    std::shared_ptr<K> viewerKnob(const char* name) const
    {
        return viewerNode ? viewerNode->getKnobByNameAndType<K>(name) : std::shared_ptr<K>();
    }

    // A viewer knob's value; T is the knob's value type (an int for a choice).
    template <typename T>
    T viewerValue(const char* name,
                  const T& fallback,
                  int dimension = 0) const
    {
        std::shared_ptr<Knob<T>> knob = viewerKnob<Knob<T>>(name);

        return knob ? knob->getValue(dimension) : fallback;
    }

    // Sets a viewer knob unless it already holds value, so an edit that changes nothing emits nothing.
    template <typename T>
    void setViewerValue(const char* name,
                        const T& value,
                        int dimension = 0) const
    {
        std::shared_ptr<Knob<T>> knob = viewerKnob<Knob<T>>(name);

        if (knob && (knob->getValue(dimension) != value)) {
            knob->setValue(value, ViewSpec::all(), dimension);
        }
    }

    // Where node's overlay goes in this viewer at the viewer's time.
    OverlayPathResult resolveOverlay(double time,
                                     ViewIdx view,
                                     const NodePtr& node) const;

    /**
     * @brief Maps pos, in the viewed node's canonical space, back through placement's chain into
     * node's overlay space, and sets the viewer's pixel scale override to the chain's local scale
     * there. Never prepares the chain on this thread: legs not prepared yet are prepared on the
     * pool, and the event is unmappable meanwhile. During a drag that mapped, the drag's last
     * position stands in while pos is unmappable; otherwise false, with pending set when the
     * reason is a map still preparing rather than pos lying outside it.
     **/
    bool mapPenThroughChain(const NodePtr& node,
                            const OverlayPathResult& placement,
                            double time,
                            ViewIdx view,
                            const QPointF& pos,
                            QPointF* overlayPos,
                            bool* pending = nullptr);

    void getComponentsAvailabel(double time, ViewIdx view, std::set<ImageLayerDesc>* comps) const;

    // The (time, view) menus the layer and alpha combos are built from. layerViews expands the
    // storage colour plane to every colour view it presents; channelViews collapses it to the
    // one view matching its layout, so the alpha menu lists each colour channel once (either
    // may be null). storageColorLayer is the one storage colour entry a chosen colour view maps
    // back to before it reaches the viewer node (getNoneComponents() if no input carries a
    // colour plane; may be null).
    void getLayerViewsAvailabelAtTime(double time, ViewIdx view, std::list<ImageLayerDesc>* layerViews, std::list<ImageLayerDesc>* channelViews, ImageLayerDesc* storageColorLayer) const;

    // The viewer tool slot a node's interface occupies: one slot shared by every curve host (any
    // node whose EffectInstance::getCurveContextKind() is not None), else one per plug-in ID.
    static std::string getViewerSlot(const NodePtr& node);

    std::list<PluginViewerContext>::iterator findActiveNodeContextForSlot(const std::string& slot);

    // Returns true if this node has a viewer context but it is not active. Pen, key and focus
    // events only go to nodes for which this is false.
    bool hasInactiveNodeViewerContext(const NodePtr& node);

    // Whether the viewer leaves out this node's overlay. A curve host whose slot another curve
    // host owns is still drawn, passively, so its curves stay visible; other nodes are hidden
    // while another node of their slot owns it.
    bool isOverlayHiddenByViewerSlot(const NodePtr& node);
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ViewerTabPrivate_h
