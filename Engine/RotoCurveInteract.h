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

#ifndef Engine_RotoCurveInteract_h
#define Engine_RotoCurveInteract_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QPointF>
#include <QRectF>
#include <QtCore/QCoreApplication>

#include <ofxNatron.h>

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EngineFwd.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayDrawListPen.h"
#include "Engine/RectD.h"
#include "Engine/RenderEndWatch.h"
#include "Engine/RotoDragRenderThrottle.h"
#include "Engine/Transform.h"
#include "Engine/UndoGesture.h"
#include "Engine/ViewportSelection.h"
#include "Global/Enums.h"
#include "Global/KeySymbols.h"

NATRON_NAMESPACE_ENTER

class RotoObjectSelect;
class OverlayDrawListPen;
class ContentHasher;
struct PluginActionShortcut;
class RotoDragUndoCommand;

#define kControlPointMidSize 3
#define kBezierSelectionTolerance 8
#define kControlPointSelectionTolerance 8
#define kXHairSelectedCpsTolerance 8
#define kXHairSelectedCpsBox 8
#define kTangentHandleSelectionTolerance 8
#define kTransformArrowLenght 10
#define kTransformArrowWidth 3
#define kTransformArrowOffsetFromPoint 15

// parameters

// The toolbar
#define kRotoUIParamToolbar "Toolbar"

#define kRotoUIParamSelectionToolButton "SelectionToolButton"
#define kRotoUIParamSelectionToolButtonLabel "Selection Tool Button"

#define kRotoUIParamSelectAllToolButtonAction "SelectAllTool"
#define kRotoUIParamSelectAllToolButtonActionLabel "Select All Tool"
#define kRotoUIParamSelectAllToolButtonActionHint "Everything can be selected and moved"

#define kRotoUIParamSelectPointsToolButtonAction "SelectPointsTool"
#define kRotoUIParamSelectPointsToolButtonActionLabel "Select Points Tool"
#define kRotoUIParamSelectPointsToolButtonActionHint "Works only for the points of the inner shape," \
                                                     " feather points will not be taken into account."

#define kRotoUIParamSelectShapesToolButtonAction "SelectShapesTool"
#define kRotoUIParamSelectShapesToolButtonActionLabel "Select Shapes Tool"
#define kRotoUIParamSelectShapesToolButtonActionHint "Only Shapes may be selected"

#define kRotoUIParamSelectFeatherPointsToolButtonAction "SelectFeatherTool"
#define kRotoUIParamSelectFeatherPointsToolButtonActionLabel "Select Feather Tool"
#define kRotoUIParamSelectFeatherPointsToolButtonActionHint "Only Feather points may be selected"

#define kRotoUIParamEditPointsToolButton "EditPointsToolButton"
#define kRotoUIParamEditPointsToolButtonLabel "Edit Points Tool Button"

#define kRotoUIParamAddPointsToolButtonAction "AddPointsTool"
#define kRotoUIParamAddPointsToolButtonActionLabel "Add Points Tool"
#define kRotoUIParamAddPointsToolButtonActionHint "Add a control point to the shape"

#define kRotoUIParamRemovePointsToolButtonAction "RemovePointsTool"
#define kRotoUIParamRemovePointsToolButtonActionLabel "Remove Points Tool"
#define kRotoUIParamRemovePointsToolButtonActionHint "Remove a control point from the shape"

#define kRotoUIParamCuspPointsToolButtonAction "CuspPointsTool"
#define kRotoUIParamCuspPointsToolButtonActionLabel "Cusp Points Tool"
#define kRotoUIParamCuspPointsToolButtonActionHint "Cusp points on the shape"

#define kRotoUIParamSmoothPointsToolButtonAction "SmoothPointsTool"
#define kRotoUIParamSmoothPointsToolButtonActionLabel "Smooth Points Tool"
#define kRotoUIParamSmoothPointsToolButtonActionHint "Smooth points on the shape"

#define kRotoUIParamOpenCloseCurveToolButtonAction "OpenCloseShapeTool"
#define kRotoUIParamOpenCloseCurveToolButtonActionLabel "Open Close Shape Tool"
#define kRotoUIParamOpenCloseCurveToolButtonActionHint "Open or Close shapes"

#define kRotoUIParamRemoveFeatherToolButtonAction "RemoveFeatherPointTool"
#define kRotoUIParamRemoveFeatherToolButtonActionLabel "Remove Feather Point Tool"
#define kRotoUIParamRemoveFeatherToolButtonActionHint "Remove feather on points"

#define kRotoUIParamBezierEditionToolButton "EditBezierToolButton"
#define kRotoUIParamBezierEditionToolButtonLabel "Edit Bezier Tool Button"

#define kRotoUIParamDrawBezierToolButtonAction "DrawBezierTool"
#define kRotoUIParamDrawBezierToolButtonActionLabel "Draw Bezier Tool"
#define kRotoUIParamDrawBezierToolButtonActionHint "Draw Bezier"

#define kRotoUIParamDrawEllipseToolButtonAction "DrawEllipseTool"
#define kRotoUIParamDrawEllipseToolButtonActionLabel "Draw Ellipse Tool"
#define kRotoUIParamDrawEllipseToolButtonActionHint "Draw Ellipse"

#define kRotoUIParamDrawRectangleToolButtonAction "DrawRectangleTool"
#define kRotoUIParamDrawRectangleToolButtonActionLabel "Draw Rectangle Tool"
#define kRotoUIParamDrawRectangleToolButtonActionHint "Draw Rectangle"

#define kRotoUIParamOpenBezierToolButtonAction "OpenBezierTool"
#define kRotoUIParamOpenBezierToolButtonActionLabel "Open Bezier Tool"
#define kRotoUIParamOpenBezierToolButtonActionHint "Draw an open Bezier. Press Escape or pick another tool to end it"

#define kRotoUIParamPointToolButtonAction "PointTool"
#define kRotoUIParamPointToolButtonActionLabel "Point Tool"
#define kRotoUIParamPointToolButtonActionHint "Each click makes a curve of a single point"

#define kRotoUIParamResetCloneOffset "resetCloneOffset"
#define kRotoUIParamResetCloneOffsetLabel "Reset Clone Offset"
#define kRotoUIParamResetCloneOffsetHint "Reset the transform applied before cloning to identity"

#define kRotoUIParamObjectSelectToolButton "ObjectSelectToolButton"
#define kRotoUIParamObjectSelectToolButtonLabel "Object Select Tool Button"

#define kRotoUIParamObjectSelectToolButtonAction "ObjectSelectTool"
#define kRotoUIParamObjectSelectToolButtonActionLabel "Object Select Tool"
#define kRotoUIParamObjectSelectToolButtonActionHint "Click an object in the Source to outline it with shapes: click adds a point on the object, "                                  \
                                                     "Shift-click a point off it, dragging a box around it (SAM models only). Backspace removes the last prompt, Esc clears them, " \
                                                     "Enter commits the outlines as shapes."
#define kRotoUIParamObjectSelectToolButtonActionNoSourceHint "Connect the Source input to select objects in it."

// The right click menu
#define kRotoUIParamRightClickMenu kNatronOfxParamRightClickMenu
#define kRotoUIParamRightClickMenuLabel "Natron Ofx Param Right Click Menu"

// For all items
#define kRotoUIParamRightClickMenuActionRemoveItems "removeSelectedItems"
#define kRotoUIParamRightClickMenuActionRemoveItemsLabel "Remove Selected Items"

#define kRotoUIParamRightClickMenuActionCuspItems "cuspSelectedItems"
#define kRotoUIParamRightClickMenuActionCuspItemsLabel "Cusp Selected Items"

#define kRotoUIParamRightClickMenuActionSmoothItems "smoothSelectedItems"
#define kRotoUIParamRightClickMenuActionSmoothItemsLabel "Smooth Selected Items"

#define kRotoUIParamRightClickMenuActionRemoveItemsFeather "removeFeather"
#define kRotoUIParamRightClickMenuActionRemoveItemsFeatherLabel "Remove Feather"

#define kRotoUIParamRightClickMenuActionIncreaseFeather "increaseFeather"
#define kRotoUIParamRightClickMenuActionIncreaseFeatherLabel "Increase Feather"
#define kRotoUIParamRightClickMenuActionIncreaseFeatherHint "Moves the feather of the selected points (or of every point of the selected shapes) outwards by 10 screen pixels. The feather tangents grow with it, so a circle's feather stays a circle. Dragging a feather bar does the same; hold Alt while dragging to keep the tangents as they are."

#define kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangents "increaseFeatherKeepTangents"
#define kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangentsLabel "Increase Feather Keep Tangents"
#define kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangentsHint "Moves the feather of the selected points (or of every point of the selected shapes) outwards by 10 screen pixels, leaving the feather tangents as they are"

#define kRotoUIParamRightClickMenuActionLinkToTrack "linkToTrack"
#define kRotoUIParamRightClickMenuActionLinkToTrackLabel "Link To Track"
#define kRotoUIParamRightClickMenuActionLinkToTrackHint "Makes the selected control points follow a track, keeping their offsets from the track at the current frame"

#define kRotoUIParamRightClickMenuActionUnlinkTrack "unlinkTrack"
#define kRotoUIParamRightClickMenuActionUnlinkTrackLabel "Unlink Track"
#define kRotoUIParamRightClickMenuActionUnlinkTrackHint "Stops the selected control points following their track; their own animation applies again"

#define kRotoUIParamRightClickMenuActionUnlinkTrackAndBake "unlinkTrackAndBake"
#define kRotoUIParamRightClickMenuActionUnlinkTrackAndBakeLabel "Unlink Track And Bake"
#define kRotoUIParamRightClickMenuActionUnlinkTrackAndBakeHint "Stops the selected control points following their track, keying them where the track took them at every frame of its keyed range"

#define kRotoUIParamRightClickMenuActionNudgeLeft "nudgeLeft"
#define kRotoUIParamRightClickMenuActionNudgeLeftLabel "Nudge Left"

#define kRotoUIParamRightClickMenuActionNudgeRight "nudgeRight"
#define kRotoUIParamRightClickMenuActionNudgeRightLabel "Nudge Right"

#define kRotoUIParamRightClickMenuActionNudgeBottom "nudgeBottom"
#define kRotoUIParamRightClickMenuActionNudgeBottomLabel "Nudge Bottom"

#define kRotoUIParamRightClickMenuActionNudgeTop "nudgeTop"
#define kRotoUIParamRightClickMenuActionNudgeTopLabel "Nudge Top"

// just for shapes
#define kRotoUIParamRightClickMenuActionSelectAll "selectAll"
#define kRotoUIParamRightClickMenuActionSelectAllLabel "Select All"

#define kRotoUIParamRightClickMenuActionOpenClose "openCloseShape"
#define kRotoUIParamRightClickMenuActionOpenCloseLabel "Open Close Shape"

#define kRotoUIParamRightClickMenuActionLockShapes "lockShapes"
#define kRotoUIParamRightClickMenuActionLockShapesLabel "Lock Shapes"

#define kRotoUIParamRightClickMenuActionShowInCurveEditor "showInCurveEditor"
#define kRotoUIParamRightClickMenuActionShowInCurveEditorLabel "Show In Curve Editor"

#define kRotoUIParamRightClickMenuActionRemoveFromCurveEditor "removeFromCurveEditor"
#define kRotoUIParamRightClickMenuActionRemoveFromCurveEditorLabel "Remove From Curve Editor"

// Viewer UI buttons

// Roto
#define kRotoUIParamAutoKeyingEnabled "autoKeying"
#define kRotoUIParamAutoKeyingEnabledLabel "Auto Keying"
#define kRotoUIParamAutoKeyingEnabledHint "When activated any change made to a control point will set a keyframe at the current time"

#define kRotoUIParamFeatherLinkEnabled "featherLink"
#define kRotoUIParamFeatherLinkEnabledLabel "Feather Link"
#define kRotoUIParamFeatherLinkEnabledHint "Feather-link: When activated the feather points will follow the same" \
                                           " movement as their counter-part does"

#define kRotoUIParamDisplayFeather "displayFeather"
#define kRotoUIParamDisplayFeatherLabel "Display Feather"
#define kRotoUIParamDisplayFeatherHint "When checked, the feather curve applied to the shape(s) will be visible and editable"

#define kRotoUIParamStickySelectionEnabled "stickySelection"
#define kRotoUIParamStickySelectionEnabledLabel "Sticky Selection"
#define kRotoUIParamStickySelectionEnabledHint "Sticky-selection: When activated, " \
                                               " clicking outside of any shape will not clear the current selection"

#define kRotoUIParamStickyBbox "stickyBoundingBox"
#define kRotoUIParamStickyBboxLabel "Sticky Bounding Box"
#define kRotoUIParamStickyBboxHint "Easy bounding box manipulation: When activated, "                              \
                                   " clicking inside of the bounding box of selected points will move the points." \
                                   "When deactivated, only clicking on the cross will move the points"

#define kRotoUIParamRippleEdit "rippleEdit"
#define kRotoUIParamRippleEditLabel "Ripple Edit"
#define kRotoUIParamRippleEditLabelHint "Ripple-edit: When activated, moving a control point"     \
                                        " will move it by the same amount for all the keyframes " \
                                        "it has"

#define kRotoUIParamRippleEditMode "rippleEditMode"
#define kRotoUIParamRippleEditModeLabel "Ripple Edit Mode"
#define kRotoUIParamRippleEditModeHint "Which keyframes a ripple edit applies to: all of them, those from the first " \
                                       "key to the current frame, those from the current frame to the last key, "     \
                                       "or those in the frame range set next to this menu"

#define kRotoUIParamRippleRangeStart "rippleRangeStart"
#define kRotoUIParamRippleRangeStartLabel "Ripple Range Start"
#define kRotoUIParamRippleRangeStartHint "First frame of the ripple edit range (included)"

#define kRotoUIParamRippleRangeEnd "rippleRangeEnd"
#define kRotoUIParamRippleRangeEndLabel "Ripple Range End"
#define kRotoUIParamRippleRangeEndHint "Last frame of the ripple edit range (included)"

#define kRotoUIParamAddKeyFrame "addKeyframe"
#define kRotoUIParamAddKeyFrameLabel "Add Keyframe"
#define kRotoUIParamAddKeyFrameHint "Set a keyframe at the current time for the selected shape(s), if any"

#define kRotoUIParamRemoveKeyframe "removeKeyframe"
#define kRotoUIParamRemoveKeyframeLabel "Remove Keyframe"
#define kRotoUIParamRemoveKeyframeHint "Remove a keyframe at the current time for the selected shape(s), if any"

#define kRotoUIParamShowTransform "showTransformHandle"
#define kRotoUIParamShowTransformLabel "Show Transform Handle"
#define kRotoUIParamShowTransformHint "When unchecked, even if the Transform tab is visible in the settings panel, the transform handle will be hidden"

/// A list of points and their counter-part, that is: either a control point and its feather point, or
/// the feather point and its associated control point
typedef std::pair<BezierCPPtr, BezierCPPtr> SelectedCP;
typedef std::list<SelectedCP> SelectedCPs;
typedef std::list<RotoDrawableItemPtr> SelectedItems;

/**
 * @brief A list whose generation moves on with every change to it, so that what is derived from
 * it can be kept until it changes. It hands out no mutable element or iterator: a change that
 * bypassed the generation would not compile.
 **/
template <class T>
class GenerationList {
public:
    typedef std::list<T> List;
    typedef typename List::value_type value_type;
    typedef typename List::size_type size_type;
    typedef typename List::const_reference const_reference;
    typedef typename List::const_iterator const_iterator;
    typedef typename List::const_reverse_iterator const_reverse_iterator;

    GenerationList()
        : _list()
        , _generation(0)
    {
    }

    GenerationList& operator=(const List& list)
    {
        _list = list;
        ++_generation;

        return *this;
    }

    GenerationList& operator=(List&& list)
    {
        _list = std::move(list);
        ++_generation;

        return *this;
    }

    operator const List&() const
    {
        return _list;
    }

    const List& list() const
    {
        return _list;
    }

    // Different whenever the list may differ from what it was at an earlier read.
    U64 generation() const
    {
        return _generation;
    }

    const_iterator begin() const
    {
        return _list.begin();
    }

    const_iterator end() const
    {
        return _list.end();
    }

    const_reverse_iterator rbegin() const
    {
        return _list.rbegin();
    }

    const_reverse_iterator rend() const
    {
        return _list.rend();
    }

    bool empty() const
    {
        return _list.empty();
    }

    size_type size() const
    {
        return _list.size();
    }

    const_reference front() const
    {
        return _list.front();
    }

    const_reference back() const
    {
        return _list.back();
    }

    void clear()
    {
        if (!_list.empty()) {
            _list.clear();
            ++_generation;
        }
    }

    void push_back(const T& value)
    {
        _list.push_back(value);
        ++_generation;
    }

    void push_back(T&& value)
    {
        _list.push_back(std::move(value));
        ++_generation;
    }

    const_iterator erase(const_iterator position)
    {
        ++_generation;

        return _list.erase(position);
    }

private:
    List _list;
    U64 _generation;
};

enum EventStateEnum {
    eEventStateNone = 0,
    eEventStateDraggingControlPoint,
    eEventStateDraggingSelectedControlPoints,
    eEventStateBuildingBezierControlPointTangent,
    eEventStateBuildingEllipse,
    eEventStateBuildingRectangle,
    eEventStateDraggingLeftTangent,
    eEventStateDraggingRightTangent,
    eEventStateDraggingFeatherBar,
    eEventStateDraggingBBoxTopLeft,
    eEventStateDraggingBBoxTopRight,
    eEventStateDraggingBBoxBtmRight,
    eEventStateDraggingBBoxBtmLeft,
    eEventStateDraggingBBoxMidTop,
    eEventStateDraggingBBoxMidRight,
    eEventStateDraggingBBoxMidBtm,
    eEventStateDraggingBBoxMidLeft,
    eEventStateBuildingStroke,
    eEventStateDraggingCloneOffset,
    eEventStateDraggingBrushSize,
    eEventStateDraggingBrushOpacity,
    eEventStateSketchingBezier,
    eEventStateDraggingCpsPivot,
    eEventStateDraggingCorrespondence,
    // A host's two-point line tool (eRotoToolDrawLine) is dragging the line's end.
    eEventStateBuildingLine,
};

enum HoverStateEnum {
    eHoverStateNothing = 0,
    eHoverStateBboxTopLeft,
    eHoverStateBboxTopRight,
    eHoverStateBboxBtmRight,
    eHoverStateBboxBtmLeft,
    eHoverStateBboxMidTop,
    eHoverStateBboxMidRight,
    eHoverStateBboxMidBtm,
    eHoverStateBboxMidLeft,
    eHoverStateBbox
};

enum SelectedCpsTransformModeEnum {
    eSelectedCpsTransformModeTranslateAndScale = 0,
    eSelectedCpsTransformModeRotateAndSkew = 1
};

enum RotoRoleEnum {
    eRotoRoleSelection = 0,
    eRotoRolePointsEdition,
    eRotoRoleBezierEdition,
    eRotoRolePaintBrush,
    eRotoRoleCloneBrush,
    eRotoRoleEffectBrush,
    eRotoRoleMergeBrush,
    eRotoRoleCorrespondence,
    eRotoRoleObjectSelect
};

enum RotoToolEnum {
    eRotoToolSelectAll = 0,
    eRotoToolSelectPoints,
    eRotoToolSelectCurves,
    eRotoToolSelectFeatherPoints,

    eRotoToolAddPoints,
    eRotoToolRemovePoints,
    eRotoToolRemoveFeatherPoints,
    eRotoToolOpenCloseCurve,
    eRotoToolSmoothPoints,
    eRotoToolCuspPoints,

    eRotoToolDrawBezier,
    eRotoToolDrawBSpline,
    eRotoToolDrawEllipse,
    eRotoToolDrawRectangle,

    eRotoToolSolidBrush,
    eRotoToolOpenBezier,
    eRotoToolEraserBrush,

    eRotoToolClone,
    eRotoToolReveal,

    eRotoToolBlur,
    eRotoToolSharpen,
    eRotoToolSmear,

    eRotoToolDodge,
    eRotoToolBurn,

    eRotoToolDrawPoint,
    eRotoToolCorrespondence,
    eRotoToolObjectSelect,

    // A two-point open curve drawn by a click and drag. The curve interact leaves it to the host's
    // interact, through the paint hooks (AutoStraighten's guide lines).
    eRotoToolDrawLine
};

// The curve tool groups RotoCurveInteract::createToolbarKnobs() can create, as a bitmask.
enum RotoCurveToolSetEnum {
    eRotoCurveToolSetSelection = 0x1,
    eRotoCurveToolSetPointsEdition = 0x2,
    eRotoCurveToolSetShapesDrawing = 0x4,
    eRotoCurveToolSetAll = eRotoCurveToolSetSelection | eRotoCurveToolSetPointsEdition | eRotoCurveToolSetShapesDrawing,
    // Extra tools of the Shapes Drawing group, which eRotoCurveToolSetAll leaves out.
    eRotoCurveToolSetOpenBezier = 0x8,
    eRotoCurveToolSetPoint = 0x10,
    // The AI object select tool; it needs the host's input 0 as its Source.
    eRotoCurveToolSetObjectSelect = 0x20
};

/**
 * @brief The viewer interact that edits the curves of a RotoCurveContext: selection, control point,
 * tangent and feather editing, and drawing Beziers, ellipses and rectangles. Any effect whose
 * getCurveContextKind() is not None can host one and forward its overlay actions to it.
 * RotoPaintInteract derives from it and adds the paint roles and tools through the virtual hooks.
 **/
class RotoCurveInteract
    : public std::enable_shared_from_this<RotoCurveInteract> {
    Q_DECLARE_TR_FUNCTIONS(RotoCurveInteract)

public:
    // Kept as GenerationLists so that the overlay can keep what it derives from them.
    GenerationList<RotoDrawableItemPtr> selectedItems;
    GenerationList<SelectedCP> selectedCps;
    QRectF selectedCpsBbox;
    bool showCpsBbox;
    // A pivot the user placed for the selected points' transform box; it applies while the
    // selection is still cpsPivotSelection.
    QPointF cpsPivot;
    bool cpsPivotSet;
    SelectedCPs cpsPivotSelection;
    // The canonical positions sampled so far by a Ctrl-drag sketch.
    std::list<std::pair<double, double>> sketchSamples;
    // The right-tangent drag started by clicking the first point to close the shape.
    bool closingTangentDrag;
    bool smoothingInsertedPoint;

    ////This is by default eSelectedCpsTransformModeTranslateAndScale. When clicking the cross-hair in the center this will toggle the transform mode
    ////like it does in inkscape.
    SelectedCpsTransformModeEnum transformMode;
    BezierPtr builtBezier; //< the bezier currently being built
    BezierPtr bezierBeingDragged;
    SelectedCP cpBeingDragged; //< the cp being dragged
    BezierCPPtr tangentBeingDragged; //< the control point whose tangent is being dragged.
    // only relevant when the state is DRAGGING_X_TANGENT
    SelectedCP featherBarBeingDragged, featherBarBeingHovered;
    QPointF click; // used for drawing ellipses and rectangles, to handle center/constrain. May also be used for the selection bbox.
    RotoToolEnum selectedTool;
    RotoRoleEnum selectedRole;
    EventStateEnum state;
    HoverStateEnum hoverState;
    QPointF lastClickPos;
    QPointF lastMousePos;
    bool evaluateOnPenUp; //< if true the next pen up will call context->evaluateChange()
    bool evaluateOnKeyUp; //< if true the next key up will call context->evaluateChange()
    bool iSelectingwithCtrlA;
    int shiftDown;
    int ctrlDown;
    bool ctrlSwitchedMode; //< Ctrl press toggled transformMode; the release must toggle it back
    int altDown;
    // Set when the viewer hands this interact an Alt+left press it would otherwise pan with.
    bool altPressClaimed;
    // The feather bar drag under way keeps the feather tangents, as Alt asks.
    bool featherBarKeepsTangents;
    // From the pen to the point a clone brush, or a Retouch shape, takes its source from, canonical.
    // Ctrl+drag moves it and every later stroke or shape carries it.
    std::pair<double, double> cloneOffset;
    // Where a Shift+drag of the brush size started: the brush outline stays there during the drag.
    QPointF mouseCenterOnSizeChange;
    // Open from pen down to pen up. The drag commands pushed in between carry its key, so one drag
    // is one undo step and the next drag, even of the same points, is another.
    UndoGesture undoGesture;

    //////// Toolbar
    KnobPageWPtr toolbarPage;
    KnobGroupWPtr selectedToolRole;
    KnobButtonWPtr selectedToolAction;
    KnobGroupWPtr selectToolGroup;
    KnobButtonWPtr selectAllAction;
    KnobButtonWPtr selectPointsAction;
    KnobButtonWPtr selectCurvesAction;
    KnobButtonWPtr selectFeatherPointsAction;
    KnobGroupWPtr pointsEditionToolGroup;
    KnobButtonWPtr addPointsAction;
    KnobButtonWPtr removePointsAction;
    KnobButtonWPtr cuspPointsAction;
    KnobButtonWPtr smoothPointsAction;
    KnobButtonWPtr openCloseCurveAction;
    KnobButtonWPtr removeFeatherAction;
    KnobGroupWPtr bezierEditionToolGroup;
    KnobButtonWPtr drawBezierAction;
    KnobButtonWPtr drawEllipseAction;
    KnobButtonWPtr drawRectangleAction;
    KnobButtonWPtr lastSelectToolAction;
    KnobButtonWPtr drawOpenBezierAction;
    KnobButtonWPtr drawPointAction;

    KnobGroupWPtr objectSelectToolGroup;
    KnobButtonWPtr objectSelectAction;

    //////Right click menu
    KnobChoiceWPtr rightClickMenuKnob;

    // Right click on point
    KnobButtonWPtr removeItemsMenuAction;
    KnobButtonWPtr cuspItemMenuAction;
    KnobButtonWPtr smoothItemMenuAction;
    KnobButtonWPtr removeItemFeatherMenuAction;
    KnobButtonWPtr increaseFeatherMenuAction;
    KnobButtonWPtr increaseFeatherKeepTangentsMenuAction;
    KnobButtonWPtr nudgeLeftMenuAction, nudgeRightMenuAction, nudgeBottomMenuAction, nudgeTopMenuAction;
    KnobButtonWPtr linkToTrackMenuAction, unlinkTrackMenuAction, unlinkTrackAndBakeMenuAction;
    KnobButtonWPtr showInCurveEditorMenuAction, removeFromCurveEditorMenuAction;

    // Right click on curve
    KnobButtonWPtr selectAllMenuAction;
    KnobButtonWPtr openCloseMenuAction;
    KnobButtonWPtr lockShapeMenuAction;

    // Roto buttons
    KnobButtonWPtr autoKeyingEnabledButton;
    KnobButtonWPtr featherLinkEnabledButton;
    KnobButtonWPtr displayFeatherEnabledButton;
    KnobButtonWPtr stickySelectionEnabledButton;
    KnobButtonWPtr bboxClickAnywhereButton;
    KnobButtonWPtr rippleEditEnabledButton;
    KnobChoiceWPtr rippleEditModeChoice;
    KnobIntWPtr rippleRangeStartSpinBox;
    KnobIntWPtr rippleRangeEndSpinBox;
    KnobButtonWPtr addKeyframeButton;
    KnobButtonWPtr removeKeyframeButton;
    KnobButtonWPtr showTransformHandle;
    KnobButtonWPtr resetCloneOffsetButton;

    // Set when the toolbar has the object select tool.
    std::unique_ptr<RotoObjectSelect> objectSelect;

private:
    EffectInstance* _host;

    // What one of the curves lists was built from. The polygons are held so that a set freed and
    // reallocated at the same address cannot look unchanged; an item that died invalidates the
    // list, since another may since have taken its address.
    struct CurvesOverlayRunHold {
        std::vector<RotoDrawableItemWPtr> items;
        std::vector<BezierOverlayPolygonsConstPtr> polygons;
    };

    // The curves in render order: a list per selected item, the only items a pen edit or a hover
    // changes, and one per run of unselected items between them, so that dragging one shape
    // neither rebuilds nor re-uploads the others. A run's list is found by the run it draws, so a
    // change to the selection rebuilds only the runs it splits or merges.
    OverlayDrawListRunCaches<CurvesOverlayRunHold> _curvesOverlay;
    // What the host draws over all the curves.
    OverlayDrawListCache _curvesExtrasOverlay;
    unsigned long long _curvesOverlayRebuilds;
    // The cursor the last hover asked the host for, which the host drops outside an interact action.
    CursorEnum _hoverCursor;
    unsigned long long _hoverTangentTests;

    void setHoverCursor(CursorEnum cursor);

    // What selectedCpsBbox was computed from on the last redraw that computed it. A shape's
    // overlay polygons are the same object only while its time, geometry, GUI edits, track links
    // and transform are, so with the same points, polygons and transform ids the box is the same.
    // The polygons are held so that a set freed and reallocated at the same address cannot look
    // unchanged.
    struct SelectedCpsBoxKey {
        bool valid = false;
        double time = 0.;
        U64 cpsGeneration = 0;
        // One entry per run of selected points on one shape, in selectedCps order.
        std::vector<BezierOverlayPolygonsConstPtr> polygons;
        std::vector<U64> transformIds;
    };

    // What the curve walk read of a shape with selected points.
    struct SelectedCpsWalkShape {
        BezierOverlayPolygonsConstPtr polygons;
        U64 transformId = 0;
    };

    SelectedCpsBoxKey _selectedCpsBoxKey;
    // Filled by drawCurvesOverlay() for the drawOverlay() that follows it in the same pass.
    std::unordered_map<const Bezier*, SelectedCpsWalkShape> _selectedCpsBoxWalkPolygons;
    std::vector<BezierOverlayPolygonsConstPtr> _selectedCpsBoxPassPolygons;
    std::vector<U64> _selectedCpsBoxPassTransformIds;
    double _selectedCpsBoxPassTime;
    bool _selectedCpsBoxPassKeyed;
    bool _selectedCpsBoxPassCurrent;
    unsigned long long _selectedCpsBoxComputes;

    // Keys the box on what this pass's curve walk read, and says whether it still holds.
    void keySelectedCpsBox(double time);

    // What follows the pen and the viewport (tools, cursor, selection box).
    OverlayDrawListCache _toolsOverlay;
    // The tools' parts pinned to the viewport rather than to the image (the ripple border, the
    // object select message), drawn without the overlay's path transform.
    OverlayDrawListCache _toolsViewportOverlay;
    OverlayDrawListCache _cloneSourceOverlay;

    // Renders requested from pen down to pen up, while a shape is dragged.
    RotoDragRenderThrottle _dragRender;
    RenderEndWatchPtr _dragRenderWatch;
    U64 _dragRenderGesture;

    void beginDragRender();
    void requestDragRender();
    void onDragRenderEnded(U64 gesture, double elapsedMs);
    void applyDragRenderAction(RotoDragRenderThrottle::ActionEnum action);
    void abortDragRenders();
    void endDragRender();

    // The undo step the current drag extends, kept from its first motion to pen up.
    std::shared_ptr<RotoDragUndoCommand> _openDragCommand;

    /**
     * @brief The open drag command if it is a Cmd at time that the current gesture may still
     * extend, otherwise null.
     **/
    template <class Cmd>
    std::shared_ptr<Cmd> getOpenDragCommand(double time) const;

    void pushDragCommand(const std::shared_ptr<RotoDragUndoCommand>& command);

    struct MakeSharedEnabler;

protected:
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>
    explicit RotoCurveInteract(EffectInstance* host);

public:
    static RotoCurveInteractPtr create(EffectInstance* host);

    virtual ~RotoCurveInteract();

    EffectInstance* getHost() const
    {
        return _host;
    }

    NodePtr getNode() const;

    RotoCurveContextPtr getCurveContext() const;

    double getCurrentTime() const;

    std::pair<double, double> getPixelScale() const;

    void pushUndoCommand(UndoCommand* command);

    bool isFeatherVisible() const;

    RotoToolEnum getSelectedTool() const
    {
        return selectedTool;
    }

    bool isStickySelectionEnabled() const;

    virtual bool getRoleForGroup(const KnobGroupPtr& group, RotoRoleEnum* role) const;
    virtual bool getToolForAction(const KnobButtonPtr& action, RotoToolEnum* tool) const;

    bool onRoleChangedInternal(const KnobGroupPtr& roleGroup);

    bool onToolChangedInternal(const KnobButtonPtr& actionButton);

    /**
     * @brief Creates the toolbar page and the tool groups toolSet (a RotoCurveToolSetEnum mask)
     * asks for, in the order Selection, Points Edition, Shapes Drawing. The host appends its own
     * tool groups to the returned page and picks the default tool.
     **/
    KnobPagePtr createToolbarKnobs(int toolSet);

    /**
     * @brief Creates the curve viewer buttons (auto-keying, feather link, feather display, sticky
     * selection, bbox click anywhere, ripple edit, add/remove keyframe, show transform) on page and
     * adds them to the viewer UI. The viewer shows its knobs in the order they were added, so a
     * host calls this before adding its own viewer knobs.
     **/
    void createViewerButtonKnobs(const KnobPagePtr& page);

    /**
     * @brief Shows the ripple mode menu in the shape roles, and the range fields only in range mode.
     **/
    void refreshRippleEditKnobsVisibility(bool isPaintRole);

    /**
     * @brief Outlines the viewer in red while ripple edit is on, so an edit's reach is never a surprise.
     **/
    void buildRippleEditBorder(OverlayDrawListPen& pen, const std::pair<double, double>& pixelScale);

    /**
     * @brief Creates the right-click menu choice and its actions on page.
     **/
    virtual void createRightClickMenuKnobs(const KnobPagePtr& page);

    /**
     * @brief Creates the object select tool's knobs on page, after the host's own viewer knobs.
     * Needs createToolbarKnobs() to have been asked for eRotoCurveToolSetObjectSelect.
     **/
    void createObjectSelectKnobs(const KnobPagePtr& page);

    // The host's onInputChanged() forwards to this.
    void onHostInputChanged();

    // The host's onEffectCreated() forwards to this.
    void onHostEffectCreated(const CreateNodeArgs& args);

    /**
     * @brief Keeps the selection and lock state in step with the curve context and redraws the
     * host's overlay when they, or the context's overlays, change.
     **/
    void connectToCurveContext();

    void onCurveSelectionChanged(int reason);

    void onCurveLockedChanged(int reason);

    // The host's refreshExtraStateAfterTimeChanged() forwards to this.
    virtual void refreshAfterTimeChanged(double time);

    // The shortcuts of the knobs createViewerButtonKnobs(), createToolbarKnobs() and
    // createRightClickMenuKnobs() create, for the host's getPluginShortcuts().
    static void getViewerButtonShortcuts(std::list<PluginActionShortcut>* shortcuts);
    static void getToolbarShortcuts(int toolSet, std::list<PluginActionShortcut>* shortcuts);
    static void getRightClickMenuShortcuts(std::list<PluginActionShortcut>* shortcuts);

    /**
     * @brief Handles a change of one of the toolbar, viewer-button or right-click menu knobs.
     * Returns false if k is none of them. Otherwise *ret is the result of the host's knobChanged.
     **/
    virtual bool onKnobChanged(KnobI* k, double time, bool* ret);

    void clearSelection();

    void clearCPSSelection();

    void clearBeziersSelection();

    bool hasSelection() const;

    void onCurveLockedChangedRecursive(const RotoItemPtr& item, bool* ret);

    bool removeItemFromSelection(const RotoDrawableItemPtr& b);

    void computeSelectedCpsBBOX();

    QPointF getSelectedCpsBBOXCenter();

    void buildSelectedCpsBBOX(OverlayDrawListPen& pen, const std::pair<double, double>& pixelScale);

    /**
     * @brief Adds an ellipse of canonical radii about (x, y), as 40 segments, in the pen's colour
     * and line width. It follows the pen, so it never deforms with the image.
     **/
    static void buildEllipse(OverlayDrawListPen& pen, double x, double y, double radiusX, double radiusY);

    /// by default draws a vertical arrow, which can be rotated by rotate amount.
    static void buildArrow(OverlayDrawListPen& pen, double centerX, double centerY, double rotate, bool hovered, const std::pair<double, double>& pixelScale);

    /// same as buildArrow but the two ends will make an angle of 90 degrees
    static void buildBendedArrow(OverlayDrawListPen& pen, double centerX, double centerY, double rotate, bool hovered, const std::pair<double, double>& pixelScale);

    /// Creates the Reset Clone Offset button, which sets cloneOffset back to 0, on page.
    KnobButtonPtr createResetCloneOffsetKnob(const KnobPagePtr& page);

    /// Ctrl+drag, with no other modifier: the gesture that moves cloneOffset.
    bool isCloneOffsetDragModifier() const;

    /// Starts a Ctrl+drag of cloneOffset with the pen at pos.
    void startCloneOffsetDrag(const QPointF& pos);

    /**
     * @brief Moves the pen by (dx, dy) during a Ctrl+drag of cloneOffset: the source stays where
     * it is and the pen moves away from it. False when no such drag is under way.
     **/
    bool dragCloneOffset(double dx, double dy);

    /// Shift+drag, with no other modifier: the gesture that sizes the brush.
    bool isBrushSizeDragModifier() const;

    /// Starts a Shift+drag of the brush size with the pen at pos.
    void startBrushSizeDrag(const QPointF& pos);

    /**
     * @brief Grows size by the pen's move (dx, dy) during a Shift+drag of the brush size, rounded
     * to a hundredth and at least 1. False when no such drag is under way.
     **/
    bool dragBrushSize(const KnobDoublePtr& size, double dx, double dy);

    /**
     * @brief Adds where a stroke painted from centre takes its source: a cross and a circle of
     * radius around centre moved by offset, shadowed, and while cloneOffset is dragged a line
     * between the two.
     **/
    void buildCloneSource(OverlayDrawListPen& pen,
                          const QPointF& centre,
                          const std::pair<double, double>& offset,
                          double radius,
                          double opacity);

    /**
     * @brief Draws buildCloneSource() at once, for hosts that draw it beside their own overlay.
     **/
    void drawCloneSource(const QPointF& centre,
                         const std::pair<double, double>& offset,
                         double radius,
                         double opacity);

    /// Starts item's life time on the timeline's current frame, as a new paint stroke's.
    void startLifeTimeAtCurrentFrame(const RotoDrawableItemPtr& item);

    void handleBezierSelection(const BezierPtr& curve);

    /// Selects item as a click on it does, adding to the selection when Shift is held.
    void handleItemSelection(const RotoDrawableItemPtr& item);

    void handleControlPointSelection(const std::pair<BezierCPPtr, BezierCPPtr>& p);

    void insertPointAndDrag(const BezierPtr& curve, int index, double t);

    void closeDragGesture();

    // Ends an insert drag the pen has not released, keeping the point where it is. Returns true if
    // there was one.
    bool abandonInsertedPointDrag();

    void buildSelectedCp(OverlayDrawListPen& pen,
                         double time,
                         const BezierCPPtr& cp,
                         double x, double y,
                         const Transform::Matrix3x3& transform);

    // The selection split by the shape it shows on, so that a shape's list hashes only the
    // interact state drawn on it: with every shape selected, a hover or a point click on one shape
    // then rebuilds that shape's list alone.
    struct CurvesOverlaySelection {
        std::unordered_set<const RotoDrawableItem*> items;
        std::unordered_map<const Bezier*, std::vector<const SelectedCP*>> cps;
        const Bezier* hoveredFeatherBar = nullptr;
        const Bezier* draggedFeatherBar = nullptr;
        const Bezier* draggedTangent = nullptr;

        bool isSelected(const RotoDrawableItem* item) const
        {
            return items.find(item) != items.end();
        }

        const std::vector<const SelectedCP*>* cpsOf(const Bezier* bezier) const
        {
            std::unordered_map<const Bezier*, std::vector<const SelectedCP*>>::const_iterator found = cps.find(bezier);

            return (found == cps.end()) ? nullptr : &found->second;
        }
    };

    // The selection split as it is now. The split of the items and points is kept until either
    // list changes; the hover and drag state is read again on every call.
    const CurvesOverlaySelection& getCurvesOverlaySelection();

    /**
     * @brief How many times getCurvesOverlaySelection() split the selected items and points again,
     * for tests.
     **/
    unsigned long long curvesOverlaySelectionBuildCount() const
    {
        return _curvesOverlaySelectionBuilds;
    }

private:
    CurvesOverlaySelection _curvesOverlaySelection;
    bool _curvesOverlaySelectionValid;
    U64 _curvesOverlaySelectionItemsGeneration;
    U64 _curvesOverlaySelectionCpsGeneration;
    // The split is keyed by shape address, which another shape may take once one dies.
    std::vector<BezierWPtr> _curvesOverlaySelectionShapes;
    unsigned long long _curvesOverlaySelectionBuilds;

public:
    bool isDraggingOnePoint() const
    {
        return (selectedCps.size() == 1) && ((state == eEventStateDraggingSelectedControlPoints) || (state == eEventStateDraggingControlPoint));
    }

    // Everything buildCurveItemOverlay() draws item from, appending the polygons it reads.
    void appendCurveItemSignature(double time,
                                  bool featherVisible,
                                  const RotoDrawableItemPtr& item,
                                  const CurvesOverlaySelection& selection,
                                  const std::pair<double, double>& pixelScale,
                                  double curvePixelSize,
                                  std::vector<BezierOverlayPolygonsConstPtr>* polygons,
                                  std::unordered_map<const Bezier*, SelectedCpsWalkShape>* selectedCpsShapes,
                                  ContentHasher* hasher) const;

    void buildCurveItemOverlay(double time,
                               bool featherVisible,
                               const RotoDrawableItemPtr& item,
                               const CurvesOverlaySelection& selection,
                               const std::pair<double, double>& pixelScale,
                               double curvePixelSize,
                               OverlayDrawListPen& pen);

    // Draws the items [first, last) as the list _curvesOverlay keeps for that run, rebuilding it
    // only when their signature changed.
    void drawCurvesOverlayRun(double time,
                              bool featherVisible,
                              const CurvesOverlaySelection& selection,
                              const std::pair<double, double>& pixelScale,
                              double curvePixelSize,
                              std::list<RotoDrawableItemPtr>::const_iterator first,
                              std::list<RotoDrawableItemPtr>::const_iterator last,
                              OverlaySupport* overlay,
                              const OverlayDrawState& drawState);

    // Everything buildToolsOverlay() draws from, cheap enough to digest on every redraw.
    void appendToolsOverlaySignature(const std::pair<double, double>& pixelScale, ContentHasher* hasher) const;

    void buildToolsOverlay(const std::pair<double, double>& pixelScale, OverlayDrawList* list, OverlayDrawList* viewportList);

    // lookups as for Bezier::isPointOnCurve().
    std::pair<BezierCPPtr, BezierCPPtr> isNearbyFeatherBar(double time, const std::pair<double, double>& pixelScale, const QPointF& pos, OverlayHitLookups* lookups = nullptr) const;

    bool isNearbySelectedCpsCrossHair(const QPointF& pos) const;

    bool isWithinSelectedCpsBBox(const QPointF& pos) const;

    bool isNearbyBBoxTopLeft(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxTopRight(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxBtmLeft(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxBtmRight(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;

    bool isNearbyBBoxMidTop(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxMidRight(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxMidBtm(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;
    bool isNearbyBBoxMidLeft(const QPointF& p, double tolerance, const std::pair<double, double>& pixelScale) const;

    bool isNearbySelectedCpsBoundingBox(const QPointF& pos, double tolerance) const;

    EventStateEnum isMouseInteractingWithCPSBbox(const QPointF& pos, double tolerance, const std::pair<double, double>& pixelScale) const;

    bool isBboxClickAnywhereEnabled() const;

    void showMenuForControlPoint(const BezierCPPtr& cp);

    void showMenuForCurve(const BezierPtr& curve);

    void setCurrentTool(const KnobButtonPtr& tool);

    /**
     * @brief Set the selection to be the given beziers and the given control points.
     * This can only be called on the main-thread.
     **/
    void setSelection(const std::list<RotoDrawableItemPtr>& selectedBeziers,
                      const std::list<std::pair<BezierCPPtr, BezierCPPtr>>& selectedCps);
    void setSelection(const BezierPtr& curve,
                      const std::pair<BezierCPPtr, BezierCPPtr>& point);

    void getSelection(std::list<RotoDrawableItemPtr>* selectedBeziers,
                      std::list<std::pair<BezierCPPtr, BezierCPPtr>>* selectedCps);

    void setBuiltBezier(const BezierPtr& curve);

    /**
     * @brief What the point tool does on a click: makes a finished open curve of one control
     * point at (x, y), selects it, and pushes the undo command.
     **/
    virtual BezierPtr makePointCurve(double x, double y, double time);

    BezierPtr getBezierBeingBuild() const;

    bool smoothSelectedCurve();
    bool cuspSelectedCurve();
    bool removeFeatherForSelectedCurve();
    bool increaseFeatherForSelection(bool keepTangents);

    // The selected control points as curve and index.
    std::list<std::pair<BezierPtr, int>> getSelectedPointRefs() const;

    // Asks which track to follow, among every track in the project, and links the selected
    // control points to it.
    bool linkSelectedPointsToTrack(double time);

    bool unlinkSelectedPoints(bool bake);
    bool lockSelectedCurves();

    /**
     * @brief The select tool used last, the Select All tool if none has been.
     **/
    KnobButtonPtr getLastSelectTool() const;

    /**
     * @brief The centre the selected points' transform box rotates and scales about: the pivot
     * the user placed for this selection, or the centre of the box.
     **/
    QPointF getSelectedCpsPivot() const;

    /**
     *@brief Moves of the given pixel the selected control points.
     * This takes into account the zoom factor.
     **/
    bool moveSelectedCpsWithKeyArrows(int x, int y);

    /// Whether points holds one an export drives, which then none of them may move. Says why in the status bar.
    bool refusesDrivenMove(const std::list<SelectedCP>& points) const;

    /// What dragging in the current state moves.
    std::list<SelectedCP> getPointsDragMoves() const;

    void evaluate(bool redraw);
    void autoSaveAndRedraw();

    void redrawOverlays();

    /**
     * @brief Calls RotoContext::removeItem but also clears some pointers if they point to
     * this curve. For undo/redo purpose.
     **/
    void removeCurve(const RotoDrawableItemPtr& curve);

    /**
     * @brief removeCurve() for each curve, through one RotoCurveContext::removeItems() call.
     **/
    virtual void removeCurves(const std::list<RotoDrawableItemPtr>& curves);

    /**
     * @brief Draws the curves and the host's buildOverlayExtras(), in the passive overlay too, from
     * cached lists. The host calls it from its drawOverlay(), before drawOverlay().
     **/
    void drawCurvesOverlay(double time);

    /**
     * @brief How many of the curves lists drawCurvesOverlay() has rebuilt, for tests.
     **/
    unsigned long long curvesOverlayRebuildCount() const
    {
        return _curvesOverlayRebuilds;
    }

    /**
     * @brief How many times computeSelectedCpsBBOX() has computed the box, for tests.
     **/
    unsigned long long selectedCpsBoxComputeCount() const
    {
        return _selectedCpsBoxComputes;
    }

    /**
     * @brief The cursor the last onOverlayPenMotion() without an action under way chose, for tests.
     **/
    CursorEnum hoverCursor() const
    {
        return _hoverCursor;
    }

    /**
     * @brief How many times onOverlayPenMotion() has asked a selected point whether a tangent
     * handle is nearby, for tests.
     **/
    unsigned long long hoverTangentTestCount() const
    {
        return _hoverTangentTests;
    }

    // The host effect's overlay actions forward to these. drawOverlay() draws what goes over
    // the curves: the paint previews and the tools.
    void drawOverlay(double time);
    bool onOverlayPenDown(double time, const QPointF& pos, double pressure, double timestamp, PenType pen);
    /**
     * @brief True when an Alt+left press at pos would grab a feather handle (a feather point, a
     * feather tangent or a feather bar), the only Alt drags this interact takes; every other Alt
     * drag is left to the viewer's pan.
     **/
    bool claimsAltPenDown(double time, const QPointF& pos);
    /**
     * @brief True when, with a selection tool, onOverlayPenDown would take a press at pos on an
     * existing point, tangent handle, feather bar, shape or the selected points' box.
     **/
    bool pressPicksDrawnItem(double time, const QPointF& pos) const;
    /**
     * @brief Matches shiftDown, ctrlDown and altDown, counted from key events, to the modifiers
     * held at a pen press. A modifier release the viewer never receives (a window manager or
     * another widget taking it mid-gesture) would otherwise stay held for every later gesture.
     **/
    void syncModifiers(KeyboardModifiers modifiers);
    bool onOverlayPenMotion(double time, const QPointF& pos, double pressure, double timestamp);
    bool onOverlayPenUp();
    bool onOverlayPenDoubleClicked(const QPointF& pos);
    bool onOverlayKeyDown(Key key);
    bool onOverlayKeyUp(Key key);
    bool onOverlayFocusLost();
    void onViewportSelectionCleared();
    void onViewportSelectionUpdated(const ViewportSelection& selection, bool onRelease);

protected:
    // Paint hooks: no-ops here, RotoPaintInteract implements the paint roles and tools with them.

    // Called by onRoleChangedInternal() once role is the selected role.
    virtual void onRoleSelected(RotoRoleEnum /*role*/) { }

    // Called by onToolChangedInternal() once tool is the selected tool.
    virtual void onToolSelected(const KnobButtonPtr& /*actionButton*/, RotoToolEnum /*tool*/) { }

    // Draws the paint tool's own OpenGL drawing (the stroke previews), after the curves and before the cursor.
    virtual void drawPaintToolPreview() { }

    // Adds the paint tool cursor, after the curves. Not called for the passive overlay.
    virtual void buildPaintToolOverlay(OverlayDrawListPen& /*pen*/, const std::pair<double, double>& /*pixelScale*/) { }

    // Appends to hasher everything buildPaintToolOverlay() draws from.
    virtual void appendPaintToolOverlaySignature(ContentHasher* /*hasher*/) const { }

    // Whether the overlay draws curve and lets the pointer pick it.
    virtual bool isCurveShown(const BezierPtr& /*curve*/) const
    {
        return true;
    }

    // The colour the overlay draws an unlocked curve in.
    virtual void getCurveOverlayColor(const RotoDrawableItemPtr& item, double color[4]) const;

    // Adds what the host draws over the curves, in the passive overlay too, to its cached list.
    virtual void buildOverlayExtras(double /*time*/, OverlayDrawListPen& /*pen*/) { }

    // Appends to hasher everything buildOverlayExtras() draws from, so that the cached list is
    // rebuilt when it changes.
    virtual void appendOverlayExtrasSignature(double /*time*/, ContentHasher* /*hasher*/) const { }

    // The nearest shown curve within tolerance of pos, as RotoCurveContext::isNearbyBezier() finds it.
    BezierPtr nearbyShownBezier(const QPointF& pos, double tolerance, int* index, double* t, bool* feather, OverlayHitLookups* lookups = nullptr) const;

    // Called first thing on pen down.
    virtual void onPenDownStarted(PenType /*pen*/) { }

    // Adds the host's own actions to the right-click menu on a curve or one of its control points, after the curve interact's.
    virtual void appendCurveMenuActions(std::vector<KnobButtonPtr>* /*menuKnobs*/) { }

    // Pen down with a tool the curve interact doesn't handle. Returns true if it did something.
    virtual bool onPaintToolPenDown(double /*time*/, const QPointF& /*pos*/, double /*pressure*/, double /*timestamp*/)
    {
        return false;
    }

    // Sets the cursor for a paint role on pen motion. Returns true if it set one.
    virtual bool setPaintToolCursor(bool* /*redraw*/)
    {
        return false;
    }

    // Pen motion in a state the curve interact doesn't handle. Returns true if it did something.
    virtual bool onPaintStatePenMotion(const QPointF& /*pos*/, double /*pressure*/, double /*timestamp*/, double /*dx*/, double /*dy*/)
    {
        return false;
    }

    // Pen up in a state the curve interact doesn't handle, before the state is reset. Returns true if it did something.
    virtual bool onPaintStatePenUp()
    {
        return false;
    }

    // Pen up, after the state is reset. Returns true if it did something.
    virtual bool onPenUpFinished()
    {
        return false;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoCurveInteract_h
