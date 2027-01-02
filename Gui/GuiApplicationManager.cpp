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

#include "GuiApplicationManager.h"
#include "GuiApplicationManagerPrivate.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QDebug>
#include <QDynamicPropertyChangeEvent>
#include <QFile>
#include <QFontDatabase>
#include <QIcon>
#include <QKeySequence>
#include <QMenu>
#include <QPainter>
#include <QPixmapCache>
#include <QSettings>
#include <QTimer>
#include <QtConcurrentRun> // QtCore on Qt4, QtConcurrent on Qt5
#include <QtGlobal> // for Q_OS_*

#include "Global/GLIncludes.h" // must precede qopengl.h
#include <QOpenGLContext>
#include <QtGui/qopenglcontext_platform.h>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#ifdef DEBUG
#include "Global/FloatingPointExceptions.h"
#endif

#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h" // PLUGINID_OFX_*
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/Nodes/Color/ColorBalanceRGB.h"
#include "Engine/Nodes/Color/ColorCorrect.h"
#include "Engine/Nodes/Color/ColorEqualizer.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Color/ToneEqualizer.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Loop/LoopPair.h"
#include "Engine/Nodes/Merge/Merge.h" // PLUGINID_NATRON_NATIVE_MERGE
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Particles/ParticleCollide.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleEmitImage.h"
#include "Engine/Nodes/Particles/ParticleInteract.h"
#include "Engine/Nodes/Particles/ParticleKernel.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Particles/ParticleKill.h"
#include "Engine/Nodes/Particles/ParticleRender.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/Nodes/Transform/AutoStraighten.h"
#include "Engine/Nodes/Transform/LensCorrect.h"
#include "Engine/Nodes/Transform/NeuralUpscale.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/Nodes/Transform/StillsOrient.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Optics/LensKnobs.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/Plugin.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/RotoLatencyProbe.h"
#include "Engine/Settings.h"
#include "Engine/StartupGLDiag.h"
#include "Gui/DocumentationManager.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiDefines.h"
#include "Gui/KnobGuiFactory.h"
#include "Gui/LensBrowser.h"
#include "Gui/MaterialLoader.h"
#include "Gui/Menu.h"
#include "Gui/NodeCreationTrace.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/PreviewThread.h"
#include "Gui/QtEnumConvert.h"
#include "Gui/ScenePresentWindow.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneViewport.h"
#include "Gui/ShaderTweakPicker.h"
#include "Gui/SplashScreen.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/ThemedIcon.h"
#include "Gui/UndoHistory.h"

//All fixed sizes were calculated for a 96 dpi screen
#ifndef Q_OS_DARWIN
#define NATRON_PIXELS_FOR_DPI_DEFAULT 96.
#else
#define NATRON_PIXELS_FOR_DPI_DEFAULT 72.
#endif

NATRON_NAMESPACE_ENTER

namespace {

/**
 * With NATRON_MAIN_HEARTBEAT=1, ticks every 10 ms on the main thread and publishes the gaps between
 * ticks as properties of itself, a child of the application named natronMainHeartbeat. A script's
 * timer needs the GIL, so a thread holding it would pass for the main thread stalling; this does not.
 *
 * natronMainGapMaxMs and natronMainGapMaxAt: the longest gap and when it began, in epoch seconds.
 * natronMainGapsOver100: each gap over 100 ms as [ms, began at], oldest first.
 * Setting natronMainGapReset clears them; setting natronMainGapSample counts the gap up to now, for
 * a reader that has kept the main thread busy since the last tick. Both act before setProperty()
 * returns, and only for a value other than the last: Qt sends no change for the same one.
 **/
class MainHeartbeat
    : public QObject {
public:
    explicit MainHeartbeat(QObject* parent)
        : QObject(parent)
    {
        setObjectName(QString::fromUtf8("natronMainHeartbeat"));
        _timer.setTimerType(Qt::PreciseTimer);
        _timer.setInterval(10);
        QObject::connect(&_timer, &QTimer::timeout, this, [this]() { tick(); });
        reset();
        _timer.start();
    }

    static bool isWanted()
    {
        const QByteArray value = qgetenv("NATRON_MAIN_HEARTBEAT");

        return value == "1";
    }

protected:
    virtual bool event(QEvent* e) OVERRIDE FINAL
    {
        if (e->type() == QEvent::DynamicPropertyChange) {
            const QByteArray name = static_cast<QDynamicPropertyChangeEvent*>(e)->propertyName();
            if (name == "natronMainGapReset") {
                reset();
            } else if (name == "natronMainGapSample") {
                tick();
            }
        }

        return QObject::event(e);
    }

private:
    void reset()
    {
        _last = std::chrono::steady_clock::now();
        _maxMs = 0.;
        _maxAt = 0.;
        _over.clear();
        publish();
    }

    void tick()
    {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const double gapMs = std::chrono::duration<double, std::milli>(now - _last).count();
        _last = now;
        const bool longest = gapMs > _maxMs;
        const bool over = gapMs > 100.;
        if (!longest && !over) {
            return;
        }
        const double epochNow = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        const double began = epochNow - gapMs / 1000.;
        if (longest) {
            _maxMs = gapMs;
            _maxAt = began;
        }
        if (over) {
            _over.push_back(QVariant(QVariantList { gapMs, began }));
        }
        publish();
    }

    void publish()
    {
        setProperty("natronMainGapMaxMs", _maxMs);
        setProperty("natronMainGapMaxAt", (_maxMs > 0.) ? QVariant(_maxAt) : QVariant());
        setProperty("natronMainGapsOver100", _over);
    }

    QTimer _timer;
    std::chrono::steady_clock::time_point _last;
    double _maxMs = 0.;
    double _maxAt = 0.;
    QVariantList _over;
};

StartupGLDiag::QtGLState
currentQtGLState()
{
    StartupGLDiag::QtGLState state;
    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context) {
        return state;
    }
    state.qtContext = context;
    state.nativeKind = StartupGLDiag::QtNativeKind::Unknown;
#if QT_CONFIG(xcb_glx_plugin)
    if (auto* glx = context->nativeInterface<QNativeInterface::QGLXContext>()) {
        state.nativeKind = StartupGLDiag::QtNativeKind::GLX;
        state.nativeContext = glx->nativeContext();

        return state;
    }
#endif
#if QT_CONFIG(egl)
    if (auto* egl = context->nativeInterface<QNativeInterface::QEGLContext>()) {
        state.nativeKind = StartupGLDiag::QtNativeKind::EGL;
        state.nativeContext = egl->nativeContext();
    }
#endif

    return state;
}

} // anonymous namespace

GuiApplicationManager::GuiApplicationManager()
    : AppManager()
    , _imp( new GuiApplicationManagerPrivate(this) )
{
    StartupGLDiag::setQtGLStateQuery(&currentQtGLState);
    StartupGLDiag::installMessageHandler();
    // Before AppManager::load() registers the engine's scene indices.
    SceneViewportRenderer::addSceneIndexRegistration();

    // A colour knob reports each channel separately and a colour picker reports every drag
    // step, and reapplying the stylesheet repolishes every widget, so the changes are
    // coalesced into one reapply.
    _imp->themeReloadTimer.setSingleShot(true);
    _imp->themeReloadTimer.setInterval(150);
    QObject::connect(&_imp->themeReloadTimer, SIGNAL(timeout()), this, SLOT(onThemeReloadTimerTriggered()));
}

GuiApplicationManager::~GuiApplicationManager()
{
    // A termination request delivered by an event loop pumped from here on must not reach a half-destroyed manager.
    markTeardownStarted("destroying the GUI application manager");
    // main() ends the process with _exit right after this, which would cut a presenting thread off
    // mid-swap.
    ScenePresentWindow::stopAll();
    // An exception out of the event loop reaches here with projects still open. ~AppManager would
    // close them only after this class is gone, and their widgets' destructors reach back into it
    // (the shortcut registry freed below, for one).
    while (getNumInstances() > 0) {
        AppInstancePtr front = getAppInstances().front();
        if (!front) {
            break;
        }
        front->quitNow();
    }
    for (AppShortcuts::iterator it = _imp->_actionShortcuts.begin(); it != _imp->_actionShortcuts.end(); ++it) {
        for (GroupShortcuts::iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
            delete it2->second;
        }
    }
    _imp->previewRenderThread.quitThread(false);
    delete _imp->nodesMenu;
    delete _imp->networkNodesMenu;
}

namespace {
/**
 * @brief Maps a PixmapEnum id to its resource path.
 **/
std::string
pixmapEnumToPath(PixmapEnum e)
{
    std::string path;

    switch (e) {
    case NATRON_PIXMAP_PLAYER_PREVIOUS:
        path = NATRON_ICONS_PATH "lucide/step-back.svg";
        break;
    case NATRON_PIXMAP_PLAYER_FIRST_FRAME:
        path = NATRON_ICONS_PATH "lucide/skip-back.svg";
        break;
    case NATRON_PIXMAP_PLAYER_NEXT:
        path = NATRON_ICONS_PATH "lucide/step-forward.svg";
        break;
    case NATRON_PIXMAP_PLAYER_LAST_FRAME:
        path = NATRON_ICONS_PATH "lucide/skip-forward.svg";
        break;
    case NATRON_PIXMAP_PLAYER_NEXT_INCR:
        path = NATRON_ICONS_PATH "natron/incr-next.svg";
        break;
    case NATRON_PIXMAP_PLAYER_NEXT_KEY:
        path = NATRON_ICONS_PATH "natron/key-next.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PREVIOUS_INCR:
        path = NATRON_ICONS_PATH "natron/incr-prev.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PREVIOUS_KEY:
        path = NATRON_ICONS_PATH "natron/key-prev.svg";
        break;
    case NATRON_PIXMAP_ADD_KEYFRAME:
        path = NATRON_ICONS_PATH "lucide/diamond-plus.svg";
        break;
    case NATRON_PIXMAP_REMOVE_KEYFRAME:
        path = NATRON_ICONS_PATH "lucide/diamond-minus.svg";
        break;
    case NATRON_PIXMAP_PLAYER_REWIND_ENABLED:
        path = NATRON_IMAGES_PATH "rewind_enabled.png";
        break;
    case NATRON_PIXMAP_PLAYER_REWIND_DISABLED:
        path = NATRON_ICONS_PATH "natron/play-reverse.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PLAY_ENABLED:
        path = NATRON_ICONS_PATH "lucide/play.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PLAY_DISABLED:
        path = NATRON_ICONS_PATH "lucide/play.svg";
        break;
    case NATRON_PIXMAP_PLAYER_STOP_ENABLED:
        path = NATRON_ICONS_PATH "lucide/square.svg";
        break;
    case NATRON_PIXMAP_PLAYER_STOP_DISABLED:
        path = NATRON_ICONS_PATH "lucide/square.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PAUSE_ENABLED:
        path = NATRON_ICONS_PATH "lucide/pause.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PAUSE_DISABLED:
        path = NATRON_ICONS_PATH "lucide/pause.svg";
        break;

    case NATRON_PIXMAP_PLAYER_LOOP_MODE:
        path = NATRON_ICONS_PATH "lucide/repeat.svg";
        break;
    case NATRON_PIXMAP_PLAYER_BOUNCE:
        path = NATRON_ICONS_PATH "lucide/arrow-left-right.svg";
        break;
    case NATRON_PIXMAP_PLAYER_PLAY_ONCE:
        path = NATRON_ICONS_PATH "lucide/arrow-right-to-line.svg";
        break;
    case NATRON_PIXMAP_PLAYER_TIMELINE_IN:
        path = NATRON_ICONS_PATH "natron/in-point.svg";
        break;
    case NATRON_PIXMAP_PLAYER_TIMELINE_OUT:
        path = NATRON_ICONS_PATH "natron/out-point.svg";
        break;
    case NATRON_PIXMAP_MAXIMIZE_WIDGET:
        path = NATRON_ICONS_PATH "lucide/square-arrow-out-up-right.svg";
        break;
    case NATRON_PIXMAP_MINIMIZE_WIDGET:
        path = NATRON_ICONS_PATH "lucide/minus.svg";
        break;
    case NATRON_PIXMAP_CLOSE_WIDGET:
        path = NATRON_ICONS_PATH "lucide/x.svg";
        break;
    case NATRON_PIXMAP_CLOSE_PANEL:
        path = NATRON_ICONS_PATH "lucide/list-x.svg";
        break;
    case NATRON_PIXMAP_HIDE_UNMODIFIED:
        path = NATRON_ICONS_PATH "lucide/list-filter.svg";
        break;
    case NATRON_PIXMAP_UNHIDE_UNMODIFIED:
        path = NATRON_ICONS_PATH "lucide/list-filter.svg";
        break;
    case NATRON_PIXMAP_HELP_WIDGET:
        path = NATRON_ICONS_PATH "lucide/circle-question-mark.svg";
        break;
    case NATRON_PIXMAP_GROUPBOX_FOLDED:
        path = NATRON_ICONS_PATH "lucide/chevron-right.svg";
        break;
    case NATRON_PIXMAP_GROUPBOX_UNFOLDED:
        path = NATRON_ICONS_PATH "lucide/chevron-down.svg";
        break;
    case NATRON_PIXMAP_UNDO:
        path = NATRON_ICONS_PATH "lucide/undo-2.svg";
        break;
    case NATRON_PIXMAP_REDO:
        path = NATRON_ICONS_PATH "lucide/redo-2.svg";
        break;
    case NATRON_PIXMAP_UNDO_GRAYSCALE:
        path = NATRON_ICONS_PATH "lucide/undo-2.svg";
        break;
    case NATRON_PIXMAP_REDO_GRAYSCALE:
        path = NATRON_ICONS_PATH "lucide/redo-2.svg";
        break;
    case NATRON_PIXMAP_RESTORE_DEFAULTS_ENABLED:
        path = NATRON_ICONS_PATH "lucide/rotate-ccw.svg";
        break;
    case NATRON_PIXMAP_RESTORE_DEFAULTS_DISABLED:
        path = NATRON_IMAGES_PATH "restoreDefaultDisabled.png";
        break;
    case NATRON_PIXMAP_TAB_WIDGET_LAYOUT_BUTTON:
        path = NATRON_ICONS_PATH "lucide/layout-grid.svg";
        break;
    case NATRON_PIXMAP_TAB_WIDGET_LAYOUT_BUTTON_ANCHOR:
        path = NATRON_ICONS_PATH "natron/layout-anchor.svg";
        break;
    case NATRON_PIXMAP_TAB_WIDGET_SPLIT_HORIZONTALLY:
        path = NATRON_ICONS_PATH "lucide/columns-2.svg";
        break;
    case NATRON_PIXMAP_TAB_WIDGET_SPLIT_VERTICALLY:
        path = NATRON_ICONS_PATH "lucide/rows-2.svg";
        break;
    case NATRON_PIXMAP_VIEWER_CENTER:
        path = NATRON_ICONS_PATH "lucide/focus.svg";
        break;
    case NATRON_PIXMAP_VIEWER_FULL_FRAME_OFF:
        path = NATRON_ICONS_PATH "lucide/fullscreen.svg";
        break;
    case NATRON_PIXMAP_VIEWER_FULL_FRAME_ON:
        path = NATRON_ICONS_PATH "lucide/fullscreen.svg";
        break;
    case NATRON_PIXMAP_VIEWER_CLIP_TO_PROJECT_ENABLED:
        path = NATRON_ICONS_PATH "lucide/square-dashed.svg";
        break;
    case NATRON_PIXMAP_VIEWER_CLIP_TO_PROJECT_DISABLED:
        path = NATRON_ICONS_PATH "lucide/square-dashed.svg";
        break;
    case NATRON_PIXMAP_VIEWER_REFRESH:
        path = NATRON_ICONS_PATH "lucide/refresh-cw.svg";
        break;
    case NATRON_PIXMAP_VIEWER_REFRESH_ACTIVE:
        path = NATRON_ICONS_PATH "lucide/refresh-cw.svg";
        break;
    case NATRON_PIXMAP_VIEWER_ROI_ENABLED:
        path = NATRON_ICONS_PATH "natron/roi.svg";
        break;
    case NATRON_PIXMAP_VIEWER_ROI_DISABLED:
        path = NATRON_ICONS_PATH "natron/roi.svg";
        break;
    case NATRON_PIXMAP_VIEWER_RENDER_SCALE:
        path = NATRON_ICONS_PATH "natron/render-scale.svg";
        break;
    case NATRON_PIXMAP_VIEWER_RENDER_SCALE_CHECKED:
        path = NATRON_ICONS_PATH "natron/render-scale.svg";
        break;
    case NATRON_PIXMAP_OPEN_FILE:
        path = NATRON_ICONS_PATH "lucide/folder-open.svg";
        break;
    case NATRON_PIXMAP_COLORWHEEL:
        path = NATRON_ICONS_PATH "lucide/swatch-book.svg";
        break;
    case NATRON_PIXMAP_COLOR_ADJUST_DROPDOWN:
        path = NATRON_ICONS_PATH "lucide/chevrons-down.svg";
        break;
    case NATRON_PIXMAP_COLOR_EDIT_MODE:
        path = NATRON_ICONS_PATH "lucide/expand.svg";
        break;
    case NATRON_PIXMAP_OVERLAY:
        path = NATRON_ICONS_PATH "lucide/paint-bucket.svg";
        break;
    case NATRON_PIXMAP_ROTO_MERGE:
        path = NATRON_ICONS_PATH "lucide/layers-2.svg";
        break;
    case NATRON_PIXMAP_COLOR_PICKER:
        path = NATRON_ICONS_PATH "lucide/pipette.svg";
        break;

    case NATRON_PIXMAP_IO_GROUPING:
        path = NATRON_ICONS_PATH "lucide/image.svg";
        break;
    case NATRON_PIXMAP_3D_GROUPING:
        path = NATRON_ICONS_PATH "lucide/box.svg";
        break;
    case NATRON_PIXMAP_CHANNEL_GROUPING:
        path = NATRON_ICONS_PATH "lucide/menu.svg";
        break;
    case NATRON_PIXMAP_MERGE_GROUPING:
        path = NATRON_ICONS_PATH "lucide/layers-2.svg";
        break;
    case NATRON_PIXMAP_COLOR_GROUPING:
        path = NATRON_ICONS_PATH "lucide/palette.svg";
        break;
    case NATRON_PIXMAP_TRANSFORM_GROUPING:
        path = NATRON_ICONS_PATH "lucide/move.svg";
        break;
    case NATRON_PIXMAP_DEEP_GROUPING:
        path = NATRON_ICONS_PATH "natron/deep.svg";
        break;
    case NATRON_PIXMAP_VDB_GROUPING:
        path = NATRON_ICONS_PATH "natron/vdb.svg";
        break;
    case NATRON_PIXMAP_PYRO_GROUPING:
        path = NATRON_ICONS_PATH "natron/pyro.svg";
        break;
    case NATRON_PIXMAP_PARTICLES_GROUPING:
        path = NATRON_ICONS_PATH "natron/particle-group.svg";
        break;
    case NATRON_PIXMAP_USD_GROUPING:
        path = NATRON_ICONS_PATH "natron/usd.svg";
        break;
    case NATRON_PIXMAP_METADATA_GROUPING:
        path = NATRON_ICONS_PATH "lucide/tags.svg";
        break;
    case NATRON_PIXMAP_RFV_GROUPING:
        path = NATRON_ICONS_PATH "natron/rfv.svg";
        break;
    case NATRON_PIXMAP_FILTER_GROUPING:
        path = NATRON_ICONS_PATH "natron/filter.svg";
        break;
    case NATRON_PIXMAP_MULTIVIEW_GROUPING:
        path = NATRON_ICONS_PATH "lucide/glasses.svg";
        break;
    case NATRON_PIXMAP_MISC_GROUPING:
        path = NATRON_ICONS_PATH "lucide/shapes.svg";
        break;
    case NATRON_PIXMAP_OTHER_PLUGINS:
        path = NATRON_ICONS_PATH "lucide/puzzle.svg";
        break;
    case NATRON_PIXMAP_TOOLSETS_GROUPING:
        path = NATRON_ICONS_PATH "lucide/wrench.svg";
        break;
    case NATRON_PIXMAP_KEYER_GROUPING:
        path = NATRON_ICONS_PATH "lucide/pipette.svg";
        break;
    case NATRON_PIXMAP_TIME_GROUPING:
        path = NATRON_ICONS_PATH "lucide/clock.svg";
        break;
    case NATRON_PIXMAP_RAW_GROUP:
        path = NATRON_ICONS_PATH "lucide/aperture.svg";
        break;
    case NATRON_PIXMAP_LOOP_GROUP:
        path = NATRON_ICONS_PATH "lucide/repeat.svg";
        break;
    case NATRON_PIXMAP_PAINT_GROUPING:
        path = NATRON_ICONS_PATH "lucide/brush.svg";
        break;

    case NATRON_PIXMAP_OPEN_EFFECTS_GROUPING:
        path = NATRON_IMAGES_PATH "openeffects.png";
        break;
    case NATRON_PIXMAP_COMBOBOX:
        path = NATRON_ICONS_PATH "lucide/chevron-down.svg";
        break;
    case NATRON_PIXMAP_COMBOBOX_PRESSED:
        path = NATRON_ICONS_PATH "lucide/chevron-down.svg";
        break;
    case NATRON_PIXMAP_READ_IMAGE:
        path = NATRON_IMAGES_PATH "readImage.png";
        break;
    case NATRON_PIXMAP_WRITE_IMAGE:
        path = NATRON_IMAGES_PATH "writeImage.png";
        break;

    case NATRON_PIXMAP_APP_ICON:
        path = NATRON_APPLICATION_ICON_PATH;
        break;
    case NATRON_PIXMAP_INVERTED:
        path = NATRON_ICONS_PATH "natron/inverted.svg";
        break;
    case NATRON_PIXMAP_UNINVERTED:
        path = NATRON_ICONS_PATH "natron/inverted.svg";
        break;
    case NATRON_PIXMAP_VISIBLE:
        path = NATRON_ICONS_PATH "lucide/eye.svg";
        break;
    case NATRON_PIXMAP_UNVISIBLE:
        path = NATRON_ICONS_PATH "lucide/eye-off.svg";
        break;
    case NATRON_PIXMAP_LOCKED:
        path = NATRON_ICONS_PATH "lucide/lock.svg";
        break;
    case NATRON_PIXMAP_UNLOCKED:
        path = NATRON_ICONS_PATH "lucide/lock-open.svg";
        break;
    case NATRON_PIXMAP_LAYER:
        path = NATRON_ICONS_PATH "lucide/layers.svg";
        break;
    case NATRON_PIXMAP_BEZIER:
        path = NATRON_ICONS_PATH "lucide/spline.svg";
        break;
    case NATRON_PIXMAP_CURVE:
        path = NATRON_IMAGES_PATH "curve.png";
        break;
    case NATRON_PIXMAP_BEZIER_32:
        path = NATRON_ICONS_PATH "lucide/pen-tool.svg";
        break;
    case NATRON_PIXMAP_PENCIL:
        path = NATRON_ICONS_PATH "lucide/pencil.svg";
        break;
    case NATRON_PIXMAP_ELLIPSE:
        path = NATRON_ICONS_PATH "natron/ellipse-handles.svg";
        break;
    case NATRON_PIXMAP_RECTANGLE:
        path = NATRON_ICONS_PATH "natron/rectangle-handles.svg";
        break;
    case NATRON_PIXMAP_ADD_POINTS:
        path = NATRON_ICONS_PATH "natron/add-points.svg";
        break;
    case NATRON_PIXMAP_REMOVE_POINTS:
        path = NATRON_ICONS_PATH "natron/remove-points.svg";
        break;
    case NATRON_PIXMAP_REMOVE_FEATHER:
        path = NATRON_ICONS_PATH "natron/remove-feather.svg";
        break;
    case NATRON_PIXMAP_CUSP_POINTS:
        path = NATRON_ICONS_PATH "natron/cusp-point.svg";
        break;
    case NATRON_PIXMAP_SMOOTH_POINTS:
        path = NATRON_ICONS_PATH "lucide/tangent.svg";
        break;
    case NATRON_PIXMAP_OPEN_CLOSE_CURVE:
        path = NATRON_ICONS_PATH "natron/open-close-curve.svg";
        break;
    case NATRON_PIXMAP_SELECT_ALL:
        path = NATRON_ICONS_PATH "lucide/list-checks.svg";
        break;
    case NATRON_PIXMAP_SELECT_POINTS:
        path = NATRON_ICONS_PATH "natron/select-points.svg";
        break;
    case NATRON_PIXMAP_SELECT_FEATHER:
        path = NATRON_ICONS_PATH "natron/select-feather.svg";
        break;
    case NATRON_PIXMAP_SELECT_CURVES:
        path = NATRON_ICONS_PATH "natron/select-curves.svg";
        break;
    case NATRON_PIXMAP_AUTO_KEYING_ENABLED:
        path = NATRON_ICONS_PATH "lucide/timer.svg";
        break;
    case NATRON_PIXMAP_AUTO_KEYING_DISABLED:
        path = NATRON_ICONS_PATH "lucide/timer.svg";
        break;
    case NATRON_PIXMAP_STICKY_SELECTION_ENABLED:
        path = NATRON_ICONS_PATH "lucide/pin.svg";
        break;
    case NATRON_PIXMAP_STICKY_SELECTION_DISABLED:
        path = NATRON_ICONS_PATH "lucide/pin.svg";
        break;
    case NATRON_PIXMAP_FEATHER_LINK_ENABLED:
        path = NATRON_ICONS_PATH "lucide/link.svg";
        break;
    case NATRON_PIXMAP_FEATHER_LINK_DISABLED:
        path = NATRON_ICONS_PATH "lucide/link.svg";
        break;
    case NATRON_PIXMAP_FEATHER_VISIBLE:
        path = NATRON_ICONS_PATH "lucide/feather.svg";
        break;
    case NATRON_PIXMAP_FEATHER_UNVISIBLE:
        path = NATRON_ICONS_PATH "lucide/feather.svg";
        break;
    case NATRON_PIXMAP_RIPPLE_EDIT_ENABLED:
        path = NATRON_ICONS_PATH "lucide/waves-horizontal.svg";
        break;
    case NATRON_PIXMAP_RIPPLE_EDIT_DISABLED:
        path = NATRON_ICONS_PATH "lucide/waves-horizontal.svg";
        break;
    case NATRON_PIXMAP_BOLD_CHECKED:
        path = NATRON_ICONS_PATH "lucide/bold.svg";
        break;
    case NATRON_PIXMAP_BOLD_UNCHECKED:
        path = NATRON_ICONS_PATH "lucide/bold.svg";
        break;
    case NATRON_PIXMAP_ITALIC_UNCHECKED:
        path = NATRON_ICONS_PATH "lucide/italic.svg";
        break;
    case NATRON_PIXMAP_ITALIC_CHECKED:
        path = NATRON_ICONS_PATH "lucide/italic.svg";
        break;
    case NATRON_PIXMAP_CLEAR_ALL_ANIMATION:
        path = NATRON_ICONS_PATH "lucide/trash.svg";
        break;
    case NATRON_PIXMAP_CLEAR_BACKWARD_ANIMATION:
        path = NATRON_ICONS_PATH "natron/clear-anim-bw.svg";
        break;
    case NATRON_PIXMAP_CLEAR_FORWARD_ANIMATION:
        path = NATRON_ICONS_PATH "natron/clear-anim-fw.svg";
        break;
    case NATRON_PIXMAP_UPDATE_VIEWER_ENABLED:
        path = NATRON_IMAGES_PATH "updateViewerEnabled.png";
        break;
    case NATRON_PIXMAP_UPDATE_VIEWER_DISABLED:
        path = NATRON_IMAGES_PATH "updateViewerDisabled.png";
        break;
    case NATRON_PIXMAP_SETTINGS:
        path = NATRON_ICONS_PATH "lucide/settings.svg";
        break;
    case NATRON_PIXMAP_FREEZE_ENABLED:
        path = NATRON_ICONS_PATH "lucide/snowflake.svg";
        break;
    case NATRON_PIXMAP_FREEZE_DISABLED:
        path = NATRON_ICONS_PATH "lucide/snowflake.svg";
        break;
    case NATRON_PIXMAP_VIEWER_ICON:
        path = NATRON_IMAGES_PATH "viewer_icon.png";
        break;
    case NATRON_PIXMAP_VIEWER_CHECKERBOARD_ENABLED:
        path = NATRON_ICONS_PATH "natron/checkerboard.svg";
        break;
    case NATRON_PIXMAP_VIEWER_CHECKERBOARD_DISABLED:
        path = NATRON_ICONS_PATH "natron/checkerboard.svg";
        break;
    case NATRON_PIXMAP_VIEWER_ZEBRA_ENABLED:
        path = NATRON_IMAGES_PATH "zebra_on.png";
        break;
    case NATRON_PIXMAP_VIEWER_ZEBRA_DISABLED:
        path = NATRON_IMAGES_PATH "zebra_off.png";
        break;
    case NATRON_PIXMAP_VIEWER_GAMMA_ENABLED:
        path = NATRON_ICONS_PATH "natron/gamma.svg";
        break;
    case NATRON_PIXMAP_VIEWER_GAMMA_DISABLED:
        path = NATRON_ICONS_PATH "natron/gamma.svg";
        break;
    case NATRON_PIXMAP_VIEWER_PROCESS_ENABLED:
        path = NATRON_ICONS_PATH "natron/viewer-process.svg";
        break;
    case NATRON_PIXMAP_VIEWER_GAIN_ENABLED:
        path = NATRON_ICONS_PATH "lucide/aperture.svg";
        break;
    case NATRON_PIXMAP_VIEWER_GAIN_DISABLED:
        path = NATRON_ICONS_PATH "lucide/aperture.svg";
        break;
    case NATRON_PIXMAP_ADD_TRACK:
        path = NATRON_ICONS_PATH "lucide/crosshair.svg";
        break;
    case NATRON_PIXMAP_ADD_USER_KEY:
        path = NATRON_ICONS_PATH "lucide/diamond-plus.svg";
        break;
    case NATRON_PIXMAP_REMOVE_USER_KEY:
        path = NATRON_ICONS_PATH "lucide/diamond-minus.svg";
        break;
    case NATRON_PIXMAP_PREV_USER_KEY:
        path = NATRON_ICONS_PATH "natron/key-prev.svg";
        break;
    case NATRON_PIXMAP_NEXT_USER_KEY:
        path = NATRON_ICONS_PATH "natron/key-next.svg";
        break;
    case NATRON_PIXMAP_TRACK_RANGE:
        path = NATRON_ICONS_PATH "natron/track-range.svg";
        break;
    case NATRON_PIXMAP_TRACK_ALL_KEYS:
        path = NATRON_ICONS_PATH "natron/track-all-keys.svg";
        break;
    case NATRON_PIXMAP_TRACK_CURRENT_KEY:
        path = NATRON_ICONS_PATH "natron/track-current-key.svg";
        break;
    case NATRON_PIXMAP_TRACK_BACKWARD_OFF:
        path = NATRON_ICONS_PATH "natron/play-reverse.svg";
        break;
    case NATRON_PIXMAP_TRACK_BACKWARD_ON:
        path = NATRON_ICONS_PATH "natron/play-reverse.svg";
        break;
    case NATRON_PIXMAP_TRACK_FORWARD_OFF:
        path = NATRON_ICONS_PATH "lucide/play.svg";
        break;
    case NATRON_PIXMAP_TRACK_FORWARD_ON:
        path = NATRON_ICONS_PATH "lucide/play.svg";
        break;
    case NATRON_PIXMAP_TRACK_PREVIOUS:
        path = NATRON_ICONS_PATH "lucide/step-back.svg";
        break;
    case NATRON_PIXMAP_TRACK_NEXT:
        path = NATRON_ICONS_PATH "lucide/step-forward.svg";
        break;
    case NATRON_PIXMAP_RESET_TRACK_OFFSET:
        path = NATRON_ICONS_PATH "lucide/undo-dot.svg";
        break;
    case NATRON_PIXMAP_HIDE_TRACK_ERROR:
        path = NATRON_ICONS_PATH "lucide/triangle-alert.svg";
        break;
    case NATRON_PIXMAP_SHOW_TRACK_ERROR:
        path = NATRON_ICONS_PATH "lucide/triangle-alert.svg";
        break;
    case NATRON_PIXMAP_CREATE_USER_KEY_ON_MOVE_ON:
        path = NATRON_ICONS_PATH "natron/key-on-move.svg";
        break;
    case NATRON_PIXMAP_CREATE_USER_KEY_ON_MOVE_OFF:
        path = NATRON_ICONS_PATH "natron/key-on-move.svg";
        break;
    case NATRON_PIXMAP_RESET_USER_KEYS:
        path = NATRON_IMAGES_PATH "removeUserKeys.png";
        break;
    case NATRON_PIXMAP_CENTER_VIEWER_ON_TRACK:
        path = NATRON_ICONS_PATH "lucide/locate-fixed.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_CLEAR_OUTPUT:
        path = NATRON_ICONS_PATH "lucide/brush-cleaning.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_EXEC_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/circle-play.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_LOAD_EXEC_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/file-play.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_LOAD_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/file-code.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_NEXT_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/arrow-right.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_OUTPUT_PANE_ACTIVATED:
        path = NATRON_ICONS_PATH "lucide/panel-top.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_OUTPUT_PANE_DEACTIVATED:
        path = NATRON_ICONS_PATH "lucide/panel-top.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_PREVIOUS_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/arrow-left.svg";
        break;
    case NATRON_PIXMAP_SCRIPT_SAVE_SCRIPT:
        path = NATRON_ICONS_PATH "lucide/save.svg";
        break;

    case NATRON_PIXMAP_MERGE_ATOP:
        path = NATRON_IMAGES_PATH "merge_atop.png";
        break;
    case NATRON_PIXMAP_MERGE_AVERAGE:
        path = NATRON_IMAGES_PATH "merge_average.png";
        break;
    case NATRON_PIXMAP_MERGE_COLOR:
        path = NATRON_IMAGES_PATH "merge_color.png";
        break;
    case NATRON_PIXMAP_MERGE_COLOR_BURN:
        path = NATRON_IMAGES_PATH "merge_color_burn.png";
        break;
    case NATRON_PIXMAP_MERGE_COLOR_DODGE:
        path = NATRON_IMAGES_PATH "merge_color_dodge.png";
        break;
    case NATRON_PIXMAP_MERGE_CONJOINT_OVER:
        path = NATRON_IMAGES_PATH "merge_conjoint_over.png";
        break;
    case NATRON_PIXMAP_MERGE_COPY:
        path = NATRON_IMAGES_PATH "merge_copy.png";
        break;
    case NATRON_PIXMAP_MERGE_DIFFERENCE:
        path = NATRON_IMAGES_PATH "merge_difference.png";
        break;
    case NATRON_PIXMAP_MERGE_DISJOINT_OVER:
        path = NATRON_IMAGES_PATH "merge_disjoint_over.png";
        break;
    case NATRON_PIXMAP_MERGE_DIVIDE:
        path = NATRON_IMAGES_PATH "merge_divide.png";
        break;
    case NATRON_PIXMAP_MERGE_EXCLUSION:
        path = NATRON_IMAGES_PATH "merge_exclusion.png";
        break;
    case NATRON_PIXMAP_MERGE_FREEZE:
        path = NATRON_IMAGES_PATH "merge_freeze.png";
        break;
    case NATRON_PIXMAP_MERGE_FROM:
        path = NATRON_IMAGES_PATH "merge_from.png";
        break;
    case NATRON_PIXMAP_MERGE_GEOMETRIC:
        path = NATRON_IMAGES_PATH "merge_geometric.png";
        break;
    case NATRON_PIXMAP_MERGE_GRAIN_EXTRACT:
        path = NATRON_IMAGES_PATH "merge_grain_extract.png";
        break;
    case NATRON_PIXMAP_MERGE_GRAIN_MERGE:
        path = NATRON_IMAGES_PATH "merge_grain_merge.png";
        break;
    case NATRON_PIXMAP_MERGE_HARD_LIGHT:
        path = NATRON_IMAGES_PATH "merge_hardlight.png";
        break;
    case NATRON_PIXMAP_MERGE_HUE:
        path = NATRON_IMAGES_PATH "merge_hue.png";
        break;
    case NATRON_PIXMAP_MERGE_HYPOT:
        path = NATRON_IMAGES_PATH "merge_hypot.png";
        break;
    case NATRON_PIXMAP_MERGE_IN:
        path = NATRON_IMAGES_PATH "merge_in.png";
        break;
    case NATRON_PIXMAP_MERGE_LUMINOSITY:
        path = NATRON_IMAGES_PATH "merge_luminosity.png";
        break;
    case NATRON_PIXMAP_MERGE_MASK:
        path = NATRON_IMAGES_PATH "merge_mask.png";
        break;
    case NATRON_PIXMAP_MERGE_MATTE:
        path = NATRON_IMAGES_PATH "merge_matte.png";
        break;
    case NATRON_PIXMAP_MERGE_MAX:
        path = NATRON_IMAGES_PATH "merge_max.png";
        break;
    case NATRON_PIXMAP_MERGE_MIN:
        path = NATRON_IMAGES_PATH "merge_min.png";
        break;
    case NATRON_PIXMAP_MERGE_MINUS:
        path = NATRON_IMAGES_PATH "merge_minus.png";
        break;
    case NATRON_PIXMAP_MERGE_MULTIPLY:
        path = NATRON_IMAGES_PATH "merge_multiply.png";
        break;
    case NATRON_PIXMAP_MERGE_OUT:
        path = NATRON_IMAGES_PATH "merge_out.png";
        break;
    case NATRON_PIXMAP_MERGE_OVER:
        path = NATRON_IMAGES_PATH "merge_over.png";
        break;
    case NATRON_PIXMAP_MERGE_OVERLAY:
        path = NATRON_IMAGES_PATH "merge_overlay.png";
        break;
    case NATRON_PIXMAP_MERGE_PINLIGHT:
        path = NATRON_IMAGES_PATH "merge_pinlight.png";
        break;
    case NATRON_PIXMAP_MERGE_PLUS:
        path = NATRON_IMAGES_PATH "merge_plus.png";
        break;
    case NATRON_PIXMAP_MERGE_REFLECT:
        path = NATRON_IMAGES_PATH "merge_reflect.png";
        break;
    case NATRON_PIXMAP_MERGE_SATURATION:
        path = NATRON_IMAGES_PATH "merge_saturation.png";
        break;
    case NATRON_PIXMAP_MERGE_SCREEN:
        path = NATRON_IMAGES_PATH "merge_screen.png";
        break;
    case NATRON_PIXMAP_MERGE_SOFT_LIGHT:
        path = NATRON_IMAGES_PATH "merge_softlight.png";
        break;
    case NATRON_PIXMAP_MERGE_STENCIL:
        path = NATRON_IMAGES_PATH "merge_stencil.png";
        break;
    case NATRON_PIXMAP_MERGE_UNDER:
        path = NATRON_IMAGES_PATH "merge_under.png";
        break;
    case NATRON_PIXMAP_MERGE_XOR:
        path = NATRON_IMAGES_PATH "merge_xor.png";
        break;

    case NATRON_PIXMAP_LINK_CURSOR:
        path = NATRON_ICONS_PATH "natron/link-cursor.svg";
        break;
    case NATRON_PIXMAP_LINK_MULT_CURSOR:
        path = NATRON_ICONS_PATH "natron/link-mult-cursor.svg";
        break;
    case NATRON_PIXMAP_ENTER_GROUP:
        path = NATRON_ICONS_PATH "lucide/square-arrow-right-enter.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_BUILDUP_ENABLED:
        path = NATRON_ICONS_PATH "natron/buildup.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_BUILDUP_DISABLED:
        path = NATRON_ICONS_PATH "natron/buildup.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_BLUR:
        path = NATRON_ICONS_PATH "lucide/droplet.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_BURN:
        path = NATRON_ICONS_PATH "lucide/flame.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_CLONE:
        path = NATRON_ICONS_PATH "natron/clone-stamp.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_DODGE:
        path = NATRON_ICONS_PATH "lucide/sun.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_ERASER:
        path = NATRON_ICONS_PATH "lucide/eraser.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_PRESSURE_ENABLED:
        path = NATRON_ICONS_PATH "natron/pressure.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_PRESSURE_DISABLED:
        path = NATRON_ICONS_PATH "natron/pressure.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_REVEAL:
        path = NATRON_ICONS_PATH "lucide/stamp.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_SHARPEN:
        path = NATRON_ICONS_PATH "lucide/triangle.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_SMEAR:
        path = NATRON_ICONS_PATH "lucide/pointer.svg";
        break;
    case NATRON_PIXMAP_ROTOPAINT_SOLID:
        path = NATRON_ICONS_PATH "lucide/brush.svg";
        break;
    case NATRON_PIXMAP_ROTO_NODE_ICON:
        path = NATRON_IMAGES_PATH "rotoNodeIcon.png";
        break;
    case NATRON_PIXMAP_INTERP_LINEAR:
        path = NATRON_ICONS_PATH "natron/interp-linear.svg";
        break;
    case NATRON_PIXMAP_INTERP_CURVE:
        path = NATRON_ICONS_PATH "natron/interp-free.svg";
        break;
    case NATRON_PIXMAP_INTERP_CONSTANT:
        path = NATRON_ICONS_PATH "natron/interp-constant.svg";
        break;
    case NATRON_PIXMAP_INTERP_BREAK:
        path = NATRON_ICONS_PATH "natron/interp-break.svg";
        break;
    case NATRON_PIXMAP_INTERP_CURVE_C:
        path = NATRON_ICONS_PATH "natron/interp-cubic.svg";
        break;
    case NATRON_PIXMAP_INTERP_CURVE_H:
        path = NATRON_ICONS_PATH "natron/interp-horizontal.svg";
        break;
    case NATRON_PIXMAP_INTERP_CURVE_R:
        path = NATRON_ICONS_PATH "natron/interp-catmull.svg";
        break;
    case NATRON_PIXMAP_INTERP_CURVE_Z:
        path = NATRON_ICONS_PATH "natron/interp-smooth.svg";
        break;
        // DON'T add a default: case here
    } // switch

    return path;
} // pixmapEnumToPath

} // anon namespace

void
GuiApplicationManager::getIcon(PixmapEnum e,
                               QPixmap* pix) const
{
    std::string path = pixmapEnumToPath(e);

    if (path.empty()) {
        assert(!"Missing image.");
        return;
    }

    const QString qpath = QString::fromUtf8(path.c_str());

    if (ThemedIcon::isSvgPath(qpath)) {
        // The vendored glyphs are drawn on Lucide's 24-unit grid; this is their own
        // natural size, not a UI constant, so a direct request scales from here.
        const int naturalSize = 24;

        *pix = ThemedIcon::cachedPixmap(qpath, naturalSize, ThemedIcon::themeTextColor(), qApp->devicePixelRatio());

        return;
    }

    // put a breakpoint in png_chunk_report to catch the error "libpng warning: iCCP: known incorrect sRGB profile"
    if (!QPixmapCache::find(QString::number(e), pix)) {
        pix->load(qpath);
        QPixmapCache::insert(QString::number(e), *pix);
    }
} // getIcon

void
GuiApplicationManager::getIcon(PixmapEnum e,
                               int size,
                               QPixmap* pix) const
{
    std::string path = pixmapEnumToPath(e);
    const QString qpath = QString::fromUtf8(path.c_str());

    if (!path.empty() && ThemedIcon::isSvgPath(qpath)) {
        *pix = ThemedIcon::cachedPixmap(qpath, size, ThemedIcon::themeTextColor(), qApp->devicePixelRatio());

        return;
    }

    const QString key = QString::number(e) + QLatin1Char('@') + QString::number(size);

    if (!QPixmapCache::find(key, pix)) {
        getIcon(e, pix);
        if (std::max( pix->width(), pix->height() ) != size) {
            *pix = pix->scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        QPixmapCache::insert(key, *pix);
    }
}

void
GuiApplicationManager::getIcon(PixmapEnum e,
                               int size,
                               QIcon* icon) const
{
    std::string path = pixmapEnumToPath(e);
    const QString qpath = QString::fromUtf8(path.c_str());

    if (!path.empty() && ThemedIcon::isSvgPath(qpath)) {
        // Gives toolbox and menu grouping icons the same themed Normal/On/Disabled
        // states as any other themed glyph, instead of Qt's generic auto-disabled look.
        *icon = ThemedIcon::icon(qpath, size);
        return;
    }

    QPixmap pix;
    getIcon(e, size, &pix);
    icon->addPixmap(pix);
}

void
GuiApplicationManager::getIcon(PixmapEnum off,
                               PixmapEnum on,
                               int size,
                               QIcon* icon) const
{
    const QString offPath = QString::fromUtf8(pixmapEnumToPath(off).c_str());
    const QString onPath = QString::fromUtf8(pixmapEnumToPath(on).c_str());

    if (ThemedIcon::isSvgPath(offPath) && ThemedIcon::isSvgPath(onPath)) {
        *icon = ThemedIcon::icon(offPath, onPath, size);

        return;
    }

    QPixmap offPix, onPix;
    getIcon(off, size, &offPix);
    getIcon(on, size, &onPix);
    *icon = QIcon();
    icon->addPixmap(offPix, QIcon::Normal, QIcon::Off);
    icon->addPixmap(onPix, QIcon::Normal, QIcon::On);
}

const std::list<PluginGroupNodePtr>&
GuiApplicationManager::getTopLevelPluginsToolButtons() const
{
    return _imp->_topLevelToolButtons;
}

const QCursor &
GuiApplicationManager::getColorPickerCursor() const
{
    return _imp->_colorPickerCursor;
}

const QCursor &
GuiApplicationManager::getLinkToCursor() const
{
    return _imp->_linkToCursor;
}

const QCursor &
GuiApplicationManager::getLinkToMultCursor() const
{
    return _imp->_linkMultCursor;
}

bool
GuiApplicationManager::initGui(const CLArgs& args)
{
    // Closing a heavy scene must not freeze the window.
    SceneTeardown::setDeferred(true);
    if (MainHeartbeat::isWanted() && qApp && !qApp->findChild<QObject*>(QString::fromUtf8("natronMainHeartbeat"), Qt::FindDirectChildrenOnly)) {
        new MainHeartbeat(qApp);
    }

    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    //load custom fonts
    QString fontResource = QString::fromUtf8(":/Resources/Fonts/%1.ttf");
    QStringList fontFilenames;

    fontFilenames << fontResource.arg( QString::fromUtf8("DroidSans") );
    fontFilenames << fontResource.arg( QString::fromUtf8("DroidSans-Bold") );
    Q_FOREACH (const QString &fontFilename, fontFilenames) {
        int fontID = QFontDatabase::addApplicationFont(fontFilename);

        qDebug() << "fontID=" << fontID << "families=" << QFontDatabase::applicationFontFamilies(fontID);
    }
    QString fontFamily = QString::fromUtf8(NATRON_FONT);
    int fontSize = NATRON_FONT_SIZE_11;


    ///Do not load old font stored in the setting "systemFont" on Natron < 2 because it might contain a crappy font.
    if ( settings.contains( QString::fromUtf8(kQSettingsSoftwareMajorVersionSettingName) ) && (settings.value( QString::fromUtf8(kQSettingsSoftwareMajorVersionSettingName) ).toInt() >= 2) ) {
        if ( settings.contains( QString::fromUtf8("systemFont") ) ) {
            fontFamily = settings.value( QString::fromUtf8("systemFont") ).toString();
        }
    }


    if ( settings.contains( QString::fromUtf8("fontSize") ) ) {
        fontSize = settings.value( QString::fromUtf8("fontSize") ).toInt();
    }
    //fontFamily = "Courier"; fontSize = 24; // for debugging purposes
    qDebug() << "Setting application font to " << fontFamily << fontSize;
    {
        QFontDatabase database;
        Q_FOREACH ( const QString &family, database.families() ) {
            if (family == fontFamily) {
                qDebug() << "... found" << fontFamily << "available styles:";
                Q_FOREACH ( const QString &style, database.styles(family) ) {
                    qDebug() << family << style;
                }
            }
        }
        QFont font(fontFamily, fontSize);
        if ( !font.exactMatch() ) {
            QFontInfo fi(font);
            qDebug() << "Not an exact match, got: " << fi.family() << fi.pointSize();
        }
        QApplication::setFont(font);
#ifdef Q_OS_DARWIN
        // https://bugreports.qt.io/browse/QTBUG-32789
        QFont::insertSubstitution(QString::fromUtf8(".Lucida Grande UI"), fontFamily /*"Lucida Grande"*/);
        // https://bugreports.qt.io/browse/QTBUG-40833
        QFont::insertSubstitution(QString::fromUtf8(".Helvetica Neue DeskInterface"), fontFamily /*"Helvetica Neue"*/);
        // there are lots of remaining bugs on Yosemite in 4.8.6, to be fixed in 4.8.7&
#endif
    }
    _imp->_fontFamily = fontFamily;
    _imp->_fontSize = fontSize;

    /*Display a splashscreen while we wait for the engine to load*/
    QString filename = QString::fromUtf8(NATRON_IMAGES_PATH "splashscreen.png");

    _imp->_splashScreen = new SplashScreen(filename);
    _imp->_splashScreen->setAttribute(Qt::WA_DeleteOnClose, 0);

    {
#ifdef DEBUG
        boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
        QCoreApplication::processEvents();
    }
    QPixmap appIcPixmap;
    appPTR->getIcon(NATRON_PIXMAP_APP_ICON, &appIcPixmap);
    QIcon appIc(appIcPixmap);
    qApp->setWindowIcon(appIc);

    QFontDatabase db;
    QStringList families = db.families(QFontDatabase::Latin); // We need a Latin font for the UI
    std::vector<std::string> systemFonts( families.size() );
    for (int i = 0; i < families.size(); ++i) {
        systemFonts[i] = families[i].toStdString();
    }
    getCurrentSettings()->populateSystemFonts(settings, systemFonts);

    _imp->createColorPickerCursor();
    _imp->createLinkToCursor();
    _imp->createLinkMultCursor();

    ///Copy the args that will be used when fontconfig cache is updated
    _imp->startupArgs = args;

    _imp->fontconfigUpdateWatcher.reset(new QFutureWatcher<void>);
    QObject::connect( _imp->fontconfigUpdateWatcher.get(), SIGNAL(finished()), this, SLOT(onFontconfigCacheUpdateFinished()) );
    setLoadingStatus( tr("Updating fontconfig cache...") );

    QObject::connect( &_imp->updateSplashscreenTimer, SIGNAL(timeout()), this, SLOT(onFontconfigTimerTriggered()) );
    _imp->updateSplashscreenTimer.start(1000);

    _imp->fontconfigUpdateWatcher->setFuture( QtConcurrent::run(&GuiApplicationManagerPrivate::updateFontConfigCache, _imp.get()) );

    Gui::loadStyleSheet();

    // Init documentation manager
    _imp->documentation.reset(new DocumentationManager);
    _imp->documentation->startServer();

    _imp->stallMonitor = StallMonitor::createFromEnvironment();
    // Never stopped: render threads may still hold it at exit, and each line is flushed as written.
    RotoLatencyProbe::startFromEnvironment();
    OverlayDrawProbe::startFromEnvironment();
    NodeCreationStageLog::startFromEnvironment();
    NodeCreationTrace::startFromEnvironment();

    Optics::LensKnobs::setBrowseHandler([](const KnobStringPtr& lens, const Optics::LensPreviewContext& context) { LensBrowser::open(lens, context); });
    LensBrowser::addPreviewProvider(tr("Bokeh"), lensBokehPreview);
    USDShaderTweak::setPickHandler([](const NodePtr& node) { ShaderTweakPicker::open(node); });
    USDEditMaterial::setLoadHandler([](const NodePtr& node, bool reset) { MaterialLoader::start(node, reset); });

    return exec();
} // GuiApplicationManager::initGui

void
GuiApplicationManager::onFontconfigCacheUpdateFinished()
{
    _imp->updateSplashscreenTimer.stop();

    ///Ignore return value here, the user will have an error dialog if loading failed anyway.
    bool ret = loadInternalAfterInitGui(_imp->startupArgs);
    Q_UNUSED(ret);
}

void
GuiApplicationManager::onFontconfigTimerTriggered()
{
    _imp->fontconfigMessageDots = (_imp->fontconfigMessageDots + 1) % 4;

    QString message = tr("Updating fontconfig cache");
    for (int i = 0; i < _imp->fontconfigMessageDots; ++i) {
        message.append( QLatin1Char('.') );
    }
    setLoadingStatus(message);
}

// A menu of every photo tool in one place. Its entries are aliases: each plug-in also stays in
// its own grouping.
#define kNodesMenuGroupStills "Stills"
// Set on the Stills menu so the tab menu, which lists every node once, skips the aliases.
#define kNodesMenuPropAlias "natronMenuAlias"

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kStillsMenuPluginIDs[] = {
    PLUGINID_NATRON_COLORBALANCERGB,
    PLUGINID_NATRON_COLOREQUALIZER,
    PLUGINID_NATRON_TONEEQUALIZER,
    PLUGINID_NATRON_AUTOSTRAIGHTEN,
    PLUGINID_NATRON_LENSCORRECT,
    PLUGINID_NATRON_NEURALUPSCALE,
    PLUGINID_NATRON_STILLSCROP,
    PLUGINID_NATRON_STILLSORIENT,
    PLUGINID_NATRON_RENDEROUTPUT,
};

/**
 * @brief The grouping, without the plug-in ID, under which the plug-in is also listed, and in
 * iconPaths one icon per element of it. Empty when the plug-in has no alias.
 **/
QStringList
pluginMenuAliasGrouping(const Plugin* plugin,
                        QStringList* iconPaths)
{
    QStringList alias;

    iconPaths->clear();
    const QString pluginID = plugin->getPluginID();
    for (const char* id : kStillsMenuPluginIDs) {
        if (pluginID == QString::fromUtf8(id)) {
            alias.push_back(QString::fromUtf8(kNodesMenuGroupStills));
            iconPaths->push_back(QString::fromUtf8(NATRON_ICONS_PATH "lucide/camera.svg"));

            return alias;
        }
    }

    return alias;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
GuiApplicationManager::onPluginLoaded(Plugin* plugin)
{
    QString shortcutGrouping = QString::fromUtf8(kShortcutGroupNodes);
    const QStringList & groups = plugin->getGrouping();
    const QString & pluginID = plugin->getPluginID();
    const QString pluginLabel = plugin->getLabelWithoutSuffix();
    const QString & pluginIconPath = plugin->getIconFilePath();
    const QStringList & groupIconPath = plugin->getGroupIconFilePath();
    QStringList groupingWithID = groups;

    groupingWithID.push_back(pluginID);
    PluginGroupNodePtr child = findPluginToolButtonOrCreate( groupingWithID,
                                                                             pluginLabel,
                                                                             groupIconPath,
                                                                             pluginIconPath,
                                                                             plugin->getMajorVersion(),
                                                                             plugin->getMinorVersion(),
                                                                             plugin->getIsUserCreatable() );
    QStringList aliasIconPaths;
    QStringList aliasWithID = pluginMenuAliasGrouping(plugin, &aliasIconPaths);
    if (!aliasWithID.isEmpty()) {
        aliasWithID.push_back(pluginID);
        findPluginToolButtonOrCreate(aliasWithID, pluginLabel, aliasIconPaths, pluginIconPath,
                                     plugin->getMajorVersion(), plugin->getMinorVersion(), plugin->getIsUserCreatable());
    }
    for (int i = 0; i < groups.size(); ++i) {
        shortcutGrouping.push_back( QLatin1Char('/') );
        shortcutGrouping.push_back(groups[i]);
    }

    Qt::Key symbol = (Qt::Key)0;
    bool hasShortcut = true;

    /*These are the plug-ins which have a default shortcut. Other plug-ins can have a user-assigned shortcut.*/
    if (pluginID == QString::fromUtf8(PLUGINID_NATRON_TRANSFORM)) {
        symbol = Qt::Key_T;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_ROTO)) {
        symbol = Qt::Key_O;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_ROTOPAINT)) {
        symbol = Qt::Key_P;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE)) {
        symbol = Qt::Key_M;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_GRADE)) {
        symbol = Qt::Key_G;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_COLORCORRECT)) {
        symbol = Qt::Key_C;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_BLUR)) {
        symbol = Qt::Key_B;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_DOT)) {
        symbol = Qt::Key_Period;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_READ)) {
        symbol = Qt::Key_R;
    } else if (pluginID == QString::fromUtf8(PLUGINID_NATRON_WRITE)) {
        symbol = Qt::Key_W;
    } else {
        hasShortcut = false;
    }
    plugin->setHasShortcut(hasShortcut);

    if ( hasShortcut && plugin->getIsUserCreatable() ) {
        // Shift+M and Shift+B are the Large and Small label tools, so Merge and Blur must not ignore Shift.
        const bool shiftIsLabel = (symbol == Qt::Key_M) || (symbol == Qt::Key_B);
        _imp->addKeybind(shortcutGrouping.toStdString(), pluginID.toStdString(), pluginLabel.toStdString(), Qt::NoModifier, symbol,
                         /*modifiersMask=*/shiftIsLabel ? Qt::KeyboardModifiers(Qt::NoModifier) : Qt::KeyboardModifiers(Qt::ShiftModifier));
    }

    const std::list<PluginActionShortcut>& shortcuts =  plugin->getShortcuts();
    std::string pluginShortcutGroup =  plugin->getPluginShortcutGroup().toStdString();
    for (std::list<PluginActionShortcut>::const_iterator it = shortcuts.begin(); it != shortcuts.end(); ++it) {
        _imp->addKeybind( pluginShortcutGroup, it->actionID, it->actionLabel, QtEnumConvert::toQtModifiers(it->modifiers), QtEnumConvert::toQtKey(it->key) );
    }
} // GuiApplicationManager::onPluginLoaded

void
GuiApplicationManager::ignorePlugin(Plugin* plugin)
{
    const QStringList& groups = plugin->getGrouping();
    QStringList groupingWithID = groups;
    groupingWithID.push_back(plugin->getPluginID());
    _imp->removePluginToolButton(groupingWithID);
    QStringList aliasIconPaths;
    QStringList aliasWithID = pluginMenuAliasGrouping(plugin, &aliasIconPaths);
    if (!aliasWithID.isEmpty()) {
        aliasWithID.push_back(plugin->getPluginID());
        _imp->removePluginToolButton(aliasWithID);
    }

    QString shortcutGrouping = QString::fromUtf8(kShortcutGroupNodes);
    for (int i = 0; i < groups.size(); ++i) {
        shortcutGrouping.push_back(QLatin1Char('/'));
        shortcutGrouping.push_back(groups[i]);
    }
    _imp->removeKeybind(shortcutGrouping, plugin->getPluginID());

    if (_imp->nodesMenu) {
        rebuildNodesMenu();
    }
}

QString
pluginSubmenuIconPath(const QString& grouping)
{
    static const struct
    {
        const char* grouping;
        const char* iconPath;
    } kSubmenuIcons[] = {
        { PLUGIN_GROUP_USD_PRIMS, NATRON_ICONS_PATH "lucide/shapes.svg" },
        { PLUGIN_GROUP_USD_LIGHTS, NATRON_ICONS_PATH "lucide/sun.svg" },
        { PLUGIN_GROUP_USD_CAMERAS, NATRON_ICONS_PATH "lucide/camera.svg" },
        { PLUGIN_GROUP_USD_MATERIALS, NATRON_ICONS_PATH "lucide/palette.svg" },
        { PLUGIN_GROUP_USD_COMPOSITION, NATRON_ICONS_PATH "lucide/layers.svg" },
        { PLUGIN_GROUP_USD_EDIT, NATRON_ICONS_PATH "lucide/pencil.svg" },
        { PLUGIN_GROUP_USD_RENDER, NATRON_ICONS_PATH "lucide/circle-play.svg" },
        { PLUGIN_GROUP_USD_IO, NATRON_ICONS_PATH "lucide/hard-drive.svg" },
        { PLUGIN_GROUP_GEOMETRY_CREATE, NATRON_ICONS_PATH "lucide/plus.svg" },
        { PLUGIN_GROUP_GEOMETRY_MODIFY, NATRON_ICONS_PATH "lucide/wrench.svg" },
        { PLUGIN_GROUP_GEOMETRY_COMBINE, NATRON_ICONS_PATH "lucide/blend.svg" },
        { PLUGIN_GROUP_GEOMETRY_SCRIPT, NATRON_ICONS_PATH "lucide/file-code.svg" },
        { PLUGIN_GROUP_GEOMETRY_IO, NATRON_ICONS_PATH "lucide/hard-drive.svg" },
        { PLUGIN_GROUP_GEOMETRY_USD, NATRON_ICONS_PATH "natron/usd.svg" },
        { PLUGIN_GROUP_DEEP_COLOR, NATRON_ICONS_PATH "natron/deep-group-color.svg" },
        { PLUGIN_GROUP_DEEP_MATTE, NATRON_ICONS_PATH "natron/deep-group-matte.svg" },
        { PLUGIN_GROUP_DEEP_MERGE, NATRON_ICONS_PATH "natron/deep-group-merge.svg" },
        { PLUGIN_GROUP_DEEP_FILTER, NATRON_ICONS_PATH "natron/deep-group-filter.svg" },
        { PLUGIN_GROUP_DEEP_TRANSFORM, NATRON_ICONS_PATH "natron/deep-group-transform.svg" },
        { PLUGIN_GROUP_DEEP_CHANNEL, NATRON_ICONS_PATH "natron/deep-group-channel.svg" },
        { PLUGIN_GROUP_DEEP_UTILITY, NATRON_ICONS_PATH "natron/deep-group-utility.svg" },
        { PLUGIN_GROUP_PARTICLES "/Forces", NATRON_ICONS_PATH "natron/particle-force.svg" },
    };

    for (const auto& entry : kSubmenuIcons) {
        if (grouping == QLatin1String(entry.grouping)) {
            return QString::fromUtf8(entry.iconPath);
        }
    }

    return QString();
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

#define PLUGIN_GROUP_DEFAULT_ICON_PATH NATRON_ICONS_PATH "lucide/puzzle.svg"

// Group ordering is set at every place in the code where GROUP_ORDER appears in the comments
const char* const namedGroupsOrdered[] = {
    PLUGIN_GROUP_IMAGE,
    PLUGIN_GROUP_RAW,
    kNodesMenuGroupStills,
    PLUGIN_GROUP_PAINT,
    PLUGIN_GROUP_TIME,
    PLUGIN_GROUP_CHANNEL,
    PLUGIN_GROUP_COLOR,
    PLUGIN_GROUP_FILTER,
    PLUGIN_GROUP_KEYER,
    PLUGIN_GROUP_MERGE,
    PLUGIN_GROUP_TRANSFORM,
    PLUGIN_GROUP_3D,
    PLUGIN_GROUP_USD,
    PLUGIN_GROUP_GEOMETRY_ROOT,
    PLUGIN_GROUP_VDB,
    PLUGIN_GROUP_PYRO,
    PLUGIN_GROUP_PARTICLES,
    PLUGIN_GROUP_DEEP,
    PLUGIN_GROUP_METADATA,
    PLUGIN_GROUP_LOOP,
    PLUGIN_GROUP_RFV,
    PLUGIN_GROUP_MULTIVIEW,
    PLUGIN_GROUP_TOOLSETS,
    PLUGIN_GROUP_OTHER,
    PLUGIN_GROUP_DEFAULT
};
const int namedGroupsCount = sizeof(namedGroupsOrdered) / sizeof(namedGroupsOrdered[0]);

void
getIconForGrouping(QIcon* icon,
                   int size,
                   const QString& grouping)
{
    PixmapEnum e = NATRON_PIXMAP_OTHER_PLUGINS;

    // Group ordering is set at every place in the code where GROUP_ORDER appears in the comments
    if (grouping == QString::fromUtf8(PLUGIN_GROUP_IMAGE)) {
        e = NATRON_PIXMAP_IO_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_RAW)) {
        e = NATRON_PIXMAP_RAW_GROUP;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_LOOP)) {
        e = NATRON_PIXMAP_LOOP_GROUP;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_PAINT)) {
        e = NATRON_PIXMAP_PAINT_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_TIME)) {
        e = NATRON_PIXMAP_TIME_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_CHANNEL)) {
        e = NATRON_PIXMAP_CHANNEL_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_COLOR)) {
        e = NATRON_PIXMAP_COLOR_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_FILTER)) {
        e = NATRON_PIXMAP_FILTER_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_KEYER)) {
        e = NATRON_PIXMAP_KEYER_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_MERGE)) {
        e = NATRON_PIXMAP_MERGE_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_TRANSFORM)) {
        e = NATRON_PIXMAP_TRANSFORM_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_3D) || grouping == QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_ROOT)) {
        e = NATRON_PIXMAP_3D_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_VDB)) {
        e = NATRON_PIXMAP_VDB_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_PYRO)) {
        e = NATRON_PIXMAP_PYRO_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_PARTICLES)) {
        e = NATRON_PIXMAP_PARTICLES_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_USD)) {
        e = NATRON_PIXMAP_USD_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_DEEP)) {
        e = NATRON_PIXMAP_DEEP_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_METADATA)) {
        e = NATRON_PIXMAP_METADATA_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_LOOP)) {
        e = NATRON_PIXMAP_LOOP_GROUP;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_RFV)) {
        e = NATRON_PIXMAP_RFV_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_MULTIVIEW)) {
        e = NATRON_PIXMAP_MULTIVIEW_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_TOOLSETS)) {
        e = NATRON_PIXMAP_TOOLSETS_GROUPING;
    } else if (grouping == QString::fromUtf8(PLUGIN_GROUP_OTHER)) {
        e = NATRON_PIXMAP_MISC_GROUPING;
    }
    appPTR->getIcon(e, size, icon);
}

QString
submenuIconPath(const PluginGroupNode& node)
{
    if (!node.hasParent() || node.getChildren().empty()) {
        return QString();
    }

    QString path = node.getLabel();
    for (PluginGroupNodePtr parent = node.getParent(); parent; parent = parent->hasParent() ? parent->getParent() : PluginGroupNodePtr()) {
        path = parent->getLabel() + QLatin1Char('/') + path;
    }

    return pluginSubmenuIconPath(path);
}

QPixmap
fitPixmapCentred(const QPixmap& src, int size)
{
    if (src.isNull()) {
        return src;
    }
    const qreal ratio = src.devicePixelRatio();
    const int physical = qRound(size * ratio);
    if (src.width() == physical && src.height() == physical) {
        return src;
    }
    const QPixmap scaled = src.scaled(physical, physical, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap canvas(physical, physical);
    canvas.fill(Qt::transparent);
    canvas.setDevicePixelRatio(ratio);
    QPainter painter(&canvas);
    painter.drawPixmap(QPointF((physical - scaled.width()) / 2.0 / ratio, (physical - scaled.height()) / 2.0 / ratio), scaled);
    painter.end();
    return canvas;
}

void
makePluginGroupIcons(const PluginGroupNode& node,
                     QIcon* menuIcon,
                     QIcon* toolButtonIcon)
{
    const QString iconPath = node.getIconPath().isEmpty() ? submenuIconPath(node) : node.getIconPath();

    if (!iconPath.isEmpty() && QFile::exists(iconPath)) {
        int menuSize = TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE);
        int toolButtonSize = !node.hasParent() ? TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE) : TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE);
        if (ThemedIcon::isSvgPath(iconPath)) {
            // A built-in plugin (e.g. RotoPaint) pointed at a vendored glyph gets the
            // same themed Normal/On/Disabled states as the toolbox grouping icons.
            // An OFX plugin's own icon is always a PNG, so it never reaches this branch.
            *menuIcon = ThemedIcon::icon(iconPath, menuSize);
            *toolButtonIcon = ThemedIcon::icon(iconPath, toolButtonSize);
        } else if (!node.hasParent() && !node.getChildren().empty()) {
            // A plugin bundle's own top-level grouping (e.g. openfx-arena's "Extra") brings a
            // colour PNG into the otherwise monochrome toolbox. Its silhouette is kept and drawn
            // in the theme colour; plugins' own icons, which may be colour-coded, keep theirs.
            *menuIcon = ThemedIcon::tintedIcon(iconPath, menuSize);
            *toolButtonIcon = ThemedIcon::tintedIcon(iconPath, toolButtonSize);
        } else {
            const QPixmap pix(iconPath);
            const QPixmap menuPix = fitPixmapCentred(pix, menuSize);
            const QPixmap toolbuttonPix = fitPixmapCentred(pix, toolButtonSize);
            menuIcon->addPixmap(menuPix);
            toolButtonIcon->addPixmap(toolbuttonPix);
        }
    } else if (!node.hasParent()) {
        getIconForGrouping(toolButtonIcon, TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE), node.getLabel());
        getIconForGrouping(menuIcon, TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE), node.getLabel());
    }
}

// QMenu treats a single '&' as a mnemonic marker.
QString
escapedMenuText(const QString& text)
{
    QString ret = text;

    ret.replace(QString::fromUtf8("&"), QString::fromUtf8("&&"));

    return ret;
}

bool
isPluginOwned(const QAction* action)
{
    return action->property(kNodesMenuPropPluginOwned).toBool();
}

const Plugin*
findPlugin(const QString& pluginID,
           int major)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    PluginsMap::const_iterator found = plugins.find(pluginID.toStdString());

    if (found == plugins.end()) {
        return 0;
    }
    for (PluginVersionsOrdered::const_reverse_iterator it = found->second.rbegin(); it != found->second.rend(); ++it) {
        if ((*it)->getMajorVersion() == major) {
            return *it;
        }
    }

    return 0;
}

const Plugin*
findHighestPlugin(const QString& pluginID)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    PluginsMap::const_iterator found = plugins.find(pluginID.toStdString());

    if ((found == plugins.end()) || found->second.empty()) {
        return 0;
    }

    return *found->second.rbegin();
}

int
highestOfferedMajor(const QString& pluginID)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    PluginsMap::const_iterator found = plugins.find(pluginID.toStdString());
    int highest = std::numeric_limits<int>::min();

    if (found == plugins.end()) {
        return highest;
    }
    for (PluginVersionsOrdered::const_iterator it = found->second.begin(); it != found->second.end(); ++it) {
        // Activation is left out so that disabling the newest major does not rename an older one.
        if (!(*it)->getIsForInternalUseOnly() && !(*it)->getIsDeprecated()) {
            highest = std::max(highest, (*it)->getMajorVersion());
        }
    }

    return highest;
}

QString
categoryColorName(const Plugin& plugin)
{
    float r, g, b;

    appPTR->getCurrentSettings()->getNodeCategoryColor(Node::categoryForPlugin(plugin), &r, &g, &b);

    return QColor::fromRgbF(std::clamp(r, 0.f, 1.f),
                            std::clamp(g, 0.f, 1.f),
                            std::clamp(b, 0.f, 1.f))
        .name();
}

QString
shortcutText(const Plugin& plugin)
{
    QString shortcutGroup = QString::fromUtf8(kShortcutGroupNodes);
    const QStringList& grouping = plugin.getGrouping();

    for (int i = 0; i < grouping.size(); ++i) {
        shortcutGroup += QLatin1Char('/') + grouping[i];
    }
    std::list<QKeySequence> sequences = getKeybind(shortcutGroup, plugin.getPluginID());

    return sequences.empty() ? QString() : sequences.front().toString(QKeySequence::NativeText);
}

// As kNodesMenuPropSearchAliases holds them.
QString
searchAliasesText(const Plugin& plugin)
{
    QStringList aliases;

    for (const std::string& alias : plugin.getSearchAliases()) {
        aliases.push_back(QString::fromStdString(alias));
    }

    return aliases.join(QLatin1Char(','));
}

void
refreshPluginActionProperties(QAction* action,
                              const Plugin* plugin)
{
    action->setProperty(kNodesMenuPropCategoryColor, plugin ? categoryColorName(*plugin) : QString());
    action->setProperty(kNodesMenuPropShortcut, plugin ? shortcutText(*plugin) : QString());
}

// A pair listed outside its begin node's menu has no begin action beside it to take the icon from.
QIcon
pluginMenuIcon(const Plugin* plugin)
{
    const QString iconPath = plugin ? plugin->getIconFilePath() : QString();

    if (iconPath.isEmpty() || !QFile::exists(iconPath)) {
        return QIcon();
    }
    const int menuSize = TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE);
    if (ThemedIcon::isSvgPath(iconPath)) {
        return ThemedIcon::icon(iconPath, menuSize);
    }
    QPixmap pix(iconPath);
    if (!pix.isNull() && (std::max(pix.width(), pix.height()) != menuSize)) {
        pix = pix.scaled(menuSize, menuSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QIcon icon;
    icon.addPixmap(pix);

    return icon;
}

// A pair takes its begin node's colour. The begin's shortcut creates the begin alone, so the pair shows none.
void
refreshLoopPairActionProperties(QAction* action,
                                const Plugin* begin)
{
    action->setProperty(kNodesMenuPropCategoryColor, begin ? categoryColorName(*begin) : QString());
    action->setProperty(kNodesMenuPropShortcut, QString());
}

void
refreshPluginActionsProperties(QMenu* menu,
                               const QString& pluginID)
{
    QList<QAction*> actions = menu->actions();

    for (int i = 0; i < actions.size(); ++i) {
        if (!isPluginOwned(actions[i])) {
            continue;
        }
        if (actions[i]->menu()) {
            refreshPluginActionsProperties(actions[i]->menu(), pluginID);
            continue;
        }
        const LoopPairKind* pair = findLoopPairKind(actions[i]->property(kNodesMenuPropLoopPair).toString().toStdString());
        if (pair) {
            const QString beginID = QString::fromUtf8(pair->beginPluginID);
            if (pluginID.isEmpty() || (beginID == pluginID)) {
                refreshLoopPairActionProperties(actions[i], findHighestPlugin(beginID));
            }
            continue;
        }
        const QString id = actions[i]->property(kNodesMenuPropPluginID).toString();
        if (pluginID.isEmpty() || (id == pluginID)) {
            refreshPluginActionProperties(actions[i], findPlugin(id, actions[i]->property(kNodesMenuPropPluginMajor).toInt()));
        }
    }
}

GuiAppInstancePtr
activeWindowApp()
{
    QWidget* active = QApplication::activeWindow();

    if (!active) {
        return GuiAppInstancePtr();
    }
    const AppInstanceVec& instances = appPTR->getAppInstances();
    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstancePtr app = std::dynamic_pointer_cast<GuiAppInstance>(*it);
        Gui* gui = app ? app->getGui() : 0;
        if (!gui) {
            continue;
        }
        // A floating pane is a window of its own, parented to its Gui.
        for (QWidget* w = active; w; w = w->parentWidget()) {
            if (w == gui) {
                return app;
            }
        }
    }

    return GuiAppInstancePtr();
}

bool
hasPluginGroupNode(const std::list<PluginGroupNodePtr>& level,
                   const QStringList& path,
                   int depth,
                   int major)
{
    for (std::list<PluginGroupNodePtr>::const_iterator it = level.begin(); it != level.end(); ++it) {
        if ((*it)->getID() != path[depth]) {
            continue;
        }
        if (depth + 1 < path.size()) {
            if (hasPluginGroupNode((*it)->getChildren(), path, depth + 1, major)) {
                return true;
            }
        } else if ((*it)->getMajorVersion() == major) {
            return true;
        }
    }

    return false;
}

QMenu*
findPluginOwnedSubmenu(QMenu* parent,
                       const QString& grouping)
{
    QList<QAction*> actions = parent->actions();

    for (int i = 0; i < actions.size(); ++i) {
        if (actions[i]->menu() && isPluginOwned(actions[i]) && (actions[i]->property(kNodesMenuPropGrouping).toString() == grouping)) {
            return actions[i]->menu();
        }
    }

    return 0;
}

// Deletion is deferred because a rebuild can be requested from a slot of an action that is
// still being triggered.
void
removePluginOwnedLeaves(QMenu* menu)
{
    QList<QAction*> actions = menu->actions();

    for (int i = 0; i < actions.size(); ++i) {
        if (!isPluginOwned(actions[i])) {
            continue;
        }
        if (actions[i]->menu()) {
            removePluginOwnedLeaves(actions[i]->menu());
        } else {
            menu->removeAction(actions[i]);
            actions[i]->deleteLater();
        }
    }
}

void
removeEmptyPluginOwnedSubmenus(QMenu* menu)
{
    QList<QAction*> actions = menu->actions();

    for (int i = 0; i < actions.size(); ++i) {
        QMenu* submenu = actions[i]->menu();
        if (!submenu || !isPluginOwned(actions[i])) {
            continue;
        }
        removeEmptyPluginOwnedSubmenus(submenu);
        if (submenu->actions().isEmpty()) {
            menu->removeAction(actions[i]);
            submenu->deleteLater();
        }
    }
}

int
topLevelRank(const QAction* action,
             const QStringList& treeOrder)
{
    const QString grouping = action->property(kNodesMenuPropGrouping).toString();

    for (int i = 0; i < namedGroupsCount; ++i) {
        if (grouping == QString::fromUtf8(namedGroupsOrdered[i])) {
            return i;
        }
    }
    int index = treeOrder.indexOf(grouping);

    return namedGroupsCount + (index < 0 ? treeOrder.size() : index);
}

// Plug-in-owned actions come first, in the given order, and every other action keeps its
// relative order after them.
template <typename LessThan>
void
orderPluginOwnedActions(QMenu* menu,
                        LessThan lessThan)
{
    QList<QAction*> actions = menu->actions();
    QList<QAction*> owned, others;

    for (int i = 0; i < actions.size(); ++i) {
        (isPluginOwned(actions[i]) ? owned : others).push_back(actions[i]);
    }
    std::stable_sort(owned.begin(), owned.end(), lessThan);
    QList<QAction*> ordered = owned + others;
    if (ordered == actions) {
        return;
    }
    for (int i = 0; i < actions.size(); ++i) {
        menu->removeAction(actions[i]);
    }
    menu->addActions(ordered);
}

bool
actionTextLessThan(const QAction* lhs,
                   const QAction* rhs)
{
    return lhs->text() < rhs->text();
}

// The USD and Geometry submenus follow the order of the nodes' workflow rather than the alphabet.
const QStringList&
workflowSubmenuOrder(const QString& topLevelGrouping)
{
    static const QStringList usd = {
        QStringLiteral("Prims"), QStringLiteral("Lights"), QStringLiteral("Cameras"), QStringLiteral("Materials"),
        QStringLiteral("Composition"), QStringLiteral("Edit"), QStringLiteral("Render"), QStringLiteral("IO")
    };
    static const QStringList geometry = {
        QStringLiteral("Create"), QStringLiteral("Modify"), QStringLiteral("Combine"), QStringLiteral("Script"),
        QStringLiteral("IO"), QStringLiteral("USD")
    };
    static const QStringList none;

    if (topLevelGrouping == QString::fromUtf8(PLUGIN_GROUP_USD)) {
        return usd;
    }
    if (topLevelGrouping == QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_ROOT)) {
        return geometry;
    }

    return none;
}

int
workflowSubmenuRank(const QStringList& order,
                    const QAction* action)
{
    const int index = order.indexOf(action->property(kNodesMenuPropGrouping).toString());

    return index < 0 ? order.size() : index;
}

// The particle menu follows the order a particle solver is built in rather than the alphabet. Each
// entry names one of a plug-in ID, a loop pair or a submenu grouping; unlisted actions follow, by text.
struct ParticleMenuEntry {
    const char* pluginID;
    const char* loopPair;
    const char* submenu;
};

const ParticleMenuEntry particleMenuOrdered[] = {
    { nullptr, "ParticleSolver", nullptr },
    { PLUGINID_NATRON_PARTICLEEMIT, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLEEMITIMAGE, nullptr, nullptr },
    { nullptr, nullptr, "Forces" },
    { PLUGINID_NATRON_PARTICLEINTERACT, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLECOLLIDE, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLEKILL, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLEKERNEL, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLEKERNELGRAPH, nullptr, nullptr },
    { PLUGINID_NATRON_PARTICLERENDER, nullptr, nullptr },
};
const int particleMenuCount = sizeof(particleMenuOrdered) / sizeof(particleMenuOrdered[0]);

bool
particleMenuEntryMatches(const char* expected,
                         const QString& actual)
{
    return expected && !actual.isEmpty() && (actual == QString::fromUtf8(expected));
}

int
particleMenuRank(const QAction* action)
{
    const bool isSubmenu = action->menu() != nullptr;
    const QString pluginID = isSubmenu ? QString() : action->property(kNodesMenuPropPluginID).toString();
    const QString loopPair = isSubmenu ? QString() : action->property(kNodesMenuPropLoopPair).toString();
    const QString submenu = isSubmenu ? action->property(kNodesMenuPropGrouping).toString() : QString();

    for (int i = 0; i < particleMenuCount; ++i) {
        const ParticleMenuEntry& entry = particleMenuOrdered[i];
        const bool matches = particleMenuEntryMatches(entry.pluginID, pluginID) || particleMenuEntryMatches(entry.loopPair, loopPair) || particleMenuEntryMatches(entry.submenu, submenu);
        if (matches) {
            return i;
        }
    }

    return particleMenuCount;
}

bool
particleMenuLessThan(const QAction* lhs,
                     const QAction* rhs)
{
    const int lhsRank = particleMenuRank(lhs);
    const int rhsRank = particleMenuRank(rhs);

    return lhsRank != rhsRank ? lhsRank < rhsRank : actionTextLessThan(lhs, rhs);
}

void
sortPluginOwnedSubmenus(QMenu* menu,
                        const QString& parentPath = QString())
{
    QList<QAction*> actions = menu->actions();

    for (int i = 0; i < actions.size(); ++i) {
        if (actions[i]->menu() && isPluginOwned(actions[i])) {
            const QString grouping = actions[i]->property(kNodesMenuPropGrouping).toString();
            const QString path = parentPath.isEmpty() ? grouping : parentPath + QLatin1Char('/') + grouping;
            const QStringList& order = workflowSubmenuOrder(grouping);
            if (path == QString::fromUtf8(PLUGIN_GROUP_PARTICLES)) {
                orderPluginOwnedActions(actions[i]->menu(), particleMenuLessThan);
            } else if (!order.isEmpty()) {
                orderPluginOwnedActions(actions[i]->menu(), [&order](const QAction* lhs, const QAction* rhs) {
                    const int lhsRank = workflowSubmenuRank(order, lhs);
                    const int rhsRank = workflowSubmenuRank(order, rhs);

                    return lhsRank != rhsRank ? lhsRank < rhsRank : actionTextLessThan(lhs, rhs);
                });
            } else {
                orderPluginOwnedActions(actions[i]->menu(), actionTextLessThan);
            }
            sortPluginOwnedSubmenus(actions[i]->menu(), path);
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

QMenu*
GuiApplicationManager::getNodesMenu() const
{
    return _imp->nodesMenu;
}

QMenu*
GuiApplicationManager::getNetworkNodesMenu()
{
    if (_imp->networkNodesMenu || !qobject_cast<QApplication*>(QCoreApplication::instance())) {
        return _imp->networkNodesMenu;
    }
    QMenu* root = new Menu(NULL);
    root->setObjectName(QString::fromUtf8(kNetworkNodesMenuObjectName));
    _imp->networkNodesMenu = root;

    for (const std::pair<std::string, std::vector<std::string>>& entry : NetworkBuilder::networkMenuPlugins()) {
        const QString pluginID = QString::fromStdString(entry.first);
        // A loop's begin and end are listed once, as the pair, which creates them together.
        const LoopPairKind* pair = nullptr;
        for (const LoopPairKind& kind : loopPairKinds()) {
            if (kind.endPort && ((entry.first == kind.beginPluginID) || (entry.first == kind.endPluginID))) {
                pair = &kind;
            }
        }
        if (pair && (entry.first != pair->beginPluginID)) {
            continue;
        }
        const PluginsMap& plugins = getPluginsList();
        const PluginsMap::const_iterator found = plugins.find(entry.first);
        if ((found == plugins.end()) || found->second.empty()) {
            continue;
        }
        const Plugin* plugin = *found->second.rbegin();
        QMenu* menu = root;
        for (const QString& grouping : plugin->getGrouping()) {
            QMenu* submenu = findPluginOwnedSubmenu(menu, grouping);
            if (!submenu) {
                submenu = menu->addMenu(escapedMenuText(grouping));
                submenu->menuAction()->setProperty(kNodesMenuPropPluginOwned, true);
                submenu->menuAction()->setProperty(kNodesMenuPropGrouping, grouping);
            }
            menu = submenu;
        }
        QStringList targets;
        for (const std::string& target : entry.second) {
            targets.push_back(QString::fromStdString(target));
        }
        QString label = plugin->getLabelWithoutSuffix();
        const QString beginSuffix = QString::fromUtf8(" Begin");
        if (pair && label.endsWith(beginSuffix)) {
            label.chop(beginSuffix.size());
        }
        QAction* action = new QAction(menu);
        action->setText(escapedMenuText(label));
        action->setIcon(pluginMenuIcon(plugin));
        action->setProperty(kNodesMenuPropPluginOwned, true);
        action->setProperty(kNodesMenuPropPluginID, pluginID);
        action->setProperty(kNodesMenuPropPluginMajor, plugin->getMajorVersion());
        action->setProperty(kNodesMenuPropInputKind, TabMenuBridge::dataKindKey(eDataKindNetwork));
        action->setProperty(kNodesMenuPropInputKinds, TabMenuBridge::dataKindKey(eDataKindNetwork));
        action->setProperty(kNodesMenuPropOutputKind, TabMenuBridge::dataKindKey(eDataKindNetwork));
        action->setProperty(kNodesMenuPropPrimPathKnob, QString());
        action->setProperty(kNodesMenuPropNetworkTargets, targets.join(QLatin1Char(',')));
        QStringList aliases;
        QString category;
        if (const NetworkNodeLayout* layout = NetworkNode::findLayout(entry.first)) {
            for (const std::string& alias : layout->searchAliases) {
                aliases.push_back(QString::fromStdString(alias));
            }
            category = QString::fromStdString(layout->category);
        } else {
            for (const std::string& alias : plugin->getSearchAliases()) {
                aliases.push_back(QString::fromStdString(alias));
            }
            if (!plugin->getGrouping().isEmpty()) {
                // A builder listed here has no network layout; its innermost grouping files it with
                // the network types sharing it.
                category = plugin->getGrouping().last();
            }
        }
        action->setProperty(kNodesMenuPropSearchAliases, aliases.join(QLatin1Char(',')));
        action->setProperty(kNodesMenuPropNetworkCategory, category);
        if (pair) {
            const QString name = QString::fromUtf8(pair->name);
            action->setProperty(kNodesMenuPropLoopPair, name);
            refreshLoopPairActionProperties(action, plugin);
            QObject::connect(action, &QAction::triggered, this, [this, name]() {
                _imp->createLoopPairFromNodesMenu(name);
            });
            menu->addAction(action);
            continue;
        }
        refreshPluginActionProperties(action, plugin);
        const int major = plugin->getMajorVersion();
        const int minor = plugin->getMinorVersion();
        // The types are for internal use only: AppInstance creates them only in a network builder
        // with one of their targets, wherever this menu is triggered from.
        QObject::connect(action, &QAction::triggered, this, [this, pluginID, major, minor]() {
            _imp->createNodeFromNodesMenu(pluginID, major, minor);
        });
        menu->addAction(action);
    }
    orderPluginOwnedActions(root, actionTextLessThan);
    sortPluginOwnedSubmenus(root);

    return root;
}

void
GuiApplicationManager::setNodesMenuTarget(Gui* gui,
                                          QMenu* popup)
{
    _imp->restoreHiddenNodes();
    _imp->nodesMenuTarget = popup ? gui : 0;
    _imp->nodesMenuPopup = popup;
    _imp->nodesMenuPopupShown = false;
    if (popup && gui && dynamic_cast<NetworkBuilder*>(gui->getLastSelectedNodeCollection().get())) {
        _imp->hideCompositingNodes(popup);
    }
    const quint64 generation = ++_imp->nodesMenuTargetGeneration;
    if (!popup) {
        return;
    }
    auto markShown = [this, generation]() {
        if (_imp->nodesMenuTargetGeneration == generation) {
            _imp->nodesMenuPopupShown = true;
        }
    };
    auto clear = [this, generation]() {
        if (_imp->nodesMenuTargetGeneration == generation) {
            _imp->clearNodesMenuTarget();
        }
    };
    // A QMenu hides before it emits the chosen action's triggered(), so the target is cleared only
    // once the event that hid the popup has been handled. A later popup's target is left alone.
    QObject::connect(popup, &QMenu::aboutToShow, this, markShown, Qt::SingleShotConnection);
    QObject::connect(popup, &QMenu::aboutToHide, this, [this, clear]() { QTimer::singleShot(0, this, clear); }, Qt::SingleShotConnection);
}

void
GuiApplicationManager::releaseNodesMenuTargetIfNotShown()
{
    if (!_imp->nodesMenuPopupShown) {
        _imp->clearNodesMenuTarget();
    }
}

bool
GuiApplicationManagerPrivate::hideCompositingNodes(QMenu* popup)
{
    bool anyStays = false;
    const QList<QAction*> actions = popup->actions();
    for (QAction* action : actions) {
        if (!action->property(kNodesMenuPropPluginOwned).toBool()) {
            continue;
        }
        bool stays;
        if (QMenu* submenu = action->menu()) {
            stays = hideCompositingNodes(submenu);
        } else {
            const QString pluginID = action->property(kNodesMenuPropPluginID).toString();
            stays = (pluginID == QString::fromUtf8(PLUGINID_NATRON_DOT)) || (pluginID == QString::fromUtf8(PLUGINID_NATRON_BACKDROP))
                || (pluginID == QString::fromUtf8(PLUGINID_NATRON_INPUT));
        }
        if (stays) {
            anyStays = true;
        } else if (action->isVisible()) {
            nodesMenuHidden.push_back(QPointer<QAction>(action));
            action->setVisible(false);
        }
    }

    return anyStays;
}

void
GuiApplicationManagerPrivate::restoreHiddenNodes()
{
    for (const QPointer<QAction>& action : nodesMenuHidden) {
        if (action) {
            action->setVisible(true);
        }
    }
    nodesMenuHidden.clear();
}

void
GuiApplicationManagerPrivate::clearNodesMenuTarget()
{
    restoreHiddenNodes();
    nodesMenuTarget.clear();
    nodesMenuPopup.clear();
    nodesMenuPopupShown = false;
}

void
GuiApplicationManager::refreshNodesMenuPluginProperties(const QString& pluginID)
{
    if (_imp->networkNodesMenu) {
        refreshPluginActionsProperties(_imp->networkNodesMenu, pluginID);
    }
    if (_imp->nodesMenu) {
        refreshPluginActionsProperties(_imp->nodesMenu, pluginID);
        // The shortcut and colour properties just set send the menu no change event.
        TabMenuBridge::invalidateItems();
    }
}

GuiApplicationManager::NodesMenuArgsDecorator
GuiApplicationManager::swapNodesMenuArgsDecorator(const NodesMenuArgsDecorator& decorator)
{
    NodesMenuArgsDecorator previous = _imp->nodesMenuArgsDecorator;
    _imp->nodesMenuArgsDecorator = decorator;

    return previous;
}

bool
GuiApplicationManagerPrivate::getNodesMenuCreationTarget(GuiAppInstancePtr* app,
                                                         NodeCollectionPtr* group)
{
    app->reset();
    group->reset();
    // A window with a node creation context set, such as the tab menu's, decides where the node goes.
    const AppInstanceVec& instances = _publicInterface->getAppInstances();
    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        if ((*it)->getNodeCreationContextCollection()) {
            *app = std::dynamic_pointer_cast<GuiAppInstance>(*it);
            break;
        }
    }
    if (*app) {
        *group = (*app)->getNodeCreationContextCollection();
    } else {
        // A popup destroyed while open never emits aboutToHide(), so its target is dropped with it.
        if (nodesMenuTarget && nodesMenuPopup) {
            *app = nodesMenuTarget->getApp();
        }
        if (!*app) {
            *app = activeWindowApp();
        }
        if (!*app) {
            *app = std::dynamic_pointer_cast<GuiAppInstance>(_publicInterface->getTopLevelInstance());
        }
        if (!*app || !(*app)->getGui()) {
            return false;
        }
        *group = (*app)->getGui()->getLastSelectedNodeCollection();
    }

    return *app && *group;
}

void
GuiApplicationManagerPrivate::makeNodesMenuCreateNodeArgs(CreateNodeArgs& args,
                                                          const NodeCollectionPtr& group) const
{
    args.setProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer, group);
    args.setProperty<bool>(kCreateNodeArgsPropDeferSettingsPanel, true);
    args.setProperty<bool>(kCreateNodeArgsPropNewFileReader, true);
    if (nodesMenuArgsDecorator) {
        nodesMenuArgsDecorator(args);
    }
}

void
GuiApplicationManagerPrivate::createNodeFromNodesMenu(const QString& pluginID,
                                                      int major,
                                                      int minor)
{
    GuiAppInstancePtr app;
    NodeCollectionPtr group;
    if (!getNodesMenuCreationTarget(&app, &group)) {
        return;
    }
    NodeCreationTrace::begin(app->getNodeCreationContextCollection() ? "the Tab menu" : "a nodes menu or the toolbar", pluginID);
    CreateNodeArgs args(pluginID.toStdString(), group);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, major, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, minor, 1);
    makeNodesMenuCreateNodeArgs(args, group);
    Gui* gui = app->getGui();
    UndoHistory* history = gui ? gui->getUndoHistory() : nullptr;
    if (history) {
        history->openStep(QObject::tr("Create Node"));
    }
    NodePtr node = app->createNode(args);
    if (node) {
        SceneSelectionActions::setGroupFromViewerSelection(gui, TabMenuBridge::creationViewerOrigin(), node);
    }
    if (history) {
        history->closeStep();
    }
    // The panel is built before any event runs, so the node and its panel are shown in one frame.
    NodeGuiPtr nodeGui = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
    NodeGraph* graph = nodeGui ? nodeGui->getDagGui() : 0;
    if (graph) {
        graph->buildScheduledPanels();
    }
}

void
GuiApplicationManagerPrivate::createLoopPairFromNodesMenu(const QString& kindName)
{
    const LoopPairKind* kind = findLoopPairKind(kindName.toStdString());
    GuiAppInstancePtr app;
    NodeCollectionPtr group;
    if (!kind || !getNodesMenuCreationTarget(&app, &group)) {
        return;
    }
    // The node a created node would auto-connect to: the selection when it is exactly one node
    // that is not a backdrop; with several selected, none.
    NodePtr source;
    NodeGraph* graph = dynamic_cast<NodeGraph*>(group->getNodeGraph());
    if (graph) {
        const NodesGuiList& selected = graph->getSelectedNodes();
        if (selected.size() == 1) {
            source = selected.front()->getNode();
            if (source && source->isBackdropNode()) {
                source.reset();
            }
        }
    }
    const auto makeArgs = [this, &group](CreateNodeArgs& args) {
        makeNodesMenuCreateNodeArgs(args, group);
    };
    createLoopPair(app, *kind, makeArgs, source);
}

void
GuiApplicationManagerPrivate::populateNodesMenuGroup(QMenu* parent,
                                                     const PluginGroupNode& group,
                                                     const std::list<PluginGroupNodePtr>& children)
{
    QMenu* menu = findPluginOwnedSubmenu(parent, group.getLabel());

    if (!menu) {
        QIcon menuIcon, toolButtonIcon;
        makePluginGroupIcons(group, &menuIcon, &toolButtonIcon);
        menu = new Menu(parent);
        menu->setProperty(kNodesMenuPropNodeMenu, true);
        // "/" would nest a submenu in a grouping string, so the I/O segment is spelled IO and only its title shows the slash.
        const QString topLevelLabel = group.hasParent() && !group.getParent()->hasParent() ? group.getParent()->getLabel() : QString();
        const bool isIoSubmenu = group.getLabel() == QString::fromUtf8("IO") && (topLevelLabel == QString::fromUtf8(PLUGIN_GROUP_USD) || topLevelLabel == QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_ROOT));
        menu->setTitle(escapedMenuText(isIoSubmenu ? QString::fromUtf8("I/O") : group.getLabel()));
        menu->setIcon(menuIcon);
        QAction* menuAction = menu->menuAction();
        menuAction->setProperty(kNodesMenuPropPluginOwned, true);
        menuAction->setProperty(kNodesMenuPropGrouping, group.getLabel());
        menuAction->setProperty(kNodesMenuPropToolButtonIcon, QVariant::fromValue(toolButtonIcon));
        if (!group.hasParent() && group.getID() == QString::fromUtf8(kNodesMenuGroupStills)) {
            menuAction->setProperty(kNodesMenuPropAlias, true);
        }
        parent->addAction(menuAction);
    }

    for (std::list<PluginGroupNodePtr>::const_iterator it = children.begin(); it != children.end(); ++it) {
        if ((*it)->getChildren().empty()) {
            addNodesMenuPluginAction(menu, **it);
        } else {
            populateNodesMenuGroup(menu, **it, (*it)->getChildren());
        }
    }
    QString groupPath = group.getLabel();
    for (const PluginGroupNode* ancestor = &group; ancestor->hasParent();) {
        ancestor = ancestor->getParent().get();
        groupPath = ancestor->getLabel() + QLatin1Char('/') + groupPath;
    }
    addNodesMenuLoopPairActions(menu, groupPath);
}

void
GuiApplicationManagerPrivate::addNodesMenuLoopPairActions(QMenu* menu,
                                                          const QString& groupPath)
{
    for (const LoopPairKind& kind : loopPairKinds()) {
        if (kind.endPort || (groupPath != QString::fromUtf8(kind.group ? kind.group : PLUGIN_GROUP_LOOP))) {
            continue;
        }
        const QString beginID = QString::fromUtf8(kind.beginPluginID);
        const Plugin* begin = findHighestPlugin(beginID);
        const Plugin* end = findHighestPlugin(QString::fromUtf8(kind.endPluginID));
        if (!begin || !end || !begin->getIsUserCreatable() || !end->getIsUserCreatable()) {
            continue;
        }
        const QString name = QString::fromUtf8(kind.name);
        // Several groupings can share the loop grouping's label; the pair is added once.
        bool exists = false;
        QIcon icon;
        for (QAction* other : menu->actions()) {
            exists = exists || (other->property(kNodesMenuPropLoopPair).toString() == name);
            if (other->property(kNodesMenuPropPluginID).toString() == beginID) {
                icon = other->icon();
            }
        }
        if (exists) {
            continue;
        }

        if (icon.isNull()) {
            icon = pluginMenuIcon(begin);
        }

        QAction* action = new QAction(menu);
        action->setText(escapedMenuText(name));
        action->setIcon(icon);
        action->setProperty(kNodesMenuPropPluginOwned, true);
        action->setProperty(kNodesMenuPropLoopPair, name);
        DataKindEnum kindOfInput = eDataKindImage;
        const bool hasInput = begin->getFirstInputDataKind(&kindOfInput);
        action->setProperty(kNodesMenuPropInputKind, hasInput ? TabMenuBridge::dataKindKey(kindOfInput) : QString());
        action->setProperty(kNodesMenuPropPrimPathKnob, QString());
        QStringList inputKinds;
        for (DataKindEnum inputKind : begin->getInputDataKinds()) {
            inputKinds.push_back(TabMenuBridge::dataKindKey(inputKind));
        }
        action->setProperty(kNodesMenuPropInputKinds, inputKinds.join(QLatin1Char(',')));
        action->setProperty(kNodesMenuPropOutputKind, TabMenuBridge::dataKindKey(end->getOutputDataKind()));
        refreshLoopPairActionProperties(action, begin);
        QObject::connect(action, &QAction::triggered, _publicInterface, [this, name]() {
            createLoopPairFromNodesMenu(name);
        });
        menu->addAction(action);
    }
}

void
GuiApplicationManagerPrivate::addNodesMenuPluginAction(QMenu* menu,
                                                       const PluginGroupNode& leaf)
{
    const Plugin* plugin = findPlugin(leaf.getID(), leaf.getMajorVersion());
    bool isUserCreatable = plugin ? plugin->getIsUserCreatable() : leaf.getIsUserCreatable();

    if (!isUserCreatable) {
        return;
    }

    const bool olderMajor = plugin && (leaf.getMajorVersion() < highestOfferedMajor(leaf.getID()));
    QString label = olderMajor ? leaf.getLabelVersionMajorEncoded() : leaf.getLabel();
    QIcon menuIcon, toolButtonIcon;
    makePluginGroupIcons(leaf, &menuIcon, &toolButtonIcon);

    QAction* action = new QAction(menu);
    action->setText(escapedMenuText(label));
    action->setIcon(menuIcon);
    action->setProperty(kNodesMenuPropPluginOwned, true);
    action->setProperty(kNodesMenuPropPluginID, leaf.getID());
    action->setProperty(kNodesMenuPropPluginMajor, leaf.getMajorVersion());
    {
        DataKindEnum kind = eDataKindImage;
        const bool hasInput = plugin ? plugin->getFirstInputDataKind(&kind) : true;
        action->setProperty(kNodesMenuPropInputKind, hasInput ? TabMenuBridge::dataKindKey(kind) : QString());
        action->setProperty(kNodesMenuPropPrimPathKnob, plugin ? QString::fromStdString(plugin->getPrimPathKnob()) : QString());
        QStringList inputKinds;
        if (plugin) {
            for (DataKindEnum inputKind : plugin->getInputDataKinds()) {
                inputKinds.push_back(TabMenuBridge::dataKindKey(inputKind));
            }
        } else {
            inputKinds.push_back(TabMenuBridge::dataKindKey(eDataKindImage));
        }
        action->setProperty(kNodesMenuPropInputKinds, inputKinds.join(QLatin1Char(',')));
        action->setProperty(kNodesMenuPropOutputKind, TabMenuBridge::dataKindKey(plugin ? plugin->getOutputDataKind() : eDataKindImage));
        action->setProperty(kNodesMenuPropSearchAliases, plugin ? searchAliasesText(*plugin) : QString());
    }
    refreshPluginActionProperties(action, plugin);

    const QString pluginID = leaf.getID();
    const int major = leaf.getMajorVersion();
    const int minor = leaf.getMinorVersion();
    QObject::connect(action, &QAction::triggered, _publicInterface, [this, pluginID, major, minor]() {
        createNodeFromNodesMenu(pluginID, major, minor);
    });
    menu->addAction(action);
}

void
GuiApplicationManager::rebuildNodesMenu()
{
    if (!qobject_cast<QApplication*>(QCoreApplication::instance())) {
        return;
    }
    if (!_imp->nodesMenu) {
        _imp->nodesMenu = new Menu(NULL);
        _imp->nodesMenu->setObjectName(QString::fromUtf8(kNodesMenuObjectName));
        _imp->nodesMenu->setProperty(kNodesMenuPropNodeMenu, true);
        // As in the node graph, colours follow saved settings rather than settingChanged(), so a
        // discarded Preferences edit never shows.
        QObject::connect(getCurrentSettings().get(), &Settings::settingsSaved, this, [this]() {
            refreshNodesMenuPluginProperties(QString());
        });
    }
    QMenu* root = _imp->nodesMenu;

    removePluginOwnedLeaves(root);

    // A plug-in without a grouping sits at the top of the tree; it is shown under "Misc".
    std::list<PluginGroupNodePtr> ungrouped;
    PluginGroupNodePtr defaultGroup;
    QStringList treeOrder;
    for (std::list<PluginGroupNodePtr>::const_iterator it = _imp->_topLevelToolButtons.begin(); it != _imp->_topLevelToolButtons.end(); ++it) {
        if ((*it)->getChildren().empty()) {
            ungrouped.push_back(*it);
        } else {
            treeOrder.push_back((*it)->getLabel());
            if ((*it)->getID() == QString::fromUtf8(PLUGIN_GROUP_DEFAULT)) {
                defaultGroup = *it;
            }
        }
    }
    for (std::list<PluginGroupNodePtr>::const_iterator it = _imp->_topLevelToolButtons.begin(); it != _imp->_topLevelToolButtons.end(); ++it) {
        if ((*it)->getChildren().empty()) {
            continue;
        }
        if (*it == defaultGroup) {
            std::list<PluginGroupNodePtr> children = (*it)->getChildren();
            children.insert(children.end(), ungrouped.begin(), ungrouped.end());
            _imp->populateNodesMenuGroup(root, **it, children);
        } else {
            _imp->populateNodesMenuGroup(root, **it, (*it)->getChildren());
        }
    }
    if (!defaultGroup && !ungrouped.empty()) {
        PluginGroupNode miscGroup(QString::fromUtf8(PLUGIN_GROUP_DEFAULT), QString::fromUtf8(PLUGIN_GROUP_DEFAULT),
                                  QString::fromUtf8(PLUGIN_GROUP_DEFAULT_ICON_PATH), 1, 0, true);
        _imp->populateNodesMenuGroup(root, miscGroup, ungrouped);
    }

    removeEmptyPluginOwnedSubmenus(root);
    orderPluginOwnedActions(root, [&treeOrder](const QAction* lhs, const QAction* rhs) {
        return topLevelRank(lhs, treeOrder) < topLevelRank(rhs, treeOrder);
    });
    sortPluginOwnedSubmenus(root);

    Q_EMIT nodesMenuRebuilt();
} // GuiApplicationManager::rebuildNodesMenu

void
GuiApplicationManager::onPluginsActivationChanged()
{
    const PluginsMap& plugins = getPluginsList();

    for (PluginsMap::const_iterator it = plugins.begin(); it != plugins.end(); ++it) {
        for (PluginVersionsOrdered::const_reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            Plugin* plugin = *itver;
            if (!plugin->getIsUserCreatable()) {
                continue;
            }
            QStringList groupingWithID = plugin->getGrouping();
            groupingWithID.push_back(plugin->getPluginID());
            if (hasPluginGroupNode(_imp->_topLevelToolButtons, groupingWithID, 0, plugin->getMajorVersion())) {
                continue;
            }
            // Plug-ins disabled at startup were never given a short label.
            plugin->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(plugin->getPluginLabel()));
            onPluginLoaded(plugin);
        }
    }
    rebuildNodesMenu();
}

PluginGroupNodePtr
GuiApplicationManager::findPluginToolButtonOrCreate(const QStringList & grouping,
                                                    const QString & name,
                                                    const QStringList& groupIconPath,
                                                    const QString & iconPath,
                                                    int major,
                                                    int minor,
                                                    bool isUserCreatable)
{
    assert(grouping.size() > 0);

    return _imp->findPluginToolButtonInternal(_imp->_topLevelToolButtons, PluginGroupNodePtr(), grouping, name, groupIconPath, iconPath, major, minor, isUserCreatable);
}

bool
GuiApplicationManager::isSplashcreenVisible() const
{
    return _imp->_splashScreen ? true : false;
}

void
GuiApplicationManager::hideSplashScreen()
{
#ifdef DEBUG
    boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
    if (_imp->_splashScreen) {
        _imp->_splashScreen->hide();
        _imp->_splashScreen->close();
        _imp->_splashScreen->deleteLater();
        _imp->_splashScreen = 0;
    }
}

void
GuiApplicationManager::setKnobClipBoard(KnobClipBoardType type,
                                        const KnobIPtr& serialization,
                                        int dimension)
{
    _imp->_knobsClipBoard->serialization = serialization;
    _imp->_knobsClipBoard->type = type;
    _imp->_knobsClipBoard->dimension = dimension;
}

void
GuiApplicationManager::getKnobClipBoard(KnobClipBoardType *type,
                                        KnobIPtr *serialization,
                                        int* dimension) const
{
    *serialization = _imp->_knobsClipBoard->serialization;
    *type = _imp->_knobsClipBoard->type;
    *dimension = _imp->_knobsClipBoard->dimension;
}

void
GuiApplicationManager::appendTaskToPreviewThread(const NodeGuiPtr& node,
                                                 double time)
{
    _imp->previewRenderThread.appendToQueue(node, time);
}

int
GuiApplicationManager::getDocumentationServerPort()
{
    return _imp->documentation->serverPort();
}

double
GuiApplicationManager::getLogicalDPIXRATIO() const
{
    return _imp->dpiX / NATRON_PIXELS_FOR_DPI_DEFAULT;
}

double
GuiApplicationManager::getLogicalDPIYRATIO() const
{
    return _imp->dpiY / NATRON_PIXELS_FOR_DPI_DEFAULT;
}

double
GuiApplicationManager::getScreenDevicePixelRatio() const
{
    return qApp ? qApp->devicePixelRatio() : 1.;
}

void
GuiApplicationManager::setCurrentLogicalDPI(double dpiX,
                                            double dpiY)
{
    _imp->dpiX = dpiX;
    _imp->dpiY = dpiY;
}

void
GuiApplicationManager::updateAboutWindowLibrariesVersion()
{
    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* isGuiInstance = dynamic_cast<GuiAppInstance*>( it->get() );
        if (isGuiInstance) {
            Gui* gui = isGuiInstance->getGui();
            if (gui) {
                gui->updateAboutWindowLibrariesVersion();
            }
        }
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_GuiApplicationManager.cpp"
