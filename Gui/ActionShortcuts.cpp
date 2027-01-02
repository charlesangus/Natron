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

#include "ActionShortcuts.h"

#include <stdexcept>

#include <QCoreApplication>
#include <QKeySequence>
#include <QWidget>

#include "Gui/GuiApplicationManager.h"

NATRON_NAMESPACE_ENTER

ActionWithShortcut::ActionWithShortcut(const std::string & group,
                                       const std::string & actionID,
                                       const std::string & actionDescription,
                                       QObject* parent,
                                       bool setShortcutOnAction)
    : QAction(parent)
    , _group( QString::fromUtf8( group.c_str() ) )
    , _shortcuts()
{
    // insert here the output of:
    // fgrep "#define kShortcutDescAction" ActionShortcuts.h | sed -e 's/#define /(void)QT_TR_NOOP(/' -e 's/ .*/);/'
    (void)QT_TR_NOOP(kShortcutDescActionNewProject);
    (void)QT_TR_NOOP(kShortcutDescActionOpenProject);
    (void)QT_TR_NOOP(kShortcutDescActionCloseProject);
    (void)QT_TR_NOOP(kShortcutDescActionReloadProject);
    (void)QT_TR_NOOP(kShortcutDescActionSaveProject);
    (void)QT_TR_NOOP(kShortcutDescActionSaveAsProject);
    (void)QT_TR_NOOP(kShortcutDescActionSaveAndIncrVersion);
    (void)QT_TR_NOOP(kShortcutDescActionExportProject);
    (void)QT_TR_NOOP(kShortcutDescActionPreferences);
    (void)QT_TR_NOOP(kShortcutDescActionQuit);
    (void)QT_TR_NOOP(kShortcutDescActionProjectSettings);
    (void)QT_TR_NOOP(kShortcutDescActionShowErrorLog);
    (void)QT_TR_NOOP(kShortcutDescActionNewViewer);
    (void)QT_TR_NOOP(kShortcutDescActionFullscreen);
    (void)QT_TR_NOOP(kShortcutDescActionShowWindowsConsole);
    (void)QT_TR_NOOP(kShortcutDescActionClearDiskCache);
    (void)QT_TR_NOOP(kShortcutDescActionClearPlaybackCache);
    (void)QT_TR_NOOP(kShortcutDescActionClearNodeCache);
    (void)QT_TR_NOOP(kShortcutDescActionClearPluginsLoadCache);
    (void)QT_TR_NOOP(kShortcutDescActionClearAllCaches);
    (void)QT_TR_NOOP(kShortcutDescActionFreeGpuMemory);
    (void)QT_TR_NOOP(kShortcutDescActionShowAbout);
    (void)QT_TR_NOOP(kShortcutDescActionRenderSelected);
    (void)QT_TR_NOOP(kShortcutDescActionEnableRenderStats);
    (void)QT_TR_NOOP(kShortcutDescActionToggleInteractive);
    (void)QT_TR_NOOP(kShortcutDescActionRenderAll);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput1);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput2);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput3);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput4);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput5);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput6);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput7);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput8);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput9);
    (void)QT_TR_NOOP(kShortcutDescActionConnectViewerToInput10);
    (void)QT_TR_NOOP(kShortcutDescActionShowPaneFullScreen);
    (void)QT_TR_NOOP(kShortcutDescActionImportLayout);
    (void)QT_TR_NOOP(kShortcutDescActionExportLayout);
    (void)QT_TR_NOOP(kShortcutDescActionDefaultLayout);
    (void)QT_TR_NOOP(kShortcutDescActionNextTab);
    (void)QT_TR_NOOP(kShortcutDescActionPrevTab);
    (void)QT_TR_NOOP(kShortcutDescActionCloseTab);
    (void)QT_TR_NOOP(kShortcutDescActionRenderCatalogueSnap);
    (void)QT_TR_NOOP(kShortcutDescActionRenderCatalogueToggle);
    (void)QT_TR_NOOP(kShortcutDescActionLuminance);
    (void)QT_TR_NOOP(kShortcutDescActionRed);
    (void)QT_TR_NOOP(kShortcutDescActionGreen);
    (void)QT_TR_NOOP(kShortcutDescActionBlue);
    (void)QT_TR_NOOP(kShortcutDescActionAlpha);
    (void)QT_TR_NOOP(kShortcutDescActionLuminanceA);
    (void)QT_TR_NOOP(kShortcutDescActionMatteOverlay);
    (void)QT_TR_NOOP(kShortcutDescActionRedA);
    (void)QT_TR_NOOP(kShortcutDescActionGreenA);
    (void)QT_TR_NOOP(kShortcutDescActionBlueA);
    (void)QT_TR_NOOP(kShortcutDescActionAlphaA);
    (void)QT_TR_NOOP(kShortcutDescActionFitViewer);
    (void)QT_TR_NOOP(kShortcutDescActionClipEnabled);
    (void)QT_TR_NOOP(kShortcutDescActionRefresh);
    (void)QT_TR_NOOP(kShortcutDescActionRefreshWithStats);
    (void)QT_TR_NOOP(kShortcutDescActionROIEnabled);
    (void)QT_TR_NOOP(kShortcutDescActionNewROI);
    (void)QT_TR_NOOP(kShortcutDescActionPauseViewer);
    (void)QT_TR_NOOP(kShortcutDescActionPauseViewerInputA);
    (void)QT_TR_NOOP(kShortcutDescActionProxyEnabled);
    (void)QT_TR_NOOP(kShortcutDescActionAutoProxyScrubbing);
    (void)QT_TR_NOOP(kShortcutDescActionProxyLevel2);
    (void)QT_TR_NOOP(kShortcutDescActionProxyLevel4);
    (void)QT_TR_NOOP(kShortcutDescActionProxyLevel8);
    (void)QT_TR_NOOP(kShortcutDescActionProxyLevel16);
    (void)QT_TR_NOOP(kShortcutDescActionProxyLevel32);
    (void)QT_TR_NOOP(kShortcutDescActionZoomLevel100);
    (void)QT_TR_NOOP(kShortcutDescActionZoomIn);
    (void)QT_TR_NOOP(kShortcutDescActionZoomOut);
    (void)QT_TR_NOOP(kShortcutDescActionHideOverlays);
    (void)QT_TR_NOOP(kShortcutDescActionHidePlayer);
    (void)QT_TR_NOOP(kShortcutDescActionHideTimeline);
    (void)QT_TR_NOOP(kShortcutDescActionHideLeft);
    (void)QT_TR_NOOP(kShortcutDescActionHideRight);
    (void)QT_TR_NOOP(kShortcutDescActionHideTop);
    (void)QT_TR_NOOP(kShortcutDescActionHideInfobar);
    (void)QT_TR_NOOP(kShortcutDescActionHideAll);
    (void)QT_TR_NOOP(kShortcutDescActionShowAll);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerPrevious);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerNext);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerBackward);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerForward);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerStop);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerPrevIncr);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerNextIncr);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerPrevKF);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerNextKF);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerFirst);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerLast);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerPlaybackIn);
    (void)QT_TR_NOOP(kShortcutDescActionPlayerPlaybackOut);
    (void)QT_TR_NOOP(kShortcutDescActionGraphRearrangeNodes);
    (void)QT_TR_NOOP(kShortcutDescActionGraphRemoveNodes);
    (void)QT_TR_NOOP(kShortcutDescActionGraphShowLinkLines);
    (void)QT_TR_NOOP(kShortcutDescActionGraphShowGpuRegions);
    (void)QT_TR_NOOP(kShortcutDescActionGraphTemplateDisplay);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNavigateUpstream);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNavigateDownstram);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSelectUp);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSelectAllUpstream);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSelectDown);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSelectAll);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSelectAllVisible);
    (void)QT_TR_NOOP(kShortcutDescActionGraphHideInputs);
    (void)QT_TR_NOOP(kShortcutDescActionGraphSwitchInputs);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCopy);
    (void)QT_TR_NOOP(kShortcutDescActionGraphPaste);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCreateLinkedNode);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlinkNode);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCut);
    (void)QT_TR_NOOP(kShortcutDescActionGraphDuplicate);
    (void)QT_TR_NOOP(kShortcutDescActionGraphDisableNodes);
    (void)QT_TR_NOOP(kShortcutDescActionGraphToggleAutoPreview);
    (void)QT_TR_NOOP(kShortcutDescActionGraphToggleAutoTurbo);
    (void)QT_TR_NOOP(kShortcutDescActionGraphToolbarModeUniversal);
    (void)QT_TR_NOOP(kShortcutDescActionGraphToolbarModeUSD);
    (void)QT_TR_NOOP(kShortcutDescActionGraphToolbarModeGeometry);
    (void)QT_TR_NOOP(kShortcutDescActionGraphTogglePreview);
    (void)QT_TR_NOOP(kShortcutDescActionGraphForcePreview);
    (void)QT_TR_NOOP(kShortcutDescActionGraphShowCacheSize);
    (void)QT_TR_NOOP(kShortcutDescActionGraphFrameNodes);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNextMergeConflict);
    (void)QT_TR_NOOP(kShortcutDescActionGraphPreviousMergeConflict);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNextComparisonChange);
    (void)QT_TR_NOOP(kShortcutDescActionGraphPreviousComparisonChange);
    (void)QT_TR_NOOP(kShortcutDescActionGraphFindNode);
    (void)QT_TR_NOOP(kShortcutDescActionGraphRenameNode);
    (void)QT_TR_NOOP(kShortcutDescActionGraphExtractNode);
    (void)QT_TR_NOOP(kShortcutDescActionGraphMakeGroup);
    (void)QT_TR_NOOP(kShortcutDescActionGraphAnchor);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCreateAnchor);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCreateAnchorLink);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCreateLocalLink);
    (void)QT_TR_NOOP(kShortcutDescActionGraphJumpToAnchor);
    (void)QT_TR_NOOP(kShortcutDescActionGraphCycleAnchorLinks);
    (void)QT_TR_NOOP(kShortcutDescActionGraphFindAnchor);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLinkToAnchor);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLabelLarge);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLabelMedium);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLabelSmall);
    (void)QT_TR_NOOP(kShortcutDescActionGraphAppendToLabel);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNavigateBack);
    (void)QT_TR_NOOP(kShortcutDescActionGraphNavigateForward);
    (void)QT_TR_NOOP(kShortcutDescActionGraphExpandGroup);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput1);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput2);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput3);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput4);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput5);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput6);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput7);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput8);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput9);
    (void)QT_TR_NOOP(kShortcutDescActionGraphLockViewerInput10);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput1);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput2);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput3);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput4);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput5);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput6);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput7);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput8);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput9);
    (void)QT_TR_NOOP(kShortcutDescActionGraphUnlockViewerInput10);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorRemoveKeys);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorConstant);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorLinear);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorSmooth);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorCatmullrom);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorCubic);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorHorizontal);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorBreak);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorFree);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorSelectAll);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorCenter);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorCopy);
    (void)QT_TR_NOOP(kShortcutDescActionCurveEditorPaste);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorDeleteKeys);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorFrameSelection);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorSelectAllKeyframes);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorRenameNode);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorCopySelectedKeyframes);
    (void)QT_TR_NOOP(kShortcutDescActionDopeSheetEditorPasteKeyframes);
    (void)QT_TR_NOOP(kShortcutDescActionScriptEditorPrevScript);
    (void)QT_TR_NOOP(kShortcutDescActionScriptEditorNextScript);
    (void)QT_TR_NOOP(kShortcutDescActionScriptEditorClearHistory);
    (void)QT_TR_NOOP(kShortcutDescActionScriptExecScript);
    (void)QT_TR_NOOP(kShortcutDescActionScriptClearOutput);
    (void)QT_TR_NOOP(kShortcutDescActionScriptShowOutput);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DFrameSelection);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DFrameAll);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DWireframe);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DShaded);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUnshaded);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DShowGrid);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DShowGuides);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DSelectTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DTranslateTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DRotateTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DScaleTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DTransformTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DNodeHandleTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DCycleTool);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DToggleSpace);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DTogglePivot);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DTogglePivotMode);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DHandleBigger);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DHandleSmaller);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DTogglePersistent);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DToggleDetach);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DKeyTransform);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickwalkParent);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickwalkChild);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickwalkPrevSibling);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickwalkNextSibling);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickObjects);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickPoints);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickEdges);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPickPrimitives);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVPickVertices);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVTearOff);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DGrowSelection);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DShrinkSelection);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DConvertToPoints);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DConvertToEdges);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DConvertToPrimitives);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DReselect);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DPatternSelect);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DRenderRegion);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVSelectAll);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVInvertSelection);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVRemovePin);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignUMin);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignUMax);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignUCentre);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignVMin);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignVMax);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVAlignVCentre);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVStraighten);
    (void)QT_TR_NOOP(kShortcutDescActionViewer3DUVStraightenEvenly);

    QString actionIDStr = QString::fromUtf8( actionID.c_str() );
    std::list<QKeySequence> seq = getKeybind(_group, actionIDStr);

    if ( seq.empty() ) {
        seq.push_back( QKeySequence() );
    }
    _shortcuts.push_back( std::make_pair( actionIDStr, seq.front() ) );
    assert ( !_group.isEmpty() && !actionIDStr.isEmpty() );
    if (setShortcutOnAction) {
        setShortcut( seq.front() );
    }
    appPTR->addShortcutAction(_group, actionIDStr, this);
    setShortcutContext(Qt::WindowShortcut);
    setText( tr( actionDescription.c_str() ) );
}

ActionWithShortcut::ActionWithShortcut(const std::string & group,
                                       const std::list<std::string> & actionIDs,
                                       const std::string & actionDescription,
                                       QObject* parent,
                                       bool setShortcutOnAction)
    : QAction(parent)
    , _group( QString::fromUtf8( group.c_str() ) )
    , _shortcuts()
{
    QKeySequence seq0;

    for (std::list<std::string>::const_iterator it = actionIDs.begin(); it != actionIDs.end(); ++it) {
        QString actionIDStr = QString::fromUtf8( it->c_str() );
        std::list<QKeySequence> seq = getKeybind(_group, actionIDStr);
        if ( seq.empty() ) {
            seq.push_back( QKeySequence() );
        }
        _shortcuts.push_back( std::make_pair( actionIDStr, seq.front() ) );
        if ( it == actionIDs.begin() ) {
            seq0 = seq.front();
        }
        appPTR->addShortcutAction(_group, actionIDStr, this);
    }
    assert ( !_group.isEmpty() && !actionIDs.empty() );
    if (setShortcutOnAction) {
        setShortcut(seq0);
    }

    setShortcutContext(Qt::WindowShortcut);
    setText( tr( actionDescription.c_str() ) );
}

ActionWithShortcut::~ActionWithShortcut()
{
    assert ( !_group.isEmpty() && !_shortcuts.empty() );
    for (std::size_t i = 0; i < _shortcuts.size(); ++i) {
        appPTR->removeShortcutAction(_group, _shortcuts[i].first, this);
    }
}

void
ActionWithShortcut::setShortcutWrapper(const QString& actionID,
                                       const QKeySequence& shortcut)
{
    for (std::size_t i = 0; i < _shortcuts.size(); ++i) {
        if (_shortcuts[i].first == actionID) {
            _shortcuts[i].second = shortcut;
        }
    }
    setShortcut(shortcut);
}

ToolTipActionShortcut::ToolTipActionShortcut(const std::string & group,
                                             const std::string & actionID,
                                             const std::string & toolip,
                                             QWidget* parent)
    : ActionWithShortcut(group, actionID, std::string(), parent, false)
    , _widget(parent)
    , _originalToolTip( QString::fromUtf8( toolip.c_str() ) )
    , _tooltipSetInternally(false)
{
    assert(parent);
    setToolTipFromOriginalToolTip();
    _widget->installEventFilter(this);
}

ToolTipActionShortcut::ToolTipActionShortcut(const std::string & group,
                                             const std::list<std::string> & actionIDs,
                                             const std::string & toolip,
                                             QWidget* parent)
    : ActionWithShortcut(group, actionIDs, std::string(), parent, false)
    , _widget(parent)
    , _originalToolTip( QString::fromUtf8( toolip.c_str() ) )
    , _tooltipSetInternally(false)
{
    assert(parent);
    setToolTipFromOriginalToolTip();
    _widget->installEventFilter(this);
}

void
ToolTipActionShortcut::setToolTipFromOriginalToolTip()
{
    QString finalToolTip = _originalToolTip;

    for (std::size_t i = 0; i < _shortcuts.size(); ++i) {
        finalToolTip = finalToolTip.arg( _shortcuts[i].second.toString(QKeySequence::NativeText) );
    }

    _tooltipSetInternally = true;
    _widget->setToolTip(finalToolTip);
    _tooltipSetInternally = false;
}

bool
ToolTipActionShortcut::eventFilter(QObject* watched,
                                   QEvent* event)
{
    if (watched != _widget) {
        return false;
    }
    if (event->type() == QEvent::ToolTipChange) {
        if (_tooltipSetInternally) {
            return false;
        }
        _originalToolTip = _widget->toolTip();
        setToolTipFromOriginalToolTip();
    }

    return false;
}

void
ToolTipActionShortcut::setShortcutWrapper(const QString& actionID,
                                          const QKeySequence& shortcut)
{
    for (std::size_t i = 0; i < _shortcuts.size(); ++i) {
        if (_shortcuts[i].first == actionID) {
            _shortcuts[i].second = shortcut;
        }
    }
    setToolTipFromOriginalToolTip();
}

static const Qt::KeyboardModifiers kMouseBindingModifierMask = Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier | kShortcutModifierSpace;

bool
MouseAction::matches(Qt::KeyboardModifiers mods,
                     Qt::MouseButton button) const
{
    mods &= kMouseBindingModifierMask;
    std::list<Qt::MouseButton>::const_iterator bit = buttons.begin();
    for (std::list<Qt::KeyboardModifiers>::const_iterator it = modifiers.begin(); it != modifiers.end(); ++it) {
        Qt::MouseButton b = (bit != buttons.end()) ? *bit : Qt::NoButton;
        if (bit != buttons.end()) {
            ++bit;
        }
        if ((*it & kMouseBindingModifierMask) != mods) {
            continue;
        }
        if ((gesture == eMouseGestureWheel) || ((b != Qt::NoButton) && (b == button))) {
            return true;
        }
    }

    return false;
}

std::vector<MouseBinding>
MouseAction::getBindings() const
{
    std::vector<MouseBinding> ret;
    std::list<Qt::MouseButton>::const_iterator bit = buttons.begin();
    for (std::list<Qt::KeyboardModifiers>::const_iterator it = modifiers.begin(); it != modifiers.end(); ++it) {
        MouseBinding b;
        b.modifiers = *it;
        b.button = (bit != buttons.end()) ? *bit : Qt::NoButton;
        if (bit != buttons.end()) {
            ++bit;
        }
        ret.push_back(b);
    }

    return ret;
}

void
MouseAction::setBindings(const std::vector<MouseBinding>& bindings)
{
    modifiers.clear();
    buttons.clear();
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        modifiers.push_back(bindings[i].modifiers);
        buttons.push_back((gesture == eMouseGestureWheel) ? Qt::NoButton : bindings[i].button);
    }
}

bool
mouseGesturesOverlap(MouseGestureEnum a,
                     MouseGestureEnum b)
{
    if ((a == eMouseGestureWheel) || (b == eMouseGestureWheel)) {
        return a == b;
    }

    return (a == eMouseGestureAny) || (b == eMouseGestureAny) || (a == b);
}

Qt::KeyboardModifiers
mouseBindingModifiers(Qt::KeyboardModifiers modifiers,
                      bool spaceHeld)
{
    Qt::KeyboardModifiers ret = modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
    if (spaceHeld) {
        ret |= kShortcutModifierSpace;
    }

    return ret;
}

bool
viewer3DMouseBindingsUseSpace()
{
    GuiApplicationManager* manager = dynamic_cast<GuiApplicationManager*>(AppManager::instance());
    if (!manager) {
        return false;
    }
    const AppShortcuts& shortcuts = manager->getAllShortcuts();
    AppShortcuts::const_iterator group = shortcuts.find(QString::fromUtf8(kShortcutGroupViewer3D));
    if (group == shortcuts.end()) {
        return false;
    }
    for (GroupShortcuts::const_iterator it = group->second.begin(); it != group->second.end(); ++it) {
        if (!dynamic_cast<const MouseAction*>(it->second)) {
            continue;
        }
        for (std::list<Qt::KeyboardModifiers>::const_iterator m = it->second->modifiers.begin(); m != it->second->modifiers.end(); ++m) {
            if (*m & kShortcutModifierSpace) {
                return true;
            }
        }
    }

    return false;
}

bool
viewer3DMatchesMouseBinding(const char* actionID,
                            Qt::KeyboardModifiers modifiers,
                            Qt::MouseButton button)
{
    if (GuiApplicationManager* manager = dynamic_cast<GuiApplicationManager*>(AppManager::instance())) {
        return manager->matchesMouseShortcut(kShortcutGroupViewer3D, actionID, modifiers, button);
    }
    MouseAction action;
    if (std::string(actionID) == kShortcutIDMouseViewer3DDollyWheel) {
        action.gesture = eMouseGestureWheel;
    }
    std::vector<MouseBinding> bindings;
    // Preset 0 is the default navigation preset.
    getViewer3DNavigationPresetBindings(0, QString::fromUtf8(actionID), &bindings);
    action.setBindings(bindings);

    return action.matches(modifiers, button);
}

QString
mouseBindingToString(const MouseBinding& binding,
                     bool wheel)
{
    QString ret;
    if (binding.modifiers & kShortcutModifierSpace) {
        ret.append(QCoreApplication::translate("ShortCutEditor", "Space"));
        ret.append(QLatin1Char('+'));
    }
    Qt::KeyboardModifiers keyMods = binding.modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
    ret.append(makeKeySequence(keyMods, (Qt::Key)0).toString(QKeySequence::NativeText));
    if (wheel) {
        ret.append(QCoreApplication::translate("ShortCutEditor", "Wheel"));

        return ret;
    }
    switch (binding.button) {
    case Qt::LeftButton:
        ret.append(QCoreApplication::translate("ShortCutEditor", "LeftButton"));
        break;
    case Qt::MiddleButton:
        ret.append(QCoreApplication::translate("ShortCutEditor", "MiddleButton"));
        break;
    case Qt::RightButton:
        ret.append(QCoreApplication::translate("ShortCutEditor", "RightButton"));
        break;
    default:
        break;
    }

    return ret;
}

void
resetMouseActionBindings(MouseAction* action,
                         int viewer3DNavigation)
{
    std::vector<MouseBinding> bindings;
    if ((action->grouping == QString::fromUtf8(kShortcutGroupViewer3D)) && getViewer3DNavigationPresetBindings(viewer3DNavigation, action->actionID, &bindings)) {
        action->setBindings(bindings);

        return;
    }
    action->modifiers = action->defaultModifiers;
    action->buttons = action->defaultButtons;
}

const std::vector<SceneGraphBulkKeyBinding>&
getSceneGraphBulkKeyBindings()
{
    static const std::vector<SceneGraphBulkKeyBinding> bindings = []() {
        struct Named {
            const char* id;
            const char* label;
        };
        const Named actions[] = {
            { "load", "Load" },
            { "unload", "Unload" },
            { "bbox", "Draw BBox" },
            { "passThrough", "Draw Pass Through" },
            { "geometry", "Draw Geometry" },
            { "geometryLoad", "Draw Geometry (Load Payloads)" },
            { "geometryForced", "Draw Geometry (Forced)" },
            { "geometryLoadForced", "Draw Geometry (Load, Forced)" },
            { "hide", "Hide" },
            { "clearBelow", "Clear Below" },
        };
        const Named scopes[] = {
            { "selected", "Selected" },
            { "below", "Below" },
            { "assembly", "Assembly" },
            { "component", "Component" },
            { "subcomponent", "Subcomponent" },
        };
        std::vector<SceneGraphBulkKeyBinding> all;
        for (const Named& action : actions) {
            const std::string id = action.id;
            const bool loads = (id == "load") || (id == "unload");
            for (const Named& scope : scopes) {
                const std::string where = scope.id;
                if ((where == "below") && ((id == "unload") || (id == "clearBelow"))) {
                    continue;
                }
                // Worded as the row menu's path, where Load has a Selected entry and Draw State's
                // own entries act on the selection.
                std::string description = std::string("Scene Graph: ") + action.label;
                if (where == "selected") {
                    if (loads) {
                        description += " Selected";
                    }
                } else if (where == "below") {
                    description += " Below";
                } else if (id == "unload") {
                    description += std::string(" Below ") + scope.label;
                } else if (id == "clearBelow") {
                    description += std::string(" Each ") + scope.label;
                } else {
                    description += std::string(" To ") + scope.label;
                }
                all.push_back(SceneGraphBulkKeyBinding { "sceneGraphBulk_" + id + "_" + where, description, id, where });
            }
        }

        return all;
    }();

    return bindings;
}

const std::vector<SceneGraphBulkKeyBinding>&
getSceneGraphFoldKeyBindings()
{
    static const std::vector<SceneGraphBulkKeyBinding> bindings = {
        { "sceneGraphUnfoldSelected", "Scene Graph: Unfold One Level", "unfold", "oneLevel" },
        { "sceneGraphUnfoldBelow", "Scene Graph: Unfold All Below", "unfold", "below" },
        { "sceneGraphUnfoldTo_assembly", "Scene Graph: Unfold To Assembly", "unfold", "assembly" },
        { "sceneGraphUnfoldTo_component", "Scene Graph: Unfold To Component", "unfold", "component" },
        { "sceneGraphUnfoldTo_subcomponent", "Scene Graph: Unfold To Subcomponent", "unfold", "subcomponent" },
        { "sceneGraphFoldBelow", "Scene Graph: Fold All Below", "fold", "below" },
    };

    return bindings;
}

bool
isViewer3DUVViewOnlyAction(const char* actionID)
{
    static const char* const kUVViewOnly[] = {
        kShortcutIDActionViewer3DUVPickVertices,
        kShortcutIDActionViewer3DUVTearOff,
        kShortcutIDActionViewer3DUVSelectAll,
        kShortcutIDActionViewer3DUVInvertSelection,
        kShortcutIDActionViewer3DUVRemovePin,
        kShortcutIDActionViewer3DUVAlignUMin,
        kShortcutIDActionViewer3DUVAlignUMax,
        kShortcutIDActionViewer3DUVAlignUCentre,
        kShortcutIDActionViewer3DUVAlignVMin,
        kShortcutIDActionViewer3DUVAlignVMax,
        kShortcutIDActionViewer3DUVAlignVCentre,
        kShortcutIDActionViewer3DUVStraighten,
        kShortcutIDActionViewer3DUVStraightenEvenly,
    };
    for (const char* id : kUVViewOnly) {
        if (std::string(id) == actionID) {
            return true;
        }
    }

    return false;
}

const std::vector<Viewer3DKeyBinding>&
getViewer3DDefaultKeyBindings()
{
    // The view keys are Nuke's.
    static const std::vector<Viewer3DKeyBinding> bindings = {
        { kShortcutIDActionViewer3DFrameSelection, kShortcutDescActionViewer3DFrameSelection, Qt::NoModifier, Qt::Key_F, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DFrameAll, kShortcutDescActionViewer3DFrameAll, Qt::NoModifier, Qt::Key_A, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DPerspective, kShortcutDescActionViewer3DPerspective, Qt::NoModifier, Qt::Key_V, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DFront, kShortcutDescActionViewer3DFront, Qt::NoModifier, Qt::Key_Z, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DBack, kShortcutDescActionViewer3DBack, Qt::ShiftModifier, Qt::Key_Z, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DRight, kShortcutDescActionViewer3DRight, Qt::NoModifier, Qt::Key_X, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DLeft, kShortcutDescActionViewer3DLeft, Qt::ShiftModifier, Qt::Key_X, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DTop, kShortcutDescActionViewer3DTop, Qt::NoModifier, Qt::Key_C, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DBottom, kShortcutDescActionViewer3DBottom, Qt::ShiftModifier, Qt::Key_C, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DLockView, kShortcutDescActionViewer3DLockView, Qt::ControlModifier, Qt::Key_L, Qt::NoModifier, Qt::Key(0) },
        // Maya's 4/5/6 draw-mode keys, with Ctrl: plain digits connect the viewer's inputs.
        { kShortcutIDActionViewer3DWireframe, kShortcutDescActionViewer3DWireframe, Qt::ControlModifier, Qt::Key_4, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DShaded, kShortcutDescActionViewer3DShaded, Qt::ControlModifier, Qt::Key_5, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUnshaded, kShortcutDescActionViewer3DUnshaded, Qt::ControlModifier, Qt::Key_6, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DShowGrid, kShortcutDescActionViewer3DShowGrid, Qt::ControlModifier, Qt::Key_G, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DShowGuides, kShortcutDescActionViewer3DShowGuides, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_G, Qt::NoModifier, Qt::Key(0) },
        // Houdini's transform tool keys; Select also takes Esc. R and Y are the Viewer's Red and
        // Luminance keys, which the 3D view does not use; it takes them while it has the focus.
        { kShortcutIDActionViewer3DSelectTool, kShortcutDescActionViewer3DSelectTool, Qt::NoModifier, Qt::Key_Q, Qt::NoModifier, Qt::Key_Escape },
        { kShortcutIDActionViewer3DTranslateTool, kShortcutDescActionViewer3DTranslateTool, Qt::NoModifier, Qt::Key_T, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DRotateTool, kShortcutDescActionViewer3DRotateTool, Qt::NoModifier, Qt::Key_R, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DScaleTool, kShortcutDescActionViewer3DScaleTool, Qt::NoModifier, Qt::Key_E, Qt::NoModifier, Qt::Key(0) },
        // Y already cycles the tools, and reaches this one after Scale.
        { kShortcutIDActionViewer3DTransformTool, kShortcutDescActionViewer3DTransformTool, Qt::NoModifier, Qt::Key(0), Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DNodeHandleTool, kShortcutDescActionViewer3DNodeHandleTool, Qt::NoModifier, Qt::Key_Return, Qt::NoModifier, Qt::Key_Enter },
        { kShortcutIDActionViewer3DCycleTool, kShortcutDescActionViewer3DCycleTool, Qt::NoModifier, Qt::Key_Y, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DToggleSpace, kShortcutDescActionViewer3DToggleSpace, Qt::NoModifier, Qt::Key_D, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DTogglePivot, kShortcutDescActionViewer3DTogglePivot, Qt::NoModifier, Qt::Key(0), Qt::NoModifier, Qt::Key(0) },
        // The Viewer's zoom, next view and player stop keys, which the 3D view takes while it has the focus.
        { kShortcutIDActionViewer3DTogglePivotMode, kShortcutDescActionViewer3DTogglePivotMode, Qt::NoModifier, Qt::Key_Insert, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DHandleBigger, kShortcutDescActionViewer3DHandleBigger, Qt::NoModifier, Qt::Key_Plus, Qt::NoModifier, Qt::Key_Equal },
        { kShortcutIDActionViewer3DHandleSmaller, kShortcutDescActionViewer3DHandleSmaller, Qt::NoModifier, Qt::Key_Minus, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DTogglePersistent, kShortcutDescActionViewer3DTogglePersistent, Qt::NoModifier, Qt::Key(0), Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DToggleDetach, kShortcutDescActionViewer3DToggleDetach, Qt::NoModifier, Qt::Key_Apostrophe, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DKeyTransform, kShortcutDescActionViewer3DKeyTransform, Qt::NoModifier, Qt::Key_K, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DToggleSnap, kShortcutDescActionViewer3DToggleSnap, Qt::NoModifier, Qt::Key(0), Qt::NoModifier, Qt::Key(0) },
        // Shares V with Perspective View: held through a handle drag it snaps, tapped it changes the view.
        { kShortcutIDActionViewer3DSnapHold, kShortcutDescActionViewer3DSnapHold, Qt::NoModifier, Qt::Key_V, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DSetSelectionOnNode, kShortcutDescActionViewer3DSetSelectionOnNode, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_E, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DCreateFromSelection, kShortcutDescActionViewer3DCreateFromSelection, Qt::NoModifier, Qt::Key_Tab, Qt::NoModifier, Qt::Key(0) },
        // B is the Viewer's Blue key, which the 3D view does not use; it takes it only while it
        // paints a texture paint node.
        { kShortcutIDActionViewer3DBakePaint, kShortcutDescActionViewer3DBakePaint, Qt::NoModifier, Qt::Key_B, Qt::NoModifier, Qt::Key(0) },
        // Draw states of the picked box or the selection: down opens rows up, up boxes their parents.
        { kShortcutIDActionViewer3DDrawPassThrough, kShortcutDescActionViewer3DDrawPassThrough, Qt::NoModifier, Qt::Key_Down, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DDrawGeometry, kShortcutDescActionViewer3DDrawGeometry, Qt::ShiftModifier, Qt::Key_Down, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DDrawGeometryLoad, kShortcutDescActionViewer3DDrawGeometryLoad, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Down, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DDrawParentBBox, kShortcutDescActionViewer3DDrawParentBBox, Qt::NoModifier, Qt::Key_Up, Qt::NoModifier, Qt::Key(0) },
        // Maya's pickwalk, on Alt: the plain arrows step frames and set draw states.
        { kShortcutIDActionViewer3DPickwalkParent, kShortcutDescActionViewer3DPickwalkParent, Qt::AltModifier, Qt::Key_Left, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DPickwalkChild, kShortcutDescActionViewer3DPickwalkChild, Qt::AltModifier, Qt::Key_Right, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DPickwalkPrevSibling, kShortcutDescActionViewer3DPickwalkPrevSibling, Qt::AltModifier, Qt::Key_Up, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DPickwalkNextSibling, kShortcutDescActionViewer3DPickwalkNextSibling, Qt::AltModifier, Qt::Key_Down, Qt::NoModifier, Qt::Key(0) },
        // Function keys: the digits, with or without Alt or Ctrl, already belong to the Viewer. The UV view
        // picks on Ctrl+Alt+1 to 5, in the order of the pick buttons; Alt+digit is the Viewer's proxy level.
        { kShortcutIDActionViewer3DPickObjects, kShortcutDescActionViewer3DPickObjects, Qt::NoModifier, Qt::Key_F8, Qt::ControlModifier | Qt::AltModifier, Qt::Key_1 },
        { kShortcutIDActionViewer3DPickPoints, kShortcutDescActionViewer3DPickPoints, Qt::NoModifier, Qt::Key_F9, Qt::ControlModifier | Qt::AltModifier, Qt::Key_2 },
        { kShortcutIDActionViewer3DPickEdges, kShortcutDescActionViewer3DPickEdges, Qt::NoModifier, Qt::Key_F10, Qt::ControlModifier | Qt::AltModifier, Qt::Key_3 },
        { kShortcutIDActionViewer3DPickPrimitives, kShortcutDescActionViewer3DPickPrimitives, Qt::NoModifier, Qt::Key_F11, Qt::ControlModifier | Qt::AltModifier, Qt::Key_4 },
        { kShortcutIDActionViewer3DUVPickVertices, kShortcutDescActionViewer3DUVPickVertices, Qt::ControlModifier | Qt::AltModifier, Qt::Key_5, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVTearOff, kShortcutDescActionViewer3DUVTearOff, Qt::ShiftModifier, Qt::Key_T, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DGrowSelection, kShortcutDescActionViewer3DGrowSelection, Qt::ControlModifier, Qt::Key_Up, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DShrinkSelection, kShortcutDescActionViewer3DShrinkSelection, Qt::ControlModifier, Qt::Key_Down, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DConvertToPoints, kShortcutDescActionViewer3DConvertToPoints, Qt::ControlModifier, Qt::Key_F9, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DConvertToEdges, kShortcutDescActionViewer3DConvertToEdges, Qt::ControlModifier, Qt::Key_F10, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DConvertToPrimitives, kShortcutDescActionViewer3DConvertToPrimitives, Qt::ControlModifier, Qt::Key_F11, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DReselect, kShortcutDescActionViewer3DReselect, Qt::NoModifier, Qt::Key_QuoteLeft, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DPatternSelect, kShortcutDescActionViewer3DPatternSelect, Qt::ShiftModifier, Qt::Key_P, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DRenderRegion, kShortcutDescActionViewer3DRenderRegion, Qt::AltModifier, Qt::Key_R, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVSelectAll, kShortcutDescActionViewer3DUVSelectAll, Qt::ControlModifier, Qt::Key_A, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVInvertSelection, kShortcutDescActionViewer3DUVInvertSelection, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_A, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVRemovePin, kShortcutDescActionViewer3DUVRemovePin, Qt::NoModifier, Qt::Key_Delete, Qt::NoModifier, Qt::Key_Backspace },
        { kShortcutIDActionViewer3DUVAlignUMin, kShortcutDescActionViewer3DUVAlignUMin, Qt::AltModifier, Qt::Key_Z, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVAlignUMax, kShortcutDescActionViewer3DUVAlignUMax, Qt::AltModifier, Qt::Key_C, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVAlignUCentre, kShortcutDescActionViewer3DUVAlignUCentre, Qt::AltModifier, Qt::Key_X, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVAlignVMin, kShortcutDescActionViewer3DUVAlignVMin, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_Z, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVAlignVMax, kShortcutDescActionViewer3DUVAlignVMax, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_C, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVAlignVCentre, kShortcutDescActionViewer3DUVAlignVCentre, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_X, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVStraighten, kShortcutDescActionViewer3DUVStraighten, Qt::AltModifier, Qt::Key_R, Qt::NoModifier, Qt::Key(0) },
        { kShortcutIDActionViewer3DUVStraightenEvenly, kShortcutDescActionViewer3DUVStraightenEvenly, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_R, Qt::NoModifier, Qt::Key(0) },
        // V is the free camera, so Alt+V is the other view. Shift+V would reach Snap Hold, which ignores
        // Shift during a drag.
        { kShortcutIDActionViewer3DToggleUVView, kShortcutDescActionViewer3DToggleUVView, Qt::AltModifier, Qt::Key_V, Qt::NoModifier, Qt::Key(0) },
    };

    return bindings;
}

static void
pushBinding(std::vector<MouseBinding>* bindings,
            Qt::KeyboardModifiers modifiers,
            Qt::MouseButton button)
{
    MouseBinding b;
    b.modifiers = modifiers;
    b.button = button;
    bindings->push_back(b);
}

bool
getViewer3DNavigationPresetBindings(int preset,
                                    const QString& actionID,
                                    std::vector<MouseBinding>* bindings)
{
    // The values of Settings::Viewer3DNavigationEnum; this file does not depend on Engine/Settings.h.
    enum { eNuke = 0,
           eMaya,
           eBlender,
           eHoudini };
    if ((preset < eNuke) || (preset > eHoudini)) {
        return false;
    }
    bindings->clear();
    const Qt::KeyboardModifiers none = Qt::NoModifier;
    const Qt::KeyboardModifiers space = kShortcutModifierSpace;
    const std::string id = actionID.toStdString();

    // Selection is the same in every preset.
    if (id == kShortcutIDMouseViewer3DSelect) {
        pushBinding(bindings, none, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DAddToSelection) {
        pushBinding(bindings, Qt::ShiftModifier, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DToggleSelection) {
        pushBinding(bindings, Qt::ControlModifier, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DUVRemoveFromSelection) {
        pushBinding(bindings, Qt::ShiftModifier | Qt::ControlModifier, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DMarquee) {
        pushBinding(bindings, none, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DSetCloneSource) {
        pushBinding(bindings, Qt::ShiftModifier | Qt::ControlModifier, Qt::LeftButton);
    } else if (id == kShortcutIDMouseViewer3DDollyWheel) {
        pushBinding(bindings, none, Qt::NoButton);
    } else if (id == kShortcutIDMouseViewer3DTumble) {
        switch (preset) {
        case eNuke:
            pushBinding(bindings, Qt::ControlModifier, Qt::LeftButton);
            break;
        case eMaya:
            pushBinding(bindings, Qt::AltModifier, Qt::LeftButton);
            break;
        case eBlender:
            pushBinding(bindings, none, Qt::MiddleButton);
            break;
        case eHoudini:
            pushBinding(bindings, space, Qt::LeftButton);
            pushBinding(bindings, Qt::AltModifier, Qt::LeftButton);
            break;
        }
    } else if (id == kShortcutIDMouseViewer3DPan) {
        switch (preset) {
        case eNuke:
            pushBinding(bindings, Qt::AltModifier, Qt::LeftButton);
            pushBinding(bindings, none, Qt::MiddleButton);
            break;
        case eMaya:
            pushBinding(bindings, Qt::AltModifier, Qt::MiddleButton);
            break;
        case eBlender:
            pushBinding(bindings, Qt::ShiftModifier, Qt::MiddleButton);
            break;
        case eHoudini:
            pushBinding(bindings, space, Qt::MiddleButton);
            pushBinding(bindings, Qt::AltModifier, Qt::MiddleButton);
            break;
        }
    } else if (id == kShortcutIDMouseViewer3DDolly) {
        switch (preset) {
        case eNuke:
            pushBinding(bindings, Qt::AltModifier, Qt::MiddleButton);
            break;
        case eMaya:
            pushBinding(bindings, Qt::AltModifier, Qt::RightButton);
            break;
        case eBlender:
            pushBinding(bindings, Qt::ControlModifier, Qt::MiddleButton);
            break;
        case eHoudini:
            pushBinding(bindings, space, Qt::RightButton);
            pushBinding(bindings, Qt::AltModifier, Qt::RightButton);
            break;
        }
    } else {
        return false;
    }

    return true;
}

void
writeShortcutSettings(QSettings& settings,
                      const QString& actionID,
                      const BoundAction& action)
{
    const MouseAction* mAction = dynamic_cast<const MouseAction*>(&action);
    const KeyBoundAction* kAction = dynamic_cast<const KeyBoundAction*>(&action);

    settings.setValue(actionID + QString::fromUtf8("_nbShortcuts"), QVariant((int)action.modifiers.size()));

    int c = 0;
    for (std::list<Qt::KeyboardModifiers>::const_iterator it = action.modifiers.begin(); it != action.modifiers.end(); ++it, ++c) {
        settings.setValue(actionID + QString::fromUtf8("_Modifiers") + QString::number(c), (int)*it);
    }

    if (mAction) {
        c = 0;
        for (std::list<Qt::MouseButton>::const_iterator it = mAction->buttons.begin(); it != mAction->buttons.end(); ++it, ++c) {
            settings.setValue(actionID + QString::fromUtf8("_Button") + QString::number(c), (int)*it);
        }
    } else if (kAction) {
        assert(action.modifiers.size() == kAction->currentShortcut.size());
        c = 0;
        for (std::list<Qt::Key>::const_iterator it = kAction->currentShortcut.begin(); it != kAction->currentShortcut.end(); ++it, ++c) {
            settings.setValue(actionID + QString::fromUtf8("_Symbol") + QString::number(c), (int)*it);
        }
    }
}

bool
readShortcutSettings(QSettings& settings,
                     const QString& actionID,
                     BoundAction* action)
{
    MouseAction* mAction = dynamic_cast<MouseAction*>(action);
    KeyBoundAction* kAction = dynamic_cast<KeyBoundAction*>(action);
    const QString nbKey = actionID + QString::fromUtf8("_nbShortcuts");

    if (mAction) {
        // Non-editable mouse actions always keep their registered bindings.
        if (!mAction->editable || !settings.contains(nbKey)) {
            return false;
        }
        // A saved count of zero is a binding the user cleared.
        int nbShortcuts = settings.value(nbKey).toInt();
        std::vector<MouseBinding> bindings;
        for (int i = 0; i < nbShortcuts; ++i) {
            QString idm = actionID + QString::fromUtf8("_Modifiers") + QString::number(i);
            QString idb = actionID + QString::fromUtf8("_Button") + QString::number(i);
            if (!settings.contains(idm) || !settings.contains(idb)) {
                continue;
            }
            MouseBinding b;
            b.modifiers = Qt::KeyboardModifiers(settings.value(idm).toInt());
            b.button = (Qt::MouseButton)settings.value(idb).toInt();
            bindings.push_back(b);
        }
        // Entries that were counted but not saved leave the defaults in place rather than unbinding the action.
        if ((nbShortcuts > 0) && bindings.empty()) {
            return false;
        }
        mAction->setBindings(bindings);

        return false;
    }

    int nbShortcuts = 1;
    bool nbShortcutsSet = false;
    if (settings.contains(nbKey)) {
        nbShortcuts = settings.value(nbKey).toInt();
        nbShortcutsSet = true;
    }

    bool hasNonNullKeybind = false;

    if (!nbShortcutsSet) {
        if (kAction) {
            if (settings.contains(actionID + QString::fromUtf8("_Symbol"))) {
                Qt::Key key = (Qt::Key)settings.value(actionID + QString::fromUtf8("_Symbol")).toInt();
                if (key != (Qt::Key)0) {
                    kAction->currentShortcut.clear();
                    kAction->currentShortcut.push_back(key);
                    hasNonNullKeybind = true;
                }
            }
        }
        if (hasNonNullKeybind && settings.contains(actionID + QString::fromUtf8("_Modifiers"))) {
            action->modifiers.clear();
            action->modifiers.push_back(Qt::KeyboardModifiers(settings.value(actionID + QString::fromUtf8("_Modifiers")).toInt()));
        }
    } else {
        for (int i = 0; i < nbShortcuts; ++i) {
            QString idm = actionID + QString::fromUtf8("_Modifiers") + QString::number(i);

            if (kAction) {
                QString ids = actionID + QString::fromUtf8("_Symbol") + QString::number(i);
                if (settings.contains(ids)) {
                    Qt::Key key = (Qt::Key)settings.value(ids).toInt();
                    if (key != (Qt::Key)0) {
                        if (i == 0) {
                            kAction->currentShortcut.clear();
                        }
                        kAction->currentShortcut.push_back(key);
                        hasNonNullKeybind = true;
                    } else {
                        continue;
                    }
                }
            }
            if (settings.contains(idm)) {
                if (i == 0) {
                    action->modifiers.clear();
                }
                action->modifiers.push_back(Qt::KeyboardModifiers(settings.value(idm).toInt()));
            }
        }
    }

    return hasNonNullKeybind;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ActionShortcuts.cpp"
