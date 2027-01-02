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

#include "ViewerTab.h"
#include "ViewerTabPrivate.h"

#include <QDebug>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>

#include <QApplication>
#include <QHBoxLayout>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QKeyEvent>
#include <QTimer>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON

#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/OutputSchedulerThread.h" // RenderEngine
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Button.h"
#include "Gui/ChannelsComboBox.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeViewerContext.h"
#include "Gui/RenderStatsDialog.h"
#include "Gui/SceneDisplayBar.h"
#include "Gui/SceneToolBar.h"
#include "Gui/SceneViewport.h"
#include "Gui/SpinBox.h"
#include "Gui/Splitter.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/TabWidget.h"
#include "Gui/TimeLineGui.h"
#include "Gui/ViewerGL.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
// Short, as the scheduler thread leaves its active state right after it has reported the stop.
const int kPausedFramePollMs = 5;

// Read by the GUI tests, which cannot otherwise tell a render this file requested from any other.
void
incrementCounterProperty(QObject* object,
                         const char* name)
{
    object->setProperty(name, object->property(name).toInt() + 1);
}
} // namespace

void
ViewerTab::onDisplayTransformComboBoxChanged(int /*index*/)
{
    if (_imp->populatingDisplayTransform) {
        return;
    }
    // The first entry of the Display, View and Look menus is the panel's Project default or None.
    const std::string display = (_imp->viewerDisplay->activeIndex() == 0) ? std::string() : _imp->viewerDisplay->getCurrentIndexText().toStdString();
    const std::string view = (_imp->viewerView->activeIndex() == 0) ? std::string() : _imp->viewerView->getCurrentIndexText().toStdString();
    const std::string look = (_imp->viewerLook->activeIndex() == 0) ? std::string() : _imp->viewerLook->getCurrentIndexText().toStdString();

    editViewerKnobs(tr("Display Transform"), [this, display, view, look]() {
        setDisplayTransform(display, view, look);
        // A view the display lacks would read as missing; Project default follows the display.
        if (!view.empty() && _imp->viewerNode) {
            std::string resolvedDisplay;
            _imp->viewerNode->getResolvedDisplayTransform(&resolvedDisplay, NULL, NULL);
            ProjectPtr project = getGui() ? getGui()->getApp()->getProject() : ProjectPtr();
            ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
            if (colorManagement) {
                const std::vector<std::string> views = colorManagement->getViews(resolvedDisplay);
                if (std::find(views.begin(), views.end(), view) == views.end()) {
                    setDisplayTransform(display, std::string(), look);
                }
            }
        }
    });
    refreshDisplayTransformMenus();
}

void
ViewerTab::onProjectColorConfigChanged()
{
    refreshDisplayTransformMenus();

    ProjectPtr project = getGui() ? getGui()->getApp()->getProject() : ProjectPtr();
    if (project && !project->isLoadingProject() && _imp->viewerNode) {
        // Same names can still mean a different transform under the new config.
        _imp->viewerNode->renderCurrentFrame(true);
    }
}

void
ViewerTab::onEnableViewerRoIButtonToggle(bool b)
{
    editViewerKnobs(tr("Enable Region Of Interest"), [this, b]() {
        writeUserRoIEnabled(b);
    });
    refreshWipeAndRoIFromKnobs();
}

void
ViewerTab::writeUserRoIEnabled(bool b)
{
    // The viewer node gives an RoI never set the centre half of the project format.
    _imp->setViewerValue<bool>(kViewerParamEnableUserRoI, b);
}

void
ViewerTab::onCreateNewRoIPressed()
{
    editViewerKnobs(tr("Enable Region Of Interest"), [this]() {
        writeUserRoIEnabled(true);
    });
    refreshWipeAndRoIFromKnobs();
    _imp->viewer->setBuildNewUserRoI(true);
}

void
ViewerTab::updateViewsMenu(const std::vector<std::string>& viewNames)
{
    _imp->viewsComboBox->clear();
    for (std::size_t i = 0; i < viewNames.size(); ++i) {
        _imp->viewsComboBox->addItem( QString::fromUtf8( viewNames[i].c_str() ) );
    }

    if (_imp->viewsComboStandIn) {
        _imp->viewsComboStandIn->setVisible(viewNames.size() != 1);
    }
    refreshViewsMenuFromKnob();
    getGui()->updateViewsActions( viewNames.size() );
}

void
ViewerTab::refreshViewsMenuFromKnob()
{
    _imp->viewsComboBox->setCurrentIndex_no_emit(getCurrentView());
}

void
ViewerTab::setCurrentView(ViewIdx view)
{
    _imp->setViewerValue<int>(kViewerParamActiveView, view.value());
}

ViewIdx
ViewerTab::getCurrentView() const
{
    // MT-safe. A view the project no longer has shows its first.
    const int view = _imp->viewerValue<int>(kViewerParamActiveView, 0);
    Gui* gui = getGui();
    ProjectPtr project = (gui && gui->getApp()) ? gui->getApp()->getProject() : ProjectPtr();
    const int count = project ? project->getProjectViewsCount() : 1;

    return ViewIdx(((view >= 0) && (view < count)) ? view : 0);
}

void
ViewerTab::setPlaybackMode(PlaybackModeEnum mode)
{
    QIcon pix;

    switch (mode) {
    case ePlaybackModeLoop:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_LOOP_MODE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    case ePlaybackModeBounce:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_BOUNCE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    case ePlaybackModeOnce:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_PLAY_ONCE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    default:
        break;
    }
    {
        QMutexLocker k(&_imp->playbackModeMutex);
        _imp->playbackMode = mode;
    }
    _imp->playbackMode_Button->setIcon(pix);
    _imp->viewerNode->getRenderEngine()->setPlaybackMode(mode);
}

PlaybackModeEnum
ViewerTab::getPlaybackMode() const
{
    QMutexLocker k(&_imp->playbackModeMutex);

    return _imp->playbackMode;
}

void
ViewerTab::togglePlaybackMode()
{
    PlaybackModeEnum mode = _imp->viewerNode->getRenderEngine()->getPlaybackMode();

    mode = (PlaybackModeEnum)( ( (int)mode + 1 ) % 3 );
    QIcon pix;
    switch (mode) {
    case ePlaybackModeLoop:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_LOOP_MODE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    case ePlaybackModeBounce:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_BOUNCE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    case ePlaybackModeOnce:
        appPTR->getIcon(NATRON_PIXMAP_PLAYER_PLAY_ONCE, TO_DPIX(NATRON_VIEWER_2D_BUTTON_ICON_SIZE), &pix);
        break;
    default:
        break;
    }
    {
        QMutexLocker k(&_imp->playbackModeMutex);
        _imp->playbackMode = mode;
    }
    _imp->playbackMode_Button->setIcon(pix);
    _imp->viewerNode->getRenderEngine()->setPlaybackMode(mode);
}

void
ViewerTab::onFullFrameButtonToggle(bool b)
{
    editViewerKnobs(tr("Full Frame"), [this, b]() {
        _imp->setViewerValue<bool>(kViewerParamFullFrame, b);
    });
    refreshProcessingButtonsFromKnobs();
}

void
ViewerTab::onAutoProxyButtonToggle(bool b)
{
    appPTR->getCurrentSettings()->setAutoProxyEnabled(b);
}

void
ViewerTab::onClipToProjectButtonToggle(bool b)
{
    editViewerKnobs(tr("Clip To Format"), [this, b]() {
        _imp->setViewerValue<bool>(kViewerParamClipToFormat, b);
    });
    refreshProcessingButtonsFromKnobs();
}

void
ViewerTab::updateZoomComboBox(int value)
{
    assert(value > 0);
    QString str = QString::number(value);
    str.append( QLatin1Char('%') );
    str.prepend( QString::fromUtf8("  ") );
    str.append( QString::fromUtf8("  ") );
    _imp->zoomCombobox->setCurrentText_no_emit(str);
}

void
ViewerTab::toggleStartForward()
{
    startPause( !_imp->play_Forward_Button->isDown() );
}

void
ViewerTab::toggleStartBackward()
{
    startBackward( !_imp->play_Backward_Button->isDown() );
}

/*In case they're several viewer around, we need to reset the dag and tell it
   explicitly we want to use this viewer and not another one.*/
void
ViewerTab::startPause(bool b)
{
    if (!b) {
        pausePlayback();

        return;
    }
    abortRendering();
    forgetPausedFrames();
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }
    app->setLastViewerUsingTimeline(_imp->viewerNode->getNode());
    std::vector<ViewIdx> viewsToRender(1, getCurrentView());
    _imp->viewerNode->getRenderEngine()->renderFromCurrentFrame(app->isRenderStatsActionChecked(), viewsToRender, eRenderDirectionForward);
}

void
ViewerTab::pausePlayback()
{
    Gui* gui = getGui();
    if (!gui) {
        abortRendering(false);

        return;
    }
    const std::list<ViewerTab*> tabs = gui->getViewersList();
    std::list<ViewerTab*> playing;
    std::set<ViewerTab*> stoppedFrameRenders;
    for (ViewerTab* tab : tabs) {
        ViewerInstance* viewer = tab->getInternalNode();
        if (viewer && !viewer->getRenderEngine()->isDoingSequentialRender() && viewer->getRenderEngine()->hasThreadsWorking()) {
            stoppedFrameRenders.insert(tab);
        }
        if (viewer && viewer->getRenderEngine()->isDoingSequentialRender()) {
            // Taken before the abort: stopping, the scheduler can move the timeline back to the 2D viewer's
            // last image, depending on whether the abort beat its restart check.
            tab->_imp->pausedFrame = tab->getTimeLine()->currentFrame();
            // The scheduler thread moves the timeline concurrently, so a test reading it just before the pause
            // can see the frame before this one.
            if (tab->_imp->viewer) {
                tab->_imp->viewer->setProperty("natronPausedFrame", *tab->_imp->pausedFrame);
            }
            playing.push_back(tab);
        }
    }
    // An explicit stop: a lone frame render is the oldest one, which an abort that keeps it would leave running.
    abortRendering(false);
    for (ViewerTab* tab : playing) {
        // A pause never resumes: with a restart allowed, the render of the paused frame would play on.
        tab->getInternalNode()->getRenderEngine()->setPlaybackAutoRestartEnabled(false);
    }
    if (playing.empty()) {
        for (ViewerTab* tab : tabs) {
            // Rendering the frame again would undo the stop of its render.
            if (!stoppedFrameRenders.count(tab)) {
                tab->renderTimelineFrameIfStale(true);
            }
        }
    }
}

void
ViewerTab::showPausedFrameOnceStopped()
{
    if (!_imp->pausedFrame || !_imp->viewerNode) {
        return;
    }
    // Run from the stop the scheduler reports, which comes after its move of the timeline but before it
    // leaves its active state, in which a render would be taken for a playback restart.
    if (_imp->viewerNode->getRenderEngine()->isDoingSequentialRender()) {
        QTimer::singleShot(kPausedFramePollMs, this, &ViewerTab::showPausedFrameOnceStopped);

        return;
    }
    const int frame = *_imp->pausedFrame;
    _imp->pausedFrame.reset();
    TimeLinePtr timeline = getTimeLine();
    if (timeline->currentFrame() != frame) {
        // A seek like the user's, which renders every viewer at the frame.
        timeline->seekFrame(frame, false, nullptr, eTimelineChangeReasonOtherSeek);
        incrementCounterProperty(_imp->viewer, "natronPauseFrameRenders");
    } else if (Gui* gui = getGui()) {
        // The other tabs were left alone while the scheduler could still move the timeline.
        for (ViewerTab* tab : gui->getViewersList()) {
            tab->renderTimelineFrameIfStale(true);
        }
    }
    incrementCounterProperty(_imp->viewer, "natronPausedFrameShown");
}

void
ViewerTab::forgetPausedFrames()
{
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    for (ViewerTab* tab : gui->getViewersList()) {
        tab->_imp->pausedFrame.reset();
    }
}

bool
ViewerTab::showsFrameOtherThan(int frame) const
{
    if (!_imp->viewerNode) {
        return false;
    }
    if (isShowingScene()) {
        if (_imp->viewerNode->isViewerPaused(0) || (_imp->viewerNode->getActiveInputDataKind() != eDataKindGeometry)) {
            return false;
        }
        int shown = 0;

        return _imp->viewerNode->getShownGeometry(0, nullptr, &shown, nullptr, nullptr) && (shown != frame);
    }
    for (int i = 0; i < 2; ++i) {
        int shown = 0;
        if (!_imp->viewerNode->isViewerPaused(i) && _imp->viewer->getDisplayedTextureTime(i, &shown) && (shown != frame)) {
            return true;
        }
    }

    return false;
}

void
ViewerTab::renderTimelineFrameIfStale(bool afterAbort)
{
    if (!_imp->viewerNode || _imp->viewerNode->isDoingPartialUpdates()) {
        return;
    }
    RenderEnginePtr engine = _imp->viewerNode->getRenderEngine();
    // Right after an abort, a current-frame render still running is the aborted one, which brings nothing.
    if (afterAbort ? engine->isDoingSequentialRender() : engine->hasThreadsWorking()) {
        return;
    }
    if (!showsFrameOtherThan(getTimeLine()->currentFrame())) {
        return;
    }
    engine->renderCurrentFrame(false, true);
    incrementCounterProperty(_imp->viewer, "natronPauseFrameRenders");
}

void
ViewerTab::renderTimelineFrameWhereStale()
{
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    for (ViewerTab* tab : gui->getViewersList()) {
        tab->renderTimelineFrameIfStale(false);
    }
}

void
ViewerTab::abortRendering(bool keepOldestRender)
{
    if (_imp->play_Forward_Button) {
        _imp->play_Forward_Button->setDown(false);
        _imp->play_Forward_Button->setChecked(false);
    }
    if (_imp->play_Backward_Button) {
        _imp->play_Backward_Button->setDown(false);
        _imp->play_Backward_Button->setChecked(false);
    }
    if ( getGui() && getGui()->isGUIFrozen() && appPTR->getCurrentSettings()->isAutoTurboEnabled() ) {
        getGui()->onFreezeUIButtonClicked(false);
    }
    if ( getGui() ) {
        ///Abort all viewers because they are all synchronised.
        const std::list<ViewerTab*> & activeNodes = getGui()->getViewersList();

        for (std::list<ViewerTab*>::const_iterator it = activeNodes.begin(); it != activeNodes.end(); ++it) {
            ViewerInstance* viewer = (*it)->getInternalNode();
            if (viewer) {
                viewer->getRenderEngine()->abortRenderingNoRestart(keepOldestRender);
            }
        }
    }
}

void
ViewerTab::onViewerStaleChanged(bool stale)
{
    _imp->viewerNodeStale = stale;
    applyStaleCueInput();
}

void
ViewerTab::onSceneOutOfDateChanged(bool outOfDate)
{
    _imp->sceneOutOfDate = outOfDate;
    applyStaleCueInput();
}

void
ViewerTab::onSceneStormFrameStatusChanged(const QString& failure)
{
    if (NodePtr told = _imp->sceneFrameFailureNode.lock()) {
        told->clearPersistentMessageIfEquals(_imp->sceneFrameFailure);
    }
    _imp->sceneFrameFailureNode.reset();
    _imp->sceneFrameFailure.clear();
    if (failure.isEmpty()) {
        return;
    }
    // On the node, as a failed frame is the viewed node's state to see, not news to interrupt with.
    NodePtr node = getSceneViewedNode();
    if (!node) {
        return;
    }
    _imp->sceneFrameFailure = failure.toStdString();
    _imp->sceneFrameFailureNode = node;
    node->setPersistentMessage(eMessageTypeWarning, _imp->sceneFrameFailure);
}

void
ViewerTab::onViewerStaleProgressed()
{
    if (isShowingScene()) {
        return;
    }
    _imp->staleCueTiming.noteProgress(_imp->staleCueClock.elapsed());
    refreshStaleCue();
}

void
ViewerTab::onSceneProgressed()
{
    if (!isShowingScene()) {
        return;
    }
    _imp->staleCueTiming.noteProgress(_imp->staleCueClock.elapsed());
    refreshStaleCue();
}

void
ViewerTab::applyStaleCueInput()
{
    const bool stale = _imp->viewerNodeStale || (_imp->sceneOutOfDate && isShowingScene());
    const qint64 now = _imp->staleCueClock.elapsed();
    if (stale && !_imp->staleCueTiming.stale()) {
        if (_imp->viewer) {
            _imp->viewer->noteStaleTransition();
        }
        const SettingsPtr settings = appPTR->getCurrentSettings();
        _imp->staleCueTiming.setDelayMs(settings->getStaleCueDelayMs());
        _imp->staleCueTiming.setHoldMs(settings->getStaleCueHoldMs());
    }
    _imp->staleCueTiming.setStale(stale, now);
    refreshStaleCue();
}

void
ViewerTab::onStaleCueTimeout()
{
    _imp->staleCueTiming.advance(_imp->staleCueClock.elapsed());
    refreshStaleCue();
}

void
ViewerTab::refreshStaleCue()
{
    const StaleCueStyleEnum style = appPTR->getCurrentSettings()->getStaleCueStyle();
    const bool visible = (style != eStaleCueStyleOff) && _imp->staleCueTiming.visible();
    if (_imp->viewer) {
        _imp->viewer->setStaleCue(style, visible);
    }
    if (_imp->sceneViewport) {
        _imp->sceneViewport->setStaleCue(style, visible);
    }

    const std::optional<std::int64_t> deadline = _imp->staleCueTiming.nextDeadlineMs();
    if ((style == eStaleCueStyleOff) || !deadline) {
        _imp->staleCueTimer.stop();

        return;
    }
    const std::int64_t wait = std::max<std::int64_t>(0, *deadline - _imp->staleCueClock.elapsed());
    _imp->staleCueTimer.start((int)std::min<std::int64_t>(wait, std::numeric_limits<int>::max()));
}

void
ViewerTab::onEngineStarted(bool forward)
{
    _imp->staleCueTiming.setPlayback(true, _imp->staleCueClock.elapsed());
    refreshStaleCue();
    // Playback started again by any route: a pending return to the paused frame no longer applies.
    _imp->pausedFrame.reset();

    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    const std::list<ViewerTab*>& viewers = gui->getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if ( (*it)->_imp->play_Forward_Button ) {
            (*it)->_imp->play_Forward_Button->setDown(forward);
            (*it)->_imp->play_Forward_Button->setChecked(forward);
        }

        if ( (*it)->_imp->play_Backward_Button ) {
            (*it)->_imp->play_Backward_Button->setDown(!forward);
            (*it)->_imp->play_Backward_Button->setChecked(!forward);
        }
    }

    if ( !gui->isGUIFrozen() && appPTR->getCurrentSettings()->isAutoTurboEnabled() ) {
        gui->onFreezeUIButtonClicked(true);
    }
}

void
ViewerTab::onSetDownPlaybackButtonsTimeout()
{
    if ( _imp->viewerNode && _imp->viewerNode->getRenderEngine() && !_imp->viewerNode->getRenderEngine()->isDoingSequentialRender() ) {
        const std::list<ViewerTab*>& viewers = getGui()->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
            if ( (*it)->_imp->play_Forward_Button ) {
                (*it)->_imp->play_Forward_Button->setDown(false);
                (*it)->_imp->play_Forward_Button->setChecked(false);
            }

            if ( (*it)->_imp->play_Backward_Button ) {
                (*it)->_imp->play_Backward_Button->setDown(false);
                (*it)->_imp->play_Backward_Button->setChecked(false);
            }
        }

        // Playback renders no overlay images and its end renders nothing, so a mask would stay away
        // until the next edit. With auto-restart on, a render here would restart playback instead.
        if (!_imp->viewerNode->getRenderEngine()->isPlaybackAutoRestartEnabled()) {
            const double time = _imp->viewerNode->getTimeline()->currentFrame();
            const ViewIdx view = _imp->viewer->getCurrentView();
            NodesList nodes;
            getGui()->getNodesEntitledForOverlayImages(nodes);
            for (const NodePtr& node : nodes) {
                const EffectInstancePtr effect = node->getEffectInstance();
                if (effect && effect->isOverlayImageRequested() && !effect->getOverlayImages(time, view)) {
                    _imp->viewerNode->renderCurrentFrame(true);
                    break;
                }
            }
        }
    }
}

void
ViewerTab::onEngineStopped()
{
    _imp->staleCueTiming.setPlayback(false, _imp->staleCueClock.elapsed());
    refreshStaleCue();

    if ( !getGui() ) {
        return;
    }

    // Don't set the playback buttons up now, do it a bit later, maybe the user will restart playback  just aftewards
    _imp->mustSetUpPlaybackButtonsTimer.start(200);

    _imp->currentFrameBox->setValue( _imp->viewerNode->getTimeline()->currentFrame() );
    // Playback stopped, aborted or paused: its last frame may never have reached an upload.
    refreshTimelineCacheLineIfStale();
    showPausedFrameOnceStopped();

    if ( getGui() && getGui()->isGUIFrozen() && appPTR->getCurrentSettings()->isAutoTurboEnabled() ) {
        getGui()->onFreezeUIButtonClicked(false);
    } else {
        if ( getGui() ) {
            getGui()->refreshAllTimeEvaluationParams(true);
        }
    }
}

void
ViewerTab::abortViewersAndRefresh()
{
    if ( !getGui() ) {
        return;
    }
    const std::list<ViewerTab*> & activeNodes = getGui()->getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = activeNodes.begin(); it != activeNodes.end(); ++it) {
        ViewerInstance* viewer = (*it)->getInternalNode();
        if (viewer) {
            RenderEnginePtr engine = viewer->getRenderEngine();
            if ( engine ) {
                engine->abortRenderingAutoRestart();
                engine->renderCurrentFrame(false, true);
            }
        }
    }
}

void
ViewerTab::startBackward(bool b)
{
    if (!b) {
        pausePlayback();

        return;
    }
    abortRendering();
    forgetPausedFrames();
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }
    app->setLastViewerUsingTimeline(_imp->viewerNode->getNode());
    std::vector<ViewIdx> viewsToRender(1, getCurrentView());
    _imp->viewerNode->getRenderEngine()->renderFromCurrentFrame(app->isRenderStatsActionChecked(), viewsToRender, eRenderDirectionBackward);
}

void
ViewerTab::refresh(bool enableRenderStats)
{
    abortRendering();
    _imp->viewerNode->forceFullComputationOnNextFrame();
    _imp->viewerNode->clearPersistentMessage(true); // clear the error message, since they should be redrawn by the new render
    if (!enableRenderStats) {
        _imp->viewerNode->renderCurrentFrame(true);
    } else {
        getGui()->getOrCreateRenderStatsDialog()->show();
        _imp->viewerNode->renderCurrentFrameWithRenderStats(false);
    }
}

void
ViewerTab::refresh()
{
    Qt::KeyboardModifiers m = qApp->keyboardModifiers();

    refresh( m.testFlag(Qt::ShiftModifier) && m.testFlag(Qt::ControlModifier) );
}

void
ViewerTab::seek(SequenceTime time)
{
    _imp->currentFrameBox->setValue(time);
    _imp->timeLineGui->seek(time);
    Gui* gui = getGui();
    if (gui) {
        gui->refreshAllPreviews();
    }
}

void
ViewerTab::previousFrame()
{
    int prevFrame = _imp->timeLineGui->currentFrame() - 1;

    if ( prevFrame  < _imp->timeLineGui->leftBound() ) {
        prevFrame = _imp->timeLineGui->rightBound();
    }
    seek(prevFrame);
}

void
ViewerTab::nextFrame()
{
    int nextFrame = _imp->timeLineGui->currentFrame() + 1;

    if ( nextFrame  > _imp->timeLineGui->rightBound() ) {
        nextFrame = _imp->timeLineGui->leftBound();
    }
    seek(nextFrame);
}

void
ViewerTab::previousIncrement()
{
    seek( _imp->timeLineGui->currentFrame() - _imp->incrementSpinBox->value() );
}

void
ViewerTab::nextIncrement()
{
    seek( _imp->timeLineGui->currentFrame() + _imp->incrementSpinBox->value() );
}

void
ViewerTab::firstFrame()
{
    seek( _imp->timeLineGui->leftBound() );
}

void
ViewerTab::lastFrame()
{
    seek( _imp->timeLineGui->rightBound() );
}

void
ViewerTab::onTimeLineTimeChanged(SequenceTime time,
                                 int reason)
{
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }
    TimelineChangeReasonEnum r = (TimelineChangeReasonEnum)reason;
    if (r != eTimelineChangeReasonPlaybackSeek) {
        _imp->currentFrameBox->setValue(time);
    }

    // The inputs' layers, format, PAR and frame rate can differ from one frame to the next.
    refreshLayerAndAlphaChannelComboBoxAtTime(time);
    onClipPreferencesChanged();

    if (isShowingScene()) {
        _imp->sceneViewport->setFrame(time, app->getProjectFrameRate());
        // Playback evaluated this frame's geometry ahead of the timeline.
        if (_imp->viewerNode && (_imp->viewerNode->getActiveInputDataKind() == eDataKindGeometry)) {
            showEvaluatedScene(time, true);
        }
    }

    if ( _imp->timeLineGui->getTimeline() != app->getTimeLine() ) {
        _imp->viewerNode->renderCurrentFrame(true);
    }
}

void
ViewerTab::onCurrentTimeSpinBoxChanged(double time)
{
    _imp->timeLineGui->seek(time);
}

void
ViewerTab::centerViewer()
{
    if (_imp->viewer->frameColorSpaceViewUnderPointer()) {
        return;
    }
    _imp->viewer->fitImageToFormat();
    if ( _imp->viewer->displayingImage() ) {
        _imp->viewerNode->renderCurrentFrame(true);
    } else {
        _imp->viewer->update();
    }
}

ViewerTab::~ViewerTab()
{
    if (_imp->viewerNode && _imp->sceneViewport) {
        // The node may outlive this tab and its 3D view, and saves the view as it was last.
        Serialization::SceneViewSerialization last;
        _imp->sceneViewport->saveSceneView(&last);
        _imp->viewerNode->setSceneViewSaver([last](Serialization::SceneViewSerialization* serialization) { *serialization = last; });
    }
    Gui* gui = getGui();
    if (gui) {
        NodeGraph* graph = nullptr;
        if (_imp->viewerNode) {
            NodeCollectionPtr collection = _imp->viewerNode->getNode()->getGroup();
            if (collection) {
                NodeGroup* isGrp = dynamic_cast<NodeGroup*>( collection.get() );
                if (isGrp) {
                    NodeGraphI* graph_i = isGrp->getNodeGraph();
                    if (graph_i) {
                        graph = dynamic_cast<NodeGraph*>(graph_i);
                        assert(graph);
                    }
                } else {
                    graph = gui->getNodeGraph();
                }
            }
            _imp->viewerNode->invalidateUiContext();
        } else {
            graph = gui->getNodeGraph();
        }
        GuiAppInstancePtr app = gui->getApp();
        if ( app && !app->isClosing() && graph && (graph->getLastSelectedViewer() == this) ) {
            graph->setLastSelectedViewer(0);
        }
    }
    _imp->nodesContext.clear();
    if (_imp->colorManagement && _imp->configChangedCallbackId >= 0) {
        _imp->colorManagement->removeConfigChangedCallback(_imp->configChangedCallbackId);
    }
}

void
ViewerTab::nextLayer()
{
    int currentIndex = _imp->layerChoice->activeIndex();
    int nChoices = _imp->layerChoice->count();

    currentIndex = (currentIndex + 1) % nChoices;
    if ( (currentIndex == 0) && (nChoices > 1) ) {
        currentIndex = 1;
    }
    _imp->layerChoice->setCurrentIndex(currentIndex);
}

void
ViewerTab::previousLayer()
{
    int currentIndex = _imp->layerChoice->activeIndex();
    int nChoices = _imp->layerChoice->count();

    if (currentIndex <= 1) {
        currentIndex = nChoices - 1;
    } else {
        --currentIndex;
    }
    if (currentIndex >= 0) {
        _imp->layerChoice->setCurrentIndex(currentIndex);
    }
}

bool
ViewerTab::isTabMenuKey(const QKeyEvent* e) const
{
    return isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateNode, e->modifiers(), (Qt::Key)e->key());
}

void
ViewerTab::launchTabMenu()
{
    NodePtr viewer = _imp->viewerNode ? _imp->viewerNode->getNode() : NodePtr();
    NodeGuiPtr viewerGui = viewer ? std::dynamic_pointer_cast<NodeGui>(viewer->getNodeGui()) : NodeGuiPtr();
    NodeGraph* graph = viewerGui ? viewerGui->getDagGui() : nullptr;
    if (!graph) {
        return;
    }
    TabMenuBridge::launch(graph, this);
}

void
ViewerTab::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
ViewerTab::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
ViewerTab::keyPressEvent(QKeyEvent* e)
{
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }
    //qDebug() << "ViewerTab::keyPressed:" << e->text() << "modifiers:" << e->modifiers();
    gui->setActiveViewer(this);

    // A key drops a press waiting for its overlay's pen map, then acts as usual.
    cancelHeldPenForKeyEvent(e);

    bool accept = true;
    Qt::KeyboardModifiers modifiers = e->modifiers();
    Qt::Key key = (Qt::Key)Gui::handleNativeKeys( e->key(), e->nativeScanCode(), e->nativeVirtualKey() );

    // Over the colour space inset, node overlays and the bindings that act on the 2D image
    // (channels, zoom, wipe, region of interest...) would change things hidden behind it.
    // Framing, playback and the panel layout still apply there.
    const auto colorSpaceKeepsKey = [&]() {
        static const char* const playerActions[] = {
            kShortcutIDActionPlayerPrevious,
            kShortcutIDActionPlayerBackward,
            kShortcutIDActionPlayerStop,
            kShortcutIDActionPlayerForward,
            kShortcutIDActionPlayerNext,
            kShortcutIDActionPlayerPrevIncr,
            kShortcutIDActionPlayerNextIncr,
            kShortcutIDActionPlayerFirst,
            kShortcutIDActionPlayerLast,
            kShortcutIDActionPlayerPlaybackIn,
            kShortcutIDActionPlayerPlaybackOut,
            kShortcutIDActionPlayerPrevKF,
            kShortcutIDActionPlayerNextKF,
        };
        static const char* const viewerActions[] = {
            kShortcutIDActionFitViewer,
            kShortcutIDActionHideAll,
            kShortcutIDActionShowAll,
            kShortcutIDActionHidePlayer,
            kShortcutIDActionHideTimeline,
            kShortcutIDActionHideInfobar,
            kShortcutIDActionHideLeft,
            kShortcutIDActionHideRight,
            kShortcutIDActionHideTop,
        };
        for (const char* id : playerActions) {
            if (isKeybind(kShortcutGroupPlayer, id, modifiers, key)) {
                return true;
            }
        }
        for (const char* id : viewerActions) {
            if (isKeybind(kShortcutGroupViewer, id, modifiers, key)) {
                return true;
            }
        }

        return false;
    };

    const unsigned int mipmapLevel = _imp->viewer->getCurrentMipmapLevel();
    if (_imp->viewer->isColorSpaceInsetUnderPointer() && !colorSpaceKeepsKey()) {
        accept = false;
    } else if (e->isAutoRepeat() && notifyOverlaysKeyRepeat(RenderScale::fromMipmapLevel(mipmapLevel), e)) {
        update();
    } else if (notifyOverlaysKeyDown(RenderScale::fromMipmapLevel(mipmapLevel), e)) {
        update();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionLuminance, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 0) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, true);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(0);
            setDisplayChannels(0, true);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionRed, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 2) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, true);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(2);
            setDisplayChannels(2, true);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionGreen, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 3) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, true);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(3);
            setDisplayChannels(3, true);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionBlue, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 4) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, true);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(4);
            setDisplayChannels(4, true);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionAlpha, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 5) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, true);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(5);
            setDisplayChannels(5, true);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionLuminanceA, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 0) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(0);
            setDisplayChannels(0, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionRedA, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 2) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(2);
            setDisplayChannels(2, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionGreenA, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 3) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(3);
            setDisplayChannels(3, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionBlueA, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 4) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(4);
            setDisplayChannels(4, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionAlphaA, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 5) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(5);
            setDisplayChannels(5, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionMatteOverlay, modifiers, key)) {
        int currentIndex = _imp->viewerChannels->activeIndex();
        if (currentIndex == 6) {
            _imp->viewerChannels->setCurrentIndex_no_emit(1);
            setDisplayChannels(1, false);
        } else {
            _imp->viewerChannels->setCurrentIndex_no_emit(6);
            setDisplayChannels(6, false);
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionPauseViewer, modifiers, key)) {
        toggleViewerPauseMode(true);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionPauseViewerInputA, modifiers, key)) {
        toggleViewerPauseMode(false);
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevious, modifiers, key)) {
        previousFrame();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerBackward, modifiers, key)) {
        toggleStartBackward();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerStop, modifiers, key)) {
        pausePlayback();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerForward, modifiers, key)) {
        toggleStartForward();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNext, modifiers, key)) {
        nextFrame();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevIncr, modifiers, key)) {
        //prev incr
        previousIncrement();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextIncr, modifiers, key)) {
        //next incr
        nextIncrement();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerFirst, modifiers, key)) {
        //first frame
        firstFrame();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerLast, modifiers, key)) {
        //last frame
        lastFrame();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackIn, modifiers, key)) {
        onPlaybackInButtonClicked();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackOut, modifiers, key)) {
        onPlaybackOutButtonClicked();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevKF, modifiers, key)) {
        //prev key
        app->goToPreviousKeyframe();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextKF, modifiers, key)) {
        //next key
        app->goToNextKeyframe();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionFitViewer, modifiers, key)) {
        centerViewer();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionClipEnabled, modifiers, key)) {
        onClipToProjectButtonToggle( !_imp->clipToProjectFormatButton->isDown() );
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionRefresh, modifiers, key)) {
        refresh(false);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionRefreshWithStats, modifiers, key)) {
        refresh(true);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionROIEnabled, modifiers, key)) {
        onEnableViewerRoIButtonToggle(!_imp->viewerValue<bool>(kViewerParamEnableUserRoI, false));
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionNewROI, modifiers, key)) {
        onCreateNewRoIPressed();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionAutoProxyScrubbing, modifiers, key)) {
        onAutoProxyButtonToggle(!appPTR->getCurrentSettings()->isAutoProxyEnabled());
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyEnabled, modifiers, key)) {
        onRenderScaleButtonClicked(!_imp->viewerValue<bool>(kViewerParamEnableDownscale, false));
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyLevel2, modifiers, key)) {
        _imp->renderScaleCombo->setCurrentIndex(0);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyLevel4, modifiers, key)) {
        _imp->renderScaleCombo->setCurrentIndex(1);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyLevel8, modifiers, key)) {
        _imp->renderScaleCombo->setCurrentIndex(2);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyLevel16, modifiers, key)) {
        _imp->renderScaleCombo->setCurrentIndex(3);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionProxyLevel32, modifiers, key)) {
        _imp->renderScaleCombo->setCurrentIndex(4);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionZoomLevel100, modifiers, key)) {
        _imp->viewer->zoomSlot(100);
        _imp->zoomCombobox->setCurrentIndex_no_emit(7);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionZoomIn, modifiers, key)) {
        zoomIn();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionZoomOut, modifiers, key)) {
        zoomOut();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDNextLayer, modifiers, key)) {
        nextLayer();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDPrevLayer, modifiers, key)) {
        previousLayer();
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput1, modifiers, key)) {
        connectToAInput(0);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput2, modifiers, key)) {
        connectToAInput(1);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput3, modifiers, key)) {
        connectToAInput(2);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput4, modifiers, key)) {
        connectToAInput(3);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput5, modifiers, key)) {
        connectToAInput(4);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput6, modifiers, key)) {
        connectToAInput(5);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput7, modifiers, key)) {
        connectToAInput(6);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput8, modifiers, key)) {
        connectToAInput(7);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput9, modifiers, key)) {
        connectToAInput(8);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput10, modifiers, key)) {
        connectToAInput(9);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput1, modifiers, key)) {
        connectToBInput(0);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput2, modifiers, key)) {
        connectToBInput(1);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput3, modifiers, key)) {
        connectToBInput(2);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput4, modifiers, key)) {
        connectToBInput(3);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput5, modifiers, key)) {
        connectToBInput(4);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput6, modifiers, key)) {
        connectToBInput(5);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput7, modifiers, key)) {
        connectToBInput(6);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput8, modifiers, key)) {
        connectToBInput(7);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput9, modifiers, key)) {
        connectToBInput(8);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput10, modifiers, key)) {
        connectToBInput(9);
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideOverlays, modifiers, key)) {
        _imp->viewer->toggleOverlays();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionMapSiblingOverlays, modifiers, key)) {
        onMapSiblingOverlaysButtonClicked(!_imp->viewerValue<bool>(kViewerParamMapSiblingOverlays, true));
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDToggleWipe, modifiers, key)) {
        _imp->viewer->toggleWipe();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDCenterWipe, modifiers, key)) {
        _imp->viewer->centerWipe();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideAll, modifiers, key)) {
        hideAllToolbars();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionShowAll, modifiers, key)) {
        showAllToolbars();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHidePlayer, modifiers, key)) {
        togglePlayerVisibility();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideTimeline, modifiers, key)) {
        toggleTimelineVisibility();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideInfobar, modifiers, key)) {
        toggleInfobarVisbility();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideLeft, modifiers, key)) {
        toggleLeftToolbarVisiblity();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideRight, modifiers, key)) {
        toggleRightToolbarVisibility();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDActionHideTop, modifiers, key)) {
        toggleTopToolbarVisibility();
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionZoomIn, Qt::NoModifier, key)) { // zoom in/out doesn't care about modifiers
        QWheelEvent e(mapFromGlobal( QCursor::pos() ), QCursor::pos(), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        wheelEvent(&e);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionZoomOut, Qt::NoModifier, key)) { // zoom in/out doesn't care about modifiers
        QWheelEvent e(mapFromGlobal( QCursor::pos() ), QCursor::pos(), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        wheelEvent(&e);
    } else if (key == Qt::Key_Escape) {
        _imp->viewer->s_selectionCleared();
        update();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDSwitchInputAAndB, modifiers, key)) {
        ///Put it after notifyOverlaysKeyDown() because Roto may intercept Enter
        if ( getViewer()->hasFocus() ) {
            switchInputAAndB();
        }
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDPrevView, modifiers, key)) {
        previousView();
    } else if (isKeybind(kShortcutGroupViewer, kShortcutIDNextView, modifiers, key)) {
        nextView();
    } else if (isTabMenuKey(e)) {
        launchTabMenu();
    } else {
        accept = false;
    }
    if (accept) {
        takeClickFocus();
        e->accept();
    } else {
        const bool isModifier = (key == Qt::Key_Control) || (key == Qt::Key_Shift) || (key == Qt::Key_Alt) || (key == Qt::Key_Meta);
        if (isModifier && !(_imp->viewer->isColorSpaceInsetUnderPointer() && !colorSpaceKeepsKey())) {
            gui->setModifierKeyEventViewer(this, e);
        }
        handleUnCaughtKeyPressEvent(e);
        QWidget::keyPressEvent(e);
    }
} // keyPressEvent

void
ViewerTab::keyReleaseEvent(QKeyEvent* e)
{
    // always running in the main thread
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( !getGui() ) {
        return QWidget::keyPressEvent(e);
    }
    const unsigned int mipmapLevel = _imp->viewer->getCurrentMipmapLevel();
    if (notifyOverlaysKeyUp(RenderScale::fromMipmapLevel(mipmapLevel), e)) {
        _imp->viewer->redraw();
    } else {
        const int key = e->key();
        if ((key == Qt::Key_Control) || (key == Qt::Key_Shift) || (key == Qt::Key_Alt) || (key == Qt::Key_Meta)) {
            getGui()->setModifierKeyEventViewer(this, e);
        }
        handleUnCaughtKeyUpEvent(e);
        QWidget::keyReleaseEvent(e);
    }
}

void
ViewerTab::setDisplayChannels(int i,
                              bool setBothInputs)
{
    editViewerKnobs(tr("Display Channels"), [this, i, setBothInputs]() {
        writeDisplayChannels(i, setBothInputs);
    });
    _imp->viewerChannelsAutoswitchedToAlpha = false;
}

void
ViewerTab::writeDisplayChannels(int i,
                                bool setBothInputs)
{
    // The menu and the knobs share the order Luminance, RGB, R, G, B, A, Matte.
    const int index = ((i >= 0) && (i <= 6)) ? i : 1;

    _imp->setViewerValue<int>(kViewerParamDisplayChannels, index);
    if (setBothInputs) {
        _imp->setViewerValue<int>(kViewerParamDisplayChannelsB, index);
    }
}

void
ViewerTab::onViewerChannelsChanged(int i)
{
    setDisplayChannels(i, false);
}

bool
ViewerTab::event(QEvent* e)
{
    if (e->type() == QEvent::ShortcutOverride) {
        // A key taken as a shortcut never reaches keyPressEvent, yet must drop a held press too.
        cancelHeldPenForKeyEvent(static_cast<QKeyEvent*>(e));
    }
    if ((e->type() == QEvent::ShortcutOverride) && claimShortcutOverride(static_cast<QKeyEvent*>(e))) {
        return true;
    }
    // Bars shown while the tab was hidden, or a tab moved into a new layout's pane, get their
    // room once the tab is on screen.
    if ((e->type() == QEvent::Show) && _imp->sceneToolBar && _imp->sceneDisplayBar
        && (_imp->sceneToolBar->isVisibleTo(this) || _imp->sceneDisplayBar->isVisibleTo(this))) {
        requestRoomForSceneBars();
    }

    return QWidget::event(e);
}

void
ViewerTab::requestRoomForSceneBars()
{
    _imp->sceneBarsRoomPending = true;
    QTimer::singleShot(0, this, [this]() {
        makeRoomForSceneBars();
    });
}

void
ViewerTab::makeRoomForSceneBars()
{
    if (!_imp->sceneBarsRoomPending || !isVisible() || (height() <= 0)) {
        return;
    }
    _imp->sceneBarsRoomPending = false;
    int missing = 0;
    const QWidget* bars[] = { _imp->sceneToolBar, _imp->sceneDisplayBar };
    for (const QWidget* bar : bars) {
        if (bar && bar->isVisibleTo(this)) {
            missing = std::max(missing, bar->sizeHint().height() - bar->height());
        }
    }
    QWidget* child = this;
    QWidget* parent = parentWidget();
    while (parent) {
        Splitter* splitter = dynamic_cast<Splitter*>(parent);
        if (splitter && (splitter->orientation() == Qt::Vertical)) {
            splitter->offerRoom(child, missing);

            return;
        }
        child = parent;
        parent = parent->parentWidget();
    }
}

bool
ViewerTab::eventFilter(QObject *target,
                       QEvent* e)
{
    if (target == _imp->timeLineGui) {
        // A drag of the timeline's bounds is one undo entry.
        if (e->type() == QEvent::MouseButtonPress) {
            _imp->timelineBoundsGesture.begin();
        } else if (e->type() == QEvent::MouseButtonRelease) {
            // The timeline emits the drag's last bounds when it handles the release.
            QTimer::singleShot(0, this, [this]() {
                _imp->timelineBoundsGesture.end();
            });
        }

        return QWidget::eventFilter(target, e);
    }
    if (e->type() == QEvent::MouseButtonPress) {
        Gui* gui = getGui();
        if (gui) {
            GuiAppInstancePtr app = gui->getApp();
            if (app) {
                NodeGuiIPtr nodegui_i = _imp->viewerNode->getNode()->getNodeGui();
                assert(nodegui_i);
                NodeGuiPtr nodegui = std::dynamic_pointer_cast<NodeGui>(nodegui_i);
                if (nodegui) {
                    gui->selectNode(nodegui);
                }
            }
        }
    }

    return QWidget::eventFilter(target, e);
}

void
ViewerTab::disconnectViewer()
{
    _imp->viewer->disconnectViewer();
}

QSize
ViewerTab::minimumSizeHint() const
{
    // The rows clip and the side bars fold, so the tab can shrink to the side bars' own minimums
    // around a view of a few pixels; below the rows' heights the layout squeezes them and they clip.
    const int view = TO_DPIX(8);
    int width = view;
    int height = TO_DPIY(8);
    for (int i = 0; i < _imp->viewerLayout->count(); ++i) {
        QWidget* bar = _imp->viewerLayout->itemAt(i)->widget();
        if (!bar || (bar == _imp->viewerSubContainer) || !bar->isVisibleTo(this)) {
            continue;
        }
        const QSize barMinimum = bar->minimumSizeHint().expandedTo(bar->minimumSize());
        width += barMinimum.width();
        height = std::max(height, barMinimum.height());
    }

    return QSize(width, height);
}

QSize
ViewerTab::sizeHint() const
{
    if ( !_imp->playerButtonsContainer->isVisible() ) {
        return QSize(500, 200);
    }

    return QWidget::sizeHint();
}

void
ViewerTab::onViewsComboboxChanged(int index)
{
    editViewerKnobs(tr("Active View"), [this, index]() {
        _imp->setViewerValue<int>(kViewerParamActiveView, index);
    });
    refreshFromViewerKnob(kViewerParamActiveView);
}

void
ViewerTab::previousView()
{
    const int nbViews = _imp->viewsComboBox->count();
    const int current = getCurrentView().value();

    onViewsComboboxChanged((current == 0) ? (nbViews - 1) : (current - 1));
}

void
ViewerTab::nextView()
{
    const int nbViews = _imp->viewsComboBox->count();
    const int current = getCurrentView().value();

    onViewsComboboxChanged((current >= nbViews - 1) ? 0 : (current + 1));
}

NATRON_NAMESPACE_EXIT
