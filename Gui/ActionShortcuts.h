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

#ifndef ACTIONSHORTCUTS_H
#define ACTIONSHORTCUTS_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

/**
 * @brief In this file all Natron's actions that can have their shortcut edited should be listed.
 **/

#include <list>
#include <map>
#include <string>
#include <vector>

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QSettings>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/PluginActionShortcut.h"
#include "Gui/GuiFwd.h"

#define kShortcutGroupGlobal "Global"
#define kShortcutGroupNodegraph "NodeGraph"
#define kShortcutGroupCurveEditor "CurveEditor"
#define kShortcutGroupDopeSheetEditor "DopeSheetEditor"
#define kShortcutGroupViewer "Viewer"
#define kShortcutGroupRoto "Roto"
#define kShortcutGroupTracking "Tracking"
#define kShortcutGroupPlayer "Player"
#define kShortcutGroupNodes "Nodes"
#define kShortcutGroupScriptEditor "ScriptEditor"
#define kShortcutGroupViewer3D "3DViewer"

/////////GLOBAL SHORTCUTS
#define kShortcutIDActionNewProject "newProject"
#define kShortcutDescActionNewProject "New Project"

#define kShortcutIDActionOpenProject "openProject"
#define kShortcutDescActionOpenProject "Open Project..."

#define kShortcutIDActionCloseProject "closeProject"
#define kShortcutDescActionCloseProject "Close Project"

#define kShortcutIDActionReloadProject "reloadProject"
#define kShortcutDescActionReloadProject "Reload Project"

#define kShortcutIDActionSaveProject "saveProject"
#define kShortcutDescActionSaveProject "Save Project"

#define kShortcutIDActionSaveAsProject "saveAsProject"
#define kShortcutDescActionSaveAsProject "Save Project As.."

#define kShortcutIDActionSaveAndIncrVersion "saveAndIncr"
#define kShortcutDescActionSaveAndIncrVersion "New Project Version"

#define kShortcutIDActionVersionUpTake "versionUpTake"
#define kShortcutDescActionVersionUpTake "Version Up"

#define kShortcutIDActionSaveAsTake "saveAsTake"
#define kShortcutDescActionSaveAsTake "Save As Take..."

#define kShortcutIDActionExportProject "exportAsGroup"
#define kShortcutDescActionExportProject "Export Project As Group"

#define kShortcutIDActionPreferences "preferences"
#define kShortcutDescActionPreferences "Preferences..."

#define kShortcutIDActionQuit "quit"
#define kShortcutDescActionQuit "Quit"

#define kShortcutIDActionProjectSettings "projectSettings"
#define kShortcutDescActionProjectSettings "Show Project Settings..."

#define kShortcutIDActionShowErrorLog "showErrorLog"
#define kShortcutDescActionShowErrorLog "Show Project Errors Log..."

#define kShortcutIDActionNewViewer "newViewer"
#define kShortcutDescActionNewViewer "New Viewer"

#define kShortcutIDActionFullscreen "fullScreen"
#define kShortcutDescActionFullscreen "Enter Full Screen"

#define kShortcutIDActionShowWindowsConsole "showApplicationConsole"
#define kShortcutDescActionShowWindowsConsole "Show/Hide Application Console"

#define kShortcutIDActionClearDiskCache "clearDiskCache"
#define kShortcutDescActionClearDiskCache "Clear Disk Cache"

#define kShortcutIDActionClearPlaybackCache "clearPlaybackCache"
#define kShortcutDescActionClearPlaybackCache "Clear Playback Cache"

#define kShortcutIDActionClearNodeCache "clearNodeCache"
#define kShortcutDescActionClearNodeCache "Clear Per-Node Cache"

#define kShortcutIDActionClearPluginsLoadCache "clearPluginsCache"
#define kShortcutDescActionClearPluginsLoadCache "Clear Plug-ins Load Cache"

#define kShortcutIDActionClearAllCaches "clearAllCaches"
#define kShortcutDescActionClearAllCaches "Clear All Caches"

#define kShortcutIDActionFreeGpuMemory "freeGpuMemory"
#define kShortcutDescActionFreeGpuMemory "Free GPU Memory"

#define kShortcutIDActionShowAbout "showAbout"
#define kShortcutDescActionShowAbout "About Natron"

#define kShortcutIDActionRenderSelected "renderSelect"
#define kShortcutDescActionRenderSelected "Render Selected Writers"

#define kShortcutIDActionEnableRenderStats "enableRenderStats"
#define kShortcutDescActionEnableRenderStats "Enable Render Statistics"

#define kShortcutIDActionToggleInteractive "toggleInteractive"
#define kShortcutDescActionToggleInteractive "Interactive Updates"

#define kShortcutIDActionRenderAll "renderAll"
#define kShortcutDescActionRenderAll "Render All Writers"

#define kShortcutIDActionConnectViewerToInput1 "connectViewerInput1"
#define kShortcutDescActionConnectViewerToInput1 "Connect Viewer to Input 1"

#define kShortcutIDActionConnectViewerToInput2 "connectViewerInput2"
#define kShortcutDescActionConnectViewerToInput2 "Connect Viewer to Input 2"

#define kShortcutIDActionConnectViewerToInput3 "connectViewerInput3"
#define kShortcutDescActionConnectViewerToInput3 "Connect Viewer to Input 3"

#define kShortcutIDActionConnectViewerToInput4 "connectViewerInput4"
#define kShortcutDescActionConnectViewerToInput4 "Connect Viewer to Input 4"

#define kShortcutIDActionConnectViewerToInput5 "connectViewerInput5"
#define kShortcutDescActionConnectViewerToInput5 "Connect Viewer to Input 5"

#define kShortcutIDActionConnectViewerToInput6 "connectViewerInput6"
#define kShortcutDescActionConnectViewerToInput6 "Connect Viewer to Input 6"

#define kShortcutIDActionConnectViewerToInput7 "connectViewerInput7"
#define kShortcutDescActionConnectViewerToInput7 "Connect Viewer to Input 7"

#define kShortcutIDActionConnectViewerToInput8 "connectViewerInput8"
#define kShortcutDescActionConnectViewerToInput8 "Connect Viewer to Input 8"

#define kShortcutIDActionConnectViewerToInput9 "connectViewerInput9"
#define kShortcutDescActionConnectViewerToInput9 "Connect Viewer to Input 9"

#define kShortcutIDActionConnectViewerToInput10 "connectViewerInput10"
#define kShortcutDescActionConnectViewerToInput10 "Connect Viewer to Input 10"

#define kShortcutIDActionConnectViewerBToInput1 "connectViewerBInput1"
#define kShortcutDescActionConnectViewerBToInput1 "Connect Viewer B Side to Input 1"

#define kShortcutIDActionConnectViewerBToInput2 "connectViewerBInput2"
#define kShortcutDescActionConnectViewerBToInput2 "Connect Viewer B Side to Input 2"

#define kShortcutIDActionConnectViewerBToInput3 "connectViewerBInput3"
#define kShortcutDescActionConnectViewerBToInput3 "Connect Viewer B Side to Input 3"

#define kShortcutIDActionConnectViewerBToInput4 "connectViewerBInput4"
#define kShortcutDescActionConnectViewerBToInput4 "Connect Viewer B Side to Input 4"

#define kShortcutIDActionConnectViewerBToInput5 "connectViewerBInput5"
#define kShortcutDescActionConnectViewerBToInput5 "Connect Viewer B Side to Input 5"

#define kShortcutIDActionConnectViewerBToInput6 "connectViewerBInput6"
#define kShortcutDescActionConnectViewerBToInput6 "Connect Viewer B Side to Input 6"

#define kShortcutIDActionConnectViewerBToInput7 "connectViewerBInput7"
#define kShortcutDescActionConnectViewerBToInput7 "Connect Viewer B Side to Input 7"

#define kShortcutIDActionConnectViewerBToInput8 "connectViewerBInput8"
#define kShortcutDescActionConnectViewerBToInput8 "Connect Viewer B Side to Input 8"

#define kShortcutIDActionConnectViewerBToInput9 "connectViewerBInput9"
#define kShortcutDescActionConnectViewerBToInput9 "Connect Viewer B Side to Input 9"

#define kShortcutIDActionConnectViewerBToInput10 "connectViewerBInput10"
#define kShortcutDescActionConnectViewerBToInput10 "Connect Viewer B Side to Input 10"

#define kShortcutIDActionShowPaneFullScreen "showPaneFullScreen"
#define kShortcutDescActionShowPaneFullScreen "Show Pane Full Screen"

#define kShortcutIDActionImportLayout "importLayout"
#define kShortcutDescActionImportLayout "Import Layout..."

#define kShortcutIDActionExportLayout "exportLayout"
#define kShortcutDescActionExportLayout "Export Layout..."

#define kShortcutIDActionDefaultLayout "restoreDefaultLayout"
#define kShortcutDescActionDefaultLayout "Restore Default Layout"

#define kShortcutIDActionNextTab "nextTab"
#define kShortcutDescActionNextTab "Next Tab"

#define kShortcutIDActionPrevTab "prevTab"
#define kShortcutDescActionPrevTab "Previous Tab"

#define kShortcutIDActionCloseTab "closeTab"
#define kShortcutDescActionCloseTab "Close Tab"

#define kShortcutIDActionEditMode "editMode"
#define kShortcutDescActionEditMode "Edit Mode on the Selected, Hovered or Last-Touched Knob"

#define kShortcutIDActionRenderCatalogueSnap "renderCatalogueSnap"
#define kShortcutDescActionRenderCatalogueSnap "Snap to Render Catalogue"

#define kShortcutIDActionRenderCatalogueToggle "renderCatalogueToggle"
#define kShortcutDescActionRenderCatalogueToggle "Toggle Render Catalogue View"

/////////VIEWER SHORTCUTS
#define kShortcutIDActionLuminance "luminance"
#define kShortcutDescActionLuminance "Display Luminance"

#define kShortcutIDActionRed "channelR"
#define kShortcutDescActionRed "Display Red Channel"

#define kShortcutIDActionGreen "channelG"
#define kShortcutDescActionGreen "Display Green Channel"

#define kShortcutIDActionBlue "channelB"
#define kShortcutDescActionBlue "Display Blue Channel"

#define kShortcutIDActionAlpha "channelA"
#define kShortcutDescActionAlpha "Display Alpha Channel"

#define kShortcutIDActionLuminanceA "luminanceA"
#define kShortcutDescActionLuminanceA "Display Luminance on Input A Only"

#define kShortcutIDActionMatteOverlay "matteOverlay"
#define kShortcutDescActionMatteOverlay "Overlay Alpha Channel"

#define kShortcutIDActionRedA "channelRA"
#define kShortcutDescActionRedA "Display Red Channel on input A only"

#define kShortcutIDActionGreenA "channelGA"
#define kShortcutDescActionGreenA "Display Green Channel on Input A Only"

#define kShortcutIDActionBlueA "channelBA"
#define kShortcutDescActionBlueA "Display Blue Channel on Input A Only"

#define kShortcutIDActionAlphaA "channelAA"
#define kShortcutDescActionAlphaA "Display Alpha Channel on Input A Only"

#define kShortcutIDActionFitViewer "fitViewer"
#define kShortcutDescActionFitViewer "Fit Image to Viewer"

#define kShortcutIDActionClipEnabled "clipEnabled"
#define kShortcutDescActionClipEnabled "Enable Clipping to Project Window"

#define kShortcutIDActionFullFrameProc "fullFrameProc"
#define kShortcutDescActionFullFrameProc "Full Frame Processing"

#define kShortcutIDActionRefresh "refresh"
#define kShortcutDescActionRefresh "Refresh Image"

#define kShortcutIDActionRefreshWithStats "refreshWithStats"
#define kShortcutDescActionRefreshWithStats "Refresh Image and Show Render Statistics"

#define kShortcutIDActionROIEnabled "userRoiEnabled"
#define kShortcutDescActionROIEnabled "Enable User RoI"

#define kShortcutIDActionNewROI "newRoi"
#define kShortcutDescActionNewROI "New User RoI"

#define kShortcutIDActionPauseViewer "pauseUpdates"
#define kShortcutDescActionPauseViewer "Pause Updates"

#define kShortcutIDActionPauseViewerInputA "pauseUpdatesA"
#define kShortcutDescActionPauseViewerInputA "Pause Updates on Input A Only"

#define kShortcutIDActionProxyEnabled "proxyEnabled"
#define kShortcutDescActionProxyEnabled "Enable Proxy Rendering"

#define kShortcutIDActionAutoProxyScrubbing "autoProxyScrubbing"
#define kShortcutDescActionAutoProxyScrubbing "Auto Proxy Scrubbing"

#define kShortcutIDActionProxyLevel2 "proxy2"
#define kShortcutDescActionProxyLevel2 "Proxy Level 2"

#define kShortcutIDActionProxyLevel4 "proxy4"
#define kShortcutDescActionProxyLevel4 "Proxy Level 4"

#define kShortcutIDActionProxyLevel8 "proxy8"
#define kShortcutDescActionProxyLevel8 "Proxy Level 8"

#define kShortcutIDActionProxyLevel16 "proxy16"
#define kShortcutDescActionProxyLevel16 "Proxy Level 16"

#define kShortcutIDActionProxyLevel32 "proxy32"
#define kShortcutDescActionProxyLevel32 "Proxy Level 32"

#define kShortcutIDActionZoomLevel100 "zoom100"
#define kShortcutDescActionZoomLevel100 "Set Zoom to 100%"

#define kShortcutIDActionZoomIn "zoomIn"
#define kShortcutDescActionZoomIn "Zoom In"

#define kShortcutIDActionZoomOut "zoomOut"
#define kShortcutDescActionZoomOut "Zoom Out"

#define kShortcutIDActionHideOverlays "hideOverlays"
#define kShortcutDescActionHideOverlays "Show/Hide Overlays"

#define kShortcutIDActionMapSiblingOverlays "mapSiblingOverlays"
#define kShortcutDescActionMapSiblingOverlays "Map Sibling Overlays"

#define kShortcutIDActionHidePlayer "hidePlayer"
#define kShortcutDescActionHidePlayer "Show/Hide Player"

#define kShortcutIDActionHideTimeline "hideTimeline"
#define kShortcutDescActionHideTimeline "Show/Hide Timeline"

#define kShortcutIDActionHideLeft "hideLeft"
#define kShortcutDescActionHideLeft "Show/Hide Left Toolbar"

#define kShortcutIDActionHideRight "hideRight"
#define kShortcutDescActionHideRight "Show/Hide Right Toolbar"

#define kShortcutIDActionHideTop "hideTop"
#define kShortcutDescActionHideTop "Show/Hide Top Toolbar"

#define kShortcutIDActionHideInfobar "hideInfo"
#define kShortcutDescActionHideInfobar "Show/Hide Info Bar"

#define kShortcutIDActionHideAll "hideAll"
#define kShortcutDescActionHideAll "Hide All"

#define kShortcutIDActionShowAll "showAll"
#define kShortcutDescActionShowAll "Show All"

#define kShortcutIDMousePickColor "pick"
#define kShortcutDescMousePickColor "Pick a Color from the viewed node's output (its input while picking a color parameter)"

#define kShortcutIDMousePickAlternateColor "pickAlternate"
#define kShortcutDescMousePickAlternateColor "Pick a Color from the other source: the viewed node's input (its output while picking a color parameter)"

#define kShortcutIDMouseRectanglePick "rectanglePick"
#define kShortcutDescMouseRectanglePick "Rectangle Color Picker on the viewed node's output (its input while picking a color parameter)"

#define kShortcutIDMouseRectanglePickAlternate "rectanglePickAlternate"
#define kShortcutDescMouseRectanglePickAlternate "Rectangle Color Picker on the other source: the viewed node's input (its output while picking a color parameter)"

// The 3D view of a viewer: navigation drags, the wheel, selection clicks and the marquee, and
// framing keys. The mouse bindings follow the Viewer 3D Navigation preference's preset.
#define kShortcutIDMouseViewer3DTumble "tumble"
#define kShortcutDescMouseViewer3DTumble "Tumble"

#define kShortcutIDMouseViewer3DPan "pan"
#define kShortcutDescMouseViewer3DPan "Pan"

#define kShortcutIDMouseViewer3DDolly "dolly"
#define kShortcutDescMouseViewer3DDolly "Dolly (Drag)"

#define kShortcutIDMouseViewer3DDollyWheel "dollyWheel"
#define kShortcutDescMouseViewer3DDollyWheel "Dolly (Wheel)"

#define kShortcutIDMouseViewer3DSelect "select"
#define kShortcutDescMouseViewer3DSelect "Select"

#define kShortcutIDMouseViewer3DAddToSelection "addToSelection"
#define kShortcutDescMouseViewer3DAddToSelection "Add to Selection (click or marquee)"

#define kShortcutIDMouseViewer3DToggleSelection "toggleSelection"
#define kShortcutDescMouseViewer3DToggleSelection "Toggle Selection (click or marquee)"

#define kShortcutIDMouseViewer3DUVRemoveFromSelection "uvRemoveFromSelection"
#define kShortcutDescMouseViewer3DUVRemoveFromSelection "UV Remove from Selection (click or marquee)"

#define kShortcutIDMouseViewer3DMarquee "marquee"
#define kShortcutDescMouseViewer3DMarquee "Marquee Select"

#define kShortcutIDMouseViewer3DSetCloneSource "setCloneSource"
#define kShortcutDescMouseViewer3DSetCloneSource "Set Clone Source"

#define kShortcutIDActionViewer3DFrameSelection "frameSelection"
#define kShortcutDescActionViewer3DFrameSelection "Frame Selection"

#define kShortcutIDActionViewer3DFrameAll "frameAll"
#define kShortcutDescActionViewer3DFrameAll "Frame All"

#define kShortcutIDActionViewer3DPerspective "perspectiveView"
#define kShortcutDescActionViewer3DPerspective "Perspective View"

#define kShortcutIDActionViewer3DFront "frontView"
#define kShortcutDescActionViewer3DFront "Front View"

#define kShortcutIDActionViewer3DBack "backView"
#define kShortcutDescActionViewer3DBack "Back View"

#define kShortcutIDActionViewer3DRight "rightView"
#define kShortcutDescActionViewer3DRight "Right View"

#define kShortcutIDActionViewer3DLeft "leftView"
#define kShortcutDescActionViewer3DLeft "Left View"

#define kShortcutIDActionViewer3DTop "topView"
#define kShortcutDescActionViewer3DTop "Top View"

#define kShortcutIDActionViewer3DBottom "bottomView"
#define kShortcutDescActionViewer3DBottom "Bottom View"

#define kShortcutIDActionViewer3DLockView "lockView"
#define kShortcutDescActionViewer3DLockView "Lock View to Camera"

#define kShortcutIDActionViewer3DWireframe "wireframe"
#define kShortcutDescActionViewer3DWireframe "Wireframe"

#define kShortcutIDActionViewer3DShaded "shaded"
#define kShortcutDescActionViewer3DShaded "Shaded"

#define kShortcutIDActionViewer3DUnshaded "unshaded"
#define kShortcutDescActionViewer3DUnshaded "Unshaded"

#define kShortcutIDActionViewer3DShowGrid "showGrid"
#define kShortcutDescActionViewer3DShowGrid "Show Grid"

#define kShortcutIDActionViewer3DShowGuides "showGuides"
#define kShortcutDescActionViewer3DShowGuides "Show Guides"

#define kShortcutIDActionViewer3DSelectTool "selectTool"
#define kShortcutDescActionViewer3DSelectTool "Select Tool"

#define kShortcutIDActionViewer3DTranslateTool "translateTool"
#define kShortcutDescActionViewer3DTranslateTool "Translate Tool"

#define kShortcutIDActionViewer3DRotateTool "rotateTool"
#define kShortcutDescActionViewer3DRotateTool "Rotate Tool"

#define kShortcutIDActionViewer3DScaleTool "scaleTool"
#define kShortcutDescActionViewer3DScaleTool "Scale Tool"

#define kShortcutIDActionViewer3DTransformTool "transformTool"
#define kShortcutDescActionViewer3DTransformTool "Transform Tool"

#define kShortcutIDActionViewer3DNodeHandleTool "nodeHandleTool"
#define kShortcutDescActionViewer3DNodeHandleTool "Node Handle Tool"

#define kShortcutIDActionViewer3DCycleTool "cycleTransformTool"
#define kShortcutDescActionViewer3DCycleTool "Cycle Transform Tool"

#define kShortcutIDActionViewer3DToggleSpace "toggleTransformSpace"
#define kShortcutDescActionViewer3DToggleSpace "Toggle Local/World Space"

#define kShortcutIDActionViewer3DTogglePivot "toggleTransformPivot"
#define kShortcutDescActionViewer3DTogglePivot "Toggle Selection Centre/Current Prim Pivot"

#define kShortcutIDActionViewer3DTogglePivotMode "togglePivotMode"
#define kShortcutDescActionViewer3DTogglePivotMode "Toggle Pivot Mode"

#define kShortcutIDActionViewer3DHandleBigger "transformHandleBigger"
#define kShortcutDescActionViewer3DHandleBigger "Bigger Transform Handle"

#define kShortcutIDActionViewer3DHandleSmaller "transformHandleSmaller"
#define kShortcutDescActionViewer3DHandleSmaller "Smaller Transform Handle"

#define kShortcutIDActionViewer3DTogglePersistent "togglePersistentHandle"
#define kShortcutDescActionViewer3DTogglePersistent "Toggle Persistent Handle"

#define kShortcutIDActionViewer3DToggleDetach "toggleDetachedHandle"
#define kShortcutDescActionViewer3DToggleDetach "Toggle Detached Handle"

#define kShortcutIDActionViewer3DKeyTransform "keyTransform"
#define kShortcutDescActionViewer3DKeyTransform "Key Transform"

#define kShortcutIDActionViewer3DToggleSnap "toggleSnap"
#define kShortcutDescActionViewer3DToggleSnap "Toggle Snapping"

#define kShortcutIDActionViewer3DSnapHold "snapHold"
#define kShortcutDescActionViewer3DSnapHold "Snap (Hold)"

#define kShortcutIDActionViewer3DSetSelectionOnNode "setSelectionOnCurrentNode"
#define kShortcutDescActionViewer3DSetSelectionOnNode "Set Selection on Current Node"

#define kShortcutIDActionViewer3DCreateFromSelection "createNodeFromSelection"
#define kShortcutDescActionViewer3DCreateFromSelection "Create Node from Selection"

#define kShortcutIDActionViewer3DBakePaint "bakePaint"
#define kShortcutDescActionViewer3DBakePaint "Bake Paint"

#define kShortcutIDActionViewer3DDrawPassThrough "drawStatePassThrough"
#define kShortcutDescActionViewer3DDrawPassThrough "Draw Pass Through"

#define kShortcutIDActionViewer3DDrawGeometry "drawStateGeometry"
#define kShortcutDescActionViewer3DDrawGeometry "Draw Geometry"

#define kShortcutIDActionViewer3DDrawGeometryLoad "drawStateGeometryLoad"
#define kShortcutDescActionViewer3DDrawGeometryLoad "Draw Geometry (Load Payloads)"

#define kShortcutIDActionViewer3DDrawParentBBox "drawStateParentBBox"
#define kShortcutDescActionViewer3DDrawParentBBox "BBox Parent"

#define kShortcutIDActionViewer3DPickwalkParent "pickwalkParent"
#define kShortcutDescActionViewer3DPickwalkParent "Pickwalk Parent"

#define kShortcutIDActionViewer3DPickwalkChild "pickwalkChild"
#define kShortcutDescActionViewer3DPickwalkChild "Pickwalk Child"

#define kShortcutIDActionViewer3DPickwalkPrevSibling "pickwalkPrevSibling"
#define kShortcutDescActionViewer3DPickwalkPrevSibling "Pickwalk Previous Sibling"

#define kShortcutIDActionViewer3DPickwalkNextSibling "pickwalkNextSibling"
#define kShortcutDescActionViewer3DPickwalkNextSibling "Pickwalk Next Sibling"

#define kShortcutIDActionViewer3DPickObjects "geoPickObjects"
#define kShortcutDescActionViewer3DPickObjects "Pick Objects"

#define kShortcutIDActionViewer3DPickPoints "geoPickPoints"
#define kShortcutDescActionViewer3DPickPoints "Pick Points"

#define kShortcutIDActionViewer3DPickEdges "geoPickEdges"
#define kShortcutDescActionViewer3DPickEdges "Pick Edges"

#define kShortcutIDActionViewer3DPickPrimitives "geoPickPrimitives"
#define kShortcutDescActionViewer3DPickPrimitives "Pick Primitives"

#define kShortcutIDActionViewer3DUVPickVertices "uvPickVertices"
#define kShortcutDescActionViewer3DUVPickVertices "UV Pick Vertices"
#define kShortcutIDActionViewer3DUVTearOff "uvTearOff"
#define kShortcutDescActionViewer3DUVTearOff "UV Tear Off"

#define kShortcutIDActionViewer3DGrowSelection "geoGrowSelection"
#define kShortcutDescActionViewer3DGrowSelection "Grow Selection"

#define kShortcutIDActionViewer3DShrinkSelection "geoShrinkSelection"
#define kShortcutDescActionViewer3DShrinkSelection "Shrink Selection"

#define kShortcutIDActionViewer3DConvertToPoints "geoConvertToPoints"
#define kShortcutDescActionViewer3DConvertToPoints "Convert to Points"

#define kShortcutIDActionViewer3DConvertToEdges "geoConvertToEdges"
#define kShortcutDescActionViewer3DConvertToEdges "Convert to Edges"

#define kShortcutIDActionViewer3DConvertToPrimitives "geoConvertToPrimitives"
#define kShortcutDescActionViewer3DConvertToPrimitives "Convert to Primitives"

#define kShortcutIDActionViewer3DReselect "geoReselect"
#define kShortcutDescActionViewer3DReselect "Reselect for Current Node"

#define kShortcutIDActionViewer3DPatternSelect "geoPatternSelect"
#define kShortcutDescActionViewer3DPatternSelect "Select by Pattern"

#define kShortcutIDActionViewer3DRenderRegion "toggleRenderRegion"
#define kShortcutDescActionViewer3DRenderRegion "Toggle Render Region"

#define kShortcutIDActionViewer3DUVSelectAll "uvSelectAll"
#define kShortcutDescActionViewer3DUVSelectAll "UV Select All"

#define kShortcutIDActionViewer3DUVInvertSelection "uvInvertSelection"
#define kShortcutDescActionViewer3DUVInvertSelection "UV Invert Selection"

#define kShortcutIDActionViewer3DUVRemovePin "uvRemovePin"
#define kShortcutDescActionViewer3DUVRemovePin "UV Remove Pin"

#define kShortcutIDActionViewer3DUVAlignUMin "uvAlignUMin"
#define kShortcutDescActionViewer3DUVAlignUMin "UV Align U Min"

#define kShortcutIDActionViewer3DUVAlignUMax "uvAlignUMax"
#define kShortcutDescActionViewer3DUVAlignUMax "UV Align U Max"

#define kShortcutIDActionViewer3DUVAlignUCentre "uvAlignUCentre"
#define kShortcutDescActionViewer3DUVAlignUCentre "UV Align U Centre"

#define kShortcutIDActionViewer3DUVAlignVMin "uvAlignVMin"
#define kShortcutDescActionViewer3DUVAlignVMin "UV Align V Min"

#define kShortcutIDActionViewer3DUVAlignVMax "uvAlignVMax"
#define kShortcutDescActionViewer3DUVAlignVMax "UV Align V Max"

#define kShortcutIDActionViewer3DUVAlignVCentre "uvAlignVCentre"
#define kShortcutDescActionViewer3DUVAlignVCentre "UV Align V Centre"

#define kShortcutIDActionViewer3DUVStraighten "uvStraighten"
#define kShortcutDescActionViewer3DUVStraighten "UV Straighten"

#define kShortcutIDActionViewer3DUVStraightenEvenly "uvStraightenEvenly"
#define kShortcutDescActionViewer3DUVStraightenEvenly "UV Straighten Evenly"

#define kShortcutIDActionViewer3DToggleUVView "toggleUVView"
#define kShortcutDescActionViewer3DToggleUVView "Toggle UV View"

#define kShortcutIDToggleWipe "toggleWipe"
#define kShortcutDescToggleWipe "Toggle Wipe"

#define kShortcutIDCenterWipe "centerWipe"
#define kShortcutDescCenterWipe "Center Wipe on Mouse"

#define kShortcutIDNextLayer "nextLayer"
#define kShortcutDescNextLayer "Next Layer"

#define kShortcutIDPrevLayer "prevLayer"
#define kShortcutDescPrevLayer "Previous Layer"

#define kShortcutIDSwitchInputAAndB "switchAB"
#define kShortcutDescSwitchInputAAndB "Switch Input A and B"

#define kShortcutIDPrevView "prevView"
#define kShortcutDescPrevView "Previous View"

#define kShortcutIDNextView "nextView"
#define kShortcutDescNextView "Next View"
///////////PLAYER SHORTCUTS

#define kShortcutIDActionPlayerPrevious "prev"
#define kShortcutDescActionPlayerPrevious "Previous Frame"

#define kShortcutIDActionPlayerNext "next"
#define kShortcutDescActionPlayerNext "Next Frame"

#define kShortcutIDActionPlayerBackward "backward"
#define kShortcutDescActionPlayerBackward "Play Backward"

#define kShortcutIDActionPlayerForward "forward"
#define kShortcutDescActionPlayerForward "Play Forward"

#define kShortcutIDActionPlayerStop "stop"
#define kShortcutDescActionPlayerStop "Stop"

#define kShortcutIDActionPlayerPrevIncr "prevIncr"
#define kShortcutDescActionPlayerPrevIncr "Go to Current Frame Minus Increment"

#define kShortcutIDActionPlayerNextIncr "nextIncr"
#define kShortcutDescActionPlayerNextIncr "Go to Current Frame Plus Increment"

#define kShortcutIDActionPlayerPrevKF "prevKF"
#define kShortcutDescActionPlayerPrevKF "Go to Previous Keyframe"

#define kShortcutIDActionPlayerNextKF "nextKF"
#define kShortcutDescActionPlayerNextKF "Go to Next Keyframe"

#define kShortcutIDActionPlayerFirst "first"
#define kShortcutDescActionPlayerFirst "Go to First Frame"

#define kShortcutIDActionPlayerLast "last"
#define kShortcutDescActionPlayerLast "Go to Last Frame"

#define kShortcutIDActionPlayerPlaybackIn "pbIn"
#define kShortcutDescActionPlayerPlaybackIn "Set Playback \"In\" Point"

#define kShortcutIDActionPlayerPlaybackOut "pbOut"
#define kShortcutDescActionPlayerPlaybackOut "Set Playback \"Out\" Point"

///////////NODEGRAPH SHORTCUTS

#define kShortcutIDActionGraphRearrangeNodes "rearrange"
#define kShortcutDescActionGraphRearrangeNodes "Rearrange Nodes"

#define kShortcutIDActionGraphRemoveNodes "remove"
#define kShortcutDescActionGraphRemoveNodes "Remove Nodes"

#define kShortcutIDActionGraphShowLinkLines "showLinkLines"
#define kShortcutDescActionGraphShowLinkLines "Show Link Lines"

#define kShortcutIDActionGraphTemplateDisplay "templateDisplay"
#define kShortcutDescActionGraphTemplateDisplay "Template Display"

#define kShortcutIDActionGraphShowGpuRegions "showGpuRegions"
#define kShortcutDescActionGraphShowGpuRegions "Show GPU Regions"

#define kShortcutIDActionGraphNavigateUpstream "navigateUp"
#define kShortcutDescActionGraphNavigateUpstream "Navigate Tree Upward"

#define kShortcutIDActionGraphNavigateDownstream "navigateDown"
#define kShortcutDescActionGraphNavigateDownstram "Navigate Tree Downward"

#define kShortcutIDActionGraphSelectUp "selUp"
#define kShortcutDescActionGraphSelectUp "Select Tree Upward"

#define kShortcutIDActionGraphSelectAllUpstream "selAllUpstream"
#define kShortcutDescActionGraphSelectAllUpstream "Select All Upstream"

#define kShortcutIDActionGraphSelectDown "selDown"
#define kShortcutDescActionGraphSelectDown "Select Tree Downward"

#define kShortcutIDActionGraphSelectAll "selectAll"
#define kShortcutDescActionGraphSelectAll "Select All Nodes"

#define kShortcutIDActionGraphSelectAllVisible "selectAllVisible"
#define kShortcutDescActionGraphSelectAllVisible "Select All Visible Nodes"

#define kShortcutIDActionGraphHideInputs "hideInputs"
#define kShortcutDescActionGraphHideInputs "Hide inputs"

#define kShortcutIDActionGraphSwitchInputs "switchInputs"
#define kShortcutDescActionGraphSwitchInputs "Switch Inputs 1 and 2"

#define kShortcutIDActionGraphCopy "copy"
#define kShortcutDescActionGraphCopy "Copy Nodes"

#define kShortcutIDActionGraphPaste "paste"
#define kShortcutDescActionGraphPaste "Paste Nodes"

#define kShortcutIDActionGraphCreateLinkedNode "createLinkedNode"
#define kShortcutDescActionGraphCreateLinkedNode "Create Linked Node"

#define kShortcutIDActionGraphUnlinkNode "unlinkNode"
#define kShortcutDescActionGraphUnlinkNode "Unlink Node"

#define kShortcutIDActionGraphCut "cut"
#define kShortcutDescActionGraphCut "Cut Nodes"

#define kShortcutIDActionGraphDuplicate "duplicate"
#define kShortcutDescActionGraphDuplicate "Duplicate Nodes"

#define kShortcutIDActionGraphDisableNodes "disable"
#define kShortcutDescActionGraphDisableNodes "Disable Nodes"

#define kShortcutIDActionGraphToggleAutoPreview "toggleAutoPreview"
#define kShortcutDescActionGraphToggleAutoPreview "Toggle Auto Previews"

#define kShortcutIDActionGraphToggleAutoTurbo "toggleAutoTurbo"
#define kShortcutDescActionGraphToggleAutoTurbo "Toggle Auto Turbo"

#define kShortcutIDActionGraphTogglePreview "togglePreview"
#define kShortcutDescActionGraphTogglePreview "Toggle Preview Images"

#define kShortcutIDActionGraphToolbarModeUniversal "toolbarModeUniversal"
#define kShortcutDescActionGraphToolbarModeUniversal "Toolbar Mode: Universal"
#define kShortcutIDActionGraphToolbarModeUSD "toolbarModeUSD"
#define kShortcutDescActionGraphToolbarModeUSD "Toolbar Mode: USD"
#define kShortcutIDActionGraphToolbarModeGeometry "toolbarModeGeometry"
#define kShortcutDescActionGraphToolbarModeGeometry "Toolbar Mode: Geometry"

// Node shortcuts for the Merge menu's actions, in the kShortcutGroupNodes group next to the plug-in
// shortcuts. The IDs double as the nodes menu actions' object names (see initGui.py).
#define kShortcutIDActionMergeMask "MergePresetMask"
#define kShortcutDescActionMergeMask "Merge Mask"
#define kShortcutIDActionMergeStencil "MergePresetStencil"
#define kShortcutDescActionMergeStencil "Merge Stencil"
#define kShortcutIDActionMergeMaskAllLayers "MergeMaskAllLayers"
#define kShortcutDescActionMergeMaskAllLayers "Merge Mask All Layers"
#define kShortcutIDActionMergeStencilAllLayers "MergeStencilAllLayers"
#define kShortcutDescActionMergeStencilAllLayers "Merge Stencil All Layers"

#define kShortcutIDActionGraphForcePreview "preview"
#define kShortcutDescActionGraphForcePreview "Refresh Preview Images"

#define kShortcutIDActionGraphShowCacheSize "cacheSize"
#define kShortcutDescActionGraphShowCacheSize "Display Cache Memory Consumption"

#define kShortcutIDActionGraphOpenNodePanel "openSettingsPanel"
#define kShortcutDescActionGraphOpenNodePanel "Open Node Settings Panel"

#define kShortcutIDActionGraphFrameNodes "frameNodes"
#define kShortcutDescActionGraphFrameNodes "Center on All Nodes"

#define kShortcutIDActionGraphNextMergeConflict "nextMergeConflict"
#define kShortcutDescActionGraphNextMergeConflict "Next Conflict"

#define kShortcutIDActionGraphPreviousMergeConflict "previousMergeConflict"
#define kShortcutDescActionGraphPreviousMergeConflict "Previous Conflict"

#define kShortcutIDActionGraphNextComparisonChange "nextComparisonChange"
#define kShortcutDescActionGraphNextComparisonChange "Next Change"

#define kShortcutIDActionGraphPreviousComparisonChange "previousComparisonChange"
#define kShortcutDescActionGraphPreviousComparisonChange "Previous Change"

#define kShortcutIDActionGraphFindNode "findNode"
#define kShortcutDescActionGraphFindNode "Find"

#define kShortcutIDActionGraphCreateNode "createNode"
#define kShortcutDescActionGraphCreateNode "Create Node"

#define kShortcutIDActionGraphRenameNode "renameNode"
#define kShortcutDescActionGraphRenameNode "Rename Node"

#define kShortcutIDActionGraphExtractNode "extractNode"
#define kShortcutDescActionGraphExtractNode "Extract Node"

#define kShortcutIDActionGraphMakeGroup "makeGroup"
#define kShortcutDescActionGraphMakeGroup "Group from Selection"

#define kShortcutIDActionGraphExpandGroup "expandGroup"
#define kShortcutDescActionGraphExpandGroup "Expand Group"

#define kShortcutIDActionGraphAnchor "anchor"
#define kShortcutDescActionGraphAnchor "Anchor"

#define kShortcutIDActionGraphCreateAnchor "createAnchor"
#define kShortcutDescActionGraphCreateAnchor "Create Anchor"

#define kShortcutIDActionGraphCreateAnchorLink "createAnchorLink"
#define kShortcutDescActionGraphCreateAnchorLink "Create Link"

#define kShortcutIDActionGraphCreateLocalLink "createLocalLink"
#define kShortcutDescActionGraphCreateLocalLink "Create Local Link"

#define kShortcutIDActionGraphJumpToAnchor "jumpToAnchor"
#define kShortcutDescActionGraphJumpToAnchor "Jump To Anchor"

#define kShortcutIDActionGraphCycleAnchorLinks "cycleAnchorLinks"
#define kShortcutDescActionGraphCycleAnchorLinks "Cycle Anchor Links"

#define kShortcutIDActionGraphFindAnchor "findAnchor"
#define kShortcutDescActionGraphFindAnchor "Find Anchor"

#define kShortcutIDActionGraphLinkToAnchor "linkToAnchor"
#define kShortcutDescActionGraphLinkToAnchor "Link To Anchor"

#define kShortcutIDActionGraphLabelLarge "labelLarge"
#define kShortcutDescActionGraphLabelLarge "Label Large"

#define kShortcutIDActionGraphLabelMedium "labelMedium"
#define kShortcutDescActionGraphLabelMedium "Label Medium"

#define kShortcutIDActionGraphLabelSmall "labelSmall"
#define kShortcutDescActionGraphLabelSmall "Label Small"

#define kShortcutIDActionGraphAppendToLabel "appendToLabel"
#define kShortcutDescActionGraphAppendToLabel "Append To Label"

#define kShortcutIDActionGraphNavigateBack "navigateBack"
#define kShortcutDescActionGraphNavigateBack "Navigate Back"

#define kShortcutIDActionGraphNavigateForward "navigateForward"
#define kShortcutDescActionGraphNavigateForward "Navigate Forward"

#define kShortcutIDActionGraphConnectSelectedToLast "connectSelectedToLast"
#define kShortcutDescActionGraphConnectSelectedToLast "Connect Later-Selected Nodes into First Selected"

#define kShortcutIDActionGraphConnectLastToSelected "connectLastToSelected"
#define kShortcutDescActionGraphConnectLastToSelected "Connect Earlier-Selected Nodes into Last Selected"

#define kShortcutIDActionGraphFeedFirstIntoLater "feedFirstIntoLater"
#define kShortcutDescActionGraphFeedFirstIntoLater "Connect First Selected into Later-Selected Nodes"

#define kShortcutIDActionGraphFeedLastIntoOthers "feedLastIntoOthers"
#define kShortcutDescActionGraphFeedLastIntoOthers "Connect Last Selected into Other Selected Nodes"

#define kShortcutIDActionGraphLockViewerInput1 "lockViewerInput1"
#define kShortcutDescActionGraphLockViewerInput1 "Lock Viewer Input 1"

#define kShortcutIDActionGraphLockViewerInput2 "lockViewerInput2"
#define kShortcutDescActionGraphLockViewerInput2 "Lock Viewer Input 2"

#define kShortcutIDActionGraphLockViewerInput3 "lockViewerInput3"
#define kShortcutDescActionGraphLockViewerInput3 "Lock Viewer Input 3"

#define kShortcutIDActionGraphLockViewerInput4 "lockViewerInput4"
#define kShortcutDescActionGraphLockViewerInput4 "Lock Viewer Input 4"

#define kShortcutIDActionGraphLockViewerInput5 "lockViewerInput5"
#define kShortcutDescActionGraphLockViewerInput5 "Lock Viewer Input 5"

#define kShortcutIDActionGraphLockViewerInput6 "lockViewerInput6"
#define kShortcutDescActionGraphLockViewerInput6 "Lock Viewer Input 6"

#define kShortcutIDActionGraphLockViewerInput7 "lockViewerInput7"
#define kShortcutDescActionGraphLockViewerInput7 "Lock Viewer Input 7"

#define kShortcutIDActionGraphLockViewerInput8 "lockViewerInput8"
#define kShortcutDescActionGraphLockViewerInput8 "Lock Viewer Input 8"

#define kShortcutIDActionGraphLockViewerInput9 "lockViewerInput9"
#define kShortcutDescActionGraphLockViewerInput9 "Lock Viewer Input 9"

#define kShortcutIDActionGraphLockViewerInput10 "lockViewerInput10"
#define kShortcutDescActionGraphLockViewerInput10 "Lock Viewer Input 10"

#define kShortcutIDActionGraphUnlockViewerInput1 "unlockViewerInput1"
#define kShortcutDescActionGraphUnlockViewerInput1 "Unlock Viewer Input 1"

#define kShortcutIDActionGraphUnlockViewerInput2 "unlockViewerInput2"
#define kShortcutDescActionGraphUnlockViewerInput2 "Unlock Viewer Input 2"

#define kShortcutIDActionGraphUnlockViewerInput3 "unlockViewerInput3"
#define kShortcutDescActionGraphUnlockViewerInput3 "Unlock Viewer Input 3"

#define kShortcutIDActionGraphUnlockViewerInput4 "unlockViewerInput4"
#define kShortcutDescActionGraphUnlockViewerInput4 "Unlock Viewer Input 4"

#define kShortcutIDActionGraphUnlockViewerInput5 "unlockViewerInput5"
#define kShortcutDescActionGraphUnlockViewerInput5 "Unlock Viewer Input 5"

#define kShortcutIDActionGraphUnlockViewerInput6 "unlockViewerInput6"
#define kShortcutDescActionGraphUnlockViewerInput6 "Unlock Viewer Input 6"

#define kShortcutIDActionGraphUnlockViewerInput7 "unlockViewerInput7"
#define kShortcutDescActionGraphUnlockViewerInput7 "Unlock Viewer Input 7"

#define kShortcutIDActionGraphUnlockViewerInput8 "unlockViewerInput8"
#define kShortcutDescActionGraphUnlockViewerInput8 "Unlock Viewer Input 8"

#define kShortcutIDActionGraphUnlockViewerInput9 "unlockViewerInput9"
#define kShortcutDescActionGraphUnlockViewerInput9 "Unlock Viewer Input 9"

#define kShortcutIDActionGraphUnlockViewerInput10 "unlockViewerInput10"
#define kShortcutDescActionGraphUnlockViewerInput10 "Unlock Viewer Input 10"

///////////CURVEEDITOR SHORTCUTS
#define kShortcutIDActionCurveEditorRemoveKeys "remove"
#define kShortcutDescActionCurveEditorRemoveKeys "Delete Keyframes"

#define kShortcutIDActionCurveEditorConstant "constant"
#define kShortcutDescActionCurveEditorConstant "Constant Interpolation"

#define kShortcutIDActionCurveEditorLinear "linear"
#define kShortcutDescActionCurveEditorLinear "Linear Interpolation"

#define kShortcutIDActionCurveEditorSmooth "smooth"
#define kShortcutDescActionCurveEditorSmooth "Smooth Interpolation"

#define kShortcutIDActionCurveEditorCatmullrom "catmullrom"
#define kShortcutDescActionCurveEditorCatmullrom "Catmull-Rom Interpolation"

#define kShortcutIDActionCurveEditorCubic "cubic"
#define kShortcutDescActionCurveEditorCubic "Cubic Interpolation"

#define kShortcutIDActionCurveEditorHorizontal "horiz"
#define kShortcutDescActionCurveEditorHorizontal "Horizontal Interpolation"

#define kShortcutIDActionCurveEditorBreak "break"
#define kShortcutDescActionCurveEditorBreak "Break"

#define kShortcutIDActionCurveEditorFree "free"
#define kShortcutDescActionCurveEditorFree "Free Interpolation"
#define kShortcutIDActionCurveEditorJoin "join"
#define kShortcutDescActionCurveEditorJoin "Join"

#define kShortcutIDActionCurveEditorSelectAll "selectAll"
#define kShortcutDescActionCurveEditorSelectAll "Select All Keyframes"

#define kShortcutIDActionCurveEditorCenterAll "frameAll"
#define kShortcutDescActionCurveEditorCenterAll "Frame All Curves"

#define kShortcutIDActionCurveEditorCenter "center"
#define kShortcutDescActionCurveEditorCenter "Center on Curve"

#define kShortcutIDActionCurveEditorCopy "copy"
#define kShortcutDescActionCurveEditorCopy "Copy Keyframes"

#define kShortcutIDActionCurveEditorPaste "paste"
#define kShortcutDescActionCurveEditorPaste "Paste Keyframes"

// Dope Sheet Editor shortcuts
#define kShortcutIDActionDopeSheetEditorDeleteKeys "deleteKeys"
#define kShortcutDescActionDopeSheetEditorDeleteKeys "Delete Selected Keyframes"

#define kShortcutIDActionDopeSheetEditorFrameSelection "frameonselection"
#define kShortcutDescActionDopeSheetEditorFrameSelection "Frame on Selection"

#define kShortcutIDActionDopeSheetEditorSelectAllKeyframes "selectall"
#define kShortcutDescActionDopeSheetEditorSelectAllKeyframes "Select All"

#define kShortcutIDActionDopeSheetEditorRenameNode "renamenode"
#define kShortcutDescActionDopeSheetEditorRenameNode "Rename Node"

#define kShortcutIDActionDopeSheetEditorCopySelectedKeyframes "copyselectedkeyframes"
#define kShortcutDescActionDopeSheetEditorCopySelectedKeyframes "Copy Selected Keyframes"

#define kShortcutIDActionDopeSheetEditorPasteKeyframes "pastekeyframes"
#define kShortcutDescActionDopeSheetEditorPasteKeyframes "Paste Keyframes"

#define kShortcutIDActionDopeSheetEditorPasteKeyframesAbsolute "pastekeyframesAbs"
#define kShortcutDescActionDopeSheetEditorPasteKeyframesAbsolute "Paste Keyframes Absolute"

// Script editor shortcuts
#define kShortcutIDActionScriptEditorPrevScript "prevScript"
#define kShortcutDescActionScriptEditorPrevScript "Previous Script"

#define kShortcutIDActionScriptEditorNextScript "nextScript"
#define kShortcutDescActionScriptEditorNextScript "Next Script"

#define kShortcutIDActionScriptEditorClearHistory "clearHistory"
#define kShortcutDescActionScriptEditorClearHistory "Clear History"

#define kShortcutIDActionScriptExecScript "execScript"
#define kShortcutDescActionScriptExecScript "Execute Script"

#define kShortcutIDActionScriptClearOutput "clearOutput"
#define kShortcutDescActionScriptClearOutput "Clear Output Window"

#define kShortcutIDActionScriptShowOutput "showHideOutput"
#define kShortcutDescActionScriptShowOutput "Show/Hide Output Window"

NATRON_NAMESPACE_ENTER

inline
QKeySequence
makeKeySequence(const Qt::KeyboardModifiers & modifiers,
                Qt::Key key)
{
    int keys = 0;

    if ( modifiers.testFlag(Qt::ControlModifier) ) {
        keys |= Qt::CTRL;
    }
    if ( modifiers.testFlag(Qt::ShiftModifier) ) {
        keys |= Qt::SHIFT;
    }
    if ( modifiers.testFlag(Qt::AltModifier) ) {
        keys |= Qt::ALT;
    }
    if ( modifiers.testFlag(Qt::MetaModifier) ) {
        keys |= Qt::META;
    }
    if ( modifiers.testFlag(Qt::KeypadModifier) ) {
        keys |= Qt::KeypadModifier;
    }
    if (key != (Qt::Key)0) {
        keys |= key;
    }

    return QKeySequence(keys);
}

///This is tricky to do, what we do is we try to find the native strings of the modifiers
///in the sequence native's string. If we find them, we remove them. The last character
///is then the key symbol, we just have to call seq[0] to retrieve it.
inline void
extractKeySequence(const QKeySequence & seq,
                   Qt::KeyboardModifiers & modifiers,
                   Qt::Key & symbol)
{
    const QString nativeMETAStr = QKeySequence(Qt::META).toString(QKeySequence::NativeText);
    const QString nativeCTRLStr = QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText);
    const QString nativeSHIFTStr = QKeySequence(Qt::SHIFT).toString(QKeySequence::NativeText);
    const QString nativeALTStr = QKeySequence(Qt::ALT).toString(QKeySequence::NativeText);
    const QString nativeKeypadStr = QKeySequence(Qt::KeypadModifier).toString(QKeySequence::NativeText);
    QString nativeSeqStr = seq.toString(QKeySequence::NativeText);

    if (nativeSeqStr.indexOf(nativeMETAStr) != -1) {
        modifiers |= Qt::MetaModifier;
        nativeSeqStr = nativeSeqStr.remove(nativeMETAStr);
    }
    if (nativeSeqStr.indexOf(nativeCTRLStr) != -1) {
        modifiers |= Qt::ControlModifier;
        nativeSeqStr = nativeSeqStr.remove(nativeCTRLStr);
    }
    if (nativeSeqStr.indexOf(nativeSHIFTStr) != -1) {
        modifiers |= Qt::ShiftModifier;
        nativeSeqStr = nativeSeqStr.remove(nativeSHIFTStr);
    }
    if (nativeSeqStr.indexOf(nativeALTStr) != -1) {
        modifiers |= Qt::AltModifier;
        nativeSeqStr = nativeSeqStr.remove(nativeALTStr);
    }
    if (!nativeKeypadStr.isEmpty() && nativeSeqStr.indexOf(nativeKeypadStr) != -1) {
        modifiers |= Qt::KeypadModifier;
        nativeSeqStr = nativeSeqStr.remove(nativeKeypadStr);
    }

    ///The nativeSeqStr now contains only the symbol
    QKeySequence newSeq(nativeSeqStr, QKeySequence::NativeText);
    if (newSeq.count() > 0) {
        symbol = newSeq[0].key();
    } else {
        symbol = (Qt::Key)0;
    }
}

class BoundAction
{
public:

    bool editable;
    QString grouping; //< the grouping of the action, such as CurveEditor/
    QString actionID; //< the unique ID within the grouping
    QString description; //< the description that will be in the shortcut editor

    //There might be multiple combinations
    std::list<Qt::KeyboardModifiers> modifiers; //< the keyboard modifiers that must be held down during the action
    std::list<Qt::KeyboardModifiers> defaultModifiers; //< the default keyboard modifiers
    Qt::KeyboardModifiers ignoreMask; ///Mask of modifiers to ignore for this shortcut

    BoundAction()
        : editable(true)
        , ignoreMask(Qt::NoModifier)
    {
    }

    virtual ~BoundAction()
    {
    }
};


class ActionWithShortcut
    : public QAction
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

private:
    QString _group;

protected:

    std::vector<std::pair<QString, QKeySequence> > _shortcuts;

public:

    ActionWithShortcut(const std::string & group,
                       const std::string & actionID,
                       const std::string & actionDescription,
                       QObject* parent,
                       bool setShortcutOnAction = true);


    ActionWithShortcut(const std::string & group,
                       const std::list<std::string> & actionIDs,
                       const std::string & actionDescription,
                       QObject* parent,
                       bool setShortcutOnAction = true);


    const std::vector<std::pair<QString, QKeySequence> >& getShortcuts() const
    {
        return _shortcuts;
    }

    virtual ~ActionWithShortcut();
    virtual void setShortcutWrapper(const QString& actionID, const QKeySequence& shortcut);
};

/**
 * @brief Set the widget's tooltip and append in the tooltip the shortcut associated to the action.
 * This will be dynamically changed when the user edits the shortcuts from the editor.
 **/
#define setToolTipWithShortcut(group, actionID, tooltip, widget) ( widget->addAction( new ToolTipActionShortcut(group, actionID, tooltip, widget) ) )
#define setToolTipWithShortcut2(group, actionIDs, tooltip, widget) ( widget->addAction( new ToolTipActionShortcut(group, actionIDs, tooltip, widget) ) )

class ToolTipActionShortcut
    : public ActionWithShortcut
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    QWidget* _widget;
    QString _originalToolTip;
    bool _tooltipSetInternally;

public:

    /**
     * @brief Set a dynamic shortcut in the tooltip. Reference it with %1 where you want to place the shortcut.
     **/
    ToolTipActionShortcut(const std::string & group,
                          const std::string & actionID,
                          const std::string & toolip,
                          QWidget* parent);

    /**
     * @brief Same as above except that the tooltip can contain multiple shortcuts.
     * In that case the tooltip should reference shortcuts by doing so %1, %2 etc... where
     * %1 references the first actionID, %2 the second ,etc...
     **/
    ToolTipActionShortcut(const std::string & group,
                          const std::list<std::string> & actionIDs,
                          const std::string & toolip,
                          QWidget* parent);

    virtual ~ToolTipActionShortcut()
    {
    }

    virtual void setShortcutWrapper(const QString& actionID, const QKeySequence& shortcut) OVERRIDE FINAL;

private:

    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE FINAL;


    void setToolTipFromOriginalToolTip();
};

class KeyBoundAction
    : public BoundAction
{
public:

    //There might be multiple shortcuts
    std::list<Qt::Key> currentShortcut; //< the actual shortcut for the keybind
    std::list<Qt::Key> defaultShortcut; //< the default shortcut proposed by the dev team
    std::list<ActionWithShortcut*> actions; //< list of actions using this shortcut

    KeyBoundAction()
        : BoundAction()
        , currentShortcut()
        , defaultShortcut()
    {
    }

    virtual ~KeyBoundAction()
    {
    }

    void updateActionsShortcut()
    {
        for (std::list<ActionWithShortcut*>::iterator it = actions.begin(); it != actions.end(); ++it) {
            if ( !modifiers.empty() ) {
                (*it)->setShortcutWrapper( actionID, makeKeySequence( modifiers.front(), currentShortcut.front() ) );
            }
        }
    }
};

// Space held down, as a modifier of a mouse binding: Qt has no modifier for it, so the 3D view
// tracks the key and reports it with this bit, which Qt only sets for Mode_switch, a key the
// bindings never look at.
#define kShortcutModifierSpace Qt::GroupSwitchModifier

// Which gestures of its button a mouse binding stands for. Two bindings of a group may share a
// button and modifiers when one is a click and the other a drag.
enum MouseGestureEnum {
    eMouseGestureAny = 0, // the press itself
    eMouseGestureClick, // a press and release without moving
    eMouseGestureDrag, // a press and a move
    eMouseGestureWheel // the wheel; the binding's buttons are Qt::NoButton
};

struct MouseBinding {
    Qt::KeyboardModifiers modifiers;
    Qt::MouseButton button;
};

class MouseAction
    : public BoundAction
{
public:
    // One button per entry of modifiers, and of defaultModifiers for defaultButtons.
    std::list<Qt::MouseButton> buttons;
    std::list<Qt::MouseButton> defaultButtons;
    MouseGestureEnum gesture;

    MouseAction()
        : BoundAction()
        , buttons()
        , defaultButtons()
        , gesture(eMouseGestureAny)
    {
    }

    virtual ~MouseAction()
    {
    }

    // Whether one of the bindings is exactly modifiers (Control, Alt, Shift, Meta and
    // kShortcutModifierSpace) with button; button is ignored for a wheel action.
    bool matches(Qt::KeyboardModifiers modifiers, Qt::MouseButton button) const;

    std::vector<MouseBinding> getBindings() const;

    void setBindings(const std::vector<MouseBinding>& bindings);
};

// Whether two mouse actions of one group bound to the same combination would be ambiguous.
bool mouseGesturesOverlap(MouseGestureEnum a, MouseGestureEnum b);

// The modifiers a mouse binding is matched on: Control, Alt, Shift and Meta of modifiers, plus
// kShortcutModifierSpace when spaceHeld.
Qt::KeyboardModifiers mouseBindingModifiers(Qt::KeyboardModifiers modifiers, bool spaceHeld);

// Whether a mouse binding of the 3D viewer needs Space held.
bool viewer3DMouseBindingsUseSpace();

// Whether the 3D viewer's mouse action actionID is bound to button with modifiers. Without the GUI
// application manager, as in tests, the default navigation preset's bindings are matched instead.
bool viewer3DMatchesMouseBinding(const char* actionID, Qt::KeyboardModifiers modifiers, Qt::MouseButton button);

// A binding as the shortcut editor shows it, such as "Alt+LeftButton", "Space+MiddleButton" or
// "Ctrl+Wheel".
QString mouseBindingToString(const MouseBinding& binding, bool wheel);

/**
 * @brief The mouse bindings preset (a Settings::Viewer3DNavigationEnum other than Custom) gives
 * the 3D viewer's action actionID, in order. False if the preset does not cover the action, which
 * keeps its bindings.
 **/
bool getViewer3DNavigationPresetBindings(int preset, const QString& actionID, std::vector<MouseBinding>* bindings);

/**
 * @brief Gives action the bindings a reset restores: under the preset viewer3DNavigation (a
 * Settings::Viewer3DNavigationEnum), that preset's for a 3D viewer action it covers, otherwise the
 * action's registered defaults.
 **/
void resetMouseActionBindings(MouseAction* action, int viewer3DNavigation);

// A key action of the 3D viewer and its default binding.
struct Viewer3DKeyBinding {
    const char* actionID;
    const char* description;
    Qt::KeyboardModifiers modifiers;
    Qt::Key key;
    // A second default binding, none when altKey is 0.
    Qt::KeyboardModifiers altModifiers;
    Qt::Key altKey;
};

// The 3D viewer's key actions with their default bindings, in the Shortcut Editor's order.
const std::vector<Viewer3DKeyBinding>& getViewer3DDefaultKeyBindings();

/**
 * @brief Whether a 3D viewer key action only applies while the UV view is shown. Such an action may
 * share a key with one that only applies in the 3D view, since the UV view's key handler runs first.
 * Toggle UV View is not one: it works from both views.
 **/
bool isViewer3DUVViewOnlyAction(const char* actionID);

/**
 * @brief A scene graph panel command, an action of its toolbar in one scope, as a key action of
 * the 3D viewer group. None is bound by default. action is "load", "unload", a draw state name
 * (sceneDrawStateName()) or "clearBelow"; scope is "selected", "below", "assembly", "component" or
 * "subcomponent", as SceneViewport::loadRows() takes it. Below has no Unload or Clear Below.
 **/
struct SceneGraphBulkKeyBinding {
    std::string actionID;
    std::string description;
    std::string action;
    std::string scope;
};

// In the Shortcut Editor's order.
const std::vector<SceneGraphBulkKeyBinding>& getSceneGraphBulkKeyBindings();

/**
 * @brief The scene graph panel's Unfold One Level, Unfold All Below, Unfold To <kind> for the
 * built-in kinds and Fold All Below, as key actions of the 3D viewer group with the row menu
 * entries' object names as IDs; none is bound by default. action is "unfold" or "fold"; scope is
 * "oneLevel" (the selected rows alone), "below" or a kind.
 **/
const std::vector<SceneGraphBulkKeyBinding>& getSceneGraphFoldKeyBindings();

// Writes an action's bindings into settings, which must be inside the action's group.
void writeShortcutSettings(QSettings& settings, const QString& actionID, const BoundAction& action);

/**
 * @brief Reads an action's bindings back from settings, which must be inside the action's group;
 * an action with nothing saved keeps its bindings, and so does a non-editable mouse action whatever
 * is saved. Returns whether a key action read a non-empty key.
 **/
bool readShortcutSettings(QSettings& settings, const QString& actionID, BoundAction* action);

///All the shortcuts of a group matched against their
///internal id to find and match the action in the event handlers
typedef std::map<QString, BoundAction*> GroupShortcuts;

///All groups shortcuts mapped against the name of the group
typedef std::map<QString, GroupShortcuts> AppShortcuts;

NATRON_NAMESPACE_EXIT

#endif // ACTIONSHORTCUTS_H
