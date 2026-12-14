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

#include "SceneViewport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include <malloc.h>
#include <pthread.h>

#include <QActionGroup>
#include <QApplication>
#include <QBackingStore>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QPaintEvent>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QSet>
#include <QSignalBlocker>
#include <QSurface>
#include <QTabletEvent>
#include <QThread>
#include <QTimer>
#include <QUndoCommand>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>
#include <QtConcurrentRun>
#include <QtCore/QCoreApplication>
#include <QtCore/QDebug>

#include "Global/FloatingPointExceptions.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GpuContext.h"
#include "Engine/KnobTypes.h"
#include "Engine/LargeBuffer.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/Nodes/Geometry/GeoEdit.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUVProject.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/GpuTextureBudget.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LivePaintFeed.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneDisplayBinding.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/StormGLSection.h"
#include "Engine/Nodes/Scene/StormPtexBindingFilter.h"
#include "Engine/Nodes/Scene/StormPtexBudget.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintInteract.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Scene/Utility/UtilityViewerInterop.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/Settings.h"
#include "Engine/UndoGesture.h"
#include "Engine/ViewerInstance.h"
#include "Serialization/NodeSerialization.h"

// See UsdIncludes.h: oneTBB, which these include too, declares members named emit().
#ifdef emit
#define NATRON_SCENEVIEWPORT_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1f.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hd/legacyRenderControlInterface.h>
#include <pxr/imaging/hd/renderer.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/taskControllerSceneIndex.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/stageLoadRules.h>
#include <pxr/usd/usdGeom/bboxCache.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdVol/volume.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>
#ifdef NATRON_SCENEVIEWPORT_RESTORE_EMIT
#undef NATRON_SCENEVIEWPORT_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/GLContextLoss.h"
#include "Gui/GeoAttribPaintTool.h"
#include "Gui/GeoDisplay.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/MainThreadEventProbe.h"
#include "Gui/Menu.h"
#include "Gui/NodeViewerContext.h"
#include "Gui/PaintThroughHandles.h"
#include "Gui/SceneDrawBoxes.h"
#include "Gui/SceneDrawStateQueue.h"
#include "Gui/SceneDrawTiming.h"
#include "Gui/SceneGizmo.h"
#include "Gui/SceneGraphModel.h"
#include "Gui/SceneGuides.h"
#include "Gui/ScenePresentPacer.h"
#include "Gui/ScenePresentWindow.h"
#include "Gui/SceneStageEditor.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneTransformWidget.h"
#include "Gui/SelectionEngine.h"
#include "Gui/UndoHistory.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

// Hydra indexes components with 32 bits: an index past that range would select another element, so it is left out.
VtIntArray
hydraIndices(const std::vector<GeoIndex>& indices)
{
    VtIntArray out;
    out.reserve(indices.size());
    for (const GeoIndex index : indices) {
        if ((index >= 0) && (index <= GeoIndex(std::numeric_limits<int>::max()))) {
            out.push_back(int(index));
        }
    }

    return out;
}

// The background grey, in scene-linear; it is shown through the display transform.
const float kBackgroundLinear = 0.05f;
// The same grey once encoded to sRGB, for the clears and checks done outside Storm.
const float kBackgroundSrgb = 0.2478f;

// Storm may need more than one pass before an image is final.
const int kMaxRenderPasses = 8;

// A stage change usually reaches the screen sooner than this, and a status flashing over the old
// image on every edit would be worse than the short wait.
const int kComposingStatusDelayMs = 250;
// The main-thread events a pen-up's timings report: those starting this soon after it, which covers
// the final frame and the idle with room to spare, and leaves out a script's later waits.
const double kPenUpProbeSpanMs = 300.;
// A kind-scoped draw state edit's walk: how long a slice may run, how many prims it walks
// between looks at the clock, and how long it waits when a load holds the stage.
const int kScopedDrawSliceMs = 12;
const std::size_t kScopedDrawPollPrims = 64;
const int kScopedDrawBusyMs = 15;
// How often the render thread, idle, asks whether the frame it sent the GPU is done.
const std::chrono::milliseconds kFenceWatchInterval(1);
// The longest a frame waits after the compose that asked for it for that compose's swap, which a
// window not shown on screen never does.
const int kFrameStartFallbackMs = 50;
// The longest a compose waits for the swap of the one before, which a window the display stopped
// taking frames for never returns.
const int kSwapWaitMs = 100;
// What a frame started after its latch keeps in hand for the main thread's own delays before the
// vertical blank.
const double kFrameLatchMarginMs = 3.;
// The refresh period assumed for a screen that reports no rate.
const double kDefaultRefreshPeriodMs = 1000. / 60.;
// How long a frame or pick that found another thread building or destroying an engine waits
// before trying again; trying at once would keep a render-thread job posted, holding paints.
const int kEngineRetryMs = 40;

// The payloads a Load All brings in at a time: each chunk is one lock hold, a chance to draw what
// came in and a point where the budget or low memory can stop the loading.
const std::size_t kLoadChunkPayloads = 16;

// Whether so little memory is left that another chunk of payloads could exhaust it: under a
// sixteenth of the system's, or 1 GiB on a small machine.
bool
systemMemoryLow()
{
    std::ifstream meminfo("/proc/meminfo");
    unsigned long long totalKiB = 0;
    unsigned long long availableKiB = 0;
    std::string key;
    unsigned long long value = 0;
    std::string unit;

    while (meminfo >> key >> value) {
        std::getline(meminfo, unit);
        if (key == "MemTotal:") {
            totalKiB = value;
        } else if (key == "MemAvailable:") {
            availableKiB = value;
        }
    }
    if ((totalKiB == 0) || (availableKiB == 0)) {
        return false;
    }

    return availableKiB < std::max(1024ull * 1024ull, totalKiB / 16);
}
// The longest a finished render holds the paints while the GPU completes it. A paint before then
// shows the frame before, and its composition takes the vertical blank the new frame needed.
const std::chrono::milliseconds kPresentHoldLimit(50);
// The longest a sync's first frame waits for the graph policy its prims take: past it, the view
// draws them as they are rather than seem stuck.
const int kPolicyHoldMs = 500;

// A paced reveal aims for 30 frames a second, the rate a viewer still tumbles smoothly at.
const double kRevealTargetMs = 33.;
// A step looking at prims it finds nothing to show in, such as those of a subtree shown already,
// stops here, so the frame it is part of still keeps to the target.
const int kRevealStepDeadlineMs = 16;
// The longest a load chunk waits for the budget to know the chunk before.
const int kLoadPaceMs = 8000;
// Long enough to span the gaps between the moves of one drag.
const int kRevealCameraYieldMs = 250;
// What a frame of the fill streams in of textures, paced between these by what frames cost.
const std::uint64_t kFillTextureBatchMinBytes = std::uint64_t(16) << 20;
const std::uint64_t kFillTextureBatchStartBytes = std::uint64_t(64) << 20;
const std::uint64_t kFillTextureBatchMaxBytes = std::uint64_t(512) << 20;

SdfPathVector
toSdfPaths(const std::vector<std::string>& paths)
{
    SdfPathVector result;

    for (const std::string& path : paths) {
        if (SdfPath::IsValidPathString(path)) {
            result.push_back(SdfPath(path));
        }
    }

    return result;
}

const double kMinElevation = -89.;
// The radius framed around a selection without extent, in scene units.
const double kDefaultFrameRadius = 1.;
const double kMaxElevation = 89.;

double
degreesToRadians(double d)
{
    return d * M_PI / 180.;
}

double
refreshPeriodMs(const QWidget* widget)
{
    const QScreen* screen = widget->screen();
    const double hz = screen ? screen->refreshRate() : 0.;

    return (hz > 1.) ? (1000. / hz) : kDefaultRefreshPeriodMs;
}

/**
 * @brief The 2D viewer's display transform, as ProjectColorManagement::getDisplayProcessor() makes
 * it: colorSpace through display and view, with look in place of the view's own looks when it is
 * not empty. Throws what OpenColorIO throws.
 **/
OCIO_NAMESPACE::ConstProcessorRcPtr
displayProcessor(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                 const std::string& colorSpace,
                 const std::string& display,
                 const std::string& view,
                 const std::string& look)
{
    OCIO_NAMESPACE::DisplayViewTransformRcPtr displayView = OCIO_NAMESPACE::DisplayViewTransform::Create();
    displayView->setSrc(colorSpace.c_str());
    displayView->setDisplay(display.c_str());
    displayView->setView(view.c_str());
    OCIO_NAMESPACE::LegacyViewingPipelineRcPtr pipeline = OCIO_NAMESPACE::LegacyViewingPipeline::Create();
    pipeline->setDisplayViewTransform(displayView);
    if (!look.empty()) {
        pipeline->setLooksOverrideEnabled(true);
        pipeline->setLooksOverride(look.c_str());
    }

    return pipeline->getProcessor(config);
}

// The encoding shown without OpenColorIO, as Hydra's colour correction applies it.
const char* const kSrgbDisplayFunction = "vec4 toDisplay(vec4 c) {\n"
                                         "    vec3 v = max(c.rgb, vec3(0.0));\n"
                                         "    return vec4(mix(v * 12.92, 1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, v)), c.a);\n"
                                         "}\n";

const char* const kGradeVertexShader = "#version 400 compatibility\n"
                                       "void main() {\n"
                                       "    gl_Position = vec4((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0, 0.0, 1.0);\n"
                                       "}\n";

#ifdef NATRON_HAVE_GPU
// The pass that copies a GPU frame of the Natron Utility renderer, linear and premultiplied, into
// the half-float texture the grade reads, as ProgressiveRender::Frame::rgba holds it. A finite value
// saturates at the largest half, where the conversion would give infinity.
std::string
deviceColorFragmentShader()
{
    return "#version 400 compatibility\n"
           "uniform sampler2D colorFrame;\n"
           "\n"
           "void main() {\n"
           "    vec4 c = texelFetch(colorFrame, ivec2(gl_FragCoord.xy), 0);\n"
           "    gl_FragColor = clamp(c, vec4(-65504.0), vec4(65504.0));\n"
           "}\n";
}
#endif

/**
 * @brief The pass that draws a rendered colour, Storm's colour AOV or a progressive delegate's
 * frame, onto the framebuffer, around displayFunction, which defines vec4 toDisplay(vec4). The
 * colour is premultiplied over a transparent clear, and a display transform is not linear, so each
 * pixel is graded unpremultiplied (gain, toDisplay, then gamma, as the 2D viewer applies them) and
 * premultiplied again for the blend over the ungraded background, backgroundLinear as displayed.
 * Colour above alpha is light the coverage cannot hold, as an emissive volume of low density
 * gives: unpremultiplying it and premultiplying again would scale it down to about alpha. That
 * excess is taken as light spread evenly over the pixel. Over the covered part it adds to the
 * surface's unpremultiplied colour; over the rest it adds to the background in linear, graded as
 * the change it makes to the background's grade, so it fades into the plain background as it goes
 * to 0 and leaves the background itself ungraded. At alpha 1 there is no rest and the pixel is
 * graded as it is. Pixels nothing was rendered to are left to the background. The colour's depth
 * goes with it, for the grid and guides drawn after; without one, what was rendered stays in
 * front of them. A colour of another size than the view is stretched over it, filtered.
 **/
std::string
gradeFragmentShader(const std::string& displayFunction)
{
    std::string source = "#version 400 compatibility\n"
                         "uniform sampler2D colorAov;\n"
                         "uniform sampler2D depthAov;\n"
                         "uniform bool hasDepth;\n"
                         "uniform bool stretched;\n"
                         "uniform vec2 viewSize;\n"
                         "uniform float gain;\n"
                         "uniform float gamma;\n"
                         "uniform float backgroundLinear;\n"
                         "\n";
    source += displayFunction;
    source += "\n"
              "vec3 graded(vec3 linear) {\n"
              "    vec3 shown = toDisplay(vec4(linear, 1.0)).rgb;\n"
              "    if (gamma <= 0.0) {\n"
              "        return vec3(greaterThanEqual(shown, vec3(1.0)));\n"
              "    }\n"
              "    return pow(max(shown, vec3(0.0)), vec3(1.0 / gamma));\n"
              "}\n"
              "\n"
              // NaN reads as 0 and +-Inf as +-65504, so a bad pixel never reaches the display transform.
              "vec4 finiteOnly(vec4 v) {\n"
              "    v = vec4(isnan(v.x) ? 0.0 : v.x, isnan(v.y) ? 0.0 : v.y, isnan(v.z) ? 0.0 : v.z, isnan(v.w) ? 0.0 : v.w);\n"
              "    return clamp(v, vec4(-65504.0), vec4(65504.0));\n"
              "}\n"
              "\n"
              "void main() {\n"
              "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
              "    vec2 uv = gl_FragCoord.xy / viewSize;\n"
              "    vec4 c = finiteOnly(stretched ? texture(colorAov, uv) : texelFetch(colorAov, p, 0));\n"
              "    float a = clamp(c.a, 0.0, 1.0);\n"
              "    if ((a <= 0.0) && (max(max(c.r, c.g), c.b) <= 0.0)) {\n"
              "        discard;\n"
              "    }\n"
              "    vec3 excess = max(c.rgb - vec3(a), vec3(0.0));\n"
              "    vec3 covered = vec3(0.0);\n"
              "    if (a > 0.0) {\n"
              // c / a - excess * (1 - a) / a, not min(c, a) / a + excess: exactly c at alpha 1.
              "        covered = graded((c.rgb / a - excess * ((1.0 - a) / a)) * gain) * a;\n"
              "    }\n"
              "    vec3 light = vec3(0.0);\n"
              "    if (any(greaterThan(excess, vec3(0.0)))) {\n"
              "        vec3 background = vec3(backgroundLinear);\n"
              "        light = (graded(background + excess * gain) - graded(background)) * (1.0 - a);\n"
              "    }\n"
              "    gl_FragColor = vec4(covered + light, a);\n"
              "    ivec2 depthSize = textureSize(depthAov, 0);\n"
              "    ivec2 depthTexel = stretched ? ivec2(uv * vec2(depthSize)) : p;\n"
              "    gl_FragDepth = hasDepth ? texelFetch(depthAov, clamp(depthTexel, ivec2(0), depthSize - ivec2(1)), 0).r : 0.0;\n"
              "}\n";

    return source;
}

// Throws std::runtime_error with the driver's log.
GLuint
compileShader(GLenum type,
              const std::string& source)
{
    const GLuint shader = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        GLint length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::string log(std::max(length, 1), '\0');
        glGetShaderInfoLog(shader, (GLsizei)log.size(), nullptr, &log[0]);
        glDeleteShader(shader);
        throw std::runtime_error("the shader does not compile: " + log);
    }

    return shader;
}

// Throws std::runtime_error with the driver's log.
GLuint
linkProgram(const std::string& vertexSource,
            const std::string& fragmentSource)
{
    const GLuint vertex = compileShader(GL_VERTEX_SHADER, vertexSource);
    GLuint fragment = 0;
    try {
        fragment = compileShader(GL_FRAGMENT_SHADER, fragmentSource);
    } catch (...) {
        glDeleteShader(vertex);
        throw;
    }
    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint ok = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
        GLint length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
        std::string log(std::max(length, 1), '\0');
        glGetProgramInfoLog(program, (GLsizei)log.size(), nullptr, &log[0]);
        glDeleteProgram(program);
        throw std::runtime_error("the shader does not link: " + log);
    }

    return program;
}

void
setLutParameters(GLenum target,
                 OCIO_NAMESPACE::Interpolation interpolation)
{
    const GLint filter = (interpolation == OCIO_NAMESPACE::INTERP_NEAREST) ? GL_NEAREST : GL_LINEAR;

    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    if (target != GL_TEXTURE_1D) {
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (target == GL_TEXTURE_3D) {
        glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    }
}

// The colour AOV and its depth take the first two texture units, the LUTs the ones after.
const GLint kFirstLutUnit = 2;

// The selected surfaces' tint, in display colour as the selected guides are drawn; its alpha is
// how strongly a fully covered pixel takes it.
const GLfloat kSelectionTint[4] = { 1.f, 0.8f, 0.1f, 1.f };
// The selection pass draws the beauty's own rprims with the beauty's camera, multisampling and
// resolve, so its depth is the beauty's but for the rounding of drawGrade()'s write into the
// target's depth buffer.
const GLfloat kSelectionDepthBias = 1e-5f;

/**
 * @brief The pass that tints the selected surfaces drawn by SelectionEngine::renderSelection():
 * each pixel moves toward the tint by the tint's alpha times how much of it the selection covers,
 * so a half-transparent card tints half as much as an opaque prim. Its depth is the selection's,
 * tested against the beauty's, so a selected surface hidden behind an unselected opaque one is not
 * tinted, while one behind a translucent surface, which writes no depth, is.
 **/
const char* const kSelectionFragmentShader = "#version 400 compatibility\n"
                                             "uniform sampler2D selectionColor;\n"
                                             "uniform sampler2D selectionDepth;\n"
                                             "uniform vec4 tint;\n"
                                             "uniform float depthBias;\n"
                                             "void main() {\n"
                                             "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
                                             "    float a = clamp(texelFetch(selectionColor, p, 0).a, 0.0, 1.0) * tint.a;\n"
                                             "    if (a <= 0.0) {\n"
                                             "        discard;\n"
                                             "    }\n"
                                             "    gl_FragColor = vec4(tint.rgb, a);\n"
                                             "    gl_FragDepth = max(texelFetch(selectionDepth, p, 0).r - depthBias, 0.0);\n"
                                             "}\n";

struct GradeLut {
    GLuint id;
    GLenum target;
    std::string sampler;
};

double
radiansToDegrees(double r)
{
    return r * 180. / M_PI;
}

/**
 * @brief Saves on construction, and restores on destruction, the GL state Storm (HgiGL, and the
 * pass grading its AOV into the target framebuffer) changes and the drawing around it relies on: the
 * attribute stacks, the bindings Storm leaves behind, and the capabilities the attribute stacks of
 * a compatibility context do not cover.
 **/
class StormGLStateGuard {
public:
    StormGLStateGuard()
        : _attribs(GL_ALL_ATTRIB_BITS)
    {
        glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &_drawFramebuffer);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &_readFramebuffer);
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &_renderbuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &_program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &_vertexArray);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &_arrayBuffer);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &_pixelPackBuffer);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &_pixelUnpackBuffer);
        glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &_uniformBuffer);
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &_storageBuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &_activeTexture);
        for (int i = 0; i < kNumUnits; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &_texture2D[i]);
            glGetIntegerv(GL_SAMPLER_BINDING, &_sampler[i]);
        }
        glActiveTexture(_activeTexture);
        for (int i = 0; i < kNumCaps; ++i) {
            _capEnabled[i] = glIsEnabled(kCaps[i]);
        }
        if (GLAD_GL_VERSION_4_5) {
            glGetIntegerv(GL_CLIP_ORIGIN, &_clipOrigin);
            glGetIntegerv(GL_CLIP_DEPTH_MODE, &_clipDepthMode);
        }
    }

    ~StormGLStateGuard()
    {
        if (GLAD_GL_VERSION_4_5) {
            glClipControl(_clipOrigin, _clipDepthMode);
        }
        for (int i = 0; i < kNumCaps; ++i) {
            if (_capEnabled[i]) {
                glEnable(kCaps[i]);
            } else {
                glDisable(kCaps[i]);
            }
        }
        for (int i = 0; i < kNumUnits; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, _texture2D[i]);
            glBindSampler(i, _sampler[i]);
        }
        glActiveTexture(_activeTexture);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, _storageBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, _uniformBuffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, _pixelUnpackBuffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, _pixelPackBuffer);
        glBindVertexArray(_vertexArray);
        glBindBuffer(GL_ARRAY_BUFFER, _arrayBuffer);
        glUseProgram(_program);
        glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, _readFramebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, _drawFramebuffer);
        glPopClientAttrib();
        // _attribs pops the server attributes last.
    }

private:
    static const int kNumUnits = 8;
    static const int kNumCaps = 8;
    static const GLenum kCaps[kNumCaps];

    GLProtectAttrib _attribs;
    GLint _drawFramebuffer = 0;
    GLint _readFramebuffer = 0;
    GLint _renderbuffer = 0;
    GLint _program = 0;
    GLint _vertexArray = 0;
    GLint _arrayBuffer = 0;
    GLint _pixelPackBuffer = 0;
    GLint _pixelUnpackBuffer = 0;
    GLint _uniformBuffer = 0;
    GLint _storageBuffer = 0;
    GLint _activeTexture = GL_TEXTURE0;
    GLint _texture2D[kNumUnits] = {};
    GLint _sampler[kNumUnits] = {};
    GLboolean _capEnabled[kNumCaps] = {};
    GLint _clipOrigin = GL_LOWER_LEFT;
    GLint _clipDepthMode = GL_NEGATIVE_ONE_TO_ONE;
};

const GLenum StormGLStateGuard::kCaps[StormGLStateGuard::kNumCaps] = {
    GL_FRAMEBUFFER_SRGB, GL_PRIMITIVE_RESTART, GL_PRIMITIVE_RESTART_FIXED_INDEX, GL_PROGRAM_POINT_SIZE,
    GL_DEPTH_CLAMP, GL_TEXTURE_CUBE_MAP_SEAMLESS, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_RASTERIZER_DISCARD
};

// Published so that a harness can hold the viewer to display states never editing the stage.
class StageNoticeCounter
    : public TfWeakBase {
public:
    void onObjectsChanged(const UsdNotice::ObjectsChanged& notice)
    {
        ++count;
        resyncedPaths += notice.GetResyncedPaths().size();
        infoOnlyPaths += notice.GetChangedInfoOnlyPaths().size();
    }

    std::atomic<U64> count { 0 };
    std::atomic<U64> resyncedPaths { 0 };
    std::atomic<U64> infoOnlyPaths { 0 };
};

/**
 * The threads a viewer's Cycles engine asks for, on its worker: the stable per-effect budget less a
 * core for the interface. Not getNCPUsAvailableForEffect(), which follows the pool's busy threads
 * from moment to moment: each change of the count rebuilds every Cycles engine of the process.
 **/
int
refineThreads()
{
    AppManager* app = appPTR;
    if (!app) {
        return 1;
    }

    return std::max(1, app->getStableNCPUsForEffect() - 1);
}
/**
 * @brief Collects, while it lives, whether the stage's change notices touched anything outside
 * /Render, where the render settings prims are. Anything that is not a prim's property or a prim
 * under /Render counts, but for info-only changes of the pseudo-root: a sublayer swap reports
 * there every metadata field the swapped layers author, changed or not, though only the root
 * layer's compose into the stage's, and those are compared by the caller (SceneMetadata).
 **/
class StageChangePaths
    : public TfWeakBase {
public:
    explicit StageChangePaths(const UsdStageRefPtr& stage)
    {
        if (stage) {
            _key = TfNotice::Register(TfCreateWeakPtr(this), &StageChangePaths::changed, UsdStageWeakPtr(stage));
        }
    }

    ~StageChangePaths()
    {
        TfNotice::Revoke(_key);
    }

    StageChangePaths(const StageChangePaths&) = delete;
    StageChangePaths& operator=(const StageChangePaths&) = delete;

    bool any = false;
    bool outsideRender = false;

private:
    void changed(const UsdNotice::ObjectsChanged& notice)
    {
        static const SdfPath render("/Render");
        const auto collect = [this](const UsdNotice::ObjectsChanged::PathRange& paths,
                                    bool infoOnly) {
            for (UsdNotice::ObjectsChanged::PathRange::const_iterator it = paths.begin(); it != paths.end(); ++it) {
                any = true;
                if (it->GetPrimPath().HasPrefix(render) || (infoOnly && it->IsAbsoluteRootPath())) {
                    continue;
                }
                outsideRender = true;
            }
        };
        collect(notice.GetResyncedPaths(), false);
        collect(notice.GetChangedInfoOnlyPaths(), true);
    }

    TfNotice::Key _key;
};

// One instance per box: corner picks between its min and max, a 0 or 1 per axis. A marker is a
// cross of fixed size on screen around boxMin, corner its arm in pixels over markerScale.
const char* const kBoxVertexShader = "#version 330 core\n"
                                     "uniform mat4 viewProjection;\n"
                                     "uniform int markers;\n"
                                     "uniform vec2 markerScale;\n"
                                     "layout(location = 0) in vec3 corner;\n"
                                     "layout(location = 1) in vec3 boxMin;\n"
                                     "layout(location = 2) in vec3 boxMax;\n"
                                     "layout(location = 3) in vec3 boxColour;\n"
                                     "out vec3 edgeColour;\n"
                                     "void main() {\n"
                                     "    edgeColour = boxColour;\n"
                                     "    if (markers != 0) {\n"
                                     "        vec4 centre = viewProjection * vec4(boxMin, 1.0);\n"
                                     "        gl_Position = centre + vec4(corner.xy * markerScale * centre.w, 0.0, 0.0);\n"
                                     "    } else {\n"
                                     "        gl_Position = viewProjection * vec4(mix(boxMin, boxMax, corner), 1.0);\n"
                                     "    }\n"
                                     "}\n";
const char* const kBoxFragmentShader = "#version 330 core\n"
                                       "in vec3 edgeColour;\n"
                                       "out vec4 colour;\n"
                                       "void main() { colour = vec4(edgeColour, 1.0); }\n";
const GLfloat kBoxEdges[] = {
    0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0,
    0, 0, 1, 1, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 0, 1, 1, 0, 0, 1,
    0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1, 1
};
const GLfloat kMarkerArms[] = { -1, 0, 0, 1, 0, 0, 0, -1, 0, 0, 1, 0 };
const int kBoxFloats = 9;
const float kMarkerPixels = 6.f;
// Beyond a marker's arms, so a click need not land on its one-pixel lines.
const float kMarkerPickSlack = 2.f;

// The part of the component handles that moves points along their normals, past every gizmo part.
const int kComponentPeakHandle = SceneGizmo::kNumAllHandles;
// Where the peak handle sits along the frame's Z, and its half size, in handle lengths.
const double kComponentPeakDistance = 1.3;
const double kComponentPeakSize = 0.08;

// A budget box is boxMin..boxMax mapped by its instance's rows, row vectors on the left as
// SceneViewBudget::Instances::instanceTransform() has them; a marker sits at the box's centre.
const char* const kBudgetBoxVertexShader = "#version 330 core\n"
                                           "uniform mat4 viewProjection;\n"
                                           "uniform vec3 boxMin;\n"
                                           "uniform vec3 boxMax;\n"
                                           "uniform int markers;\n"
                                           "uniform int shaded;\n"
                                           "uniform vec2 markerScale;\n"
                                           "layout(location = 0) in vec3 corner;\n"
                                           "layout(location = 1) in vec3 row0;\n"
                                           "layout(location = 2) in vec3 row1;\n"
                                           "layout(location = 3) in vec3 row2;\n"
                                           "layout(location = 4) in vec3 row3;\n"
                                           "out float shade;\n"
                                           "const float kFaceShades[6] = float[6](0.55, 0.85, 0.65, 1.0, 0.7, 0.9);\n"
                                           "void main() {\n"
                                           "    vec3 local = (markers != 0) ? mix(boxMin, boxMax, vec3(0.5)) : mix(boxMin, boxMax, corner);\n"
                                           "    vec3 world = local.x * row0 + local.y * row1 + local.z * row2 + row3;\n"
                                           "    vec4 clip = viewProjection * vec4(world, 1.0);\n"
                                           "    if (markers != 0) {\n"
                                           "        clip += vec4(corner.xy * markerScale * clip.w, 0.0, 0.0);\n"
                                           "    }\n"
                                           "    shade = (shaded != 0) ? kFaceShades[min(gl_VertexID / 6, 5)] : 1.0;\n"
                                           "    gl_Position = clip;\n"
                                           "}\n";
const char* const kBudgetBoxFragmentShader = "#version 330 core\n"
                                             "uniform vec3 tint;\n"
                                             "in float shade;\n"
                                             "out vec4 colour;\n"
                                             "void main() { colour = vec4(tint * shade, 1.0); }\n";
// Two triangles per face, six vertices each, faces in the order of kFaceShades.
const GLfloat kBoxFaces[] = {
    0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0,
    0, 0, 1, 1, 1, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 1,
    0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1,
    0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 1, 1, 1, 0, 1, 1,
    0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 0
};
// Unlike the boxes of boxed rows, the selection and unloaded payloads.
const GLfloat kBudgetBoxTint[] = { 0.85f, 0.45f, 0.95f };
const int kBudgetBoxRowFloats = 12;
// What one frame copies of a budget's boxes, a few milliseconds' worth, so that tens of millions of
// them take frames rather than stall one.
const std::size_t kBudgetBoxUploadBytes = std::size_t(8) << 20;

// Whether the rules leave Hydra nothing to draw of path's own: it is boxed or hidden, or a Pass
// Through row above it shows only itself. The rule nearest path, its own included, decides.
bool
rulesTakeAway(const SceneDrawFilter::Rules& rules,
              const SdfPath& path)
{
    if (rules.empty()) {
        return false;
    }
    for (SdfPath at = path; !at.IsEmpty(); at = at.GetParentPath()) {
        const SceneDrawFilter::Rules::const_iterator found = rules.find(at);
        if (found == rules.end()) {
            continue;
        }
        switch (found->second) {
        case SceneDrawFilter::eRuleShow:
            return false;
        case SceneDrawFilter::eRulePassThrough:
            return at != path;
        case SceneDrawFilter::eRuleHide:
        case SceneDrawFilter::eRuleHidden:
            return true;
        }
    }

    return false;
}
} // anon namespace

std::atomic<U64> engineConstructionCount(0);

struct SceneViewportRenderer::Implementation {
    // The viewer lock: held while sync edits the stage, and while anything reads the stage or
    // touches the engine (whose stage scene index queues the stage's change notices without a
    // lock of its own, OpenUSD v26.08 usdImaging/stageSceneIndex.cpp). Shared by readers: OpenUSD
    // allows many, and a background frame is one that may run for seconds.
    std::shared_mutex stageMutex;

    // A try for stageMutex to edit failed, and the holders may be readers that announce no end.
    std::atomic<bool> exclusiveOwed { false };
    std::function<void()> readEnded;

    // A deferred stage load can become ready on the teardown thread after the renderer is gone, so
    // the stage's wake goes through this shared gate and clearing the callback waits out a call
    // in flight.
    struct LoadsWakeGate {
        std::mutex mutex;
        std::function<void()> wake;
    };
    std::shared_ptr<LoadsWakeGate> loadsWakeGate { std::make_shared<LoadsWakeGate>() };

    // For the main thread, and for work it waits on. Whoever made this fail lets the viewport know
    // when it lets go: edits and frames by their signals, other readers by readEnded.
    bool tryLockExclusive(std::unique_lock<std::shared_mutex>* lock)
    {
        *lock = std::unique_lock<std::shared_mutex>(stageMutex, std::try_to_lock);
        if (lock->owns_lock()) {
            return true;
        }
        exclusiveOwed = true;
        // The last reader may have gone before it could see the flag.
        if (lock->try_lock()) {
            exclusiveOwed = false;

            return true;
        }
        ++backgroundStops;

        return false;
    }

    // Threads blocked taking stageMutex to edit. A background frame, which holds it shared for up
    // to kMaxRenderPasses passes, ends at its next pass for them. Not exclusiveOwed, which may
    // stay set after the try it answers has gone.
    std::atomic<int> exclusiveWaiting { 0 };
    // Counters a background frame compares with their values when it was prepared: a stop ends it
    // at its next pass after the first, keeping what it drew; a cancel before its next pass, the
    // first included, taking nothing in.
    std::atomic<U64> backgroundStops { 0 };
    std::atomic<U64> backgroundCancels { 0 };

    mutable std::mutex stageEditorMutex;
    std::shared_ptr<SceneStageEditor> stageEditor;
    // Held through each sync and stage edit: the editor's staging state is the syncing thread's,
    // and stagedPayload() runs before the viewer lock.
    std::mutex syncMutex;

    mutable std::mutex drawnViewMutex;
    GfMatrix4d drawnViewProjection;
    int drawnViewWidth = 0;
    int drawnViewHeight = 0;
    bool hasDrawnView = false;

    std::shared_ptr<SceneStageEditor> getStageEditor() const
    {
        std::lock_guard<std::mutex> lock(stageEditorMutex);

        return stageEditor;
    }

    void noteDrawnView(const GfFrustum& frustum,
                       int width,
                       int height)
    {
        std::lock_guard<std::mutex> lock(drawnViewMutex);
        drawnViewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
        drawnViewWidth = width;
        drawnViewHeight = height;
        hasDrawnView = true;
    }

    // Takes stageMutex to edit, waiting for it.
    /**
     * @brief Takes what the payload of a sync was evaluated for. False if its patterns did not
     * match on what the stage loads now, so it is evaluated again for that and is not synced.
     **/
    bool takeSyncLoadSet(const ScenePayload& payload)
    {
        SceneLoadSetPtr evaluatedFor;
        SceneLoadReachPtr reach;
        SceneLoadSetPtr committedLoadSet;
        SceneViewportRenderer::LoadSetCommitted committed;
        {
            std::lock_guard<std::mutex> loadSetLock(loadSetMutex);
            evaluatedFor.swap(syncLoadSet);
            reach.swap(syncReach);
            committedLoadSet = this->committedLoadSet;
            committed = loadSetCommitted;
        }
        if (reach && !payload.isEmpty() && SceneOps::loadChangeReaches(evaluatedFor.get(), committedLoadSet.get(), reach->getPrefixes())) {
            if (committed) {
                committed(committedLoadSet, true);
            }

            return false;
        }
        {
            // Matches made for evaluatedFor hold for the committed set, which the next load
            // change is measured from.
            std::lock_guard<std::mutex> loadSetLock(loadSetMutex);
            shownLoadSet = committedLoadSet;
            shownReach = payload.isEmpty() ? std::make_shared<SceneLoadReach>() : reach;
        }

        return true;
    }

    std::unique_lock<std::shared_mutex> lockExclusive()
    {
        struct Waiting {
            std::atomic<int>& count;

            explicit Waiting(std::atomic<int>& c)
                : count(c)
            {
                ++count;
            }
            ~Waiting() { --count; }
        } waiting(exclusiveWaiting);

        if (!onMainThread()) {
            return std::unique_lock<std::shared_mutex>(stageMutex);
        }
        std::unique_lock<std::shared_mutex> lock(stageMutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            lock.lock();
            noteMainThreadWait(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }

        return lock;
    }

    std::shared_lock<std::shared_mutex> lockShared()
    {
        if (!onMainThread()) {
            return std::shared_lock<std::shared_mutex>(stageMutex);
        }
        std::shared_lock<std::shared_mutex> lock(stageMutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            lock.lock();
            noteMainThreadWait(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }

        return lock;
    }

    static bool onMainThread()
    {
        const QCoreApplication* app = QCoreApplication::instance();

        return app && (QThread::currentThread() == app->thread());
    }

    // The main thread's blocking waits, for stageMutex and for the render thread. Main thread only.
    double mainThreadWaitMs = 0.;
    double mainThreadWaitMaxMs = 0.;

    void noteMainThreadWait(double ms)
    {
        mainThreadWaitMs += ms;
        mainThreadWaitMaxMs = std::max(mainThreadWaitMaxMs, ms);
    }
    // Created by the first sync and kept for the renderer's life: the engine binds the first
    // stage it renders for good (v26.08 usdImagingGL/engine.cpp, PrepareBatch populates once).
    std::unique_ptr<SceneStage> sceneStage;
    // The same object, readable without the lock by those who only queue load requests.
    std::atomic<SceneStage*> loadStage { nullptr };
    // Load requests made before the first sync made the stage, handed to it then. The mutex also
    // orders them against loadStage being set, so that none falls between.
    std::mutex earlyLoadsMutex;
    std::vector<SceneDrawLoadRequest> earlyLoads;
    // The faces each committed load brought in, by the path it loaded. Load thread.
    std::map<SdfPath, U64> facesByLoad;
    // The stage's edit count facesByLoad was last checked against.
    U64 facesEditCount = 0;
    std::atomic<U64> loadedFaces { 0 };
    // 0 for none.
    std::atomic<U64> loadFaceLimit { 0 };
    std::atomic<int> loadHold { SceneViewportRenderer::eLoadHoldNone };

    // The load thread. Some chunks wait for the budget to know those before, so that what a long
    // load holds back shows while it goes on; past kLoadPaceMs a chunk goes on anyway. Waiting at
    // every chunk recounted the stage and changed what Storm draws once per chunk.
    void paceToBudget()
    {
        const U64 target = stageLoadEditCount;
        // A service asks once for the overridden follow-ups and once for the others.
        if (target == pacedLoadEdits) {
            return;
        }
        pacedLoadEdits = target;
        if (!SceneViewBudget::loadChunkWaits(++pacedChunks)) {
            return;
        }
        const U64 serial = loadPaceSerial;
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kLoadPaceMs);
        while (budgetHolding && (budgetCoveredLoadEdits < target) && !loadPaceQuit && (loadPaceSerial == serial)
               && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    // Load thread: the follow-up chunks paced since the loads last ran out, and the load edits
    // the last of them was paced at.
    U64 pacedChunks = 0;
    U64 pacedLoadEdits = 0;

    bool admitChunk(bool overridden)
    {
        paceToBudget();
        const U64 limit = loadFaceLimit;
        if (!overridden && (limit != 0) && (loadedFaces >= limit)) {
            loadHold = SceneViewportRenderer::eLoadHoldBudget;

            return false;
        }
        if (systemMemoryLow()) {
            loadHold = SceneViewportRenderer::eLoadHoldMemory;

            return false;
        }
        loadHold = SceneViewportRenderer::eLoadHoldNone;

        return true;
    }
    // The stage's load rules as its last load commit left them, for saving without the stage lock.
    std::mutex loadRulesMutex;
    SceneLoadRules loadRules;
    bool loadRulesMade = false;
    SceneWriteBarrier::ParticipantId participant = 0;

    // With the stage lock held exclusively, which also orders the writes of loadRulesMade.
    void publishLoadRules()
    {
        SceneLoadRules rules;
        for (const std::pair<SdfPath, UsdStageLoadRules::Rule>& rule : sceneStage->getStage()->GetLoadRules().GetRules()) {
            SceneLoadRuleEnum saved = eSceneLoadRuleNone;
            if (rule.second == UsdStageLoadRules::AllRule) {
                saved = eSceneLoadRuleAll;
            } else if (rule.second == UsdStageLoadRules::OnlyRule) {
                saved = eSceneLoadRuleOnly;
            } else if (rule.first.IsAbsoluteRootPath()) {
                continue;
            }
            rules[rule.first.GetString()] = saved;
        }
        std::lock_guard<std::mutex> lock(loadRulesMutex);
        loadRules.swap(rules);
        loadRulesMade = true;
    }

    // Written by sync on whichever thread runs it, read by the main thread.
    std::atomic<bool> shown;
    std::atomic<U64> stageEditCount { 0 };
    std::atomic<U64> stageLoadEditCount { 0 };
    // What serviceStageLoads() evaluates a batch's scene with. Under loadSetMutex too: the load
    // set the stage last committed, what the next sync's payload was evaluated for, and what the
    // payload on the stage was evaluated for. A null reach is for nothing in particular, and for
    // the stage's payload, one any load change may alter.
    std::mutex loadSetMutex;
    SceneViewportRenderer::LoadSetEvaluator loadSetEvaluator;
    SceneViewportRenderer::LoadSetCommitted loadSetCommitted;
    std::atomic<U64> committedLoadSetHash { SceneLoadSet::none().getHash() };
    SceneLoadSetPtr committedLoadSet = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
    SceneLoadSetPtr syncLoadSet;
    SceneLoadReachPtr syncReach;
    SceneLoadSetPtr shownLoadSet;
    SceneLoadReachPtr shownReach = std::make_shared<SceneLoadReach>();
    std::atomic<U64> stageSyncSerial { 0 };
    // The counts the engine last took in, by whichever render.
    std::atomic<U64> absorbedEditCount { 0 };
    std::atomic<U64> absorbedLoadEditCount { 0 };
    std::atomic<std::size_t> absorbedParamsKey { 0 };

    // Draw state deltas from the main thread, queued because applying one sends Hydra notices that
    // it must not wait for. drawRules is what a filter on a new engine starts from. drawMutex is
    // never held across a Hydra call, so the main thread's post cannot block on one.
    struct QueuedDrawDelta {
        SceneDrawDelta delta;
        std::size_t revealBatch;
        std::chrono::steady_clock::time_point startedAt;
    };
    mutable std::mutex drawMutex;
    std::vector<QueuedDrawDelta> drawQueue;
    DrawFilterStats drawStats;
    std::atomic<U64> drawPosted { 0 };
    std::atomic<U64> drawApplied { 0 };
    std::atomic<U64> drawAbsorbed { 0 };
    // A reveal shows one step per presented image; drawRevealStepDue says that image has been seen.
    std::atomic<bool> drawRevealing { false };
    std::atomic<bool> drawRevealStepDue { true };
    std::size_t drawRevealBatch = 0;
    // A paced step is timed from its start to the end of the render that sent it to Hydra, which is
    // where its cost lands.
    SceneRevealPacer drawRevealPacer { kRevealTargetMs };
    // A frame in which rprims entered Hydra also rebuilt every draw batch, which says nothing of what
    // a step costs; these count such entries as of the last render's end and of the step's frame.
    unsigned long long drawInsertsRendered = 0;
    unsigned long long drawRevealStepInserts = 0;
    bool drawRevealStepTimed = false;
    std::size_t drawRevealStepPrims = 0;
    std::chrono::steady_clock::time_point drawRevealStepStart;
    unsigned long long drawRevealSteps = 0;
    // A Storm filter admits its geometry a batch a presented image, timed and paced as reveal steps
    // are, which it never takes meanwhile; the rows come nearest first, as the stand-in's worker
    // orders them for the view the camera last rested at.
    std::atomic<bool> drawFilling { false };
    // Only frames shown one after another take the batches in, as each waits for the last to be
    // presented: a render its caller waits out (render()) draws everything there is.
    bool fillPaced = true;
    std::atomic<std::size_t> fillAdmitted { 0 };
    std::atomic<std::size_t> fillPending { 0 };
    std::atomic<std::size_t> fillFixedBatch { 0 };
    std::atomic<double> fillBudgetMs { kRevealTargetMs };
    double fillPacerBudgetMs = kRevealTargetMs;
    bool drawFillStep = false;
    // A load landing in the step's frame adds prims of its own to what the frame cost.
    unsigned long long drawFillStepLoads = 0;
    SceneDrawFilter::Order fillOrder;
    std::shared_ptr<const std::vector<std::string>> fillOrderRows;
    bool fillOrderViewSet = false;
    GfMatrix4d fillOrderView;
    int fillOrderWidth = 0;
    int fillOrderHeight = 0;
    std::uint64_t textureBatchBytes = kFillTextureBatchStartBytes;
    std::uint64_t texturesStreamedBytes = 0;
    std::chrono::steady_clock::time_point texturesStreamedAt;
    // The stand-in's boxes of the rows with prims still to come, made on the render thread from the
    // list and the admissions they were made for.
    mutable std::mutex fillBoxMutex;
    SceneDrawBoxes::ListPtr fillBoxList;
    SceneDrawBoxes::ListPtr fillBoxSource;
    std::size_t fillBoxAdmitted = 0;
    std::atomic<bool> fillBoxesShown { false };
    // When the user last moved the camera, as steady clock ticks.
    std::atomic<long long> cameraMovedAt { 0 };
    // Background frames take the reveal steps then, so a render the main thread waits for takes none.
    std::atomic<bool> backgroundFramesUsed { false };
    SceneDrawFilter::Rules drawRules;
    // Held by the thread taking draw deltas in while it changes drawRules and drawRulesVersion, and
    // by any other that reads them: the guides are built on the main thread while frames render.
    mutable std::mutex rulesMutex;
    SceneDrawFilter::WeakPtr drawFilter;
    // The engine's render index, which its texture budget filter is found by; empty without one.
    std::string engineInstanceId;
    // Set by the render thread after a render, read by the main thread to ask for the frames that
    // bring the held textures in.
    std::atomic<bool> texturesOwed { false };
    // Set when live paint for the engine's held textures arrives, for the next frame to write.
    std::atomic<bool> livePatchesOwed { false };
    // Set by requestLivePaintWarm() for the next frame to do what the first live paint delivery would
    // do first; warmDone once a frame did.
    std::atomic<bool> warmOwed { false };
    std::atomic<bool> warmDone { false };
    // The frames rendered last, oldest first, and the one rendering; under frameTimesMutex.
    mutable std::mutex frameTimesMutex;
    std::deque<SceneViewportRenderer::FrameTimes> frameTimes;
    SceneViewportRenderer::FrameTimes frameNow;
    std::atomic<quint64> livePatchUploads { 0 };
    // The live paint deliveries written, composed on the device and in host memory.
    std::atomic<quint64> liveDeviceDeliveries { 0 };
    std::atomic<quint64> liveHostDeliveries { 0 };
    std::atomic<quint64> liveStrokeDeliveries { 0 };
    std::atomic<quint64> liveLastDeliveryWrittenAtNs { 0 };
    std::atomic<quint64> liveFinalSequence { 0 };
    std::atomic<quint64> liveFinalWrittenAtNs { 0 };
    std::atomic<quint64> liveLaidDeliveries { 0 };
    std::atomic<quint64> liveLaidFromNs { 0 };
    std::atomic<quint64> liveHostTexelsChanged { 0 };
    std::atomic<quint64> liveHostTexelsChangedAtNs { 0 };
    std::atomic<quint64> liveArrivals { 0 };
    // Written by the render thread only.
    std::atomic<quint64> liveArrivalsTaken { 0 };
    // Writes live paint into the engine's textures in this context; made and dropped under stageMutex.
    std::unique_ptr<LivePaintGl> livePaint;
    // The passes the last Storm frame ran, and whether the fill was complete when it began.
    std::atomic<int> lastFramePasses { 0 };
    std::atomic<bool> lastFrameFillComplete { false };
    // What the last frame drew, which is what a click picks from.
    SceneDrawBoxes::ListPtr drawnBoxList;
    // Cleared by the main thread when the selection changes, as the buffers colour the boxes
    // holding a selected prim.
    std::atomic<bool> boxColoursValid { false };
    std::atomic<bool> standInColoursValid { false };
    bool recordDrawnBoxes = false;
    std::vector<DrawnBox> drawnBoxes;
    // Whether the box worker was last given no rules for Render Everything, not drawRules.
    bool boxesBlanked = false;
    // Bumped with each change of drawRules, so the guides follow them.
    U64 drawRulesVersion = 0;
    GLuint boxProgram = 0;
    // The instanced boxes and markers of one box list, in the context that draws them.
    struct BoxBuffers {
        GLuint boxVao = 0;
        GLuint boxEdgeBuffer = 0;
        GLuint boxInstanceBuffer = 0;
        GLsizei boxInstances = 0;
        GLuint markerVao = 0;
        GLuint markerArmBuffer = 0;
        GLuint markerInstanceBuffer = 0;
        GLsizei markerInstances = 0;
        // The list the buffers hold, and which of its boxes hold a selected prim.
        SceneDrawBoxes::ListPtr uploaded;
        std::vector<bool> highlighted;
    };
    BoxBuffers boxBuffers;
    BoxBuffers standInBuffers;
    BoxBuffers fillBuffers;
    // What the last overlay pass drew of fillBoxList. Main thread.
    SceneDrawBoxes::ListPtr fillDrawnList;
    std::atomic<bool> fillColoursValid { false };
    std::atomic<int> boxesDrawn { 0 };
    std::atomic<int> markersDrawn { 0 };
    // The budget Storm's filter applies, whose budget boxes the frames draw.
    SceneDrawBoxes::BudgetPtr appliedBudget;
    // What the last frame drew budget boxes of, which is what a click picks from.
    SceneDrawBoxes::BudgetPtr drawnBudgetBoxes;
    std::atomic<int> budgetBoxes { SceneViewportRenderer::eBudgetBoxesBoxWire };
    std::atomic<bool> recordBudget { false };
    // Whether the last service had Storm's filter to take a budget, so one solved since owes a frame.
    std::atomic<bool> budgetServiceable { false };
    // Whether a budget is in place, so loads arriving are held for the next one.
    std::atomic<bool> budgetHolding { false };
    // The load edits whose prims no budget hold keeps back any more, which the next chunk waits for.
    std::atomic<U64> budgetCoveredLoadEdits { 0 };
    // Bumped to end a chunk's wait for the budget, as when the loads are cancelled.
    std::atomic<U64> loadPaceSerial { 0 };
    std::atomic<bool> loadPaceQuit { false };
    // What the stats last recorded, on the render thread.
    bool recordedBudget = false;
    U64 budgetApplies = 0;
    // Of the budget the render thread last refused, so each is counted once.
    U64 refusedBudgetSerial = 0;
    // From the end of the last apply until a frame renders with it, on the render thread.
    bool budgetFrameOwed = false;
    std::chrono::steady_clock::time_point budgetAppliedAt;
    U64 budgetFramesRendered = 0;
    mutable std::mutex budgetMutex;
    // Under budgetMutex.
    SceneViewBudget::Camera frameCamera;
    // When frameCamera last changed, and how many frames had rendered by then.
    std::chrono::steady_clock::time_point frameCameraAt;
    U64 frameCameraFrames = 0;
    SceneViewportRenderer::BudgetStats budgetStats;
    std::atomic<unsigned long long> frameCameraSerial { 0 };
    GLuint budgetBoxProgram = 0;
    // Edges, faces and marker arms.
    GLuint budgetBoxVaos[3] = { 0, 0, 0 };
    GLuint budgetBoxShapes[3] = { 0, 0, 0 };
    // The rows drawn from, and the one the next budget's go into over the frames it takes.
    GLuint budgetBoxRows[2] = { 0, 0 };
    int drawnRows = 0;
    SceneDrawBoxes::BudgetPtr uploadedBudgetBoxes;
    SceneDrawBoxes::BudgetPtr uploadingBudgetBoxes;
    std::size_t uploadingBytes = 0;
    std::atomic<bool> budgetBoxesUploading { false };
    // What loads brought in while the budget holds it back, boxed on the load thread by the path
    // each loaded, an empty list for one unloaded since. Under arrivalsMutex.
    std::mutex arrivalsMutex;
    std::vector<std::pair<SdfPath, std::vector<SceneDrawBoxes::Box>>> arrivals;
    struct HeldArrival {
        // A boxes request made after the stage it came in with, once stamped.
        U64 epoch = 0;
        bool stamped = false;
        std::vector<SceneDrawBoxes::Box> boxes;
    };
    // By the path each loaded. On the thread holding the engine.
    std::map<SdfPath, HeldArrival> heldArrivals;
    // The drawRulesVersion and stageEditCount heldArrivals were last checked against, and the
    // drawRules of that version. Written under rulesMutex, on the thread holding the engine alone.
    U64 heldRulesVersion = 0;
    U64 heldStageEditCount = 0;
    SceneDrawFilter::Rules heldRules;
    // The held count budgetStats was last given.
    std::size_t publishedHeld = 0;
    // Drawn as the budget's boxes are, until a budget solved with them in is applied. Under
    // budgetMutex.
    std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> heldBoxSet;
    // As budgetBoxRows and the rest, for heldBoxSet.
    GLuint heldBoxRows[2] = { 0, 0 };
    int drawnHeldRows = 0;
    std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> uploadedHeldBoxes;
    std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> uploadingHeldBoxes;
    std::size_t uploadingHeldBytes = 0;
    // Whether feedBoxes() feeds the stand-in's worker. Main thread.
    bool standInEnabled = false;
    // Which rows the stand-in's worker lists, read there.
    std::atomic<bool> standInByModel { true };
    // The drawRulesVersion the stand-in's worker was last given, if any.
    U64 standInRulesVersion = 0;
    bool standInRulesFed = false;
    std::atomic<int> standInBoxesDrawn { 0 };
    std::atomic<bool> everyLightHidden { false };
    StageNoticeCounter stageNotices;
    bool stageNoticesRegistered = false;
    const std::unique_ptr<SceneDrawTiming> drawTiming { SceneDrawTiming::enabledByEnvironment() ? new SceneDrawTiming : nullptr };

    // With drawTiming alone: from construction to destruction goes to the named span, in the
    // budget stats and the open timing record.
    class Span {
    public:
        Span(Implementation* imp,
             const char* name)
            : _imp(imp->drawTiming ? imp : nullptr)
            , _name(name)
            , _start(_imp ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point())
        {
        }

        ~Span()
        {
            if (_imp) {
                _imp->noteSpan(_name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _start).count());
            }
        }

        Span(const Span&) = delete;
        Span& operator=(const Span&) = delete;

    private:
        Implementation* _imp;
        const char* _name;
        std::chrono::steady_clock::time_point _start;
    };

    void noteSpan(const char* name,
                  double ms)
    {
        drawTiming->addSpan(name, ms);
        std::lock_guard<std::mutex> lock(budgetMutex);
        SceneViewportRenderer::BudgetStats::Span& span = budgetStats.spans[name];
        span.lastMs = ms;
        span.maxMs = (std::max)(span.maxMs, ms);
        span.totalMs += ms;
        ++span.count;
    }

    std::atomic<bool> zUp;
    std::atomic<double> metersPerUnit;
    std::atomic<double> timeCodesPerSecond;
    std::atomic<double> frame;
    std::atomic<double> framesPerSecond;
    std::atomic<bool> stageHeld { false };

    // Main thread only.
    DrawModeEnum drawMode = eDrawModeShaded;
    bool showGrid = true;
    bool showGuides = true;
    bool showProxy = true;
    bool showRender = true;
    bool showGuidePurpose = true;
    LightingModeEnum lightingMode = eLightingModeAuto;
    // Whether the stage's lights lit the last frame rendered; written by the render thread.
    std::atomic<bool> sceneLit { false };
    FreeCamera freeCamera;
    ClipPlanes clipPlanes;
    // Read by the threads that work out the first framing.
    std::atomic<bool> framedOnce { false };
    std::string lookThrough;
    // The transform the camera at lookThroughOverridePath is drawn with instead of its prim's.
    std::string lookThroughOverridePath;
    GfMatrix4d lookThroughOverride = GfMatrix4d(1.);
    // The selected prims, the current one last.
    std::vector<std::string> selected;
    // engineSelection's valid paths, which the selection pass draws, and whether the engine has yet
    // to be given them. Touched only by whichever thread holds the engine.
    SdfPathVector selectedPaths;
    bool selectedPathsChanged = true;
    // Whether the engine renders through a scene camera rather than a free one. Touched only by
    // whichever thread holds the engine.
    bool engineThroughCamera = false;
    // The componentHighlight applySelection() last gave the engine. Touched only by whichever
    // thread holds the engine.
    bool componentHighlightApplied = false;
    // highlightPosted as of the last applySelection(). Storm draws a component or display
    // highlight into its colour AOV, so unlike a prim selection a change of one leaves neither the
    // AOVs to grade again nor a kept image. Touched only by whichever thread holds the engine.
    U64 highlightApplied = 0;
    using EnginePtr = std::unique_ptr<SelectionEngine, EngineLifecycle::Deleter<SelectionEngine>>;
    EnginePtr engine;
    // Engines let go of while another thread was inside an engine lifecycle section: deleting one
    // would wait for that thread, which may be ending a delegate's session, and a paint may wait
    // for this one. Each goes once a section can be entered without waiting, or when the context
    // they were built in goes. Under stageMutex, in the engine's GL context.
    std::vector<EnginePtr> retiredEngines;
    // retiredEngines.size(), for any thread.
    std::atomic<std::size_t> retiredCount { 0 };
    // Set while the engine is owed but was not built, another thread being inside a section, and
    // how many builds in a row were turned away so.
    std::atomic<bool> engineDeferred { false };
    std::atomic<U64> engineDeferrals { 0 };
    EngineLifecycle::TryWaiter engineWaiter;
    // Whether the last paint or pick went without the StormGLSection it tried for.
    std::atomic<bool> stormSectionBusy { false };
    std::atomic<bool> engineHeld { false };
    std::atomic<U64> engineCount { 0 };
    // What the engine has yet to be told is selected: the main thread sets it without waiting for
    // whichever thread holds the engine.
    std::mutex engineSelectionMutex;
    std::vector<std::string> engineSelection;
    // While componentHighlight is set, the engine highlights these edges and faces, by prim path,
    // instead of the selected prims.
    bool componentHighlight = false;
    std::vector<std::pair<std::string, std::vector<int>>> highlightEdges;
    std::vector<std::pair<std::string, std::vector<int>>> highlightFaces;
    // Highlighted whichever of the two applies, by prim path.
    std::vector<std::pair<std::string, std::vector<GeoIndex>>> displayPoints;
    std::vector<std::pair<std::string, std::vector<GeoIndex>>> displayFaces;
    // Counts the changes of either highlight, under engineSelectionMutex.
    U64 highlightPosted = 0;
    // Counts the changes of displayPoints and displayFaces.
    std::atomic<U64> displayPosted { 0 };
    // displayPoints and displayFaces in world space, as of displayPosted, the stage's version and
    // the time: resolved by whichever draw holds stageMutex, so that one without it, as a threaded
    // frame's overlays are, still draws them. Under displayResolvedMutex.
    struct DisplayResolved {
        bool valid = false;
        U64 posted = 0;
        const void* stage = nullptr;
        U64 editCount = 0;
        U64 loadEditCount = 0;
        U64 previewGeneration = 0;
        double time = 0.;
        std::vector<GfVec3d> points;
        // Each face's corners, one face after the other; counts holds how many each has.
        std::vector<GfVec3d> corners;
        std::vector<int> counts;
    };
    std::mutex displayResolvedMutex;
    DisplayResolved displayResolved;
    // Storm draws a mesh's selected points only in its points repr, so the shaded and wireframe
    // modes would show none of displayPoints, and it lights its selection colour, so a face lit
    // black shows none of displayFaces: both are drawn over the frame instead.
    std::atomic<bool> hasDisplayHighlight { false };
    // What a click would pick under the pointer, set by the main thread and drawn by whichever
    // thread draws the overlays: a shape in world space, or a prim whose bounds a draw holding
    // stageMutex resolves into hoverBound. Under hoverMutex.
    mutable std::mutex hoverMutex;
    SceneHoverShape hoverShape;
    std::string hoverPrim;
    U64 hoverPosted = 0;
    struct HoverBound {
        bool valid = false;
        U64 posted = 0;
        const void* stage = nullptr;
        U64 editCount = 0;
        U64 loadEditCount = 0;
        U64 previewGeneration = 0;
        double time = 0.;
        std::vector<std::array<double, 3>> segments;
    };
    HoverBound hoverBound;
    std::atomic<bool> hasHover { false };
    std::atomic<bool> engineSelectionDirty { false };
    // A selection change leaves the view and the stage as they were, so these counts are what
    // asks for the frame that tints it: posted by the main thread, applied with engineSelection,
    // absorbed by the render that drew the selection pass.
    std::atomic<U64> selectionPosted { 0 };
    std::atomic<U64> selectionApplied { 0 };
    std::atomic<U64> selectionAbsorbed { 0 };

    // Another delegate than Storm renders on the refinement's own thread.
    bool takesBackgroundFrames() const
    {
        if (stageHeld || !shown || !loadStage.load() || !getRendererErrorCopy().empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(rendererIdMutex);

        return rendererId == kRenderDelegateStormId;
    }
    // The renderer chosen, a delegate's id or kRenderDelegateSceneDefaultId; the delegate the
    // next engine is made with, the chosen one or the one the stage's render settings prim names;
    // and why it could not be, if it could not.
    std::string rendererChoice = kRenderDelegateStormId;
    std::string rendererId = kRenderDelegateStormId;
    // Written under stageMutex and this, so that the main thread reads them with neither while the
    // render thread switches renderers.
    mutable std::mutex rendererIdMutex;
    mutable std::mutex rendererErrorMutex;
    std::string rendererError;
    // Why the refinement's delegate is not rendering now, from its status: unlike rendererError it
    // does not stop the refinement, which tries the delegate again at the next edit.
    std::string refineError;
    // Why the camera looked through is not the one rendered from; written by the render path and
    // read by paintGL under rendererErrorMutex.
    mutable std::string cameraWarning;
    // Why the last render threw, until a paint takes it.
    std::string renderError;
    // Whether the last render that kept its renderer found Scene Default naming another.
    std::atomic<bool> rendererSwitchPending { false };
    // The stage's active render settings prim as of an edit count: its path, empty without one,
    // and the renderer it names, Storm's without one. Then the prim's settings for a renderer at
    // a time. All need stageMutex.
    bool scenePrimValid = false;
    U64 scenePrimEditCount = 0;
    SdfPath scenePrimPath;
    SdfPathVector sceneDomeLights;
    std::string sceneRenderer = kRenderDelegateStormId;
    bool sceneSettingsValid = false;
    U64 sceneSettingsEditCount = 0;
    std::string sceneSettingsRenderer;
    double sceneSettingsTime = 0.;
    RenderSettingsPrim::Values sceneSettings;
    // The prim's settings the Storm engine numbered stormSettingsEngine was last given.
    RenderSettingsPrim::Values stormSettings;
    U64 stormSettingsEngine = 0;

    // What a background frame draws, copied on the thread that owns these settings, and what it left.
    struct BackgroundFrame {
        int width = 0;
        int height = 0;
        HydraRender::EngineCamera camera;
        UsdImagingGLRenderParams params;
        LightingModeEnum lightingMode = eLightingModeAuto;
        OCIO_NAMESPACE::ConstProcessorRcPtr displayProcessor;
        double gain = 1.;
        double gamma = 1.;
        float background[3] = { 0.f, 0.f, 0.f };

        // True while the fbo holds this frame's image and nothing has drawn over it.
        bool imageKept = false;
        // Prepared to grade the engine's last render again and tint it, rendering nothing.
        bool tintOnly = false;
        unsigned int fbo = 0;
        // selectionApplied when the frame drew its selection pass: a kept image tinted for another
        // selection is not this one's.
        U64 selection = 0;
        U64 editCount = 0;
        U64 loadEditCount = 0;
        U64 previewGeneration = 0;
        // backgroundStops and backgroundCancels when the frame was prepared.
        U64 stops = 0;
        U64 cancels = 0;
    };
    BackgroundFrame backgroundFrame;
    // Main thread: the view of the last background frame prepared, which the render thread's copy
    // in backgroundFrame is not, as it is read and changed while that frame runs.
    struct BackgroundView {
        bool valid = false;
        int width = 0;
        int height = 0;
        GfMatrix4d viewMatrix;
        GfMatrix4d projection;
        UsdImagingGLRenderParams params;
        LightingModeEnum lightingMode = eLightingModeAuto;
        OCIO_NAMESPACE::ConstProcessorRcPtr displayProcessor;
        double gain = 1.;
        double gamma = 1.;
        float background[3] = { 0.f, 0.f, 0.f };

        bool operator==(const BackgroundView& other) const
        {
            return valid && other.valid && (width == other.width) && (height == other.height) && (viewMatrix == other.viewMatrix)
                && (projection == other.projection) && (params == other.params) && (lightingMode == other.lightingMode)
                && (displayProcessor == other.displayProcessor) && (gain == other.gain) && (gamma == other.gamma)
                && std::equal(background, background + 3, other.background);
        }
    };
    BackgroundView backgroundView;

    // What the engine's colour and depth AOVs hold: the converged render that left them. A pick
    // renders into its own task's buffers and the selection pass into the selection's, so only a
    // render, another engine or another buffer size changes them, and a frame owed only to a
    // selection change can grade them again and draw the selection over them.
    struct AovFrame {
        bool valid = false;
        U64 engine = 0;
        int width = 0;
        int height = 0;
        GfMatrix4d viewMatrix;
        GfMatrix4d projection;
        UsdImagingGLRenderParams params;
        U64 editCount = 0;
        U64 loadEditCount = 0;
        U64 previewGeneration = 0;
        U64 drawApplied = 0;
    };
    AovFrame aovFrame;

    // What a traversal of the stage found, as of an edit count. The threads that change the stage
    // publish it before anyone is told of the change, and nothing else traverses, so no frame or
    // menu on the main thread walks a large stage.
    struct StageSummary {
        // The sum of the stage's edit and load edit counts.
        U64 editCount = 0;
        U64 stageEditCount = 0;
        U64 loadSetApplyCount = 0;
        const UsdStage* stage = nullptr;
        SceneGuides::GuideScan scan;
        bool hasLights = false;
        std::vector<SdfPath> cameras;
        std::vector<std::string> cameraPaths;
    };
    mutable std::mutex summaryMutex;
    std::shared_ptr<const StageSummary> stageSummary;
    // Serializes the threads that refresh the summary: each builds on the one before.
    std::mutex summaryRefreshMutex;
    // Where a stage camera turns about. Kept from the last time the scene's bounds were worked
    // out: a heuristic, not worth a walk of the stage for each pose a drag asks for.
    GfRange3d pivotBounds;

    // The guides as of a summary and a time: need stageMutex.
    std::shared_ptr<const StageSummary> guidesSummary;
    std::vector<SceneGuides::Guide> guides;
    bool guidesValid = false;
    U64 guidesRulesVersion = 0;
    double guidesTimeCode = 0.;
    double guidesLength = 0.;
    std::uint64_t guidesVolumeGeneration = 0;
    std::atomic<double> guideSize { 1. };
    std::vector<DrawnGuide> drawnGuides;
    bool recordDrawnGuides = false;
    // Main thread: what drawOverlays() last read of the stage, drawn again when it cannot read it.
    GfFrustum overlayFrustum;
    bool overlayFrustumSet = false;
    bool overlayThroughCamera = false;
    bool overlayHandlesShown = false;
    SceneGizmo::Frame overlayHandleFrame;
    bool overlayHandleSelection = false;
    // Indices into guides, unselected cameras, unselected lights and selected ones, without the
    // look-through camera's or unselected volumes'.
    std::vector<int> guideBatches[3];
    // Cleared by the main thread when the selection changes, whichever thread holds the engine.
    std::atomic<bool> guideBatchesValid { false };

    DisplayTransform displayTransform;
    // What the last render or background frame read from the camera looked through, under
    // cameraExposureMutex: the main thread reads it while the render thread may set it.
    mutable std::mutex cameraExposureMutex;
    CameraExposure cameraExposure;
    // displayTransform's display, view and look, null for the sRGB encoding.
    OCIO_NAMESPACE::ConstProcessorRcPtr displayProcessor;
    // The background as shown: the display transform of kBackgroundLinear, without the viewer's
    // gain and gamma, which act on rendered pixels only.
    float backgroundShown[3] = { kBackgroundSrgb, kBackgroundSrgb, kBackgroundSrgb };
    // The pass grading Storm's colour AOV onto the framebuffer (gradeFragmentShader()), GL objects
    // of the context of render(), and the processor it was made from. Only the thread holding the
    // engine touches them: a background frame grades with the processor it copied, not the one
    // the main thread may have set since.
    GLuint gradeProgram = 0;
    std::vector<GradeLut> gradeLuts;
    // The pass tinting the selection over what drawGrade() drew (kSelectionFragmentShader), a GL
    // object of the context of render(), and whether linking it failed, so that it is not retried.
    // Its uniforms are set once, when it is linked.
    GLuint selectionProgram = 0;
    bool selectionProgramFailed = false;
    OCIO_NAMESPACE::GpuShaderDescRcPtr gradeShader;
    bool gradeBuilt = false;
    OCIO_NAMESPACE::ConstProcessorRcPtr gradeProcessor;

    // The transform handles, if any, and the drag of one under way.
    bool hasHandles = false;
    TransformHandles handles;
    SceneTransform::ToolEnum transformTool = SceneTransform::eToolSelect;
    SceneTransform::SpaceEnum transformSpace = SceneTransform::eSpaceWorld;
    SceneTransform::PivotEnum transformPivot = SceneTransform::ePivotSelectionCentre;
    int highlightedHandle = SceneGizmo::kNoHandle;
    int dragHandle = SceneGizmo::kNoHandle;
    SceneGizmo::Frame dragFrame;
    GfVec2d dragPressPixel;
    // The ring's turn since the press, unwrapped across the moves of the drag.
    mutable SceneGizmo::RotateTrack dragRotateTrack;
    // The grid's spacing as drawn at the press, which grid snapping rounds to for the whole drag.
    double dragGridSpacing = 0.;
    // A drag of the selection's widget moves the prims as they were at the press; a drag of an
    // op's handles changes the op's values, the op's result placed by dragOpSpace and each other
    // target's by its own space.
    bool dragSelection = false;
    std::vector<SceneTransformPrim> dragPrims;
    // In Local space, each of dragPrims' own frame, about which it turns and stretches.
    std::vector<SceneGizmo::Frame> dragPrimFrames;
    GfMatrix4d dragOpSpace = GfMatrix4d(1.);
    std::vector<std::pair<std::string, GfMatrix4d>> dragOpTargets;
    double dragChange = 0.;
    double dragSecond = 0.;
    bool dragChanged = false;
    // The selection handles' options. persistentPaths is the selection when persistent was set;
    // detachedOrigin is taken from the first frame computed once detached.
    bool pivotMode = false;
    double handleScale = 1.;
    bool persistent = false;
    std::vector<std::string> persistentPaths;
    bool detached = false;
    mutable bool hasDetachedOrigin = false;
    mutable GfVec3d detachedOrigin = GfVec3d(0.);
    // The current prim's pivot moved by hand, in the prim's own space so that it follows it.
    std::string editedPivotPath;
    GfVec3d editedPivotLocal = GfVec3d(0.);
    // Handles on picked geometry components, set by the main thread. Their drag keeps its change
    // in atomics, as the drag edits a node rather than the stage and must not wait for the stage
    // lock that each sync of those edits takes.
    // The render thread reads these for the overlays; the frame is under componentHandlesMutex.
    std::atomic<bool> hasComponentHandles { false };
    mutable std::mutex componentHandlesMutex;
    SceneGizmo::Frame componentFrame;
    std::atomic<bool> componentPeak { false };
    bool dragComponents = false;
    std::atomic<double> componentDragChange { 0. };
    std::atomic<double> componentDragSecond { 0. };
    std::atomic<bool> componentDragChanged { false };
    // A geometry node's handle, set by the main thread like the component handles and under
    // geoHandlesMutex; its drag's change is kept in atomics for the same reason.
    std::atomic<bool> hasGeoHandles { false };
    mutable std::mutex geoHandlesMutex;
    SceneGizmo::Frame geoFrame;
    std::array<bool, SceneGizmo::kNumAllHandles> geoOffered {};
    std::array<bool, SceneGizmo::kNumAllHandles> geoPivotOffered {};
    std::array<bool, SceneGizmo::kNumAllHandles> geoReadOnly {};
    std::vector<std::vector<GfVec3d>> geoOutline;
    bool dragGeo = false;
    std::atomic<double> geoDragChange { 0. };
    std::atomic<double> geoDragSecond { 0. };
    // The serial after which a synced scene has the drag written; kNoPreviewClear while none is
    // awaited. Set on the main thread, read by sync.
    static const U64 kNoPreviewClear = ~U64(0);
    std::atomic<U64> previewClearAfter;

    // The progressive render of a delegate other than Storm, and what it was last told.
    mutable std::mutex refineListenerMutex;
    std::function<void()> refineListener;
    std::atomic<int> maxSamples { 0 };
    std::atomic<bool> renderEverything { false };
    // The delegate the refinement was last given; needs stageMutex held exclusively. A release
    // from the main thread, which holds no lock, asks the next render to forget it.
    std::string refineRenderer;
    std::atomic<bool> refineReleased { false };
    // The textures of its frames' colour, half-float, and window depth, which drawGrade() draws,
    // and the frame they hold: shared by every context sharing the one of render(), any of which
    // may draw them.
    GLuint refineTexture = 0;
    GLuint refineDepthTexture = 0;
    int refineWidth = 0;
    int refineHeight = 0;
    // The frame in the texture. Kept alive, so that a later frame cannot have its address, and not
    // told apart by its serial, which starts over with each delegate.
    std::shared_ptr<const HydraRender::ProgressiveRender::Frame> uploadedFrame;
    std::atomic<int> drawnSamples { -1 };
    std::atomic<double> uploadMs { -1. };
    std::atomic<int> uploadPixels { 0 };
    // How the last frame reached refineTexture: "interop:<hand-off path>" when its colour came
    // from the GPU through the GL hand-off, "upload" when from host memory; empty before one.
    std::string framePath;
#ifdef NATRON_HAVE_GPU
    // The hand-off of the Natron Utility renderer's GPU frames, the float texture it fills and the
    // pass that draws that into refineTexture: of the context of render(), made on first use.
    std::unique_ptr<UtilityViewerInterop> deviceUpload;
    GLuint deviceTexture = 0;
    GLuint deviceProgram = 0;
    int deviceWidth = 0;
    int deviceHeight = 0;
    // Set once the probe allows no hand-off path for the GL context: GPU frames go through the host until releaseGL().
    bool deviceColorUnsupported = false;
    // The fastest hand-off path the last probe found for the GL context, kept after the hand-off is released.
    std::string deviceBestPath;
    // Hand-offs that failed in a row for another reason. Past a few, GPU frames go through the host until releaseGL()
    // or until the runtime is recreated, which may well repair what failed.
    int deviceColorFailures = 0;
    std::uint64_t deviceColorFailedGeneration = 0;
    // Why the last GPU frame went through the host instead of the GL hand-off; empty when it did not.
    std::string deviceColorError;
#endif
    // Last, so that its worker, which reads the stage, is joined before the stage goes.
    std::unique_ptr<HydraRender::ProgressiveRender> progressive;

    Implementation()
        : shown(false)
        , zUp(false)
        , metersPerUnit(0.01)
        , timeCodesPerSecond(24.)
        , frame(0.)
        , framesPerSecond(24.)
        , previewClearAfter(kNoPreviewClear)
    {
        freeCamera.azimuth = 35.;
        freeCamera.elevation = 25.;
    }

    // The stage shown, null when none is. Needs stageMutex.
    UsdStageRefPtr currentStage() const
    {
        return (shown && sceneStage) ? sceneStage->getStage() : UsdStageRefPtr();
    }

    // Reads the stage's active render settings prim again after the stage is edited. Needs stageMutex.
    void refreshScenePrim()
    {
        const UsdStageRefPtr stage = currentStage();
        // A load can bring in a render settings prim as it does any other.
        const U64 editCount = sceneStage ? sceneStage->getEditCount() + sceneStage->getLoadEditCount() : 0;
        if (scenePrimValid && (scenePrimEditCount == editCount)) {
            return;
        }
        scenePrimValid = true;
        scenePrimEditCount = editCount;
        scenePrimPath = SdfPath();
        sceneDomeLights = RenderSettingsPrim::domeLights(stage);
        sceneRenderer = kRenderDelegateStormId;
        const UsdRenderSettings prim = stage ? RenderSettingsPrim::activePrim(stage, std::string(), nullptr) : UsdRenderSettings();
        if (!prim) {
            return;
        }
        scenePrimPath = prim.GetPath();
        std::string id;
        std::string error;
        if (!RenderSettingsPrim::rendererFor(prim.GetPrim(), &id, &error)) {
            // A renderer that is not installed is kept, so that the view says why it cannot render.
            const UsdAttribute attribute = prim.GetPrim().GetAttribute(TfToken(kRenderSettingsPrimRendererAttribute));
            TfToken token;
            if (attribute && attribute.Get(&token)) {
                id = token.GetString();
            }
        }
        if (!id.empty()) {
            sceneRenderer = id;
        }
    }

    // The delegate renders are made with: the one chosen, or for Scene Default the prim's. Needs stageMutex.
    std::string effectiveRenderer()
    {
        if (rendererChoice != kRenderDelegateSceneDefaultId) {
            return rendererChoice;
        }
        refreshScenePrim();

        return sceneRenderer;
    }

    // The active prim's settings for renderer at the time shown. Needs stageMutex.
    const RenderSettingsPrim::Values& sceneSettingsFor(const std::string& renderer)
    {
        refreshScenePrim();
        const double time = timeCode();
        if (sceneSettingsValid && (sceneSettingsEditCount == scenePrimEditCount) && (sceneSettingsRenderer == renderer) && (sceneSettingsTime == time)) {
            return sceneSettings;
        }
        sceneSettingsValid = true;
        sceneSettingsEditCount = scenePrimEditCount;
        sceneSettingsRenderer = renderer;
        sceneSettingsTime = time;
        sceneSettings.clear();
        const UsdStageRefPtr stage = currentStage();
        if (stage && !scenePrimPath.IsEmpty()) {
            sceneSettings = RenderSettingsPrim::settings(stage->GetPrimAtPath(scenePrimPath), renderer, UsdTimeCode(time));
        }
        RenderSettingsPrim::addDomeLightCameraVisibility(stage, sceneDomeLights, UsdTimeCode(time), &sceneSettings);

        return sceneSettings;
    }

    // Gives the Storm engine the active prim's settings for it, as a USDRender's engine has them.
    // Unlike that engine it is kept across a change: remaking it would resync the whole stage on
    // each edit, so a setting the prim stops authoring goes back to the delegate's default. Needs
    // stageMutex.
    void applyStormSettings()
    {
        const RenderSettingsPrim::Values& wanted = sceneSettingsFor(rendererId);
        const bool sameEngine = stormSettingsEngine == engineCount;

        if (sameEngine && (wanted == stormSettings)) {
            return;
        }
        if (sameEngine) {
            const UsdImagingGLRendererSettingsList declared = engine->GetRendererSettingsList();
            for (const std::pair<const std::string, VtValue>& setting : stormSettings) {
                if (wanted.count(setting.first)) {
                    continue;
                }
                const TfToken key(setting.first);
                VtValue value;
                for (const UsdImagingGLRendererSetting& d : declared) {
                    if (d.key == key) {
                        value = d.defValue;
                        break;
                    }
                }
                engine->SetRendererSetting(key, value);
            }
        }
        for (const std::pair<const std::string, VtValue>& setting : wanted) {
            engine->SetRendererSetting(TfToken(setting.first), setting.second);
        }
        // The display grade applies the look-through camera's exposure; Storm applying it too, as
        // it does when it renders through a scene camera, would apply it twice.
        engine->SetRendererSetting(HdRenderSettingsTokens->enableExposureCompensation, VtValue(false));
        stormSettings = wanted;
        stormSettingsEngine = engineCount;
    }

    /**
     * @brief Renders with renderer from the next render on. The Storm engine stays while another
     * delegate renders: it keeps queueing the stage's change notices, so going back to Storm
     * applies only the edits made since, where a new engine would populate the whole stage on the
     * main thread. Needs stageMutex.
     **/
    void switchRenderer(const std::string& renderer)
    {
        if (renderer == rendererId) {
            return;
        }
        {
            std::lock_guard<std::mutex> idLock(rendererIdMutex);
            rendererId = renderer;
        }
        setRendererErrorCopy(std::string());
        setRefineErrorCopy(std::string());
        setEngineDeferred(false);
        uploadedFrame.reset();
        // A return to Storm renders afresh rather than showing the image from before the switch.
        backgroundFrame.imageKept = false;
        aovFrame.valid = false;
        // The last delegate's refinement engine goes; another has its own default cap, and starts
        // refining.
        progressive->setRenderer(std::string());
        refineRenderer.clear();
        // The worker is sent draw changes only while a delegate other than Storm renders, so it
        // takes the rules Storm drew by when one starts.
        if (renderer != kRenderDelegateStormId) {
            progressive->setDrawRules(drawRules);
        }
    }

    // Needs stageMutex.
    void chooseRenderer(const std::string& id)
    {
        {
            std::lock_guard<std::mutex> idLock(rendererIdMutex);
            rendererChoice = id.empty() ? std::string(kRenderDelegateStormId) : id;
        }
        // The error is cleared even for the same id, so that choosing it again retries it.
        setRendererErrorCopy(std::string());
        setRefineErrorCopy(std::string());
        switchRenderer(effectiveRenderer());
    }

    std::shared_ptr<const StageSummary> getStageSummary() const
    {
        std::lock_guard<std::mutex> lock(summaryMutex);

        return stageSummary;
    }

    // Traverses the whole stage if it changed since the last summary other than by the loads
    // serviceLoads() commits, which updateStageSummaryForLoads() takes in instead. Needs stageMutex, shared
    // being enough: readers carry on meanwhile. True if it walked the stage.
    bool refreshStageSummary()
    {
        const std::lock_guard<std::mutex> refreshLock(summaryRefreshMutex);
        const UsdStageRefPtr stage = currentStage();
        std::shared_ptr<StageSummary> summary;

        if (stage) {
            const std::shared_ptr<const StageSummary> current = getStageSummary();
            const U64 stageEditCount = sceneStage->getEditCount();
            const U64 loadSetApplyCount = sceneStage->getLoadSetApplyCount();
            // A walk of a large stage for each chunk a load commits would hold up every frame.
            if (current && (current->stage == get_pointer(stage)) && (current->stageEditCount == stageEditCount) && (current->loadSetApplyCount == loadSetApplyCount)) {
                return false;
            }
            const Span span(this, "stageSummary");
            summary = std::make_shared<StageSummary>();
            // Loads compose prims too; both counts only grow, so their sum moves with either.
            summary->editCount = stageEditCount + sceneStage->getLoadEditCount();
            summary->stageEditCount = stageEditCount;
            summary->loadSetApplyCount = loadSetApplyCount;
            summary->stage = get_pointer(stage);
            summary->scan = SceneGuides::scanGuidesUnder(stage->GetPseudoRoot());
            finishStageSummary(stage, nullptr, summary.get());
        }
        // A volume's field files may now be other ones, or the same names in a new layer's context.
        if (volumeFiles) {
            volumeFiles->invalidate();
        }
        std::lock_guard<std::mutex> lock(summaryMutex);
        stageSummary = summary;

        return true;
    }

    // Updates the summary at and below the paths a load committed, taking stageMutex shared for
    // each, so that a frame waits for one path's walk at most.
    void updateStageSummaryForLoads(const SdfPathVector& changed)
    {
        if (changed.empty()) {
            return;
        }
        SdfPathVector paths = changed;
        std::sort(paths.begin(), paths.end());
        paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
        const Span span(this, "stageSummaryLoads");
        // Not under summaryRefreshMutex, which refreshStageSummary() takes with stageMutex held:
        // a summary published meanwhile is built on again instead.
        for (;;) {
            const std::shared_ptr<const StageSummary> current = getStageSummary();
            if (!current) {
                return;
            }
            const std::shared_ptr<StageSummary> summary = std::make_shared<StageSummary>(*current);
            const auto stale = [this, &summary](const UsdStageRefPtr& stage) {
                // Another stage, or an edit a full walk takes in, leaves nothing to update.
                return !stage || (get_pointer(stage) != summary->stage) || (sceneStage->getEditCount() != summary->stageEditCount) || (sceneStage->getLoadSetApplyCount() != summary->loadSetApplyCount);
            };
            SdfPath scanned;
            for (const SdfPath& path : paths) {
                if (!scanned.IsEmpty() && path.HasPrefix(scanned)) {
                    continue;
                }
                scanned = path;
                SceneWriteBarrier::ReadScope read;
                std::shared_lock<std::shared_mutex> lock = lockShared();
                const UsdStageRefPtr stage = currentStage();
                if (stale(stage)) {
                    return;
                }
                SceneGuides::replaceGuidesUnder(path, SceneGuides::scanGuidesUnder(stage->GetPrimAtPath(path)), &summary->scan);
            }
            SceneWriteBarrier::ReadScope read;
            std::shared_lock<std::shared_mutex> lock = lockShared();
            const UsdStageRefPtr stage = currentStage();
            if (stale(stage)) {
                return;
            }
            // A load committed since the paths were read counts already, its paths still to
            // come: at worst a frame is drawn with that chunk's guides missing.
            summary->editCount = summary->stageEditCount + sceneStage->getLoadEditCount();
            finishStageSummary(stage, current.get(), summary.get());
            // A loaded payload can bring in a volume's fields, or name its files in a new layer's context.
            if (volumeFiles) {
                volumeFiles->invalidate();
            }
            std::lock_guard<std::mutex> summaryLock(summaryMutex);
            if (stageSummary == current) {
                stageSummary = summary;

                return;
            }
        }
    }

    // Fills in what summary's scan implies. Orders the cameras by traversal again only when they
    // differ from those of previous. Needs stageMutex.
    static void finishStageSummary(const UsdStageRefPtr& stage,
                                   const StageSummary* previous,
                                   StageSummary* summary)
    {
        summary->hasLights = !summary->scan.lights.empty();
        summary->cameras.clear();
        for (const SceneGuides::GuidePrim& guidePrim : summary->scan.guidePrims) {
            if (guidePrim.kind == SceneGuides::eGuideKindCamera) {
                const UsdPrim prim = stage->GetPrimAtPath(guidePrim.path);
                if (prim && !prim.IsInstanceProxy()) {
                    summary->cameras.push_back(guidePrim.path);
                }
            }
        }
        if (previous && (previous->cameras == summary->cameras)) {
            summary->cameraPaths = previous->cameraPaths;

            return;
        }
        summary->cameraPaths.clear();
        for (const SdfPath& path : SceneGuides::sortInTraversalOrder(stage, summary->cameras)) {
            summary->cameraPaths.push_back(path.GetString());
        }
    }

    double guideLength() const
    {
        const double size = guideSize.load();

        return (size > 0.) ? size : 1.;
    }

    // The guides at the shown time, built again when the stage or the time changed. Needs
    // stageMutex.
    const std::vector<SceneGuides::Guide>& currentGuides()
    {
        const std::shared_ptr<const StageSummary> summary = getStageSummary();
        const double time = timeCode();
        const double length = guideLength();
        std::unique_lock<std::mutex> rulesLock(rulesMutex);
        const U64 rulesVersion = drawRulesVersion;
        // Before the build, so that a box landing during it builds them again.
        const std::uint64_t volumeGeneration = volumeFiles ? volumeFiles->generation() : 0;
        if (!guidesValid || (guidesSummary != summary) || (guidesTimeCode != time) || (guidesLength != length) || (guidesRulesVersion != rulesVersion) || (guidesVolumeGeneration != volumeGeneration)) {
            const UsdStageRefPtr stage = currentStage();
            guides.clear();
            if (stage && summary) {
                // A Hidden row takes its cameras' and lights' guides with it.
                std::vector<SceneGuides::GuidePrim> shown;
                shown.reserve(summary->scan.guidePrims.size());
                for (const SceneGuides::GuidePrim& prim : summary->scan.guidePrims) {
                    if (!SceneDrawFilter::isUnderHiddenRow(drawRules, prim.path)) {
                        shown.push_back(prim);
                    }
                }
                rulesLock.unlock();
                guides = SceneGuides::buildGuides(stage, shown, UsdTimeCode(time), length, volumeFiles.get());
            }
            guidesRulesVersion = rulesVersion;
            guidesVolumeGeneration = volumeGeneration;
            guidesSummary = summary;
            guidesTimeCode = time;
            guidesLength = length;
            guidesValid = true;
            guideBatchesValid = false;
        }

        return guides;
    }

    const std::vector<int>* currentGuideBatches()
    {
        return guideBatchesOf(currentGuides());
    }

    // The batches of guides as last built, without building them again.
    const std::vector<int>* guideBatchesOf(const std::vector<SceneGuides::Guide>& all)
    {
        if (!guideBatchesValid) {
            for (std::vector<int>& batch : guideBatches) {
                batch.clear();
            }
            for (int i = 0; i < (int)all.size(); ++i) {
                const SceneGuides::Guide& guide = all[i];
                if (guide.path == lookThrough) {
                    continue;
                }
                const bool selectedGuide = isSelected(guide.path);
                if ((guide.kind == SceneGuides::eGuideKindVolume) && !selectedGuide) {
                    continue;
                }
                const bool isCamera = (guide.kind == SceneGuides::eGuideKindCamera);
                guideBatches[selectedGuide ? 2 : (isCamera ? 0 : 1)].push_back(i);
            }
            guideBatchesValid = true;
        }

        return guideBatches;
    }

    bool isSelected(const std::string& path) const
    {
        return std::find(selected.begin(), selected.end(), path) != selected.end();
    }

    // Whether the shaded mode is lit by the stage's lights.
    bool usesSceneLights()
    {
        return usesSceneLights(lightingMode);
    }

    bool usesSceneLights(LightingModeEnum mode)
    {
        switch (mode) {
        case eLightingModeAuto: {
            const std::shared_ptr<const StageSummary> summary = getStageSummary();

            return summary && summary->hasLights && !everyLightHidden;
        }
        case eLightingModeScene:
            return !everyLightHidden;
        case eLightingModeHeadlight:
            return false;
        }

        return false;
    }

    // Hydra holds no light of the stage once every one is under a Hidden row, and nothing lights
    // the scene then. A stage with no light at all stays dark under Scene Lights, as hiding a mesh
    // must not light it. The headlight is a light in the filter's input too, so only stage prims
    // count, or adding it would reverse this on the next pass. Needs stageMutex and the engine.
    bool hidesEveryLight() const
    {
        const SceneDrawFilter* filter = get_pointer(drawFilter);
        if (!filter || !filter->hidesLights()) {
            return false;
        }
        const std::shared_ptr<const StageSummary> summary = getStageSummary();
        const UsdStageRefPtr stage = currentStage();
        if (!summary || !summary->hasLights || !stage) {
            return false;
        }

        return !filter->hasDrawnLights([&stage](const SdfPath& light) {
            return bool(stage->GetPrimAtPath(light));
        });
    }

    // Needs stageMutex and the engine. The main thread reads the result for its render params,
    // and may touch neither the filter nor the stage.
    void refreshLightsHidden()
    {
        everyLightHidden = hidesEveryLight();
    }

    // The project frame mapped by seconds, as SceneOps::frameToTimeCode.
    double timeCode() const
    {
        const double fps = framesPerSecond.load();

        return (fps > 0.) ? (frame.load() * timeCodesPerSecond.load() / fps) : frame.load();
    }

    GfVec3d worldUp() const
    {
        return zUp ? GfVec3d(0., 0., 1.) : GfVec3d(0., 1., 0.);
    }

    GfVec3d pivot() const
    {
        return GfVec3d(freeCamera.pivot[0], freeCamera.pivot[1], freeCamera.pivot[2]);
    }

    // From the pivot towards the free camera's eye, unit length.
    GfVec3d eyeDirection() const
    {
        const double az = degreesToRadians(freeCamera.azimuth);
        const double el = degreesToRadians(freeCamera.elevation);
        const double ce = std::cos(el);

        if (zUp) {
            return GfVec3d(ce * std::sin(az), -ce * std::cos(az), std::sin(el));
        }

        return GfVec3d(ce * std::sin(az), std::sin(el), ce * std::cos(az));
    }

    bool isOrthographic() const
    {
        return freeCamera.viewMode != eViewModePerspective;
    }

    // The free camera's frame: back points from the pivot to the eye, up is the top of the view.
    // An orthographic view looks straight along its axis, with Top and Bottom upright as seen
    // from the front.
    void viewBasis(GfVec3d* back,
                   GfVec3d* up) const
    {
        const GfVec3d u = worldUp();
        // The axis the front view looks back along: +Z when Y is up, -Y when Z is.
        const GfVec3d front = zUp ? GfVec3d(0., -1., 0.) : GfVec3d(0., 0., 1.);
        const GfVec3d x(1., 0., 0.);

        *up = u;
        switch (freeCamera.viewMode) {
        case eViewModePerspective:
            *back = eyeDirection();
            break;
        case eViewModeFront:
            *back = front;
            break;
        case eViewModeBack:
            *back = -front;
            break;
        case eViewModeRight:
            *back = x;
            break;
        case eViewModeLeft:
            *back = -x;
            break;
        case eViewModeTop:
            *back = u;
            *up = -front;
            break;
        case eViewModeBottom:
            *back = -u;
            *up = front;
            break;
        }
    }

    /**
     * @brief The grid's line spacing in scene units: a power of ten metres, about a tenth to half
     * the eye's distance from the origin or the free camera's from its pivot, whichever is more.
     **/
    double computeGridSpacing(const GfVec3d& eye) const
    {
        const double mpu = (metersPerUnit.load() > 0.) ? metersPerUnit.load() : 0.01;
        const double distance = std::max(eye.GetLength(), freeCamera.distance);
        const double distanceMeters = std::max(distance * mpu, 1e-6);

        return std::pow(10., std::floor(std::log10(distanceMeters * 0.5))) / mpu;
    }

    // The free camera's eye, before an orthographic view backs it off.
    GfVec3d freeEye() const
    {
        GfVec3d back, up;

        viewBasis(&back, &up);

        return pivot() + back * std::max(freeCamera.distance, 1e-9);
    }

    void freeClipRange(double* nearClip,
                       double* farClip) const
    {
        const double distance = std::max(freeCamera.distance, 1e-9);

        if (clipPlanes.automatic) {
            *nearClip = distance * 0.01;
            *farClip = distance * 1000.;
        } else {
            *nearClip = clipPlanes.nearClip;
            *farClip = clipPlanes.farClip;
        }
    }

    // How far an orthographic view backs its eye off, so that what lies behind the eye of the
    // perspective view is still drawn; its clip distances are measured from the eye before that.
    double orthographicBackOff() const
    {
        return std::max(freeCamera.distance, 1e-9) * 500.;
    }

    // Needs stageMutex when looking through a camera.
    UsdGeomCamera lookThroughCamera() const
    {
        if (lookThrough.empty() || !SdfPath::IsValidPathString(lookThrough)) {
            return UsdGeomCamera();
        }
        const UsdStageRefPtr stage = currentStage();
        if (!stage) {
            return UsdGeomCamera();
        }
        UsdGeomCamera camera(stage->GetPrimAtPath(SdfPath(lookThrough)));

        return camera;
    }

    // Needs stageMutex.
    void readCameraExposure()
    {
        CameraExposure exposure;
        if (const UsdGeomCamera camera = lookThroughCamera()) {
            for (const UsdAttribute& attribute : { camera.GetExposureAttr(), camera.GetExposureTimeAttr(), camera.GetExposureIsoAttr(),
                                                   camera.GetExposureFStopAttr(), camera.GetExposureResponsivityAttr() }) {
                exposure.authored = exposure.authored || (attribute && attribute.HasAuthoredValue());
            }
            if (exposure.authored) {
                const double scale = camera.ComputeLinearExposureScale(UsdTimeCode(timeCode()));
                if (std::isfinite(scale) && (scale > 0.)) {
                    exposure.scale = scale;
                    exposure.stops = std::log2(scale);
                }
            }
        }
        std::lock_guard<std::mutex> l(cameraExposureMutex);
        cameraExposure = exposure;
    }

    CameraExposure getCameraExposure() const
    {
        std::lock_guard<std::mutex> l(cameraExposureMutex);

        return cameraExposure;
    }

    // What the grade multiplies rendered pixels by before the display transform.
    double gradeGain() const
    {
        return displayTransform.gain * (displayTransform.applyCameraExposure ? getCameraExposure().scale : 1.);
    }

    bool hasLookThroughOverride() const
    {
        return !lookThrough.empty() && (lookThroughOverridePath == lookThrough);
    }

    // The camera a delegate renders through: the one looked through, unless it is drawn from an
    // override, a transform its prim does not have, or renderableCamera() rejects it. Empty for
    // the free camera, with cameraWarning saying why when the camera was rejected. Needs stageMutex.
    SdfPath renderCameraPath() const
    {
        const UsdGeomCamera camera = lookThroughCamera();
        if (hasLookThroughOverride() || !camera) {
            setCameraWarningCopy(std::string());

            return SdfPath();
        }
        std::string error;
        if (!HydraRender::renderableCamera(camera.GetPrim().GetStage(), camera.GetPath(), &error)) {
            setCameraWarningCopy("Looking through " + camera.GetPath().GetString() + " failed: " + error + " Showing the free camera.");

            return SdfPath();
        }
        setCameraWarningCopy(std::string());

        return camera.GetPath();
    }

    // What a delegate renders through at width x height, as computeFrustum() frames it. Needs
    // stageMutex.
    HydraRender::EngineCamera engineCamera(int width,
                                           int height) const
    {
        HydraRender::EngineCamera camera;
        camera.camera = renderCameraPath();
        camera.fit = HydraRender::eFitModeVertical;
        camera.frustum = computeFrustum(width, height);
        camera.width = width;
        camera.height = height;

        return camera;
    }

    // The camera looked through at the shown time, drawn from the override when there is one.
    // Needs stageMutex.
    GfCamera lookThroughGfCamera(const UsdGeomCamera& camera) const
    {
        GfCamera gfCamera = camera.GetCamera(UsdTimeCode(timeCode()));

        if (hasLookThroughOverride()) {
            gfCamera.SetTransform(lookThroughOverride);
        }

        return gfCamera;
    }

    // Needs stageMutex.
    GfFrustum computeFrustum(int width,
                             int height) const
    {
        const double aspect = double(std::max(width, 1)) / double(std::max(height, 1));

        if (UsdGeomCamera camera = lookThroughCamera()) {
            GfCamera gfCamera = lookThroughGfCamera(camera);
            // Keeps the camera's vertical aperture, as usdview does without a camera mask; the
            // fit engineCamera() gives is the same.
            CameraUtilConformWindow(&gfCamera, CameraUtilMatchVertically, aspect);

            return gfCamera.GetFrustum();
        }

        const double distance = std::max(freeCamera.distance, 1e-9);
        GfVec3d back, up;
        viewBasis(&back, &up);
        double nearClip, farClip;
        freeClipRange(&nearClip, &farClip);
        GfFrustum frustum;
        if (!isOrthographic()) {
            GfMatrix4d view;
            view.SetLookAt(pivot() + back * distance, pivot(), up);
            frustum.SetPositionAndRotationFromMatrix(view.GetInverse());
            frustum.SetPerspective(freeCamera.fovY, aspect, nearClip, farClip);

            return frustum;
        }
        const double backOff = orthographicBackOff();
        GfMatrix4d view;
        view.SetLookAt(pivot() + back * (distance + backOff), pivot(), up);
        frustum.SetPositionAndRotationFromMatrix(view.GetInverse());
        const double halfHeight = distance * std::tan(degreesToRadians(freeCamera.fovY) * 0.5);
        const double nearDepth = clipPlanes.automatic ? backOff * 1e-3 : backOff + nearClip;
        frustum.SetOrthographic(-halfHeight * aspect, halfHeight * aspect, -halfHeight, halfHeight, nearDepth, backOff + farClip);

        return frustum;
    }

    UsdImagingGLRenderParams renderParams() const
    {
        UsdImagingGLRenderParams params;

        params.frame = UsdTimeCode(timeCode());
        // Transparent and scene-linear: drawGrade() grades what was rendered and puts it over the
        // background. Hydra's colour correction would grade premultiplied values, which a
        // transform that is not linear gets wrong wherever alpha is between 0 and 1.
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        // The selection is tinted after drawGrade(), from a pass of its own: Storm's highlight
        // misses translucent surfaces. Picked or highlighted points, edges and faces have no prim
        // of their own to draw there, so they take Storm's.
        params.highlight = componentHighlightApplied;
        params.showProxy = showProxy;
        params.showRender = showRender;
        const std::shared_ptr<SceneStageEditor> editor = getStageEditor();
        params.showGuides = showGuidePurpose || (editor && editor->showsGuidePurpose());
        params.enableSceneLights = sceneLit;
        switch (drawMode) {
        case eDrawModeUnshaded:
            params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
            params.enableLighting = false;
            break;
        case eDrawModeShaded:
            params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
            params.enableLighting = true;
            break;
        case eDrawModeWireframe:
            params.drawMode = UsdImagingGLDrawMode::DRAW_WIREFRAME;
            params.enableLighting = false;
            break;
        }

        return params;
    }

    // Needs stageMutex.
    void applySelection()
    {
        engineSelectionDirty = false;
        selectedPaths.clear();
        HdSelectionSharedPtr components = std::make_shared<HdSelection>();
        bool highlightChanged = false;
        {
            std::lock_guard<std::mutex> lock(engineSelectionMutex);
            selectionApplied = selectionPosted.load();
            highlightChanged = (highlightApplied != highlightPosted);
            highlightApplied = highlightPosted;
            componentHighlightApplied = componentHighlight;
            if (componentHighlight) {
                const auto add = [&components](const std::vector<std::pair<std::string, std::vector<int>>>& indices,
                                               bool edges) {
                    for (const std::pair<std::string, std::vector<int>>& prim : indices) {
                        if (!SdfPath::IsValidPathString(prim.first)) {
                            continue;
                        }
                        const VtIntArray array(prim.second.begin(), prim.second.end());
                        if (edges) {
                            components->AddEdges(HdSelection::HighlightModeSelect, SdfPath(prim.first), array);
                        } else {
                            components->AddElements(HdSelection::HighlightModeSelect, SdfPath(prim.first), array);
                        }
                    }
                };
                add(highlightEdges, true);
                add(highlightFaces, false);
            } else {
                for (const std::string& path : engineSelection) {
                    if (SdfPath::IsValidPathString(path)) {
                        selectedPaths.push_back(SdfPath(path));
                    }
                }
            }
        }
        selectedPathsChanged = true;
        {
            std::lock_guard<std::mutex> lock(engineSelectionMutex);
            componentHighlightApplied = componentHighlightApplied || !displayPoints.empty() || !displayFaces.empty();
            for (const std::pair<std::string, std::vector<GeoIndex>>& prim : displayPoints) {
                if (SdfPath::IsValidPathString(prim.first)) {
                    components->AddPoints(HdSelection::HighlightModeSelect, SdfPath(prim.first), hydraIndices(prim.second), GfVec4f(1.f, 0.6f, 0.f, 1.f));
                }
            }
            for (const std::pair<std::string, std::vector<GeoIndex>>& prim : displayFaces) {
                if (SdfPath::IsValidPathString(prim.first)) {
                    components->AddElements(HdSelection::HighlightModeSelect, SdfPath(prim.first), hydraIndices(prim.second));
                }
            }
        }
        engine->setComponentSelection(components);
        if (highlightChanged) {
            aovFrame.valid = false;
            backgroundFrame.imageKept = false;
        }
    }

    // Needs the GL context current, stageMutex and a StormGLSection, as the render that threw has
    // them. Hydra's state after an exception is unknown, so the engine goes and the next render
    // makes another.
    void discardFailedEngine(const std::string& what)
    {
        retireEngine();
        forgetEngineInstance();
        engineHeld = false;
        backgroundFrame.imageKept = false;
        aovFrame.valid = false;
        setRenderErrorCopy("The " + rendererId + " render failed: " + what);
    }

    void forgetEngineInstance()
    {
        engineInstanceId.clear();
        texturesOwed = false;
    }

    // Needs stageMutex and a current GL context, before the frame's first render.
    void streamTextures()
    {
        StormTextureBudget::sampleFreeVideoMemory();
        StormTextureBudget::StreamPace pace;
        pace.batchBytes = textureBatchBytes;
        SceneDrawFilter* filter = get_pointer(drawFilter);
        if (filter && filter->isFilling() && fillOrderRows) {
            pace.rows = fillOrderRows;
            pace.reached = filter->orderReached();
        }
        texturesStreamedAt = std::chrono::steady_clock::now();
        texturesStreamedBytes = StormTextureBudget::streamTextures(engineInstanceId, pace).bytes;
        frameNow.streamBytes += texturesStreamedBytes;
        frameNow.streamNs += steadyNs() - steadyNs(texturesStreamedAt);
        uploadLivePatches();
    }

    static quint64 steadyNs(std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now())
    {
        return (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
    }

    // On the render thread, around a frame's renders.
    void frameStarting()
    {
        frameNow = SceneViewportRenderer::FrameTimes();
        frameNow.startNs = steadyNs();
    }

    void frameEnded(int passes)
    {
        frameNow.endNs = steadyNs();
        frameNow.passes = passes;
        std::lock_guard<std::mutex> lock(frameTimesMutex);
        frameTimes.push_back(frameNow);
        while (frameTimes.size() > kFrameTimesKept) {
            frameTimes.pop_front();
        }
    }

    static constexpr std::size_t kFrameTimesKept = 128;

    // Needs stageMutex and a current GL context, between renders.
    void uploadLivePatches()
    {
        livePatchesOwed = false;
        QOpenGLContext* context = QOpenGLContext::currentContext();
        const auto loader = [context](const char* name) { return (void*)context->getProcAddress(name); };
        if (warmOwed.exchange(false)) {
            if (livePaint && context) {
                const quint64 before = steadyNs();
                livePaint->warm(loader);
                if (engine && RenderDelegates::isStorm(rendererId)) {
                    (void)livePaint->rewriteHeld(stormHeldLiveTextures(engine->GetHgi(), engineInstanceId));
                }
                frameNow.warmNs += steadyNs() - before;
            }
            warmDone = true;
        }
        if (!livePaint || !engine || !RenderDelegates::isStorm(rendererId)) {
            return;
        }
        // Read before the feed is looked at: a delivery is in the feed before its arrival is counted.
        const quint64 arrivals = liveArrivals.load(std::memory_order_acquire);
        if (context && livePaint->pending()) {
            const quint64 consumeStart = steadyNs();
            const LivePaintGl::ConsumeTimes split = livePaint->consumeTimes();
            const quint64 device = livePaint->deviceDeliveries();
            const quint64 host = livePaint->hostDeliveries();
            const quint64 ofStroke = livePaint->strokeDeliveries();
            const quint64 changed = livePaint->hostTexelsChanged();
            const quint64 laid = livePaint->laidDeliveries();
            livePaint->consume(stormLiveTextures(engine->GetHgi(), engineInstanceId), loader);
            liveDeviceDeliveries.fetch_add(livePaint->deviceDeliveries() - device, std::memory_order_relaxed);
            liveHostDeliveries.fetch_add(livePaint->hostDeliveries() - host, std::memory_order_relaxed);
            liveStrokeDeliveries.fetch_add(livePaint->strokeDeliveries() - ofStroke, std::memory_order_relaxed);
            liveHostTexelsChanged.fetch_add(livePaint->hostTexelsChanged() - changed, std::memory_order_relaxed);
            liveLaidDeliveries.fetch_add(livePaint->laidDeliveries() - laid, std::memory_order_relaxed);
            if (livePaint->laidFromNs() > liveLaidFromNs.load(std::memory_order_relaxed)) {
                liveLaidFromNs.store(livePaint->laidFromNs(), std::memory_order_relaxed);
            }
            if (const quint64 at = livePaint->lastDeliveryWrittenAtNs()) {
                liveLastDeliveryWrittenAtNs.store(at, std::memory_order_relaxed);
            }
            if (const quint64 at = livePaint->lastFinalWrittenAtNs()) {
                liveFinalWrittenAtNs.store(at, std::memory_order_relaxed);
                liveFinalSequence.store(livePaint->lastFinalSequence(), std::memory_order_relaxed);
            }
            if (const quint64 at = livePaint->hostTexelsChangedAtNs()) {
                liveHostTexelsChangedAtNs.store(at, std::memory_order_relaxed);
            }
            livePatchUploads.fetch_add(1, std::memory_order_relaxed);
            const LivePaintGl::ConsumeTimes after = livePaint->consumeTimes();
            frameNow.consumeNs += steadyNs() - consumeStart;
            frameNow.chooseNs += after.chooseNs - split.chooseNs;
            frameNow.importNs += after.importNs - split.importNs;
            frameNow.waitNs += after.waitNs - split.waitNs;
            frameNow.writeNs += after.writeNs - split.writeNs;
            frameNow.mipsNs += after.mipsNs - split.mipsNs;
            frameNow.deliveries += (livePaint->deviceDeliveries() - device) + (livePaint->hostDeliveries() - host);
        }
        // A delivery still in the feed, as one waiting for its compose, leaves the count as it was.
        if (context && !livePaint->pending() && (arrivals > liveArrivalsTaken.load(std::memory_order_relaxed))) {
            liveArrivalsTaken.store(arrivals, std::memory_order_relaxed);
        }
    }

    // After the renders of a frame that streamed textures: what they and the frame cost sizes the
    // next frame's batch.
    void paceTextures()
    {
        if (texturesStreamedBytes == 0) {
            return;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - texturesStreamedAt).count();
        const double budgetMs = fillBudgetMs;
        if (ms > budgetMs) {
            textureBatchBytes = (std::max)(kFillTextureBatchMinBytes, textureBatchBytes / 2);
        } else if (ms < 0.8 * budgetMs) {
            textureBatchBytes = (std::min)(kFillTextureBatchMaxBytes, textureBatchBytes + textureBatchBytes / 2);
        }
        texturesStreamedBytes = 0;
    }

    // Nothing above a paint catches what a delegate throws.
    void engineFailedToStart(const std::string& what)
    {
        setEngineDeferred(false);
        retireEngine();
        aovFrame.valid = false;
        forgetEngineInstance();
        engineHeld = false;
        setRendererErrorCopy("The renderer " + rendererId + " could not be started: " + what + ".");
    }

    void setEngineDeferred(bool deferred)
    {
        engineDeferred = deferred;
        if (deferred) {
            ++engineDeferrals;
        } else {
            engineDeferrals = 0;
            engineWaiter.setWaiting(false);
        }
    }

    // Needs the GL context current and stageMutex. False if there is nothing to draw. The engine
    // is made once per GL context and kept through every edit of the stage: it hears of them
    // through the stage's notices and updates on its next render.
    bool ensureEngine()
    {
        if (!currentStage()) {
            setEngineDeferred(false);

            return false;
        }
        if (engine) {
            if (engineSelectionDirty) {
                applySelection();
            }

            return true;
        }
        if (!getRendererErrorCopy().empty()) {
            setEngineDeferred(false);

            return false;
        }
        setRendererErrorCopy(RenderDelegates::unavailableMessage(rendererId));
        if (!getRendererErrorCopy().empty()) {
            setEngineDeferred(false);

            return false;
        }
        // Named even for Storm: with no id the engine takes the first delegate by priority that
        // loads, which need not be Storm.
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken(rendererId);
        std::string filterInstanceId;
        try {
            {
                TfErrorMark mark;
                const SceneDrawFilter::EngineScope scope;
                // Retired engines go first, in the same section; they need a StormGLSection to.
                const StormGLSection stormSection;
                SelectionEngine* built = nullptr;
                const bool entered = EngineLifecycle::tryRun([&]() {
                    setEngineDeferred(false);
                    retiredEngines.clear();
                    retiredCount = 0;
                    EngineLifecycle::registerAllSceneIndices();
                    built = new SelectionEngine(parameters);
                },
                                                             &engineWaiter);
                if (!entered) {
                    // The callers keep the last frame and try again later, without an error.
                    setEngineDeferred(true);

                    return false;
                }
                engine.reset(built);
                engineThroughCamera = false;
                filterInstanceId = scope.getInstanceId();
                applySelection();
                ++engineCount;
                ++engineConstructionCount;
                if (engine->GetCurrentRendererId() != parameters.rendererPluginId) {
                    std::string reasons;
                    for (TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
                        reasons += (reasons.empty() ? ": " : "; ") + it->GetCommentary();
                    }
                    mark.Clear();
                    retireEngine();
                    setRendererErrorCopy("The renderer " + rendererId + " could not be started" + reasons + ".");

                    return false;
                }
            }
            if (RenderDelegates::isStorm(rendererId)) {
                applyStormPtexBudget(engine->GetHgi());
            }
            // drawGrade() reads the colour AOV, and the depth AOV Storm keeps with it, in place of
            // Hydra's presentation.
            engine->SetRendererAov(HdAovTokens->color);
            engine->SetEnablePresentation(false);
            // Only the component highlight uses the engine's own highlight.
            engine->SetSelectionColor(GfVec4f(1.f, 0.8f, 0.1f, 1.f));
        } catch (const std::exception& e) {
            engineFailedToStart(e.what());

            return false;
        } catch (...) {
            engineFailedToStart("unknown exception");

            return false;
        }
        drawFilter = SceneDrawFilter::find(filterInstanceId);
        engineInstanceId = filterInstanceId;
        if (SceneDrawFilter* filter = get_pointer(drawFilter)) {
            filter->setAdmitting(fillPaced && RenderDelegates::isStorm(rendererId));
            filter->seedRules(drawRules);
        }
        fillOrder.reset();
        fillOrderRows.reset();
        fillOrderViewSet = false;
        engineHeld = true;

        return true;
    }

    std::string getRendererErrorCopy() const
    {
        std::lock_guard<std::mutex> lock(rendererErrorMutex);

        return rendererError;
    }

    void setRendererErrorCopy(const std::string& error)
    {
        std::lock_guard<std::mutex> lock(rendererErrorMutex);

        rendererError = error;
    }

    void setCameraWarningCopy(const std::string& warning) const
    {
        std::lock_guard<std::mutex> lock(rendererErrorMutex);

        if (cameraWarning != warning) {
            cameraWarning = warning;
        }
    }

    void setRefineErrorCopy(const std::string& error)
    {
        std::lock_guard<std::mutex> lock(rendererErrorMutex);

        refineError = error;
    }

    void setRenderErrorCopy(const std::string& error)
    {
        std::lock_guard<std::mutex> lock(rendererErrorMutex);

        renderError = error;
    }

    // Needs stageMutex and a current GL context. Lets the engine's GL objects go; no Hgi to collect
    // with, as the engine's own goes with it, collecting as it does.
    void dropEngine()
    {
        // With no engine to destroy, nothing waits for another thread's Storm work.
        if (engine || !retiredEngines.empty()) {
            StormGLSection section;

            retireEngine();
        }
        drawFilter = SceneDrawFilter::WeakPtr();
        forgetEngineInstance();
        drawRevealing = false;
        everyLightHidden = false;
        engineHeld = false;
        backgroundFrame.imageKept = false;
        aovFrame.valid = false;
    }

    /**
     * Needs stageMutex and the engine's GL context current. Moves the engine to retiredEngines and
     * deletes those if no other thread is inside an engine lifecycle section.
     **/
    void retireEngine()
    {
        if (engine) {
            retiredEngines.push_back(std::move(engine));
            retiredCount = retiredEngines.size();
        }
        (void)destroyRetiredEngines(false);
    }

    /**
     * Needs stageMutex and the engine's GL context current. Waits for another thread's section only
     * if wait is set, for a context about to go, whose engines cannot outlive it, and then must be
     * called outside any StormGLSection. False if some are left.
     **/
    bool destroyRetiredEngines(bool wait)
    {
        if (retiredEngines.empty()) {
            return true;
        }
        if (wait) {
            // This view no longer tries: a waiting entrant would hold back for its own waiter.
            engineWaiter.setWaiting(false);
            const EngineLifecycle::Section lifecycle;
            const StormGLSection section;
            retiredEngines.clear();
            retiredCount = 0;

            return true;
        }
        const StormGLSection section;
        const bool destroyed = EngineLifecycle::tryRun([this]() { retiredEngines.clear(); });
        retiredCount = retiredEngines.size();

        return destroyed;
    }

    // Needs stageMutex and a current GL context. Every GL object, the engine first. contextGoes as
    // for releaseEngineHeldGL().
    void releaseHeldGL(bool contextGoes)
    {
        releaseBoxesGL();
        releaseEngineHeldGL(contextGoes);
    }

    /**
     * Needs stageMutex and a current GL context. Every GL object but the overlays', the engine
     * first. Unless contextGoes, an engine whose deletion would wait for another thread's engine
     * lifecycle section is kept in retiredEngines. With contextGoes, outside any StormGLSection.
     **/
    void releaseEngineHeldGL(bool contextGoes)
    {
        dropEngine();
        if (livePaint) {
            livePaint->releaseGL();
        }
        if (contextGoes) {
            (void)destroyRetiredEngines(true);
        }
        releaseGrade();
        releaseSelectionTint();
        if (refineTexture) {
            glDeleteTextures(1, &refineTexture);
            glDeleteTextures(1, &refineDepthTexture);
            refineTexture = 0;
            refineDepthTexture = 0;
        }
        refineWidth = 0;
        refineHeight = 0;
        uploadedFrame.reset();
#ifdef NATRON_HAVE_GPU
        releaseDeviceColor();
        // A new GL context may well build a hand-off this one did not.
        deviceColorUnsupported = false;
        deviceBestPath.clear();
        deviceColorFailures = 0;
        deviceColorError.clear();
        if (progressive) {
            progressive->setDeviceColor(true);
        }
#endif
    }

    // Needs stageMutex.
    void noteStageAbsorbed(const UsdImagingGLRenderParams& params)
    {
        if (sceneStage) {
            absorbedEditCount = sceneStage->getEditCount();
            absorbedLoadEditCount = sceneStage->getLoadEditCount();
        }
        absorbedParamsKey = paramsKey(params);
        drawAbsorbed = drawApplied.load();
        selectionAbsorbed = selectionApplied.load();
        if (!stageNoticesRegistered && sceneStage && sceneStage->getStage()) {
            stageNoticesRegistered = true;
            TfNotice::Register(TfCreateWeakPtr(&stageNotices), &StageNoticeCounter::onObjectsChanged, UsdStageWeakPtr(sceneStage->getStage()));
        }
        refreshDrawStats();
    }

    // The render params a paint draws with, lit as the stage's summary says.
    UsdImagingGLRenderParams currentRenderParams()
    {
        UsdImagingGLRenderParams params = renderParams();

        params.enableSceneLights = usesSceneLights();

        return params;
    }

    // What of the params changes Storm's shaders or what it draws. Changing it costs a render
    // like a stage change does, the compiles taking seconds on a scene of many materials.
    static std::size_t paramsKey(const UsdImagingGLRenderParams& params)
    {
        std::size_t key = 0;
        const auto add = [&key](std::size_t value) { key ^= value + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2); };

        add(std::size_t(params.drawMode));
        add(params.enableLighting);
        add(params.enableSceneLights);
        add(params.showProxy);
        add(params.showRender);
        add(params.showGuides);
        add(params.highlight);
        add(params.colorCorrectionMode.Hash());
        add(params.ocioDisplay.Hash());
        add(params.ocioView.Hash());
        add(params.ocioColorSpace.Hash());

        return key;
    }

    // Needs stageMutex. Reads the filter, which only the thread holding the engine may touch.
    void refreshDrawStats()
    {
        SceneDrawFilter* filter = get_pointer(drawFilter);
        std::lock_guard<std::mutex> lock(drawMutex);
        drawStats.filterBound = (filter != nullptr);
        drawStats.revealing = drawRevealing;
        drawStats.revealBatch = drawRevealPacer.nextBatch();
        drawStats.revealFixedMs = drawRevealPacer.getFixedMs();
        drawStats.revealPerPrimUs = drawRevealPacer.getPerPrimMs() * 1000.;
        drawStats.revealSteps = drawRevealSteps;
        drawStats.ruleCount = drawRules.size();
        if (!filter) {
            return;
        }
        drawStats.inputAdded = filter->getInputAddedCount();
        drawStats.inputRemoved = filter->getInputRemovedCount();
        drawStats.inputDirtied = filter->getInputDirtiedCount();
        drawStats.hiddenSent = filter->getHiddenSentCount();
        drawStats.shownSent = filter->getShownSentCount();
        drawStats.visibilitySent = filter->getVisibilitySentCount();
        drawStats.heldInvisible = filter->getHeldInvisibleCount();
        drawStats.maskedInstances = filter->getMaskedInstanceCount();
        if (drawStats.inputAdded != 0) {
            // The harness compares this with its own wall clock, and the filter keeps a steady one.
            const auto sinceAdded = SceneDrawFilter::Clock::now() - filter->getLastInputAddedTime();
            const auto addedAt = std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(sinceAdded);
            drawStats.lastInputAddedEpochMs = std::chrono::duration_cast<std::chrono::milliseconds>(addedAt.time_since_epoch()).count();
        }
    }

    void noteCameraMoved()
    {
        cameraMovedAt = std::chrono::steady_clock::now().time_since_epoch().count();
    }

    bool yieldsToCamera() const
    {
        const long long movedAt = cameraMovedAt;

        return (movedAt != 0)
            && ((std::chrono::steady_clock::now().time_since_epoch().count() - movedAt)
                < std::chrono::steady_clock::duration(std::chrono::milliseconds(kRevealCameraYieldMs)).count());
    }

    // Needs stageMutex, the GL context current and an engine, between renders: the notices reach the
    // render index directly. A reveal step goes only into a frame, which is what shows it and what
    // its cost is timed by.
    void serviceDrawFilter(bool mayStep)
    {
        std::vector<QueuedDrawDelta> queued;
        U64 posted = 0;
        {
            std::lock_guard<std::mutex> lock(drawMutex);
            queued.swap(drawQueue);
            posted = drawPosted;
        }
        SceneDrawFilter* filter = get_pointer(drawFilter);
        SceneDrawTiming* timing = drawTiming.get();
        const U64 appliedBefore = drawApplied;
        unsigned long long hiddenBefore = 0;
        unsigned long long shownBefore = 0;
        if (timing && (!queued.empty() || (mayStep && filter && filter->isRevealing() && drawRevealStepDue))) {
            timing->applyStarting();
            if (filter) {
                hiddenBefore = filter->getHiddenSentCount();
                shownBefore = filter->getShownSentCount();
            }
        }
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        // One call for the lot, so a prim that several queued edits touch reaches Hydra once, or not
        // at all if it ends where it started.
        std::vector<const SceneDrawDelta*> deltas;
        deltas.reserve(queued.size());
        std::optional<Span> rulesSpan;
        if (!queued.empty()) {
            rulesSpan.emplace(this, "rules");
        }
        {
            std::lock_guard<std::mutex> rulesLock(rulesMutex);
            for (const QueuedDrawDelta& entry : queued) {
                SceneDrawFilter::applyToRules(entry.delta, &drawRules);
                drawRevealBatch = entry.revealBatch;
                deltas.push_back(&entry.delta);
            }
            if (!queued.empty()) {
                ++drawRulesVersion;
            }
        }
        // A delegate rendering everything draws every row, so no box stands in for one.
        const bool boxesBlank = renderEverything && (rendererId != kRenderDelegateStormId);
        if (boxes && (!queued.empty() || (boxesBlank != boxesBlanked))) {
            boxes->setRules(boxesBlank ? SceneDrawFilter::Rules() : drawRules);
            boxesBlanked = boxesBlank;
        }
        rulesSpan.reset();
        if (!queued.empty() && progressive && (rendererId != kRenderDelegateStormId)) {
            std::vector<SceneDrawDelta> forwarded;
            forwarded.reserve(queued.size());
            for (const QueuedDrawDelta& entry : queued) {
                forwarded.push_back(entry.delta);
            }
            progressive->applyDrawDeltas(forwarded);
        }
        if (!queued.empty()) {
            if (filter) {
                const Span span(this, "filterApply");
                filter->applyDeltas(deltas, drawRevealBatch);
            }
            drawRevealStepDue = true;
        }
        std::size_t stepped = 0;
        drawRevealStepTimed = false;
        if (mayStep && filter && filter->isRevealing() && !yieldsToCamera() && drawRevealStepDue.exchange(false)) {
            const bool paced = (drawRevealBatch == SceneViewportRenderer::kRevealPaced);
            const std::chrono::steady_clock::time_point stepStart = std::chrono::steady_clock::now();
            stepped = filter->stepReveal(paced ? drawRevealPacer.nextBatch() : drawRevealBatch,
                                         stepStart + std::chrono::milliseconds(kRevealStepDeadlineMs));
            ++drawRevealSteps;
            // A step the deadline cut short says nothing of what its prims cost.
            drawRevealStepTimed = paced && (stepped != 0) && !filter->wasStepCut();
            drawRevealStepPrims = stepped;
            drawRevealStepStart = stepStart;
            drawRevealStepInserts = drawInsertsRendered;
        }
        drawFillStep = false;
        if ((stepped == 0) && mayStep && filter && filter->isFilling() && !yieldsToCamera() && drawRevealStepDue.exchange(false)) {
            refreshFillOrder();
            const double budgetMs = fillBudgetMs;
            if (budgetMs != fillPacerBudgetMs) {
                drawRevealPacer = SceneRevealPacer(budgetMs);
                fillPacerBudgetMs = budgetMs;
            }
            const std::chrono::steady_clock::time_point stepStart = std::chrono::steady_clock::now();
            const std::size_t fixedBatch = fillFixedBatch;
            stepped = filter->admit(fillOrder, (fixedBatch != 0) ? fixedBatch : drawRevealPacer.nextBatch(), stepStart + std::chrono::milliseconds(kRevealStepDeadlineMs));
            ++drawRevealSteps;
            drawFillStep = (stepped != 0);
            drawFillStepLoads = filter->getInputAddedCount();
            drawRevealStepPrims = stepped;
            drawRevealStepStart = stepStart;
        }
        noteFillState(filter);
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(end - start).count();
        drawRevealing = filter && filter->isRevealing();
        drawApplied = posted;
        if (!queued.empty() || (stepped != 0)) {
            std::lock_guard<std::mutex> lock(drawMutex);
            drawStats.lastApplyMs = ms;
        }
        if (timing && (!queued.empty() || (stepped != 0))) {
            std::chrono::steady_clock::time_point startedAt = start;
            for (const QueuedDrawDelta& entry : queued) {
                startedAt = (std::min)(startedAt, entry.startedAt);
            }
            timing->applied(appliedBefore + 1, posted, startedAt, start, end,
                            filter ? (filter->getHiddenSentCount() - hiddenBefore) : 0,
                            filter ? (filter->getShownSentCount() - shownBefore) : 0, stepped != 0);
        }
        serviceBudget(filter);
        {
            const Span span(this, "drawStats");
            refreshLightsHidden();
            refreshDrawStats();
        }
    }

    // Needs stageMutex. After the renders of a frame: a load landing in one starts a reveal there.
    void noteDrawFilterRendered(bool rendered)
    {
        SceneDrawFilter* filter = get_pointer(drawFilter);
        if (!filter) {
            return;
        }
        filter->endRender();
        const unsigned long long inserts = filter->getInputAddedCount() + filter->getInsertedSentCount();
        drawInsertsRendered = inserts;
        if (drawRevealStepTimed && rendered && (inserts == drawRevealStepInserts)) {
            drawRevealPacer.observe(drawRevealStepPrims, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawRevealStepStart).count());
        }
        drawRevealStepTimed = false;
        if (drawFillStep && rendered && (filter->getInputAddedCount() == drawFillStepLoads)) {
            drawRevealPacer.observe(drawRevealStepPrims, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawRevealStepStart).count());
        }
        drawFillStep = false;
        drawRevealing = filter->isRevealing();
        noteFillState(filter);
    }

    // Turning the pacing off lets every waiting prim in. Another delegate than Storm never paces, as
    // it would restart its render at every batch.
    void setFillPaced(bool paced)
    {
        fillPaced = paced;
        if (SceneDrawFilter* filter = get_pointer(drawFilter)) {
            filter->setAdmitting(paced && RenderDelegates::isStorm(rendererId));
        }
    }

    // Render thread. Takes the stand-in worker's latest order, and the rows of it the textures go by.
    void refreshFillOrder()
    {
        const SceneDrawFilter::Order order = standInBoxes ? standInBoxes->getOrder() : SceneDrawFilter::Order();
        if (order == fillOrder) {
            return;
        }
        fillOrder = order;
        if (!order) {
            fillOrderRows.reset();

            return;
        }
        std::shared_ptr<std::vector<std::string>> rows = std::make_shared<std::vector<std::string>>();
        rows->reserve(order->size());
        for (const SdfPath& row : *order) {
            rows->push_back(row.GetString());
        }
        fillOrderRows = rows;
    }

    // Render thread, before a frame's draw deltas: a camera at rest has the rows ordered for its view.
    void noteFillView(const GfFrustum& frustum,
                      int width,
                      int height)
    {
        if (!drawFilling || yieldsToCamera() || !standInBoxes) {
            return;
        }
        const GfMatrix4d viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
        if (fillOrderViewSet && (viewProjection == fillOrderView) && (width == fillOrderWidth) && (height == fillOrderHeight)) {
            return;
        }
        fillOrderViewSet = true;
        fillOrderView = viewProjection;
        fillOrderWidth = width;
        fillOrderHeight = height;
        standInBoxes->setOrderView(viewProjection, width, height);
    }

    // Render thread: what the fill has left, and the boxes standing in for it.
    void noteFillState(SceneDrawFilter* filter)
    {
        const bool filling = filter && filter->isFilling();
        drawFilling = filling;
        fillAdmitted = filter ? filter->admittedCount() : 0;
        fillPending = filter ? filter->pendingCount() : 0;
        const SceneDrawBoxes::ListPtr source = (filling && fillBoxesShown && standInBoxes) ? standInBoxes->getList() : SceneDrawBoxes::ListPtr();
        const std::size_t admitted = fillAdmitted;
        if ((source == fillBoxSource) && (!source || (admitted == fillBoxAdmitted))) {
            return;
        }
        SceneDrawBoxes::ListPtr list;
        if (source) {
            list = std::make_shared<const SceneDrawBoxes::List>(SceneDrawBoxes::unadmitted(*source, [filter](const SdfPath& row) {
                return filter->hasPendingAt(row);
            }));
        }
        std::lock_guard<std::mutex> lock(fillBoxMutex);
        fillBoxList = list;
        fillBoxSource = source;
        fillBoxAdmitted = admitted;
    }

    // The GL state both kinds of frame start from.
    static void bindFrameTarget(unsigned int fbo,
                                int width,
                                int height)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
    }

    static void clearFrameTarget(const float background[3])
    {
        glClearColor(background[0], background[1], background[2], 1.f);
        glClearDepth(1.);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    // Takes the image a background frame left, if it is what this render would draw. It is good for
    // one render: the overlays go on top of it. Needs stageMutex.
    bool takeBackgroundImage(unsigned int fbo,
                             int width,
                             int height,
                             const GfFrustum& frustum,
                             const UsdImagingGLRenderParams& params)
    {
        BackgroundFrame& frame = backgroundFrame;
        const bool kept = frame.imageKept;

        frame.imageKept = false;

        return kept && sceneStage && (frame.fbo == fbo) && (frame.width == width) && (frame.height == height)
            && (frame.camera.frustum.ComputeViewMatrix() == frustum.ComputeViewMatrix())
            && (frame.camera.frustum.ComputeProjectionMatrix() == frustum.ComputeProjectionMatrix())
            && (frame.params == params)
            && std::equal(frame.background, frame.background + 3, backgroundShown)
            && (frame.displayProcessor == displayProcessor) && (frame.gain == gradeGain()) && (frame.gamma == displayTransform.gamma)
            && (frame.editCount == sceneStage->getEditCount())
            && (frame.loadEditCount == sceneStage->getLoadEditCount())
            && (frame.previewGeneration == sceneStage->getPreviewGeneration())
            && (frame.selection == selectionApplied) && !livePatchesOwed && !warmOwed;
    }

    // Needs stageMutex, after the renders of a frame of this view.
    void noteAovs(bool converged,
                  int width,
                  int height,
                  const GfFrustum& frustum,
                  const UsdImagingGLRenderParams& params)
    {
        AovFrame& aovs = aovFrame;
        aovs.valid = converged && engine && sceneStage && !texturesOwed && !drawFilling && !drawRevealing;
        if (!aovs.valid) {
            return;
        }
        aovs.engine = engineCount;
        aovs.width = width;
        aovs.height = height;
        aovs.viewMatrix = frustum.ComputeViewMatrix();
        aovs.projection = frustum.ComputeProjectionMatrix();
        aovs.params = params;
        aovs.editCount = sceneStage->getEditCount();
        aovs.loadEditCount = sceneStage->getLoadEditCount();
        aovs.previewGeneration = sceneStage->getPreviewGeneration();
        aovs.drawApplied = drawApplied;
    }

    // Needs stageMutex. Whether a render of this view would leave the AOVs as they are, so that
    // grading them again draws its frame. The renderer's settings are the stage's at the params'
    // time, so the edit counts and the params cover them.
    bool aovsHold(int width,
                  int height,
                  const GfFrustum& frustum,
                  const UsdImagingGLRenderParams& params) const
    {
        const AovFrame& aovs = aovFrame;

        return aovs.valid && engine && sceneStage && (rendererId == kRenderDelegateStormId) && (aovs.engine == engineCount)
            && (aovs.width == width) && (aovs.height == height)
            && (aovs.viewMatrix == frustum.ComputeViewMatrix()) && (aovs.projection == frustum.ComputeProjectionMatrix())
            && (aovs.params == params)
            && (aovs.editCount == sceneStage->getEditCount()) && (aovs.loadEditCount == sceneStage->getLoadEditCount())
            && (aovs.previewGeneration == sceneStage->getPreviewGeneration())
            && (aovs.drawApplied == drawApplied) && (drawApplied == drawPosted)
            && !texturesOwed && !livePatchesOwed && !warmOwed && !drawFilling && !drawRevealing;
    }

    // Needs the GL context current.
    void releaseGrade()
    {
        if (gradeProgram) {
            glDeleteProgram(gradeProgram);
            gradeProgram = 0;
        }
        for (const GradeLut& lut : gradeLuts) {
            glDeleteTextures(1, &lut.id);
        }
        gradeLuts.clear();
        gradeShader.reset();
        gradeBuilt = false;
        gradeProcessor.reset();
    }

#ifdef NATRON_HAVE_GPU
    static constexpr int kMaxDeviceColorFailures = 3;

    static std::uint64_t gpuGeneration()
    {
        GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;

        return gpu ? gpu->generation() : 0;
    }

    bool deviceColorOff() const
    {
        return deviceColorUnsupported || (deviceColorFailures >= kMaxDeviceColorFailures);
    }

    // Each paint: lets a lost device go, so that the hand-off does not keep it from recovering, and turns the
    // hand-off back on once the runtime was recreated after it had failed.
    void maintainDeviceColor(HydraRender::ProgressiveRender& progressive)
    {
        if (deviceUpload) {
            deviceUpload->releaseIfLost();
        }
        if (!deviceColorUnsupported && (deviceColorFailures >= kMaxDeviceColorFailures) && (gpuGeneration() != deviceColorFailedGeneration)) {
            deviceColorFailures = 0;
            progressive.setDeviceColor(true);
        }
    }

    void deviceColorFailed(HydraRender::ProgressiveRender& progressive,
                           const std::string& error)
    {
        deviceColorError = error;
        if (deviceUpload && deviceUpload->unsupported()) {
            deviceColorUnsupported = true;
        } else {
            ++deviceColorFailures;
            deviceColorFailedGeneration = gpuGeneration();
        }
        releaseDeviceColor();
        if (deviceColorOff()) {
            qDebug() << "SceneViewport: GPU frames go through the host:" << error.c_str();
            progressive.setDeviceColor(false);
        }
    }

    void releaseDeviceColor()
    {
        deviceUpload.reset();
        if (deviceTexture) {
            glDeleteTextures(1, &deviceTexture);
            deviceTexture = 0;
        }
        if (deviceProgram) {
            glDeleteProgram(deviceProgram);
            deviceProgram = 0;
        }
        deviceWidth = 0;
        deviceHeight = 0;
    }

    /**
     * @brief Draws frame's deviceColor into refineTexture, which must have the frame's size, through
     * the GL hand-off. Needs the GL context current; leaves the framebuffer binding, the viewport and
     * the program to the caller to set again.
     **/
    bool drawDeviceColor(const HydraRender::ProgressiveRender::Frame& frame,
                         std::string* error)
    {
        QOpenGLContext* context = QOpenGLContext::currentContext();
        if (!context) {
            *error = "No GL context is current.";

            return false;
        }
        if (!deviceUpload) {
            deviceUpload.reset(new UtilityViewerInterop([context](const char* name) { return (void*)context->getProcAddress(name); }));
        }
        if (!deviceTexture) {
            glGenTextures(1, &deviceTexture);
        }
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindTexture(GL_TEXTURE_2D, deviceTexture);
        if ((frame.width != deviceWidth) || (frame.height != deviceHeight)) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, frame.width, frame.height, 0, GL_RGBA, GL_FLOAT, nullptr);
            deviceWidth = frame.width;
            deviceHeight = frame.height;
        }
        const bool uploaded = deviceUpload->upload(frame.deviceColor, deviceTexture, error);
        if (!deviceUpload->bestPath().empty()) {
            deviceBestPath = deviceUpload->bestPath();
        }
        if (!uploaded) {
            return false;
        }
        if (!deviceProgram) {
            try {
                deviceProgram = linkProgram(kGradeVertexShader, deviceColorFragmentShader());
            } catch (const std::exception& e) {
                *error = e.what();

                return false;
            }
        }
        GLuint drawFramebuffer = 0;
        glGenFramebuffers(1, &drawFramebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, drawFramebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, refineTexture, 0);
        glViewport(0, 0, frame.width, frame.height);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glUseProgram(deviceProgram);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, deviceTexture);
        glUniform1i(glGetUniformLocation(deviceProgram, "colorFrame"), 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUseProgram(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &drawFramebuffer);
        framePath = "interop:" + deviceUpload->path();

        return true;
    }
#endif

    // Needs the GL context current. Throws what OpenColorIO throws.
    void uploadLuts(const OCIO_NAMESPACE::GpuShaderDescRcPtr& desc)
    {
        // A bound unpack buffer would be read as the LUT's source.
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        for (unsigned idx = 0; idx < desc->getNum3DTextures(); ++idx) {
            const char* textureName = nullptr;
            const char* samplerName = nullptr;
            unsigned edgelen = 0;
            OCIO_NAMESPACE::Interpolation interpolation = OCIO_NAMESPACE::INTERP_LINEAR;
            desc->get3DTexture(idx, textureName, samplerName, edgelen, interpolation);
            const float* values = nullptr;
            desc->get3DTextureValues(idx, values);
            if (!samplerName || !values || (edgelen == 0)) {
                throw std::runtime_error("an OpenColorIO 3D LUT has no data");
            }
            GradeLut lut { 0, GL_TEXTURE_3D, samplerName };
            glGenTextures(1, &lut.id);
            gradeLuts.push_back(lut);
            glActiveTexture((GLenum)(GL_TEXTURE0 + kFirstLutUnit + gradeLuts.size() - 1));
            glBindTexture(GL_TEXTURE_3D, lut.id);
            setLutParameters(GL_TEXTURE_3D, interpolation);
            glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB32F, edgelen, edgelen, edgelen, 0, GL_RGB, GL_FLOAT, values);
        }
        for (unsigned idx = 0; idx < desc->getNumTextures(); ++idx) {
            const char* textureName = nullptr;
            const char* samplerName = nullptr;
            unsigned width = 0;
            unsigned height = 0;
            OCIO_NAMESPACE::GpuShaderDesc::TextureType channel = OCIO_NAMESPACE::GpuShaderDesc::TEXTURE_RGB_CHANNEL;
            OCIO_NAMESPACE::Interpolation interpolation = OCIO_NAMESPACE::INTERP_LINEAR;
#if OCIO_VERSION_HEX >= 0x02030000
            OCIO_NAMESPACE::GpuShaderCreator::TextureDimensions dimensions = OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_2D;
            desc->getTexture(idx, textureName, samplerName, width, height, channel, dimensions, interpolation);
            const bool is1D = (dimensions == OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_1D);
#else
            desc->getTexture(idx, textureName, samplerName, width, height, channel, interpolation);
            const bool is1D = (height <= 1);
#endif
            const float* values = nullptr;
            desc->getTextureValues(idx, values);
            if (!samplerName || !values || (width == 0)) {
                throw std::runtime_error("an OpenColorIO LUT has no data");
            }
            const bool red = (channel == OCIO_NAMESPACE::GpuShaderCreator::TEXTURE_RED_CHANNEL);
            const GLint internalFormat = red ? GL_R32F : GL_RGB32F;
            const GLenum format = red ? GL_RED : GL_RGB;
            GradeLut lut { 0, (GLenum)(is1D ? GL_TEXTURE_1D : GL_TEXTURE_2D), samplerName };
            glGenTextures(1, &lut.id);
            gradeLuts.push_back(lut);
            glActiveTexture((GLenum)(GL_TEXTURE0 + kFirstLutUnit + gradeLuts.size() - 1));
            glBindTexture(lut.target, lut.id);
            setLutParameters(lut.target, interpolation);
            if (is1D) {
                glTexImage1D(GL_TEXTURE_1D, 0, internalFormat, width, 0, format, GL_FLOAT, values);
            } else {
                glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, std::max(height, 1u), 0, format, GL_FLOAT, values);
            }
        }
        glActiveTexture(GL_TEXTURE0);
    }

    // Needs the GL context current. False, with why in *error, when OpenColorIO or the driver
    // cannot make the pass of processor (null for the sRGB encoding); nothing is kept then.
    bool buildGrade(const OCIO_NAMESPACE::ConstProcessorRcPtr& processor,
                    std::string* error)
    {
        releaseGrade();
        try {
            std::string displayFunction = kSrgbDisplayFunction;
            OCIO_NAMESPACE::GpuShaderDescRcPtr desc;
            if (processor) {
                desc = OCIO_NAMESPACE::GpuShaderDesc::CreateShaderDesc();
                desc->setLanguage(OCIO_NAMESPACE::GPU_LANGUAGE_GLSL_4_0);
                desc->setFunctionName("toDisplay");
                desc->setResourcePrefix("ocio_");
                processor->getDefaultGPUProcessor()->extractGpuShaderInfo(desc);
                displayFunction = desc->getShaderText();
                uploadLuts(desc);
            }
            gradeProgram = linkProgram(kGradeVertexShader, gradeFragmentShader(displayFunction));
            gradeShader = desc;
        } catch (const std::exception& e) {
            *error = e.what();
            releaseGrade();

            return false;
        }

        return true;
    }

    // Needs the GL context current. A transform the pass cannot draw falls back to the sRGB
    // encoding, once per change of the transform.
    void ensureGrade(const OCIO_NAMESPACE::ConstProcessorRcPtr& processor)
    {
        if (gradeBuilt && (gradeProcessor == processor)) {
            return;
        }
        std::string error;
        if (!buildGrade(processor, &error)) {
            qWarning() << "SceneViewport: the display transform cannot be drawn, showing sRGB instead:" << error.c_str();
            if (processor && !buildGrade(OCIO_NAMESPACE::ConstProcessorRcPtr(), &error)) {
                qWarning() << "SceneViewport: the sRGB pass cannot be drawn either:" << error.c_str();
            }
        }
        gradeBuilt = true;
        gradeProcessor = processor;
    }

    // Needs the GL context current and an engine that has rendered.
    void drawStormGrade(unsigned int fbo,
                        int width,
                        int height,
                        const OCIO_NAMESPACE::ConstProcessorRcPtr& processor,
                        double gain,
                        double gamma)
    {
        const HgiTextureHandle color = engine->GetAovTexture(HdAovTokens->color);
        if (!color) {
            return;
        }
        const HgiTextureHandle depth = engine->GetAovTexture(HdAovTokens->depth);
        drawGrade(fbo, width, height, (GLuint)color->GetRawResource(), depth ? (GLuint)depth->GetRawResource() : 0, false, processor, gain, gamma);
    }

    /**
     * Grades the texture color, and the window depth in the texture depth (0 for none) when it is
     * of the view's size, onto fbo's width by height pixels. A stretched colour is of another size
     * and writes no depth, leaving the grid and guides in front of it. Needs the GL context
     * current; changes its program, vertex array and texture bindings.
     **/
    void drawGrade(unsigned int fbo,
                   int width,
                   int height,
                   GLuint color,
                   GLuint depth,
                   bool stretched,
                   const OCIO_NAMESPACE::ConstProcessorRcPtr& processor,
                   double gain,
                   double gamma)
    {
        ensureGrade(processor);
        if (!gradeProgram || !color) {
            return;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(stretched ? GL_FALSE : GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

        glUseProgram(gradeProgram);
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindTexture(GL_TEXTURE_2D, color);
        glUniform1i(glGetUniformLocation(gradeProgram, "colorAov"), 0);
        glActiveTexture(GL_TEXTURE1);
        glBindSampler(1, 0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glUniform1i(glGetUniformLocation(gradeProgram, "depthAov"), 1);
        glUniform1i(glGetUniformLocation(gradeProgram, "hasDepth"), depth ? 1 : 0);
        glUniform1i(glGetUniformLocation(gradeProgram, "stretched"), stretched ? 1 : 0);
        glUniform2f(glGetUniformLocation(gradeProgram, "viewSize"), (GLfloat)width, (GLfloat)height);
        glUniform1f(glGetUniformLocation(gradeProgram, "gain"), (GLfloat)gain);
        glUniform1f(glGetUniformLocation(gradeProgram, "gamma"), (GLfloat)gamma);
        glUniform1f(glGetUniformLocation(gradeProgram, "backgroundLinear"), kBackgroundLinear);
        for (std::size_t i = 0; i < gradeLuts.size(); ++i) {
            const GLint unit = kFirstLutUnit + (GLint)i;
            glActiveTexture((GLenum)(GL_TEXTURE0 + unit));
            glBindSampler((GLuint)unit, 0);
            glBindTexture(gradeLuts[i].target, gradeLuts[i].id);
            glUniform1i(glGetUniformLocation(gradeProgram, gradeLuts[i].sampler.c_str()), unit);
        }
        if (gradeShader) {
            for (unsigned i = 0; i < gradeShader->getNumUniforms(); ++i) {
                OCIO_NAMESPACE::GpuShaderDesc::UniformData data;
                const char* name = gradeShader->getUniform(i, data);
                const GLint location = name ? glGetUniformLocation(gradeProgram, name) : -1;
                if (location < 0) {
                    continue;
                }
                if (data.m_getDouble) {
                    glUniform1f(location, (GLfloat)data.m_getDouble());
                } else if (data.m_getBool) {
                    glUniform1i(location, data.m_getBool() ? 1 : 0);
                } else if (data.m_getFloat3) {
                    glUniform3f(location, data.m_getFloat3()[0], data.m_getFloat3()[1], data.m_getFloat3()[2]);
                } else if (data.m_vectorFloat.m_getSize && data.m_vectorFloat.m_getVector) {
                    glUniform1fv(location, (GLsizei)data.m_vectorFloat.m_getSize(), (const GLfloat*)data.m_vectorFloat.m_getVector());
                } else if (data.m_vectorInt.m_getSize && data.m_vectorInt.m_getVector) {
                    glUniform1iv(location, (GLsizei)data.m_vectorInt.m_getSize(), (const GLint*)data.m_vectorInt.m_getVector());
                }
            }
        }

        glDrawArrays(GL_TRIANGLES, 0, 3);

        for (std::size_t i = 0; i < gradeLuts.size(); ++i) {
            glActiveTexture((GLenum)(GL_TEXTURE0 + kFirstLutUnit + i));
            glBindTexture(gradeLuts[i].target, 0);
        }
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glDisable(GL_DEPTH_TEST);
    }

    // Needs the GL context current.
    void releaseSelectionTint()
    {
        if (selectionProgram) {
            glDeleteProgram(selectionProgram);
            selectionProgram = 0;
        }
        selectionProgramFailed = false;
    }

    // Needs what the engine's Render() needs, after a Render() with params and the drawGrade() of
    // its image. False if the pass threw, the engine then discarded.
    bool drawSelectionPass(StormGLSection& section,
                           unsigned int fbo,
                           int width,
                           int height,
                           const UsdImagingGLRenderParams& params)
    {
        if (selectedPathsChanged) {
            engine->setSelection(selectedPaths);
            selectedPathsChanged = false;
        }
        if (selectedPaths.empty()) {
            return true;
        }
        std::string what;
        bool failed = false;
        bool drawn = false;
        try {
            drawn = engine->renderSelection(params);
        } catch (const std::exception& e) {
            failed = true;
            what = e.what();
        } catch (...) {
            failed = true;
        }
        if (failed) {
            // The engine's Hgi goes with it, collecting as it does.
            section.collectWith(nullptr);
            discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

            return false;
        }
        if (drawn) {
            drawSelection(fbo, width, height);
        }

        return true;
    }

    // Needs the GL context current, and the engine's selection pass drawn after drawGrade() drew
    // the frame it tints. Changes the bindings drawGrade() changes, and leaves the state it leaves.
    void drawSelection(unsigned int fbo,
                       int width,
                       int height)
    {
        const HgiTextureHandle color = engine->colorTexture();
        const HgiTextureHandle depth = engine->depthTexture();
        if (!color || !depth) {
            return;
        }
        if (!selectionProgram && !selectionProgramFailed) {
            try {
                selectionProgram = linkProgram(kGradeVertexShader, kSelectionFragmentShader);
            } catch (const std::exception& e) {
                qWarning() << "SceneViewport: the selection cannot be drawn:" << e.what();
                selectionProgramFailed = true;
            }
            if (selectionProgram) {
                glUseProgram(selectionProgram);
                glUniform1i(glGetUniformLocation(selectionProgram, "selectionColor"), 0);
                glUniform1i(glGetUniformLocation(selectionProgram, "selectionDepth"), 1);
                glUniform4fv(glGetUniformLocation(selectionProgram, "tint"), 1, kSelectionTint);
                glUniform1f(glGetUniformLocation(selectionProgram, "depthBias"), kSelectionDepthBias);
            }
        }
        if (!selectionProgram) {
            return;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

        glUseProgram(selectionProgram);
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindTexture(GL_TEXTURE_2D, (GLuint)color->GetRawResource());
        glActiveTexture(GL_TEXTURE1);
        glBindSampler(1, 0);
        glBindTexture(GL_TEXTURE_2D, (GLuint)depth->GetRawResource());

        glDrawArrays(GL_TRIANGLES, 0, 3);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glDisable(GL_DEPTH_TEST);
    }

    // A light at the camera, as usdview's default camera light, or none when the stage's own
    // lights light the scene (Storm adds those itself with enableSceneLights). No ambient then
    // either, so a scene without lights shows its lit surfaces black.
    void setLights(bool lit)
    {
        GlfSimpleLight light;

        light.SetIsCameraSpaceLight(true);
        light.SetPosition(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetAmbient(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetDiffuse(GfVec4f(1.f, 1.f, 1.f, 1.f));
        light.SetSpecular(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        GlfSimpleMaterial material;
        material.SetAmbient(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        material.SetSpecular(GfVec4f(0.1f, 0.1f, 0.1f, 1.f));
        material.SetShininess(32.);
        const float ambient = lit ? 0.f : 0.01f;
        engine->SetLightingState(lit ? GlfSimpleLightVector() : GlfSimpleLightVector(1, light), material, GfVec4f(ambient, ambient, ambient, 1.f));
    }

    void setCamera(const HydraRender::EngineCamera& camera,
                   bool lit)
    {
        // Buffers of another size are new ones, whatever a render then draws into them.
        if ((camera.width != aovFrame.width) || (camera.height != aovFrame.height)) {
            aovFrame.valid = false;
        }
        HydraRender::setEngineCamera(engine.get(), camera, &engineThroughCamera);
        setLights(lit);
    }

    // Needs stageMutex: a camera looked through is a prim of the stage.
    SceneGizmo::View makeView(int width,
                              int height) const
    {
        const GfFrustum frustum = computeFrustum(width, height);

        return SceneGizmo::View(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
    }

    // The selected prims the transform widget moves. Needs stageMutex.
    std::vector<UsdPrim> transformablePrims() const
    {
        return SceneTransformWidget::getTransformablePrims(currentStage(), persistent ? persistentPaths : selected);
    }

    // frame moved by delta, its axes kept unit length.
    static SceneGizmo::Frame moveFrame(const SceneGizmo::Frame& frame,
                                       const GfMatrix4d& delta)
    {
        SceneGizmo::Frame moved;

        moved.origin = delta.Transform(frame.origin);
        for (int i = 0; i < 3; ++i) {
            moved.axes[i] = delta.TransformDir(frame.axes[i]).GetNormalized();
            moved.rotateAxes[i] = delta.TransformDir(frame.rotateAxes[i]).GetNormalized();
            moved.scaleAxes[i] = delta.TransformDir(frame.scaleAxes[i]).GetNormalized();
        }

        return moved;
    }

    /**
     * @brief The world change of each of dragPrims for change: the handle's delta, except that in
     * Local space a turn or stretch is about each prim's own frame.
     **/
    std::vector<GfMatrix4d> computePrimDeltas(const SceneTransform::Change& change) const
    {
        const GfMatrix4d delta = SceneTransformWidget::computeDelta(dragFrame, dragHandle, change.value, change.second);
        const SceneGizmo::HandleKindEnum kind = SceneGizmo::getHandleKind(dragHandle);
        const bool own = (dragPrimFrames.size() == dragPrims.size()) && (kind != SceneGizmo::eHandleKindTranslate) && (kind != SceneGizmo::eHandleKindPlane);
        std::vector<GfMatrix4d> deltas;

        for (std::size_t i = 0; i < dragPrims.size(); ++i) {
            deltas.push_back(own ? SceneTransformWidget::computeDelta(dragPrimFrames[i], dragHandle, change.value, change.second) : delta);
        }

        return deltas;
    }

    // The world point of prim's edited pivot, if it has one.
    bool findEditedPivot(const UsdPrim& prim,
                         GfVec3d* world) const
    {
        if (editedPivotPath.empty() || (prim.GetPath().GetString() != editedPivotPath) || !prim.IsA<UsdGeomXformable>()) {
            return false;
        }
        *world = UsdGeomXformable(prim).ComputeLocalToWorldTransform(UsdTimeCode(timeCode())).Transform(editedPivotLocal);

        return true;
    }

    /**
     * @brief The widget on the selection, while its tool shows handles. A pivot drag or a detached
     * handle's drag carries the handles along itself, as the prims they sit on do not show it.
     * Needs stageMutex.
     **/
    bool computeSelectionFrame(SceneGizmo::Frame* frame) const
    {
        if ((transformTool == SceneTransform::eToolSelect) || (transformTool == SceneTransform::eToolNodeHandle) || !currentStage()) {
            return false;
        }
        const std::vector<UsdPrim> prims = transformablePrims();
        if (prims.empty()) {
            return false;
        }
        if ((dragHandle != SceneGizmo::kNoHandle) && dragSelection && (pivotMode || detached)) {
            *frame = moveFrame(dragFrame, SceneTransformWidget::computeDelta(dragFrame, dragHandle, dragChange, dragSecond));

            return true;
        }
        GfVec3d edited;
        const bool hasEdited = (transformPivot == SceneTransform::ePivotEdited) && findEditedPivot(prims.back(), &edited);
        if (!SceneTransformWidget::computeFrame(prims, timeCode(), transformSpace, transformPivot, frame, hasEdited ? &edited : nullptr)) {
            return false;
        }
        if (detached && hasDetachedOrigin) {
            frame->origin = detachedOrigin;
        } else if (detached) {
            detachedOrigin = frame->origin;
            hasDetachedOrigin = true;
        }

        return true;
    }

    // The combined layout for the Transform tool's handles on the selection or on components.
    SceneGizmo::LayoutEnum getLayout(bool selection) const
    {
        if (!componentHandlesShown() && geoHandlesShown()) {
            const bool combined = (transformTool == SceneTransform::eToolTransform) || (transformTool == SceneTransform::eToolNodeHandle);

            return combined ? SceneGizmo::eLayoutCombined : SceneGizmo::eLayoutSingle;
        }

        return ((selection || componentHandlesShown()) && (transformTool == SceneTransform::eToolTransform)) ? SceneGizmo::eLayoutCombined : SceneGizmo::eLayoutSingle;
    }

    // The op's values after a drag by change of handle.
    void changeOpValues(int handle,
                        double change,
                        GfVec3d* translate,
                        GfVec3d* rotate,
                        GfVec3d* scale) const
    {
        *translate = GfVec3d(handles.translate[0], handles.translate[1], handles.translate[2]);
        *rotate = GfVec3d(handles.rotate[0], handles.rotate[1], handles.rotate[2]);
        *scale = GfVec3d(handles.scale[0], handles.scale[1], handles.scale[2]);
        if ((handle < 0) || (handle >= SceneGizmo::kNumHandles)) {
            return;
        }
        const int axis = SceneGizmo::getHandleAxis(handle);
        switch (SceneGizmo::getHandleKind(handle)) {
        case SceneGizmo::eHandleKindTranslate:
            (*translate)[axis] += change;
            break;
        case SceneGizmo::eHandleKindRotate:
            (*rotate)[axis] += change;
            break;
        case SceneGizmo::eHandleKindScale:
            (*scale)[axis] *= change;
            break;
        case SceneGizmo::eHandleKindPlane:
        case SceneGizmo::eHandleKindUniformScale:
            break;
        }
    }

    GfMatrix4d composeOp(const GfVec3d& translate,
                         const GfVec3d& rotate,
                         const GfVec3d& scale) const
    {
        return SceneNodeAuthoring::composeTransformMatrix(translate, rotate, scale * handles.uniformScale,
                                                          GfVec3d(handles.pivot[0], handles.pivot[1], handles.pivot[2]),
                                                          (SceneRotateOrderEnum)handles.rotateOrder);
    }

    // The space placing the result of opName on primPath. Needs stageMutex.
    bool computeTargetSpace(const std::string& primPath,
                            const std::string& opName,
                            GfMatrix4d* space) const
    {
        const UsdStageRefPtr stage = currentStage();
        if (!stage || !SdfPath::IsValidPathString(primPath)) {
            return false;
        }
        const SdfPath path(primPath);
        if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
            return false;
        }

        return SceneGizmo::computeOpSpace(stage->GetPrimAtPath(path), opName, timeCode(), space);
    }

    /**
     * @brief Whether the op's handles are its own, in Parent space about the Edited Pivot: arrows
     * along the axes of the op's space and rings on its angles at its pivot, each writing one
     * value. In any other space or about any other pivot, a drag moves the op's result by a world
     * change, as the Transform tool moves the selection.
     **/
    bool opHandlesOwn() const
    {
        return (transformSpace == SceneTransform::eSpaceParent) && (transformPivot == SceneTransform::ePivotEdited);
    }

    // Unit vectors made square to each other in order; false for a degenerate set.
    static bool orthonormalize(const GfVec3d in[3],
                               GfVec3d out[3])
    {
        for (int i = 0; i < 3; ++i) {
            out[i] = in[i];
            for (int j = 0; j < i; ++j) {
                out[i] -= GfDot(out[i], out[j]) * out[j];
            }
            const double length = out[i].GetLength();
            if (!(length > 1e-12) || !std::isfinite(length)) {
                return false;
            }
            out[i] /= length;
        }

        return true;
    }

    /**
     * @brief The op's handles in the transform space about the transform pivot: the Edited Pivot
     * is the op's own, the others are taken from the selection, else from the op's prim. Boxes
     * stretch along the op's own axes, which keeps its scale a scale. Needs stageMutex.
     **/
    void placeOpFrame(SceneGizmo::Frame* frame) const
    {
        if (transformPivot != SceneTransform::ePivotEdited) {
            std::vector<UsdPrim> prims = transformablePrims();
            const UsdStageRefPtr stage = currentStage();
            if (prims.empty() && stage && SdfPath::IsValidPathString(handles.primPath)) {
                const UsdPrim prim = stage->GetPrimAtPath(SdfPath(handles.primPath));
                if (prim) {
                    prims.push_back(prim);
                }
            }
            SceneGizmo::Frame placed;
            if (SceneTransformWidget::computeFrame(prims, timeCode(), SceneTransform::eSpaceWorld, transformPivot, &placed)) {
                frame->origin = placed.origin;
            }
        }
        GfVec3d axes[3] = { GfVec3d(1., 0., 0.), GfVec3d(0., 1., 0.), GfVec3d(0., 0., 1.) };
        GfVec3d square[3];
        if ((transformSpace == SceneTransform::eSpaceLocal) && orthonormalize(frame->scaleAxes, square)) {
            std::copy(square, square + 3, axes);
        } else if ((transformSpace == SceneTransform::eSpaceParent) && orthonormalize(frame->axes, square)) {
            std::copy(square, square + 3, axes);
        }
        for (int i = 0; i < 3; ++i) {
            frame->axes[i] = axes[i];
            frame->rotateAxes[i] = axes[i];
            frame->scaleAxes[i] = frame->scaleAxes[i].GetNormalized();
        }
    }

    // Where an op's handles sit at the shown time, moved by a drag of them under way; only the
    // node handle tool shows them. Needs stageMutex.
    bool computeOpFrame(SceneGizmo::Frame* frame) const
    {
        if (!hasHandles || (transformTool != SceneTransform::eToolNodeHandle)) {
            return false;
        }
        const bool dragged = (dragHandle != SceneGizmo::kNoHandle) && !dragSelection;
        if (dragged && !opHandlesOwn()) {
            *frame = moveFrame(dragFrame, SceneTransformWidget::computeDelta(dragFrame, dragHandle, dragChange, dragSecond));

            return true;
        }
        GfMatrix4d space = dragOpSpace;
        if (!dragged && !computeTargetSpace(handles.primPath, handles.opName, &space)) {
            return false;
        }
        GfVec3d translate, rotate, scale;
        changeOpValues(dragged ? dragHandle : SceneGizmo::kNoHandle, dragChange, &translate, &rotate, &scale);
        *frame = SceneGizmo::computeFrame(space, translate, rotate,
                                          GfVec3d(handles.pivot[0], handles.pivot[1], handles.pivot[2]),
                                          (SceneRotateOrderEnum)handles.rotateOrder);
        if (!opHandlesOwn()) {
            placeOpFrame(frame);
        }

        return true;
    }

    bool componentHandlesShown() const
    {
        return (dragHandle != SceneGizmo::kNoHandle) ? dragComponents : hasComponentHandles.load();
    }

    // The gizmo handle a component handle drags as: the peak handle is an arrow along Z.
    static int componentGizmoHandle(int handle)
    {
        return (handle == kComponentPeakHandle) ? SceneGizmo::makeHandle(SceneGizmo::eHandleKindTranslate, 2) : handle;
    }

    // The component handles, carried along by a drag of them under way.
    bool computeComponentFrame(SceneGizmo::Frame* frame) const
    {
        if (!componentHandlesShown()) {
            return false;
        }
        if ((dragHandle != SceneGizmo::kNoHandle) && !componentDragChanged) {
            *frame = dragFrame;

            return true;
        }
        if (dragHandle != SceneGizmo::kNoHandle) {
            *frame = moveFrame(dragFrame, SceneTransformWidget::computeDelta(dragFrame, componentGizmoHandle(dragHandle), componentDragChange.load(), componentDragSecond.load()));

            return true;
        }
        std::lock_guard<std::mutex> lock(componentHandlesMutex);
        *frame = componentFrame;

        return true;
    }

    // The peak handle at frame, length world units long: a diamond facing across X, past Z's tip.
    SceneGizmo::HandleShape buildPeakHandle(const SceneGizmo::Frame& frame,
                                            double length,
                                            SceneGizmo::LayoutEnum layout) const
    {
        SceneGizmo::HandleShape shape;
        shape.handle = kComponentPeakHandle;
        shape.closed = true;
        shape.filled = true;
        shape.rank = (layout == SceneGizmo::eLayoutCombined) ? 0 : -1;
        const GfVec3d centre = frame.origin + frame.axes[2] * (kComponentPeakDistance * length);
        const double size = kComponentPeakSize * length;
        shape.points = { centre + frame.axes[2] * size, centre + frame.axes[0] * size, centre - frame.axes[2] * size, centre - frame.axes[0] * size };

        return shape;
    }

    bool getPeakHandlePixel(const SceneGizmo::View& view,
                            const SceneGizmo::Frame& frame,
                            GfVec2d* pixel) const
    {
        const double length = SceneGizmo::getHandleLength(view, frame, handleScale);

        return (length > 0.) && SceneGizmo::project(view, frame.origin + frame.axes[2] * (kComponentPeakDistance * length), pixel);
    }

    bool geoHandlesShown() const
    {
        return (dragHandle != SceneGizmo::kNoHandle) ? dragGeo : hasGeoHandles.load();
    }

    // The geometry node's handle, carried along by a drag of it under way.
    bool computeGeoFrame(SceneGizmo::Frame* frame) const
    {
        if (componentHandlesShown() || !geoHandlesShown()) {
            return false;
        }
        if (dragHandle != SceneGizmo::kNoHandle) {
            *frame = moveFrame(dragFrame, SceneTransformWidget::computeDelta(dragFrame, dragHandle, geoDragChange.load(), geoDragSecond.load()));

            return true;
        }
        std::lock_guard<std::mutex> lock(geoHandlesMutex);
        *frame = geoFrame;

        return true;
    }

    // The geometry handle's outline, carried along by a drag of it under way.
    std::vector<std::vector<GfVec3d>> computeGeoOutline() const
    {
        std::vector<std::vector<GfVec3d>> lines;
        {
            std::lock_guard<std::mutex> lock(geoHandlesMutex);
            lines = geoOutline;
        }
        if (dragHandle != SceneGizmo::kNoHandle) {
            const GfMatrix4d delta = SceneTransformWidget::computeDelta(dragFrame, dragHandle, geoDragChange.load(), geoDragSecond.load());
            for (std::vector<GfVec3d>& line : lines) {
                for (GfVec3d& p : line) {
                    p = delta.Transform(p);
                }
            }
        }

        return lines;
    }

    bool isGeoReadOnly(int handle) const
    {
        std::lock_guard<std::mutex> lock(geoHandlesMutex);

        return SceneGizmo::isHandle(handle) && geoReadOnly[std::size_t(handle)];
    }

    // The geometry handle's parts the tool shows: in pivot-move mode only those moving the pivot.
    bool isGeoDrawnHandle(int handle,
                          bool withReadOnly) const
    {
        if (!SceneGizmo::isHandle(handle)) {
            return false;
        }
        bool offered, pivotOffered, readOnly;
        {
            std::lock_guard<std::mutex> lock(geoHandlesMutex);
            offered = geoOffered[std::size_t(handle)];
            pivotOffered = geoPivotOffered[std::size_t(handle)];
            readOnly = geoReadOnly[std::size_t(handle)];
        }
        if (!offered || (readOnly && !withReadOnly)) {
            return false;
        }
        const SceneGizmo::HandleKindEnum kind = SceneGizmo::getHandleKind(handle);
        if (pivotMode) {
            return pivotOffered && ((kind == SceneGizmo::eHandleKindTranslate) || ((kind == SceneGizmo::eHandleKindPlane) && (getLayout(false) == SceneGizmo::eLayoutCombined)));
        }
        if ((transformTool == SceneTransform::eToolTransform) || (transformTool == SceneTransform::eToolNodeHandle)) {
            return true;
        }

        return SceneTransformWidget::isToolHandle(transformTool, handle);
    }

    /**
     * @brief Where the handles drawn sit at the shown time: the selection's widget, else an op's.
     * *selection tells which. False if none are drawn. Needs stageMutex.
     **/
    bool computeHandleFrame(SceneGizmo::Frame* frame,
                            bool* selection) const
    {
        if (computeComponentFrame(frame)) {
            *selection = false;

            return true;
        }
        if (computeGeoFrame(frame)) {
            *selection = false;

            return true;
        }
        if (computeSelectionFrame(frame)) {
            *selection = true;

            return true;
        }
        *selection = false;

        return computeOpFrame(frame);
    }

    bool computeHandleFrame(SceneGizmo::Frame* frame) const
    {
        bool selection = false;

        return computeHandleFrame(frame, &selection);
    }

    // The handles drawn and picked, length world units long; withReadOnly adds the geometry
    // handle's read-only parts, drawn but not picked. Needs stageMutex.
    std::vector<SceneGizmo::HandleShape> buildDrawnHandles(const SceneGizmo::Frame& frame,
                                                           bool selection,
                                                           double length,
                                                           bool withReadOnly = false) const
    {
        std::vector<SceneGizmo::HandleShape> shapes = SceneGizmo::buildHandles(frame, length, getLayout(selection));
        std::vector<SceneGizmo::HandleShape> drawn;

        for (const SceneGizmo::HandleShape& shape : shapes) {
            if (isDrawnHandle(shape.handle, selection, withReadOnly)) {
                drawn.push_back(shape);
            }
        }
        if (isDrawnHandle(kComponentPeakHandle, selection)) {
            drawn.push_back(buildPeakHandle(frame, length, getLayout(selection)));
        }

        return drawn;
    }

    // Pivot-move mode shows only the parts that move the pivot: arrows, and the combined planes.
    bool isDrawnHandle(int handle,
                       bool selection,
                       bool withReadOnly = false) const
    {
        if (componentHandlesShown()) {
            if (handle == kComponentPeakHandle) {
                return componentPeak.load();
            }
            // Picked components always have handles: the tools without any of their own move them.
            const bool ownHandles = (transformTool != SceneTransform::eToolSelect) && (transformTool != SceneTransform::eToolNodeHandle);

            return SceneTransformWidget::isToolHandle(ownHandles ? transformTool : SceneTransform::eToolTranslate, handle);
        }
        if (handle == kComponentPeakHandle) {
            return false;
        }
        if (geoHandlesShown()) {
            return isGeoDrawnHandle(handle, withReadOnly);
        }
        if (!selection) {
            return (handle >= 0) && (handle < SceneGizmo::kNumHandles);
        }
        if (!pivotMode) {
            return SceneTransformWidget::isToolHandle(transformTool, handle);
        }
        if (!SceneGizmo::isHandle(handle)) {
            return false;
        }
        const SceneGizmo::HandleKindEnum kind = SceneGizmo::getHandleKind(handle);

        return (kind == SceneGizmo::eHandleKindTranslate) || ((kind == SceneGizmo::eHandleKindPlane) && (getLayout(selection) == SceneGizmo::eLayoutCombined));
    }

    // Drops the drag preview. Needs stageMutex.
    void clearPreviewLocked()
    {
        previewClearAfter = kNoPreviewClear;
        if (sceneStage && sceneStage->hasPreviewTransforms()) {
            sceneStage->clearPreviewTransforms();
            guidesValid = false;
            progressive->invalidate();
        }
    }

    // The handles at frame, from computeHandleFrame(), in X red, Y green and Z blue, the
    // highlighted or dragged one yellow, drawn over everything.
    void drawTransformHandles(const SceneGizmo::Frame& frame,
                              bool selection,
                              const GfFrustum& frustum,
                              int width,
                              int height) const
    {
        const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
        const double length = SceneGizmo::getHandleLength(view, frame, handleScale);
        if (!(length > 0.) || !std::isfinite(length)) {
            return;
        }
        const bool outline = selection && pivotMode && !componentHandlesShown();
        const int active = (dragHandle != SceneGizmo::kNoHandle) ? dragHandle : highlightedHandle;

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);

        static const float axisColours[3][3] = { { 0.9f, 0.25f, 0.25f }, { 0.3f, 0.8f, 0.3f }, { 0.3f, 0.45f, 0.95f } };
        if ((selection || componentHandlesShown()) && !outline && (transformTool == SceneTransform::eToolScale)) {
            // Stems to the scale boxes, which are not handles themselves, as thick as the arrows.
            glLineWidth(3.f);
            for (const SceneGizmo::HandleShape& shape : SceneGizmo::buildHandles(frame, length)) {
                if (SceneGizmo::getHandleKind(shape.handle) != SceneGizmo::eHandleKindTranslate) {
                    continue;
                }
                const float* colour = axisColours[SceneGizmo::getHandleAxis(shape.handle)];
                glColor4f(colour[0], colour[1], colour[2], 0.85f);
                glBegin(GL_LINES);
                glVertex3d(frame.origin[0], frame.origin[1], frame.origin[2]);
                glVertex3d(shape.points[1][0], shape.points[1][1], shape.points[1][2]);
                glEnd();
            }
        }
        const bool geo = !selection && !componentHandlesShown() && geoHandlesShown();
        if (geo) {
            glLineWidth(1.5f);
            glColor4f(0.95f, 0.8f, 0.35f, 0.9f);
            for (const std::vector<GfVec3d>& line : computeGeoOutline()) {
                glBegin(GL_LINE_STRIP);
                for (const GfVec3d& p : line) {
                    glVertex3d(p[0], p[1], p[2]);
                }
                glEnd();
            }
        }
        static const float centreColour[3] = { 0.85f, 0.85f, 0.85f };
        std::vector<SceneGizmo::HandleShape> shapes = buildDrawnHandles(frame, selection, length, geo);
        // Rings under planes under arrows under boxes under the centre box, as hitTest() favours
        // the boxes.
        std::stable_sort(shapes.begin(), shapes.end(), [](const SceneGizmo::HandleShape& a, const SceneGizmo::HandleShape& b) {
            static const int layer[5] = { 2, 0, 3, 1, 4 }; // translate, rotate, scale, plane, uniform scale
            return layer[SceneGizmo::getHandleKind(a.handle)] < layer[SceneGizmo::getHandleKind(b.handle)];
        });
        for (const SceneGizmo::HandleShape& shape : shapes) {
            if (shape.handle == kComponentPeakHandle) {
                if (shape.handle == active) {
                    glColor4f(1.f, 0.85f, 0.1f, 1.f);
                } else {
                    glColor4f(0.85f, 0.4f, 0.9f, 1.f);
                }
                glBegin(GL_POLYGON);
                for (const GfVec3d& p : shape.points) {
                    glVertex3d(p[0], p[1], p[2]);
                }
                glEnd();
                continue;
            }
            const SceneGizmo::HandleKindEnum kind = SceneGizmo::getHandleKind(shape.handle);
            const float* colour = (kind == SceneGizmo::eHandleKindUniformScale) ? centreColour : axisColours[SceneGizmo::getHandleAxis(shape.handle)];
            float rgb[3] = { colour[0], colour[1], colour[2] };
            if (geo && isGeoReadOnly(shape.handle)) {
                rgb[0] = rgb[1] = rgb[2] = 0.45f;
            } else if (shape.handle == active) {
                rgb[0] = 1.f;
                rgb[1] = 0.85f;
                rgb[2] = 0.1f;
            }
            if (kind == SceneGizmo::eHandleKindUniformScale) {
                glPointSize(outline ? 8.f : 14.f);
                glColor4f(rgb[0], rgb[1], rgb[2], 1.f);
                glBegin(GL_POINTS);
                glVertex3d(shape.points[0][0], shape.points[0][1], shape.points[0][2]);
                glEnd();
                glPointSize(1.f);
                continue;
            }
            if (shape.filled && !outline) {
                // Planes are see-through, so the prim stays visible behind them.
                const bool plane = (kind == SceneGizmo::eHandleKindPlane);
                glColor4f(rgb[0], rgb[1], rgb[2], plane ? 0.35f : 1.f);
                glBegin(GL_POLYGON);
                for (const GfVec3d& p : shape.points) {
                    glVertex3d(p[0], p[1], p[2]);
                }
                glEnd();
                if (!plane) {
                    continue;
                }
            } else if ((kind == SceneGizmo::eHandleKindScale) && !outline && (shape.points.size() == 4)) {
                glColor4f(rgb[0], rgb[1], rgb[2], 1.f);
                glBegin(GL_QUADS);
                for (const GfVec3d& p : shape.points) {
                    glVertex3d(p[0], p[1], p[2]);
                }
                glEnd();
                continue;
            }
            glColor4f(rgb[0], rgb[1], rgb[2], 1.f);
            if (outline) {
                glLineWidth(1.5f);
            } else {
                glLineWidth((kind == SceneGizmo::eHandleKindTranslate) ? 3.f : 2.f);
            }
            glBegin(shape.closed ? GL_LINE_LOOP : GL_LINE_STRIP);
            for (const GfVec3d& p : shape.points) {
                glVertex3d(p[0], p[1], p[2]);
            }
            glEnd();
        }
        glLineWidth(1.f);

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
    } // drawTransformHandles

    // A grid on the ground plane through the origin, with lines a power of ten metres apart, about
    // a tenth to half the camera's distance, and the two ground axes coloured. Depth-tested against
    // Storm's presented depth. throughCamera: the frustum is a stage camera's.
    void drawGrid(const GfFrustum& frustum,
                  bool throughCamera) const
    {
        // An orthographic view's eye is backed far off: measure from where it would be.
        const double spacing = computeGridSpacing(throughCamera ? frustum.GetPosition() : freeEye());
        const int numLines = 25;
        const double halfExtent = spacing * numLines;

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glLineWidth(1.f);

        // Ground coordinates (a, b) to world: XZ for a Y-up stage, XY for a Z-up one.
        auto vertex = [this](double a, double b) {
            if (zUp) {
                glVertex3d(a, b, 0.);
            } else {
                glVertex3d(a, 0., b);
            }
        };

        glBegin(GL_LINES);
        for (int i = -numLines; i <= numLines; ++i) {
            const double t = i * spacing;
            if (i == 0) {
                continue;
            }
            glColor4f(0.5f, 0.5f, 0.5f, 0.5f);
            vertex(t, -halfExtent);
            vertex(t, halfExtent);
            vertex(-halfExtent, t);
            vertex(halfExtent, t);
        }
        // X in red; the other ground axis (Z for Y-up, Y for Z-up) in its usual colour.
        glColor4f(0.8f, 0.25f, 0.25f, 0.9f);
        vertex(-halfExtent, 0.);
        vertex(halfExtent, 0.);
        if (zUp) {
            glColor4f(0.3f, 0.75f, 0.3f, 0.9f);
        } else {
            glColor4f(0.3f, 0.4f, 0.9f, 0.9f);
        }
        vertex(0., -halfExtent);
        vertex(0., halfExtent);
        glEnd();

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
    }

    void recordDrawnGuide(const SceneGizmo::View& view,
                          const SceneGuides::Guide& guide,
                          int width,
                          int height)
    {
        for (std::size_t k = 0; k + 1 < guide.segments.size(); k += 2) {
            GfVec2d a, b;
            if (!SceneGizmo::project(view, guide.segments[k], &a) || !SceneGizmo::project(view, guide.segments[k + 1], &b)) {
                continue;
            }
            const GfVec2d middle = (a + b) * 0.5;
            if ((middle[0] >= 0.) && (middle[0] < width) && (middle[1] >= 0.) && (middle[1] < height)) {
                DrawnGuide drawn;
                drawn.path = guide.path;
                drawn.kind = SceneGuides::getGuideKindName(guide.kind);
                drawn.x = middle[0];
                drawn.y = middle[1];
                drawnGuides.push_back(drawn);
                break;
            }
        }
    }

    // The camera and light guides, but the camera looked through's, and the selected volumes' boxes,
    // as one batch of lines per colour, depth-tested against Storm's presented depth; selected ones in the selection colour.
    // Builds them again for a changed stage only if stageReadable, which needs stageMutex.
    void drawGuides(const GfFrustum& frustum,
                    int width,
                    int height,
                    bool stageReadable)
    {
        drawnGuides.clear();
        const std::vector<SceneGuides::Guide>& all = stageReadable ? currentGuides() : guides;
        if (all.empty()) {
            return;
        }
        const std::vector<int>* batches = guideBatchesOf(all);
        if (recordDrawnGuides) {
            const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
            for (int pass = 0; pass < 3; ++pass) {
                for (int index : batches[pass]) {
                    recordDrawnGuide(view, all[index], width, height);
                }
            }
        }

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        // Unselected cameras, unselected lights, then the selection drawn thicker over them.
        for (int pass = 0; pass < 3; ++pass) {
            if (pass == 0) {
                glColor4f(0.45f, 0.85f, 0.85f, 1.f);
            } else if (pass == 1) {
                glColor4f(0.95f, 0.9f, 0.55f, 1.f);
            } else {
                glColor4f(1.f, 0.8f, 0.1f, 1.f);
            }
            glLineWidth((pass == 2) ? 2.f : 1.f);
            glBegin(GL_LINES);
            for (int index : batches[pass]) {
                for (const GfVec3d& p : all[index].segments) {
                    glVertex3d(p[0], p[1], p[2]);
                }
            }
            glEnd();
        }
        glLineWidth(1.f);

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
    } // drawGuides

    bool drawsOverlays() const
    {
        return showGrid || showGuides || hasHandles || hasBoxes() || hasDisplayHighlight || hasHover;
    }

    // Resolves hoverPrim's world bounds at the shown time, unless it, the stage and the time are
    // as they were resolved. Needs stageMutex.
    void resolveHoverBound()
    {
        const UsdStageRefPtr stage = currentStage();
        const double time = timeCode();
        const void* stageId = get_pointer(stage);
        const U64 editCount = sceneStage ? sceneStage->getEditCount() : 0;
        const U64 loadEditCount = sceneStage ? sceneStage->getLoadEditCount() : 0;
        const U64 previewGeneration = sceneStage ? sceneStage->getPreviewGeneration() : 0;
        std::string path;
        U64 posted = 0;
        {
            std::lock_guard<std::mutex> lock(hoverMutex);
            const HoverBound& b = hoverBound;
            if (b.valid && (b.posted == hoverPosted) && (b.stage == stageId) && (b.editCount == editCount) && (b.loadEditCount == loadEditCount)
                && (b.previewGeneration == previewGeneration) && (b.time == time)) {
                return;
            }
            path = hoverPrim;
            posted = hoverPosted;
        }
        HoverBound resolved;
        resolved.valid = true;
        resolved.posted = posted;
        resolved.stage = stageId;
        resolved.editCount = editCount;
        resolved.loadEditCount = loadEditCount;
        resolved.previewGeneration = previewGeneration;
        resolved.time = time;
        if (stage && SdfPath::IsValidPathString(path)) {
            const UsdPrim prim = stage->GetPrimAtPath(SdfPath(path));
            if (prim) {
                UsdGeomBBoxCache bboxes(UsdTimeCode(time), { UsdGeomTokens->default_, UsdGeomTokens->proxy }, true);
                const GfRange3d range = bboxes.ComputeWorldBound(prim).ComputeAlignedRange();
                if (!range.IsEmpty()) {
                    const GfVec3d& low = range.GetMin();
                    const GfVec3d& high = range.GetMax();
                    resolved.segments = sceneHoverBoxSegments({ low[0], low[1], low[2] }, { high[0], high[1], high[2] });
                }
            }
        }
        std::lock_guard<std::mutex> lock(hoverMutex);
        if (resolved.posted == hoverPosted) {
            hoverBound = std::move(resolved);
        }
    }

    /**
     * @brief The hover highlight at half the selection's strength, without depth so that it shows
     * through what hides it, and without writing depth so that nothing drawn after depends on it.
     **/
    void drawHover(const GfFrustum& frustum)
    {
        SceneHoverShape shape;
        {
            std::lock_guard<std::mutex> lock(hoverMutex);
            shape = hoverShape;
            if (!hoverPrim.empty() && hoverBound.valid && (hoverBound.posted == hoverPosted)) {
                shape.segments.insert(shape.segments.end(), hoverBound.segments.begin(), hoverBound.segments.end());
            }
        }
        if (shape.empty()) {
            return;
        }
        const float r = 1.f, g = 0.8f, b = 0.1f;

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (!shape.counts.empty()) {
            glColor4f(r, g, b, 0.2f);
            glBegin(GL_TRIANGLES);
            std::size_t first = 0;
            for (const int count : shape.counts) {
                for (int corner = 1; corner + 1 < count; ++corner) {
                    for (const std::size_t i : { first, first + (std::size_t)corner, first + (std::size_t)corner + 1 }) {
                        glVertex3d(shape.corners[i][0], shape.corners[i][1], shape.corners[i][2]);
                    }
                }
                first += (std::size_t)count;
            }
            glEnd();
        }
        glColor4f(r, g, b, 0.5f);
        if (!shape.segments.empty()) {
            glLineWidth(2.f);
            glBegin(GL_LINES);
            for (const std::array<double, 3>& p : shape.segments) {
                glVertex3d(p[0], p[1], p[2]);
            }
            glEnd();
            glLineWidth(1.f);
        }
        if (!shape.points.empty()) {
            glPointSize(7.f);
            glBegin(GL_POINTS);
            for (const std::array<double, 3>& p : shape.points) {
                glVertex3d(p[0], p[1], p[2]);
            }
            glEnd();
            glPointSize(1.f);
        }
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    } // drawHover

    // Resolves displayPoints and displayFaces to world space at the shown time, unless they, the
    // stage and the time are as they were resolved. Needs stageMutex.
    void resolveDisplayHighlight()
    {
        const UsdStageRefPtr stage = currentStage();
        const double time = timeCode();
        const U64 posted = displayPosted.load();
        const void* stageId = get_pointer(stage);
        const U64 editCount = sceneStage ? sceneStage->getEditCount() : 0;
        const U64 loadEditCount = sceneStage ? sceneStage->getLoadEditCount() : 0;
        const U64 previewGeneration = sceneStage ? sceneStage->getPreviewGeneration() : 0;
        {
            std::lock_guard<std::mutex> lock(displayResolvedMutex);
            const DisplayResolved& r = displayResolved;
            if (r.valid && (r.posted == posted) && (r.stage == stageId) && (r.editCount == editCount) && (r.loadEditCount == loadEditCount)
                && (r.previewGeneration == previewGeneration) && (r.time == time)) {
                return;
            }
        }
        DisplayResolved resolved;
        resolved.valid = true;
        resolved.posted = posted;
        resolved.stage = stageId;
        resolved.editCount = editCount;
        resolved.loadEditCount = loadEditCount;
        resolved.previewGeneration = previewGeneration;
        resolved.time = time;
        std::vector<std::pair<std::string, std::vector<GeoIndex>>> points, faces;
        if (stage && hasDisplayHighlight) {
            std::lock_guard<std::mutex> lock(engineSelectionMutex);
            // A newer highlight posted since is resolved by the next draw.
            resolved.posted = displayPosted.load();
            points = displayPoints;
            faces = displayFaces;
        }
        const UsdTimeCode timeCode(time);
        UsdGeomXformCache xforms(timeCode);
        for (const std::pair<std::string, std::vector<GeoIndex>>& prim : points) {
            if (!SdfPath::IsValidPathString(prim.first)) {
                continue;
            }
            const UsdPrim usdPrim = stage->GetPrimAtPath(SdfPath(prim.first));
            VtVec3fArray positions;
            if (usdPrim && usdPrim.IsA<UsdGeomPointBased>()) {
                UsdGeomPointBased(usdPrim).GetPointsAttr().Get(&positions, timeCode);
            } else if (usdPrim && usdPrim.IsA<UsdGeomPointInstancer>()) {
                UsdGeomPointInstancer(usdPrim).GetPositionsAttr().Get(&positions, timeCode);
            } else {
                continue;
            }
            const GfMatrix4d toWorld = xforms.GetLocalToWorldTransform(usdPrim);
            for (const GeoIndex index : prim.second) {
                if ((index >= 0) && ((std::size_t)index < positions.size())) {
                    resolved.points.push_back(toWorld.Transform(GfVec3d(positions[(std::size_t)index])));
                }
            }
        }
        for (const std::pair<std::string, std::vector<GeoIndex>>& prim : faces) {
            if (!SdfPath::IsValidPathString(prim.first)) {
                continue;
            }
            const UsdPrim usdPrim = stage->GetPrimAtPath(SdfPath(prim.first));
            if (!usdPrim || !usdPrim.IsA<UsdGeomMesh>()) {
                continue;
            }
            const UsdGeomMesh mesh(usdPrim);
            VtVec3fArray positions;
            VtIntArray faceCounts, faceIndices;
            mesh.GetPointsAttr().Get(&positions, timeCode);
            mesh.GetFaceVertexCountsAttr().Get(&faceCounts, timeCode);
            mesh.GetFaceVertexIndicesAttr().Get(&faceIndices, timeCode);
            std::vector<std::size_t> starts(faceCounts.size() + 1, 0);
            for (std::size_t face = 0; face < faceCounts.size(); ++face) {
                starts[face + 1] = starts[face] + (std::size_t)std::max(0, faceCounts[face]);
            }
            const GfMatrix4d toWorld = xforms.GetLocalToWorldTransform(usdPrim);
            for (const GeoIndex face : prim.second) {
                if ((face < 0) || ((std::size_t)face >= faceCounts.size()) || (starts[(std::size_t)face + 1] > faceIndices.size())) {
                    continue;
                }
                int count = 0;
                for (std::size_t corner = starts[(std::size_t)face]; corner < starts[(std::size_t)face + 1]; ++corner) {
                    const int point = faceIndices[corner];
                    if ((point >= 0) && ((std::size_t)point < positions.size())) {
                        resolved.corners.push_back(toWorld.Transform(GfVec3d(positions[(std::size_t)point])));
                        ++count;
                    }
                }
                resolved.counts.push_back(count);
            }
        }
        std::lock_guard<std::mutex> lock(displayResolvedMutex);
        displayResolved = std::move(resolved);
    } // resolveDisplayHighlight

    /**
     * @brief The highlighted faces, then points, as last resolved, over everything. The faces are
     * drawn here rather than by Storm, which mixes its selection colour in before lighting, so a
     * face lit black (a scene without lights, or a face turned from the light) would show none of
     * it. Needs no stage lock.
     **/
    void drawOverlayLines(const GfFrustum& frustum,
                          const SceneOverlayLines& lines)
    {
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        // Pulled a hair towards the eye so that a line wins over the surface and wire it lies on,
        // while the geometry in front of it still hides it.
        glDepthRange(0., 0.99999);
        glLineWidth(lines.width);
        glColor4f(lines.colour[0], lines.colour[1], lines.colour[2], 1.f);
        glBegin(GL_LINES);
        for (std::size_t i = 0; i + 1 < lines.points.size(); i += 2) {
            const std::array<float, 3>& a = lines.points[i];
            const std::array<float, 3>& b = lines.points[i + 1];
            glVertex3f(a[0], a[1], a[2]);
            glVertex3f(b[0], b[1], b[2]);
        }
        glEnd();
        glLineWidth(1.f);
        glDepthRange(0., 1.);
        glDepthMask(GL_TRUE);
        glDisable(GL_DEPTH_TEST);

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }

    void drawDisplayHighlight(const GfFrustum& frustum)
    {
        std::lock_guard<std::mutex> lock(displayResolvedMutex);
        const DisplayResolved& r = displayResolved;
        if (!r.valid || (r.points.empty() && r.corners.empty())) {
            return;
        }

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeProjectionMatrix().GetArray());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixd(frustum.ComputeViewMatrix().GetArray());

        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        if (!r.corners.empty()) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glColor4f(1.f, 0.6f, 0.f, 0.4f);
            glBegin(GL_TRIANGLES);
            std::size_t first = 0;
            for (const int count : r.counts) {
                for (int corner = 1; corner + 1 < count; ++corner) {
                    const GfVec3d& a = r.corners[first];
                    const GfVec3d& b = r.corners[first + (std::size_t)corner];
                    const GfVec3d& c = r.corners[first + (std::size_t)corner + 1];
                    glVertex3d(a[0], a[1], a[2]);
                    glVertex3d(b[0], b[1], b[2]);
                    glVertex3d(c[0], c[1], c[2]);
                }
                first += (std::size_t)count;
            }
            glEnd();
            glDisable(GL_BLEND);
            glColor4f(1.f, 0.6f, 0.f, 1.f);
            glBegin(GL_LINES);
            first = 0;
            for (const int count : r.counts) {
                for (int corner = 0; corner < count; ++corner) {
                    const GfVec3d& a = r.corners[first + (std::size_t)corner];
                    const GfVec3d& b = r.corners[first + (std::size_t)((corner + 1) % count)];
                    glVertex3d(a[0], a[1], a[2]);
                    glVertex3d(b[0], b[1], b[2]);
                }
                first += (std::size_t)count;
            }
            glEnd();
        }
        if (!r.points.empty()) {
            glDisable(GL_BLEND);
            glPointSize(7.f);
            glColor4f(1.f, 0.6f, 0.f, 1.f);
            glBegin(GL_POINTS);
            for (const GfVec3d& p : r.points) {
                glVertex3d(p[0], p[1], p[2]);
            }
            glEnd();
            glPointSize(1.f);
        }

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
    } // drawDisplayHighlight

    // Tells the box worker the frame's time and the stage's version. Needs stageMutex.
    void feedBoxes()
    {
        if (boxes) {
            boxes->setTime(timeCode());
            boxes->setStageVersion(stageEditCount, stageLoadEditCount);
        }
    }

    // Tells the stand-in's worker the rules, the time and the stage's version. Main thread, with
    // stageMutex.
    void feedStandInBoxes()
    {
        if (standInBoxes && (standInEnabled || drawFilling)) {
            {
                std::lock_guard<std::mutex> rulesLock(rulesMutex);
                if (!standInRulesFed || (standInRulesVersion != drawRulesVersion)) {
                    if (!standInRulesFed) {
                        // Rules, time and version may all be those it starts with, which ask for nothing.
                        standInBoxes->relist();
                    }
                    standInBoxes->setRules(drawRules);
                    standInRulesVersion = drawRulesVersion;
                    standInRulesFed = true;
                }
            }
            standInBoxes->setTime(timeCode());
            standInBoxes->setStageVersion(stageEditCount + stageLoadEditCount);
        }
    }

    bool hasBoxes() const
    {
        const SceneDrawBoxes::ListPtr list = boxes ? boxes->getList() : SceneDrawBoxes::ListPtr();

        return (list && !list->boxes.empty()) || hasBudgetBoxes() || hasHeldBoxes();
    }

    bool hasBudgetBoxes() const
    {
        const SceneDrawBoxes::BudgetPtr budget = currentBudget();

        return budget && (budgetBoxes != SceneViewportRenderer::eBudgetBoxesOff)
            && !budget->budgetBoxSet.empty() && solvedForCurrentUnits(budget);
    }

    // Needs stageMutex. A frame from another camera holds the budget as it is until the next
    // request, which the main thread makes once the camera rests.
    void noteFrameCamera(const GfFrustum& frustum)
    {
        SceneViewBudget::Camera camera;
        camera.eye = frustum.GetPosition();
        camera.viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
        camera.valid = true;
        {
            std::lock_guard<std::mutex> lock(budgetMutex);
            if (camera == frameCamera) {
                return;
            }
            frameCamera = camera;
            frameCameraAt = std::chrono::steady_clock::now();
            frameCameraFrames = budgetFramesRendered;
        }
        ++frameCameraSerial;
        if (boxes) {
            boxes->cancelBudget();
        }
    }

    // Written on the thread holding the engine, read where the overlays are drawn, which with a
    // render thread is the main thread.
    void setAppliedBudget(const SceneDrawBoxes::BudgetPtr& budget)
    {
        std::lock_guard<std::mutex> lock(budgetMutex);
        appliedBudget = budget;
    }

    // A budget the worker solved, or dropped, after the last frame took one in. Nothing else asks
    // for that frame once the camera rests.
    bool budgetOwed() const
    {
        if (!budgetServiceable || !boxes) {
            return false;
        }
        const SceneDrawBoxes::BudgetPtr budget = boxes->getBudget();

        return (budget != currentBudget()) && (!budget || solvedForCurrentUnits(budget));
    }

    // A draw state change, time change or stage edit since the solve makes the budget's units another
    // scene's: its boxes may stand for what is hidden now, its masks for other instances. Loads do
    // not: what they bring is held back while a budget is in place, and a budget solved without it
    // in decides what is drawn of everything else, so waiting for a count that a long load keeps
    // restarting would leave the scene without one.
    bool solvedForCurrentUnits(const SceneDrawBoxes::BudgetPtr& budget) const
    {
        return budget && budget->units && boxes && (budget->units->drawnGeneration == boxes->getDrawnGeneration());
    }

    // On the render thread, once budget is applied: where the time from the camera's stop to it went.
    void noteBudgetApplied(const SceneDrawBoxes::Budget& budget,
                           std::chrono::steady_clock::time_point applyStart)
    {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        budgetFrameOwed = true;
        budgetAppliedAt = now;
        double stopToSolveMs = 0.;
        {
            std::lock_guard<std::mutex> lock(budgetMutex);
            // A camera that moved after the request makes it another stop's.
            const bool stopped = (frameCameraAt != std::chrono::steady_clock::time_point()) && (frameCameraAt <= budget.requestedAt);
            stopToSolveMs = stopped ? msBetween(frameCameraAt, budget.solveStartedAt) : -1.;
            budgetStats.stopToSolveMs = stopToSolveMs;
            budgetStats.requestToSolveMs = msBetween(budget.requestedAt, budget.solveStartedAt);
            budgetStats.applyMs = msBetween(applyStart, now);
            budgetStats.solveToApplyMs = msBetween(budget.solveStartedAt, now);
            budgetStats.firstFrameMs = -1.;
            budgetStats.stopToFrameMs = -1.;
        }
        if (drawTiming) {
            if (stopToSolveMs >= 0.) {
                noteSpan("budgetStopToSolve", stopToSolveMs);
            }
            noteSpan("budgetSolve", budget.solveMs);
            noteSpan("budgetBoxes", budget.boxesMs);
        }
    }

    static double msBetween(std::chrono::steady_clock::time_point from,
                            std::chrono::steady_clock::time_point to)
    {
        return (from == std::chrono::steady_clock::time_point()) ? -1. : std::chrono::duration<double, std::milli>(to - from).count();
    }

    // On the render thread, after the render calls of a frame.
    void noteBudgetFrameRendered()
    {
        ++budgetFramesRendered;
        if (!budgetFrameOwed) {
            return;
        }
        budgetFrameOwed = false;
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        double firstFrameMs = 0.;
        double stopToFrameMs = 0.;
        {
            std::lock_guard<std::mutex> lock(budgetMutex);
            firstFrameMs = msBetween(budgetAppliedAt, now);
            stopToFrameMs = msBetween(frameCameraAt, now);
            budgetStats.firstFrameMs = firstFrameMs;
            budgetStats.stopToFrameMs = stopToFrameMs;
            budgetStats.stopToFrameFrames = budgetFramesRendered - frameCameraFrames;
        }
        if (drawTiming) {
            noteSpan("budgetFirstFrame", firstFrameMs);
            if (stopToFrameMs >= 0.) {
                noteSpan("budgetStopToFrame", stopToFrameMs);
            }
        }
    }

    SceneDrawBoxes::BudgetPtr currentBudget() const
    {
        std::lock_guard<std::mutex> lock(budgetMutex);

        return appliedBudget;
    }

    /**
     * Needs stageMutex, before the frame's render. The prims a load brings in reach Hydra held while
     * a budget is in place, and go once a budget solved with them in is: the one in place would
     * draw them whole until then. The boxes are fed first, so that a hold's epoch is a request made
     * after the stage it came in with. Returns whether the holds changed.
     */
    bool serviceBudgetHolds(SceneDrawFilter* filter)
    {
        const std::size_t heldBefore = filter->getBudgetHeldCount();
        const bool holding = appliedBudget && appliedBudget->units && filter->isBudgetBound();
        budgetHolding = holding;
        if (!holding) {
            filter->setBudgetHolding(false);
            filter->releaseBudgetHolds((std::numeric_limits<unsigned long long>::max)());
            budgetCoveredLoadEdits = stageLoadEditCount.load();
            serviceHeldArrivals(false, 0);

            return filter->getBudgetHeldCount() != heldBefore;
        }
        feedBoxes();
        if (heldBefore != 0) {
            filter->stampBudgetHolds(boxes->getContentGeneration());
            filter->releaseBudgetHolds(appliedBudget->units->contentGeneration);
        }
        if (filter->getBudgetHeldCount() == 0) {
            budgetCoveredLoadEdits = absorbedLoadEditCount.load();
        }
        // With nothing held and every load in Hydra, what came in is drawn or demoted already.
        serviceHeldArrivals((filter->getBudgetHeldCount() != 0) || (stageLoadEditCount != absorbedLoadEditCount), appliedBudget->units->contentGeneration);
        // An edit's prims come at once, as before; a load's alone wait.
        filter->setBudgetHolding((stageLoadEditCount != absorbedLoadEditCount) && (stageEditCount == absorbedEditCount));

        return filter->getBudgetHeldCount() != heldBefore;
    }

    /**
     * After the boxes are fed, on the thread holding the engine. Takes in what the load thread boxed,
     * and drops what the budget solved against applied's content generation, or a later one, takes
     * in, as the filter releases its holds; without held, everything. A box also goes once the
     * rules take its prim away, or the stage no longer has it loaded: no budget need be solved for
     * that, and none may be while the camera moves.
     */
    void serviceHeldArrivals(bool held,
                             U64 applied)
    {
        std::vector<std::pair<SdfPath, std::vector<SceneDrawBoxes::Box>>> taken;
        {
            std::lock_guard<std::mutex> lock(arrivalsMutex);
            taken.swap(arrivals);
        }
        bool changed = false;
        if (!held) {
            changed = !heldArrivals.empty();
            heldArrivals.clear();
        } else {
            std::vector<SdfPath> arrived;
            for (std::pair<SdfPath, std::vector<SceneDrawBoxes::Box>>& arrival : taken) {
                for (std::map<SdfPath, HeldArrival>::iterator it = heldArrivals.lower_bound(arrival.first); (it != heldArrivals.end()) && it->first.HasPrefix(arrival.first);) {
                    it = heldArrivals.erase(it);
                    changed = true;
                }
                // An earlier arrival above it boxed what this one brings, as an unloaded payload.
                for (SdfPath at = arrival.first.GetParentPath(); !at.IsEmpty(); at = at.GetParentPath()) {
                    const std::map<SdfPath, HeldArrival>::iterator above = heldArrivals.find(at);
                    if (above != heldArrivals.end()) {
                        changed = dropHeldBoxes(&above->second.boxes, [&arrival](const SdfPath& path) { return path.HasPrefix(arrival.first); }) || changed;
                    }
                }
                if (!arrival.second.empty()) {
                    HeldArrival& entry = heldArrivals[arrival.first];
                    entry.boxes = std::move(arrival.second);
                    arrived.push_back(arrival.first);
                    changed = true;
                }
            }
            const U64 epoch = boxes->getContentGeneration();
            for (std::map<SdfPath, HeldArrival>::iterator it = heldArrivals.begin(); it != heldArrivals.end();) {
                if (!it->second.stamped) {
                    it->second.epoch = epoch;
                    it->second.stamped = true;
                }
                if (it->second.epoch <= applied) {
                    it = heldArrivals.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
            const Span span(this, "heldCheck");
            changed = dropGoneHeldBoxes(arrived) || changed;
        }
        if (!changed) {
            return;
        }
        const Span span(this, "heldRebuild");
        std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> set;
        if (!heldArrivals.empty()) {
            std::vector<SceneDrawBoxes::Box> all;
            for (const std::pair<const SdfPath, HeldArrival>& entry : heldArrivals) {
                all.insert(all.end(), entry.second.boxes.begin(), entry.second.boxes.end());
            }
            set = std::make_shared<const SceneDrawBoxes::BudgetBoxSet>(SceneDrawBoxes::gprimBudgetBoxes(std::move(all)));
        }
        std::lock_guard<std::mutex> lock(budgetMutex);
        heldBoxSet = set;
    }

    // Returns whether any of boxes went.
    static bool dropHeldBoxes(std::vector<SceneDrawBoxes::Box>* boxes,
                              const std::function<bool(const SdfPath&)>& gone)
    {
        const std::size_t before = boxes->size();

        boxes->erase(std::remove_if(boxes->begin(), boxes->end(), [&gone](const SceneDrawBoxes::Box& box) { return gone(box.path); }), boxes->end());

        return boxes->size() != before;
    }

    /**
     * Needs stageMutex. Drops the held boxes of prims the rules take away or the stage no longer
     * has, and the entries of roots no longer loaded: all of them after an edit of the stage;
     * after an edit of the rules alone, those the rules that changed reach; and those of arrived,
     * which the load thread boxed under rules that may not be the current ones. An unload comes
     * in as an arrival. Returns whether any went.
     */
    bool dropGoneHeldBoxes(const std::vector<SdfPath>& arrived)
    {
        // Only this thread writes heldRules, so reading it past rulesMutex is safe.
        const SceneDrawFilter::Rules& rules = heldRules;
        std::vector<SdfPath> changed;
        bool all = false;
        {
            std::lock_guard<std::mutex> lock(rulesMutex);
            all = (stageEditCount != heldStageEditCount);
            heldStageEditCount = stageEditCount;
            if (drawRulesVersion != heldRulesVersion) {
                if (!all && !heldArrivals.empty()) {
                    changed = SceneDrawFilter::changedRules(heldRules, drawRules);
                }
                heldRules = drawRules;
                heldRulesVersion = drawRulesVersion;
            }
            if (heldArrivals.empty() || (!all && changed.empty() && arrived.empty())) {
                return false;
            }
        }
        const UsdStageRefPtr stage = sceneStage ? sceneStage->getStage() : UsdStageRefPtr();
        bool changedBoxes = false;
        const auto check = [&](std::map<SdfPath, HeldArrival>::iterator it) {
            const UsdPrim root = stage ? stage->GetPrimAtPath(it->first) : UsdPrim();
            if (root && root.IsLoaded() && !rulesTakeAway(rules, it->first)) {
                changedBoxes = dropHeldBoxes(&it->second.boxes, [&rules, &stage](const SdfPath& path) { return !stage->GetPrimAtPath(path) || rulesTakeAway(rules, path); }) || changedBoxes;
                if (!it->second.boxes.empty()) {
                    return std::next(it);
                }
            }
            changedBoxes = true;

            return heldArrivals.erase(it);
        };
        if (all) {
            for (std::map<SdfPath, HeldArrival>::iterator it = heldArrivals.begin(); it != heldArrivals.end();) {
                it = check(it);
            }

            return changedBoxes;
        }
        for (const SdfPath& path : arrived) {
            const std::map<SdfPath, HeldArrival>::iterator found = heldArrivals.find(path);
            if (found != heldArrivals.end()) {
                check(found);
            }
        }
        if (changed.empty()) {
            return changedBoxes;
        }
        // The stage is as it was at the last check, so only what the changed rules reach can go.
        for (std::map<SdfPath, HeldArrival>::iterator it = heldArrivals.begin(); it != heldArrivals.end();) {
            const SceneDrawFilter::RuleReachEnum reach = SceneDrawFilter::ruleChangeReach(changed, it->first);
            if (reach == SceneDrawFilter::eRuleReachNone) {
                ++it;
                continue;
            }
            if ((reach == SceneDrawFilter::eRuleReachAll) && rulesTakeAway(rules, it->first)) {
                it = heldArrivals.erase(it);
                changedBoxes = true;
                continue;
            }
            changedBoxes = dropHeldBoxes(&it->second.boxes, [&rules, &changed](const SdfPath& path) {
                               return (SceneDrawFilter::ruleChangeReach(changed, path) == SceneDrawFilter::eRuleReachAll) && rulesTakeAway(rules, path);
                           })
                || changedBoxes;
            if (it->second.boxes.empty()) {
                it = heldArrivals.erase(it);
                changedBoxes = true;
            } else {
                ++it;
            }
        }

        return changedBoxes;
    }

    std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> currentHeldBoxes() const
    {
        std::lock_guard<std::mutex> lock(budgetMutex);

        return heldBoxSet;
    }

    bool hasHeldBoxes() const
    {
        if (budgetBoxes == SceneViewportRenderer::eBudgetBoxesOff) {
            return false;
        }
        const std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> set = currentHeldBoxes();

        return set && !set->empty();
    }

    // Needs stageMutex, on the thread holding the engine. Storm's filter alone takes the budget.
    void serviceBudget(SceneDrawFilter* filter)
    {
        const Span serviceSpan(this, "budgetService");
        const bool storm = (rendererId == kRenderDelegateStormId);
        bool changed = false;
        budgetServiceable = filter && storm;
        if (!filter) {
            changed = (appliedBudget != nullptr);
            setAppliedBudget(SceneDrawBoxes::BudgetPtr());
        } else {
            if (filter->isBudgetBound() != storm) {
                // Binding starts from no budget, and unbinding clears it.
                filter->setBudgetBound(storm);
                setAppliedBudget(SceneDrawBoxes::BudgetPtr());
                changed = true;
            }
            SceneDrawBoxes::BudgetPtr budget = (storm && boxes) ? boxes->getBudget() : SceneDrawBoxes::BudgetPtr();
            // The worker solves again for the units now; until then what is applied holds, the
            // draw states winning over it in the filter.
            if (budget && !solvedForCurrentUnits(budget)) {
                if (budget->serial != refusedBudgetSerial) {
                    refusedBudgetSerial = budget->serial;
                    std::lock_guard<std::mutex> lock(budgetMutex);
                    ++budgetStats.solvesRefused;
                }
                budget = appliedBudget;
            }
            if (budget != appliedBudget) {
                const std::chrono::steady_clock::time_point applyStart = std::chrono::steady_clock::now();
                {
                    const Span span(this, "budgetApply");
                    filter->applyBudget(budget ? budget->filter : SceneDrawFilter::Budget());
                }
                setAppliedBudget(budget);
                ++budgetApplies;
                changed = true;
                if (budget) {
                    noteBudgetApplied(*budget, applyStart);
                }
            }
            const Span span(this, "budgetHolds");
            changed = serviceBudgetHolds(filter) || changed;
        }
        const bool record = recordBudget;
        // The filter forgets the holds of prims Hydra lost after a render, which none of the above sees.
        const std::size_t held = filter ? filter->getBudgetHeldCount() : 0;
        if (!changed && (record == recordedBudget) && (held == publishedHeld)) {
            return;
        }
        recordedBudget = record;
        publishedHeld = held;
        std::lock_guard<std::mutex> lock(budgetMutex);
        SceneViewportRenderer::BudgetStats& stats = budgetStats;
        stats.bound = filter && filter->isBudgetBound();
        stats.serial = appliedBudget ? appliedBudget->serial : 0;
        const SceneViewBudget::Result none;
        const SceneViewBudget::Result& result = appliedBudget ? appliedBudget->result : none;
        stats.counted = result.counted;
        stats.drawn = result.drawn;
        stats.limit = result.limit;
        stats.demoted = result.demotedCount;
        stats.culled = result.culledCount;
        stats.aloneOverLimit = result.aloneOverLimit.IsEmpty() ? std::string() : result.aloneOverLimit.GetString();
        stats.aloneOverLimitInstance = result.aloneOverLimitIsInstance ? (long long)result.aloneOverLimitInstance : -1;
        stats.hidden = filter ? filter->getBudgetHiddenCount() : 0;
        stats.masked = filter ? filter->getBudgetMaskedInstanceCount() : 0;
        stats.facedMeshes = filter ? filter->getBudgetFacedMeshCount() : 0;
        stats.held = held;
        stats.applies = budgetApplies;
        for (int axis = 0; axis < 3; ++axis) {
            stats.eye[axis] = appliedBudget ? appliedBudget->camera.eye[axis] : 0.;
        }
        stats.demoteDistance = result.demoteDistance;
        stats.demotedPaths.clear();
        stats.culledPaths.clear();
        stats.fractionedPaths.clear();
        if (record) {
            for (const SdfPath& path : result.demoted) {
                stats.demotedPaths.push_back(path.GetString());
            }
            for (const SdfPath& path : result.culled) {
                stats.culledPaths.push_back(path.GetString());
            }
            for (const auto& instancer : result.instancers) {
                const SceneViewBudget::InstancerResult& instances = instancer.second;
                const std::size_t count = std::max({ instances.demoted.size(), instances.culled.size(), instances.kept.size() });
                for (std::size_t i = 0; i < count; ++i) {
                    const std::string path = instancer.first.GetString() + "[" + std::to_string(i) + "]";
                    if ((i < instances.culled.size()) && instances.culled[i]) {
                        stats.culledPaths.push_back(path);
                    } else if ((i < instances.demoted.size()) && instances.demoted[i]) {
                        stats.demotedPaths.push_back(path);
                    } else if ((i < instances.kept.size()) && !instances.kept[i]) {
                        stats.fractionedPaths.push_back(path);
                    }
                }
            }
            std::sort(stats.demotedPaths.begin(), stats.demotedPaths.end());
            std::sort(stats.culledPaths.begin(), stats.culledPaths.end());
            std::sort(stats.fractionedPaths.begin(), stats.fractionedPaths.end());
        }
    }

    bool ensureBoxProgram()
    {
        if (boxProgram) {
            return true;
        }
        const GLuint vertex = glCreateShader(GL_VERTEX_SHADER);
        const GLuint fragment = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vertex, 1, &kBoxVertexShader, nullptr);
        glShaderSource(fragment, 1, &kBoxFragmentShader, nullptr);
        glCompileShader(vertex);
        glCompileShader(fragment);
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);

            return false;
        }
        boxProgram = program;
        makeBoxBuffers(&boxBuffers);
        makeBoxBuffers(&standInBuffers);

        return true;
    } // ensureBoxProgram

    static void makeBoxBuffers(BoxBuffers* buffers)
    {
        const auto makeVao = [](GLuint* vao, GLuint* shape, GLuint* instances, const GLfloat* vertices, GLsizeiptr size) {
            glGenVertexArrays(1, vao);
            glGenBuffers(1, shape);
            glGenBuffers(1, instances);
            glBindVertexArray(*vao);
            glBindBuffer(GL_ARRAY_BUFFER, *shape);
            glBufferData(GL_ARRAY_BUFFER, size, vertices, GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
            glBindBuffer(GL_ARRAY_BUFFER, *instances);
            for (GLuint attribute = 1; attribute <= 3; ++attribute) {
                glEnableVertexAttribArray(attribute);
                glVertexAttribPointer(attribute, 3, GL_FLOAT, GL_FALSE, kBoxFloats * sizeof(GLfloat), reinterpret_cast<const void*>((attribute - 1) * 3 * sizeof(GLfloat)));
                glVertexAttribDivisor(attribute, 1);
            }
        };
        makeVao(&buffers->boxVao, &buffers->boxEdgeBuffer, &buffers->boxInstanceBuffer, kBoxEdges, sizeof(kBoxEdges));
        makeVao(&buffers->markerVao, &buffers->markerArmBuffer, &buffers->markerInstanceBuffer, kMarkerArms, sizeof(kMarkerArms));
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        buffers->uploaded.reset();
    }

    static void releaseBoxBuffers(BoxBuffers* buffers)
    {
        if (buffers->boxVao) {
            glDeleteVertexArrays(1, &buffers->boxVao);
            glDeleteBuffers(1, &buffers->boxEdgeBuffer);
            glDeleteBuffers(1, &buffers->boxInstanceBuffer);
            glDeleteVertexArrays(1, &buffers->markerVao);
            glDeleteBuffers(1, &buffers->markerArmBuffer);
            glDeleteBuffers(1, &buffers->markerInstanceBuffer);
        }
        *buffers = BoxBuffers();
    }

    // Which boxes hold a selected prim: every box drawn for the prim or one of its ancestors.
    void findHighlightedBoxes(const SceneDrawBoxes::List& list,
                              std::vector<bool>* highlighted) const
    {
        highlighted->assign(list.boxes.size(), false);
        if (selected.empty()) {
            return;
        }
        std::unordered_set<SdfPath, SdfPath::Hash> lit;
        for (const std::string& path : selected) {
            if (!SdfPath::IsValidPathString(path)) {
                continue;
            }
            for (SdfPath at(path); !at.IsEmpty() && !at.IsAbsoluteRootPath(); at = at.GetParentPath()) {
                if (!lit.insert(at).second) {
                    break;
                }
            }
        }
        for (std::size_t index = 0; index < list.boxes.size(); ++index) {
            (*highlighted)[index] = (lit.count(list.boxes[index].path) != 0);
        }
    }

    // The box's projected centre and screen rectangle, if its centre is in front of the eye.
    void recordDrawnBox(const SceneGizmo::View& view,
                        const SceneDrawBoxes::Box& box,
                        bool highlighted)
    {
        static const char* const kKindNames[] = { "box", "unloaded", "marker", "pending" };
        DrawnBox drawn;
        GfVec2d centre;
        if (!SceneGizmo::project(view, (GfVec3d(box.min) + GfVec3d(box.max)) * 0.5, &centre)) {
            return;
        }
        drawn.path = box.path.GetString();
        drawn.kind = kKindNames[box.kind];
        drawn.highlighted = highlighted;
        drawn.x = centre[0];
        drawn.y = centre[1];
        drawn.left = drawn.right = centre[0];
        drawn.top = drawn.bottom = centre[1];
        for (int corner = 0; corner < 8; ++corner) {
            const GfVec3d at((corner & 1) ? box.max[0] : box.min[0], (corner & 2) ? box.max[1] : box.min[1], (corner & 4) ? box.max[2] : box.min[2]);
            GfVec2d p;
            if (SceneGizmo::project(view, at, &p)) {
                drawn.left = std::min(drawn.left, p[0]);
                drawn.right = std::max(drawn.right, p[0]);
                drawn.top = std::min(drawn.top, p[1]);
                drawn.bottom = std::max(drawn.bottom, p[1]);
            }
        }
        drawnBoxes.push_back(drawn);
    }

    // Puts list in buffers unless they hold it already with valid colours. Unloaded rows and markers
    // are tinted; a pending row's marker is grey; a box holding a selected prim takes the guides'
    // selection colour; any other is boxColour.
    void uploadBoxes(BoxBuffers* buffers,
                     const SceneDrawBoxes::ListPtr& list,
                     bool coloursValid,
                     const GfVec3f& boxColour)
    {
        if ((list == buffers->uploaded) && coloursValid) {
            return;
        }
        findHighlightedBoxes(*list, &buffers->highlighted);
        std::vector<GLfloat> boxData;
        std::vector<GLfloat> markerData;
        for (std::size_t index = 0; index < list->boxes.size(); ++index) {
            const SceneDrawBoxes::Box& box = list->boxes[index];
            GfVec3f colour = boxColour;
            if (buffers->highlighted[index]) {
                colour = GfVec3f(1.f, 0.8f, 0.1f);
            } else if ((box.kind == SceneDrawBoxes::eKindUnloaded) || (box.kind == SceneDrawBoxes::eKindMarker)) {
                colour = GfVec3f(0.95f, 0.7f, 0.35f);
            } else if (box.kind == SceneDrawBoxes::eKindPending) {
                colour = GfVec3f(0.6f, 0.6f, 0.6f);
            }
            std::vector<GLfloat>& data = ((box.kind == SceneDrawBoxes::eKindMarker) || (box.kind == SceneDrawBoxes::eKindPending)) ? markerData : boxData;
            data.insert(data.end(), { box.min[0], box.min[1], box.min[2], box.max[0], box.max[1], box.max[2], colour[0], colour[1], colour[2] });
        }
        glBindBuffer(GL_ARRAY_BUFFER, buffers->boxInstanceBuffer);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(boxData.size() * sizeof(GLfloat)), boxData.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, buffers->markerInstanceBuffer);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(markerData.size() * sizeof(GLfloat)), markerData.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        buffers->boxInstances = GLsizei(boxData.size() / kBoxFloats);
        buffers->markerInstances = GLsizei(markerData.size() / kBoxFloats);
        buffers->uploaded = list;
    }

    // One draw call for the boxes and one for the markers, however many, depth-tested against the
    // depth buffer bound.
    void drawBoxBuffers(const BoxBuffers& buffers,
                        const GfFrustum& frustum,
                        int width,
                        int height) const
    {
        // GfMatrix4d is row-major with row vectors, so its memory is what GL reads as column-major
        // with column vectors, and view * projection here is projection * view there.
        const GfMatrix4f viewProjection(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix());
        glUseProgram(boxProgram);
        glUniformMatrix4fv(glGetUniformLocation(boxProgram, "viewProjection"), 1, GL_FALSE, viewProjection.GetArray());
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        glDisable(GL_BLEND);
        glLineWidth(1.f);
        glUniform1i(glGetUniformLocation(boxProgram, "markers"), 0);
        glBindVertexArray(buffers.boxVao);
        glDrawArraysInstanced(GL_LINES, 0, 24, buffers.boxInstances);
        glUniform1i(glGetUniformLocation(boxProgram, "markers"), 1);
        glUniform2f(glGetUniformLocation(boxProgram, "markerScale"), 2.f * kMarkerPixels / float(width), 2.f * kMarkerPixels / float(height));
        glBindVertexArray(buffers.markerVao);
        glDrawArraysInstanced(GL_LINES, 0, 4, buffers.markerInstances);
        glBindVertexArray(0);
        glUseProgram(0);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glDisable(GL_DEPTH_TEST);
    }

    // The boxes of the rows the draw states box, depth-tested against the frame's depth like the
    // guides.
    void drawBoxes(const GfFrustum& frustum,
                   int width,
                   int height)
    {
        const SceneDrawBoxes::ListPtr list = boxes ? boxes->getList() : SceneDrawBoxes::ListPtr();

        boxesDrawn = 0;
        markersDrawn = 0;
        drawnBoxList.reset();
        drawnBoxes.clear();
        if (!list || list->boxes.empty() || !ensureBoxProgram()) {
            return;
        }
        uploadBoxes(&boxBuffers, list, boxColoursValid.exchange(true), GfVec3f(0.55f, 0.75f, 0.95f));
        if ((boxBuffers.boxInstances == 0) && (boxBuffers.markerInstances == 0)) {
            return;
        }
        drawnBoxList = list;
        if (recordDrawnBoxes) {
            const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
            for (std::size_t index = 0; index < list->boxes.size(); ++index) {
                recordDrawnBox(view, list->boxes[index], boxBuffers.highlighted[index]);
            }
        }
        drawBoxBuffers(boxBuffers, frustum, width, height);
        boxesDrawn = int(boxBuffers.boxInstances);
        markersDrawn = int(boxBuffers.markerInstances);
    } // drawBoxes

    bool ensureBudgetBoxesProgram()
    {
        if (budgetBoxProgram) {
            return true;
        }
        const GLuint vertex = glCreateShader(GL_VERTEX_SHADER);
        const GLuint fragment = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vertex, 1, &kBudgetBoxVertexShader, nullptr);
        glShaderSource(fragment, 1, &kBudgetBoxFragmentShader, nullptr);
        glCompileShader(vertex);
        glCompileShader(fragment);
        const GLuint program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);

            return false;
        }
        budgetBoxProgram = program;
        const GLfloat* shapes[3] = { kBoxEdges, kBoxFaces, kMarkerArms };
        const GLsizeiptr sizes[3] = { sizeof(kBoxEdges), sizeof(kBoxFaces), sizeof(kMarkerArms) };
        glGenVertexArrays(3, budgetBoxVaos);
        glGenBuffers(3, budgetBoxShapes);
        glGenBuffers(2, budgetBoxRows);
        glGenBuffers(2, heldBoxRows);
        for (int shape = 0; shape < 3; ++shape) {
            glBindVertexArray(budgetBoxVaos[shape]);
            glBindBuffer(GL_ARRAY_BUFFER, budgetBoxShapes[shape]);
            glBufferData(GL_ARRAY_BUFFER, sizes[shape], shapes[shape], GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
            glBindBuffer(GL_ARRAY_BUFFER, budgetBoxRows[0]);
            for (GLuint attribute = 1; attribute <= 4; ++attribute) {
                glEnableVertexAttribArray(attribute);
                glVertexAttribDivisor(attribute, 1);
            }
        }
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        uploadedBudgetBoxes.reset();
        uploadingBudgetBoxes.reset();
        uploadedHeldBoxes.reset();
        uploadingHeldBoxes.reset();
        budgetBoxesUploading = false;

        return true;
    } // ensureBudgetBoxesProgram

    // Main thread. The worker built the rows ready to upload; a frame copies at most
    // kBudgetBoxUploadBytes of them into the one of buffers not drawn from, and the frames
    // meanwhile draw the last rows all in. True once rows are, drawn then flipping to them.
    bool uploadBoxRows(const std::vector<float>& rows,
                       bool restart,
                       const GLuint buffers[2],
                       int* drawn,
                       std::size_t* uploaded)
    {
        const std::size_t bytes = rows.size() * sizeof(GLfloat);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[1 - *drawn]);
        if (restart) {
            *uploaded = 0;
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(bytes), nullptr, GL_STATIC_DRAW);
        }
        const std::size_t slice = (std::min)(bytes - *uploaded, kBudgetBoxUploadBytes);
        if (slice > 0) {
            glBufferSubData(GL_ARRAY_BUFFER, GLintptr(*uploaded), GLsizeiptr(slice), reinterpret_cast<const char*>(rows.data()) + *uploaded);
            *uploaded += slice;
        }
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        if (*uploaded < bytes) {
            return false;
        }
        *drawn = 1 - *drawn;

        return true;
    }

    bool uploadBudgetBoxes(const SceneDrawBoxes::BudgetPtr& budget)
    {
        const bool restart = (uploadingBudgetBoxes != budget);
        uploadingBudgetBoxes = budget;
        if (!uploadBoxRows(budget->budgetBoxSet.rows, restart, budgetBoxRows, &drawnRows, &uploadingBytes)) {
            return false;
        }
        uploadedBudgetBoxes = budget;
        uploadingBudgetBoxes.reset();

        return true;
    }

    bool uploadHeldBoxes(const std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet>& set)
    {
        const bool restart = (uploadingHeldBoxes != set);
        uploadingHeldBoxes = set;
        if (!uploadBoxRows(set->rows, restart, heldBoxRows, &drawnHeldRows, &uploadingHeldBytes)) {
            return false;
        }
        uploadedHeldBoxes = set;
        uploadingHeldBoxes.reset();

        return true;
    }

    // The corners of a budget box's box in world space, mapped by its rows.
    static void budgetBoxCorners(const SceneDrawBoxes::BudgetBoxRange& range,
                                 const GLfloat* row,
                                 GfVec3d corners[8])
    {
        for (int corner = 0; corner < 8; ++corner) {
            const GfVec3d local((corner & 1) ? range.max[0] : range.min[0], (corner & 2) ? range.max[1] : range.min[1], (corner & 4) ? range.max[2] : range.min[2]);
            for (int axis = 0; axis < 3; ++axis) {
                corners[corner][axis] = local[0] * row[axis] + local[1] * row[3 + axis] + local[2] * row[6 + axis] + row[9 + axis];
            }
        }
    }

    void recordDrawnBudgetBoxes(const GfFrustum& frustum,
                                int width,
                                int height,
                                bool markers)
    {
        const SceneDrawBoxes::BudgetBoxSet& budgetBoxSet = drawnBudgetBoxes->budgetBoxSet;
        const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
        const auto record = [&](const SceneDrawBoxes::BudgetBoxRange& range, const GLfloat* row, const std::string& path, const char* kind) {
            GfVec3d corners[8];
            budgetBoxCorners(range, row, corners);
            GfVec2d centre;
            if (!SceneGizmo::project(view, (corners[0] + corners[7]) * 0.5, &centre)) {
                return;
            }
            DrawnBox drawn;
            drawn.path = path;
            drawn.kind = kind;
            drawn.x = drawn.left = drawn.right = centre[0];
            drawn.y = drawn.top = drawn.bottom = centre[1];
            for (int corner = 0; (corner < 8) && !markers && range.bounded; ++corner) {
                GfVec2d p;
                if (SceneGizmo::project(view, corners[corner], &p)) {
                    drawn.left = std::min(drawn.left, p[0]);
                    drawn.right = std::max(drawn.right, p[0]);
                    drawn.top = std::min(drawn.top, p[1]);
                    drawn.bottom = std::max(drawn.bottom, p[1]);
                }
            }
            drawnBoxes.push_back(drawn);
        };
        const GLfloat identity[kBudgetBoxRowFloats] = { 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f };
        for (const SceneDrawBoxes::Box& box : budgetBoxSet.boxes) {
            SceneDrawBoxes::BudgetBoxRange range;
            range.min = box.min;
            range.max = (box.kind == SceneDrawBoxes::eKindMarker) ? box.min : box.max;
            range.bounded = (box.kind != SceneDrawBoxes::eKindMarker);
            record(range, identity, box.path.GetString(), "budgetBox");
        }
        for (const SceneDrawBoxes::BudgetBoxCluster& cluster : budgetBoxSet.clusters) {
            SceneDrawBoxes::BudgetBoxRange range;
            range.min = GfVec3f(0.f);
            range.max = GfVec3f(1.f);
            record(range, &budgetBoxSet.rows[cluster.row * kBudgetBoxRowFloats], cluster.instancer.GetString() + "[" + std::to_string(cluster.instance) + "]",
                   "budgetBoxCluster");
        }
        for (const SceneDrawBoxes::BudgetBoxRange& range : budgetBoxSet.ranges) {
            if (range.kind != SceneDrawBoxes::eBudgetBoxRangeGroup) {
                continue;
            }
            const SceneDrawBoxes::BudgetBoxGroup& group = budgetBoxSet.groups[range.at];
            for (std::size_t at = 0; at < range.count; ++at) {
                record(range, &budgetBoxSet.rows[(range.first + at) * kBudgetBoxRowFloats], group.instancer.GetString() + "[" + std::to_string(group.indices[at]) + "]",
                       "budgetBoxInstance");
            }
        }
    } // recordDrawnBudgetBoxes

    // In the budget's tint, depth-tested against the frame's depth like the boxes: one instanced
    // draw for the gprims' boxes, one for their markers, and one per prototype of each instancer.
    // Shaded boxes write depth, so they hide one another.
    void drawBudgetBoxes(const GfFrustum& frustum,
                         int width,
                         int height)
    {
        drawnBudgetBoxes.reset();
        unsigned long long boxesShown = 0, instancesShown = 0, markersShown = 0;
        const int mode = budgetBoxes;
        const SceneDrawBoxes::BudgetPtr latest = hasBudgetBoxes() ? currentBudget() : SceneDrawBoxes::BudgetPtr();
        SceneDrawBoxes::BudgetPtr budget;
        if (latest && ensureBudgetBoxesProgram()) {
            budget = ((uploadedBudgetBoxes == latest) || uploadBudgetBoxes(latest)) ? latest : uploadedBudgetBoxes;
            // Boxes solved against other draw states may stand for what the user has hidden since.
            if (budget && (budget->units != latest->units)
                && !(budget->units && latest->units && (budget->units->drawnGeneration == latest->units->drawnGeneration))) {
                budget.reset();
            }
        } else {
            uploadingBudgetBoxes.reset();
        }
        // What a load brought in that the budget holds back, until a budget solved with it in is
        // applied: Hydra draws none of it meanwhile.
        const std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> latestHeld = hasHeldBoxes() ? currentHeldBoxes() : std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet>();
        std::shared_ptr<const SceneDrawBoxes::BudgetBoxSet> held;
        if (latestHeld && ensureBudgetBoxesProgram()) {
            // Rows not all in yet leave the last ones up: those boxes are of loads still held, or
            // the budget has their prims and the next frame drops them.
            held = ((uploadedHeldBoxes == latestHeld) || uploadHeldBoxes(latestHeld)) ? latestHeld : uploadedHeldBoxes;
        } else {
            uploadingHeldBoxes.reset();
            uploadedHeldBoxes.reset();
        }
        budgetBoxesUploading = bool(uploadingBudgetBoxes) || bool(uploadingHeldBoxes);
        unsigned long long heldShown = 0;
        if ((budget && !budget->budgetBoxSet.empty()) || (held && !held->empty())) {
            if (budget && !budget->budgetBoxSet.empty()) {
                drawnBudgetBoxes = budget;
                if (recordDrawnBoxes) {
                    recordDrawnBudgetBoxes(frustum, width, height, mode == SceneViewportRenderer::eBudgetBoxesMarker);
                }
            }
            const GfMatrix4f viewProjection(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix());
            glUseProgram(budgetBoxProgram);
            glUniformMatrix4fv(glGetUniformLocation(budgetBoxProgram, "viewProjection"), 1, GL_FALSE, viewProjection.GetArray());
            glUniform3fv(glGetUniformLocation(budgetBoxProgram, "tint"), 1, kBudgetBoxTint);
            glUniform2f(glGetUniformLocation(budgetBoxProgram, "markerScale"), 2.f * kMarkerPixels / float(width), 2.f * kMarkerPixels / float(height));
            const GLint boxMinAt = glGetUniformLocation(budgetBoxProgram, "boxMin");
            const GLint boxMaxAt = glGetUniformLocation(budgetBoxProgram, "boxMax");
            const GLint markersAt = glGetUniformLocation(budgetBoxProgram, "markers");
            const GLint shadedAt = glGetUniformLocation(budgetBoxProgram, "shaded");
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_LEQUAL);
            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            glLineWidth(1.f);
            const auto drawRanges = [&](const SceneDrawBoxes::BudgetBoxSet& set, GLuint buffer, unsigned long long* gprimsShown) {
                for (const SceneDrawBoxes::BudgetBoxRange& range : set.ranges) {
                    const bool marker = (mode == SceneViewportRenderer::eBudgetBoxesMarker) || !range.bounded;
                    const bool shaded = !marker && (mode == SceneViewportRenderer::eBudgetBoxesBoxShaded);
                    const int shape = marker ? 2 : (shaded ? 1 : 0);
                    glDepthMask(shaded ? GL_TRUE : GL_FALSE);
                    glUniform3f(boxMinAt, range.min[0], range.min[1], range.min[2]);
                    glUniform3f(boxMaxAt, range.max[0], range.max[1], range.max[2]);
                    glUniform1i(markersAt, marker ? 1 : 0);
                    glUniform1i(shadedAt, shaded ? 1 : 0);
                    glBindVertexArray(budgetBoxVaos[shape]);
                    glBindBuffer(GL_ARRAY_BUFFER, buffer);
                    for (GLuint attribute = 1; attribute <= 4; ++attribute) {
                        const std::size_t offset = (std::size_t(range.first) * kBudgetBoxRowFloats + (attribute - 1) * 3) * sizeof(GLfloat);
                        glVertexAttribPointer(attribute, 3, GL_FLOAT, GL_FALSE, kBudgetBoxRowFloats * sizeof(GLfloat), reinterpret_cast<const void*>(offset));
                    }
                    glDrawArraysInstanced(shaded ? GL_TRIANGLES : GL_LINES, 0, marker ? 4 : (shaded ? 36 : 24), GLsizei(range.count));
                    (range.kind == SceneDrawBoxes::eBudgetBoxRangeGprims ? *gprimsShown : instancesShown) += range.count;
                    if (marker) {
                        markersShown += range.count;
                    }
                }
            };
            if (budget && !budget->budgetBoxSet.empty()) {
                drawRanges(budget->budgetBoxSet, budgetBoxRows[drawnRows], &boxesShown);
            }
            if (held && !held->empty()) {
                drawRanges(*held, heldBoxRows[drawnHeldRows], &heldShown);
            }
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glUseProgram(0);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_LESS);
            glDisable(GL_DEPTH_TEST);
        }
        std::lock_guard<std::mutex> lock(budgetMutex);
        const bool shown = (boxesShown + instancesShown + heldShown) != 0;
        if (shown) {
            ++budgetStats.budgetBoxFrames;
        } else if ((budgetStats.budgetBoxCount + budgetStats.budgetBoxInstances + budgetStats.heldBoxCount) != 0) {
            ++budgetStats.budgetBoxDrops;
        }
        budgetStats.budgetBoxCount = boxesShown;
        budgetStats.budgetBoxInstances = instancesShown;
        if (heldShown != 0) {
            ++budgetStats.heldBoxFrames;
        } else if ((budgetStats.held != 0) && (mode != SceneViewportRenderer::eBudgetBoxesOff)) {
            ++budgetStats.heldBareFrames;
        }
        budgetStats.heldBoxCount = heldShown;
        budgetStats.budgetBoxMarkers = markersShown;
    } // drawBudgetBoxes

    // The budget box the last frame drew under the pixel (x, y), as pickBox() finds a box.
    bool pickBudgetBox(const GfFrustum& frustum,
                       int width,
                       int height,
                       int x,
                       int y,
                       std::string* path,
                       GfVec3d* point) const
    {
        if (!drawnBudgetBoxes) {
            return false;
        }
        SceneDrawBoxes::BudgetBoxHit hit;
        if (!SceneDrawBoxes::pickBudgetBox(drawnBudgetBoxes->budgetBoxSet, frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix(), width, height,
                                           GfVec2d(x + 0.5, y + 0.5), kMarkerPixels + kMarkerPickSlack,
                                           budgetBoxes == SceneViewportRenderer::eBudgetBoxesMarker, &hit)) {
            return false;
        }
        *path = hit.path.GetString();
        *point = hit.point;

        return true;
    }

    // The stand-in's wireframe boxes, in grey, over a view already cleared.
    void drawStandInBoxes(const GfFrustum& frustum,
                          int width,
                          int height)
    {
        const SceneDrawBoxes::ListPtr list = standInBoxes ? standInBoxes->getList() : SceneDrawBoxes::ListPtr();

        standInBoxesDrawn = 0;
        if (!list || list->boxes.empty() || !ensureBoxProgram()) {
            return;
        }
        uploadBoxes(&standInBuffers, list, standInColoursValid.exchange(true), GfVec3f(0.7f, 0.7f, 0.7f));
        drawBoxBuffers(standInBuffers, frustum, width, height);
        standInBoxesDrawn = int(standInBuffers.boxInstances + standInBuffers.markerInstances);
    }

    // Over a frame of the fill, the stand-in's boxes of the rows still to come in.
    void drawFillBoxes(const GfFrustum& frustum,
                       int width,
                       int height)
    {
        SceneDrawBoxes::ListPtr list;
        {
            std::lock_guard<std::mutex> lock(fillBoxMutex);
            list = fillBoxList;
        }
        if (!list || list->boxes.empty() || !ensureBoxProgram()) {
            return;
        }
        uploadBoxes(&fillBuffers, list, fillColoursValid.exchange(true), GfVec3f(0.7f, 0.7f, 0.7f));
        drawBoxBuffers(fillBuffers, frustum, width, height);
        fillDrawnList = list;
        standInBoxesDrawn = int(fillBuffers.boxInstances + fillBuffers.markerInstances);
    }

    bool hasFillBoxes() const
    {
        if (!fillBoxesShown || !drawFilling) {
            return false;
        }
        std::lock_guard<std::mutex> lock(fillBoxMutex);

        return fillBoxList && !fillBoxList->boxes.empty();
    }

    void releaseBoxesGL()
    {
        if (budgetBoxProgram) {
            glDeleteProgram(budgetBoxProgram);
            glDeleteVertexArrays(3, budgetBoxVaos);
            glDeleteBuffers(3, budgetBoxShapes);
            glDeleteBuffers(2, budgetBoxRows);
            glDeleteBuffers(2, heldBoxRows);
            budgetBoxProgram = 0;
            budgetBoxRows[0] = budgetBoxRows[1] = 0;
            heldBoxRows[0] = heldBoxRows[1] = 0;
            for (int shape = 0; shape < 3; ++shape) {
                budgetBoxVaos[shape] = 0;
                budgetBoxShapes[shape] = 0;
            }
        }
        uploadedBudgetBoxes.reset();
        uploadingBudgetBoxes.reset();
        uploadedHeldBoxes.reset();
        uploadingHeldBoxes.reset();
        budgetBoxesUploading = false;
        drawnBudgetBoxes.reset();
        if (boxProgram) {
            glDeleteProgram(boxProgram);
            boxProgram = 0;
        }
        releaseBoxBuffers(&boxBuffers);
        releaseBoxBuffers(&standInBuffers);
        releaseBoxBuffers(&fillBuffers);
        drawnBoxList.reset();
        fillDrawnList.reset();
    }

    // The overlays over the image in fbo. handleFrame is null when no handles are drawn.
    // stageReadable: stageMutex is held, and the guides may be built again. standIn: the stand-in's
    // boxes go first.
    void drawOverlayPass(unsigned int fbo,
                         const GfFrustum& frustum,
                         int width,
                         int height,
                         bool held,
                         const SceneGizmo::Frame* handleFrame,
                         bool handleSelection,
                         bool throughCamera,
                         bool stageReadable,
                         bool standIn)
    {
        drawnGuides.clear();
        boxesDrawn = 0;
        markersDrawn = 0;
        standInBoxesDrawn = 0;
        drawnBoxList.reset();
        drawnBudgetBoxes.reset();
        fillDrawnList.reset();
        drawnBoxes.clear();
        const bool fillBoxes = !standIn && !held && hasFillBoxes();
        const bool displayHighlight = hasDisplayHighlight;
        if (stageReadable && displayHighlight) {
            resolveDisplayHighlight();
        }
        const bool hover = hasHover;
        if (stageReadable && hover) {
            resolveHoverBound();
        }
        const std::shared_ptr<SceneStageEditor> editor = getStageEditor();
        const std::shared_ptr<const SceneOverlayLines> overlay = editor ? editor->overlayLines() : std::shared_ptr<const SceneOverlayLines>();
        const bool overlayShown = overlay && !overlay->points.empty();
        if (!standIn && !fillBoxes && !showGrid && !showGuides && !hasHandles && !hasBoxes() && !displayHighlight && !overlayShown && !hover) {
            return;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glUseProgram(0);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDisable(GL_FRAMEBUFFER_SRGB);
        if (standIn && !held) {
            drawStandInBoxes(frustum, width, height);
        } else if (fillBoxes) {
            drawFillBoxes(frustum, width, height);
        }
        if (showGrid) {
            drawGrid(frustum, throughCamera);
        }
        if (!held) {
            drawBoxes(frustum, width, height);
            drawBudgetBoxes(frustum, width, height);
        }
        if (showGuides) {
            drawGuides(frustum, width, height, stageReadable);
        }
        if (overlayShown) {
            drawOverlayLines(frustum, *overlay);
        }
        if (handleFrame) {
            drawTransformHandles(*handleFrame, handleSelection, frustum, width, height);
        }
        if (displayHighlight) {
            drawDisplayHighlight(frustum);
        }
        if (hover) {
            drawHover(frustum);
        }
    }

    // The row of the drawn box or marker under the pixel (x, y) of the frustum's width x height
    // view, the nearest of the guide boxes and the fill's; empty for none. Needs stageMutex.
    SdfPath pickBox(const GfFrustum& frustum,
                    int width,
                    int height,
                    int x,
                    int y,
                    GfVec3d* point) const
    {
        const GfMatrix4d viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
        SdfPath path;
        double nearest = 0.;
        for (const SceneDrawBoxes::ListPtr& list : { drawnBoxList, fillDrawnList }) {
            if (!list) {
                continue;
            }
            GfVec3d hit;
            const int box = SceneDrawBoxes::pick(*list, viewProjection, width, height, GfVec2d(x + 0.5, y + 0.5), kMarkerPixels + kMarkerPickSlack, &hit);
            if (box < 0) {
                continue;
            }
            const double depth = viewProjection.Transform(hit)[2];
            if (path.IsEmpty() || (depth < nearest)) {
                path = list->boxes[box].path;
                nearest = depth;
                *point = hit;
            }
        }

        return path;
    }

    // The visible volume whose box the ray through pixel (x, y) enters first, with the world points
    // where it enters and leaves the box. Picks volumes for every renderer by their boxes, as a
    // pick pass may draw no volume. Needs stageMutex.
    std::string pickVolume(const GfFrustum& frustum,
                           int width,
                           int height,
                           int x,
                           int y,
                           GfVec3d* enter,
                           GfVec3d* exit)
    {
        // From the near plane, so a box the near plane cuts is entered where it is drawn.
        const GfRay ray = frustum.ComputePickRay(GfVec2d(2. * (x + 0.5) / width - 1., 1. - 2. * (y + 0.5) / height));
        const std::vector<SceneGuides::Guide>& all = currentGuides();
        const int hit = SceneGuides::hitVolume(ray, all, enter, exit);

        return (hit < 0) ? std::string() : all[hit].path;
    }

    // Last, so that they go first: their workers read the members above.
    std::unique_ptr<SceneDrawBoxes> boxes;
    std::unique_ptr<SceneDrawBoxes> standInBoxes;
    // The boxes of volumes with no authored extent, read from their files at the shown time.
    std::unique_ptr<SceneGuides::VolumeFileBounds> volumeFiles;
};

SceneViewportRenderer::SceneViewportRenderer()
    : _imp(new Implementation)
{
    // A layer reload edits layers the stage composes: it waits until no paint, pick or sync is
    // reading the stage, and keeps them out until it is done. Quiesced last: the progressive
    // worker's quiesce waits out a delegate call that can take seconds, and holding stageMutex
    // through that wait would stall every paint on the GUI thread.
    std::shared_mutex* stageMutex = &_imp->stageMutex;
    _imp->participant = SceneWriteBarrier::registerParticipant([stageMutex]() { stageMutex->lock(); },
                                                               [stageMutex]() { stageMutex->unlock(); },
                                                               SceneWriteBarrier::eQuiesceOrderLast);
    Implementation* imp = _imp.get();
    // The refinement snapshots the stage alongside paints, and like any other reader lets a failed
    // try to edit know when it lets go.
    HydraRender::ProgressiveRender::StageLock refineStageLock;
    refineStageLock.tryAcquire = [stageMutex]() { return stageMutex->try_lock_shared(); };
    refineStageLock.release = [imp, stageMutex]() {
        stageMutex->unlock_shared();
        if (imp->exclusiveOwed.exchange(false) && imp->readEnded) {
            imp->readEnded();
        }
    };
    const auto snapshot = [imp](SceneStageSnapshot* into) {
        if (!imp->shown || !imp->sceneStage) {
            return false;
        }
        *into = imp->sceneStage->getSnapshot();

        return true;
    };
    _imp->progressive.reset(new HydraRender::ProgressiveRender(refineStageLock, snapshot, [imp]() {
        std::function<void()> listener;
        {
            std::lock_guard<std::mutex> lock(imp->refineListenerMutex);
            listener = imp->refineListener;
        }
        if (listener) {
            listener();
        } }));
    _imp->progressive->setThreads(&refineThreads);
#ifdef NATRON_HAVE_GPU
    _imp->progressive->setDeviceColor(true);
#endif
    // Like any other reader, the box workers let a failed try to edit know when they let go, and
    // end their pass for a waiting edit.
    const SceneDrawBoxes::StageReader boxReader = [imp](const SceneDrawBoxes::StageRead& read) {
        SceneWriteBarrier::ReadScope readScope;
        {
            std::shared_lock<std::shared_mutex> lock = imp->lockShared();
            const bool shown = imp->shown && imp->sceneStage && imp->sceneStage->isValid();
            read(shown ? imp->sceneStage->getStage() : UsdStageRefPtr(), imp->stageEditCount, imp->stageLoadEditCount);
        }
        if (imp->exclusiveOwed.exchange(false) && imp->readEnded) {
            imp->readEnded();
        }
    };
    const std::function<bool()> boxYield = [imp]() { return (imp->exclusiveWaiting > 0) || imp->exclusiveOwed; };
    const std::function<void()> boxPublished = [imp]() {
        std::function<void()> listener;
        {
            std::lock_guard<std::mutex> lock(imp->refineListenerMutex);
            listener = imp->refineListener;
        }
        if (listener) {
            listener();
        }
    };
    _imp->boxes.reset(new SceneDrawBoxes(boxReader, boxYield, boxPublished));
    _imp->standInBoxes.reset(new SceneDrawBoxes(boxReader, boxYield, boxPublished, [imp](const UsdStageRefPtr& stage, const SceneDrawFilter::Rules& rules) {
        return SceneDrawBoxes::standInRows(stage, rules, imp->standInByModel);
    }));
    const SceneGuides::VolumeFileBounds::StageReader volumeReader = [boxReader](const SceneGuides::VolumeFileBounds::StageRead& read) {
        boxReader([&read](const UsdStageRefPtr& stage, U64, U64) { read(stage); });
    };
    _imp->volumeFiles.reset(new SceneGuides::VolumeFileBounds(volumeReader, boxPublished));
}

SceneViewportRenderer::~SceneViewportRenderer()
{
    // Ahead of the rest: until it returns its worker may call the snapshot, which reads
    // stageMutex and the stage. It does not wait for the delegate to stop.
    _imp->progressive.reset();
    _imp->volumeFiles.reset();
    _imp->standInBoxes.reset();
    _imp->boxes.reset();
    SceneWriteBarrier::unregisterParticipant(_imp->participant);
    // The engine owns GL objects: whoever owns this must have called releaseGL() in its context.
    if (_imp->refineTexture || _imp->refineDepthTexture) {
        qDebug() << "SceneViewportRenderer destroyed without releaseGL(); leaking its refinement texture";
    }
    if (_imp->gradeProgram || !_imp->gradeLuts.empty()) {
        qDebug() << "SceneViewportRenderer destroyed without releaseGL(); leaking its display transform pass";
    }
#ifdef NATRON_HAVE_GPU
    if (_imp->deviceUpload || _imp->deviceTexture || _imp->deviceProgram) {
        qDebug() << "SceneViewportRenderer destroyed without releaseGL(); leaking its GPU frame hand-off";
        (void)_imp->deviceUpload.release();
    }
#endif
    if (_imp->selectionProgram) {
        qDebug() << "SceneViewportRenderer destroyed without releaseGL(); leaking its selection pass";
    }
    if (_imp->engine || !_imp->retiredEngines.empty()) {
        qDebug() << "SceneViewportRenderer destroyed without releaseGL(); leaking its Storm engine";
        (void)_imp->engine.release();
        for (Implementation::EnginePtr& retired : _imp->retiredEngines) {
            (void)retired.release();
        }
    }
    setLoadsWakeCallback(std::function<void()>());
    if (_imp->sceneStage) {
        SceneTeardown::release(std::move(_imp->sceneStage));
    }
}

bool
SceneViewportRenderer::syncScene(const ScenePayload& payload,
                                 std::string* error,
                                 U64 serial)
{
    return syncScene(payload, -1., 0., error, serial);
}

bool
SceneViewportRenderer::syncScene(const ScenePayload& payload,
                                 double frame,
                                 double framesPerSecond,
                                 std::string* error,
                                 U64 serial)
{
    std::string runtimeError;

    if (!SceneOps::checkUsdRuntime(&runtimeError)) {
        _imp->shown = false;
        if (error) {
            *error = runtimeError;
        }

        return false;
    }

    const std::lock_guard<std::mutex> syncLock(_imp->syncMutex);
    // The stage composes what the editor stacks over the payload, so that is what it is synced to.
    const std::shared_ptr<SceneStageEditor> editor = _imp->getStageEditor();
    const ScenePayload staged = editor ? editor->stagedPayload(payload) : payload;
    // Before the viewer lock, the order every reader takes them in.
    SceneWriteBarrier::ReadScope read;
    bool restart = false;
    bool unchanged = false;
    {
        // Playback and draw rule edits sync the stack the stage has: these leave the stage as it
        // is, so the paints that read it go on meanwhile.
        std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
        unchanged = _imp->sceneStage && _imp->sceneStage->isValid() && _imp->loadRulesMade && (_imp->shown == !payload.isEmpty())
            && !((serial != 0) && (serial > _imp->previewClearAfter.load())) && _imp->sceneStage->isSyncedTo(staged)
            && (_imp->sceneStage->getEditCount() == _imp->stageEditCount) && !(editor && editor->hasPendingEdits());
    }
    if (unchanged) {
        if (!_imp->takeSyncLoadSet(payload)) {
            return true;
        }
        if (framesPerSecond > 0.) {
            _imp->frame = frame;
            _imp->framesPerSecond = framesPerSecond;
        }
    } else {
        const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
        if (!_imp->sceneStage) {
            // The viewer shows what was asked for: nothing loads until a load is requested.
            _imp->sceneStage.reset(new SceneStage(UsdStage::LoadNone));
            _imp->sceneStage->setLoadChunk(kLoadChunkPayloads);
            _imp->sceneStage->setLoadAdmission([imp = _imp.get()](bool overridden) { return imp->admitChunk(overridden); });
            const std::shared_ptr<Implementation::LoadsWakeGate> gate = _imp->loadsWakeGate;
            _imp->sceneStage->setLoadsWake([gate]() {
                std::lock_guard<std::mutex> lock(gate->mutex);
                if (gate->wake) {
                    gate->wake();
                }
            });
            std::lock_guard<std::mutex> earlyLock(_imp->earlyLoadsMutex);
            _imp->loadStage = _imp->sceneStage.get();
            for (const SceneDrawLoadRequest& load : _imp->earlyLoads) {
                _imp->sceneStage->requestLoad(toSdfPaths(std::vector<std::string>(1, load.path)), load.withDescendants, toSdfPaths(load.excluded));
            }
            _imp->earlyLoads.clear();
        }
        if (!_imp->sceneStage->isValid()) {
            _imp->shown = false;
            if (error) {
                *error = "OpenUSD could not open a stage for the scene.";
            }

            return false;
        }
        if (!_imp->loadRulesMade) {
            _imp->publishLoadRules();
        }
        if (!_imp->takeSyncLoadSet(payload)) {
            return true;
        }
        if ((serial != 0) && (serial > _imp->previewClearAfter.load())) {
            // In the same step as the sync, so no frame shows the scene without the drag.
            _imp->clearPreviewLocked();
        }
        // The active prim's path is left out: what the render takes of it reaches it through its
        // settings.
        SceneMetadata before = _imp->sceneStage->getPayload().getMetadata();
        SceneMetadata after = payload.getMetadata();
        before.renderSettingsPrimPath.clear();
        after.renderSettingsPrimPath.clear();
        StageChangePaths changes(_imp->sceneStage->getStage());
        // A layer of the stack refreshed in place leaves the stack as it is: sync() edits nothing.
        const bool editedOutside = _imp->sceneStage->getEditCount() != _imp->stageEditCount;
        if (_imp->sceneStage->sync(staged)) {
            // An edit of the render settings prims alone restarts nothing here: what of it the
            // render takes, the active prim's settings for its renderer, reaches it through
            // ProgressiveRender::setSettings(), which makes the engine again when they differ.
            restart = changes.outsideRender || !changes.any || (before != after);
        }
        restart = restart || editedOutside;
        bool renderChanged = false;
        if (editor && editor->editStage(*_imp->sceneStage, &renderChanged)) {
            _imp->sceneStage->noteLayerEdit();
            // Guide-purpose prims never reach the final render.
            restart = restart || renderChanged;
        }
        if (framesPerSecond > 0.) {
            _imp->frame = frame;
            _imp->framesPerSecond = framesPerSecond;
        }
        const SceneMetadata& metadata = payload.getMetadata();
        _imp->zUp = (metadata.upAxis == SceneMetadata::eUpAxisZ);
        _imp->metersPerUnit = metadata.metersPerUnit;
        _imp->timeCodesPerSecond = metadata.timeCodesPerSecond;
        _imp->shown = !payload.isEmpty();
        _imp->stageEditCount = _imp->sceneStage->getEditCount();
    }
    if (restart) {
        _imp->progressive->invalidate();
    }
    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
    _imp->refreshStageSummary();
    if (serial > _imp->stageSyncSerial) {
        _imp->stageSyncSerial = serial;
    }

    return true;
}

bool
SceneViewportRenderer::refreshStageEdits()
{
    const std::lock_guard<std::mutex> syncLock(_imp->syncMutex);
    const std::shared_ptr<SceneStageEditor> editor = _imp->getStageEditor();
    if (!editor) {
        return false;
    }
    // Before the viewer lock, the order every reader takes them in.
    SceneWriteBarrier::ReadScope read;
    {
        std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
        if (!_imp->sceneStage || !_imp->sceneStage->isValid() || !editor->hasPendingEdits()) {
            return false;
        }
    }
    bool renderChanged = false;
    {
        const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
        if (!_imp->sceneStage || !_imp->sceneStage->isValid()) {
            return false;
        }
        const bool editedOutside = _imp->sceneStage->getEditCount() != _imp->stageEditCount;
        if (!editor->editStage(*_imp->sceneStage, &renderChanged)) {
            return false;
        }
        _imp->sceneStage->noteLayerEdit();
        _imp->stageEditCount = _imp->sceneStage->getEditCount();
        renderChanged = renderChanged || editedOutside;
    }
    if (renderChanged) {
        _imp->progressive->invalidate();
    }
    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
    _imp->refreshStageSummary();

    return true;
}

bool
SceneViewportRenderer::setScene(const ScenePayload& payload,
                                double frame,
                                double framesPerSecond,
                                std::string* error)
{
    setFrame(frame, framesPerSecond);
    if (!syncScene(payload, error)) {
        return false;
    }
    if (!_imp->framedOnce) {
        frameScene();
    }

    return true;
}

void
SceneViewportRenderer::setFrame(double frame,
                                double framesPerSecond)
{
    _imp->frame = frame;
    _imp->framesPerSecond = framesPerSecond;
}

void
SceneViewportRenderer::clearScene()
{
    // Keeps the stage and the engine: the next scene is synced into them. The refinement engine
    // goes, as a view with no scene is not painted to let it go and its Cycles session would hold
    // the process' Cycles thread count.
    syncScene(ScenePayload(), nullptr);
    releaseRefinement();
}

bool
SceneViewportRenderer::hasScene() const
{
    return _imp->shown;
}

void
SceneViewportRenderer::readStage(const std::function<void(const SceneStage* stage)>& read) const
{
    SceneWriteBarrier::ReadScope readScope;
    {
        std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
        const bool shown = _imp->shown && _imp->sceneStage && _imp->sceneStage->isValid();
        read(shown ? _imp->sceneStage.get() : nullptr);
    }
    if (_imp->exclusiveOwed.exchange(false) && _imp->readEnded) {
        _imp->readEnded();
    }
}

bool
SceneViewportRenderer::tryReadStage(const std::function<void(const SceneStage* stage)>& read) const
{
    SceneWriteBarrier::ReadScope readScope;
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        return false;
    }
    const bool shown = _imp->shown && _imp->sceneStage && _imp->sceneStage->isValid();
    read(shown ? _imp->sceneStage.get() : nullptr);

    return true;
}

void
SceneViewportRenderer::setReadEndedCallback(const std::function<void()>& callback)
{
    _imp->readEnded = callback;
}

quint64
SceneViewportRenderer::getLivePatchUploadCount() const
{
    return _imp->livePatchUploads.load(std::memory_order_relaxed);
}

void
SceneViewportRenderer::watchLivePaint(const std::function<void()>& arrived)
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
    // No GL context need be current here: releaseEngineHeldGL() deleted what it made in its own.
    _imp->livePaint.reset();
    if (!arrived) {
        return;
    }
    Implementation* imp = _imp.get();
    _imp->livePaint.reset(new LivePaintGl(
        // Any engine's: the render thread owns which is this one's, and the frame looks again.
        [](const std::string& uri) { return !StormTextureBudget::getLiveTextureIdentifiers(std::string(), uri).empty(); },
        [imp, arrived]() {
            imp->livePatchesOwed = true;
            imp->liveArrivals.fetch_add(1, std::memory_order_release);
            arrived();
        }));
}

QString
SceneViewportRenderer::getLivePaintRung() const
{
    return _imp->livePaint ? QString::fromStdString(_imp->livePaint->rung()) : QString();
}

quint64
SceneViewportRenderer::getLivePatchReadbacks() const
{
    return _imp->livePaint ? _imp->livePaint->readbacks() : 0;
}

quint64
SceneViewportRenderer::getLiveDeviceDeliveryCount() const
{
    return _imp->liveDeviceDeliveries.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveHostDeliveryCount() const
{
    return _imp->liveHostDeliveries.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveStrokeDeliveryCount() const
{
    return _imp->liveStrokeDeliveries.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveLastDeliveryWrittenAtNs() const
{
    return _imp->liveLastDeliveryWrittenAtNs.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveFinalSequence() const
{
    return _imp->liveFinalSequence.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveFinalWrittenAtNs() const
{
    return _imp->liveFinalWrittenAtNs.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveLaidDeliveryCount() const
{
    return _imp->liveLaidDeliveries.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveArrivalCount() const
{
    return _imp->liveArrivals.load(std::memory_order_acquire);
}

SceneViewportRenderer::LiveStamp
SceneViewportRenderer::getLiveStamp() const
{
    LiveStamp stamp;
    stamp.uploads = _imp->livePatchUploads.load(std::memory_order_relaxed);
    stamp.deviceDeliveries = _imp->liveDeviceDeliveries.load(std::memory_order_relaxed);
    stamp.hostDeliveries = _imp->liveHostDeliveries.load(std::memory_order_relaxed);
    stamp.strokeDeliveries = _imp->liveStrokeDeliveries.load(std::memory_order_relaxed);
    stamp.hostTexelsChanged = _imp->liveHostTexelsChanged.load(std::memory_order_relaxed);
    stamp.finalSequence = _imp->liveFinalSequence.load(std::memory_order_relaxed);
    stamp.laidDeliveries = _imp->liveLaidDeliveries.load(std::memory_order_relaxed);
    stamp.laidFromNs = _imp->liveLaidFromNs.load(std::memory_order_relaxed);
    stamp.arrivalsTaken = _imp->liveArrivalsTaken.load(std::memory_order_relaxed);

    return stamp;
}

std::vector<SceneViewportRenderer::FrameTimes>
SceneViewportRenderer::getFrameTimes(quint64 fromNs,
                                     quint64 toNs) const
{
    std::vector<FrameTimes> frames;
    std::lock_guard<std::mutex> lock(_imp->frameTimesMutex);
    for (const FrameTimes& frame : _imp->frameTimes) {
        if ((frame.endNs >= fromNs) && (frame.startNs <= toNs)) {
            frames.push_back(frame);
        }
    }

    return frames;
}

quint64
SceneViewportRenderer::getLastFrameStartNs() const
{
    std::lock_guard<std::mutex> lock(_imp->frameTimesMutex);

    return _imp->frameTimes.empty() ? 0 : _imp->frameTimes.back().startNs;
}

void
SceneViewportRenderer::requestLivePaintWarm()
{
    _imp->warmDone = false;
    _imp->warmOwed = true;
}

bool
SceneViewportRenderer::isLivePaintWarm() const
{
    return _imp->warmDone.load();
}

quint64
SceneViewportRenderer::getLiveHostTexelsChanged() const
{
    return _imp->liveHostTexelsChanged.load(std::memory_order_relaxed);
}

quint64
SceneViewportRenderer::getLiveHostTexelsChangedAtNs() const
{
    return _imp->liveHostTexelsChangedAtNs.load(std::memory_order_relaxed);
}

void
SceneViewportRenderer::setLoadsWakeCallback(const std::function<void()>& callback)
{
    std::lock_guard<std::mutex> lock(_imp->loadsWakeGate->mutex);

    _imp->loadsWakeGate->wake = callback;
}

U64
SceneViewportRenderer::getStageEditCount() const
{
    return _imp->stageEditCount;
}

U64
SceneViewportRenderer::getStageSyncSerial() const
{
    return _imp->stageSyncSerial;
}

double
SceneViewportRenderer::getTimeCode() const
{
    return _imp->timeCode();
}

bool
SceneViewportRenderer::isFramed() const
{
    return _imp->framedOnce;
}

U64
SceneViewportRenderer::getEngineCount() const
{
    return _imp->engineCount.load();
}

bool
SceneViewportRenderer::hasEngine() const
{
    return _imp->engineHeld;
}

bool
SceneViewportRenderer::isEngineDeferred() const
{
    return _imp->engineDeferred;
}

U64
SceneViewportRenderer::getEngineDeferrals() const
{
    return _imp->engineDeferrals;
}

bool
SceneViewportRenderer::isStormSectionBusy() const
{
    return _imp->stormSectionBusy;
}

bool
SceneViewportRenderer::hasRetiredEngines() const
{
    return _imp->retiredCount > 0;
}

bool
SceneViewportRenderer::tryDestroyRetiredEngines()
{
    if (_imp->retiredCount == 0) {
        return true;
    }
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        return false;
    }
    const StormGLSection section(std::try_to_lock);
    if (!section.owns()) {
        return false;
    }

    return _imp->destroyRetiredEngines(false);
}

bool
SceneViewportRenderer::needsBackgroundFrame() const
{
    if (needsStageFrame()) {
        return true;
    }

    return _imp->takesBackgroundFrames() && (_imp->selectionAbsorbed != _imp->selectionPosted);
}

bool
SceneViewportRenderer::isUploadingBudgetBoxes() const
{
    return _imp->budgetBoxesUploading;
}

bool
SceneViewportRenderer::needsStageFrame() const
{
    if (!_imp->takesBackgroundFrames()) {
        return false;
    }

    return !_imp->engineHeld || (_imp->absorbedEditCount != _imp->stageEditCount) || (_imp->absorbedLoadEditCount != _imp->stageLoadEditCount)
        || (_imp->absorbedParamsKey != Implementation::paramsKey(_imp->currentRenderParams()))
        || (_imp->drawAbsorbed != _imp->drawPosted) || ((_imp->drawRevealing || _imp->drawFilling) && _imp->drawRevealStepDue && !_imp->yieldsToCamera()) || _imp->texturesOwed
        || _imp->livePatchesOwed || _imp->warmOwed || _imp->budgetOwed();
}

void
SceneViewportRenderer::postDrawDelta(const SceneDrawDelta& delta,
                                     std::size_t revealBatch,
                                     std::chrono::steady_clock::time_point startedAt)
{
    if (_imp->drawTiming && (startedAt == std::chrono::steady_clock::time_point())) {
        startedAt = std::chrono::steady_clock::now();
    }
    std::lock_guard<std::mutex> lock(_imp->drawMutex);
    _imp->drawQueue.push_back(Implementation::QueuedDrawDelta { delta, revealBatch, startedAt });
    ++_imp->drawPosted;
}

void
SceneViewportRenderer::applyPendingDrawDeltas()
{
    // Before the viewer lock, the order every reader takes them in.
    SceneWriteBarrier::ReadScope read;
    {
        std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
        if (_imp->engine) {
            StormGLStateGuard guard;
            StormGLSection section;
            section.collectWith(_imp->engine->GetHgi());
            _imp->serviceDrawFilter(false);
        } else if (_imp->rendererId != kRenderDelegateStormId) {
            // No Storm engine to notify: the rules, the boxes and the worker still follow.
            _imp->serviceDrawFilter(false);
        }
    }
    if (_imp->exclusiveOwed.exchange(false) && _imp->readEnded) {
        _imp->readEnded();
    }
}

bool
SceneViewportRenderer::postDrawChange(const SceneDrawChange& change,
                                      std::size_t revealBatch)
{
    const SceneDrawDelta& delta = change.delta;
    // Loads alone go to the filter too when revealed, for it to know where what they bring in goes.
    const bool posted = !delta.drawn.empty() || !delta.passThrough.empty() || !delta.boxed.empty() || !delta.hidden.empty() || !delta.cleared.empty()
        || ((revealBatch != 0) && !delta.loads.empty());

    if (posted) {
        postDrawDelta(delta, revealBatch, change.startedAt);
    }
    if (!change.cancelledLoads.empty()) {
        cancelStageLoads(change.cancelledLoads);
    }
    for (const SceneDrawLoadRequest& load : delta.loads) {
        requestStageLoad(std::vector<std::string>(1, load.path), load.withDescendants, load.excluded);
    }

    return posted;
}

bool
SceneViewportRenderer::isDrawRevealing() const
{
    return _imp->drawRevealing;
}

bool
SceneViewportRenderer::isDrawFilling() const
{
    return _imp->drawFilling;
}

void
SceneViewportRenderer::setDrawFillBatch(std::size_t prims)
{
    _imp->fillFixedBatch = prims;
}

double
SceneViewportRenderer::getFillProgress() const
{
    const double admitted = double(_imp->fillAdmitted.load());
    const double total = admitted + double(_imp->fillPending.load());

    return (total > 0.) ? (admitted / total) : 1.;
}

bool
SceneViewportRenderer::isFillComplete() const
{
    return !_imp->drawFilling && (_imp->fillPending == 0) && !_imp->texturesOwed;
}

int
SceneViewportRenderer::getLastFramePasses() const
{
    return _imp->lastFramePasses;
}

bool
SceneViewportRenderer::wasFillCompleteAtLastFrameStart() const
{
    return _imp->lastFrameFillComplete;
}

void
SceneViewportRenderer::noteDrawRevealPresented()
{
    _imp->drawRevealStepDue = true;
}

void
SceneViewportRenderer::setStageHeld(bool held)
{
    _imp->stageHeld = held;
}

bool
SceneViewportRenderer::isStageHeld() const
{
    return _imp->stageHeld;
}

int
SceneViewportRenderer::getRevealYieldMs() const
{
    const long long movedAt = _imp->cameraMovedAt;
    if (movedAt == 0) {
        return 0;
    }
    const std::chrono::steady_clock::duration since(std::chrono::steady_clock::now().time_since_epoch().count() - movedAt);
    const long long left = kRevealCameraYieldMs - std::chrono::duration_cast<std::chrono::milliseconds>(since).count();

    return (left > 0) ? int(left) : 0;
}

bool
SceneViewportRenderer::requestBudget(const BudgetSettings& settings)
{
    SceneViewBudget::Camera camera;
    {
        std::lock_guard<std::mutex> lock(_imp->budgetMutex);
        camera = _imp->frameCamera;
    }
    if (!camera.valid || !_imp->boxes) {
        return false;
    }
    SceneViewBudget::Settings solved;
    solved.limit = settings.limit;
    solved.countWholeScene = settings.countWholeScene;
    solved.cullDistance = settings.cullDistance;
    solved.fractionDistance = settings.fractionDistance;
    solved.fractionPercent = settings.fractionPercent;
    const U64 serial = _imp->boxes->requestBudget(camera, solved);
    std::lock_guard<std::mutex> lock(_imp->budgetMutex);
    _imp->budgetStats.requested = serial;

    return true;
}

bool
SceneViewportRenderer::isBudgetOutstanding() const
{
    std::lock_guard<std::mutex> lock(_imp->budgetMutex);
    const BudgetStats& stats = _imp->budgetStats;

    return stats.bound && ((stats.requested > stats.serial) || (stats.held != 0));
}

void
SceneViewportRenderer::stopBudget()
{
    if (_imp->boxes) {
        _imp->boxes->stopBudget();
        // Counting walks the stage, which nothing needs without a budget.
        _imp->boxes->setCounting(false);
    }
}

unsigned long long
SceneViewportRenderer::getFrameCameraSerial() const
{
    return _imp->frameCameraSerial;
}

void
SceneViewportRenderer::setBudgetBoxes(BudgetBoxesEnum budgetBoxes)
{
    _imp->budgetBoxes = int(budgetBoxes);
}

void
SceneViewportRenderer::setRecordBudget(bool record)
{
    _imp->recordBudget = record;
}

SceneViewportRenderer::BudgetStats
SceneViewportRenderer::getBudgetStats() const
{
    const SceneDrawBoxes::BudgetPtr solved = _imp->boxes ? _imp->boxes->getBudget() : SceneDrawBoxes::BudgetPtr();
    const unsigned long long discarded = _imp->boxes ? _imp->boxes->getCountsDiscarded() : 0;
    const SceneDrawBoxes::UnitsPtr units = _imp->boxes ? _imp->boxes->getUnits() : SceneDrawBoxes::UnitsPtr();
    const unsigned long long computed = _imp->boxes ? _imp->boxes->getUnitsComputed() : 0;
    const unsigned long long solvesDiscarded = _imp->boxes ? _imp->boxes->getSolvesDiscarded() : 0;
    std::lock_guard<std::mutex> lock(_imp->budgetMutex);
    BudgetStats stats = _imp->budgetStats;
    stats.solved = solved ? solved->serial : 0;
    stats.countsDiscarded = discarded;
    stats.countMs = units ? units->countMs : 0.;
    stats.countReadMs = units ? units->countReadMs : 0.;
    stats.unitsComputed = computed;
    stats.solvesDiscarded = solvesDiscarded;
    stats.solveMs = solved ? solved->solveMs : 0.;
    stats.boxesMs = solved ? solved->boxesMs : 0.;

    return stats;
}

int
SceneViewportRenderer::getDrawnBoxCount() const
{
    return _imp->boxesDrawn;
}

int
SceneViewportRenderer::getDrawnMarkerCount() const
{
    return _imp->markersDrawn;
}

void
SceneViewportRenderer::setRecordDrawnBoxes(bool record)
{
    _imp->recordDrawnBoxes = record;
}

const std::vector<SceneViewportRenderer::DrawnBox>&
SceneViewportRenderer::getDrawnBoxes() const
{
    return _imp->drawnBoxes;
}

SceneViewportRenderer::DrawFilterStats
SceneViewportRenderer::getDrawFilterStats() const
{
    std::lock_guard<std::mutex> lock(_imp->drawMutex);
    DrawFilterStats stats = _imp->drawStats;
    stats.posted = _imp->drawPosted;
    stats.absorbed = _imp->drawAbsorbed;
    stats.stageEdits = _imp->stageEditCount;
    stats.stageLoadEdits = _imp->stageLoadEditCount;
    stats.absorbedLoadEdits = _imp->absorbedLoadEditCount;
    stats.stageNotices = _imp->stageNotices.count;
    stats.resyncedPaths = _imp->stageNotices.resyncedPaths;
    stats.infoOnlyPaths = _imp->stageNotices.infoOnlyPaths;

    return stats;
}

SceneDrawTiming*
SceneViewportRenderer::drawTiming() const
{
    return _imp->drawTiming.get();
}

bool
SceneViewportRenderer::prepareBackgroundFrame(int width,
                                              int height,
                                              bool* viewOnly)
{
    _imp->backgroundFramesUsed = true;
    if (viewOnly) {
        *viewOnly = false;
    }
    if ((width <= 0) || (height <= 0) || !AppManager::instance()->isOpenGLLoaded()) {
        return false;
    }
    const bool stageChanged = needsBackgroundFrame();
    // needsBackgroundFrame()'s own reasons for no frame at all.
    if (!stageChanged && (_imp->stageHeld || !_imp->shown || !_imp->loadStage.load() || !_imp->getRendererErrorCopy().empty() || (getActiveRendererId() != kRenderDelegateStormId))) {
        return false;
    }
    // A camera looked through is a prim of the stage.
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    // A sync or a load refreshes the summary after its locked edit. Lit by a summary that is not
    // yet the stage's, the frame would not be the one the next paint draws, and that paint would
    // render the stage again, compiling the lit shaders.
    const std::shared_ptr<const Implementation::StageSummary> summary = _imp->getStageSummary();
    if (_imp->currentStage() && (!summary || (summary->editCount != _imp->sceneStage->getEditCount() + _imp->sceneStage->getLoadEditCount()))) {
        return false;
    }
    _imp->readCameraExposure();
    Implementation::BackgroundView view;
    view.valid = true;
    view.width = width;
    view.height = height;
    const HydraRender::EngineCamera camera = _imp->engineCamera(width, height);
    const GfFrustum& frustum = camera.frustum;
    view.viewMatrix = frustum.ComputeViewMatrix();
    view.projection = frustum.ComputeProjectionMatrix();
    view.params = _imp->currentRenderParams();
    view.lightingMode = _imp->lightingMode;
    view.displayProcessor = _imp->displayProcessor;
    view.gain = _imp->gradeGain();
    view.gamma = _imp->displayTransform.gamma;
    std::copy(_imp->backgroundShown, _imp->backgroundShown + 3, view.background);
    if (!stageChanged && (view == _imp->backgroundView)) {
        return false;
    }
    _imp->backgroundView = view;
    if (viewOnly) {
        *viewOnly = !stageChanged;
    }
    Implementation::BackgroundFrame& frame = _imp->backgroundFrame;
    frame.width = width;
    frame.height = height;
    frame.camera = camera;
    frame.params = view.params;
    frame.lightingMode = _imp->lightingMode;
    frame.displayProcessor = _imp->displayProcessor;
    frame.gain = view.gain;
    frame.gamma = _imp->displayTransform.gamma;
    std::copy(_imp->backgroundShown, _imp->backgroundShown + 3, frame.background);
    frame.imageKept = false;
    frame.tintOnly = !needsStageFrame() && _imp->aovsHold(width, height, frustum, frame.params);
    frame.stops = _imp->backgroundStops;
    frame.cancels = _imp->backgroundCancels;

    return true;
}

bool
SceneViewportRenderer::isBackgroundFrameTintOnly() const
{
    return _imp->backgroundFrame.tintOnly;
}

void
SceneViewportRenderer::forgetBackgroundView()
{
    _imp->backgroundView.valid = false;
}

bool
SceneViewportRenderer::renderBackgroundFrame(unsigned int fbo,
                                             bool* finished)
{
    if (finished) {
        *finished = false;
    }
    Implementation::BackgroundFrame& frame = _imp->backgroundFrame;
    // Before the viewer lock, the order every reader takes them in.
    SceneWriteBarrier::ReadScope read;

    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
    StormGLStateGuard guard;
    StormGLSection section;

    Implementation::bindFrameTarget(fbo, frame.width, frame.height);
    Implementation::clearFrameTarget(frame.background);
    // Another delegate renders on the refinement's own thread, and one the stage's render
    // settings prim names instead is switched to on the main thread before Storm compiles for it.
    if (_imp->rendererId != kRenderDelegateStormId) {
        return false;
    }
    if (_imp->effectiveRenderer() != _imp->rendererId) {
        _imp->rendererSwitchPending = true;

        return false;
    }
    // Storm, the only delegate rendering here, cannot be stopped inside a pass
    // (HdStRenderDelegate leaves IsStopSupported at false), so the frame ends between passes.
    Implementation* imp = _imp.get();
    const auto ended = [imp, &frame](int pass) {
        if (imp->backgroundCancels != frame.cancels) {
            return true;
        }

        return (pass > 0) && ((imp->backgroundStops != frame.stops) || (imp->exclusiveWaiting > 0));
    };
    if (ended(0)) {
        return false;
    }
    _imp->lastFrameFillComplete = isFillComplete();
    _imp->setFillPaced(true);
    if (!_imp->ensureEngine()) {
        return false;
    }
    // The frame was prepared before ensureEngine() gave the engine the selection posted since.
    frame.params.highlight = _imp->componentHighlightApplied;
    section.collectWith(_imp->engine->GetHgi());
    _imp->noteFrameCamera(frame.camera.frustum);
    if (frame.tintOnly) {
        frame.params.enableSceneLights = _imp->usesSceneLights(frame.lightingMode);
        // Checked again, as the frame may have been prepared before a change the lock kept out. A
        // full frame then: one refused here would be prepared again for the same view.
        frame.tintOnly = _imp->aovsHold(frame.width, frame.height, frame.camera.frustum, frame.params);
    }
    if (frame.tintOnly) {
        // The draw filter is not serviced: a change it took in now would need a render.
        std::string what;
        bool failed = false;
        try {
            _imp->setCamera(frame.camera, frame.params.enableSceneLights);
        } catch (const std::exception& e) {
            failed = true;
            what = e.what();
        } catch (...) {
            failed = true;
        }
        if (failed) {
            // The engine's Hgi goes with it, collecting as it does.
            section.collectWith(nullptr);
            _imp->discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

            return false;
        }
        _imp->lastFramePasses = 0;
        _imp->noteDrawFilterRendered(false);
        Implementation::bindFrameTarget(fbo, frame.width, frame.height);
        _imp->drawStormGrade(fbo, frame.width, frame.height, frame.displayProcessor, frame.gain, frame.gamma);
        if (!_imp->drawSelectionPass(section, fbo, frame.width, frame.height, frame.params)) {
            return false;
        }
        _imp->noteStageAbsorbed(frame.params);
        frame.fbo = fbo;
        frame.editCount = _imp->sceneStage->getEditCount();
        frame.loadEditCount = _imp->sceneStage->getLoadEditCount();
        frame.previewGeneration = _imp->sceneStage->getPreviewGeneration();
        frame.selection = _imp->selectionApplied;
        frame.imageKept = true;
        if (finished) {
            *finished = true;
        }

        return true;
    }
    _imp->noteFillView(frame.camera.frustum, frame.width, frame.height);
    _imp->serviceDrawFilter(true);
    // A batch of the fill is shown by its first pass, so the next batch follows that image.
    const bool fillStep = _imp->drawFillStep;
    frame.params.enableSceneLights = _imp->usesSceneLights(frame.lightingMode);
    Implementation::bindFrameTarget(fbo, frame.width, frame.height);

    const UsdStageRefPtr stage = _imp->currentStage();
    SceneDrawTiming* timing = _imp->drawTiming.get();
    const bool timed = timing && timing->frameStarting(std::chrono::steady_clock::now());
    bool converged = false;
    int passes = 0;
    std::string what;
    bool failed = false;
    _imp->frameStarting();
    try {
        _imp->applyStormSettings();
        _imp->setCamera(frame.camera, frame.params.enableSceneLights);
        for (; (passes < (fillStep ? 1 : kMaxRenderPasses)) && !converged && !ended(passes); ++passes) {
            RenderDelegates::runRenderFaultHook();
            if (passes == 0) {
                _imp->streamTextures();
            } else {
                StormTextureBudget::sampleFreeVideoMemory();
            }
            const quint64 executeStart = Implementation::steadyNs();
            _imp->engine->Render(stage->GetPseudoRoot(), frame.params);
            _imp->frameNow.executeNs += Implementation::steadyNs() - executeStart;
            converged = _imp->engine->IsConverged();
            // The first render is what puts the stage's lights into Hydra, and so into the filter.
            _imp->refreshLightsHidden();
            const bool lit = _imp->usesSceneLights(frame.lightingMode);
            if (lit != frame.params.enableSceneLights) {
                frame.params.enableSceneLights = lit;
                _imp->setLights(lit);
                converged = false;
            }
        }
    } catch (const std::exception& e) {
        failed = true;
        what = e.what();
    } catch (...) {
        failed = true;
    }
    if (failed) {
        // The engine's Hgi goes with it, collecting as it does.
        section.collectWith(nullptr);
        _imp->discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

        return false;
    }
    _imp->lastFramePasses = passes;
    _imp->noteDrawFilterRendered(passes != 0);
    _imp->paceTextures();
    _imp->texturesOwed = StormTextureBudget::texturesPending(_imp->engineInstanceId);
    _imp->frameEnded(passes);
    if (passes == 0) {
        return false;
    }
    _imp->noteBudgetFrameRendered();
    converged = converged && !_imp->drawFilling;
    _imp->noteAovs(converged, frame.width, frame.height, frame.camera.frustum, frame.params);
    _imp->sceneLit = frame.params.enableSceneLights;
    if (timed) {
        // Only the render thread waits here, and the image could not be shown before the GPU is
        // done with it anyway; the wait separates GPU time left after submission from the CPU's.
        const std::chrono::steady_clock::time_point renderEnd = std::chrono::steady_clock::now();
        glFinish();
        const double gpuTailMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - renderEnd).count();
        timing->frameEnded(renderEnd, passes, gpuTailMs, false);
    }
    _imp->drawStormGrade(fbo, frame.width, frame.height, frame.displayProcessor, frame.gain, frame.gamma);
    if (!_imp->drawSelectionPass(section, fbo, frame.width, frame.height, frame.params)) {
        return false;
    }
    _imp->noteStageAbsorbed(frame.params);
    frame.fbo = fbo;
    frame.editCount = _imp->sceneStage->getEditCount();
    frame.loadEditCount = _imp->sceneStage->getLoadEditCount();
    frame.previewGeneration = _imp->sceneStage->getPreviewGeneration();
    frame.selection = _imp->selectionApplied;
    frame.imageKept = converged;
    if (finished) {
        *finished = converged;
    }

    return true;
}

void
SceneViewportRenderer::requestStageLoad(const std::vector<std::string>& paths,
                                        bool withDescendants,
                                        const std::vector<std::string>& excluded)
{
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        std::lock_guard<std::mutex> lock(_imp->earlyLoadsMutex);
        stage = _imp->loadStage;
        if (!stage) {
            for (const std::string& path : paths) {
                _imp->earlyLoads.push_back(SceneDrawLoadRequest { path, withDescendants, excluded });
            }

            return;
        }
    }
    stage->requestLoad(toSdfPaths(paths), withDescendants, toSdfPaths(excluded));
}

void
SceneViewportRenderer::requestStageUnload(const std::vector<std::string>& paths)
{
    SceneStage* stage = _imp->loadStage;

    if (stage) {
        stage->requestUnload(toSdfPaths(paths));
    }
}

bool
SceneViewportRenderer::requestStageLoadToKind(const std::vector<std::string>& roots,
                                              const std::string& kind)
{
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        return false;
    }
    stage->requestLoadToKind(toSdfPaths(roots), TfToken(kind));

    return true;
}

bool
SceneViewportRenderer::requestStageUnloadBelowKind(const std::vector<std::string>& roots,
                                                   const std::string& kind)
{
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        return false;
    }
    stage->requestUnloadBelowKind(toSdfPaths(roots), TfToken(kind));

    return true;
}

void
SceneViewportRenderer::cancelStageLoads()
{
    ++_imp->loadPaceSerial;
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        std::lock_guard<std::mutex> lock(_imp->earlyLoadsMutex);
        stage = _imp->loadStage;
        if (!stage) {
            _imp->earlyLoads.clear();

            return;
        }
    }
    stage->cancelPendingLoads();
}

void
SceneViewportRenderer::cancelStageLoads(const std::vector<std::string>& paths)
{
    ++_imp->loadPaceSerial;
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        std::lock_guard<std::mutex> lock(_imp->earlyLoadsMutex);
        stage = _imp->loadStage;
        if (!stage) {
            const std::set<std::string> cancelled(paths.begin(), paths.end());
            std::vector<SceneDrawLoadRequest>& early = _imp->earlyLoads;
            early.erase(std::remove_if(early.begin(), early.end(), [&cancelled](const SceneDrawLoadRequest& load) { return cancelled.count(load.path) != 0; }), early.end());

            return;
        }
    }
    stage->cancelPendingLoads(toSdfPaths(paths));
}

void
SceneViewportRenderer::stopLoadPacing()
{
    _imp->loadPaceQuit = true;
}

bool
SceneViewportRenderer::setLoadFaceLimit(U64 faces)
{
    if (_imp->loadFaceLimit.exchange(faces) == faces) {
        return false;
    }
    SceneStage* stage = _imp->loadStage;
    if (stage) {
        stage->releaseHeldLoads();
    }

    return true;
}

SceneViewportRenderer::LoadHoldEnum
SceneViewportRenderer::getStageLoadHold() const
{
    const SceneStage* stage = _imp->loadStage;

    if (!stage || !stage->hasHeldLoads()) {
        return eLoadHoldNone;
    }

    return LoadHoldEnum(_imp->loadHold.load());
}

U64
SceneViewportRenderer::getLoadedFaces() const
{
    return _imp->loadedFaces;
}

void
SceneViewportRenderer::countCommittedStageLoads(const std::function<bool()>& cancelled)
{
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        return;
    }
    SdfPathVector loaded;
    SdfPathVector unloaded;
    stage->takeCommittedLoads(&loaded, &unloaded);
    std::map<SdfPath, U64>& faces = _imp->facesByLoad;
    const U64 editCount = stage->getEditCount();
    const bool edited = editCount != _imp->facesEditCount;
    if (!edited && loaded.empty() && unloaded.empty()) {
        return;
    }
    if (edited) {
        // Another scene, or an edit of this one, may have taken away what was loaded.
        _imp->facesEditCount = editCount;
        SceneWriteBarrier::ReadScope read;
        std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
        const UsdStageRefPtr usdStage = stage->getStage();
        for (std::map<SdfPath, U64>::iterator it = faces.begin(); it != faces.end();) {
            const UsdPrim prim = usdStage ? usdStage->GetPrimAtPath(it->first) : UsdPrim();
            if (prim && prim.IsLoaded()) {
                ++it;
            } else {
                it = faces.erase(it);
            }
        }
    }
    for (const SdfPath& path : unloaded) {
        for (std::map<SdfPath, U64>::iterator it = faces.lower_bound(path); (it != faces.end()) && it->first.HasPrefix(path);) {
            it = faces.erase(it);
        }
    }
    if (!unloaded.empty()) {
        std::lock_guard<std::mutex> lock(_imp->arrivalsMutex);
        for (const SdfPath& path : unloaded) {
            _imp->arrivals.emplace_back(path, std::vector<SceneDrawBoxes::Box>());
        }
    }
    // What the budget holds back would otherwise show as nothing until a budget covers it.
    const bool boxArrivals = _imp->budgetHolding && (_imp->budgetBoxes != eBudgetBoxesOff) && !loaded.empty();
    SceneDrawFilter::Rules rules;
    if (boxArrivals) {
        std::lock_guard<std::mutex> lock(_imp->rulesMutex);
        rules = _imp->drawRules;
    }
    const double time = _imp->timeCode();
    std::map<SdfPath, U64> prototypes;
    // A path's walk counts every loaded face below it, payloads a later chunk loaded below it
    // included, so neither the paths below it in the same take nor those counted before may count
    // again.
    std::sort(loaded.begin(), loaded.end());
    loaded.erase(std::unique(loaded.begin(), loaded.end()), loaded.end());
    SdfPath counted;
    for (const SdfPath& path : loaded) {
        if (cancelled && cancelled()) {
            break;
        }
        if (!counted.IsEmpty() && path.HasPrefix(counted)) {
            continue;
        }
        counted = path;
        for (std::map<SdfPath, U64>::iterator it = faces.upper_bound(path); (it != faces.end()) && it->first.HasPrefix(path);) {
            it = faces.erase(it);
        }
        std::vector<SceneDrawBoxes::Box> boxed;
        {
            // One path at a time, so that a commit waiting for the lock waits for one walk at most.
            SceneWriteBarrier::ReadScope read;
            std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
            const UsdStageRefPtr usdStage = stage->getStage();
            const UsdPrim prim = usdStage ? usdStage->GetPrimAtPath(path) : UsdPrim();
            if (prim && prim.IsLoaded()) {
                {
                    const Implementation::Span span(_imp.get(), "loadFaces");
                    faces[path] = sceneFacesUnder(prim, &prototypes, cancelled);
                }
                if (boxArrivals) {
                    const Implementation::Span span(_imp.get(), "loadedBoxes");
                    boxed = SceneDrawBoxes::loadedBoxes(prim, rules, time, cancelled);
                }
            } else {
                faces.erase(path);
            }
        }
        if (boxArrivals) {
            // Path by path, so the first boxes show before the rest of the chunk is walked.
            std::lock_guard<std::mutex> lock(_imp->arrivalsMutex);
            _imp->arrivals.emplace_back(path, std::move(boxed));
        }
    }
    U64 total = 0;
    for (const std::pair<const SdfPath, U64>& entry : faces) {
        total += entry.second;
    }
    _imp->loadedFaces = total;
}

bool
SceneViewportRenderer::hasPendingStageLoads() const
{
    const SceneStage* stage = _imp->loadStage;

    return stage && stage->hasPendingLoads();
}

bool
SceneViewportRenderer::hasOutstandingStageLoads() const
{
    const SceneStage* stage = _imp->loadStage;

    if (!stage) {
        std::lock_guard<std::mutex> lock(_imp->earlyLoadsMutex);
        stage = _imp->loadStage;
        if (!stage) {
            return !_imp->earlyLoads.empty();
        }
    }

    return stage->hasOutstandingLoads();
}

void
SceneViewportRenderer::stopBackgroundFrame()
{
    ++_imp->backgroundStops;
}

void
SceneViewportRenderer::cancelBackgroundFrame()
{
    ++_imp->backgroundCancels;
}

bool
SceneViewportRenderer::serviceStageLoads(const std::function<bool()>& cancelled)
{
    SceneStage* stage = _imp->loadStage;

    if (!stage) {
        return false;
    }
    Implementation* imp = _imp.get();
    LoadSetEvaluator evaluate;
    LoadSetCommitted committed;
    {
        std::lock_guard<std::mutex> lock(imp->loadSetMutex);
        evaluate = imp->loadSetEvaluator;
        committed = imp->loadSetCommitted;
    }
    const std::shared_ptr<bool> restart = std::make_shared<bool>(false);
    SceneStage::LoadPreparer prepare;
    if (evaluate) {
        prepare = [imp, evaluate, restart](const SceneLoadSetPtr& loadSet) -> std::function<void()> {
            SceneLoadSetPtr shownLoadSet;
            SceneLoadReachPtr shownReach;
            {
                std::lock_guard<std::mutex> lock(imp->loadSetMutex);
                shownLoadSet = imp->shownLoadSet;
                shownReach = imp->shownReach;
            }
            if (shownReach && !SceneOps::loadChangeReaches(shownLoadSet.get(), loadSet.get(), shownReach->getPrefixes())) {
                return std::function<void()>();
            }
            ScenePayload payload;
            SceneLoadReachPtr reach;
            if (!evaluate(loadSet, &payload, &reach) || !SceneOps::getLiveTextures(payload).empty()) {
                return std::function<void()>();
            }

            return [imp, payload, reach, loadSet, restart]() {
                {
                    std::lock_guard<std::mutex> lock(imp->loadSetMutex);
                    imp->shownLoadSet = loadSet;
                    imp->shownReach = payload.isEmpty() ? std::make_shared<SceneLoadReach>() : reach;
                }
                SceneMetadata before = imp->sceneStage->getPayload().getMetadata();
                SceneMetadata after = payload.getMetadata();
                before.renderSettingsPrimPath.clear();
                after.renderSettingsPrimPath.clear();
                StageChangePaths changes(imp->sceneStage->getStage());
                const bool editedOutside = imp->sceneStage->getEditCount() != imp->stageEditCount;
                if (imp->sceneStage->sync(payload)) {
                    *restart = changes.outsideRender || !changes.any || (before != after);
                }
                *restart = *restart || editedOutside;
                const SceneMetadata& metadata = payload.getMetadata();
                imp->zUp = (metadata.upAxis == SceneMetadata::eUpAxisZ);
                imp->metersPerUnit = metadata.metersPerUnit;
                imp->timeCodesPerSecond = metadata.timeCodesPerSecond;
                imp->shown = !payload.isEmpty();
                imp->stageEditCount = imp->sceneStage->getEditCount();
            };
        };
    }
    const bool serviced = stage->serviceLoads([imp](const std::function<void()>& section) {
        SceneWriteBarrier::ReadScope read;
        std::shared_lock<std::shared_mutex> lock = imp->lockShared();
        section(); }, [imp, stage, committed, restart](const std::function<void()>& section) {
        SceneWriteBarrier::ReadScope read;
        const std::unique_lock<std::shared_mutex> lock = imp->lockExclusive();
        const U64 loadEditsBefore = stage->getLoadEditCount();
        section();
        imp->stageLoadEditCount = stage->getLoadEditCount();
        if (*restart || (imp->stageLoadEditCount != loadEditsBefore)) {
            imp->progressive->invalidate();
        }
        if (stage->isValid()) {
            imp->publishLoadRules();
        }
        const SceneLoadSetPtr committedLoadSet = stage->getLoadSet();
        if (!committedLoadSet) {
            return;
        }
        imp->committedLoadSetHash = committedLoadSet->getHash();
        bool reevaluate = false;
        {
            std::lock_guard<std::mutex> loadSetLock(imp->loadSetMutex);
            if (!imp->committedLoadSet || (*imp->committedLoadSet != *committedLoadSet)) {
                // Also catches a scene the batch could not evaluate, and one synced while it
                // was being prepared.
                reevaluate = !imp->shownReach || SceneOps::loadChangeReaches(imp->shownLoadSet.get(), committedLoadSet.get(), imp->shownReach->getPrefixes());
                if (!reevaluate) {
                    imp->shownLoadSet = committedLoadSet;
                }
            }
            imp->committedLoadSet = committedLoadSet;
        }
        // Under the lock, so that a scene synced after the commit was evaluated with this set or
        // is found stale against it.
        if (committed) {
            committed(committedLoadSet, reevaluate);
        } }, cancelled, prepare);
    if (!stage->hasPendingLoads()) {
        imp->pacedChunks = 0;
    }
    if (cancelled && cancelled()) {
        return serviced;
    }
    SdfPathVector committedPaths;
    stage->getCommittedLoads(&committedPaths);
    bool walked = false;
    {
        SceneWriteBarrier::ReadScope read;
        std::shared_lock<std::shared_mutex> lock = imp->lockShared();
        walked = imp->refreshStageSummary();
    }
    if (!walked) {
        imp->updateStageSummaryForLoads(committedPaths);
    }

    return serviced;
}

void
SceneViewportRenderer::setLoadSetEvaluator(const LoadSetEvaluator& evaluate,
                                           const LoadSetCommitted& committed)
{
    std::lock_guard<std::mutex> lock(_imp->loadSetMutex);

    _imp->loadSetEvaluator = evaluate;
    _imp->loadSetCommitted = committed;
}

U64
SceneViewportRenderer::getCommittedLoadSetHash() const
{
    return _imp->committedLoadSetHash;
}

void
SceneViewportRenderer::setSyncEvaluatedFor(const SceneLoadSetPtr& loadSet,
                                           const SceneLoadReachPtr& reach)
{
    std::lock_guard<std::mutex> lock(_imp->loadSetMutex);

    _imp->syncLoadSet = loadSet;
    _imp->syncReach = reach;
}

U64
SceneViewportRenderer::getStageLoadEditCount() const
{
    return _imp->stageLoadEditCount;
}

double
SceneViewportRenderer::getLastStageLoadHoldMs() const
{
    const SceneStage* stage = _imp->loadStage;

    return stage ? stage->getLastLoadHoldMs() : 0.;
}

double
SceneViewportRenderer::getMainThreadWaitMs() const
{
    return _imp->mainThreadWaitMs;
}

double
SceneViewportRenderer::getMainThreadWaitMaxMs() const
{
    return _imp->mainThreadWaitMaxMs;
}

void
SceneViewportRenderer::addMainThreadWait(double ms)
{
    _imp->noteMainThreadWait(ms);
}

std::vector<std::pair<std::string, std::string>>
SceneViewportRenderer::getStageLoadFailures() const
{
    std::vector<std::pair<std::string, std::string>> result;
    const SceneStage* stage = _imp->loadStage;

    if (stage) {
        for (const SceneStage::LoadFailure& failure : stage->getLoadFailures()) {
            result.emplace_back(failure.prim.GetString(), failure.error);
        }
    }

    return result;
}

bool
SceneViewportRenderer::getStageLoadRules(SceneLoadRules* rules) const
{
    std::lock_guard<std::mutex> lock(_imp->loadRulesMutex);
    *rules = _imp->loadRules;

    return _imp->loadRulesMade;
}

U64
SceneViewportRenderer::getEngineConstructionCount()
{
    return engineConstructionCount.load();
}

void
SceneViewportRenderer::addSceneIndexRegistration()
{
    EngineLifecycle::addSceneIndexRegistration(&SceneSelectionTasks::registerSceneIndex);
}

void
SceneViewportRenderer::setDrawMode(DrawModeEnum mode)
{
    _imp->drawMode = mode;
}

SceneViewportRenderer::DrawModeEnum
SceneViewportRenderer::getDrawMode() const
{
    return _imp->drawMode;
}

void
SceneViewportRenderer::setDisplayTransform(const DisplayTransform& transform)
{
    const DisplayTransform& current = _imp->displayTransform;
    const bool sameDisplay = (transform.config == current.config) && (transform.colorSpace == current.colorSpace)
        && (transform.display == current.display) && (transform.view == current.view) && (transform.look == current.look);
    _imp->displayTransform = transform;
    // Gain and gamma are uniforms of the pass: dragging them makes nothing again.
    if (sameDisplay) {
        return;
    }
    _imp->displayProcessor.reset();
    float background[3] = { kBackgroundSrgb, kBackgroundSrgb, kBackgroundSrgb };
    if (transform.config && !transform.colorSpace.empty() && !transform.display.empty() && !transform.view.empty()) {
        try {
            OCIO_NAMESPACE::ConstProcessorRcPtr processor = displayProcessor(transform.config, transform.colorSpace, transform.display, transform.view, transform.look);
            float rgb[3] = { kBackgroundLinear, kBackgroundLinear, kBackgroundLinear };
            processor->getDefaultCPUProcessor()->applyRGB(rgb);
            for (int c = 0; c < 3; ++c) {
                background[c] = std::min(std::max(rgb[c], 0.f), 1.f);
            }
            _imp->displayProcessor = processor;
        } catch (const std::exception& e) {
            qWarning() << "SceneViewport: OpenColorIO:" << e.what();
            background[0] = background[1] = background[2] = kBackgroundSrgb;
        }
    }
    for (int c = 0; c < 3; ++c) {
        _imp->backgroundShown[c] = background[c];
    }
}

bool
SceneViewportRenderer::isUsingOpenColorIO() const
{
    return (bool)_imp->displayProcessor;
}

void
SceneViewportRenderer::setShowGrid(bool show)
{
    _imp->showGrid = show;
}

bool
SceneViewportRenderer::getShowGrid() const
{
    return _imp->showGrid;
}

void
SceneViewportRenderer::setShowGuides(bool show)
{
    _imp->showGuides = show;
}

bool
SceneViewportRenderer::getShowGuides() const
{
    return _imp->showGuides;
}

void
SceneViewportRenderer::setGuideSize(double size)
{
    _imp->guideSize = size;
}

double
SceneViewportRenderer::getGuideSize() const
{
    return _imp->guideSize.load();
}

void
SceneViewportRenderer::setShowProxy(bool show)
{
    _imp->showProxy = show;
}

bool
SceneViewportRenderer::getShowProxy() const
{
    return _imp->showProxy;
}

void
SceneViewportRenderer::setShowRender(bool show)
{
    _imp->showRender = show;
}

bool
SceneViewportRenderer::getShowRender() const
{
    return _imp->showRender;
}

void
SceneViewportRenderer::setShowGuidePurpose(bool show)
{
    _imp->showGuidePurpose = show;
}

bool
SceneViewportRenderer::getShowGuidePurpose() const
{
    return _imp->showGuidePurpose;
}

void
SceneViewportRenderer::setLightingMode(LightingModeEnum mode)
{
    _imp->lightingMode = mode;
}

SceneViewportRenderer::LightingModeEnum
SceneViewportRenderer::getLightingMode() const
{
    return _imp->lightingMode;
}

bool
SceneViewportRenderer::isSceneLit() const
{
    return _imp->sceneLit;
}

void
SceneViewportRenderer::setRecordDrawnGuides(bool record)
{
    _imp->recordDrawnGuides = record;
}

const std::vector<SceneViewportRenderer::DrawnGuide>&
SceneViewportRenderer::getDrawnGuides() const
{
    return _imp->drawnGuides;
}

void
SceneViewportRenderer::setFreeCamera(const FreeCamera& camera)
{
    _imp->freeCamera = camera;
    _imp->freeCamera.elevation = std::max(kMinElevation, std::min(kMaxElevation, camera.elevation));
    _imp->freeCamera.distance = std::max(camera.distance, 1e-9);
    _imp->framedOnce = true;
    _imp->lookThrough.clear();
}

const SceneViewportRenderer::FreeCamera&
SceneViewportRenderer::getFreeCamera() const
{
    return _imp->freeCamera;
}

void
SceneViewportRenderer::setViewMode(ViewModeEnum mode)
{
    _imp->lookThrough.clear();
    _imp->freeCamera.viewMode = mode;
    // Perspective (V) after an orthographic view starts from its angle.
    switch (mode) {
    case eViewModePerspective:
        break;
    case eViewModeFront:
        _imp->freeCamera.azimuth = 0.;
        _imp->freeCamera.elevation = 0.;
        break;
    case eViewModeBack:
        _imp->freeCamera.azimuth = 180.;
        _imp->freeCamera.elevation = 0.;
        break;
    case eViewModeRight:
        _imp->freeCamera.azimuth = 90.;
        _imp->freeCamera.elevation = 0.;
        break;
    case eViewModeLeft:
        _imp->freeCamera.azimuth = -90.;
        _imp->freeCamera.elevation = 0.;
        break;
    case eViewModeTop:
        _imp->freeCamera.azimuth = 0.;
        _imp->freeCamera.elevation = kMaxElevation;
        break;
    case eViewModeBottom:
        _imp->freeCamera.azimuth = 0.;
        _imp->freeCamera.elevation = kMinElevation;
        break;
    }
}

bool
SceneViewportRenderer::isUpAxisZ() const
{
    return _imp->zUp;
}

SceneViewportRenderer::ViewModeEnum
SceneViewportRenderer::getViewMode() const
{
    return _imp->freeCamera.viewMode;
}

void
SceneViewportRenderer::setClipPlanes(const ClipPlanes& planes)
{
    _imp->clipPlanes = planes;
    _imp->clipPlanes.nearClip = std::max(planes.nearClip, 1e-6);
    _imp->clipPlanes.farClip = std::max(planes.farClip, _imp->clipPlanes.nearClip * 1.0001);
}

const SceneViewportRenderer::ClipPlanes&
SceneViewportRenderer::getClipPlanes() const
{
    return _imp->clipPlanes;
}

void
SceneViewportRenderer::getFreeCameraClipRange(double* nearClip,
                                              double* farClip) const
{
    _imp->freeClipRange(nearClip, farClip);
}

namespace {
void
storeMatrix(const GfMatrix4d& matrix,
            double out[16])
{
    const double* values = matrix.GetArray();

    std::copy(values, values + 16, out);
}

void
setBusy(bool* busy)
{
    if (busy) {
        *busy = true;
    }
}
} // anon namespace

bool
SceneViewportRenderer::getViewPose(int width,
                                   int height,
                                   CameraPose* pose,
                                   bool* busy) const
{
    const double aspect = double(std::max(width, 1)) / double(std::max(height, 1));

    pose->aspect = aspect;
    storeMatrix(GfMatrix4d(1.), pose->parentToWorld);
    if (!_imp->lookThrough.empty()) {
        std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            setBusy(busy);

            return false;
        }
        const UsdGeomCamera camera = _imp->lookThroughCamera();
        if (!camera) {
            return false;
        }
        const UsdTimeCode time(_imp->timeCode());
        GfCamera gfCamera = _imp->lookThroughGfCamera(camera);
        CameraUtilConformWindow(&gfCamera, CameraUtilMatchVertically, aspect);
        UsdGeomXformCache xforms(time);
        storeMatrix(_imp->hasLookThroughOverride() ? _imp->lookThroughOverride : xforms.GetLocalToWorldTransform(camera.GetPrim()), pose->cameraToWorld);
        storeMatrix(xforms.GetParentToWorldTransform(camera.GetPrim()), pose->parentToWorld);
        pose->orthographic = (gfCamera.GetProjection() == GfCamera::Orthographic);
        // Apertures are in tenths of a scene unit, as GfCamera::APERTURE_UNIT says.
        pose->viewHeight = pose->orthographic ? gfCamera.GetVerticalAperture() * GfCamera::APERTURE_UNIT
                                              : gfCamera.GetVerticalAperture() / std::max(double(gfCamera.GetFocalLength()), 1e-9);
        const GfRange1f clipping = gfCamera.GetClippingRange();
        pose->nearClip = clipping.GetMin();
        pose->farClip = clipping.GetMax();
        // Turn about the scene's centre, at its depth ahead of the camera.
        const GfMatrix4d cameraToWorld = gfCamera.GetTransform();
        const GfVec3d eye = cameraToWorld.ExtractTranslation();
        const GfVec3d forward = -cameraToWorld.TransformDir(GfVec3d(0., 0., 1.)).GetNormalized();
        double depth = 0.;
        {
            std::lock_guard<std::mutex> summaryLock(_imp->summaryMutex);
            if (!_imp->pivotBounds.IsEmpty()) {
                depth = GfDot(_imp->pivotBounds.GetMidpoint() - eye, forward);
                if (depth <= 1e-6) {
                    depth = _imp->pivotBounds.GetSize().GetLength() * 0.5;
                }
            }
        }
        pose->pivotDepth = (depth > 1e-6) ? depth : 1.;

        return true;
    }
    const FreeCamera& freeCamera = _imp->freeCamera;
    const double distance = std::max(freeCamera.distance, 1e-9);
    GfVec3d back, up;
    _imp->viewBasis(&back, &up);
    GfMatrix4d view;
    view.SetLookAt(_imp->pivot() + back * distance, _imp->pivot(), up);
    storeMatrix(view.GetInverse(), pose->cameraToWorld);
    pose->orthographic = _imp->isOrthographic();
    const double tanHalf = std::tan(degreesToRadians(freeCamera.fovY) * 0.5);
    pose->viewHeight = pose->orthographic ? 2. * distance * tanHalf : 2. * tanHalf;
    _imp->freeClipRange(&pose->nearClip, &pose->farClip);
    pose->pivotDepth = distance;

    return true;
}

SceneViewportRenderer::FrameBounds
SceneViewportRenderer::computeFrameBounds(const std::vector<std::string>& selection,
                                          double timeCode) const
{
    FrameBounds bounds;

    bounds.selection = !selection.empty();
    // Before the viewer lock, the order every reader takes them in.
    SceneWriteBarrier::ReadScope read;
    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();
    const UsdStageRefPtr stage = _imp->currentStage();
    if (!stage) {
        return bounds;
    }
    const UsdTimeCode time(timeCode);
    // With useExtentsHint, an unloaded model counts by the extent hint authored over its payload
    // (usdGeom/bboxCache.h), so framing never reads a payload.
    UsdGeomBBoxCache bboxes(time, { UsdGeomTokens->default_, UsdGeomTokens->proxy }, true);
    GfRange3d range;
    if (selection.empty()) {
        range = bboxes.ComputeWorldBound(stage->GetPseudoRoot()).ComputeAlignedRange();
        std::lock_guard<std::mutex> summaryLock(_imp->summaryMutex);
        _imp->pivotBounds = range;
    } else {
        UsdGeomXformCache xforms(time);
        for (const std::string& path : selection) {
            if (!SdfPath::IsValidPathString(path)) {
                continue;
            }
            const UsdPrim prim = stage->GetPrimAtPath(SdfPath(path));
            if (!prim) {
                continue;
            }
            GfRange3d bound = bboxes.ComputeWorldBound(prim).ComputeAlignedRange();
            if (bound.IsEmpty() && prim.IsA<UsdVolVolume>()) {
                // With no authored extent, the box the volume's guide draws, from its files.
                bound = GfBBox3d(SceneGuides::computeVolumeLocalBounds(prim, time, _imp->volumeFiles.get()),
                                 xforms.GetLocalToWorldTransform(prim))
                            .ComputeAlignedRange();
            }
            if (bound.IsEmpty()) {
                // A camera, light or empty transform has no extent: frame where it is.
                range.UnionWith(xforms.GetLocalToWorldTransform(prim).Transform(GfVec3d(0.)));
            } else {
                range.UnionWith(bound);
            }
        }
    }
    if (!range.IsEmpty()) {
        for (int i = 0; i < 3; ++i) {
            bounds.min[i] = range.GetMin()[i];
            bounds.max[i] = range.GetMax()[i];
        }
        bounds.empty = false;
    }

    return bounds;
} // SceneViewportRenderer::computeFrameBounds

void
SceneViewportRenderer::applyFrameBounds(const FrameBounds& bounds)
{
    if (!bounds.selection) {
        _imp->lookThrough.clear();
    }
    if (bounds.empty) {
        return;
    }
    _imp->lookThrough.clear();
    const GfRange3d range(GfVec3d(bounds.min[0], bounds.min[1], bounds.min[2]), GfVec3d(bounds.max[0], bounds.max[1], bounds.max[2]));
    const GfVec3d centre = range.GetMidpoint();
    double radius = range.GetSize().GetLength() * 0.5;
    if (radius < 1e-6) {
        radius = bounds.selection ? kDefaultFrameRadius : 1e-6;
    }
    _imp->freeCamera.pivot[0] = centre[0];
    _imp->freeCamera.pivot[1] = centre[1];
    _imp->freeCamera.pivot[2] = centre[2];
    _imp->freeCamera.distance = radius / std::sin(degreesToRadians(_imp->freeCamera.fovY) * 0.5) * 1.05;
    _imp->framedOnce = true;
}

void
SceneViewportRenderer::frameScene()
{
    applyFrameBounds(computeFrameBounds(std::vector<std::string>(), _imp->timeCode()));
}

void
SceneViewportRenderer::frameSelection()
{
    applyFrameBounds(computeFrameBounds(_imp->selected, _imp->timeCode()));
}

void
SceneViewportRenderer::tumble(double azimuthDegrees,
                              double elevationDegrees)
{
    _imp->noteCameraMoved();
    _imp->lookThrough.clear();
    // Tumbling an orthographic view leaves its axis.
    _imp->freeCamera.viewMode = eViewModePerspective;
    _imp->freeCamera.azimuth = std::fmod(_imp->freeCamera.azimuth + azimuthDegrees, 360.);
    _imp->freeCamera.elevation = std::max(kMinElevation, std::min(kMaxElevation, _imp->freeCamera.elevation + elevationDegrees));
}

void
SceneViewportRenderer::releaseStormEngine()
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    _imp->dropEngine();
}

bool
SceneViewportRenderer::tryReleaseStormEngine()
{
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        return false;
    }
    const StormGLSection section(std::try_to_lock);
    if (!section.owns()) {
        return false;
    }
    _imp->dropEngine();

    return true;
}

void
SceneViewportRenderer::pan(double dxPixels,
                           double dyPixels,
                           int viewHeight)
{
    _imp->noteCameraMoved();
    _imp->lookThrough.clear();
    GfVec3d back, viewUp;
    _imp->viewBasis(&back, &viewUp);
    const GfVec3d right = GfCross(viewUp, back).GetNormalized();
    const GfVec3d up = GfCross(back, right).GetNormalized();
    const double unitsPerPixel = 2. * _imp->freeCamera.distance * std::tan(degreesToRadians(_imp->freeCamera.fovY) * 0.5) / std::max(viewHeight, 1);
    // The scene follows the mouse, so the pivot moves the other way.
    const GfVec3d pivot = _imp->pivot() - right * (dxPixels * unitsPerPixel) + up * (dyPixels * unitsPerPixel);

    _imp->freeCamera.pivot[0] = pivot[0];
    _imp->freeCamera.pivot[1] = pivot[1];
    _imp->freeCamera.pivot[2] = pivot[2];
}

void
SceneViewportRenderer::dolly(double factor)
{
    _imp->noteCameraMoved();
    _imp->lookThrough.clear();
    if (factor > 0.) {
        _imp->freeCamera.distance = std::max(_imp->freeCamera.distance * factor, 1e-9);
    }
}

std::vector<std::string>
SceneViewportRenderer::getStageCameraPaths() const
{
    const std::shared_ptr<const Implementation::StageSummary> summary = _imp->getStageSummary();

    return summary ? summary->cameraPaths : std::vector<std::string>();
}

void
SceneViewportRenderer::setLookThroughCamera(const std::string& path)
{
    _imp->lookThrough = path;
    _imp->guideBatchesValid = false;
    _imp->lookThroughOverridePath.clear();
}

const std::string&
SceneViewportRenderer::getLookThroughCamera() const
{
    return _imp->lookThrough;
}

void
SceneViewportRenderer::setLookThroughTransform(const double cameraToWorld[16])
{
    _imp->lookThroughOverridePath = _imp->lookThrough;
    std::copy(cameraToWorld, cameraToWorld + 16, _imp->lookThroughOverride.data());
}

void
SceneViewportRenderer::clearLookThroughTransform()
{
    _imp->lookThroughOverridePath.clear();
}

bool
SceneViewportRenderer::hasLookThroughTransform() const
{
    return _imp->hasLookThroughOverride();
}

SceneViewportRenderer::CameraExposure
SceneViewportRenderer::getCameraExposure() const
{
    return _imp->getCameraExposure();
}

void
SceneViewportRenderer::setSelectedPrims(const std::vector<std::string>& paths)
{
    _imp->selected = paths;
    _imp->guideBatchesValid = false;
    _imp->boxColoursValid = false;
    _imp->standInColoursValid = false;
    _imp->fillColoursValid = false;
    std::lock_guard<std::mutex> lock(_imp->engineSelectionMutex);
    _imp->engineSelection = paths;
    ++_imp->selectionPosted;
    _imp->engineSelectionDirty = true;
}

const std::vector<std::string>&
SceneViewportRenderer::getSelectedPrims() const
{
    return _imp->selected;
}

void
SceneViewportRenderer::setTransformHandles(const TransformHandles& handles)
{
    _imp->hasHandles = true;
    _imp->handles = handles;
}

void
SceneViewportRenderer::clearTransformHandles()
{
    _imp->hasHandles = false;
    // Only an op's drag goes with its handles: every paint clears them while a GeoEdit is shown,
    // and a selection, component or geometry node drag has to outlive that.
    if (!_imp->dragSelection && !_imp->dragComponents && !_imp->dragGeo) {
        _imp->highlightedHandle = SceneGizmo::kNoHandle;
        _imp->dragHandle = SceneGizmo::kNoHandle;
    }
}

void
SceneViewportRenderer::setComponentHandles(const double origin[3],
                                           const double axes[9],
                                           bool peak)
{
    std::lock_guard<std::mutex> lock(_imp->componentHandlesMutex);
    _imp->componentFrame.origin = GfVec3d(origin[0], origin[1], origin[2]);
    for (int i = 0; i < 3; ++i) {
        const GfVec3d axis(axes[i * 3], axes[i * 3 + 1], axes[i * 3 + 2]);
        _imp->componentFrame.axes[i] = axis;
        _imp->componentFrame.rotateAxes[i] = axis;
        _imp->componentFrame.scaleAxes[i] = axis;
    }
    _imp->componentPeak = peak;
    _imp->hasComponentHandles = true;
}

void
SceneViewportRenderer::clearComponentHandles()
{
    if (!_imp->hasComponentHandles) {
        return;
    }
    _imp->hasComponentHandles = false;
    if (!_imp->dragComponents) {
        _imp->highlightedHandle = SceneGizmo::kNoHandle;
    }
}

void
SceneViewportRenderer::setGeoHandles(const GeoNodeHandle& handle,
                                     const std::array<bool, 13>& readOnly)
{
    const auto vec = [](const GeoNodeHandle::Vec3& v) {
        return GfVec3d(v[0], v[1], v[2]);
    };
    std::lock_guard<std::mutex> lock(_imp->geoHandlesMutex);
    _imp->geoFrame.origin = vec(handle.origin);
    for (int i = 0; i < 3; ++i) {
        _imp->geoFrame.axes[i] = vec(handle.axes[std::size_t(i)]);
        _imp->geoFrame.rotateAxes[i] = vec(handle.rotateAxes[std::size_t(i)]);
        _imp->geoFrame.scaleAxes[i] = vec(handle.scaleAxes[std::size_t(i)]);
    }
    for (int part = 0; part < SceneGizmo::kNumAllHandles; ++part) {
        _imp->geoOffered[std::size_t(part)] = geoHandleOffersPart(handle, part);
        _imp->geoPivotOffered[std::size_t(part)] = geoHandleOffersPivotPart(handle, part);
        _imp->geoReadOnly[std::size_t(part)] = readOnly[std::size_t(part)];
    }
    _imp->geoOutline.clear();
    for (const std::vector<GeoNodeHandle::Vec3>& line : handle.outline) {
        std::vector<GfVec3d> points;
        for (const GeoNodeHandle::Vec3& p : line) {
            points.push_back(vec(p));
        }
        _imp->geoOutline.push_back(points);
    }
    _imp->hasGeoHandles = true;
}

void
SceneViewportRenderer::clearGeoHandles()
{
    if (!_imp->hasGeoHandles) {
        return;
    }
    _imp->hasGeoHandles = false;
    if (!_imp->dragGeo) {
        _imp->highlightedHandle = SceneGizmo::kNoHandle;
    }
}

bool
SceneViewportRenderer::hasGeoHandles() const
{
    return _imp->hasGeoHandles;
}

bool
SceneViewportRenderer::isGeoTransformDrag() const
{
    return (_imp->dragHandle != SceneGizmo::kNoHandle) && _imp->dragGeo;
}

bool
SceneViewportRenderer::hasComponentHandles() const
{
    return _imp->hasComponentHandles;
}

bool
SceneViewportRenderer::isComponentTransformDrag() const
{
    return (_imp->dragHandle != SceneGizmo::kNoHandle) && _imp->dragComponents;
}

void
SceneViewportRenderer::setTransformTool(int tool)
{
    _imp->transformTool = (SceneTransform::ToolEnum)std::max(0, std::min(tool, (int)SceneTransform::eToolNodeHandle));
}

int
SceneViewportRenderer::getTransformTool() const
{
    return _imp->transformTool;
}

void
SceneViewportRenderer::setTransformSpace(int space)
{
    _imp->transformSpace = (SceneTransform::SpaceEnum)std::max(0, std::min(space, (int)SceneTransform::eSpaceParent));
}

int
SceneViewportRenderer::getTransformSpace() const
{
    return _imp->transformSpace;
}

void
SceneViewportRenderer::setTransformPivot(int pivot)
{
    _imp->transformPivot = (SceneTransform::PivotEnum)std::max(0, std::min(pivot, (int)SceneTransform::ePivotEdited));
    // A detached handle goes to the new pivot, and stays there.
    _imp->hasDetachedOrigin = false;
}

int
SceneViewportRenderer::getTransformPivot() const
{
    return _imp->transformPivot;
}

void
SceneViewportRenderer::setTransformPivotMode(bool pivotMode)
{
    _imp->pivotMode = pivotMode;
}

bool
SceneViewportRenderer::isTransformPivotMode() const
{
    return _imp->pivotMode;
}

void
SceneViewportRenderer::setTransformHandleScale(double scale)
{
    if ((scale > 0.) && std::isfinite(scale)) {
        _imp->handleScale = scale;
    }
}

double
SceneViewportRenderer::getTransformHandleScale() const
{
    return _imp->handleScale;
}

void
SceneViewportRenderer::setTransformPersistent(bool persistent)
{
    _imp->persistent = persistent;
    _imp->persistentPaths = persistent ? _imp->selected : std::vector<std::string>();
}

bool
SceneViewportRenderer::isTransformPersistent() const
{
    return _imp->persistent;
}

void
SceneViewportRenderer::setTransformDetached(bool detached)
{
    _imp->detached = detached;
    _imp->hasDetachedOrigin = false;
}

bool
SceneViewportRenderer::isTransformDetached() const
{
    return _imp->detached;
}

void
SceneViewportRenderer::setEditedPivot(const std::string& path,
                                      const double local[3])
{
    _imp->editedPivotPath = path;
    _imp->editedPivotLocal = GfVec3d(local[0], local[1], local[2]);
}

void
SceneViewportRenderer::clearEditedPivot()
{
    _imp->editedPivotPath.clear();
}

bool
SceneViewportRenderer::isPivotTransformDrag() const
{
    return (_imp->dragHandle != SceneGizmo::kNoHandle) && _imp->dragSelection && _imp->pivotMode;
}

bool
SceneViewportRenderer::getPivotDrag(const SceneTransform::Change& change,
                                    double frame,
                                    SceneTransformDrag* drag)
{
    if (!isPivotTransformDrag() || _imp->dragPrims.empty()) {
        return false;
    }
    const GfVec3d pivot = SceneTransformWidget::computeDelta(_imp->dragFrame, _imp->dragHandle, change.value, change.second).Transform(_imp->dragFrame.origin);
    // The prims stay put through a pivot drag, so their world transforms at the press still hold.
    const SceneTransformPrim& current = _imp->dragPrims.back();
    const GfMatrix4d world = SceneTransformWidget::loadMatrix(current.world);
    _imp->editedPivotPath = current.path;
    _imp->editedPivotLocal = world.GetInverse().Transform(pivot);
    drag->prims = _imp->dragPrims;
    SceneTransformWidget::storeMatrix(GfMatrix4d(1.), drag->delta);
    drag->tool = _imp->transformTool;
    drag->frame = frame;
    for (int i = 0; i < 3; ++i) {
        drag->pivot[i] = pivot[i];
    }

    return true;
}

bool
SceneViewportRenderer::hasTransformHandles() const
{
    SceneGizmo::Frame frame;
    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();

    return _imp->computeHandleFrame(&frame);
}

bool
SceneViewportRenderer::hasSelectionHandles(bool* busy) const
{
    SceneGizmo::Frame frame;
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        setBusy(busy);

        return false;
    }

    return _imp->computeSelectionFrame(&frame);
}

bool
SceneViewportRenderer::getDrawnTransformHandles(int width,
                                                int height,
                                                std::vector<int>* handles,
                                                std::vector<double>* pixels,
                                                std::vector<double>* frameValues,
                                                bool* busy) const
{
    SceneGizmo::Frame frame;
    bool selection = false;
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        setBusy(busy);

        return false;
    }
    handles->clear();
    pixels->clear();
    frameValues->clear();
    if ((width <= 0) || (height <= 0) || !_imp->computeHandleFrame(&frame, &selection)) {
        return false;
    }
    const SceneGizmo::View view = _imp->makeView(width, height);
    for (int handle = 0; handle < SceneGizmo::kNumAllHandles; ++handle) {
        GfVec2d pixel;
        if (_imp->isDrawnHandle(handle, selection) && SceneGizmo::getHandlePixel(view, frame, handle, &pixel, _imp->getLayout(selection), _imp->handleScale)) {
            handles->push_back(handle);
            pixels->push_back(pixel[0]);
            pixels->push_back(pixel[1]);
        }
    }
    GfVec2d peakPixel;
    if (_imp->isDrawnHandle(kComponentPeakHandle, selection) && _imp->getPeakHandlePixel(view, frame, &peakPixel)) {
        handles->push_back(kComponentPeakHandle);
        pixels->push_back(peakPixel[0]);
        pixels->push_back(peakPixel[1]);
    }
    const GfVec3d* vectors[4] = { &frame.origin, &frame.axes[0], &frame.axes[1], &frame.axes[2] };
    for (const GfVec3d* v : vectors) {
        for (int i = 0; i < 3; ++i) {
            frameValues->push_back((*v)[i]);
        }
    }

    return true;
} // SceneViewportRenderer::getDrawnTransformHandles

int
SceneViewportRenderer::hitTestTransformHandles(double x,
                                               double y,
                                               int width,
                                               int height,
                                               bool* busy) const
{
    SceneGizmo::Frame frame;
    bool selection = false;
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        setBusy(busy);

        return SceneGizmo::kNoHandle;
    }
    if ((width <= 0) || (height <= 0) || !_imp->computeHandleFrame(&frame, &selection)) {
        return SceneGizmo::kNoHandle;
    }
    const SceneGizmo::View view = _imp->makeView(width, height);

    return SceneGizmo::hitTest(view, _imp->buildDrawnHandles(frame, selection, SceneGizmo::getHandleLength(view, frame, _imp->handleScale)), GfVec2d(x, y));
}

void
SceneViewportRenderer::setHighlightedTransformHandle(int handle)
{
    _imp->highlightedHandle = handle;
}

int
SceneViewportRenderer::getHighlightedTransformHandle() const
{
    return _imp->highlightedHandle;
}

bool
SceneViewportRenderer::getTransformHandlePixel(int handle,
                                               int width,
                                               int height,
                                               double* x,
                                               double* y) const
{
    SceneGizmo::Frame frame;
    bool selection = false;
    std::shared_lock<std::shared_mutex> lock = _imp->lockShared();

    if ((width <= 0) || (height <= 0) || !_imp->computeHandleFrame(&frame, &selection) || !_imp->isDrawnHandle(handle, selection)) {
        return false;
    }
    GfVec2d pixel;
    const SceneGizmo::View view = _imp->makeView(width, height);
    const bool found = (handle == kComponentPeakHandle) ? _imp->getPeakHandlePixel(view, frame, &pixel)
                                                        : SceneGizmo::getHandlePixel(view, frame, handle, &pixel, _imp->getLayout(selection), _imp->handleScale);
    if (!found) {
        return false;
    }
    *x = pixel[0];
    *y = pixel[1];

    return true;
}

bool
SceneViewportRenderer::beginTransformDrag(int handle,
                                          double x,
                                          double y,
                                          int width,
                                          int height,
                                          bool* busy)
{
    SceneGizmo::Frame frame;
    bool selection = false;
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        setBusy(busy);

        return false;
    }
    // A preview still waiting for its scene goes now: the new drag measures from the scene shown.
    _imp->clearPreviewLocked();
    _imp->dragHandle = SceneGizmo::kNoHandle;
    _imp->dragSelection = false;
    _imp->dragComponents = false;
    _imp->dragGeo = false;
    if (!_imp->computeHandleFrame(&frame, &selection) || !_imp->isDrawnHandle(handle, selection)) {
        return false;
    }
    _imp->dragPrims.clear();
    _imp->dragPrimFrames.clear();
    _imp->dragOpTargets.clear();
    _imp->componentDragChange = 0.;
    _imp->componentDragSecond = 0.;
    _imp->componentDragChanged = false;
    _imp->geoDragChange = 0.;
    _imp->geoDragSecond = 0.;
    if (_imp->hasComponentHandles) {
        _imp->dragComponents = true;
    } else if (_imp->hasGeoHandles) {
        _imp->dragGeo = true;
    } else if (selection) {
        const double time = _imp->timeCode();
        UsdGeomXformCache xforms((UsdTimeCode(time)));
        const std::vector<UsdPrim> prims = _imp->transformablePrims();
        for (const UsdPrim& prim : prims) {
            SceneTransformPrim described;
            SceneTransformWidget::describePrim(prim, &xforms, time, &described);
            _imp->dragPrims.push_back(described);
        }
        if ((_imp->transformSpace == SceneTransform::eSpaceLocal) && (prims.size() > 1)) {
            for (std::size_t i = 0; i < prims.size(); ++i) {
                // A pivot that is not the selection's centre was put on the current prim.
                SceneGizmo::Frame own = frame;
                if (((i + 1 < prims.size()) || (_imp->transformPivot == SceneTransform::ePivotSelectionCentre))
                    && !SceneTransformWidget::computeFrame({ prims[i] }, time, SceneTransform::eSpaceLocal, SceneTransform::ePivotCurrentPrim, &own)) {
                    own = frame;
                }
                _imp->dragPrimFrames.push_back(own);
            }
        }
    } else {
        if (!_imp->computeTargetSpace(_imp->handles.primPath, _imp->handles.opName, &_imp->dragOpSpace)) {
            return false;
        }
        _imp->dragOpTargets.push_back(std::make_pair(_imp->handles.primPath, _imp->dragOpSpace));
        for (const TransformHandles::Target& target : _imp->handles.otherTargets) {
            GfMatrix4d space;
            if ((target.primPath != _imp->handles.primPath) && _imp->computeTargetSpace(target.primPath, target.opName, &space)) {
                _imp->dragOpTargets.push_back(std::make_pair(target.primPath, space));
            }
        }
    }
    _imp->dragHandle = handle;
    _imp->dragSelection = selection;
    _imp->dragFrame = frame;
    _imp->dragPressPixel = GfVec2d(x, y);
    _imp->dragRotateTrack = SceneGizmo::RotateTrack();
    // As drawGrid() measures it.
    _imp->dragGridSpacing = _imp->computeGridSpacing(_imp->lookThroughCamera() ? _imp->computeFrustum(width, height).GetPosition() : _imp->freeEye());
    _imp->dragChange = 0.;
    _imp->dragSecond = 0.;
    _imp->dragChanged = false;

    return true;
} // SceneViewportRenderer::beginTransformDrag

bool
SceneViewportRenderer::isSelectionTransformDrag() const
{
    return (_imp->dragHandle != SceneGizmo::kNoHandle) && _imp->dragSelection;
}

double
SceneViewportRenderer::getDragGridSpacing() const
{
    return (_imp->dragHandle != SceneGizmo::kNoHandle) ? _imp->dragGridSpacing : 0.;
}

bool
SceneViewportRenderer::getTransformDragChange(double x,
                                              double y,
                                              int width,
                                              int height,
                                              SceneTransform::Change* change,
                                              bool* busy,
                                              const TransformSnap& snap) const
{
    if ((_imp->dragHandle == SceneGizmo::kNoHandle) || (width <= 0) || (height <= 0)) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::defer_lock);

    // The free camera's view reads no prim, so its drags follow the mouse through a load.
    if (!_imp->lookThrough.empty() && !lock.try_lock()) {
        setBusy(busy);

        return false;
    }

    const int handle = _imp->dragComponents ? Implementation::componentGizmoHandle(_imp->dragHandle) : _imp->dragHandle;
    SceneGizmo::SnapSettings settings;
    settings.mode = (SceneGizmo::SnapModeEnum)snap.mode;
    settings.gridSpacing = _imp->dragGridSpacing;
    settings.translateStep = snap.translateStep;
    settings.rotateStep = snap.rotateStep;
    settings.scaleStep = snap.scaleStep;

    return SceneGizmo::computeDragChange(_imp->makeView(width, height), _imp->dragFrame, handle, _imp->dragPressPixel, GfVec2d(x, y), &change->value, &change->second, settings, &_imp->dragRotateTrack);
}

bool
SceneViewportRenderer::previewTransformDrag(const SceneTransform::Change& change,
                                            bool* busy)
{
    if (_imp->dragHandle == SceneGizmo::kNoHandle) {
        return false;
    }
    if (_imp->dragComponents) {
        _imp->componentDragChange = change.value;
        _imp->componentDragSecond = change.second;
        _imp->componentDragChanged = true;

        return false;
    }
    if (_imp->dragGeo) {
        _imp->geoDragChange = change.value;
        _imp->geoDragSecond = change.second;

        return false;
    }
    std::vector<std::pair<std::string, GfMatrix4d>> deltas;
    if (_imp->dragSelection && _imp->pivotMode) {
        // Only the handles move, drawn from dragChange.
    } else if (_imp->dragSelection) {
        const std::vector<GfMatrix4d> primDeltas = _imp->computePrimDeltas(change);
        for (std::size_t i = 0; i < primDeltas.size(); ++i) {
            deltas.push_back(std::make_pair(_imp->dragPrims[i].path, primDeltas[i]));
        }
    } else if (!_imp->opHandlesOwn()) {
        // op' = op * space * delta * space^-1, so a target placed by its own space moves by
        // target^-1 * space * delta * space^-1 * target.
        const GfMatrix4d delta = SceneTransformWidget::computeDelta(_imp->dragFrame, _imp->dragHandle, change.value, change.second);
        const GfMatrix4d opChange = _imp->dragOpSpace * delta * _imp->dragOpSpace.GetInverse();
        for (const std::pair<std::string, GfMatrix4d>& target : _imp->dragOpTargets) {
            deltas.push_back(std::make_pair(target.first, target.second.GetInverse() * opChange * target.second));
        }
    } else {
        // W = inner * op * space, so W' = W * space^-1 op^-1 op' space.
        GfVec3d translate, rotate, scale;
        _imp->changeOpValues(SceneGizmo::kNoHandle, 0., &translate, &rotate, &scale);
        const GfMatrix4d opInverse = _imp->composeOp(translate, rotate, scale).GetInverse();
        _imp->changeOpValues(_imp->dragHandle, change.value, &translate, &rotate, &scale);
        const GfMatrix4d changed = _imp->composeOp(translate, rotate, scale);
        for (const std::pair<std::string, GfMatrix4d>& target : _imp->dragOpTargets) {
            deltas.push_back(std::make_pair(target.first, target.second.GetInverse() * opInverse * changed * target.second));
        }
    }
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        setBusy(busy);

        return false;
    }
    _imp->dragChange = change.value;
    _imp->dragSecond = change.second;
    _imp->dragChanged = true;
    if (!_imp->sceneStage || deltas.empty()) {
        return false;
    }
    _imp->guidesValid = false;
    if (!_imp->sceneStage->setPreviewTransforms(deltas, _imp->timeCode())) {
        return false;
    }
    _imp->progressive->invalidate();

    return true;
} // SceneViewportRenderer::previewTransformDrag

bool
SceneViewportRenderer::getTransformDrag(const SceneTransform::Change& change,
                                        double frame,
                                        SceneTransformDrag* drag) const
{
    if ((_imp->dragHandle == SceneGizmo::kNoHandle) || !_imp->dragSelection || _imp->pivotMode || _imp->dragPrims.empty()) {
        return false;
    }
    drag->prims = _imp->dragPrims;
    const GfMatrix4d delta = SceneTransformWidget::computeDelta(_imp->dragFrame, _imp->dragHandle, change.value, change.second);
    SceneTransformWidget::storeMatrix(delta, drag->delta);
    drag->primDeltas.clear();
    if (!_imp->dragPrimFrames.empty()) {
        for (const GfMatrix4d& primDelta : _imp->computePrimDeltas(change)) {
            std::array<double, 16> stored;
            SceneTransformWidget::storeMatrix(primDelta, stored.data());
            drag->primDeltas.push_back(stored);
        }
    }
    drag->uniformScale = (SceneGizmo::getHandleKind(_imp->dragHandle) == SceneGizmo::eHandleKindUniformScale) ? change.value : 1.;
    if (_imp->detached) {
        // The detached handles go where the drag left them.
        _imp->detachedOrigin = delta.Transform(_imp->dragFrame.origin);
        _imp->hasDetachedOrigin = true;
    }
    drag->tool = _imp->transformTool;
    drag->frame = frame;
    for (int i = 0; i < 3; ++i) {
        drag->pivot[i] = _imp->dragFrame.origin[i];
    }

    return true;
}

bool
SceneViewportRenderer::getOpHandleDrag(const SceneTransform::Change& change,
                                       double space[16],
                                       double delta[16],
                                       double* uniformScale) const
{
    if ((_imp->dragHandle == SceneGizmo::kNoHandle) || _imp->dragSelection || _imp->dragComponents || _imp->dragGeo || _imp->opHandlesOwn()) {
        return false;
    }
    SceneTransformWidget::storeMatrix(_imp->dragOpSpace, space);
    SceneTransformWidget::storeMatrix(SceneTransformWidget::computeDelta(_imp->dragFrame, _imp->dragHandle, change.value, change.second), delta);
    *uniformScale = (SceneGizmo::getHandleKind(_imp->dragHandle) == SceneGizmo::eHandleKindUniformScale) ? change.value : 1.;

    return true;
}

bool
SceneViewportRenderer::getSelectionTransformPrims(double frame,
                                                  SceneTransformDrag* drag,
                                                  bool* busy) const
{
    SceneGizmo::Frame handleFrame;
    std::shared_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        setBusy(busy);

        return false;
    }
    if (!_imp->computeSelectionFrame(&handleFrame)) {
        return false;
    }
    const double time = _imp->timeCode();
    UsdGeomXformCache xforms((UsdTimeCode(time)));
    drag->prims.clear();
    for (const UsdPrim& prim : _imp->transformablePrims()) {
        SceneTransformPrim described;
        SceneTransformWidget::describePrim(prim, &xforms, time, &described);
        drag->prims.push_back(described);
    }
    SceneTransformWidget::storeMatrix(GfMatrix4d(1.), drag->delta);
    drag->tool = _imp->transformTool;
    drag->frame = frame;
    for (int i = 0; i < 3; ++i) {
        drag->pivot[i] = handleFrame.origin[i];
    }

    return !drag->prims.empty();
}

void
SceneViewportRenderer::endTransformDrag()
{
    _imp->dragHandle = SceneGizmo::kNoHandle;
    _imp->dragSelection = false;
    _imp->dragComponents = false;
    _imp->componentDragChange = 0.;
    _imp->componentDragSecond = 0.;
    _imp->componentDragChanged = false;
    _imp->dragGeo = false;
    _imp->geoDragChange = 0.;
    _imp->geoDragSecond = 0.;
    _imp->dragPrims.clear();
    _imp->dragPrimFrames.clear();
    _imp->dragOpTargets.clear();
    _imp->dragChange = 0.;
    _imp->dragSecond = 0.;
    _imp->dragChanged = false;
}

bool
SceneViewportRenderer::clearTransformPreview()
{
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        return false;
    }
    _imp->clearPreviewLocked();

    return true;
}

void
SceneViewportRenderer::clearTransformPreviewAfter(U64 serial)
{
    _imp->previewClearAfter = serial;
}

bool
SceneViewportRenderer::render(unsigned int fbo,
                              int width,
                              int height)
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
    const bool done = renderLocked(fbo, width, height, true, true) == eRenderStatusDone;
    // Only this caller waits for every prim: an engine a pick or a switch makes afterwards fills paced.
    _imp->setFillPaced(true);

    return done;
}

SceneViewportRenderer::RenderStatusEnum
SceneViewportRenderer::renderIfIdle(unsigned int fbo,
                                    int width,
                                    int height)
{
    std::unique_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock()) {
        return eRenderStatusBusy;
    }

    return renderLocked(fbo, width, height, false, false);
}

SceneViewportRenderer::RenderStatusEnum
SceneViewportRenderer::renderRefinementIfIdle(unsigned int fbo,
                                              int width,
                                              int height)
{
    std::unique_lock<std::shared_mutex> lock(_imp->stageMutex, std::try_to_lock);

    if (!lock.owns_lock() || (_imp->rendererId == kRenderDelegateStormId)) {
        return eRenderStatusBusy;
    }

    return renderLocked(fbo, width, height, false, false);
}

SceneViewportRenderer::RenderStatusEnum
SceneViewportRenderer::renderLocked(unsigned int fbo,
                                    int width,
                                    int height,
                                    bool followScene,
                                    bool waitForSections)
{
    if ((width <= 0) || (height <= 0) || !appPTR->isOpenGLLoaded()) {
        return eRenderStatusDone;
    }
    _imp->readCameraExposure();
    // Scene Default follows the renderer the stage's render settings prim names. A paint keeps
    // the renderer it has and leaves the switch to followSceneRenderer(), outside Qt's paint.
    const std::string effective = _imp->effectiveRenderer();
    if (followScene) {
        _imp->switchRenderer(effective);
    }
    _imp->rendererSwitchPending = (effective != _imp->rendererId);
    if (_imp->rendererId != kRenderDelegateStormId) {
        return renderProgressive(fbo, width, height, waitForSections);
    }
    StormGLStateGuard guard;
    std::optional<StormGLSection> heldSection;
    if (waitForSections) {
        heldSection.emplace();
        _imp->stormSectionBusy = false;
    } else {
        heldSection.emplace(std::try_to_lock);
        _imp->stormSectionBusy = !heldSection->owns();
        if (!heldSection->owns()) {
            // The target keeps the last frame.
            return eRenderStatusBusy;
        }
    }
    StormGLSection& section = *heldSection;

    _imp->lastFrameFillComplete = isFillComplete();
    // render() is waited out, and nothing presents its image to let a next batch go.
    _imp->setFillPaced(!followScene);
    if (!_imp->ensureEngine()) {
        if (_imp->engineDeferred) {
            // The target keeps the last frame.
            return eRenderStatusBusy;
        }
        Implementation::bindFrameTarget(fbo, width, height);
        Implementation::clearFrameTarget(_imp->backgroundShown);

        return eRenderStatusDone;
    }
    section.collectWith(_imp->engine->GetHgi());
    _imp->serviceDrawFilter(!_imp->backgroundFramesUsed);
    {
        std::string what;
        bool failed = false;
        try {
            _imp->applyStormSettings();
        } catch (const std::exception& e) {
            failed = true;
            what = e.what();
        } catch (...) {
            failed = true;
        }
        if (failed) {
            // The engine's Hgi goes with it, collecting as it does.
            section.collectWith(nullptr);
            _imp->discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

            return eRenderStatusDone;
        }
    }

    const UsdStageRefPtr stage = _imp->currentStage();
    const HydraRender::EngineCamera camera = _imp->engineCamera(width, height);
    const GfFrustum& frustum = camera.frustum;
    _imp->noteFrameCamera(frustum);
    _imp->sceneLit = _imp->usesSceneLights();
    UsdImagingGLRenderParams params = _imp->renderParams();
    const bool held = _imp->stageHeld;
    const bool kept = !held && _imp->takeBackgroundImage(fbo, width, height, frustum, params);
    const bool tintOnly = !held && !kept && _imp->aovsHold(width, height, frustum, params);
    Implementation::bindFrameTarget(fbo, width, height);
    bool converged = kept || held || tintOnly;
    if (held) {
        // The engine is not handed the stage either: it would take its prims in at full.
        Implementation::clearFrameTarget(_imp->backgroundShown);
    } else if (tintOnly) {
        Implementation::clearFrameTarget(_imp->backgroundShown);
        std::string what;
        bool failed = false;
        try {
            _imp->setCamera(camera, _imp->sceneLit);
        } catch (const std::exception& e) {
            failed = true;
            what = e.what();
        } catch (...) {
            failed = true;
        }
        if (failed) {
            // The engine's Hgi goes with it, collecting as it does.
            section.collectWith(nullptr);
            _imp->discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

            return eRenderStatusDone;
        }
        _imp->lastFramePasses = 0;
        Implementation::bindFrameTarget(fbo, width, height);
        _imp->drawStormGrade(fbo, width, height, _imp->displayProcessor, _imp->gradeGain(), _imp->displayTransform.gamma);
        if (!_imp->drawSelectionPass(section, fbo, width, height, params)) {
            return eRenderStatusDone;
        }
    } else if (!kept) {
        Implementation::clearFrameTarget(_imp->backgroundShown);
        _imp->setCamera(camera, _imp->sceneLit);
        SceneDrawTiming* timing = _imp->drawTiming.get();
        const bool timed = timing && timing->frameStarting(std::chrono::steady_clock::now());
        int passes = 0;
        _imp->frameStarting();
        for (int i = 0; (i < kMaxRenderPasses) && !converged; ++i) {
            std::string what;
            bool failed = false;
            try {
                RenderDelegates::runRenderFaultHook();
                if (i == 0) {
                    _imp->streamTextures();
                } else {
                    StormTextureBudget::sampleFreeVideoMemory();
                }
                const quint64 executeStart = Implementation::steadyNs();
                _imp->engine->Render(stage->GetPseudoRoot(), params);
                _imp->frameNow.executeNs += Implementation::steadyNs() - executeStart;
            } catch (const std::exception& e) {
                failed = true;
                what = e.what();
            } catch (...) {
                failed = true;
            }
            if (failed) {
                // The engine's Hgi goes with it, collecting as it does.
                section.collectWith(nullptr);
                _imp->discardFailedEngine(what.empty() ? std::string("unknown exception") : what);

                return eRenderStatusDone;
            }
            ++passes;
            converged = _imp->engine->IsConverged();
            _imp->refreshLightsHidden();
            const bool lit = _imp->usesSceneLights();
            if (lit != _imp->sceneLit) {
                _imp->sceneLit = lit;
                params.enableSceneLights = lit;
                _imp->setLights(lit);
                converged = false;
            }
        }
        _imp->lastFramePasses = passes;
        if (passes != 0) {
            _imp->noteBudgetFrameRendered();
        }
        _imp->paceTextures();
        _imp->texturesOwed = StormTextureBudget::texturesPending(_imp->engineInstanceId);
        _imp->frameEnded(passes);
        converged = converged && !_imp->texturesOwed && !_imp->drawFilling;
        _imp->noteAovs(converged, width, height, frustum, params);
        if (timed) {
            // The main thread waits for this render, so the GPU is left to finish on its own.
            timing->frameEnded(std::chrono::steady_clock::now(), passes, -1., true);
        }
        // A kept image was graded and tinted by the frame that left it.
        _imp->drawStormGrade(fbo, width, height, _imp->displayProcessor, _imp->gradeGain(), _imp->displayTransform.gamma);
        if (!_imp->drawSelectionPass(section, fbo, width, height, params)) {
            return eRenderStatusDone;
        }
    }
    if (!held) {
        _imp->noteDrawFilterRendered(!kept && !tintOnly);
        _imp->noteStageAbsorbed(params);
    }

    _imp->noteDrawnView(frustum, width, height);
    _imp->feedBoxes();
    SceneGizmo::Frame handleFrame;
    bool handleSelection = false;
    const bool handlesShown = _imp->drawsOverlays() && _imp->computeHandleFrame(&handleFrame, &handleSelection);
    _imp->drawOverlayPass(fbo, frustum, width, height, held, handlesShown ? &handleFrame : nullptr, handleSelection, bool(_imp->lookThroughCamera()), true, false);

    return converged ? eRenderStatusDone : eRenderStatusRefining;
} // renderLocked

void
SceneViewportRenderer::drawOverlays(unsigned int fbo,
                                    int width,
                                    int height,
                                    bool standIn)
{
    Implementation& imp = *_imp;

    if ((width <= 0) || (height <= 0) || !appPTR->isOpenGLLoaded()) {
        return;
    }
    bool readable = false;
    {
        // A sync or a load holding the lock edits the stage for as long as it takes; the overlays
        // then show the stage as last read, at the current camera, rather than wait.
        std::shared_lock<std::shared_mutex> lock(imp.stageMutex, std::try_to_lock);
        if (lock.owns_lock()) {
            readable = true;
            imp.feedBoxes();
            imp.feedStandInBoxes();
            imp.overlayThroughCamera = bool(imp.lookThroughCamera());
            imp.overlayFrustum = imp.computeFrustum(width, height);
            imp.overlayFrustumSet = true;
            imp.overlayHandlesShown = imp.computeHandleFrame(&imp.overlayHandleFrame, &imp.overlayHandleSelection);
            if (imp.showGuides) {
                imp.currentGuides();
            }
            if (imp.hasDisplayHighlight) {
                imp.resolveDisplayHighlight();
            }
            if (imp.hasHover) {
                imp.resolveHoverBound();
            }
        }
    }
    if (readable && imp.exclusiveOwed.exchange(false) && imp.readEnded) {
        imp.readEnded();
    }
    if (!readable) {
        if (imp.lookThrough.empty()) {
            // The free camera is the main thread's own, and needs no stage.
            imp.overlayThroughCamera = false;
            imp.overlayFrustum = imp.computeFrustum(width, height);
            imp.overlayFrustumSet = true;
        }
        if (!imp.hasHandles) {
            imp.overlayHandlesShown = false;
        }
    }
    // What labels and component picks project with: the view the overlays are drawn at, which on
    // the threaded path is the only draw this thread makes.
    if (imp.overlayFrustumSet) {
        imp.noteDrawnView(imp.overlayFrustum, width, height);
    }
    StormGLStateGuard guard;
    imp.drawOverlayPass(fbo, imp.overlayFrustum, width, height, imp.stageHeld,
                        imp.overlayHandlesShown ? &imp.overlayHandleFrame : nullptr, imp.overlayHandleSelection, imp.overlayThroughCamera, false, standIn);
}

void
SceneViewportRenderer::setStandIn(bool enabled,
                                  bool byModel)
{
    _imp->standInEnabled = enabled;
    if (_imp->standInByModel.exchange(byModel) != byModel) {
        // The next feed lists the rows again.
        _imp->standInRulesFed = false;
    }
}

void
SceneViewportRenderer::setFill(bool boxesShown,
                               double budgetMs)
{
    _imp->fillBoxesShown = boxesShown;
    _imp->fillBudgetMs = (budgetMs > 0.) ? budgetMs : kRevealTargetMs;
}

int
SceneViewportRenderer::getStandInBoxCount() const
{
    return _imp->standInBoxesDrawn;
}

bool
SceneViewportRenderer::isStandInListComplete() const
{
    const SceneDrawBoxes::ListPtr list = _imp->standInBoxes->getList();

    return list && list->complete && (list->generation >= _imp->standInBoxes->getGeneration());
}

void
SceneViewportRenderer::releaseOverlayGL()
{
    _imp->releaseBoxesGL();
}

SceneViewportRenderer::RenderStatusEnum
SceneViewportRenderer::renderProgressive(unsigned int fbo,
                                         int width,
                                         int height,
                                         bool waitForSections)
{
    StormGLStateGuard guard;
    HydraRender::ProgressiveRender& progressive = *_imp->progressive;

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(_imp->backgroundShown[0], _imp->backgroundShown[1], _imp->backgroundShown[2], 1.f);
    glClearDepth(1.);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (_imp->refineReleased.exchange(false)) {
        _imp->refineRenderer.clear();
        _imp->uploadedFrame.reset();
    }
    if (_imp->getRendererErrorCopy().empty()) {
        _imp->setRendererErrorCopy(RenderDelegates::unavailableMessage(_imp->rendererId));
    }
    if (_imp->engine) {
        std::optional<StormGLSection> section;
        if (waitForSections) {
            section.emplace();
        } else {
            section.emplace(std::try_to_lock);
        }
        // Unowned, the draw changes wait for the next paint, which isStormSectionBusy() asks for.
        _imp->stormSectionBusy = !section->owns();
        if (section->owns()) {
            section->collectWith(_imp->engine->GetHgi());
            _imp->serviceDrawFilter(false);
        }
    } else {
        _imp->stormSectionBusy = false;
        _imp->serviceDrawFilter(false);
    }
    const UsdStageRefPtr stage = _imp->currentStage();
    if (!_imp->getRendererErrorCopy().empty() || !stage) {
        progressive.setRenderer(std::string());
        _imp->refineRenderer.clear();
        _imp->setRefineErrorCopy(std::string());
        _imp->uploadedFrame.reset();

        return eRenderStatusDone;
    }
#ifdef NATRON_HAVE_GPU
    _imp->maintainDeviceColor(progressive);
#endif
    const HydraRender::EngineCamera camera = _imp->engineCamera(width, height);
    const GfFrustum& frustum = camera.frustum;
    const bool held = _imp->stageHeld;
    HydraRender::ProgressiveRender::Status status;
    if (!held) {
        // The prim's settings for the renderer first, so that its engine is made under them; the
        // view's own sample cap applies over its samples.
        progressive.setSettings(_imp->sceneSettingsFor(_imp->rendererId));
        if (_imp->refineRenderer != _imp->rendererId) {
            progressive.setRenderer(_imp->rendererId);
            _imp->refineRenderer = _imp->rendererId;
        }
        HydraRender::ProgressiveRender::View view;
        view.frustum = frustum;
        view.camera = camera.camera;
        view.fit = camera.fit;
        view.pixelAspect = camera.pixelAspect;
        view.width = width;
        view.height = height;
        view.time = UsdTimeCode(_imp->timeCode());
        view.showRender = _imp->showRender;
        view.showProxy = _imp->showProxy;
        view.showGuides = _imp->showGuidePurpose;
        _imp->sceneLit = _imp->usesSceneLights();
        view.headlight = !_imp->sceneLit;
        progressive.setMaxSamples(_imp->maxSamples);
        progressive.setView(view);

        status = progressive.getStatus();
        _imp->setRefineErrorCopy(status.error);
        if (!status.error.empty()) {
            return eRenderStatusDone;
        }
    }
    const std::shared_ptr<const HydraRender::ProgressiveRender::Frame> frame = held ? std::shared_ptr<const HydraRender::ProgressiveRender::Frame>() : progressive.getFrame();
    if (frame && (frame->width > 0) && (frame->height > 0)) {
        const GLsizei frameWidth = frame->width;
        const GLsizei frameHeight = frame->height;
        if (!_imp->refineTexture) {
            glGenTextures(1, &_imp->refineTexture);
            glGenTextures(1, &_imp->refineDepthTexture);
        }
        if (frame != _imp->uploadedFrame) {
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            glActiveTexture(GL_TEXTURE0);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            const GfHalf* hostPixels = frame->rgba.empty() ? nullptr : frame->rgba.data();
            const bool resized = (frameWidth != _imp->refineWidth) || (frameHeight != _imp->refineHeight);
            glBindTexture(GL_TEXTURE_2D, _imp->refineTexture);
            if (resized) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, frameWidth, frameHeight, 0, GL_RGBA, GL_HALF_FLOAT, hostPixels);
            } else if (hostPixels) {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, frameWidth, frameHeight, GL_RGBA, GL_HALF_FLOAT, hostPixels);
            }
            _imp->framePath = "upload";
#ifdef NATRON_HAVE_GPU
            if (frame->deviceColor) {
                std::string error;
                const bool off = _imp->deviceColorOff();
                const bool drawn = !off && _imp->drawDeviceColor(*frame, &error);
                if (drawn) {
                    _imp->deviceColorFailures = 0;
                    _imp->deviceColorError.clear();
                } else {
                    if (!off) {
                        _imp->deviceColorFailed(progressive, error);
                    }
                    std::vector<GfHalf> host;
                    if (progressive.hostColor(*frame, &host, &error)) {
                        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                        glActiveTexture(GL_TEXTURE0);
                        glBindTexture(GL_TEXTURE_2D, _imp->refineTexture);
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, frameWidth, frameHeight, GL_RGBA, GL_HALF_FLOAT, host.data());
                    } else {
                        qDebug() << "SceneViewport: the GPU frame could not be read back:" << error.c_str();
                    }
                    _imp->framePath = "upload";
                }
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glViewport(0, 0, width, height);
            }
#endif
            // Kept on the GPU for the paints that draw the grid over the frame again before the next one.
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, _imp->refineDepthTexture);
            if (resized) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, frameWidth, frameHeight, 0, GL_RED, GL_FLOAT, frame->depth.data());
                _imp->refineWidth = frameWidth;
                _imp->refineHeight = frameHeight;
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, frameWidth, frameHeight, GL_RED, GL_FLOAT, frame->depth.data());
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            _imp->uploadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            _imp->uploadPixels = frameWidth * frameHeight;
            _imp->uploadedFrame = frame;
        }
        // A frame of another size, while the one of this size renders, is stretched to the view.
        const bool stretched = (frameWidth != width) || (frameHeight != height);
        _imp->drawGrade(fbo, width, height, _imp->refineTexture, stretched ? 0 : _imp->refineDepthTexture, stretched, _imp->displayProcessor, _imp->gradeGain(), _imp->displayTransform.gamma);
        _imp->drawnSamples = frame->samples;
    } else {
        _imp->drawnSamples = -1;
    }

    _imp->noteDrawnView(frustum, width, height);
    _imp->feedBoxes();
    SceneGizmo::Frame handleFrame;
    bool handleSelection = false;
    const bool handlesShown = _imp->drawsOverlays() && _imp->computeHandleFrame(&handleFrame, &handleSelection);
    _imp->drawOverlayPass(fbo, frustum, width, height, held, handlesShown ? &handleFrame : nullptr, handleSelection, bool(_imp->lookThroughCamera()), true, false);
    if (held) {
        return eRenderStatusDone;
    }

    const bool finished = status.converged && frame && frame->converged && (frame->restart == status.restarts);

    return finished ? eRenderStatusDone : eRenderStatusWaiting;
} // renderProgressive

std::string
SceneViewportRenderer::pick(int x,
                            int y,
                            int width,
                            int height,
                            bool* busy)
{
    if ((width <= 0) || (height <= 0) || !AppManager::instance()->isOpenGLLoaded()) {
        return std::string();
    }
    if (_imp->rendererId != kRenderDelegateStormId) {
        // From the AOVs of the last pass, of the size of the view when it rendered; empty while a
        // pass holds them.
        const std::shared_ptr<const HydraRender::ProgressiveRender::Frame> frame = _imp->progressive->getFrame();
        // What is under the pixel and its window depth; a prim without one is behind everything.
        std::string path;
        double nearest = std::numeric_limits<double>::infinity();
        if (frame && (frame->width > 0) && (frame->height > 0)) {
            const int fx = (int)((x + 0.5) * frame->width / width);
            const int fy = frame->height - 1 - (int)((y + 0.5) * frame->height / height);
            path = _imp->progressive->pick(*frame, fx, fy);
            const std::size_t pixel = (std::size_t)fy * (std::size_t)frame->width + (std::size_t)fx;
            if (!path.empty() && (pixel < frame->depth.size())) {
                nearest = frame->depth[pixel];
            }
        }
        std::unique_lock<std::shared_mutex> lock;
        if (!_imp->tryLockExclusive(&lock)) {
            setBusy(busy);

            return std::string();
        }
        const GfFrustum frustum = _imp->computeFrustum(width, height);
        const GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();
        const GfMatrix4d projection = frustum.ComputeProjectionMatrix();
        GfVec3d volumeEnter, volumeExit;
        const std::string volumePath = _imp->pickVolume(frustum, width, height, x, y, &volumeEnter, &volumeExit);
        if (!volumePath.empty()) {
            const GfMatrix4d viewProjection = viewMatrix * projection;
            const auto windowDepth = [&viewProjection](const GfVec3d& point) { return (viewProjection.Transform(point)[2] + 1.) * 0.5; };
            // A prim drawn in front of the volume's box, or inside it, wins.
            if (path.empty() || (nearest > windowDepth(volumeExit))) {
                path = volumePath;
                nearest = windowDepth(volumeEnter);
            }
        }
        // A box wins a tie with a prim, and a guide a tie with either.
        GfVec3d boxPoint;
        const SdfPath boxPath = _imp->pickBox(frustum, width, height, x, y, &boxPoint);
        if (!boxPath.IsEmpty()) {
            const double boxDepth = ((viewMatrix * projection).Transform(boxPoint)[2] + 1.) * 0.5;
            if (path.empty() || (boxDepth <= nearest)) {
                path = boxPath.GetString();
                nearest = boxDepth;
            }
        }
        if (_imp->showGuides) {
            const SceneGizmo::View view(viewMatrix, projection, width, height);
            const double maxDepth = path.empty() ? std::numeric_limits<double>::infinity() : 2. * nearest - 1.;
            GfVec3d guidePoint;
            const int guide = SceneGuides::hitTest(view, _imp->currentGuides(), GfVec2d(x + 0.5, y + 0.5), _imp->lookThrough, &guidePoint, maxDepth);
            if (guide >= 0) {
                path = _imp->guides[guide].path;
            }
        }

        return path;
    }
    std::unique_lock<std::shared_mutex> lock;
    if (!_imp->tryLockExclusive(&lock)) {
        setBusy(busy);

        return std::string();
    }
    StormGLStateGuard guard;
    // The main thread waits for a pick: it never waits for another thread's Storm work.
    StormGLSection section(std::try_to_lock);
    _imp->stormSectionBusy = !section.owns();
    if (!section.owns()) {
        setBusy(busy);

        return std::string();
    }
    if (!_imp->ensureEngine()) {
        if (_imp->engineDeferred) {
            setBusy(busy);
        }

        return std::string();
    }
    section.collectWith(_imp->engine->GetHgi());
    const UsdStageRefPtr stage = _imp->currentStage();
    const GfFrustum frustum = _imp->computeFrustum(width, height);
    // The pixel's centre in normalized device coordinates, y up, and a one-pixel window.
    const GfVec2d centre(2. * (x + 0.5) / width - 1., 1. - 2. * (y + 0.5) / height);
    const GfFrustum pickFrustum = frustum.ComputeNarrowedFrustum(centre, GfVec2d(1. / width, 1. / height));

    UsdImagingGLEngine::PickParams pickParams;
    pickParams.resolveMode = HdxPickTokens->resolveNearestToCenter;
    UsdImagingGLEngine::IntersectionResultVector results;
    const bool hitPrim = _imp->engine->TestIntersection(pickParams, pickFrustum.ComputeViewMatrix(), pickFrustum.ComputeProjectionMatrix(),
                                                        stage->GetPseudoRoot(), _imp->renderParams(), &results)
        && !results.empty();

    // The nearer wins: depth is -z in the camera's space, for either projection. A guide wins a
    // tie, then a box.
    const GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();
    const GfMatrix4d projection = frustum.ComputeProjectionMatrix();
    std::string path;
    double nearest = 0.;
    GfVec3d nearestPoint;
    if (hitPrim) {
        path = results.front().hitPrimPath.GetString();
        nearestPoint = results.front().hitPoint;
        nearest = viewMatrix.Transform(nearestPoint)[2];
    }
    GfVec3d volumeEnter, volumeExit;
    const std::string volumePath = _imp->pickVolume(frustum, width, height, x, y, &volumeEnter, &volumeExit);
    // A prim drawn in front of the volume's box, or inside it, wins.
    if (!volumePath.empty() && (path.empty() || (nearest < viewMatrix.Transform(volumeExit)[2]))) {
        path = volumePath;
        nearestPoint = volumeEnter;
        nearest = viewMatrix.Transform(volumeEnter)[2];
    }
    GfVec3d boxPoint;
    const SdfPath boxPath = _imp->pickBox(frustum, width, height, x, y, &boxPoint);
    if (!boxPath.IsEmpty()) {
        const double z = viewMatrix.Transform(boxPoint)[2];
        if (path.empty() || (z >= nearest)) {
            path = boxPath.GetString();
            nearest = z;
            nearestPoint = boxPoint;
        }
    }
    std::string budgetBoxPath;
    GfVec3d budgetBoxPoint;
    if (_imp->pickBudgetBox(frustum, width, height, x, y, &budgetBoxPath, &budgetBoxPoint)) {
        const double z = viewMatrix.Transform(budgetBoxPoint)[2];
        if (path.empty() || (z >= nearest)) {
            path = budgetBoxPath;
            nearest = z;
            nearestPoint = budgetBoxPoint;
        }
    }
    if (_imp->showGuides) {
        const SceneGizmo::View view(viewMatrix, projection, width, height);
        const double maxDepth = path.empty() ? std::numeric_limits<double>::infinity() : view.viewProjection.Transform(nearestPoint)[2];
        GfVec3d guidePoint;
        const int guide = SceneGuides::hitTest(view, _imp->currentGuides(), GfVec2d(x + 0.5, y + 0.5), _imp->lookThrough, &guidePoint, maxDepth);
        if (guide >= 0) {
            path = _imp->guides[guide].path;
        }
    }

    return path;
}

std::vector<std::string>
SceneViewportRenderer::pickRect(int x0,
                                int y0,
                                int x1,
                                int y1,
                                int width,
                                int height,
                                bool* busy)
{
    std::vector<std::string> paths;
    if ((width <= 0) || (height <= 0) || !AppManager::instance()->isOpenGLLoaded()) {
        return paths;
    }
    const int left = std::max(0, std::min(x0, x1));
    const int right = std::min(width - 1, std::max(x0, x1));
    const int top = std::max(0, std::min(y0, y1));
    const int bottom = std::min(height - 1, std::max(y0, y1));
    if ((left > right) || (top > bottom)) {
        return paths;
    }
    std::unique_lock<std::shared_mutex> lock;
    if (!_imp->tryLockExclusive(&lock)) {
        setBusy(busy);

        return paths;
    }
    StormGLStateGuard guard;
    // The main thread waits for a pick: it never waits for another thread's Storm work.
    StormGLSection section(std::try_to_lock);
    _imp->stormSectionBusy = !section.owns();
    if (!section.owns()) {
        setBusy(busy);

        return paths;
    }
    if (!_imp->ensureEngine()) {
        if (_imp->engineDeferred) {
            setBusy(busy);
        }

        return paths;
    }
    section.collectWith(_imp->engine->GetHgi());
    const UsdStageRefPtr stage = _imp->currentStage();
    const GfFrustum frustum = _imp->computeFrustum(width, height);
    // The rectangle's centre in normalized device coordinates, y up, and its size as a fraction
    // of the view, whole pixels included.
    const GfVec2d centre((left + right + 1.) / width - 1., 1. - (top + bottom + 1.) / height);
    const GfVec2d size(double(right - left + 1) / width, double(bottom - top + 1) / height);
    const GfFrustum pickFrustum = frustum.ComputeNarrowedFrustum(centre, size);

    UsdImagingGLEngine::PickParams pickParams;
    pickParams.resolveMode = HdxPickTokens->resolveUnique;
    UsdImagingGLEngine::IntersectionResultVector results;
    if (!_imp->engine->TestIntersection(pickParams, pickFrustum.ComputeViewMatrix(), pickFrustum.ComputeProjectionMatrix(),
                                        stage->GetPseudoRoot(), _imp->renderParams(), &results)) {
        results.clear();
    }
    for (const UsdImagingGLEngine::IntersectionResult& result : results) {
        const std::string path = result.hitPrimPath.GetString();
        if (!path.empty() && (std::find(paths.begin(), paths.end(), path) == paths.end())) {
            paths.push_back(path);
        }
    }
    {
        const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), width, height);
        const std::vector<SceneGuides::Guide>& guides = _imp->currentGuides();
        for (int index : SceneGuides::guidesInRect(view, guides, GfVec2d(left, top), GfVec2d(right + 1., bottom + 1.), _imp->lookThrough)) {
            // Volumes are picked by their boxes whether guides show or not.
            if (!_imp->showGuides && (guides[index].kind != SceneGuides::eGuideKindVolume)) {
                continue;
            }
            if (std::find(paths.begin(), paths.end(), guides[index].path) == paths.end()) {
                paths.push_back(guides[index].path);
            }
        }
    }
    // Hits come in hash order; sorted, a marquee's selection does not depend on it.
    std::sort(paths.begin(), paths.end());

    return paths;
}

std::shared_ptr<void>
SceneViewportRenderer::releaseGLKeepingEngine()
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
    std::shared_ptr<void> kept;
    std::vector<Implementation::EnginePtr>* engines = new std::vector<Implementation::EnginePtr>(std::move(_imp->retiredEngines));

    _imp->retiredEngines.clear();
    _imp->retiredCount = 0;
    _imp->engineWaiter.setWaiting(false);
    if (_imp->engine) {
        engines->push_back(std::move(_imp->engine));
    }
    if (engines->empty()) {
        delete engines;
    } else {
        kept = std::shared_ptr<void>(engines, [](void* held) {
            // The lifecycle section first: see EngineLifecycle.h.
            const EngineLifecycle::Section lifecycle;
            const StormGLSection section;

            delete static_cast<std::vector<Implementation::EnginePtr>*>(held);
        });
    }
    _imp->releaseHeldGL(true);

    return kept;
}

struct SceneViewportRenderer::RetiredEngines::Implementation {
    std::vector<SceneViewportRenderer::Implementation::EnginePtr> engines;
    // The renderer they came from, whose stage they listen to: its viewer lock keeps out the edits
    // whose change notices would reach them while they go.
    SceneViewportRenderer::Implementation* owner = nullptr;
};

SceneViewportRenderer::RetiredEngines::RetiredEngines()
    : _imp(new Implementation)
{
}

SceneViewportRenderer::RetiredEngines::~RetiredEngines()
{
    if (_imp->engines.empty()) {
        return;
    }
    qDebug() << "SceneViewportRenderer: leaking" << _imp->engines.size() << "Storm engine(s) never destroyed in their share group";
    for (SceneViewportRenderer::Implementation::EnginePtr& engine : _imp->engines) {
        (void)engine.release();
    }
}

std::size_t
SceneViewportRenderer::RetiredEngines::count() const
{
    return _imp->engines.size();
}

bool
SceneViewportRenderer::RetiredEngines::tryDestroy(EngineLifecycle::TryWaiter* waiter)
{
    if (_imp->engines.empty()) {
        return true;
    }
    // Not tryLockExclusive(): its readers would tell a view that may be gone when they let go.
    const std::unique_lock<std::shared_mutex> lock(_imp->owner->stageMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    const StormGLSection section(std::try_to_lock);

    return section.owns() && EngineLifecycle::tryRun([this]() { _imp->engines.clear(); }, waiter);
}

void
SceneViewportRenderer::RetiredEngines::destroy()
{
    if (_imp->engines.empty()) {
        return;
    }
    const std::unique_lock<std::shared_mutex> lock = _imp->owner->lockExclusive();
    // The lifecycle section first: see EngineLifecycle.h.
    const EngineLifecycle::Section lifecycle;
    const StormGLSection section;

    _imp->engines.clear();
}

std::unique_ptr<SceneViewportRenderer::RetiredEngines>
SceneViewportRenderer::releaseGLRetiringEngines()
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();
    std::unique_ptr<RetiredEngines> retired;

    if (_imp->engine) {
        _imp->retiredEngines.push_back(std::move(_imp->engine));
    }
    if (!_imp->retiredEngines.empty()) {
        const StormGLSection section(std::try_to_lock);
        if (!section.owns() || !_imp->destroyRetiredEngines(false)) {
            retired.reset(new RetiredEngines);
            retired->_imp->engines = std::move(_imp->retiredEngines);
            retired->_imp->owner = _imp.get();
        }
    }
    _imp->retiredEngines.clear();
    _imp->retiredCount = 0;
    _imp->engineWaiter.setWaiting(false);
    // No engine is left, so this waits for no other thread's section.
    _imp->releaseHeldGL(true);

    return retired;
}

std::vector<GeoViewerLayer::ComponentHit>
SceneViewportRenderer::pickComponents(GeoComponentEnum type,
                                      int x0,
                                      int y0,
                                      int x1,
                                      int y1,
                                      int width,
                                      int height,
                                      bool nearest,
                                      bool* busy)
{
    std::vector<GeoViewerLayer::ComponentHit> hits;
    if ((type == eGeoComponentObjects) || (width <= 0) || (height <= 0) || !AppManager::instance()->isOpenGLLoaded()
        || (_imp->rendererId != kRenderDelegateStormId)) {
        return hits;
    }
    const int left = std::max(0, std::min(x0, x1));
    const int right = std::min(width - 1, std::max(x0, x1));
    const int top = std::max(0, std::min(y0, y1));
    const int bottom = std::min(height - 1, std::max(y0, y1));
    if ((left > right) || (top > bottom)) {
        return hits;
    }
    std::unique_lock<std::shared_mutex> lock;
    if (!_imp->tryLockExclusive(&lock)) {
        setBusy(busy);

        return hits;
    }
    StormGLStateGuard guard;
    // The main thread waits for a pick: it never waits for another thread's Storm work.
    StormGLSection section(std::try_to_lock);
    _imp->stormSectionBusy = !section.owns();
    if (!section.owns()) {
        setBusy(busy);

        return hits;
    }
    if (!_imp->ensureEngine()) {
        if (_imp->engineDeferred) {
            setBusy(busy);
        }

        return hits;
    }
    section.collectWith(_imp->engine->GetHgi());
    const UsdStageRefPtr stage = _imp->currentStage();
    const GfFrustum frustum = _imp->computeFrustum(width, height);
    const GfVec2d centre((left + right + 1.) / width - 1., 1. - (top + bottom + 1.) / height);
    const GfVec2d size(double(right - left + 1) / width, double(bottom - top + 1) / height);
    const GfFrustum pickFrustum = frustum.ComputeNarrowedFrustum(centre, size);
    const GfMatrix4d viewMatrix = pickFrustum.ComputeViewMatrix();
    const GfMatrix4d projection = pickFrustum.ComputeProjectionMatrix();
    const UsdImagingGLRenderParams params = _imp->renderParams();
    const TfToken& resolveMode = nearest ? HdxPickTokens->resolveNearestToCenter : HdxPickTokens->resolveUnique;

    const TfToken& target = (type == eGeoComponentPoints) ? HdxPickTokens->pickPoints
        : (type == eGeoComponentEdges)                    ? HdxPickTokens->pickEdges
                                                          : HdxPickTokens->pickFaces;
    // The pick buffer spans only the region. At its default size a marquee's region is squeezed
    // into fewer texels than it has pixels, and components thinner than a texel drop out.
    GfVec2i resolution = HdxPickTaskContextParams().resolution;
    if (!nearest) {
        resolution = GfVec2i(std::max(resolution[0], right - left + 1), std::max(resolution[1], bottom - top + 1));
    }
    HdxPickHitVector picked;
    if (!_imp->engine->testComponentIntersection(target, resolveMode, resolution, viewMatrix, projection, stage->GetPseudoRoot(), params, &picked)) {
        picked.clear();
    }
    for (const HdxPickHit& hit : picked) {
        const int index = (type == eGeoComponentPoints) ? hit.pointIndex : (type == eGeoComponentEdges) ? hit.edgeIndex
                                                                                                        : hit.elementIndex;
        if ((index < 0) || hit.objectId.IsEmpty()) {
            continue;
        }
        GeoViewerLayer::ComponentHit component;
        component.primPath = hit.objectId.GetString();
        component.index = index;
        hits.push_back(std::move(component));
    }
    if (type == eGeoComponentPrimitives) {
        // Instanced prims draw no faces of their own to pick; the prim and instance hit carry the
        // instancers that map them to packed primitives.
        UsdImagingGLEngine::PickParams pickParams;
        pickParams.resolveMode = resolveMode;
        UsdImagingGLEngine::IntersectionResultVector results;
        if (!_imp->engine->TestIntersection(pickParams, viewMatrix, projection, stage->GetPseudoRoot(), params, &results)) {
            results.clear();
        }
        for (const UsdImagingGLEngine::IntersectionResult& result : results) {
            GeoViewerLayer::ComponentHit component;
            component.primPath = result.hitPrimPath.GetString();
            for (const std::pair<SdfPath, int>& instancer : result.instancerContext) {
                component.instancers.emplace_back(instancer.first.GetString(), instancer.second);
            }
            hits.push_back(std::move(component));
        }
    }

    return hits;
} // SceneViewportRenderer::pickComponents

void
SceneViewportRenderer::setComponentHighlight(bool active,
                                             std::vector<std::pair<std::string, std::vector<int>>> edges,
                                             std::vector<std::pair<std::string, std::vector<int>>> faces)
{
    std::lock_guard<std::mutex> lock(_imp->engineSelectionMutex);
    if (active || _imp->componentHighlight) {
        ++_imp->highlightPosted;
    }
    _imp->componentHighlight = active;
    _imp->highlightEdges = std::move(edges);
    _imp->highlightFaces = std::move(faces);
    ++_imp->selectionPosted;
    _imp->engineSelectionDirty = true;
}

void
SceneViewportRenderer::setDisplayHighlight(std::vector<std::pair<std::string, std::vector<GeoIndex>>> points,
                                           std::vector<std::pair<std::string, std::vector<GeoIndex>>> faces)
{
    std::lock_guard<std::mutex> lock(_imp->engineSelectionMutex);
    const bool shown = !points.empty() || !faces.empty();
    if (shown || _imp->hasDisplayHighlight) {
        ++_imp->highlightPosted;
    }
    _imp->displayPoints = std::move(points);
    _imp->displayFaces = std::move(faces);
    _imp->hasDisplayHighlight = shown;
    ++_imp->displayPosted;
    ++_imp->selectionPosted;
    _imp->engineSelectionDirty = true;
}

void
SceneViewportRenderer::setHoverHighlight(const SceneHoverShape& shape,
                                         const std::string& primPath)
{
    std::lock_guard<std::mutex> lock(_imp->hoverMutex);
    _imp->hoverShape = shape;
    _imp->hoverPrim = primPath;
    _imp->hoverBound = Implementation::HoverBound();
    ++_imp->hoverPosted;
    _imp->hasHover = !shape.empty() || !primPath.empty();
}

bool
SceneViewportRenderer::hasHoverHighlight() const
{
    return _imp->hasHover;
}

void
SceneViewportRenderer::releaseLostDevice()
{
#ifdef NATRON_HAVE_GPU
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    if (_imp->deviceUpload) {
        _imp->deviceUpload->releaseIfLost();
    }
#endif
}

void
SceneViewportRenderer::releaseDeviceUpload()
{
#ifdef NATRON_HAVE_GPU
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    _imp->releaseDeviceColor();
#endif
}

void
SceneViewportRenderer::releaseGL()
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    _imp->releaseHeldGL(true);
}

void
SceneViewportRenderer::releaseEngineGL(bool contextGoes)
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    _imp->releaseEngineHeldGL(contextGoes);
}

bool
SceneViewportRenderer::tryReleaseGL()
{
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        return false;
    }
    const StormGLSection section(std::try_to_lock);
    if (!section.owns()) {
        return false;
    }
    _imp->releaseHeldGL(false);

    return true;
}

void
SceneViewportRenderer::setRendererId(const std::string& id)
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    _imp->chooseRenderer(id);
}

bool
SceneViewportRenderer::trySetRendererId(const std::string& id)
{
    std::unique_lock<std::shared_mutex> lock;

    if (!_imp->tryLockExclusive(&lock)) {
        return false;
    }
    _imp->chooseRenderer(id);

    return true;
}

bool
SceneViewportRenderer::followSceneRenderer(bool* busy)
{
    std::unique_lock<std::shared_mutex> lock;
    const bool locked = _imp->tryLockExclusive(&lock);

    if (busy) {
        *busy = !locked;
    }
    if (!locked) {
        return false;
    }
    const std::string before = _imp->rendererId;

    _imp->switchRenderer(_imp->effectiveRenderer());
    _imp->rendererSwitchPending = false;

    return _imp->rendererId != before;
}

bool
SceneViewportRenderer::hasPendingRendererSwitch() const
{
    return _imp->rendererSwitchPending;
}

std::string
SceneViewportRenderer::getRendererId() const
{
    std::lock_guard<std::mutex> lock(_imp->rendererIdMutex);

    return _imp->rendererChoice;
}

std::string
SceneViewportRenderer::getActiveRendererId() const
{
    std::lock_guard<std::mutex> lock(_imp->rendererIdMutex);

    return _imp->rendererId;
}

std::string
SceneViewportRenderer::takeRenderError()
{
    std::lock_guard<std::mutex> lock(_imp->rendererErrorMutex);
    std::string error;

    error.swap(_imp->renderError);

    return error;
}

std::string
SceneViewportRenderer::getCameraWarning() const
{
    std::lock_guard<std::mutex> lock(_imp->rendererErrorMutex);

    return _imp->cameraWarning;
}

std::string
SceneViewportRenderer::getRendererError() const
{
    std::lock_guard<std::mutex> lock(_imp->rendererErrorMutex);

    return _imp->rendererError.empty() ? _imp->refineError : _imp->rendererError;
}

std::string
SceneViewportRenderer::getEngineRendererId() const
{
    const std::unique_lock<std::shared_mutex> lock = _imp->lockExclusive();

    return _imp->engine ? _imp->engine->GetCurrentRendererId().GetString() : std::string();
}

void
SceneViewportRenderer::getBackgroundColor(float rgb[3]) const
{
    for (int c = 0; c < 3; ++c) {
        rgb[c] = _imp->backgroundShown[c];
    }
}

void
SceneViewportRenderer::setMaxSamples(int samples)
{
    _imp->maxSamples = std::max(0, samples);
    _imp->progressive->setMaxSamples(_imp->maxSamples);
}

int
SceneViewportRenderer::getMaxSamples() const
{
    return _imp->progressive->getMaxSamples();
}

void
SceneViewportRenderer::setRenderEverything(bool on)
{
    if (_imp->renderEverything.exchange(on) == on) {
        return;
    }
    if (on) {
        requestStageLoad(std::vector<std::string>(1, "/"), true);
    }
    _imp->progressive->setRenderEverything(on);
}

void
SceneViewportRenderer::setRefinementPaused(bool paused)
{
    if (paused) {
        _imp->progressive->stop();
    } else {
        _imp->progressive->resume();
    }
}

SceneViewportRenderer::RefineStatus
SceneViewportRenderer::getRefineStatus() const
{
    const HydraRender::ProgressiveRender::Status status = _imp->progressive->getStatus();
    RefineStatus result;

    result.active = status.active && (getActiveRendererId() != kRenderDelegateStormId);
    result.stopped = status.stopped;
    result.converged = status.converged;
    result.samples = status.samples;
    result.maxSamples = status.maxSamples;
    result.restarts = status.restarts;
    result.frames = status.frames;
    result.drawnSamples = _imp->drawnSamples;
    result.headlightAsked = status.headlightAsked;
    result.headlight = status.headlight;
    result.warning = result.active ? QString::fromStdString(status.warning) : QString();

    return result;
}

void
SceneViewportRenderer::setRefineListener(const std::function<void()>& listener)
{
    std::lock_guard<std::mutex> lock(_imp->refineListenerMutex);

    _imp->refineListener = listener;
}

void
SceneViewportRenderer::releaseRefinement()
{
    _imp->progressive->setRenderer(std::string());
    _imp->setRefineErrorCopy(std::string());
    _imp->refineReleased = true;
}

std::string
SceneViewportRenderer::getLastFramePath() const
{
    return _imp->framePath;
}

bool
SceneViewportRenderer::isHandoffUnsupported() const
{
#ifdef NATRON_HAVE_GPU
    return _imp->deviceColorUnsupported;
#else
    return true;
#endif
}

std::string
SceneViewportRenderer::getHandoffBest() const
{
#ifdef NATRON_HAVE_GPU
    return _imp->deviceBestPath;
#else
    return std::string();
#endif
}

std::string
SceneViewportRenderer::getHandoffError() const
{
#ifdef NATRON_HAVE_GPU
    return _imp->deviceColorError;
#else
    return "Natron was built without the Vulkan backend";
#endif
}

void
SceneViewportRenderer::setStageEditor(const std::shared_ptr<SceneStageEditor>& editor)
{
    std::lock_guard<std::mutex> lock(_imp->stageEditorMutex);
    _imp->stageEditor = editor;
}

bool
SceneViewportRenderer::getDrawnView(double viewProjection[16],
                                    int* width,
                                    int* height) const
{
    std::lock_guard<std::mutex> lock(_imp->drawnViewMutex);
    if (!_imp->hasDrawnView) {
        return false;
    }
    const double* m = _imp->drawnViewProjection.GetArray();
    std::copy(m, m + 16, viewProjection);
    if (width) {
        *width = _imp->drawnViewWidth;
    }
    if (height) {
        *height = _imp->drawnViewHeight;
    }

    return true;
}

double
SceneViewportRenderer::getLastUploadMs() const
{
    return _imp->uploadMs;
}

int
SceneViewportRenderer::getLastUploadPixels() const
{
    return _imp->uploadPixels;
}

// ---------------------------------------------------------------------------

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The application's bindings, or null in a process without the GUI application manager.
GuiApplicationManager*
guiManager()
{
    return dynamic_cast<GuiApplicationManager*>(AppManager::instance());
}

// The 3D viewer's default key binding of actionID, for a process without the application.
const Viewer3DKeyBinding*
defaultKeyBinding(const char* actionID)
{
    for (const Viewer3DKeyBinding& binding : getViewer3DDefaultKeyBindings()) {
        if (std::string(binding.actionID) == actionID) {
            return &binding;
        }
    }

    return nullptr;
}

bool
matchesKeyBinding(const char* actionID,
                  Qt::KeyboardModifiers modifiers,
                  int key)
{
    if (GuiApplicationManager* manager = guiManager()) {
        return manager->matchesKeybind(kShortcutGroupViewer3D, actionID, modifiers, key);
    }
    const Qt::KeyboardModifiers relevant = Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier;
    const Viewer3DKeyBinding* binding = defaultKeyBinding(actionID);
    if (!binding) {
        return false;
    }

    return ((binding->key == key) && ((modifiers & relevant) == binding->modifiers)) || (binding->altKey && (binding->altKey == key) && ((modifiers & relevant) == binding->altModifiers));
}

// The handle size keys ignore Shift, as the Viewer's zoom keys do: '+' takes it on most layouts.
bool
matchesHandleSizeKey(const char* actionID,
                     Qt::KeyboardModifiers modifiers,
                     int key)
{
    return matchesKeyBinding(actionID, modifiers, key) || matchesKeyBinding(actionID, modifiers & ~Qt::ShiftModifier, key);
}

// While a drag is under way or the key is held, the snap hold key ignores Ctrl and Shift, which
// the drag may be holding as the key goes down or up; otherwise Ctrl+V and the like stay free.
bool
matchesSnapHoldKey(Qt::KeyboardModifiers modifiers,
                   int key,
                   bool lenient)
{
    return matchesKeyBinding(kShortcutIDActionViewer3DSnapHold, modifiers, key)
        || (lenient && matchesKeyBinding(kShortcutIDActionViewer3DSnapHold, modifiers & ~(Qt::ControlModifier | Qt::ShiftModifier), key));
}

// The transform widget's tools, their key actions, script names and menu labels.
struct TransformToolEntry {
    SceneTransform::ToolEnum tool;
    const char* actionID;
    const char* name;
    const char* label;
};

const TransformToolEntry kTransformTools[] = {
    { SceneTransform::eToolSelect, kShortcutIDActionViewer3DSelectTool, "select", kShortcutDescActionViewer3DSelectTool },
    { SceneTransform::eToolTranslate, kShortcutIDActionViewer3DTranslateTool, "translate", kShortcutDescActionViewer3DTranslateTool },
    { SceneTransform::eToolRotate, kShortcutIDActionViewer3DRotateTool, "rotate", kShortcutDescActionViewer3DRotateTool },
    { SceneTransform::eToolScale, kShortcutIDActionViewer3DScaleTool, "scale", kShortcutDescActionViewer3DScaleTool },
    { SceneTransform::eToolTransform, kShortcutIDActionViewer3DTransformTool, "transform", kShortcutDescActionViewer3DTransformTool },
    { SceneTransform::eToolNodeHandle, kShortcutIDActionViewer3DNodeHandleTool, "nodeHandle", kShortcutDescActionViewer3DNodeHandleTool },
};

// The tool a key selects, -1 for none.
int
transformToolForKey(Qt::KeyboardModifiers modifiers,
                    int key)
{
    for (const TransformToolEntry& entry : kTransformTools) {
        if (matchesKeyBinding(entry.actionID, modifiers, key)) {
            return entry.tool;
        }
    }

    return -1;
}

// The script name of a tool, as the natronSceneTransformTool property reports it.
const char*
transformToolName(int tool)
{
    for (const TransformToolEntry& entry : kTransformTools) {
        if (entry.tool == tool) {
            return entry.name;
        }
    }

    return "";
}

// Whether a key is one of the transform widget's.
bool
isTransformKey(Qt::KeyboardModifiers modifiers,
               int key)
{
    return (transformToolForKey(modifiers, key) >= 0) || matchesKeyBinding(kShortcutIDActionViewer3DCycleTool, modifiers, key)
        || matchesKeyBinding(kShortcutIDActionViewer3DToggleSpace, modifiers, key) || matchesKeyBinding(kShortcutIDActionViewer3DTogglePivot, modifiers, key)
        || matchesKeyBinding(kShortcutIDActionViewer3DTogglePivotMode, modifiers, key) || matchesHandleSizeKey(kShortcutIDActionViewer3DHandleBigger, modifiers, key)
        || matchesHandleSizeKey(kShortcutIDActionViewer3DHandleSmaller, modifiers, key) || matchesKeyBinding(kShortcutIDActionViewer3DTogglePersistent, modifiers, key)
        || matchesKeyBinding(kShortcutIDActionViewer3DToggleDetach, modifiers, key) || matchesKeyBinding(kShortcutIDActionViewer3DKeyTransform, modifiers, key);
}

// The script names of the transform widget's spaces and pivots, as its properties report them.
const char*
transformSpaceName(int space)
{
    switch (space) {
    case SceneTransform::eSpaceLocal:
        return "local";
    case SceneTransform::eSpaceParent:
        return "parent";
    default:
        return "world";
    }
}

const char*
transformPivotName(int pivot)
{
    switch (pivot) {
    case SceneTransform::ePivotCurrentPrim:
        return "currentPrim";
    case SceneTransform::ePivotEdited:
        return "edited";
    default:
        return "selectionCentre";
    }
}

// The factor each Bigger or Smaller Transform Handle press scales the handles by, and the
// smallest scale, the Viewer 3D Handle Size preference's minimum.
const double kHandleScaleStep = 1.25;
const double kMinHandleScale = 0.1;

// The transform widget's spaces and pivots, with their script names and menu labels.
struct TransformChoiceEntry {
    int value;
    const char* name;
    const char* label;
};

const TransformChoiceEntry kTransformSpaces[] = {
    { SceneTransform::eSpaceWorld, "world", QT_TRANSLATE_NOOP("SceneViewport", "World Space") },
    { SceneTransform::eSpaceLocal, "local", QT_TRANSLATE_NOOP("SceneViewport", "Local Space") },
    { SceneTransform::eSpaceParent, "parent", QT_TRANSLATE_NOOP("SceneViewport", "Parent Space") },
};

const TransformChoiceEntry kTransformPivots[] = {
    { SceneTransform::ePivotSelectionCentre, "selectionCentre", QT_TRANSLATE_NOOP("SceneViewport", "Selection Centre Pivot") },
    { SceneTransform::ePivotCurrentPrim, "currentPrim", QT_TRANSLATE_NOOP("SceneViewport", "Current Prim Pivot") },
    { SceneTransform::ePivotEdited, "edited", QT_TRANSLATE_NOOP("SceneViewport", "Edited Pivot") },
};

// The handle options that are on or off, with their key actions and script names.
enum TransformOptionEnum {
    eTransformOptionPivotMode = 0,
    eTransformOptionPersistent,
    eTransformOptionDetached
};

struct TransformOptionEntry {
    TransformOptionEnum option;
    const char* actionID;
    const char* name;
    const char* label;
};

const TransformOptionEntry kTransformOptions[] = {
    { eTransformOptionPivotMode, kShortcutIDActionViewer3DTogglePivotMode, "pivotMode", kShortcutDescActionViewer3DTogglePivotMode },
    { eTransformOptionPersistent, kShortcutIDActionViewer3DTogglePersistent, "persistent", kShortcutDescActionViewer3DTogglePersistent },
    { eTransformOptionDetached, kShortcutIDActionViewer3DToggleDetach, "detached", kShortcutDescActionViewer3DToggleDetach },
};

bool
getTransformOption(const SceneViewportRenderer& renderer,
                   TransformOptionEnum option)
{
    switch (option) {
    case eTransformOptionPivotMode:
        return renderer.isTransformPivotMode();
    case eTransformOptionPersistent:
        return renderer.isTransformPersistent();
    case eTransformOptionDetached:
        return renderer.isTransformDetached();
    }

    return false;
}

void
setTransformOption(SceneViewport* view,
                   TransformOptionEnum option,
                   bool on)
{
    switch (option) {
    case eTransformOptionPivotMode:
        view->setTransformPivotMode(on);
        break;
    case eTransformOptionPersistent:
        view->setTransformPersistent(on);
        break;
    case eTransformOptionDetached:
        view->setTransformDetached(on);
        break;
    }
}

// The pickwalk step a key is bound to, -1 for none.
int
pickwalkForKey(Qt::KeyboardModifiers modifiers,
               int key)
{
    static const struct {
        const char* actionID;
        int direction;
    } kPickwalkKeys[] = {
        { kShortcutIDActionViewer3DPickwalkParent, SceneViewport::ePickwalkParent },
        { kShortcutIDActionViewer3DPickwalkChild, SceneViewport::ePickwalkChild },
        { kShortcutIDActionViewer3DPickwalkPrevSibling, SceneViewport::ePickwalkPrevSibling },
        { kShortcutIDActionViewer3DPickwalkNextSibling, SceneViewport::ePickwalkNextSibling },
    };
    for (const auto& entry : kPickwalkKeys) {
        if (matchesKeyBinding(entry.actionID, modifiers, key)) {
            return entry.direction;
        }
    }

    return -1;
}

QKeySequence
keySequenceOf(const char* actionID)
{
    if (GuiApplicationManager* manager = guiManager()) {
        std::list<QKeySequence> sequences = manager->getKeySequenceForAction(QString::fromUtf8(kShortcutGroupViewer3D), QString::fromUtf8(actionID));

        return sequences.empty() ? QKeySequence() : sequences.front();
    }
    const Viewer3DKeyBinding* binding = defaultKeyBinding(actionID);

    return binding ? QKeySequence(int(binding->modifiers) | int(binding->key)) : QKeySequence();
}

// A shortcut action's description in the context its translations are extracted under.
QString
shortcutText(const char* description)
{
    return QCoreApplication::translate("ActionWithShortcut", description);
}

// The orthographic and perspective views, their key actions and menu labels.
struct ViewModeEntry {
    SceneViewportRenderer::ViewModeEnum mode;
    const char* actionID;
    const char* label;
};

const ViewModeEntry kViewModes[] = {
    { SceneViewportRenderer::eViewModePerspective, kShortcutIDActionViewer3DPerspective, kShortcutDescActionViewer3DPerspective },
    { SceneViewportRenderer::eViewModeFront, kShortcutIDActionViewer3DFront, kShortcutDescActionViewer3DFront },
    { SceneViewportRenderer::eViewModeBack, kShortcutIDActionViewer3DBack, kShortcutDescActionViewer3DBack },
    { SceneViewportRenderer::eViewModeRight, kShortcutIDActionViewer3DRight, kShortcutDescActionViewer3DRight },
    { SceneViewportRenderer::eViewModeLeft, kShortcutIDActionViewer3DLeft, kShortcutDescActionViewer3DLeft },
    { SceneViewportRenderer::eViewModeTop, kShortcutIDActionViewer3DTop, kShortcutDescActionViewer3DTop },
    { SceneViewportRenderer::eViewModeBottom, kShortcutIDActionViewer3DBottom, kShortcutDescActionViewer3DBottom },
};

// The view mode a key press asks for, or -1.
int
viewModeForKey(Qt::KeyboardModifiers modifiers,
               int key)
{
    for (const ViewModeEntry& entry : kViewModes) {
        if (matchesKeyBinding(entry.actionID, modifiers, key)) {
            return (int)entry.mode;
        }
    }

    return -1;
}

// The draw modes, their key actions and menu labels.
struct DrawModeEntry {
    SceneViewportRenderer::DrawModeEnum mode;
    const char* actionID;
    const char* label;
    const char* name;
};

const DrawModeEntry kDrawModes[] = {
    { SceneViewportRenderer::eDrawModeUnshaded, kShortcutIDActionViewer3DUnshaded, kShortcutDescActionViewer3DUnshaded, "unshaded" },
    { SceneViewportRenderer::eDrawModeShaded, kShortcutIDActionViewer3DShaded, kShortcutDescActionViewer3DShaded, "shaded" },
    { SceneViewportRenderer::eDrawModeWireframe, kShortcutIDActionViewer3DWireframe, kShortcutDescActionViewer3DWireframe, "wireframe" },
};

// The draw mode a key press asks for, or -1.
int
drawModeForKey(Qt::KeyboardModifiers modifiers,
               int key)
{
    for (const DrawModeEntry& entry : kDrawModes) {
        if (matchesKeyBinding(entry.actionID, modifiers, key)) {
            return (int)entry.mode;
        }
    }

    return -1;
}

struct GeoPickModeEntry {
    GeoComponentEnum mode;
    const char* actionID;
    const char* name;
};

const GeoPickModeEntry kGeoPickModes[] = {
    { eGeoComponentObjects, kShortcutIDActionViewer3DPickObjects, "objects" },
    { eGeoComponentPoints, kShortcutIDActionViewer3DPickPoints, "points" },
    { eGeoComponentEdges, kShortcutIDActionViewer3DPickEdges, "edges" },
    { eGeoComponentPrimitives, kShortcutIDActionViewer3DPickPrimitives, "primitives" },
};

// The pick mode a key press asks for, or -1.
int
geoPickModeForKey(Qt::KeyboardModifiers modifiers,
                  int key)
{
    for (const GeoPickModeEntry& entry : kGeoPickModes) {
        if (matchesKeyBinding(entry.actionID, modifiers, key)) {
            return (int)entry.mode;
        }
    }

    return -1;
}

const char*
geoPickModeName(GeoComponentEnum mode)
{
    for (const GeoPickModeEntry& entry : kGeoPickModes) {
        if (entry.mode == mode) {
            return entry.name;
        }
    }

    return "objects";
}

namespace {

GeoElementMask
maskFromNumbers(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                const std::vector<GeoIndex>& numbers)
{
    const GeoIndexMap& map = detail.indexMap(cls);
    GeoElementMask mask(std::size_t(std::max<GeoOffset>(0, map.offsetSize())), 0);
    for (GeoIndex number : numbers) {
        const GeoOffset offset = map.offsetFromIndex(number);
        if ((offset >= 0) && (std::size_t(offset) < mask.size())) {
            mask[std::size_t(offset)] = 1;
        }
    }

    return mask;
}

std::vector<GeoIndex>
numbersFromMask(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                const GeoElementMask& mask)
{
    const GeoIndexMap& map = detail.indexMap(cls);
    std::vector<GeoIndex> numbers;
    const std::size_t count = std::min(mask.size(), std::size_t(std::max<GeoOffset>(0, map.offsetSize())));
    for (std::size_t offset = 0; offset < count; ++offset) {
        if (mask[offset] && map.isLive(GeoOffset(offset))) {
            numbers.push_back(map.indexFromOffset(GeoOffset(offset)));
        }
    }

    return numbers;
}

std::vector<GeoEdge>
edgesFromNumbers(const GeoDetail& detail,
                 const std::vector<GeoEdge>& numbers)
{
    std::vector<GeoEdge> edges;
    for (const GeoEdge& edge : numbers) {
        const GeoOffset a = detail.pointMap().offsetFromIndex(edge.p0);
        const GeoOffset b = detail.pointMap().offsetFromIndex(edge.p1);
        if ((a >= 0) && (b >= 0)) {
            edges.push_back(GeoEdge(a, b));
        }
    }

    return edges;
}

std::vector<GeoEdge>
edgesToNumbers(const GeoDetail& detail,
               const std::vector<GeoEdge>& edges)
{
    std::vector<GeoEdge> numbers;
    for (const GeoEdge& edge : edges) {
        if (detail.pointMap().isLive(edge.p0) && detail.pointMap().isLive(edge.p1)) {
            numbers.push_back(GeoEdge(detail.pointMap().indexFromOffset(edge.p0), detail.pointMap().indexFromOffset(edge.p1)));
        }
    }
    std::sort(numbers.begin(), numbers.end());
    numbers.erase(std::unique(numbers.begin(), numbers.end()), numbers.end());

    return numbers;
}

// The selection as another component type, keeping only what the other type's elements are
// built from entirely: a primitive needs all its points and an edge both its ends.
GeoComponentSelection
convertedSelection(const GeoDetail& detail,
                   const GeoComponentSelection& from,
                   GeoComponentEnum to)
{
    if (from.type == to) {
        return from;
    }
    GeoComponentSelection out;
    out.type = to;
    if ((to == eGeoComponentObjects) || (from.type == eGeoComponentObjects)) {
        return out;
    }
    if (from.type == eGeoComponentPoints) {
        const GeoElementMask points = maskFromNumbers(detail, eGeoAttribClassPoint, from.elements);
        if (to == eGeoComponentEdges) {
            out.edges = edgesToNumbers(detail, geoPromotePointsToEdges(detail, points, true));
        } else {
            out.elements = numbersFromMask(detail, eGeoAttribClassPrimitive, geoPromotePointsToPrimitives(detail, points, true));
        }
    } else if (from.type == eGeoComponentPrimitives) {
        const GeoElementMask primitives = maskFromNumbers(detail, eGeoAttribClassPrimitive, from.elements);
        if (to == eGeoComponentEdges) {
            out.edges = edgesToNumbers(detail, geoPromotePrimitivesToEdges(detail, primitives));
        } else {
            out.elements = numbersFromMask(detail, eGeoAttribClassPoint, geoPromotePrimitivesToPoints(detail, primitives));
        }
    } else {
        const std::vector<GeoEdge> edges = edgesFromNumbers(detail, from.edges);
        if (to == eGeoComponentPoints) {
            out.elements = numbersFromMask(detail, eGeoAttribClassPoint, geoPromoteEdgesToPoints(detail, edges));
        } else {
            out.elements = numbersFromMask(detail, eGeoAttribClassPrimitive, geoPromoteEdgesToPrimitives(detail, edges));
        }
    }

    return out;
}

GeoComponentSelection
expandedSelection(const GeoDetail& detail,
                  const GeoComponentSelection& selection,
                  int steps)
{
    GeoComponentSelection out;
    out.type = selection.type;
    if (selection.type == eGeoComponentPoints) {
        const GeoElementMask mask = maskFromNumbers(detail, eGeoAttribClassPoint, selection.elements);
        out.elements = numbersFromMask(detail, eGeoAttribClassPoint, geoExpandPoints(detail, mask, steps));
    } else if (selection.type == eGeoComponentPrimitives) {
        const GeoElementMask mask = maskFromNumbers(detail, eGeoAttribClassPrimitive, selection.elements);
        out.elements = numbersFromMask(detail, eGeoAttribClassPrimitive, geoExpandPrimitives(detail, mask, steps));
    } else if (selection.type == eGeoComponentEdges) {
        out.edges = edgesToNumbers(detail, geoExpandEdges(detail, edgesFromNumbers(detail, selection.edges), steps));
    }

    return out;
}

// Drops the numbers the detail has no element for.
GeoComponentSelection
pruneComponentSelection(const GeoDetail& detail,
                        const GeoComponentSelection& selection)
{
    GeoComponentSelection out;
    out.type = selection.type;
    const GeoIndex limit = (selection.type == eGeoComponentPrimitives) ? detail.primitiveMap().size() : detail.pointMap().size();
    for (GeoIndex number : selection.elements) {
        if (number < limit) {
            out.elements.push_back(number);
        }
    }
    for (const GeoEdge& edge : selection.edges) {
        if ((edge.p0 < limit) && (edge.p1 < limit)) {
            out.edges.push_back(edge);
        }
    }

    return out;
}

struct GeoSelectionActionEntry {
    const char* actionID;
    const char* description;
    // 0 for a conversion, else the steps to expand by.
    int steps;
    GeoComponentEnum convertTo;
};

const GeoSelectionActionEntry kGeoSelectionActions[] = {
    { kShortcutIDActionViewer3DGrowSelection, kShortcutDescActionViewer3DGrowSelection, 1, eGeoComponentObjects },
    { kShortcutIDActionViewer3DShrinkSelection, kShortcutDescActionViewer3DShrinkSelection, -1, eGeoComponentObjects },
    { kShortcutIDActionViewer3DConvertToPoints, kShortcutDescActionViewer3DConvertToPoints, 0, eGeoComponentPoints },
    { kShortcutIDActionViewer3DConvertToEdges, kShortcutDescActionViewer3DConvertToEdges, 0, eGeoComponentEdges },
    { kShortcutIDActionViewer3DConvertToPrimitives, kShortcutDescActionViewer3DConvertToPrimitives, 0, eGeoComponentPrimitives },
};

// The index in kGeoSelectionActions a key press asks for, or -1.
int
geoSelectionActionForKey(Qt::KeyboardModifiers modifiers,
                         int key)
{
    for (std::size_t i = 0; i < std::size(kGeoSelectionActions); ++i) {
        if (matchesKeyBinding(kGeoSelectionActions[i].actionID, modifiers, key)) {
            return int(i);
        }
    }

    return -1;
}

void
runGeoSelectionAction(SceneViewport* view,
                      int index)
{
    const GeoSelectionActionEntry& entry = kGeoSelectionActions[index];
    if (entry.steps != 0) {
        view->expandComponentSelection(entry.steps);
    } else {
        view->convertComponentSelection(entry.convertTo);
    }
}

// Enter and Escape, which end reselecting.
bool
isReselectKey(Qt::KeyboardModifiers modifiers,
              int key)
{
    return ((modifiers & ~Qt::KeypadModifier) == Qt::NoModifier) && ((key == Qt::Key_Return) || (key == Qt::Key_Enter) || (key == Qt::Key_Escape));
}

// Where the view drew p, in pixels of a width x height view; false behind the eye.
bool
projectToPixel(const double viewProjection[16],
               const std::array<double, 3>& p,
               int width,
               int height,
               QPointF* pixel)
{
    double clip[4];
    for (int j = 0; j < 4; ++j) {
        clip[j] = p[0] * viewProjection[j] + p[1] * viewProjection[4 + j] + p[2] * viewProjection[8 + j] + viewProjection[12 + j];
    }
    if (!(clip[3] > 0.)) {
        return false;
    }
    *pixel = QPointF((clip[0] / clip[3] + 1.) * 0.5 * width, (1. - clip[1] / clip[3]) * 0.5 * height);

    return true;
}

bool
segmentMeetsRect(const QPointF& a,
                 const QPointF& b,
                 const QRectF& rect)
{
    double t0 = 0.;
    double t1 = 1.;
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double p[4] = { -dx, dx, -dy, dy };
    const double q[4] = { a.x() - rect.left(), rect.right() - a.x(), a.y() - rect.top(), rect.bottom() - a.y() };
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.) {
            if (q[i] < 0.) {
                return false;
            }
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0.) {
            t0 = std::max(t0, t);
        } else {
            t1 = std::min(t1, t);
        }
        if (t0 > t1) {
            return false;
        }
    }

    return true;
}

double
distanceToSegment(const QPointF& c,
                  const QPointF& a,
                  const QPointF& b)
{
    const QPointF d = b - a;
    const double length2 = QPointF::dotProduct(d, d);
    const double t = (length2 > 0.) ? std::clamp(QPointF::dotProduct(c - a, d) / length2, 0., 1.) : 0.;
    const QPointF n = a + d * t - c;

    return std::hypot(n.x(), n.y());
}

// The points, or edges, of the given polygons and polylines that the view draws in region; with
// nearest, only the one closest to the region's centre.
GeoComponentSelection
componentsOfPrimitives(const GeoDetail& detail,
                       const std::vector<GeoIndex>& primitives,
                       GeoComponentEnum type,
                       const double viewProjection[16],
                       int width,
                       int height,
                       const QRectF& region,
                       bool nearest)
{
    GeoComponentSelection out;
    out.type = type;
    const QPointF centre = region.center();
    const GeoIndexMap& points = detail.pointMap();
    double best = std::numeric_limits<double>::max();
    for (GeoIndex number : primitives) {
        const GeoOffset primitive = detail.primitiveMap().offsetFromIndex(number);
        if (primitive < 0) {
            continue;
        }
        const GeoPrimitiveTypeEnum primitiveType = detail.primitiveType(primitive);
        if ((primitiveType != eGeoPrimitivePolygon) && (primitiveType != eGeoPrimitivePolyline)) {
            continue;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        GeoOffset count = range.count;
        if (type == eGeoComponentEdges) {
            count = ((primitiveType == eGeoPrimitivePolygon) && (range.count > 2)) ? range.count : range.count - 1;
        }
        for (GeoOffset i = 0; i < count; ++i) {
            const GeoOffset a = detail.vertexPoint(range.start + i);
            QPointF pa;
            if (!projectToPixel(viewProjection, detail.pointPosition(a), width, height, &pa)) {
                continue;
            }
            double distance = 0.;
            const GeoIndex point = points.indexFromOffset(a);
            GeoEdge edge;
            if (type == eGeoComponentPoints) {
                if ((point < 0) || !region.contains(pa)) {
                    continue;
                }
                distance = std::hypot(pa.x() - centre.x(), pa.y() - centre.y());
            } else {
                const GeoOffset b = detail.vertexPoint(range.start + (i + 1) % range.count);
                QPointF pb;
                if ((a == b) || !projectToPixel(viewProjection, detail.pointPosition(b), width, height, &pb) || !segmentMeetsRect(pa, pb, region)) {
                    continue;
                }
                edge = GeoEdge(point, points.indexFromOffset(b));
                if (edge.p0 < 0) {
                    continue;
                }
                distance = distanceToSegment(centre, pa, pb);
            }
            if (nearest) {
                if (distance >= best) {
                    continue;
                }
                best = distance;
                out.elements.clear();
                out.edges.clear();
            }
            if (type == eGeoComponentPoints) {
                out.elements.push_back(point);
            } else {
                out.edges.push_back(edge);
            }
        }
    }
    out.normalize();

    return out;
}

// The points of the viewed geometry whose centres the drawn view projects into region, through
// whatever is drawn in front of them and whatever size they are drawn at; with nearest, the one
// whose centre is closest to the region's centre, nearer the eye on a tie. A pick through the
// renderer's id buffer would depend on depth and on how wide the points are drawn, and a marquee's
// subset on how its region maps to the buffer's texels.
GeoComponentSelection
pointsProjectedIn(const GeoDisplay& display,
                  const SceneViewportRenderer& renderer,
                  int width,
                  int height,
                  const QRectF& region,
                  bool nearest)
{
    GeoComponentSelection out;
    out.type = eGeoComponentPoints;
    const std::shared_ptr<const GeoUsdConvert> convert = display.componentConvert();
    double m[16];
    if (!convert || !convert->detail() || (width <= 0) || (height <= 0) || !renderer.getDrawnView(m, nullptr, nullptr)) {
        return out;
    }
    const GeoDetail& detail = *convert->detail();
    const QPointF centre = region.center();
    const double radius = 0.5 * std::min(region.width(), region.height());
    const double radius2 = radius * radius;
    double bestDistance2 = std::numeric_limits<double>::max();
    double bestDepth = std::numeric_limits<double>::max();
    GeoIndex best = GeoIndexMap::kInvalidIndex;
    detail.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::array<double, 3> p = detail.pointPosition(offset);
        double clip[4];
        for (int j = 0; j < 4; ++j) {
            clip[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
        }
        if (!(clip[3] > 0.)) {
            return;
        }
        const double depth = clip[2] / clip[3];
        if ((depth < -1.) || (depth > 1.)) {
            return;
        }
        const QPointF pixel((clip[0] / clip[3] + 1.) * 0.5 * width, (1. - clip[1] / clip[3]) * 0.5 * height);
        if (!nearest) {
            if ((pixel.x() >= region.left()) && (pixel.x() < region.right()) && (pixel.y() >= region.top()) && (pixel.y() < region.bottom())) {
                out.elements.push_back(index);
            }

            return;
        }
        const double dx = pixel.x() - centre.x();
        const double dy = pixel.y() - centre.y();
        const double distance2 = dx * dx + dy * dy;
        if ((distance2 > radius2) || (distance2 > bestDistance2) || ((distance2 == bestDistance2) && (depth >= bestDepth))) {
            return;
        }
        bestDistance2 = distance2;
        bestDepth = depth;
        best = index;
    });
    if (nearest && (best != GeoIndexMap::kInvalidIndex)) {
        out.elements.push_back(best);
    }
    out.normalize();

    return out;
}

// Storm can miss points and edges that the faces around them hide: the point markers lie at the
// faces' own depth, and its edge ids come from the delegate's shaders. The faces it picks in the
// region give their points and edges there instead; faces hidden in the region give none.
GeoComponentSelection
componentsOfPickedFaces(const GeoDisplay& display,
                        const SceneViewportRenderer& renderer,
                        const std::vector<GeoViewerLayer::ComponentHit>& faceHits,
                        GeoComponentEnum type,
                        int width,
                        int height,
                        const QRectF& region,
                        bool nearest)
{
    GeoComponentSelection out;
    out.type = type;
    const std::shared_ptr<const GeoUsdConvert> convert = display.componentConvert();
    double viewProjection[16];
    if (!convert || !convert->detail() || !renderer.getDrawnView(viewProjection, nullptr, nullptr)) {
        return out;
    }
    GeoComponentSelection faces;
    faces.type = eGeoComponentPrimitives;
    display.mapComponentHits(faceHits, false, &faces);

    return componentsOfPrimitives(*convert->detail(), faces.elements, type, viewProjection, width, height, region, nearest);
}

// Where along the segment from @p from to @p to it enters @p bounds, as a fraction of it; false
// when it misses them.
bool
segmentEntersBounds(const GfVec3d& from,
                    const GfVec3d& to,
                    const GeoBounds& bounds,
                    double* entry)
{
    double t0 = 0.;
    double t1 = 1.;
    for (int axis = 0; axis < 3; ++axis) {
        const double d = to[axis] - from[axis];
        if (d == 0.) {
            if ((from[axis] < bounds.min[axis]) || (from[axis] > bounds.max[axis])) {
                return false;
            }
            continue;
        }
        double a = (bounds.min[axis] - from[axis]) / d;
        double b = (bounds.max[axis] - from[axis]) / d;
        if (a > b) {
            std::swap(a, b);
        }
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1) {
            return false;
        }
    }
    *entry = t0;

    return true;
}

// The view's stage holds only the outline of a packed USD primitive's bounds, not its source, so
// the renderer has no faces of it to pick: its solid bounds stand in for them, whatever hides them.
// With nearest, only the one the region's centre meets first.
std::vector<GeoIndex>
packedUsdPrimitivesIn(const GeoDetail& detail,
                      const double viewProjection[16],
                      int width,
                      int height,
                      const QRectF& region,
                      bool nearest)
{
    std::vector<GeoIndex> out;
    if ((width <= 0) || (height <= 0)) {
        return out;
    }
    GfMatrix4d toClip(1.);
    std::copy(viewProjection, viewProjection + 16, toClip.data());
    double determinant = 0.;
    const GfMatrix4d fromClip = toClip.GetInverse(&determinant);
    const QPointF centre = region.center();
    const double nx = 2. * centre.x() / width - 1.;
    const double ny = 1. - 2. * centre.y() / height;
    const auto unproject = [&fromClip](double x, double y, double z, GfVec3d* p) {
        const GfVec4d h = GfVec4d(x, y, z, 1.) * fromClip;
        if (h[3] == 0.) {
            return false;
        }
        *p = GfVec3d(h[0] / h[3], h[1] / h[3], h[2] / h[3]);

        return true;
    };
    GfVec3d nearPoint, farPoint;
    const bool hasRay = (determinant != 0.) && unproject(nx, ny, -1., &nearPoint) && unproject(nx, ny, 1., &farPoint);
    double best = std::numeric_limits<double>::max();
    detail.primitiveMap().forEachLive([&](GeoIndex number, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitivePackedUSD) {
            return;
        }
        const GeoBounds bounds = geoPackedWorldBounds(detail, primitive);
        double entry = 0.;
        const bool underCentre = hasRay && segmentEntersBounds(nearPoint, farPoint, bounds, &entry);
        if (nearest) {
            if (underCentre && (entry < best)) {
                best = entry;
                out.assign(1, number);
            }

            return;
        }
        bool inRegion = underCentre;
        QPointF corners[8];
        bool projected[8];
        for (int i = 0; i < 8; ++i) {
            const std::array<double, 3> p { (i & 1) ? bounds.max[0] : bounds.min[0], (i & 2) ? bounds.max[1] : bounds.min[1], (i & 4) ? bounds.max[2] : bounds.min[2] };
            projected[i] = projectToPixel(viewProjection, p, width, height, &corners[i]);
            inRegion = inRegion || (projected[i] && region.contains(corners[i]));
        }
        for (int i = 0; (i < 8) && !inRegion; ++i) {
            for (int axis = 1; (axis < 8) && !inRegion; axis <<= 1) {
                if (!(i & axis) && projected[i] && projected[i | axis]) {
                    inRegion = segmentMeetsRect(corners[i], corners[i | axis], region);
                }
            }
        }
        if (inRegion) {
            out.push_back(number);
        }
    });

    return out;
}

// The packed USD primitives of the one detail the view shows that @p region picks.
std::vector<GeoIndex>
pickedPackedUsdPrimitives(const GeoDisplay& display,
                          const SceneViewportRenderer& renderer,
                          int width,
                          int height,
                          const QRectF& region,
                          bool nearest)
{
    const std::shared_ptr<const GeoUsdConvert> convert = display.componentConvert();
    double viewProjection[16];
    if (!convert || !convert->detail() || !renderer.getDrawnView(viewProjection, nullptr, nullptr)) {
        return std::vector<GeoIndex>();
    }

    return packedUsdPrimitivesIn(*convert->detail(), viewProjection, width, height, region, nearest);
}

/**
 * @brief Runs fn, logging what it throws as what failed. A render thread job that set a flag on the
 * main thread runs its work through this, so that the reply clearing the flag is posted however the
 * work ends: a flag left set keeps every later frame from starting.
 **/
template <typename Fn>
void
runLogged(const char* what,
          Fn&& fn)
{
    try {
        fn();
    } catch (const std::exception& e) {
        qWarning() << "SceneViewport:" << what << "failed:" << e.what();
    } catch (...) {
        qWarning() << "SceneViewport:" << what << "failed with an unknown exception";
    }
}

} // anonymous namespace

// How far from the pointer, in logical pixels, a click finds a point or an edge.
const int kComponentPickRadius = 6;
// A component drag writes its edits at most this often: each write encodes every edit of the
// node and evaluates the graph again, which on heavy geometry is slower than the mouse moves.
const int kComponentDragWriteMs = 16;

const char*
drawModeName(SceneViewportRenderer::DrawModeEnum mode)
{
    for (const DrawModeEntry& entry : kDrawModes) {
        if (entry.mode == mode) {
            return entry.name;
        }
    }

    return "";
}

// The lighting modes, their menu labels and script names.
struct LightingModeEntry {
    SceneViewportRenderer::LightingModeEnum mode;
    const char* label;
    const char* name;
};

const LightingModeEntry kLightingModes[] = {
    { SceneViewportRenderer::eLightingModeAuto, QT_TRANSLATE_NOOP("SceneViewport", "Auto"), "auto" },
    { SceneViewportRenderer::eLightingModeScene, QT_TRANSLATE_NOOP("SceneViewport", "Scene Lights"), "scene" },
    { SceneViewportRenderer::eLightingModeHeadlight, QT_TRANSLATE_NOOP("SceneViewport", "Headlight"), "headlight" },
};

const char*
lightingModeName(SceneViewportRenderer::LightingModeEnum mode)
{
    for (const LightingModeEntry& entry : kLightingModes) {
        if (entry.mode == mode) {
            return entry.name;
        }
    }

    return "";
}

// The script name of a view mode, as the natronSceneViewMode property reports it.
const char*
viewModeName(SceneViewportRenderer::ViewModeEnum mode)
{
    switch (mode) {
    case SceneViewportRenderer::eViewModePerspective:
        return "perspective";
    case SceneViewportRenderer::eViewModeFront:
        return "front";
    case SceneViewportRenderer::eViewModeBack:
        return "back";
    case SceneViewportRenderer::eViewModeRight:
        return "right";
    case SceneViewportRenderer::eViewModeLeft:
        return "left";
    case SceneViewportRenderer::eViewModeTop:
        return "top";
    case SceneViewportRenderer::eViewModeBottom:
        return "bottom";
    }

    return "perspective";
}

QStringList
toStringList(const std::vector<std::string>& paths)
{
    QStringList ret;
    for (const std::string& path : paths) {
        ret.push_back(QString::fromStdString(path));
    }

    return ret;
}

GfMatrix4d
loadMatrix(const double values[16])
{
    GfMatrix4d matrix;

    std::copy(values, values + 16, matrix.data());

    return matrix;
}

// Sets a dimension of a locked camera's knob: at frame when it is animated, which keys it there.
// As a GUI edit, not a user one: a knob's widget skips refreshing on a user edit, which it takes
// for one typed into it, so the camera's panel would go on showing the old values.
void
setCameraKnobValue(const KnobDoublePtr& knob,
                   int dimension,
                   double frame,
                   bool animated,
                   double value)
{
    if (animated) {
        // setValueAtTime writes the key it adds through this pointer unchecked.
        KeyFrame key;
        knob->setValueAtTime(frame, value, ViewSpec::all(), dimension, eValueChangedReasonNatronGuiEdited, &key);
    } else {
        knob->setValue(value, ViewSpec::all(), dimension, eValueChangedReasonNatronGuiEdited, nullptr);
    }
}

/**
 * @brief A move of a locked camera: the translate and rotate values its node had before and after
 * it, at a frame. The end of the move wrote the knobs before pushing it, so the first redo does nothing.
 * Undoing a dimension that was animated without a key at the frame removes the key it added.
 **/
class LockedCameraMoveCommand
    : public QUndoCommand {
public:
    struct Dimension {
        KnobDoubleWPtr knob;
        int dimension = 0;
        double oldValue = 0.;
        double newValue = 0.;
        bool animated = false;
        bool hadKey = false;
    };

    LockedCameraMoveCommand(const NodePtr& node,
                            double frame,
                            const std::vector<Dimension>& dimensions,
                            const QString& text)
        : QUndoCommand(text)
        , _node(node)
        , _frame(frame)
        , _dimensions(dimensions)
    {
    }

    void undo() override
    {
        apply(true);
    }

    void redo() override
    {
        if (_firstRedo) {
            _firstRedo = false;

            return;
        }
        apply(false);
    }

private:
    void apply(bool old)
    {
        NodePtr node = _node.lock();
        EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

        if (!effect) {
            return;
        }
        effect->beginChanges();
        for (const Dimension& d : _dimensions) {
            KnobDoublePtr knob = d.knob.lock();
            if (!knob) {
                continue;
            }
            if (old && d.animated && !d.hadKey) {
                // Public on the knob interface only.
                const KnobIPtr base = knob;
                base->deleteValueAtTime(eCurveChangeReasonInternal, _frame, ViewSpec::all(), d.dimension, false);
            } else {
                setCameraKnobValue(knob, d.dimension, _frame, d.animated, old ? d.oldValue : d.newValue);
            }
        }
        effect->endChanges();
    }

    NodeWPtr _node;
    double _frame;
    std::vector<Dimension> _dimensions;
    bool _firstRedo = true;
};

// Sets a choice knob from the view as one undo step.
class SetChoiceKnobCommand
    : public QUndoCommand {
public:
    SetChoiceKnobCommand(const KnobChoicePtr& knob,
                         int oldValue,
                         int newValue,
                         const QString& text)
        : QUndoCommand(text)
        , _knob(knob)
        , _oldValue(oldValue)
        , _newValue(newValue)
    {
    }

    void undo() override
    {
        set(_oldValue);
    }

    void redo() override
    {
        set(_newValue);
    }

private:
    void set(int value)
    {
        if (KnobChoicePtr knob = _knob.lock()) {
            ignore_result(knob->setValue(value, ViewSpec::all(), 0, eValueChangedReasonUserEdited, nullptr));
        }
    }

    KnobChoiceWPtr _knob;
    int _oldValue;
    int _newValue;
};

// What SceneViewport::resolveGeoHandle() last found, and everything it read to find it. The mark
// counts move with any edit of the viewed node or of anything upstream of it, and with any edit of
// the open panel's node.
struct GeoHandleResolution {
    bool valid = false;
    bool geometryContext = false;
    int tool = 0;
    int policy = 0;
    double frame = 0.;
    NodeWPtr viewed;
    U64 viewedMarks = 0;
    NodeWPtr open;
    U64 openMarks = 0;
    GeoDetailConstPtr detail;
    GeoComponentEnum pickMode = eGeoComponentObjects;
    GeoComponentSelection selection;
    int pivot = 0;
    int space = 0;
    bool found = false;
    NodeWPtr node;
    GeoNodeHandle handle;
    std::vector<GeoHandleKnobValue> recentre;
    bool creates = false;
    QString problem;
};

/*
 * The stale cue, drawn with the view's other overlays, which the present window blends over the
 * frame it keeps while the view's paints are held: the render thread is working then, which is
 * when the cue matters most. The corner part draws the dot and the line naming the work; an edge
 * part is one side of the outline.
 */
struct SceneStaleCue {
    // Widget pixels from the corner part's right edge to the dot's, and from the dot to the line.
    static constexpr int kCornerPad = 2;
    static constexpr int kTextGap = 6;
    static constexpr int kShadowOffset = 1;

    // In view coordinates; null for a part not drawn.
    QRect corner;
    std::array<QRect, 4> edges;
    StaleCueStyleEnum style = eStaleCueStyleOff;
    bool visible = false;
    QString text;

    bool operator==(const SceneStaleCue& other) const
    {
        return (corner == other.corner) && (edges == other.edges) && (style == other.style) && (visible == other.visible) && (text == other.text);
    }

    void paint(QPainter& painter) const
    {
        if (!visible) {
            return;
        }
        painter.save();
        if (style == eStaleCueStyleSubtleOutline) {
            for (const QRect& edge : edges) {
                if (!edge.isEmpty()) {
                    painter.fillRect(edge, QColor::fromRgbF(StaleCueLook::kRed, StaleCueLook::kGreen, StaleCueLook::kBlue, StaleCueLook::kOutlineAlpha));
                }
            }
        }
        if (!corner.isEmpty()) {
            double textRight = corner.width() - kCornerPad;
            painter.translate(corner.topLeft());
            if (style == eStaleCueStyleCornerDot) {
                const double radius = StaleCueLook::kDotRadius;
                const QPointF centre(corner.width() - kCornerPad - radius, corner.height() / 2.);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor::fromRgbF(StaleCueLook::kRed, StaleCueLook::kGreen, StaleCueLook::kBlue, StaleCueLook::kDotAlpha));
                painter.drawEllipse(centre, radius, radius);
                textRight = centre.x() - radius - kTextGap;
            }
            if (!text.isEmpty()) {
                const QRectF textRect(0., 0., std::max(0., textRight - kShadowOffset), corner.height() - kShadowOffset);
                // The shadow keeps the line readable over a bright scene, where the cue's colour alone washes out.
                painter.setPen(QColor(0, 0, 0, 160));
                painter.drawText(textRect.translated(kShadowOffset, kShadowOffset), Qt::AlignRight | Qt::AlignVCenter, text);
                painter.setPen(QColor::fromRgbF(StaleCueLook::kRed, StaleCueLook::kGreen, StaleCueLook::kBlue, 1.));
                painter.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, text);
            }
        }
        painter.restore();
    }
};

/**
 * Engines a view without a render thread let go of with its context, while another thread held a
 * lock their destruction needs: waiting for it there would stall the main thread behind that
 * thread's engine build, destruction, Storm render or stage edit. Each share group gets a context
 * of its own, made while the view's still lives, which keeps the group's buffers, textures and
 * programs; the engines are destroyed in it from the event loop once nothing holds them up. The
 * vertex arrays and framebuffers they made went with the view's context: those names mean nothing
 * in a context that never made any, where deleting them does nothing. Main thread.
 **/
class EngineGraveyard {
public:
    // Never destroyed: the process may exit with no QApplication left to destroy its contexts.
    static EngineGraveyard& instance()
    {
        static EngineGraveyard* graveyard = new EngineGraveyard();

        return *graveyard;
    }

    // dying is the context retired was built in, about to go; it need not be current.
    void bury(const SceneViewportRenderer* owner,
              QOpenGLContext* dying,
              std::unique_ptr<SceneViewportRenderer::RetiredEngines> retired)
    {
        if (!retired) {
            return;
        }
        if (!dying) {
            qWarning() << "SceneViewport: no GL context to destroy" << retired->count() << "Storm engine(s) in";

            return;
        }
        Grave* grave = nullptr;
        for (const std::unique_ptr<Grave>& existing : _graves) {
            if (existing->group && (existing->group == dying->shareGroup())) {
                grave = existing.get();
            }
        }
        if (!grave) {
            std::unique_ptr<Grave> made(new Grave);
            made->group = dying->shareGroup();
            // On failure a later tick makes it from another context of the group, should one be
            // left: this one is going.
            (void)makeKeeper(*made, dying);
            grave = made.get();
            _graves.push_back(std::move(made));
        }
        grave->engines.push_back(Buried { owner, std::move(retired) });
        publish();
        if (_retry && !_retry->isActive()) {
            _retry->start();
        }
    }

    /**
     * A closed view's threads and renderer, for the scene teardown once no engine of owner is left
     * here: the renderer's viewer lock guards their destruction, and its stage must not close
     * before them.
     **/
    void releaseAfter(const SceneViewportRenderer* owner,
                      std::shared_ptr<void> closed)
    {
        if (!holdsEnginesOf(owner)) {
            SceneTeardown::releaseHeldUnscoped(std::move(closed));

            return;
        }
        if (!AppManager::isTearingDown()) {
            _closed.push_back(HeldView { owner, std::move(closed) });

            return;
        }
        // Nothing would destroy them any more, and the renderer they need goes now: leaked.
        for (const std::unique_ptr<Grave>& grave : _graves) {
            for (std::size_t index = 0; index < grave->engines.size();) {
                if (grave->engines[index].owner == owner) {
                    grave->engines.erase(grave->engines.begin() + index);
                } else {
                    ++index;
                }
            }
        }
        publish();
        SceneTeardown::releaseHeldUnscoped(std::move(closed));
    }

private:
    // Ticks in a row a grave's context could not be made or made current before its engines are
    // leaked, and ticks in a row engines were held up before that is logged.
    static const int kMaxContextFailures = 25;
    static const int kStarvedTicksLogged = 250;

    struct Buried {
        const SceneViewportRenderer* owner = nullptr;
        std::unique_ptr<SceneViewportRenderer::RetiredEngines> engines;
    };

    struct Grave {
        // Null once the group is gone, and its objects with it.
        QPointer<QOpenGLContextGroup> group;
        std::unique_ptr<QOffscreenSurface> surface;
        // Declared after the surface, so that it goes first.
        std::unique_ptr<QOpenGLContext> context;
        std::vector<Buried> engines;
        int contextFailures = 0;
    };

    struct HeldView {
        const SceneViewportRenderer* owner = nullptr;
        std::shared_ptr<void> held;
    };

    EngineGraveyard()
    {
        QCoreApplication* application = QCoreApplication::instance();
        _retry = new QTimer(application);
        _retry->setSingleShot(true);
        _retry->setInterval(kEngineRetryMs);
        QObject::connect(_retry.data(), &QTimer::timeout, _retry.data(), [this]() { destroyAll(false); });
        if (application) {
            // No event loop is left to retry, and the contexts must go while Qt still runs.
            QObject::connect(application, &QCoreApplication::aboutToQuit, _retry.data(), [this]() { destroyAll(true); });
        }
    }

    bool holdsEnginesOf(const SceneViewportRenderer* owner) const
    {
        for (const std::unique_ptr<Grave>& grave : _graves) {
            for (const Buried& buried : grave->engines) {
                if (buried.owner == owner) {
                    return true;
                }
            }
        }

        return false;
    }

    static bool makeKeeper(Grave& grave,
                           QOpenGLContext* share)
    {
        // llvmpipe's shader compiles while the context is made raise FE_INVALID, which debug builds trap.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        grave.surface.reset(new QOffscreenSurface(share->screen()));
        grave.surface->setFormat(share->format());
        grave.surface->create();
        grave.context.reset(new QOpenGLContext());
        grave.context->setFormat(share->format());
        grave.context->setScreen(share->screen());
        grave.context->setShareContext(share);
        if (grave.surface->isValid() && grave.context->create() && QOpenGLContext::areSharing(grave.context.get(), share)) {
            return true;
        }
        grave.context.reset();
        grave.surface.reset();

        return false;
    }

    // Whether grave's context is current, made first if it could not be when buried.
    static bool makeKeeperCurrent(Grave& grave)
    {
        if (!grave.context) {
            const QList<QOpenGLContext*> shares = grave.group ? grave.group->shares() : QList<QOpenGLContext*>();
            if (shares.isEmpty() || !makeKeeper(grave, shares.first())) {
                return false;
            }
        }
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;

        return grave.context->makeCurrent(grave.surface.get());
    }

    // Whether none of grave's engines is left. With wait, waits for what holds them up.
    bool destroyIn(Grave& grave,
                   bool wait)
    {
        QOpenGLContext* previous = QOpenGLContext::currentContext();
        QSurface* previousSurface = previous ? previous->surface() : nullptr;
        if (!grave.group || !makeKeeperCurrent(grave)) {
            ++grave.contextFailures;

            return false;
        }
        grave.contextFailures = 0;
        for (std::size_t index = 0; index < grave.engines.size();) {
            bool gone = true;
            if (wait) {
                grave.engines[index].engines->destroy();
            } else {
                gone = grave.engines[index].engines->tryDestroy(&_waiter);
            }
            if (gone) {
                grave.engines.erase(grave.engines.begin() + index);
            } else {
                ++index;
            }
        }
        if (previous && previousSurface) {
            (void)previous->makeCurrent(previousSurface);
        } else {
            grave.context->doneCurrent();
        }

        return grave.engines.empty();
    }

    void destroyAll(bool wait)
    {
        bool heldUp = false;
        for (std::size_t index = 0; index < _graves.size();) {
            Grave& grave = *_graves[index];
            if (destroyIn(grave, wait)) {
                _graves.erase(_graves.begin() + index);
                continue;
            }
            if (wait || !grave.group || (grave.contextFailures >= kMaxContextFailures)) {
                qWarning() << "SceneViewport: leaking Storm engines no GL context of their share group is left to destroy";
                _graves.erase(_graves.begin() + index);
                continue;
            }
            heldUp = heldUp || (grave.contextFailures == 0);
            ++index;
        }
        if (_graves.empty()) {
            _waiter.setWaiting(false);
        }
        _starvedTicks = heldUp ? (_starvedTicks + 1) : 0;
        if (_starvedTicks == kStarvedTicksLogged) {
            qWarning() << "SceneViewport: other threads have held up destroying a closed view's Storm engines for" << (kStarvedTicksLogged * kEngineRetryMs) << "ms";
        }
        for (std::size_t index = 0; index < _closed.size();) {
            if (holdsEnginesOf(_closed[index].owner)) {
                ++index;
            } else {
                SceneTeardown::releaseHeldUnscoped(std::move(_closed[index].held));
                _closed.erase(_closed.begin() + index);
            }
        }
        publish();
        if (!_retry) {
            return;
        }
        if (!wait && !_graves.empty()) {
            _retry->start();
        } else {
            _retry->stop();
        }
    }

    // For GUI tests: how many engines wait to be destroyed.
    void publish()
    {
        std::size_t count = 0;
        for (const std::unique_ptr<Grave>& grave : _graves) {
            for (const Buried& buried : grave->engines) {
                count += buried.engines->count();
            }
        }
        if (QCoreApplication* application = QCoreApplication::instance()) {
            application->setProperty("natronSceneEnginesBuried", static_cast<int>(count));
        }
    }

    std::vector<std::unique_ptr<Grave>> _graves;
    std::vector<HeldView> _closed;
    QPointer<QTimer> _retry;
    // So that threads waiting to enter an engine lifecycle section let these go first.
    EngineLifecycle::TryWaiter _waiter;
    int _starvedTicks = 0;
};

// Set by GUI tests through natronSceneHoldEngineLifecycleMs. Outlives the view that set it, so that
// a test can close that view while the section is held. Main thread.
std::unique_ptr<EngineLifecycle::HoldForTesting>&
lifecycleHoldForTesting()
{
    static std::unique_ptr<EngineLifecycle::HoldForTesting> hold;

    return hold;
}
NATRON_NAMESPACE_ANONYMOUS_EXIT

struct SceneViewport::Implementation {
    SceneViewportRenderer renderer;
    // Made by the widget, which its deliveries run on.
    std::unique_ptr<SceneDrawStateQueue> drawStates;
    std::size_t drawRevealBatch = SceneViewportRenderer::kRevealPaced;
    // A restore's load set until the stage has taken its loads, which a save reads meanwhile.
    mutable std::mutex restoredLoadsMutex;
    SceneLoadRules restoredLoads;
    QString error;
    bool glInitialized = false;
    // The delegate rendering as of the last rendererChanged().
    std::string announcedRenderer = kRenderDelegateStormId;
    // The camera exposure as of the last cameraExposureChanged().
    SceneViewportRenderer::CameraExposure announcedExposure;
    // A switch of renderer waits for the background frame: making it waits on the render thread.
    bool followSceneOwed = false;

    // What a drag of the pressed button does.
    enum DragRoleEnum {
        eDragRoleNone,
        eDragRoleTumble,
        eDragRolePan,
        eDragRoleDolly,
        eDragRoleMarquee
    };

    // The mouse gesture under way: the button, where it was pressed, whether it has moved past
    // the drag threshold, what the drag does, and whether a release without a drag selects the
    // prim under the press (in selectionMode, which a marquee uses too) or opens the context menu.
    Qt::MouseButton button = Qt::NoButton;
    QPoint pressPos;
    QPoint lastPos;
    bool dragging = false;
    DragRoleEnum dragRole = eDragRoleNone;
    bool clickSelects = false;
    SelectionModeEnum selectionMode = eSelectionModeReplace;
    QString pressPrim;
    bool menuOnRelease = false;

    // What the view showed: a deferred pick means what was under the mouse then, or nothing.
    struct PressView {
        SceneViewportRenderer::FreeCamera camera;
        std::string lookThrough;
        int width = 0;
        int height = 0;

        bool operator==(const PressView& other) const
        {
            return std::equal(camera.pivot, camera.pivot + 3, other.camera.pivot) && (camera.distance == other.camera.distance)
                && (camera.azimuth == other.camera.azimuth) && (camera.elevation == other.camera.elevation) && (camera.fovY == other.camera.fovY)
                && (camera.viewMode == other.camera.viewMode) && (lookThrough == other.lookThrough) && (width == other.width) && (height == other.height);
        }
    };

    PressView currentView(const QWidget* widget) const
    {
        PressView view;

        view.camera = renderer.getFreeCamera();
        view.lookThrough = renderer.getLookThroughCamera();
        view.width = widget->width();
        view.height = widget->height();

        return view;
    }

    // The press under way found the stage held: it has yet to find out what it landed on.
    bool pressOwedHandle = false;
    bool pressOwedPick = false;
    PressView pressView;
    // The press landed on a frame with every prim drawn, if only one kept from an engine let go.
    bool pressDrawn = true;

    // Storm's fill keeps prims out of Hydra until it admits them, over frames after the engine is
    // made: an engine not made yet, or still filling, picks through prims a drawn frame showed.
    bool pickAwaitsFill() const
    {
        if ((renderer.getActiveRendererId() != kRenderDelegateStormId) || !renderer.hasScene() || !renderer.getRendererError().empty()) {
            return false;
        }

        return !renderer.hasEngine() || renderer.isDrawFilling();
    }

    // A click or marquee released before the stage could say what it hit, oldest first.
    struct DeferredSelection {
        QPoint pos;
        QRect rect;
        bool marquee = false;
        // A handle at pos would have taken the press, so the click selects nothing there.
        bool checkHandle = false;
        // A drag that no binding gives a role leaves the selection alone if it hit nothing.
        bool emptySelects = true;
        // Picks components rather than prims.
        bool components = false;
        SelectionModeEnum mode = eSelectionModeReplace;
        PressView view;
        // Made on a fully drawn frame: it waits for the stage to be drawn as fully again.
        bool drawn = true;
    };
    std::deque<DeferredSelection> deferredSelections;

    // The handle drag found the stage held: the last move has yet to be drawn, or if changeStale,
    // even measured, which the release needs before it can write the drag.
    bool handleMoveOwed = false;
    bool handleChangeStale = false;
    QPoint handleMovePos;
    bool handleEndOwed = false;

    bool previewClearOwed = false;
    bool cameraFromViewOwed = false;

    void clearPreview()
    {
        previewClearOwed = !renderer.clearTransformPreview();
    }

    // Space is down, while a binding of the 3D viewer uses it as a modifier.
    bool spaceHeld = false;

    // The snap hold key is down, turning the Viewer 3D Snap preference the other way.
    bool snapHeld = false;
    // A handle drag ran while the snap hold key was down, so its release is no tap.
    bool snapHoldUsed = false;
    // The view mode the snap hold key's press also matched, set at its release if it was a tap.
    int snapTapViewMode = -1;
    // The modifiers of the handle drag's latest move, and where it was.
    Qt::KeyboardModifiers dragModifiers = Qt::NoModifier;
    QPoint handleLastPos;

    // Ctrl asks for increments; otherwise snapping is as the preference says, turned the other way
    // while the hold key is down.
    SceneViewportRenderer::TransformSnap currentSnap() const
    {
        SceneViewportRenderer::TransformSnap snap;
        SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
        if (!settings) {
            return snap;
        }
        snap.translateStep = settings->getViewer3DSnapTranslateStep();
        snap.rotateStep = settings->getViewer3DSnapRotateStep();
        snap.scaleStep = settings->getViewer3DSnapScaleStep();
        if (dragModifiers & Qt::ControlModifier) {
            snap.mode = SceneGizmo::eSnapModeIncrements;
        } else if (settings->getViewer3DSnap() != snapHeld) {
            snap.mode = (settings->getViewer3DSnapMode() == Settings::eViewer3DSnapModeIncrements) ? SceneGizmo::eSnapModeIncrements : SceneGizmo::eSnapModeGrid;
        }

        return snap;
    }

    // The project frame shown, and its rate once a scene or frame was set.
    double frame = 0.;
    double framesPerSecond = 0.;

    std::function<NodePtr()> transformNodeProvider;
    std::function<NodePtr()> paintNodeProvider;
    // The node of the stroke under way, and whether a tablet pen, rather than the mouse, draws it.
    NodeWPtr paintNode;
    bool painting = false;
    bool tabletPainting = false;

    // Main thread only. Timings are in steady-clock milliseconds; the samples are rings, so a long
    // stroke keeps its latest kStrokeSamples and the counts stay exact.
    struct StrokeTiming {
        static constexpr size_t kStrokeSamples = 4096;
        using Clock = std::chrono::steady_clock;

        std::vector<double> intervals;
        std::vector<double> latencies;
        // Every move's wait for the first patch frame after it, in move order; moves past kStrokeSamples are dropped.
        std::vector<double> moveLatencies;
        std::vector<Clock::time_point> pendingMoves;
        /*
         * Alongside moveLatencies, ms after each move: the first delivery notice the main thread took
         * after it, and of the frame that showed it, when it was asked of the render thread, when its
         * render came back, when the GPU was found done with it, and when the window's swap of it
         * returned. NaN where not known, as for a frame not rendered on the render thread.
         */
        struct MoveTimes {
            double noticeMs;
            double startMs;
            double renderedMs;
            double readyMs;
            double shownMs;
        };
        std::vector<MoveTimes> moveTimeline;
        // Alongside pendingMoves: the first notice after each, default until one came; the first
        // noticedMoves of them have one.
        std::vector<Clock::time_point> pendingNotices;
        size_t noticedMoves = 0;
        // What noteFrame() is told of the frame it is given.
        struct FrameTimes {
            Clock::time_point postedAt;
            Clock::time_point renderedAt;
            Clock::time_point readyAt;
        };
        size_t intervalNext = 0;
        size_t latencyNext = 0;
        quint64 frames = 0;
        quint64 moves = 0;
        bool active = false;
        bool moveOwed = false;
        bool haveFrame = false;
        Clock::time_point oldestMove;
        Clock::time_point lastFrame;
        quint64 seenUploads = 0;
        // The view's LiveStamp::laidFromNs when the stroke began: a stroke that lays nothing leaves it there.
        quint64 laidFromAtBegin = 0;
        // Unlike the frame samples, these outlive the stroke: pen-up to the last frame that carried
        // a patch, which is the final one once painting has gone idle.
        bool begun = false;
        bool penUp = false;
        bool havePatchFrame = false;
        bool haveFirstFrame = false;
        Clock::time_point penDownAt;
        // When the view took the press event, and when the node's pen-down returned.
        Clock::time_point pressEventAt;
        Clock::time_point strokePressAt;
        Clock::time_point penDownReturnedAt;
        Clock::time_point firstPatchFrame;
        Clock::time_point penUpAt;
        Clock::time_point lastPatchFrame;
        // After pen-up, the last frame that wrote a delivery composed on the device, and one in host
        // memory.
        quint64 seenDeviceDeliveries = 0;
        quint64 seenHostDeliveries = 0;
        bool haveDeviceFrame = false;
        bool haveHostFrame = false;
        Clock::time_point lastDeviceFrame;
        Clock::time_point lastHostFrame;
        // After pen-up, the frame that first showed a stroke's final delivery, its finalSequence, and
        // the last frame that wrote a delivery bringing texels laid since the one before.
        quint64 seenFinalSequence = 0;
        quint64 shownFinalSequence = 0;
        bool haveFinalFrame = false;
        Clock::time_point finalFrame;
        quint64 seenLaidDeliveries = 0;
        bool haveLaidFrame = false;
        Clock::time_point lastLaidFrame;
        // After pen-up, when the main thread last took a live paint delivery's notice, and whether
        // a frame started from it.
        bool haveArrival = false;
        bool arrivalStartedFrame = false;
        Clock::time_point lastArrival;
        // The deliveries carrying a stroke's paint as drawn, so that the first frame is one of this
        // stroke's, not one that only brings an earlier stroke's pen-up texels.
        quint64 seenStrokeDeliveries = 0;
        // After pen-up, the last frame whose host deliveries changed texels the view held, and the
        // count of those texels when pen-up came.
        quint64 seenHostTexelsChanged = 0;
        quint64 hostTexelsChangedAtPenUp = 0;
        bool haveChangedHostFrame = false;
        Clock::time_point lastChangedHostFrame;
        // What refreshing the paint overlays took at pen-up, negative until then.
        double refreshOverlaysMs = -1.;
        // What the node's pen-up handler took, negative until then.
        double penUpHandlerMs = -1.;
        // The main thread's events from pen-down to pen-up; those after pen-up stay in the probe.
        MainThreadEventProbe::Report mainDuringStroke;
        // The view's paints in the stroke and after pen-up: how many, the longest and in total.
        quint64 strokePaints = 0;
        double strokePaintMaxMs = 0.;
        quint64 penUpPaints = 0;
        double penUpPaintMaxMs = 0.;
        double penUpPaintTotalMs = 0.;
        TexturePaintBase::PaintPhaseStats phaseAtBegin;
        TexturePaintBase::PaintPhaseStats phaseAtPenUp;

        StrokeTiming()
        {
            intervals.reserve(kStrokeSamples);
            latencies.reserve(kStrokeSamples);
            moveLatencies.reserve(kStrokeSamples);
            pendingMoves.reserve(kStrokeSamples);
            moveTimeline.reserve(kStrokeSamples);
            pendingNotices.reserve(kStrokeSamples);
        }

        static void push(std::vector<double>& ring, size_t& next, double ms)
        {
            if (ring.size() < kStrokeSamples) {
                ring.push_back(ms);
            } else {
                ring[next] = ms;
                next = (next + 1) % kStrokeSamples;
            }
        }

        // inputAt is when the pen-down came, before the node took it.
        void begin(quint64 uploads,
                   quint64 strokeDeliveries,
                   quint64 laidFromNs,
                   Clock::time_point inputAt)
        {
            laidFromAtBegin = laidFromNs;
            penDownReturnedAt = Clock::now();
            strokePressAt = (pressEventAt <= inputAt) ? pressEventAt : inputAt;
            begun = true;
            seenStrokeDeliveries = strokeDeliveries;
            haveChangedHostFrame = false;
            penUp = false;
            haveFirstFrame = false;
            penDownAt = inputAt;
            havePatchFrame = false;
            haveDeviceFrame = false;
            haveHostFrame = false;
            refreshOverlaysMs = -1.;
            penUpHandlerMs = -1.;
            mainDuringStroke = MainThreadEventProbe::Report();
            arrivals.fill(0);
            strokePaints = 0;
            strokePaintMaxMs = 0.;
            penUpPaints = 0;
            penUpPaintMaxMs = 0.;
            penUpPaintTotalMs = 0.;
            phaseAtBegin = TexturePaintBase::getPaintPhaseStats();
            intervals.clear();
            latencies.clear();
            moveLatencies.clear();
            pendingMoves.clear();
            moveTimeline.clear();
            pendingNotices.clear();
            noticedMoves = 0;
            intervalNext = 0;
            latencyNext = 0;
            frames = 0;
            moves = 0;
            moveOwed = false;
            haveFrame = false;
            seenUploads = uploads;
            active = true;
        }

        void notePenUp(quint64 hostTexelsChanged)
        {
            penUp = true;
            havePatchFrame = false;
            haveDeviceFrame = false;
            haveHostFrame = false;
            haveChangedHostFrame = false;
            haveFinalFrame = false;
            shownFinalSequence = 0;
            haveLaidFrame = false;
            haveArrival = false;
            arrivalStartedFrame = false;
            hostTexelsChangedAtPenUp = hostTexelsChanged;
            seenHostTexelsChanged = hostTexelsChanged;
            penUpAt = Clock::now();
            phaseAtPenUp = TexturePaintBase::getPaintPhaseStats();
        }

        void notePaint(double ms)
        {
            if (penUp) {
                ++penUpPaints;
                penUpPaintMaxMs = std::max(penUpPaintMaxMs, ms);
                penUpPaintTotalMs += ms;
            } else if (active) {
                ++strokePaints;
                strokePaintMaxMs = std::max(strokePaintMaxMs, ms);
            }
        }

        /*
         * What a live paint delivery's notice found on the main thread in the stroke: it started the
         * frame, or a frame was rendering, on the GPU, finished and not yet shown, or startBackgroundFrame()
         * refused for another reason.
         */
        enum ArrivalOutcome {
            eArrivalStarted,
            eArrivalRunning,
            eArrivalInFlight,
            eArrivalReady,
            eArrivalRefused,
            eArrivalOutcomes
        };
        std::array<quint64, eArrivalOutcomes> arrivals {};

        void noteArrivalOutcome(ArrivalOutcome outcome)
        {
            if (active) {
                ++arrivals[outcome];
            }
        }

        void noteNotice(Clock::time_point at)
        {
            if (!active) {
                return;
            }
            for (size_t i = noticedMoves; i < pendingNotices.size(); ++i) {
                pendingNotices[i] = at;
            }
            noticedMoves = pendingNotices.size();
        }

        void noteArrival(bool startedFrame)
        {
            if (!penUp) {
                return;
            }
            lastArrival = Clock::now();
            haveArrival = true;
            arrivalStartedFrame = startedFrame;
        }

        // inputAt is when the move came, before the node took it.
        void noteMove(Clock::time_point inputAt)
        {
            if (!active) {
                return;
            }
            ++moves;
            if (pendingMoves.size() + moveLatencies.size() < kStrokeSamples) {
                pendingMoves.push_back(inputAt);
                pendingNotices.push_back(Clock::time_point());
            }
            if (!moveOwed) {
                moveOwed = true;
                oldestMove = inputAt;
            }
        }

        static quint64 nsOf(Clock::time_point at)
        {
            return quint64(std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count());
        }

        // The live paint of the frame composed last, kept for composes that show no new frame.
        SceneViewportRenderer::LiveStamp lastStamp;

        /*
         * A paint shows live, the live paint of the frame it shows. A move, and the pen-down, count
         * as shown only by the first frame whose paint began reading the stroke after the input
         * came: a frame bringing a paint laid from earlier input does not show them. Without any
         * such moment, as when no delivery was laid on the device, a frame carrying patches shows
         * every input before it. A frame counts as shown at shownAt, when the swap that put it on
         * the window returned.
         */
        void noteFrame(const SceneViewportRenderer::LiveStamp& live,
                       const FrameTimes* times,
                       Clock::time_point shownAt)
        {
            const quint64 uploads = live.uploads;
            const quint64 deviceDeliveries = live.deviceDeliveries;
            const quint64 hostDeliveries = live.hostDeliveries;
            const quint64 strokeDeliveries = live.strokeDeliveries;
            const quint64 hostTexelsChanged = live.hostTexelsChanged;
            const quint64 finalSequence = live.finalSequence;
            const quint64 laidDeliveries = live.laidDeliveries;
            if (penUp && (finalSequence != seenFinalSequence)) {
                finalFrame = shownAt;
                shownFinalSequence = finalSequence;
                haveFinalFrame = true;
            }
            seenFinalSequence = finalSequence;
            if (penUp && (laidDeliveries != seenLaidDeliveries)) {
                lastLaidFrame = shownAt;
                haveLaidFrame = true;
            }
            seenLaidDeliveries = laidDeliveries;
            const bool carried = (uploads != seenUploads);
            seenUploads = uploads;
            const bool ofStroke = (strokeDeliveries != seenStrokeDeliveries);
            seenStrokeDeliveries = strokeDeliveries;
            if (penUp && (hostTexelsChanged != seenHostTexelsChanged)) {
                lastChangedHostFrame = shownAt;
                haveChangedHostFrame = true;
            }
            seenHostTexelsChanged = hostTexelsChanged;
            const bool device = (deviceDeliveries != seenDeviceDeliveries);
            const bool host = (hostDeliveries != seenHostDeliveries);
            seenDeviceDeliveries = deviceDeliveries;
            seenHostDeliveries = hostDeliveries;
            if (penUp && device) {
                lastDeviceFrame = shownAt;
                haveDeviceFrame = true;
            }
            if (penUp && host) {
                lastHostFrame = shownAt;
                haveHostFrame = true;
            }
            const quint64 laidFrom = (live.laidFromNs > laidFromAtBegin) ? live.laidFromNs : 0;
            const auto shows = [laidFrom](Clock::time_point inputAt) { return !laidFrom || (nsOf(inputAt) <= laidFrom); };
            if (begun && !haveFirstFrame && carried && ofStroke && shows(penDownAt)) {
                firstPatchFrame = shownAt;
                haveFirstFrame = true;
            }
            if (penUp && carried) {
                lastPatchFrame = shownAt;
                havePatchFrame = true;
            }
            if (!active || !carried) {
                return;
            }
            const Clock::time_point now = shownAt;
            ++frames;
            if (haveFrame) {
                push(intervals, intervalNext, std::chrono::duration<double, std::milli>(now - lastFrame).count());
            }
            lastFrame = now;
            haveFrame = true;
            // In input order, so the moves shown are a prefix.
            size_t shown = 0;
            while ((shown < pendingMoves.size()) && shows(pendingMoves[shown])) {
                const Clock::time_point move = pendingMoves[shown];
                const auto after = [move](Clock::time_point at) {
                    return (at == Clock::time_point()) ? std::numeric_limits<double>::quiet_NaN() : std::chrono::duration<double, std::milli>(at - move).count();
                };
                const double shownMs = std::chrono::duration<double, std::milli>(now - move).count();
                moveLatencies.push_back(shownMs);
                const FrameTimes frame = times ? *times : FrameTimes();
                moveTimeline.push_back(MoveTimes { after(pendingNotices[shown]), after(frame.postedAt), after(frame.renderedAt), after(frame.readyAt), shownMs });
                ++shown;
            }
            pendingMoves.erase(pendingMoves.begin(), pendingMoves.begin() + shown);
            pendingNotices.erase(pendingNotices.begin(), pendingNotices.begin() + shown);
            noticedMoves -= std::min(noticedMoves, shown);
            if (moveOwed && shows(oldestMove)) {
                push(latencies, latencyNext, std::chrono::duration<double, std::milli>(now - oldestMove).count());
                moveOwed = false;
                if (!pendingMoves.empty()) {
                    moveOwed = true;
                    oldestMove = pendingMoves.front();
                }
            }
        }

        // The p-th percentile (0..1, nearest rank) of the samples, or null when there are none.
        static QVariant percentile(std::vector<double> samples, double p)
        {
            if (samples.empty()) {
                return QVariant();
            }
            std::sort(samples.begin(), samples.end());
            const size_t rank = static_cast<size_t>(std::ceil(p * static_cast<double>(samples.size())));

            return samples[std::min(samples.size() - 1, rank > 0 ? rank - 1 : 0)];
        }
    } strokeTiming;

    // Painting the GeoAttribPaint node named by its provider.
    std::unique_ptr<GeoAttribPaintTool> attribPaint;

    // What widget looks through, for the attribute paint tool.
    GeoAttribPaintTool::ViewState attribPaintView(const QWidget* widget)
    {
        GeoAttribPaintTool::ViewState view;
        const qreal dpr = widget->devicePixelRatio();
        view.devicePixelRatio = dpr;
        view.width = std::max(1, widget->width());
        view.height = std::max(1, widget->height());
        view.pixelWidth = std::max(1, int(widget->width() * dpr));
        view.pixelHeight = std::max(1, int(widget->height() * dpr));
        SceneViewportRenderer::CameraPose pose;
        if (!renderer.getViewPose(view.pixelWidth, view.pixelHeight, &pose)) {
            return view;
        }
        std::copy(pose.cameraToWorld, pose.cameraToWorld + 16, view.camera.cameraToWorld);
        view.camera.viewHeight = pose.viewHeight;
        view.camera.aspect = pose.aspect;
        view.camera.orthographic = pose.orthographic;
        view.camera.nearClip = pose.nearClip;
        view.camera.farClip = pose.farClip;
        view.valid = true;

        return view;
    }

    // The geometry the view shows, which Paint on Displayed Node paints through.
    GeoDetailConstPtr attribPaintDisplayed() const
    {
        const std::shared_ptr<const GeoUsdConvert> convert = geoDisplay ? geoDisplay->componentConvert() : std::shared_ptr<const GeoUsdConvert>();

        return convert ? convert->detail() : GeoDetailConstPtr();
    }

    // A session's strokes over its view, as painted through camera.
    struct PaintOverlay {
        RotoLayerWPtr session;
        QImage image;
        SceneRaster::ExplicitCamera camera;
        // What image was converted from, which the next refresh updates only where strokes changed.
        std::shared_ptr<TexturePaintBase::SessionBufferCache> cache;
    };
    std::vector<PaintOverlay> paintOverlays;
    // One session of a refresh: rendered on the worker when render is set, else, or when the
    // render fails, the fallback it had.
    struct PaintJobEntry {
        RotoLayerWPtr session;
        NodeWPtr viewNode;
        bool render = false;
        bool hasFallback = false;
        PaintOverlay fallback;
        SceneRaster::ExplicitCamera camera;
        std::shared_ptr<TexturePaintBase::SessionBufferCache> cache;
        // The whole overlay, when the render rewrote all of it.
        QImage image;
        // Else the part of it that changed, its top-left corner at patchAt; unchanged when nothing did.
        QImage patch;
        QPoint patchAt;
        bool unchanged = false;
    };
    // What the preview of a paint-through input is rendered from: requests alike give the same image.
    struct ThroughRequest {
        int input = -1;
        PaintThrough::ProjectionEnum mode = PaintThrough::eProjectionViewport;
        SceneRaster::ExplicitCamera camera;
        int width = 0;
        int height = 0;
        double time = 0.;
        PaintThrough::Placement placement;
        int fitMode = 0;
        std::string cameraPath;
        std::string primPattern;
        U64 imageMarks = 0;
        U64 sceneMarks = 0;
    };
    // A Viewport-projection preview only depends on the view's aspect, a Camera-projection one on the whole camera.
    static bool sameThroughCamera(const ThroughRequest& a,
                                  const ThroughRequest& b)
    {
        if ((a.mode != b.mode) || (a.width != b.width) || (a.height != b.height) || (a.camera.aspect != b.camera.aspect)) {
            return false;
        }
        if (a.mode == PaintThrough::eProjectionViewport) {
            return true;
        }

        return std::equal(a.camera.cameraToWorld, a.camera.cameraToWorld + 16, b.camera.cameraToWorld) && (a.camera.viewHeight == b.camera.viewHeight)
            && (a.camera.orthographic == b.camera.orthographic) && (a.camera.nearClip == b.camera.nearClip) && (a.camera.farClip == b.camera.farClip);
    }
    static bool sameThroughRequest(const ThroughRequest& a,
                                   const ThroughRequest& b)
    {
        const bool samePlacement = (a.placement.translate[0] == b.placement.translate[0]) && (a.placement.translate[1] == b.placement.translate[1])
            && (a.placement.rotateDegrees == b.placement.rotateDegrees) && (a.placement.scale[0] == b.placement.scale[0])
            && (a.placement.scale[1] == b.placement.scale[1]);

        return (a.input == b.input) && sameThroughCamera(a, b) && (a.time == b.time) && samePlacement && (a.fitMode == b.fitMode) && (a.cameraPath == b.cameraPath)
            && (a.primPattern == b.primPattern) && (a.imageMarks == b.imageMarks) && (a.sceneMarks == b.sceneMarks);
    }
    static SceneRaster::ExplicitCamera explicitCamera(const SceneViewportRenderer::CameraPose& pose)
    {
        SceneRaster::ExplicitCamera camera;

        std::copy(pose.cameraToWorld, pose.cameraToWorld + 16, camera.cameraToWorld);
        camera.viewHeight = pose.viewHeight;
        camera.aspect = pose.aspect;
        camera.orthographic = pose.orthographic;
        camera.nearClip = pose.nearClip;
        camera.farClip = pose.farClip;

        return camera;
    }
    // The request for the preview of effect's active paint-through input in a width x height view
    // seen as pose; false when no input is active.
    bool makeThroughRequest(TexturePaintBase* effect,
                            const SceneViewportRenderer::CameraPose& pose,
                            int width,
                            int height,
                            ThroughRequest* request) const
    {
        const int input = effect->getActivePaintThroughInput();
        if ((input < 0) || (width <= 0) || (height <= 0)) {
            return false;
        }
        const PaintThrough::Knobs knobs = effect->getPaintThroughKnobs(input);
        request->input = input;
        request->mode = knobs.getProjection();
        request->camera = explicitCamera(pose);
        request->width = width;
        request->height = height;
        request->time = frame;
        request->placement = knobs.getPlacement(frame);
        request->fitMode = (int)knobs.getFitMode();
        request->cameraPath = (request->mode == PaintThrough::eProjectionCamera) ? knobs.camera.getPath() : std::string();
        request->primPattern = (request->mode == PaintThrough::eProjectionCamera) ? effect->getPrimPatternExpression() : std::string();
        const NodePtr image = effect->getNode()->getInput(input);
        request->imageMarks = image ? image->getHashMarkCount() : 0;
        const NodePtr scene = (request->mode == PaintThrough::eProjectionCamera) ? effect->getNode()->getInput(0) : NodePtr();
        request->sceneMarks = scene ? scene->getHashMarkCount() : 0;

        return true;
    }
    struct ThroughPreview {
        ThroughRequest request;
        QImage image;
        // The input's width over its height; 0 when it could not be read.
        double inputAspect = 0.;
    };
    // The preview drawn, its request's input -1 when there is none.
    ThroughPreview throughPreview;
    // The handle dragged, the input and frame it places, and the placements at the press and now.
    PaintThroughHandles::HandleEnum throughHandle = PaintThroughHandles::eHandleNone;
    NodeWPtr throughNode;
    int throughInput = -1;
    double throughTime = 0.;
    PaintThroughHandles::View throughView;
    QPointF throughPressPos;
    PaintThrough::Placement throughPressPlacement;
    PaintThrough::Placement throughDragPlacement;
    bool throughMoved = false;
    // The Screen handle of effect's active input under pos in a width x height view, with what
    // dragging it needs; eHandleNone when the input is not placed on screen or its preview has not
    // told its aspect yet.
    PaintThroughHandles::HandleEnum hitThroughHandle(TexturePaintBase* effect,
                                                     const QPointF& pos,
                                                     int width,
                                                     int height,
                                                     int* input,
                                                     PaintThroughHandles::View* view,
                                                     PaintThrough::Placement* placement) const
    {
        *input = effect->getActivePaintThroughInput();
        if ((*input < 0) || (throughPreview.request.input != *input) || !(throughPreview.inputAspect > 0.)) {
            return PaintThroughHandles::eHandleNone;
        }
        const PaintThrough::Knobs knobs = effect->getPaintThroughKnobs(*input);
        if (knobs.getProjection() != PaintThrough::eProjectionViewport) {
            return PaintThroughHandles::eHandleNone;
        }
        view->inputAspect = throughPreview.inputAspect;
        view->width = width;
        view->height = height;
        *placement = knobs.getPlacement(frame);

        return PaintThroughHandles::hitTest(*placement, *view, pos.x(), pos.y());
    }

    // One refresh: the sessions, and the preview of a paint-through input when renderThrough.
    struct PaintJob {
        std::vector<PaintJobEntry> sessions;
        bool renderThrough = false;
        // The viewport whose own preview view the worker renders.
        const void* throughOwner = nullptr;
        bool throughRendered = false;
        bool throughAborted = false;
        ThroughPreview through;
    };
    // The worker's part of a refresh's preview: renders it and reads its input's aspect.
    static void renderThroughPreview(const NodeWPtr& weakNode,
                                     const AbortableRenderInfoPtr& abortInfo,
                                     const AbortableRenderInfoPtr& throughAbort,
                                     PaintJob* job);
    // Replaces the overlays with a refresh's results.
    void applyPaintJob(PaintJob* job)
    {
        if (job->renderThrough) {
            if (job->throughRendered) {
                throughPreview = std::move(job->through);
            } else if (!job->throughAborted) {
                // Kept under the request, so a preview that cannot render is not asked for again until something changes.
                throughPreview = ThroughPreview();
                throughPreview.request = job->through.request;
            }
        }
        std::vector<PaintOverlay> overlays;
        for (PaintJobEntry& entry : job->sessions) {
            if (entry.render && !entry.image.isNull()) {
                PaintOverlay overlay;
                overlay.session = entry.session;
                overlay.camera = entry.camera;
                overlay.image = std::move(entry.image);
                overlay.cache = entry.cache;
                overlays.push_back(std::move(overlay));
            } else if (entry.render && entry.hasFallback && (!entry.patch.isNull() || entry.unchanged)) {
                PaintOverlay overlay = takeOverlay(&entry);
                overlay.camera = entry.camera;
                if (!entry.patch.isNull() && !pastePatch(entry.patch, entry.patchAt, &overlay.image)) {
                    // The image no longer matches the buffer it was converted from.
                    if (overlay.cache) {
                        overlay.cache->reset();
                    }
                }
                overlays.push_back(std::move(overlay));
            } else if (entry.hasFallback) {
                overlays.push_back(std::move(entry.fallback));
            }
        }
        paintOverlays.swap(overlays);
    }
    /**
     * The overlay entry falls back to, its image taken from paintOverlays rather than shared with
     * it, so that pasting a patch into it writes in place instead of copying it all first.
     **/
    PaintOverlay takeOverlay(PaintJobEntry* entry)
    {
        PaintOverlay overlay = std::move(entry->fallback);
        const RotoLayerPtr session = overlay.session.lock();
        for (PaintOverlay& shown : paintOverlays) {
            if (session && (shown.session.lock() == session) && (shown.image.cacheKey() == overlay.image.cacheKey())) {
                overlay.image = QImage();
                overlay.image.swap(shown.image);
                break;
            }
        }

        return overlay;
    }
    static bool pastePatch(const QImage& patch,
                           const QPoint& at,
                           QImage* image)
    {
        if ((image->format() != patch.format()) || !image->rect().contains(QRect(at, patch.size()))) {
            return false;
        }
        const int bytes = patch.width() * 4;
        for (int y = 0; y < patch.height(); ++y) {
            std::memcpy(image->scanLine(at.y() + y) + (std::size_t)at.x() * 4, patch.constScanLine(y), (std::size_t)bytes);
        }

        return true;
    }
    // At most one refresh renders at a time; those asked for meanwhile coalesce into one that runs when it ends,
    // from the state then. A running render is only aborted when the painted node changes or the viewport closes:
    // aborting it for each newer request would starve a stroke whose render outlasts the refresh interval.
    QFutureWatcher<PaintJob>* paintJobWatcher = nullptr;
    bool paintJobRunning = false;
    bool paintJobAgain = false;
    AbortableRenderInfoPtr paintJobAbort;
    // The preview the running refresh renders, aborted on its own when the view leaves its camera.
    bool throughJobRunning = false;
    ThroughRequest throughJobRequest;
    AbortableRenderInfoPtr throughJobAbort;
    void abortPaintJob()
    {
        if (paintJobAbort) {
            paintJobAbort->setAborted();
        }
        if (throughJobAbort) {
            throughJobAbort->setAborted();
        }
    }
    // Bumped when the painted node changes, so a refresh of the previous one is dropped.
    unsigned paintEpoch = 0;
    unsigned paintJobEpoch = 0;
    // The node whose baker paintGL() is connected to.
    NodeWPtr paintHostNode;
    std::vector<QMetaObject::Connection> paintConnections;
    QTimer* paintRefreshTimer = nullptr;
    // What maybePreparePaint() last asked a node to ready, and the wait for a moved camera to stop.
    NodeWPtr prepareNode;
    int prepareTool = -1;
    SceneRaster::ExplicitCamera prepareCamera;
    QTimer* prepareCameraTimer = nullptr;
    // Until the prepared scene is shown: the preparation it waits for, whether this view was asked to
    // warm its live paint for it, and when the view first saw its work done.
    QTimer* prepareShownTimer = nullptr;
    quint64 prepareShownGeneration = 0;
    bool prepareWarmAsked = false;
    quint64 prepareDoneSeenNs = 0;
    QPointF cursorPos;
    bool cursorInside = false;
    double bakeFraction = 0.;
    QString bakeLabel;
    // The node transformNodeProvider named at the last paint, which the bars were told of.
    const Node* shownHandleNode = nullptr;
    // The drag of a transform handle under way: the handle, the node whose op it moves (null
    // for the widget on the selection), and the last change it made. The renderer draws the
    // change as a preview; the release writes it once.
    int handle = SceneGizmo::kNoHandle;
    NodeWPtr handleNode;
    SceneTransform::Change handleChange;
    bool handleChanged = false;
    std::shared_ptr<SceneTransformTarget> transformTarget;
    SceneTransformRecorder transformRecorder;
    // Edited pivots of targets with no pivot knob, by target node and prim path, in the prim's
    // own space. A target with a pivot knob keeps its edited pivot in the knob instead.
    struct EditedPivot {
        NodeWPtr node;
        GfVec3d local = GfVec3d(0.);
    };
    std::map<std::pair<const Node*, std::string>, EditedPivot> editedPivots;
    // The target, or its pivot knob, may have changed since the renderer was given the pivot.
    bool editedPivotDirty = true;

    // Drops the pivots of deleted target nodes, whose addresses a new node may take.
    void dropDeadEditedPivots()
    {
        for (std::map<std::pair<const Node*, std::string>, EditedPivot>::iterator it = editedPivots.begin(); it != editedPivots.end();) {
            if (it->second.node.lock().get() != it->first.first) {
                it = editedPivots.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Keeps the pivot drag's result for its target, when the target has no pivot knob to hold it.
    void rememberEditedPivot(const SceneTransformDrag& drag)
    {
        editedPivotDirty = true;
        if (!transformTarget || drag.prims.empty()) {
            return;
        }
        dropDeadEditedPivots();
        bool hasKnob = false;
        double knobPivot[3];
        const NodePtr owner = transformTarget->findPivotOwner(drag, &hasKnob, knobPivot);
        if (!owner) {
            return;
        }
        const SceneTransformPrim& current = drag.prims.back();
        const std::pair<const Node*, std::string> key(owner.get(), current.path);
        if (hasKnob) {
            editedPivots.erase(key);

            return;
        }
        EditedPivot edited;
        edited.node = owner;
        edited.local = SceneTransformWidget::loadMatrix(current.world).GetInverse().Transform(GfVec3d(drag.pivot[0], drag.pivot[1], drag.pivot[2]));
        editedPivots[key] = edited;
    }

    // Gives the renderer the Edited pivot of the current prim's target, as it stands now.
    void refreshEditedPivot()
    {
        if (!editedPivotDirty || !transformTarget || (renderer.getTransformPivot() != SceneTransform::ePivotEdited) || renderer.isPivotTransformDrag()) {
            return;
        }
        SceneTransformDrag drag;
        bool busy = false;
        if (!renderer.getSelectionTransformPrims(frame, &drag, &busy) || drag.prims.empty()) {
            if (!busy) {
                renderer.clearEditedPivot();
                editedPivotDirty = false;
            }

            return;
        }
        editedPivotDirty = false;
        dropDeadEditedPivots();
        bool hasKnob = false;
        double knobPivot[3];
        const NodePtr owner = transformTarget->findPivotOwner(drag, &hasKnob, knobPivot);
        const SceneTransformPrim& current = drag.prims.back();
        if (hasKnob) {
            const GfVec3d local = SceneTransformWidget::loadMatrix(current.world).GetInverse().Transform(GfVec3d(knobPivot[0], knobPivot[1], knobPivot[2]));
            const double values[3] = { local[0], local[1], local[2] };
            renderer.setEditedPivot(current.path, values);

            return;
        }
        const std::map<std::pair<const Node*, std::string>, EditedPivot>::const_iterator found = owner ? editedPivots.find(std::make_pair((const Node*)owner.get(), current.path)) : editedPivots.end();
        if (found == editedPivots.end()) {
            renderer.clearEditedPivot();

            return;
        }
        const double values[3] = { found->second.local[0], found->second.local[1], found->second.local[2] };
        renderer.setEditedPivot(current.path, values);
    }
    // A drag of picked components, made on handleNode's GeoEdit: its edits before the drag, the
    // geometry shown then and what the picked components drag in it.
    std::string componentBaseText;
    GeoEditData componentBase;
    GeoDetailConstPtr componentDetail;
    // The pieces the drag moves, each in its own frame, and the frame the handles had.
    std::vector<GeoEditIsland> componentIslands;
    // For a Peak drag, each island's GeoEdit::peakNormals(), as they would cost each write.
    std::vector<std::vector<std::array<double, 3>>> componentPeakNormals;
    SceneGizmo::Frame componentHandleFrame;
    QTimer* componentWriteTimer = nullptr;
    // The pieces last found for the picked components, worked out again only when what they
    // come from changes, as each paint asks for them.
    GeoDetailConstPtr islandsDetail;
    GeoComponentSelection islandsSelection;
    GeoComponentSelection islandsLead;
    GeoEditOptions islandsOptions;
    std::vector<GeoEditIsland> islandsCache;
    // The viewed GeoEdit whose components the view picks: its drag options repaint the view as
    // they change, and its Transform Space is what the view's Space menu shows and sets.
    NodeWPtr optionsNode;
    std::vector<QMetaObject::Connection> optionConnections;
    // The geometry node handle shown: its node (the viewed node while dragging creates a
    // GeoTransform), the handle, and the last reason none is shown, told once.
    NodeWPtr geoHandleNode;
    GeoNodeHandle geoHandle;
    // The pivot move that puts geoHandle on the picked components, written with a drag of it.
    std::vector<GeoHandleKnobValue> geoHandleRecentre;
    bool geoHandleCreates = false;
    QString geoHandleProblem;
    GeoHandleResolution geoHandleResolution;
    // A drag of it: the handle and every knob dimension it binds as they were at the press, and
    // for a GeoTransform yet to be created, the geometry and selection its group comes from.
    GeoNodeHandle geoDragHandle;
    std::vector<GeoHandleKnobValue> geoDragRecentre;
    std::vector<SceneKnobEdit> geoDragEdits;
    bool geoDragWritten = false;
    bool geoDragCreates = false;
    GeoDetailConstPtr geoDragDetail;
    GeoComponentSelection geoDragSelection;
    // The last edits text read, decoded, as each paint looks at it.
    std::string componentCacheText;
    GeoEditData componentCache;
    bool componentCacheValid = true;
    // Drops a preview whose written drag never reaches the scene shown, as when the node written
    // is not in the viewed branch. Long, since a heavy graph may take a while to evaluate before
    // it requests the scene with the drag.
    QTimer* previewTimer = nullptr;
    // While a written drag's preview is shown: the last request made before the write, so any
    // result for a later one ends the preview.
    bool previewAwaitsSync = false;
    U64 previewSerial = 0;

    std::function<NodePtr()> viewedNodeProvider;
    // The Viewer node holding the polygon budget knobs, and what runs an edit of them.
    std::function<NodePtr()> budgetNodeProvider;
    std::function<void(const QString&, const std::function<void()>&)> budgetEdit;
    // Restarted by each frame from a new camera; the budget is solved when it runs out.
    QTimer* cameraIdleTimer = nullptr;
    unsigned long long seenFrameCamera = 0;
    SceneViewport::SelectionActions selectionActions;
    std::function<NodePtr(const std::string&)> cameraNodeProvider;
    QPointer<UndoHistory> undoHistory;

    // Whether navigating through a stage camera moves its node, and why the last try could not.
    bool lockView = false;
    QString lockMessage;
    QString armedPick;

    // A move of the locked camera under way. Its node's ops are taken to be the outermost of the
    // prim's, with the camera at world = inner * local * parentToWorld (row vectors), local being
    // the ops the knobs make; world is moved and local solved back from it. As the mouse moves,
    // the renderer draws the camera at world; the end of the move writes the knobs once, as one
    // undo step. Editing the knobs on every event would evaluate the graph and resync the stage
    // each time, and the view would only move as fast as that round trip.
    struct CameraLock {
        bool active = false;
        // The move found no node to edit: the rest of the gesture does nothing.
        bool refused = false;
        NodeWPtr node;
        KnobDoubleWPtr translate;
        KnobDoubleWPtr rotate;
        double frame = 0.;
        // Translate x, y, z then rotate x, y, z: before the move, now, whether the dimension
        // is animated and whether it had a key at frame.
        double oldValues[6] = { 0., 0., 0., 0., 0., 0. };
        double newValues[6] = { 0., 0., 0., 0., 0., 0. };
        bool animated[6] = { false, false, false, false, false, false };
        bool hadKey[6] = { false, false, false, false, false, false };
        GfVec3d scale = GfVec3d(1.);
        SceneRotateOrderEnum rotateOrder = eSceneRotateOrderXYZ;
        GfMatrix4d innerInverse = GfMatrix4d(1.);
        GfMatrix4d parentInverse = GfMatrix4d(1.);
        GfMatrix4d world = GfMatrix4d(1.);
        double pivotDepth = 1.;
        double viewHeight = 1.;
        bool orthographic = false;
    };
    CameraLock cameraLock;

    // After a move is written, the renderer keeps drawing the camera where the move left it until
    // a scene requested after the write is synced: the last request made before it.
    bool lockedMoveAwaitsSync = false;
    U64 lockedMoveSerial = 0;

    // The child each parent's last Parent walk came from, which Child walks back to.
    QHash<QString, QString> pickwalkChildren;

    // Ends a run of wheel steps on the locked camera, once the wheel rests, as one move.
    QTimer* wheelMoveTimer = nullptr;

    USDEditTransform* getTransformNode(NodePtr* node) const
    {
        *node = transformNodeProvider ? transformNodeProvider() : NodePtr();
        if (!*node) {
            return nullptr;
        }

        return dynamic_cast<USDEditTransform*>((*node)->getEffectInstance().get());
    }

    TexturePaintBase* getPaintNode(NodePtr* node) const
    {
        *node = paintNodeProvider ? paintNodeProvider() : NodePtr();
        if (!*node) {
            return nullptr;
        }

        return dynamic_cast<TexturePaintBase*>((*node)->getEffectInstance().get());
    }

    /**
     * @brief The GeoEdit the view shows, while components are picked on geometry its edits
     * apply to: its node, edits knob and decoded edits, the geometry shown and what the picked
     * components drag in it. False when there is nothing to drag, and when the edits were made
     * on other counts, as a drag could only add to edits the node skips.
     **/
    bool findComponentEdit(NodePtr* node,
                           KnobStringPtr* knob,
                           GeoEditData* data,
                           GeoDetailConstPtr* detail,
                           GeoEditTargets* targets)
    {
        if (!geometryContext || (geoPickMode == eGeoComponentObjects) || componentSelection.empty() || !viewedNodeProvider) {
            return false;
        }
        *node = viewedNodeProvider();
        GeoEdit* effect = *node ? dynamic_cast<GeoEdit*>((*node)->getEffectInstance().get()) : nullptr;
        *knob = effect ? effect->getEditsKnob() : KnobStringPtr();
        const std::shared_ptr<const GeoUsdConvert> convert = geoDisplay->componentConvert();
        *detail = convert ? convert->detail() : GeoDetailConstPtr();
        if (!*knob || !*detail) {
            return false;
        }
        const std::string text = (*knob)->getValue();
        if (text != componentCacheText) {
            std::string error;
            componentCacheText = text;
            componentCacheValid = GeoEditData::decode(text, &componentCache, &error);
        }
        if (!componentCacheValid || !componentCache.matches(**detail)) {
            return false;
        }
        *data = componentCache;
        *targets = GeoEdit::targets(**detail, componentSelection);

        return !targets->empty();
    }

    const std::vector<GeoEditIsland>& findIslands(const GeoDetailConstPtr& detail,
                                                  const GeoEditOptions& options)
    {
        if ((detail != islandsDetail) || !(componentSelection == islandsSelection) || !(componentLead == islandsLead) || !(options == islandsOptions)) {
            islandsDetail = detail;
            islandsSelection = componentSelection;
            islandsLead = componentLead;
            islandsOptions = options;
            islandsCache = GeoEdit::islands(*detail, componentSelection, options, &componentLead);
        }

        return islandsCache;
    }

    static SceneGizmo::Frame toGizmoFrame(const GeoEditFrame& frame)
    {
        SceneGizmo::Frame out;
        out.origin = GfVec3d(frame.origin[0], frame.origin[1], frame.origin[2]);
        for (int i = 0; i < 3; ++i) {
            const GfVec3d axis(frame.axes[i][0], frame.axes[i][1], frame.axes[i][2]);
            out.axes[i] = axis;
            out.rotateAxes[i] = axis;
            out.scaleAxes[i] = axis;
        }

        return out;
    }

    // Repaints as the drag options of the GeoEdit shown change, as they move the handles.
    void watchOptions(const NodePtr& node,
                      SceneViewport* view)
    {
        if (node && (optionsNode.lock() == node)) {
            return;
        }
        for (const QMetaObject::Connection& connection : optionConnections) {
            QObject::disconnect(connection);
        }
        optionConnections.clear();
        optionsNode = node;
        const GeoEdit* effect = node ? dynamic_cast<const GeoEdit*>(node->getEffectInstance().get()) : nullptr;
        if (!effect) {
            return;
        }
        for (const KnobIPtr& knob : effect->getOptionKnobs()) {
            if (const std::shared_ptr<KnobSignalSlotHandler> handler = knob->getSignalSlotHandler()) {
                optionConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, view, [view](ViewSpec, int, int) {
                    view->_imp->showEditSpace(view);
                    view->update();
                }));
            }
        }
        showEditSpace(view);
    }

    // The viewed node when it is a GeoEdit and the view picks components.
    NodePtr viewedGeoEdit() const
    {
        if ((geoPickMode == eGeoComponentObjects) || !viewedNodeProvider) {
            return NodePtr();
        }
        const NodePtr node = viewedNodeProvider();

        return (node && dynamic_cast<const GeoEdit*>(node->getEffectInstance().get())) ? node : NodePtr();
    }

    KnobChoicePtr editSpaceKnob() const
    {
        const NodePtr node = optionsNode.lock();

        return node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoEditParamTransformSpace)) : KnobChoicePtr();
    }

    // Space shows World for a Global GeoEdit and Local for either Local Frame. A drag keeps the
    // space it started in.
    void showEditSpace(SceneViewport* view)
    {
        const KnobChoicePtr knob = editSpaceKnob();
        if (!knob || (handle != SceneGizmo::kNoHandle)) {
            return;
        }
        const int space = (knob->getValue() == (int)eGeoEditSpaceGlobal) ? SceneTransform::eSpaceWorld : SceneTransform::eSpaceLocal;
        if (renderer.getTransformSpace() == space) {
            return;
        }
        renderer.setTransformSpace(space);
        view->publishState();
        view->syncDisplayActions();
    }

    // The device pixel of a widget position.
    static GfVec2d toPixel(const QWidget* widget,
                           const QPoint& pos)
    {
        const qreal dpr = widget->devicePixelRatio();

        return GfVec2d((pos.x() + 0.5) * dpr, (pos.y() + 0.5) * dpr);
    }

    // Every layer open in the process, counted where a sync or a load round ends so a reader on the
    // main thread never walks the layer registry.
    std::atomic<qulonglong> loadedLayerCount { 0 };

    void countLoadedLayers()
    {
        loadedLayerCount = SdfLayer::GetLoadedLayers().size();
    }

    // The view the worker, the load thread, the render thread and the renderer's own threads post
    // to. They outlive it, joined by the scene teardown, so a post checks it is still there under
    // the mutex its destructor takes: a QPointer is no guard across threads.
    std::mutex viewMutex;
    SceneViewport* openView = nullptr;

    template <typename Fn>
    void postToView(Fn&& fn)
    {
        std::lock_guard<std::mutex> lock(viewMutex);
        if (openView) {
            QMetaObject::invokeMethod(openView, std::forward<Fn>(fn), Qt::QueuedConnection);
        }
    }

    bool isViewOpen()
    {
        std::lock_guard<std::mutex> lock(viewMutex);

        return openView != nullptr;
    }

    void closeView()
    {
        std::lock_guard<std::mutex> lock(viewMutex);
        openView = nullptr;
    }

    // The worker syncing the renderer's stage, and the latest payload waiting for it. A newer
    // request replaces one the worker has not taken yet.
    std::thread worker;
    std::mutex queueMutex;
    std::condition_variable queueChanged;
    bool quit = false;
    bool hasPending = false;
    ScenePayload pending;
    // The stage editor has edits of its own for the stage as it is; a pending sync makes them too.
    bool pendingStageEdit = false;

    // Has the worker author changed guides on the stage it keeps.
    void requestGuideEdit()
    {
        if (requestedPayload.isEmpty()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            pendingStageEdit = true;
        }
        queueChanged.notify_one();
    }
    // The live textures the pending payload shows at pendingFrame, which the worker renders
    // before it syncs: Hydra only reads them.
    LiveTextureSourceList pendingLiveTextures;
    double pendingFrame = 0.;
    double pendingFramesPerSecond = 0.;
    U64 pendingSerial = 0;
    SceneLoadSetPtr pendingLoadSet;
    SceneLoadReachPtr pendingReach;
    // Main thread: what the next requestSync()'s payload was evaluated for, and the last one's.
    SceneLoadSetPtr requestedLoadSet;
    SceneLoadReachPtr requestedReach;
    SceneLoadSetPtr sentLoadSet;
    SceneLoadReachPtr sentReach;

    // The draw rules of the scene the worker last matched, and how many times they changed; the
    // load thread matches them again after each load, so a pattern finds what the load brought.
    std::mutex drawRulesMutex;
    SceneDrawRules syncedDrawRules;
    U64 drawRulesGeneration = 0;
    // Under drawRulesMutex: what the rules of matchedRowsGeneration last matched, on the stage at
    // matchedRowsEditCount with matchedRowsLoadSet loaded. A match after loads walks only what
    // they changed.
    bool matchedRowsValid = false;
    SceneOps::SceneDrawRuleMatches matchedRows;
    U64 matchedRowsGeneration = 0;
    U64 matchedRowsEditCount = 0;
    SceneLoadSetPtr matchedRowsLoadSet;
    // The worker's matches, numbered, so that a sync knows which match its first frame waits on.
    std::atomic<U64> matchesIssued { 0 };
    // Main thread: the policy last put in the draw states, and the generation it was matched for.
    SceneDrawStates::PolicyStates appliedPolicy;
    U64 appliedDrawRulesGeneration = 0;
    // Main thread: the last of the worker's matches handed over, and the one frames leave the stage
    // out for, 0 for none. Only the first sync of a newly viewed node holds the stage, as it has no
    // policy before to draw with; policyHoldTimer bounds the hold.
    U64 appliedMatch = 0;
    U64 heldMatch = 0;
    QTimer* policyHoldTimer = nullptr;
    // Main thread: the last of the worker's matches cancelled before handing over a policy, and the
    // first request whose draw rules or stack may call for a match, 0 for none.
    U64 droppedMatch = 0;
    U64 policyRequestSerial = 0;
    // The load thread's rounds, each a batch and the match after it, taken and handed over to the
    // main thread: the stage counts no loads outstanding during that match, which may ask for more.
    std::atomic<U64> loadRoundsTaken { 0 };
    U64 loadRoundsServiced = 0;
    // Main thread: the node the last setScene() showed, and the first request made for a node newly
    // viewed while no sync of it has come back, 0 for none.
    NodeWPtr sceneNode;
    U64 newNodeSerial = 0;
    // Main thread: draw state edits that wait for the policy of a graph edit made with them, so that
    // one frame shows both, and the first sync serial and rules generation whose match runs them.
    std::vector<std::function<void()>> policyEdits;
    U64 policyEditsSerial = 0;
    U64 policyEditsGeneration = 0;
    QTimer* policyEditsTimer = nullptr;

    // Main thread: whether frames leave the stage out until the graph policy is in the draw states.
    bool policyHeld() const
    {
        return (heldMatch != 0) && ((appliedMatch < heldMatch) || (drawStates && (drawStates->getOutstandingCount() > 0)));
    }

    /**
     * @brief Any thread but the main one: matches rules on the stage shown and hands the policy to
     * view, with matchId, 0 for none, and the serial of the sync matched for, 0 for a match after
     * loads. False, handing nothing, once cancelled turns true. After loads, a match of the
     * generation last matched on the same stack walks only the subtrees whose loads changed since.
     **/
    bool matchDrawRules(SceneViewport* view,
                        const SceneDrawRules& rules,
                        U64 generation,
                        U64 matchId,
                        U64 serial,
                        const std::function<bool()>& cancelled,
                        bool afterLoads)
    {
        SceneOps::SceneDrawRuleMatches matches;
        bool cached = false;
        U64 cachedEditCount = 0;
        SceneLoadSetPtr cachedLoadSet;
        if (afterLoads) {
            std::lock_guard<std::mutex> lock(drawRulesMutex);
            if (matchedRowsValid && (matchedRowsGeneration == generation)) {
                matches = matchedRows;
                cachedEditCount = matchedRowsEditCount;
                cachedLoadSet = matchedRowsLoadSet;
                cached = true;
            }
        }
        bool matched = true;
        U64 editCount = 0;
        SceneLoadSetPtr loadSet;
        renderer.readStage([&](const SceneStage* stage) {
            const UsdStageRefPtr usdStage = stage ? stage->getStage() : UsdStageRefPtr();
            if (stage) {
                editCount = stage->getEditCount();
                loadSet = stage->getLoadSet();
            }
            if (cached && stage && (editCount == cachedEditCount)) {
                matched = SceneOps::rematchDrawRulesUnder(usdStage, rules, SceneLoadSet::getChangedPaths(cachedLoadSet.get(), loadSet.get()), &matches, cancelled);
            } else {
                matched = SceneOps::matchDrawRules(usdStage, rules, &matches, cancelled);
            }
        });
        if (!matched) {
            if (matchId != 0) {
                postToView([view, matchId]() { view->onDrawRulesMatchDropped(matchId); });
            }

            return false;
        }
        SceneDrawStates::PolicyStates policy;
        SceneOps::getDrawRulePolicy(rules, matches, &policy);
        {
            std::lock_guard<std::mutex> lock(drawRulesMutex);
            if (!matchedRowsValid || (generation > matchedRowsGeneration) || ((generation == matchedRowsGeneration) && (editCount >= matchedRowsEditCount))) {
                matchedRowsValid = true;
                matchedRows.swap(matches);
                matchedRowsGeneration = generation;
                matchedRowsEditCount = editCount;
                matchedRowsLoadSet = loadSet;
            }
        }
        // Dropped by Qt if the widget is gone by then.
        postToView([view, generation, matchId, serial, policy]() { view->onDrawRulesMatched(generation, matchId, serial, policy); });

        return true;
    }

    // Worker: publishes rules for the load thread, as a new generation when they changed.
    U64 publishDrawRules(const SceneDrawRules& rules)
    {
        std::lock_guard<std::mutex> lock(drawRulesMutex);
        if (rules != syncedDrawRules) {
            syncedDrawRules = rules;
            ++drawRulesGeneration;
        }

        return drawRulesGeneration;
    }

    // Main thread: the last request made, the last one synced, and the error the last request
    // shows once synced. A request whose payload shows live textures leaves the renderer at the
    // frame it had until the worker has rendered them, so Hydra never asks for one not stored.
    U64 requestedSerial = 0;
    U64 syncedSerial = 0;
    // When the oldest unsynced request was made, the sync count, and the last sync's duration.
    QElapsedTimer syncTimer;
    qulonglong syncCount = 0;
    qint64 lastSyncMs = 0;
    // A framing the worker has yet to take, newest only; the ids it was asked for and last answered.
    U64 pendingFramingId = 0;
    std::vector<std::string> pendingFramingSelection;
    U64 framingRequested = 0;
    U64 framingDone = 0;
    // The worker has yet to find where a newly looked-through stage camera turns about.
    bool pendingPivot = false;
    // A new engine reads each texture once and caches a fallback for one the store lacks under a
    // URI that does not change, so after the store was emptied it draws nothing until this sync.
    U64 paintHeldUntilSerial = 0;
    QString requestedError;
    QStringList hudMessages;
    QString renderCameraPath;
    ScenePayload requestedPayload;
    bool requestedLiveTextures = false;
    const std::shared_ptr<GeoDisplay> geoDisplay = std::make_shared<GeoDisplay>();
    GeoComponentEnum geoPickMode = eGeoComponentObjects;
    bool geometryContext = false;
    QList<QAction*> transformToolActions;
    QList<QAction*> transformSpaceActions;
    QList<QAction*> transformPivotActions;
    // Pivot Mode, Persistent Handle and Detached Handle.
    QList<QAction*> transformOptionActions;
    // Shown over the view for a moment, such as why K keyed nothing.
    QString transformMessage;
    QTimer* transformMessageTimer = nullptr;
    QList<QAction*> drawModeActions;
    QList<QAction*> purposeActions;
    QList<QAction*> lightingActions;
    QAction* showGridAction = nullptr;
    // Snapping, then its Grid and Increments modes.
    QList<QAction*> snapActions;
    // The display state displayStateChanged() last announced.
    QString displaySnapshot;
    std::function<void(QMenu*)> contextMenuExtender;
    int displayHighlightCount = 0;
    GeoComponentSelection componentSelection;
    // The components picked last, whose piece the handles of a drag by piece sit on.
    GeoComponentSelection componentLead;
    bool reselecting = false;
    GeoComponentEnum reselectPickMode = eGeoComponentObjects;
    // Made the first time Shift+P opens it.
    QLineEdit* patternField = nullptr;
    GeoComponentSelection reselectSelection;
    // The input's geometry is still being evaluated for reselecting; a pattern selected meanwhile waits in queuedPattern.
    bool reselectLoading = false;
    bool hasQueuedPattern = false;
    std::string queuedPattern;
    // The geometry the engine's component highlight was mapped onto.
    std::shared_ptr<const GeoUsdConvert> highlightConvert;
    // natronGeoPick was published while no geometry was synced, as a selection made on the scene
    // shown before the geometry's sync landed is.
    bool geoPickOwed = false;
    // What a click would pick under the resting pointer, picked again at most every interval.
    SceneHoverThrottle hoverThrottle;
    QTimer* hoverTimer = nullptr;
    QElapsedTimer hoverClock;
    QString hoverText;

    // The thread requests for payload loads are serviced on. It waits under this mutex's condition
    // for the stage to have requests; a request only needs to wake it.
    std::thread loadThread;
    std::mutex loadWakeMutex;
    std::condition_variable loadWake;
    // Also read by the load batch, which gives up on its files when it turns true.
    std::atomic<bool> loadQuit { false };

    // A kind-scoped draw state edit whose walk is under way.
    struct ScopedDraw {
        std::unique_ptr<SceneKindWalker> walker;
        // The stage the walk started on and its edit count, once a slice has read it; another
        // stage, or an edit to it, stops the walk.
        PXR_NS::UsdStagePtr stage;
        U64 editCount = 0;
        bool stageRead = false;
        bool clearBelow = false;
        SceneDrawStateEnum state = eSceneDrawStateFull;
        QString scope;
        std::size_t rows = 0;
    };
    std::unique_ptr<ScopedDraw> scopedDraw;
    QTimer* scopedDrawTimer = nullptr;
    int scopedDrawSliceMs = kScopedDrawSliceMs;

    // The thread the engine lives on, running jobs in order. Owned apart from the view, as a
    // closed view leaves it to finish destroying the engine on its own.
    struct RenderLoop {
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<std::function<void()>> jobs;
        bool quit = false;
        // Jobs posted and not yet over, the one running included.
        std::atomic<int> outstanding { 0 };
        // Called with mutex held when the last job outstanding is over, so that clearing it under
        // the mutex leaves no call in flight to a view that has gone.
        std::function<void()> idle;
        // Looked after between jobs, without counting as one, so that they hold no paint: a fence
        // asked after without waiting, in the context it was made in, and fences to delete. The
        // main thread would have to make its own context current for either, which waits on the
        // driver for whatever this thread has in flight.
        GLsync watched = nullptr;
        QOpenGLContext* watchedContext = nullptr;
        std::vector<GLsync> doomedFences;
        // Called with mutex held once watched has signalled, as idle is.
        std::function<void(GLsync)> signalled;
        // Declared last: it starts in the constructor, on the members above.
        std::thread thread;

        RenderLoop()
            : thread([this]() { run(); })
        {
        }

        ~RenderLoop() { stop(); }

        void run()
        {
            // Lets a stack sampler pick this thread out by its /proc comm (15 characters at most).
            pthread_setname_np(pthread_self(), "NatronSceneRndr");
            std::unique_lock<std::mutex> lock(mutex);
            for (;;) {
                tendFences();
                if (!jobs.empty()) {
                    std::function<void()> job = std::move(jobs.front());
                    jobs.pop_front();
                    lock.unlock();
                    // An exception leaving the thread would end the process; one caught here still
                    // counts the job over, or the paints it holds would stay held.
                    try {
                        job();
                    } catch (const std::exception& e) {
                        qWarning() << "SceneViewport: a render thread job failed:" << e.what();
                    } catch (...) {
                        qWarning() << "SceneViewport: a render thread job failed with an unknown exception";
                    }
                    job = nullptr;
                    lock.lock();
                    if ((--outstanding == 0) && idle) {
                        idle();
                    }
                    continue;
                }
                if (quit) {
                    return;
                }
                const auto woken = [this]() { return quit || !jobs.empty() || (!doomedFences.empty() && QOpenGLContext::currentContext()); };
                if (watched) {
                    changed.wait_for(lock, kFenceWatchInterval, woken);
                } else {
                    changed.wait(lock, [this, &woken]() { return woken() || watched; });
                }
            }
        }

        // Under mutex, so that once unwatch() or dropFence() returns no test of that fence is
        // running. Asking never waits.
        void tendFences()
        {
            if (!watched && doomedFences.empty()) {
                return;
            }
            QOpenGLContext* current = QOpenGLContext::currentContext();
            if (!current) {
                // Fences belong to the share group: they wait for a job to make a context current again.
                watched = nullptr;

                return;
            }
            for (GLsync fence : doomedFences) {
                glDeleteSync(fence);
            }
            doomedFences.clear();
            if (watched && (current != watchedContext)) {
                watched = nullptr;
            }
            if (watched && (glClientWaitSync(watched, 0, 0) != GL_TIMEOUT_EXPIRED)) {
                const GLsync done = watched;
                watched = nullptr;
                if (signalled) {
                    signalled(done);
                }
            }
        }

        // From a job: fence, flushed in the context current, is told of through signalled.
        void watch(GLsync fence)
        {
            std::lock_guard<std::mutex> lock(mutex);
            watched = fence;
            watchedContext = QOpenGLContext::currentContext();
        }

        void unwatch(GLsync fence)
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (watched == fence) {
                watched = nullptr;
            }
        }

        // Deleted between jobs.
        void dropFence(GLsync fence)
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (watched == fence) {
                    watched = nullptr;
                }
                doomedFences.push_back(fence);
            }
            changed.notify_one();
        }

        void setSignalled(std::function<void(GLsync)> callback)
        {
            std::lock_guard<std::mutex> lock(mutex);
            signalled = std::move(callback);
        }

        void post(std::function<void()> job)
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++outstanding;
                jobs.push_back(std::move(job));
            }
            changed.notify_one();
        }

        void setIdle(std::function<void()> callback)
        {
            std::lock_guard<std::mutex> lock(mutex);
            idle = std::move(callback);
        }

        // Runs the jobs posted so far, then joins the thread.
        void stop()
        {
            if (!thread.joinable()) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                quit = true;
            }
            changed.notify_one();
            thread.join();
        }
    };

    // A closed view's render thread, destroying the engine in its own context. Destroying this
    // waits for it.
    struct RetiredRenderLoop {
        std::unique_ptr<RenderLoop> loop;
        // Kept until the context made current on it is gone.
        std::unique_ptr<QOffscreenSurface> surface;

        ~RetiredRenderLoop()
        {
            {
                PythonUnlockedWhileWaiting unlocked;
                loop.reset();
            }
            if (surface && (QThread::currentThread() != surface->thread())) {
                // A platform surface is only destroyed on the thread that made it.
                SceneTeardown::releaseOnMainThread(std::shared_ptr<QOffscreenSurface>(surface.release()));
            }
        }
    };

    std::unique_ptr<RenderLoop> renderLoop;
    // Main thread: the view is going, so the engine may finish going after it.
    bool closing = false;
    // Whether the engine's context is the render thread's right now. Main thread.
    bool usesRenderThread = false;
    std::unique_ptr<QOffscreenSurface> renderSurface;
    // Render thread: its context, sharing the widget's.
    std::unique_ptr<QOpenGLContext> renderContext;
    // Render contexts being made.
    int renderContextRebuilds = 0;
    // The context a render context being made again shares with. The render thread makes it under
    // the mutex, and the main thread, before that context dies, takes it away and bumps the
    // generation under it, so the render thread never shares with a dead context.
    std::mutex rebuildShareMutex;
    QOpenGLContext* rebuildShare = nullptr;
    U64 rebuildShareGeneration = 0;
    // Main thread. No compose runs while the render thread has work: making the view's context
    // current would wait on the driver for that work.
    bool paintsHeld = false;
    /*
     * The view's own context, on viewSurface, made at the first show and kept through docking.
     * Frames are composed in it into composeFbo, whose colour is composeTexture, and presented
     * from that texture by presentWindow, inside presentContainer.
     */
    std::unique_ptr<QOffscreenSurface> viewSurface;
    std::unique_ptr<QOpenGLContext> viewContext;
    bool viewFailed = false;
    ScenePresentWindow* presentWindow = nullptr;
    QWidget* presentContainer = nullptr;
    GLuint composeFbo = 0;
    GLuint composeTexture = 0;
    GLuint composeDepth = 0;
    int composeWidth = 0;
    int composeHeight = 0;
    // A compose asked for, posted once however many update()s come before it runs.
    bool composePosted = false;
    // A compose asked for that waits for the window to be presentable, the paints to be let go,
    // the presenting thread to finish reading the target, or the frame composed last to be swapped.
    bool composeOwed = false;
    // A repaint of the overlays alone, over the frame composed last, asked for; it waits as a
    // compose does, but for held paints.
    bool overlayOwed = false;
    // What the overlays over the frame composed last show, which a repaint of the overlays alone
    // draws again: nothing, the composing status alone, or the labels, HUD and the rest.
    enum OverlayContentEnum {
        eOverlayContentNone,
        eOverlayContentStatus,
        eOverlayContentFull
    };
    OverlayContentEnum overlayContent = eOverlayContentNone;
    // The overlay image handed to the present window last, which the next is compared with, and
    // an older one to paint the next into once the window has let go of it.
    QImage overlayShown;
    QImage overlaySpare;
    // overlayShown is handed over, but no present since shows it.
    bool overlayUnshown = false;
    std::uint64_t composeSerial = 0;
    std::uint64_t swappedSerial = 0;
    // One compose per swap, as when the swap paced the main thread; this lets a lost swap go.
    QTimer* swapWait = nullptr;
    // What each compose not yet swapped showed of a stroke, noted once its swap returns.
    struct ComposedNote {
        SceneViewportRenderer::LiveStamp live;
        StrokeTiming::FrameTimes times;
        bool timed = false;
        std::uint64_t serial = 0;
    };
    std::vector<ComposedNote> composedNotes;
    quint64 shownFinalSequence = 0;
    // A paint asked for a frame, which starts once the compose of that paint is swapped.
    bool frameStartOwed = false;
    QTimer* frameStartFallback = nullptr;
    /*
     * During a stroke the frame owed after a present waits this long for the paint's notice, so
     * that it carries the paint rather than starting just before it and leaving it to the frame
     * after; frameLatch keeps it short enough for the frame to make the next vertical blank.
     */
    QTimer* frameLatchTimer = nullptr;
    SceneFrameLatch frameLatch;
    // The overlays' GL objects go at the next paint, in the widget's context.
    bool overlayGLReleaseOwed = false;
    // An engine release posted to the render thread has not come back.
    bool engineReleaseRunning = false;
    // Without a render thread, an engine release or a renderer switch that found the viewer lock
    // held, carried out when it is let go.
    bool engineReleaseOwed = false;
    bool engineReleaseOwedStorm = false;
    std::optional<std::string> rendererIdOwed;
    QString rendererIdOwedName;
    // Main thread: asks for the paint held back once the long render-thread job is over.
    QTimer* holdPoll = nullptr;
    // Main thread: tries the frame and the deferred input again once the engine was not built,
    // another thread being inside an engine lifecycle section, or a paint or pick went without
    // the StormGLSection.
    QTimer* engineRetry = nullptr;
    // Main thread: destroys the engines Free GPU Memory could not, once nothing holds them up.
    QTimer* retiredRetry = nullptr;
    bool retiredRetryRunning = false;
    // Render thread, but for readFence, which the main thread sets once it has copied the target
    // to the screen; presentPacer says which target each thread may touch.
    struct RenderTarget {
        GLuint fbo = 0;
        GLuint texture = 0;
        GLuint depth = 0;
        int width = 0;
        int height = 0;
        GLsync readFence = nullptr;
    };
    RenderTarget renderTargets[ScenePresentPacer<int>::kTargets];
    // The widget's context: framebuffer objects are not shared, so it has its own on the texture.
    GLuint presentFbo = 0;

    // A render-thread frame, from its render to its presentation.
    struct PresentFrame {
        int width = 0;
        int height = 0;
        SceneViewportRenderer::RenderStatusEnum status = SceneViewportRenderer::eRenderStatusDone;
        // The draw changes the frame took in.
        unsigned long long absorbed = 0;
        QVariantList view;
        std::chrono::steady_clock::time_point startedAt;
        // Took a payload load into Hydra: its sync time is the load's, not the view's.
        bool tookInLoad = false;
        // Prepared to render no pass, only to grade the last render again and tint it.
        bool tintOnly = false;
        // The live paint the render wrote, read on the render thread right after it.
        SceneViewportRenderer::LiveStamp live;
        // Main thread: when the frame was asked of the render thread, when its render came back,
        // and when the GPU was found to have finished it; default when not known.
        std::chrono::steady_clock::time_point postedAt;
        std::chrono::steady_clock::time_point renderedAt;
        std::chrono::steady_clock::time_point readyAt;
    };
    // Main thread, and the render thread while the main thread waits for it. Only the render
    // thread asks whether a fence has signalled.
    ScenePresentPacer<PresentFrame> presentPacer {
        [this](void* fence) { return static_cast<GLsync>(fence) == signalledFence; },
        [this](void* fence) { releaseFence(static_cast<GLsync>(fence)); }
    };
    // Main thread: the fence the render thread last found signalled.
    GLsync signalledFence = nullptr;
    // Main thread: the frame last given to presentPacer was a tint-only one.
    bool submittedTintOnly = false;
    // Main thread: a live paint delivery came that no frame started since has taken in.
    bool liveDeliveryOwed = false;
    // Main thread: the renderer's arrival count when liveDeliveryOwed was last set, and the newest
    // LiveStamp::arrivalsTaken of a frame handed to presentPacer.
    quint64 liveOwedArrivals = 0;
    quint64 liveArrivalsTaken = 0;

    // Main thread, the first time the GPU is found done with frame.
    void noteFrameReady(PresentFrame& frame)
    {
        if (frame.readyAt != std::chrono::steady_clock::time_point()) {
            return;
        }
        frame.readyAt = std::chrono::steady_clock::now();
        if (frame.postedAt != std::chrono::steady_clock::time_point()) {
            frameLatch.note(std::chrono::duration<double, std::milli>(frame.readyAt - frame.postedAt).count());
        }
    }
    // Main thread: until when the frame on the GPU holds the paints.
    std::chrono::steady_clock::time_point presentHoldEnd;

    // Main thread. A sync object belongs to the share group, so the render thread can delete one
    // when no context is current here, and making the widget's current could wait out a render.
    void releaseFence(GLsync fence)
    {
        if (fence == signalledFence) {
            signalledFence = nullptr;
        }
        if (renderLoop) {
            renderLoop->unwatch(fence);
        }
        if (QOpenGLContext::currentContext()) {
            glDeleteSync(fence);
        } else if (renderLoop) {
            renderLoop->dropFence(fence);
        }
    }
    // Main thread: the frame in presentPacer's front target, which every paint shows until a newer
    // one is finished, whatever the camera or size has become since.
    std::optional<PresentFrame> frontFrame;
    // Main thread: the view of the frame running on the render thread, and whether it was asked to
    // end at its next pass for a view that has moved on.
    QVariantList runningFrameView;
    bool runningFrameStopped = false;

    // Main thread. The stand-in preferences.
    Settings::SceneStandInModeEnum standInMode = Settings::eSceneStandInModeInteraction;
    double standInBudgetMs = 33.;
    bool standInByModel = true;
    int standInRefillDelayMs = 250;
    // From its start to the GPU finishing it, the last full frame's cost, negative before any.
    double lastFullFrameMs = -1.;
    // Frames left out of the cost because they took in a load.
    unsigned long long loadFramesSkipped = 0;
    bool overBudget = false;
    // The view the last paint or frame start saw, and since when.
    QVariantList lastView;
    QElapsedTimer viewStillClock;
    // The stand-in is up until a full frame of the view now is shown.
    bool standInLatched = false;
    // Asks for the paint that starts the refill once the view has been still long enough.
    QTimer* standInRefillTimer = nullptr;

    void noteView(const QVariantList& view)
    {
        if (view != lastView) {
            lastView = view;
            viewStillClock.start();
        }
    }

    bool viewMoving() const
    {
        return viewStillClock.isValid() && (viewStillClock.elapsed() < standInRefillDelayMs);
    }

    void noteFullFrame(double costMs)
    {
        lastFullFrameMs = costMs;
        if (costMs > standInBudgetMs) {
            overBudget = true;
        } else if (costMs < 0.8 * standInBudgetMs) {
            overBudget = false;
        }
    }

    // Whether the stand-in's boxes are kept measured, ahead of the move that shows them.
    bool standInWanted() const
    {
        return (standInMode == Settings::eSceneStandInModeAlways) || ((standInMode == Settings::eSceneStandInModeInteraction) && overBudget);
    }

    // Takes the stand-in up when the view starts moving over budget, and down once the full frame
    // of the view now is shown.
    void updateStandInLatch(const QVariantList& view)
    {
        if (standInMode != Settings::eSceneStandInModeInteraction) {
            standInLatched = false;
        } else if (overBudget && viewMoving()) {
            standInLatched = true;
        } else if (standInLatched && !viewMoving() && frontFrame && (frontFrame->view == view)) {
            standInLatched = false;
        }
    }

    // Whether no full frame may start: the stand-in stands for the scene.
    bool standInHoldsFrames() const
    {
        return usesRenderThread && ((standInMode == Settings::eSceneStandInModeAlways) || (standInLatched && viewMoving()));
    }

    void readStandInSettings(const Settings& settings)
    {
        standInMode = settings.getSceneStandInMode();
        standInBudgetMs = settings.getSceneStandInBudgetMs();
        standInByModel = (settings.getSceneStandInBoxes() == Settings::eSceneStandInBoxesModels);
        standInRefillDelayMs = settings.getSceneStandInRefillDelayMs();
        if (standInMode != Settings::eSceneStandInModeInteraction) {
            standInLatched = false;
        }
        if (overBudget && (lastFullFrameMs >= 0.) && (lastFullFrameMs < 0.8 * standInBudgetMs)) {
            overBudget = false;
        } else if (lastFullFrameMs > standInBudgetMs) {
            overBudget = true;
        }
    }
    // Bumped when the render context goes: a frame rendered in the old one is never shown.
    U64 renderContextGeneration = 0;

    // Main thread.
    bool backgroundFrameRunning = false;
    // The frame running is for a camera, size or display change alone, which shows no composing status.
    bool backgroundFrameViewOnly = false;
    // The frame running renders no pass, so work queued behind it waits no longer than a grade and
    // the selection pass.
    bool backgroundFrameTintOnly = false;
    // Draw changes posted to the render thread and not yet taken in there.
    int drawJobsQueued = 0;
    // A renderer switch posted to the render thread, whose engine it drops, has not come back. The
    // switch numbered rendererSwitchLatest is the one asked for last: the render thread skips the
    // others, and the main thread waits for that one.
    bool rendererSwitchRunning = false;
    std::atomic<U64> rendererSwitchLatest { 0 };
    // A followSceneRenderer() posted to the render thread has not come back.
    bool followSceneRunning = false;

    // Whether the render thread is on work the main thread does not wait for, and must not queue
    // behind.
    // Main thread, after a render or pick came back busy.
    void retryIfEngineHeldUp()
    {
        if ((renderer.isEngineDeferred() || renderer.isStormSectionBusy()) && !engineRetry->isActive()) {
            engineRetry->start();
        }
    }

    bool renderThreadBusy() const
    {
        return backgroundFrameRunning || renderThreadBusyBesideFrames();
    }

    bool renderThreadBusyBesideFrames() const
    {
        return rendererSwitchRunning || followSceneRunning || (drawJobsQueued > 0) || (renderContextRebuilds > 0) || engineReleaseRunning;
    }

    bool engineReleasePending() const
    {
        return engineReleaseRunning || engineReleaseOwed;
    }

    // What a frame is drawn for, as scripts see it and as a paint tells a frame of an older view by.
    QVariantList paintedView(int w,
                             int h) const
    {
        const SceneViewportRenderer::FreeCamera& camera = renderer.getFreeCamera();

        return QVariantList { camera.pivot[0], camera.pivot[1], camera.pivot[2], camera.distance, camera.azimuth, camera.elevation, camera.fovY,
                              int(camera.viewMode), QString::fromStdString(renderer.getLookThroughCamera()), w, h };
    }

    // Whether the render thread is taking in a change of the stage or of the renderer.
    bool composesScene() const
    {
        return (backgroundFrameRunning && !backgroundFrameViewOnly) || rendererSwitchRunning;
    }
    // The load edit count the main thread has had onStageLoadsServiced() for.
    U64 takenLoadEditCount = 0;

    // Whether the worker or the load thread changed the stage and the main thread has not had its
    // onSynced() or onStageLoadsServiced() yet. These apply the first framing: a background frame
    // started before would draw from the unframed camera, and the paint after would render again.
    bool stageAwaitsTakeIn() const
    {
        return (renderer.getStageSyncSerial() > syncedSerial) || (renderer.getStageLoadEditCount() > takenLoadEditCount);
    }

    // Whether the framebuffer holds a frame of a scene, which a composing status can stay out of.
    bool presentedScene = false;
    // Whether the latest request edits the stack already asked for, as a knob drag upstream does.
    bool composesInPlace = false;

    // An edit of the scene on screen keeps its last frame up, unmarked, until the new one lands: a
    // status over every step of a drag would hide what is being adjusted.
    bool composingShowsStatus() const
    {
        return !presentedScene || !composesInPlace || rendererSwitchRunning;
    }
    QElapsedTimer composingClock;
    QTimer* composingTimer = nullptr;

    StaleCueStyleEnum staleCueStyle = eStaleCueStyleOff;
    bool staleCueVisible = false;
    // As the overlays draw it next.
    SceneStaleCue staleCue;
    // The work the cue names: the latest seen, kept while the cue's hold keeps it up after the work ends.
    SceneViewport::StaleWorkEnum staleCueWork = SceneViewport::eStaleWorkNone;
    // The HUD lines last drawn, top to bottom; empty while no HUD shows.
    QStringList hudLines;
    SceneViewport::StaleWorkEnum staleWorkPublished = SceneViewport::eStaleWorkNone;
    // While out of date: no event marks the end of every kind of work, so the state is read again.
    QTimer* outOfDatePoll = nullptr;
    // The isOutOfDate() last announced by outOfDateChanged().
    bool outOfDatePublished = false;
    // The conversion natronGeoBounds was last published for, while a script asks for them.
    std::weak_ptr<const GeoUsdConvert> boundsConvert;

    // Main thread: holds the paints from now, before any update() after the post can compose.
    std::function<void()> renderJobPosted;

    void postToRenderThread(std::function<void()> job)
    {
        renderLoop->post(std::move(job));
        if (renderJobPosted) {
            renderJobPosted();
        }
    }

    // Waits for job, after any job before it. The caller's own state is safe for job to read, as
    // the mutex hand-overs order them.
    void callOnRenderThread(const std::function<void()>& job)
    {
        std::mutex doneMutex;
        std::condition_variable doneChanged;
        bool done = false;

        // The main thread paints nothing while it waits, so the paints need no hold.
        renderLoop->post([&]() {
            job();
            std::lock_guard<std::mutex> lock(doneMutex);
            done = true;
            doneChanged.notify_one();
        });
        PythonUnlockedWhileWaiting unlocked;
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(doneMutex);
        doneChanged.wait(lock, [&done]() { return done; });
        renderer.addMainThreadWait(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    // Main thread: asked on the render thread once it has no job left.
    std::function<void()> renderLoopIdle;
    // Main thread: told on the render thread of a frame's fence once it has signalled.
    std::function<void(GLsync)> renderLoopSignalled;

    void startRenderThread()
    {
        if (!renderLoop) {
            renderLoop.reset(new RenderLoop());
            renderLoop->setIdle(renderLoopIdle);
            renderLoop->setSignalled(renderLoopSignalled);
        }
    }

    // Main thread, the widget's context current. False if this platform cannot, and the engine
    // then stays in the widget's context. Otherwise the render thread is up without its context,
    // which the caller has it make: the driver can take hundreds of milliseconds over that while
    // another viewer's context of the same window is destroying its engine.
    bool prepareRenderThread(const QOpenGLContext* share)
    {
        if (!QOpenGLContext::supportsThreadedOpenGL() || !AppManager::instance()->isOpenGLLoaded()) {
            return false;
        }
        // NATRON_SCENE_VIEWPORT_UNTHREADED, a test hook: GUI tests take the path of a GL without
        // threaded contexts on one that has them.
        static const bool unthreadedForTesting = qEnvironmentVariableIsSet("NATRON_SCENE_VIEWPORT_UNTHREADED");
        if (unthreadedForTesting) {
            return false;
        }
        // A surface is created on the main thread and may be used from any.
        renderSurface.reset(new QOffscreenSurface());
        renderSurface->setFormat(share->format());
        renderSurface->create();
        if (!renderSurface->isValid()) {
            renderSurface.reset();

            return false;
        }
        startRenderThread();
        usesRenderThread = true;

        return true;
    }

    // Render thread, renderSurface made. The new context's share group, null if it could not be made.
    QOpenGLContextGroup* makeRenderContext(QOpenGLContext* share)
    {
        renderContext.reset(new QOpenGLContext());
        renderContext->setFormat(share->format());
        renderContext->setShareContext(share);
        if (!renderContext->create() || !QOpenGLContext::areSharing(renderContext.get(), share) || !renderContext->makeCurrent(renderSurface.get())) {
            renderContext.reset();

            return nullptr;
        }

        return renderContext->shareGroup();
    }

    /**
     * Whether the widget's context is kept from being made current now: while the render thread
     * has any job, from the moment it is posted. The driver serialises making a context current
     * against the work of another context of the share group, so a paint inside a job, however
     * short, would wait for it on the main thread; held, it waits on the event loop instead.
     **/
    bool holdsPaints() const
    {
        if (!usesRenderThread || !renderLoop) {
            return false;
        }

        return (renderLoop->outstanding.load() > 0) || (presentPacer.inFlight() && (std::chrono::steady_clock::now() < presentHoldEnd));
    }

    // Render thread. Target index of a width x height frame, reallocated when the size changes.
    GLuint ensureRenderTarget(int index,
                              int width,
                              int height)
    {
        RenderTarget& target = renderTargets[index];
        if (target.readFence) {
            // The GPU, not this thread, waits for the widget's copy of the last image to be done.
            glWaitSync(target.readFence, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(target.readFence);
            target.readFence = nullptr;
        }
        if (target.fbo && (target.width == width) && (target.height == height)) {
            return target.fbo;
        }
        if (!target.fbo) {
            glGenFramebuffers(1, &target.fbo);
            glGenTextures(1, &target.texture);
            glGenRenderbuffers(1, &target.depth);
        }
        glBindTexture(GL_TEXTURE_2D, target.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindRenderbuffer(GL_RENDERBUFFER, target.depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, target.depth);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        target.width = width;
        target.height = height;

        return target.fbo;
    }

    // Render thread.
    void releaseRenderTargets()
    {
        for (RenderTarget& target : renderTargets) {
            glDeleteFramebuffers(1, &target.fbo);
            glDeleteTextures(1, &target.texture);
            glDeleteRenderbuffers(1, &target.depth);
            if (target.readFence) {
                glDeleteSync(target.readFence);
            }
            target = RenderTarget();
        }
    }

    // Render thread: everything of the render context, the engine first. The overlays' GL objects
    // too unless overlays is false, for when the widget's context may have made them anew.
    void releaseRenderContext(bool overlays = true)
    {
        if (!renderContext) {
            return;
        }
        if (overlays) {
            renderer.releaseGL();
        } else {
            renderer.releaseEngineGL(true);
        }
        releaseRenderTargets();
        renderContext->doneCurrent();
        renderContext.reset();
    }

    /**
     * Main thread, the view going. Lets the render thread go with job last, waiting for none of
     * its jobs: the one running may wait on the stage for the worker, which the view no longer
     * waits for either. They reach this and the renderer, so the loop returned is destroyed before
     * this is. Destroying it joins the thread once the engine is gone, which keeps readers' scopes
     * held meanwhile, so no layer reload edits the stage the engine listens to.
     **/
    std::shared_ptr<RetiredRenderLoop> detachRenderLoop(std::function<void()> job)
    {
        renderLoop->setIdle(std::function<void()>());
        renderLoop->setSignalled(std::function<void(GLsync)>());
        renderLoop->post(std::move(job));
        std::shared_ptr<RetiredRenderLoop> retired = std::make_shared<RetiredRenderLoop>();
        retired->loop = std::move(renderLoop);
        retired->surface = std::move(renderSurface);

        return retired;
    }

    // Set by the view's destructor, for the scene teardown to destroy after the worker and the
    // load thread are joined and before this.
    std::shared_ptr<RetiredRenderLoop> closedRenderLoop;

    // A closed view's threads and what they use, which the scene teardown destroys in that order.
    struct ClosedView {
        std::thread worker;
        std::thread loadThread;
        std::shared_ptr<RetiredRenderLoop> renderLoop;
        std::unique_ptr<Implementation> imp;

        ~ClosedView();
    };

    // Main thread, the view's context current. The compose target at w by h pixels, cleared.
    void makeComposeTarget(int w,
                           int h)
    {
        if (!composeFbo) {
            glGenFramebuffers(1, &composeFbo);
            glGenTextures(1, &composeTexture);
            glGenRenderbuffers(1, &composeDepth);
        }
        glBindTexture(GL_TEXTURE_2D, composeTexture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        // The render targets' depth format, which a blit of depth from them needs.
        glBindRenderbuffer(GL_RENDERBUFFER, composeDepth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, composeFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, composeTexture, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, composeDepth);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        composeWidth = w;
        composeHeight = h;
    }

    // Main thread, the view's context current, the present window shut down.
    void releaseComposeTarget()
    {
        if (composeFbo) {
            glDeleteFramebuffers(1, &composeFbo);
            glDeleteTextures(1, &composeTexture);
            glDeleteRenderbuffers(1, &composeDepth);
        }
        composeFbo = 0;
        composeTexture = 0;
        composeDepth = 0;
        composeWidth = 0;
        composeHeight = 0;
    }

    /**
     * Main thread, the widget's context current, with the widget going.
     **/
    void releaseGLResources(QOpenGLContext* context)
    {
        {
            std::lock_guard<std::mutex> lock(rebuildShareMutex);
            rebuildShare = nullptr;
            ++rebuildShareGeneration;
        }
        if (!usesRenderThread) {
            if (AppManager::isTearingDown()) {
                // No event loop is left to destroy them later.
                renderer.releaseGL();

                return;
            }
            const bool released = GLContextLoss::runWithContextCurrent(context, [this, context]() {
                EngineGraveyard::instance().bury(&renderer, context, renderer.releaseGLRetiringEngines());
            });
            if (!released) {
                qWarning() << "SceneViewport: the scene view's GL context could not be made current to let its GL objects go";
            }

            return;
        }
        // The overlays are drawn in the widget's context, not the render thread's.
        renderer.releaseOverlayGL();
        overlayGLReleaseOwed = false;
        renderer.cancelBackgroundFrame();
        presentPacer.clear();
        ++renderContextGeneration;
        frontFrame.reset();
        renderer.forgetBackgroundView();
        if (presentFbo) {
            glDeleteFramebuffers(1, &presentFbo);
            presentFbo = 0;
        }
        presentedScene = false;
        closedRenderLoop = detachRenderLoop([this]() {
            std::shared_ptr<void> engine = renderer.releaseGLKeepingEngine();
            releaseRenderTargets();
            engine.reset();
            if (renderContext) {
                renderContext->doneCurrent();
                renderContext.reset();
            }
        });
        usesRenderThread = false;
        backgroundFrameRunning = false;
    }

    // Main thread, the widget's context current. The front target's frame, frontFrame, which the
    // GPU has finished: the copy never waits for the render thread's work. A frame of another size
    // is stretched over the view. Its depth, which would not line up with the overlays unless the
    // frame was rendered for this camera and size, is then left out: the overlays go over it all.
    void presentRenderTarget(GLuint target,
                             int width,
                             int height)
    {
        const int front = presentPacer.shownTarget();
        if ((front < 0) || !frontFrame) {
            return;
        }
        RenderTarget& source = renderTargets[front];
        const int sourceWidth = frontFrame->width;
        const int sourceHeight = frontFrame->height;
        const bool sameSize = (sourceWidth == width) && (sourceHeight == height);
        const bool sameView = sameSize && (frontFrame->view == paintedView(width, height));
        if (!presentFbo) {
            glGenFramebuffers(1, &presentFbo);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, presentFbo);
        // Attached anew each time: a change made in another context is only seen after a bind, and
        // a resize has given the texture a new image.
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source.texture, 0);
        glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, sameView ? source.depth : 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glClearDepth(1.);
        glClear(GL_DEPTH_BUFFER_BIT);
        glBlitFramebuffer(0, 0, sourceWidth, sourceHeight, 0, 0, width, height, GL_COLOR_BUFFER_BIT, sameSize ? GL_NEAREST : GL_LINEAR);
        if (sameView) {
            // The grid, guides and boxes hide behind what the frame shows, as when Storm drew them.
            glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        // The render thread draws into this target again only after the copy, without waiting for it.
        if (source.readFence) {
            glDeleteSync(source.readFence);
        }
        source.readFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        // A fence another context waits on has to reach the GPU first.
        glFlush();
    }
};

SceneViewport::Implementation::ClosedView::~ClosedView()
{
    {
        PythonUnlockedWhileWaiting unlocked;
        if (worker.joinable()) {
            worker.join();
        }
        if (loadThread.joinable()) {
            loadThread.join();
        }
    }
    if (imp) {
        imp->renderer.setLoadsWakeCallback(std::function<void()>());
    }
    // Deferred, the loop is joined in a read scope, so no layer reload edits the stage its engine
    // listens to until the engine is gone.
    if (SceneTeardown::isDeferred()) {
        SceneWriteBarrier::ReadScope read;
        renderLoop.reset();
    } else {
        renderLoop.reset();
    }
    // Outside any scope: the renderer leaving the write barrier waits for a write in progress.
    imp.reset();
}

SceneViewport::SceneViewport(QWidget* parent)
    : QWidget(parent)
    , _imp(new Implementation)
{
    _imp->openView = this;
    setFocusPolicy(Qt::ClickFocus);
    // Hovering highlights the transform handle under the pointer.
    setMouseTracking(true);
    setObjectName(QString::fromUtf8("SceneViewport"));
    // The selected prims, the current one last, for scripts.
    setProperty("natronSceneSelection", QStringList());
    // The clicks and marquees released before the stage could say what they hit, still queued,
    // and how the last one taken off the queue went: "picked", "missed", "handle" or "view moved".
    setProperty("natronSceneDeferredClicks", 0);
    setProperty("natronSceneDeferredClickOutcome", QString());
    setProperty("natronSceneArmedPick", QString());
    // Per selected prim of viewed geometry: its path and the primitive numbers it is made of.
    setProperty("natronGeoPick", QVariantList());
    setProperty("natronGeoPickMode", QString::fromUtf8("objects"));
    setProperty("natronGeoComponents", false);
    setProperty("natronGeoSelection", QString());
    setProperty("natronGeoSelectionCount", 0);
    setProperty("natronSceneHighlightCount", 0);
    // Whether the camera looked through authors an exposure, in stops and as a linear scale, as
    // the last paint read it.
    {
        const SceneViewportRenderer::CameraExposure& exposure = _imp->announcedExposure;
        setProperty("natronSceneCameraExposure", QVariantList { exposure.authored, exposure.stops, exposure.scale });
    }
    _imp->renderer.setStageEditor(_imp->geoDisplay);
    // The present window covers the whole view, so nothing under it need be painted.
    setAttribute(Qt::WA_OpaquePaintEvent);
    {
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
    }
    _imp->swapWait = new QTimer(this);
    _imp->swapWait->setSingleShot(true);
    _imp->swapWait->setInterval(kSwapWaitMs);
    QObject::connect(_imp->swapWait, &QTimer::timeout, this, [this]() {
        _imp->swappedSerial = _imp->composeSerial;
        if (_imp->composeOwed || _imp->overlayOwed) {
            postCompose();
        }
    });

    if (SceneDrawTiming* timing = _imp->renderer.drawTiming()) {
        // A trace is read after its frame has been shown, so its record changes once more.
        const auto republish = [this]() {
            setProperty("natronSceneDrawTimings", _imp->renderer.drawTiming()->records());
        };
        Implementation* imp = _imp.get();
        timing->setTraceReadCallback([imp, republish]() { imp->postToView(republish); });
    }
    _imp->drawStates.reset(new SceneDrawStateQueue([imp = _imp.get()](const std::function<void()>& run) { imp->postToView(run); },
                                                   [this](const SceneDrawChange& change) { deliverDrawChange(change); }));

    _imp->hoverClock.start();
    _imp->hoverTimer = new QTimer(this);
    _imp->hoverTimer->setSingleShot(true);
    QObject::connect(_imp->hoverTimer, &QTimer::timeout, this, [this]() { pickHover(); });
    _imp->cameraIdleTimer = new QTimer(this);
    _imp->cameraIdleTimer->setSingleShot(true);
    _imp->cameraIdleTimer->setInterval(250);
    QObject::connect(_imp->cameraIdleTimer, &QTimer::timeout, this, [this]() { onCameraIdle(); });
    _imp->outOfDatePoll = new QTimer(this);
    _imp->outOfDatePoll->setSingleShot(true);
    _imp->outOfDatePoll->setInterval(100);
    QObject::connect(_imp->outOfDatePoll, &QTimer::timeout, this, [this]() { publishOutOfDate(); });
    _imp->componentWriteTimer = new QTimer(this);
    _imp->componentWriteTimer->setSingleShot(true);
    _imp->componentWriteTimer->setInterval(kComponentDragWriteMs);
    QObject::connect(_imp->componentWriteTimer, &QTimer::timeout, this, [this]() {
        if ((_imp->handle != SceneGizmo::kNoHandle) && _imp->handleChanged && _imp->renderer.isComponentTransformDrag()) {
            writeComponentDrag(_imp->handleChange, false);
        } else if ((_imp->handle != SceneGizmo::kNoHandle) && _imp->handleChanged && _imp->renderer.isGeoTransformDrag()) {
            writeGeoDrag(_imp->handleChange, false);
        }
    });
    _imp->wheelMoveTimer = new QTimer(this);
    _imp->wheelMoveTimer->setSingleShot(true);
    _imp->wheelMoveTimer->setInterval(300);
    QObject::connect(_imp->wheelMoveTimer, &QTimer::timeout, this, [this]() {
        if (_imp->button == Qt::NoButton) {
            endCameraLock();
        }
    });
    _imp->paintRefreshTimer = new QTimer(this);
    _imp->paintRefreshTimer->setSingleShot(true);
    _imp->paintRefreshTimer->setInterval(100);
    QObject::connect(_imp->paintRefreshTimer, &QTimer::timeout, this, [this]() { refreshPaintOverlays(); });
    _imp->prepareCameraTimer = new QTimer(this);
    _imp->prepareCameraTimer->setSingleShot(true);
    _imp->prepareCameraTimer->setInterval(150);
    QObject::connect(_imp->prepareCameraTimer, &QTimer::timeout, this, [this]() {
        NodePtr node;
        TexturePaintBase* effect = _imp->getPaintNode(&node);
        if (!effect || (node != _imp->prepareNode.lock())) {
            return;
        }
        const qreal dpr = devicePixelRatio();
        SceneViewportRenderer::CameraPose pose;
        if (!_imp->renderer.getViewPose(std::max(1, int(width() * dpr)), std::max(1, int(height() * dpr)), &pose)) {
            return;
        }
        SceneRaster::ExplicitCamera camera;
        std::copy(pose.cameraToWorld, pose.cameraToWorld + 16, camera.cameraToWorld);
        camera.viewHeight = pose.viewHeight;
        camera.aspect = pose.aspect;
        camera.orthographic = pose.orthographic;
        camera.nearClip = pose.nearClip;
        camera.farClip = pose.farClip;
        _imp->prepareCamera = camera;
        effect->requestPaintPrepare(camera, _imp->frame, ViewIdx(0), true, true);
        _imp->prepareShownTimer->start();
    });
    _imp->prepareShownTimer = new QTimer(this);
    _imp->prepareShownTimer->setInterval(16);
    QObject::connect(_imp->prepareShownTimer, &QTimer::timeout, this, [this]() { checkPaintPrepareShown(); });
    _imp->paintJobWatcher = new QFutureWatcher<Implementation::PaintJob>(this);
    QObject::connect(_imp->paintJobWatcher, &QFutureWatcher<Implementation::PaintJob>::finished, this, [this]() {
        Implementation::PaintJob job = _imp->paintJobWatcher->result();
        _imp->paintJobRunning = false;
        _imp->paintJobAbort.reset();
        _imp->throughJobRunning = false;
        _imp->throughJobAbort.reset();
        if (_imp->paintJobEpoch == _imp->paintEpoch) {
            _imp->applyPaintJob(&job);
            update();
        } else {
            // The overlays these caches were converted into are gone.
            for (Implementation::PaintJobEntry& entry : job.sessions) {
                if (entry.cache) {
                    entry.cache->reset();
                }
            }
        }
        if (_imp->paintJobAgain) {
            _imp->paintJobAgain = false;
            refreshPaintOverlays();
        }
    });
    _imp->previewTimer = new QTimer(this);
    _imp->previewTimer->setSingleShot(true);
    _imp->previewTimer->setInterval(30000);
    QObject::connect(_imp->previewTimer, &QTimer::timeout, this, [this]() {
        if (!_imp->previewAwaitsSync || (_imp->handle != SceneGizmo::kNoHandle)) {
            return;
        }
        if ((_imp->requestedSerial > _imp->previewSerial) && (_imp->syncedSerial < _imp->requestedSerial)) {
            // The scene with the drag is on its way: its result ends the preview.
            _imp->previewTimer->start();

            return;
        }
        _imp->previewAwaitsSync = false;
        _imp->clearPreview();
        update();
    });
    // Queued: it runs on the reader's thread, and readers end before the viewport goes.
    {
        Implementation* wakeImp = _imp.get();
        _imp->renderer.setLoadsWakeCallback([wakeImp]() {
            {
                std::lock_guard<std::mutex> lock(wakeImp->loadWakeMutex);
            }
            wakeImp->loadWake.notify_one();
        });
    }
    const auto onReadEnded = [this]() {
        if (_imp->followSceneOwed) {
            followSceneRenderer();
        }
        serviceDeferredInput();
    };
    _imp->renderer.setReadEndedCallback([imp = _imp.get(), onReadEnded]() { imp->postToView(onReadEnded); });

    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    if (settings) {
        _imp->renderer.setGuideSize(settings->getViewer3DGuideSize());
        _imp->renderer.setTransformHandleScale(settings->getViewer3DHandleSize());
        // The Viewer 3D Lighting preference is every 3D view's lighting mode.
        _imp->renderer.setLightingMode((SceneViewportRenderer::LightingModeEnum)settings->getViewer3DLighting());
        _imp->readStandInSettings(*settings);
        QObject::connect(settings.get(), &Settings::settingChanged, this, [this]() {
            SettingsPtr current = appPTR->getCurrentSettings();
            if (current) {
                _imp->readStandInSettings(*current);
                // Another mode may start a frame, and a frame held back is asked for by a paint.
                update();
            }
            publishSnapState();
            syncDisplayActions();
            const double handleSize = current ? current->getViewer3DHandleSize() : _imp->renderer.getTransformHandleScale();
            if (handleSize != _imp->renderer.getTransformHandleScale()) {
                _imp->renderer.setTransformHandleScale(handleSize);
                publishState();
                update();
            }
            const double size = current ? current->getViewer3DGuideSize() : _imp->renderer.getGuideSize();
            const SceneViewportRenderer::LightingModeEnum lighting = current ? (SceneViewportRenderer::LightingModeEnum)current->getViewer3DLighting() : _imp->renderer.getLightingMode();
            if ((size != _imp->renderer.getGuideSize()) || (lighting != _imp->renderer.getLightingMode())) {
                _imp->renderer.setGuideSize(size);
                _imp->renderer.setLightingMode(lighting);
                publishState();
                update();
            }
        });
    }

    _imp->scopedDrawTimer = new QTimer(this);
    _imp->scopedDrawTimer->setSingleShot(true);
    QObject::connect(_imp->scopedDrawTimer, &QTimer::timeout, this, [this]() { (void)stepScopedDraw(); });
    _imp->composingTimer = new QTimer(this);
    _imp->composingTimer->setSingleShot(true);
    _imp->composingTimer->setInterval(kComposingStatusDelayMs);
    QObject::connect(_imp->composingTimer, &QTimer::timeout, this, [this]() { update(); });
    _imp->holdPoll = new QTimer(this);
    _imp->holdPoll->setSingleShot(true);
    _imp->holdPoll->setInterval(10);
    QObject::connect(_imp->holdPoll, &QTimer::timeout, this, [this]() { refreshPaintHold(); });
    _imp->renderJobPosted = [this]() { refreshPaintHold(); };
    // Queued: these run on the render thread, under the loop's mutex.
    _imp->renderLoopIdle = [this, imp = _imp.get()]() { imp->postToView([this]() { refreshPaintHold(); }); };
    // Runs on a painting node's thread.
    /*
     * Runs on a painting node's thread. The frame that writes the delivery starts as soon as the main
     * thread takes this, ahead of the widget's own update request, which Qt posts at a low priority
     * and so runs only after whatever the painter queued meanwhile, a pen-up's commit included.
     */
    _imp->renderer.watchLivePaint([this, imp = _imp.get()]() { imp->postToView([this]() {
        const bool running = _imp->backgroundFrameRunning;
        const bool inFlight = _imp->presentPacer.inFlight();
        const bool ready = _imp->presentPacer.pending() && !inFlight;
        _imp->strokeTiming.noteNotice(Implementation::StrokeTiming::Clock::now());
        // A frame already handed over may have written this delivery: it was in the feed before
        // its notice was posted, and the frame read the feed after.
        const quint64 arrivals = _imp->renderer.getLiveArrivalCount();
        if (arrivals > _imp->liveArrivalsTaken) {
            _imp->liveDeliveryOwed = true;
            _imp->liveOwedArrivals = std::max(_imp->liveOwedArrivals, arrivals);
        }
        if (_imp->frameLatchTimer->isActive()) {
            startOwedFrame();
        } else {
            startBackgroundFrame();
        }
        const bool started = !running && _imp->backgroundFrameRunning;
        _imp->strokeTiming.noteArrival(started);
        using Timing = Implementation::StrokeTiming;
        Timing::ArrivalOutcome outcome = Timing::eArrivalRefused;
        if (started) {
            outcome = Timing::eArrivalStarted;
        } else if (running) {
            outcome = Timing::eArrivalRunning;
        } else if (inFlight) {
            outcome = Timing::eArrivalInFlight;
        } else if (ready) {
            outcome = Timing::eArrivalReady;
        }
        _imp->strokeTiming.noteArrivalOutcome(outcome);
        update(); }); });
    _imp->renderLoopSignalled = [this, imp = _imp.get()](GLsync fence) {
        imp->postToView([this, fence]() {
            // A fence released while its signal was on its way could share its address with a
            // later one, which would then pass for signalled.
            if (fence == _imp->presentPacer.inFlightFence()) {
                _imp->signalledFence = fence;
            }
            pollPresent(); });
    };
    _imp->engineRetry = new QTimer(this);
    _imp->engineRetry->setSingleShot(true);
    _imp->engineRetry->setInterval(kEngineRetryMs);
    QObject::connect(_imp->engineRetry, &QTimer::timeout, this, [this]() { onFrameHoldCleared(); });
    _imp->retiredRetry = new QTimer(this);
    _imp->retiredRetry->setSingleShot(true);
    _imp->retiredRetry->setInterval(kEngineRetryMs);
    QObject::connect(_imp->retiredRetry, &QTimer::timeout, this, [this]() {
        if (!_imp->glInitialized || !context() || _imp->retiredRetryRunning || !_imp->renderer.hasRetiredEngines()) {
            return;
        }
        if (!_imp->usesRenderThread) {
            runWithEngineContext([this]() { (void)_imp->renderer.tryDestroyRetiredEngines(); });
            publishState();

            return;
        }
        if (!_imp->renderLoop) {
            return;
        }
        _imp->retiredRetryRunning = true;
        Implementation* imp = _imp.get();
        // Not postToRenderThread(): it draws nothing, so the paints need no hold.
        _imp->renderLoop->post([this, imp]() {
            runLogged("destroying released engines", [imp]() { (void)imp->renderer.tryDestroyRetiredEngines(); });
            // Dropped by Qt if the widget is gone by then.
            imp->postToView([this]() {
                _imp->retiredRetryRunning = false;
                publishState();
            });
        });
    });
    _imp->frameStartFallback = new QTimer(this);
    _imp->frameStartFallback->setSingleShot(true);
    _imp->frameStartFallback->setInterval(kFrameStartFallbackMs);
    QObject::connect(_imp->frameStartFallback, &QTimer::timeout, this, [this]() { startOwedFrame(); });
    _imp->frameLatchTimer = new QTimer(this);
    _imp->frameLatchTimer->setSingleShot(true);
    _imp->frameLatchTimer->setTimerType(Qt::PreciseTimer);
    QObject::connect(_imp->frameLatchTimer, &QTimer::timeout, this, [this]() { startOwedFrame(); });
    _imp->standInRefillTimer = new QTimer(this);
    _imp->standInRefillTimer->setSingleShot(true);
    _imp->standInRefillTimer->setTimerType(Qt::PreciseTimer);
    QObject::connect(_imp->standInRefillTimer, &QTimer::timeout, this, [this]() { update(); });

    _imp->policyHoldTimer = new QTimer(this);
    _imp->policyHoldTimer->setSingleShot(true);
    _imp->policyHoldTimer->setInterval(kPolicyHoldMs);
    QObject::connect(_imp->policyHoldTimer, &QTimer::timeout, this, [this]() { releasePolicyHold(); });
    _imp->policyEditsTimer = new QTimer(this);
    _imp->policyEditsTimer->setSingleShot(true);
    _imp->policyEditsTimer->setInterval(kPolicyHoldMs);
    QObject::connect(_imp->policyEditsTimer, &QTimer::timeout, this, [this]() { runPolicyEdits(); });

    Implementation* imp = _imp.get();
    _imp->loadThread = std::thread([this, imp]() {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(imp->loadWakeMutex);
                imp->loadWake.wait(lock, [imp]() { return imp->loadQuit || imp->renderer.hasPendingStageLoads(); });
                if (imp->loadQuit) {
                    return;
                }
            }
            const U64 loadRound = ++imp->loadRoundsTaken;
            imp->renderer.serviceStageLoads([imp]() { return imp->loadQuit.load(); });
            if (imp->loadQuit) {
                return;
            }
            imp->renderer.countCommittedStageLoads([imp]() { return imp->loadQuit.load(); });
            {
                SceneDrawRules rules;
                U64 generation = 0;
                {
                    std::lock_guard<std::mutex> lock(imp->drawRulesMutex);
                    rules = imp->syncedDrawRules;
                    generation = imp->drawRulesGeneration;
                }
                if (SceneOps::drawRulesNeedStage(rules)) {
                    const std::function<bool()> cancelled = [imp, generation]() {
                        if (imp->loadQuit) {
                            return true;
                        }
                        // Newer rules are matched by the worker, on the whole stage.
                        std::lock_guard<std::mutex> lock(imp->drawRulesMutex);

                        return imp->drawRulesGeneration != generation;
                    };
                    imp->matchDrawRules(this, rules, generation, 0, 0, cancelled, true);
                }
            }
            // Payloads without extent hints leave nothing to frame until one of them loads.
            const U64 loadEditCount = imp->renderer.getStageLoadEditCount();
            imp->countLoadedLayers();
            const SceneViewportRenderer::FrameBounds bounds = imp->renderer.isFramed() ? SceneViewportRenderer::FrameBounds() : imp->renderer.computeFrameBounds(std::vector<std::string>(), imp->renderer.getTimeCode());
            // Dropped by Qt if the widget is gone by then.
            imp->postToView([this, bounds, loadEditCount, loadRound]() { onStageLoadsServiced(bounds, loadEditCount, loadRound); });
        }
    });
    _imp->worker = std::thread([this, imp]() {
        // What the draw rules were last matched for, completely, and the scene the stage last took.
        bool rulesMatched = false;
        SceneDrawRules matchedRules;
        ScenePayload matchedFor;
        const std::function<bool()> newerRequest = [imp]() {
            std::lock_guard<std::mutex> lock(imp->queueMutex);

            return imp->quit || imp->hasPending;
        };
        for (;;) {
            ScenePayload payload;
            U64 serial = 0;
            LiveTextureSourceList liveTextures;
            double frame = 0.;
            double framesPerSecond = 0.;
            bool sync = false;
            U64 framingId = 0;
            std::vector<std::string> framingSelection;
            bool pivot = false;
            bool stageEdit = false;
            SceneLoadSetPtr loadSet;
            SceneLoadReachPtr reach;
            {
                std::unique_lock<std::mutex> lock(imp->queueMutex);
                imp->queueChanged.wait(lock, [imp]() { return imp->quit || imp->hasPending || imp->pendingStageEdit || (imp->pendingFramingId != 0) || imp->pendingPivot; });
                if (imp->quit) {
                    return;
                }
                sync = imp->hasPending;
                stageEdit = imp->pendingStageEdit;
                imp->pendingStageEdit = false;
                if (sync) {
                    payload = imp->pending;
                    imp->pending = ScenePayload();
                    imp->hasPending = false;
                    serial = imp->pendingSerial;
                    loadSet.swap(imp->pendingLoadSet);
                    reach.swap(imp->pendingReach);
                    liveTextures.swap(imp->pendingLiveTextures);
                    frame = imp->pendingFrame;
                    framesPerSecond = imp->pendingFramesPerSecond;
                }
                framingId = imp->pendingFramingId;
                imp->pendingFramingId = 0;
                framingSelection.swap(imp->pendingFramingSelection);
                pivot = imp->pendingPivot;
                imp->pendingPivot = false;
            }
            if (sync) {
                std::string error;
                bool ok;
                imp->renderer.setSyncEvaluatedFor(loadSet, reach);
                if (liveTextures.empty()) {
                    ok = imp->renderer.syncScene(payload, &error, serial);
                } else {
                    LiveTextureStore::instance().prepare(liveTextures, frame);
                    liveTextures.clear();
                    ok = imp->renderer.syncScene(payload, frame, framesPerSecond, &error, serial);
                }
                const QString qerror = QString::fromStdString(error);
                // The first framing lands with the sync, so the first frame drawn is framed.
                const SceneViewportRenderer::FrameBounds bounds = (!ok || imp->renderer.isFramed()) ? SceneViewportRenderer::FrameBounds() : imp->renderer.computeFrameBounds(std::vector<std::string>(), imp->renderer.getTimeCode());
                // A sync the stage skipped, as evaluated for loads it no longer has, leaves the
                // stage on the scene before: the scene evaluated again comes as a new request.
                const bool taken = ok && (imp->renderer.getStageSyncSerial() >= serial);
                const SceneDrawRules& rules = payload.getDrawRules();
                bool matches = false;
                bool needsStage = false;
                U64 generation = 0;
                U64 matchId = 0;
                U64 awaitedMatch = 0;
                if (taken) {
                    const bool stackChanged = !payload.isSameStack(matchedFor);
                    needsStage = SceneOps::drawRulesNeedStage(rules);
                    matchedFor = payload;
                    if (!rulesMatched || (rules != matchedRules) || (stackChanged && needsStage)) {
                        matches = true;
                        generation = imp->publishDrawRules(rules);
                        matchId = ++imp->matchesIssued;
                        // A frame of the stage before still shows the policy matched on it.
                        awaitedMatch = stackChanged ? matchId : 0;
                    }
                }
                if (matches && !needsStage) {
                    // Plain paths match at once: the policy lands before the sync does.
                    rulesMatched = imp->matchDrawRules(this, rules, generation, matchId, serial, newerRequest, false);
                    matchedRules = rules;
                }
                imp->countLoadedLayers();
                // Dropped by Qt if the widget is gone by then.
                imp->postToView([this, serial, ok, qerror, bounds, awaitedMatch]() { onSynced(serial, ok, qerror, bounds, awaitedMatch); });
                if (matches && needsStage) {
                    rulesMatched = imp->matchDrawRules(this, rules, generation, matchId, serial, newerRequest, false);
                    matchedRules = rules;
                }
            }
            if (stageEdit && !sync && imp->renderer.refreshStageEdits()) {
                imp->postToView([this]() { update(); });
            }
            if (framingId != 0) {
                const SceneViewportRenderer::FrameBounds bounds = imp->renderer.computeFrameBounds(framingSelection, imp->renderer.getTimeCode());
                imp->postToView([this, framingId, bounds]() { onFramingComputed(framingId, bounds); });
            }
            if (pivot) {
                imp->renderer.computeFrameBounds(std::vector<std::string>(), imp->renderer.getTimeCode());
            }
        }
    });
    // A progressive render's new frame repaints.
    _imp->renderer.setRefineListener([this, imp = _imp.get()]() {
        imp->postToView([this]() { update(); });
    });
    // A level set's isosurface meshed for the view reaches the stage as a stage edit.
    _imp->geoDisplay->setMeshListener([imp = _imp.get()]() {
        {
            std::lock_guard<std::mutex> lock(imp->queueMutex);
            imp->pendingStageEdit = true;
        }
        imp->queueChanged.notify_one();
    });
#ifdef NATRON_HAVE_GPU
    // A view's GL hand-off keeps the GPU from being recreated; a hidden view never paints to let a lost one go.
    static std::once_flag lossReleaser;
    std::call_once(lossReleaser, []() {
        GpuContext::addLossReleaser([]() {
            QCoreApplication* app = QCoreApplication::instance();
            if (!app) {
                return;
            }
            QMetaObject::invokeMethod(app, []() {
                const QWidgetList widgets = QApplication::allWidgets();
                for (QWidget* widget : widgets) {
                    SceneViewport* view = qobject_cast<SceneViewport*>(widget);
                    if (view && view->_imp->glInitialized && view->context()) {
                        view->makeCurrent();
                        view->_imp->renderer.releaseLostDevice();
                        view->doneCurrent();
                    }
                } }, Qt::QueuedConnection);
        });
    });
#endif
    createDisplayActions();
    publishState();
}

SceneViewport::~SceneViewport()
{
    Q_EMIT closing();
    _imp->attribPaint.reset();
    _imp->closeView();
    _imp->renderer.watchLivePaint(std::function<void()>());
    _imp->drawStates.reset();
    _imp->renderer.setRefineListener(std::function<void()>());
    _imp->geoDisplay->setMeshListener(std::function<void()>());
    // Every thread is told before any is waited for: the worker's sync may wait for a frame, and
    // the load batch gives up on the files it is opening.
    {
        std::lock_guard<std::mutex> lock(_imp->queueMutex);
        _imp->quit = true;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
        _imp->loadQuit = true;
    }
    _imp->renderer.stopLoadPacing();
    ++_imp->rendererSwitchLatest;
    _imp->renderer.cancelBackgroundFrame();
    _imp->queueChanged.notify_all();
    _imp->loadWake.notify_all();
    _imp->closing = true;
    // The overlay job holds nothing of the viewport, so it is only told to stop: it finishes on
    // its pool thread after the viewport is gone, and its watcher, destroyed with the viewport,
    // drops its result.
    _imp->abortPaintJob();
    releaseView();
    if (_imp->renderLoop) {
        _imp->presentPacer.clear();
        Implementation* imp = _imp.get();
        _imp->closedRenderLoop = _imp->detachRenderLoop([imp]() { imp->releaseRenderContext(); });
    }
    // The worker may be closing the scene it last synced, and the load thread opening a file:
    // the teardown joins them, then the render thread, then destroys the rest, once no engine of
    // this view waits to be destroyed.
    std::shared_ptr<Implementation::ClosedView> closed = std::make_shared<Implementation::ClosedView>();
    closed->worker = std::move(_imp->worker);
    closed->loadThread = std::move(_imp->loadThread);
    closed->renderLoop = std::move(_imp->closedRenderLoop);
    const SceneViewportRenderer* renderer = &_imp->renderer;
    closed->imp = std::move(_imp);
    EngineGraveyard::instance().releaseAfter(renderer, std::move(closed));
}

void
SceneViewport::requestSync(const ScenePayload& payload,
                           const QString& error,
                           bool keepsFrame)
{
    _imp->requestedError = error;
    _imp->composesInPlace = !payload.isEmpty() && error.isEmpty() && payload.isSameStack(_imp->requestedPayload);
    const SceneDrawRules& rules = payload.getDrawRules();
    const bool mayMatch = (rules != _imp->requestedPayload.getDrawRules()) || (!payload.isSameStack(_imp->requestedPayload) && SceneOps::drawRulesNeedStage(rules));
    _imp->requestedPayload = payload;
    LiveTextureSourceList liveTextures = SceneOps::getLiveTextures(payload);
    _imp->requestedLiveTextures = !liveTextures.empty();
    if (!_imp->requestedLiveTextures && (_imp->framesPerSecond > 0.)) {
        _imp->renderer.setFrame(_imp->frame, _imp->framesPerSecond);
    }
    {
        std::lock_guard<std::mutex> lock(_imp->queueMutex);
        _imp->pending = payload;
        _imp->hasPending = true;
        _imp->pendingLiveTextures.swap(liveTextures);
        _imp->pendingFrame = _imp->frame;
        _imp->pendingFramesPerSecond = _imp->framesPerSecond;
        if (_imp->syncedSerial >= _imp->requestedSerial) {
            _imp->syncTimer.start();
        }
        _imp->pendingSerial = ++_imp->requestedSerial;
        if (mayMatch) {
            _imp->policyRequestSerial = _imp->requestedSerial;
        }
        _imp->pendingLoadSet = payload.isEmpty() ? SceneLoadSetPtr() : _imp->requestedLoadSet;
        _imp->pendingReach = payload.isEmpty() ? SceneLoadReachPtr() : _imp->requestedReach;
        _imp->sentLoadSet = _imp->pendingLoadSet;
        _imp->sentReach = _imp->pendingReach;
    }
    _imp->requestedLoadSet.reset();
    _imp->requestedReach.reset();
    if (!keepsFrame) {
        // A frame of the stage this sync replaces is not worth the rest of its passes.
        _imp->renderer.stopBackgroundFrame();
    }
    _imp->queueChanged.notify_one();
    publishState();
    if (!_imp->renderer.hasScene()) {
        // The composing status goes up without waiting for the worker.
        update();
    }
}

void
SceneViewport::publishPaintCounters()
{
    const LiveTextureStore::Stats stats = LiveTextureStore::instance().getStats();
    setProperty("natronSceneSyncCount", QVariant::fromValue<qulonglong>(_imp->syncCount));
    setProperty("natronLastSyncMs", QVariant::fromValue<qlonglong>(_imp->lastSyncMs));
    setProperty("natronLiveTextureBytes", QVariant::fromValue<qulonglong>(stats.bytes));
    setProperty("natronLiveTextureVersions", QVariant::fromValue<qulonglong>(stats.versions));
    setProperty("natronLiveTextureMaxVersionsPerKey", QVariant::fromValue<qulonglong>(stats.maxVersionsPerKey));
    setProperty("natronLivePrepareCount", QVariant::fromValue<qulonglong>(stats.prepareCount));
    setProperty("natronPaintPagesBytes", QVariant::fromValue<qulonglong>(TexelPages::sharedResidentBytes()));
    setProperty("natronLivePaintRung", _imp->renderer.getLivePaintRung());
    setProperty("natronLivePatchReadbacks", QVariant::fromValue<qulonglong>(_imp->renderer.getLivePatchReadbacks()));
    // Each link a stroke's texels take to the texture Storm samples, so a break shows where it is.
    setProperty("natronLiveHeldRewrites", QVariant::fromValue<qulonglong>(stats.heldRewrites));
    setProperty("natronLiveHeldRewritesUntargeted", QVariant::fromValue<qulonglong>(stats.heldRewritesUntargeted));
    setProperty("natronLiveHeldTexturesWritten", QVariant::fromValue<qulonglong>(stats.heldTexturesWritten));
    const LivePaintFeed::Stats feed = LivePaintFeed::instance().getStats();
    setProperty("natronLiveFeedWanted", QVariant::fromValue<qulonglong>(feed.wanted));
    setProperty("natronLiveFeedUnwanted", QVariant::fromValue<qulonglong>(feed.unwanted));
    setProperty("natronLiveFeedHostQueued", QVariant::fromValue<qulonglong>(feed.hostQueued));
    setProperty("natronLivePatchUploads", QVariant::fromValue<qulonglong>(_imp->renderer.getLivePatchUploadCount()));
    setProperty("natronLiveHostDeliveries", QVariant::fromValue<qulonglong>(_imp->renderer.getLiveHostDeliveryCount()));
    setProperty("natronLiveDeviceDeliveries", QVariant::fromValue<qulonglong>(_imp->renderer.getLiveDeviceDeliveryCount()));
    const StormLiveTextureLookups lookups = getStormLiveTextureLookups();
    setProperty("natronLiveLookupsFound", QVariant::fromValue<qulonglong>(lookups.found));
    setProperty("natronLiveLookupsUnrecorded", QVariant::fromValue<qulonglong>(lookups.unrecorded));
    setProperty("natronLiveLookupsUnheld", QVariant::fromValue<qulonglong>(lookups.unheld));
    setProperty("natronLiveLookupsMismatched", QVariant::fromValue<qulonglong>(lookups.mismatched));
    setProperty("natronCountersPublishedMs", QVariant::fromValue<qlonglong>(QDateTime::currentMSecsSinceEpoch()));
}

namespace {
// VmRSS of /proc/self/status in kB, or -1.
qlonglong
residentKb()
{
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.compare(0, 6, "VmRSS:") == 0) {
            try {
                return std::stoll(line.substr(6));
            } catch (const std::exception&) {
                return -1;
            }
        }
    }

    return -1;
}
} // anon namespace

void
SceneViewport::publishPaintAttribution()
{
    const TexturePaintBase::PaintMemoryStats paint = TexturePaintBase::getPaintMemoryStats();
    const auto publish = [this](const char* name, quint64 value) {
        setProperty(name, QVariant::fromValue<qulonglong>(value));
    };
    publish("natronPaintNodes", paint.nodes);
    publish("natronPaintRenderCount", paint.renders);
    publish("natronPaintTileBuildCount", paint.tileBuilds);
    publish("natronPaintStrokeCommits", paint.strokeCommits);
    publish("natronDirectReplayCount", paint.directReplays);
    publish("natronDirectPrivateReplayCount", paint.directPrivateReplays);
    publish("natronDirectLiveRestartCount", paint.directLiveRestarts);
    publish("natronDirectDabsLaidCount", paint.directDabsLaid);
    publish("natronDirectPaints", paint.directPaints);
    publish("natronDirectPublishCount", paint.directPublishes);
    publish("natronDirectBusy", paint.directBusy);
    publish("natronDirectJournalBytes", paint.journalBytes);
    publish("natronDirectJournalBudgetBytes", paint.journalBudgetBytes);
    publish("natronDirectBaseResidentBytes", paint.baseResidentBytes);
    publish("natronDirectBelowResidentBytes", paint.belowResidentBytes);
    publish("natronDirectPagesResidentBytes", paint.pagesResidentBytes);
    publish("natronDirectPagesSpilledBytes", paint.pagesSpilledBytes);
    publish("natronDirectCoverageBytes", paint.coverageBytes);
    publish("natronPaintPreparedResidentBytes", paint.preparedResidentBytes);
    publish("natronPaintPagesLimitBytes", TexelPages::sharedLimitBytes());
    publish("natronPaintBandBytes", TexelPages::bandCacheBytes());

    const TexturePaintBase::PaintPhaseStats phase = TexturePaintBase::getPaintPhaseStats();
    publish("natronGpuDabStrokes", phase.gpuDabStrokes);
    QVariantMap fallbacks;
    for (const std::pair<const std::string, quint64>& reason : phase.gpuDabFallbacks) {
        fallbacks.insert(QString::fromStdString(reason.first), QVariant::fromValue<qulonglong>(reason.second));
    }
    setProperty("natronGpuDabFallbacks", fallbacks);
    const auto reasons = [](const std::map<std::string, quint64>& counts) {
        QVariantMap map;
        for (const std::pair<const std::string, quint64>& reason : counts) {
            map.insert(QString::fromStdString(reason.first), QVariant::fromValue<qulonglong>(reason.second));
        }

        return map;
    };
    setProperty("natronPaintPrepareOutcomes", reasons(phase.prepareOutcomes));
    setProperty("natronPaintPrepareAdoptions", reasons(phase.prepareAdoptions));
    setProperty("natronGpuDabMs", (double)phase.gpuDabNs / 1e6);
    setProperty("natronGpuDabDeviceMs", (double)phase.gpuDabDeviceNs / 1e6);
    setProperty("natronGpuDabHostMs", (double)phase.gpuDabHostNs / 1e6);
    publish("natronGpuDabSubmits", phase.gpuDabSubmits);
    publish("natronGpuDabLays", phase.gpuDabLays);
    publish("natronDabsWalked", phase.dabsWalked);
    publish("natronPaintBandDecodes", phase.bandDecodes);
    publish("natronGpuDabPagesRead", phase.pagesRead);
    publish("natronGpuDabPagesUploaded", phase.pagesUploaded);
    publish("natronGpuDabPagesReadBack", phase.pagesReadBack);
    publish("natronGpuComposeRingPagesRead", phase.composeAroundPagesRead);
    publish("natronGpuPagesFromResident", phase.pagesFromResident);
    publish("natronGpuClonePrefetchedPages", phase.sourcePagesPrefetched);
    publish("natronGpuClonePrefetchHits", phase.sourcePrefetchHits);
    publish("natronGpuCloneSourcePagesRead", phase.sourcePagesRead);
    publish("natronGpuDabSurfaceChunks", phase.surfaceChunks);

    const USDTexturePaintCache::TileIoStats tiles = USDTexturePaintCache::getTileIoStats();
    publish("natronTileReadCount", tiles.reads);
    publish("natronTileReadBytes", tiles.readBytes);
    publish("natronTileWriteCount", tiles.writes);
    publish("natronTileWriteBytes", tiles.writeBytes);

    publish("natronImageCacheBytes", appPTR ? appPTR->getCachesTotalMemorySize() : 0);
    publish("natronStormTextureBytes", StormTextureBudget::budget().getBasis().usedBytes);

    const TexturePaintBase::LiveAdoptStats adopt = TexturePaintBase::getLiveAdoptStats();
    publish("natronLiveAdoptCount", adopt.adopted);
    publish("natronLiveAdoptRefusedNoFinalPaint", adopt.refusedNoFinalPaint);
    publish("natronLiveAdoptRefusedNotFrozen", adopt.refusedNotFrozen);
    publish("natronLiveAdoptRefusedUnpatched", adopt.refusedUnpatched);
    publish("natronLiveAdoptRefusedNonPaintInvalid", adopt.refusedNonPaintInvalid);
    publish("natronLiveAdoptRefusedVaryingAtFreeze", adopt.refusedVaryingAtFreeze);
    publish("natronLiveAdoptRefusedVaryingNow", adopt.refusedVaryingNow);
    publish("natronLiveAdoptRefusedNonPaintChanged", adopt.refusedNonPaintChanged);
    publish("natronLiveAdoptRefusedIncompletePatch", adopt.refusedIncompletePatch);
    publish("natronLiveAdoptGuardBrokenNonPaint", adopt.guardBrokenNonPaint);
    publish("natronLiveAdoptGuardBrokenStrokes", adopt.guardBrokenStrokes);
    setProperty("natronLiveAdoptLastChange", QString::fromStdString(TexturePaintBase::getLiveAdoptLastChange()));

    const LargeBuffer::Stats large = LargeBuffer::getStats();
    publish("natronLargeBufferMappedBytes", large.mappedBytes);
    publish("natronLargeBufferMaps", large.maps);

    publishStrokePhases();

    const struct mallinfo2 heap = mallinfo2();
    publish("natronMallocArenaBytes", heap.arena);
    publish("natronMallocMmapBytes", heap.hblkhd);
    publish("natronMallocInUseBytes", heap.uordblks + heap.hblkhd);
    publish("natronMallocFreeBytes", heap.fordblks);
}

void
SceneViewport::publishStrokeTiming(bool finished)
{
    const Implementation::StrokeTiming& timing = _imp->strokeTiming;
    const auto percentile = [finished](const std::vector<double>& samples, double p) {
        return finished ? Implementation::StrokeTiming::percentile(samples, p) : QVariant();
    };
    const auto maximum = [finished](const std::vector<double>& samples) {
        return (finished && !samples.empty()) ? QVariant(*std::max_element(samples.begin(), samples.end())) : QVariant();
    };
    setProperty("natronStrokeFrames", QVariant::fromValue<qulonglong>(finished ? timing.frames : 0));
    setProperty("natronStrokeMoves", QVariant::fromValue<qulonglong>(finished ? timing.moves : 0));
    setProperty("natronStrokeFrameIntervalP50Ms", percentile(timing.intervals, 0.5));
    setProperty("natronStrokeFrameIntervalP95Ms", percentile(timing.intervals, 0.95));
    setProperty("natronStrokeFrameIntervalMaxMs", maximum(timing.intervals));
    setProperty("natronStrokeMoveToFrameP50Ms", percentile(timing.latencies, 0.5));
    setProperty("natronStrokeMoveToFrameP95Ms", percentile(timing.latencies, 0.95));
    setProperty("natronStrokeMoveToFrameMaxMs", maximum(timing.latencies));
    QVariantList perMove;
    if (finished) {
        perMove.reserve(static_cast<qsizetype>(timing.moveLatencies.size()));
        for (const double ms : timing.moveLatencies) {
            perMove.push_back(ms);
        }
    }
    setProperty("natronStrokeMoveToFrameMs", perMove);
    QVariantList timeline;
    if (finished) {
        timeline.reserve(static_cast<qsizetype>(timing.moveTimeline.size()));
        const auto ms = [](double value) {
            return std::isnan(value) ? QVariant() : QVariant(value);
        };
        for (const Implementation::StrokeTiming::MoveTimes& move : timing.moveTimeline) {
            QVariantMap entry;
            entry.insert(QString::fromUtf8("notice"), ms(move.noticeMs));
            entry.insert(QString::fromUtf8("start"), ms(move.startMs));
            entry.insert(QString::fromUtf8("rendered"), ms(move.renderedMs));
            entry.insert(QString::fromUtf8("ready"), ms(move.readyMs));
            entry.insert(QString::fromUtf8("shown"), ms(move.shownMs));
            timeline.push_back(entry);
        }
    }
    setProperty("natronStrokeMoveTimeline", timeline);
}

void
SceneViewport::publishStrokePhases()
{
    const Implementation::StrokeTiming& timing = _imp->strokeTiming;
    const auto ms = [](quint64 ns) {
        return QVariant(static_cast<double>(ns) / 1e6);
    };
    QVariant paintInStroke;
    QVariant paintAfterPenUp;
    QVariant penUpSync;
    QVariant commit;
    QVariant penUpToFinal;
    QVariant penDownToFirst;
    if (timing.begun) {
        if (timing.haveFirstFrame) {
            penDownToFirst = std::chrono::duration<double, std::milli>(timing.firstPatchFrame - timing.penDownAt).count();
        }
        const TexturePaintBase::PaintPhaseStats now = TexturePaintBase::getPaintPhaseStats();
        const TexturePaintBase::PaintPhaseStats& begin = timing.phaseAtBegin;
        penUpSync = ms(now.penUpSyncNs - begin.penUpSyncNs);
        commit = ms(now.commitStrokeNs - begin.commitStrokeNs);
        if (timing.penUp) {
            paintInStroke = ms(timing.phaseAtPenUp.paintDirectNs - begin.paintDirectNs);
            paintAfterPenUp = ms(now.paintDirectNs - timing.phaseAtPenUp.paintDirectNs);
            if (timing.havePatchFrame) {
                penUpToFinal = std::chrono::duration<double, std::milli>(timing.lastPatchFrame - timing.penUpAt).count();
            }
        }
    }
    setProperty("natronStrokePaintDirectInStrokeMs", paintInStroke);
    setProperty("natronStrokePaintDirectAfterPenUpMs", paintAfterPenUp);
    setProperty("natronStrokePenUpSyncMs", penUpSync);
    setProperty("natronStrokeCommitMs", commit);
    setProperty("natronPenUpToFinalFrameMs", penUpToFinal);
    setProperty("natronPenDownToFirstFrameMs", penDownToFirst);

    using Clock = Implementation::StrokeTiming::Clock;
    const TexturePaintBase::PaintPhaseStats now = TexturePaintBase::getPaintPhaseStats();
    const auto since = [](Clock::time_point from, Clock::time_point to) {
        return QVariant(std::chrono::duration<double, std::milli>(to - from).count());
    };
    // A moment the stats hold, relative to from, when it came after it: an earlier one is another
    // stroke's.
    const auto at = [](Clock::time_point from, quint64 atNs) {
        const quint64 fromNs = (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(from.time_since_epoch()).count();

        return (atNs >= fromNs) ? QVariant(static_cast<double>(atNs - fromNs) / 1e6) : QVariant();
    };
    QVariant firstQueued, firstStarted, firstSubmitted, firstHandOff;
    QVariant finalQueued, finalStarted, finalEnded, finalEvaluate, finalLayHost, finalLayDevice, finalSyncHeld, finalCompose;
    QVariant toDevice, toHost, toIdle, refreshOverlays;
    QVariant syncStart, syncLanded, syncRewritten, syncPublishHost;
    QVariant balance, balanceEvicted, trimStart, trimEnd;
    QVariant finalHandOff, finalPublished, finalWritten, hostChanged, toChangedHost, toFinalPixels;
    QVariant finalSequence, finalSequenceWritten, finalSequenceFrame, nonFinalHandOff, catchUpPaint;
    QVariant firstDabs, firstDabMisses, firstDabsWithoutPages, firstEmptyBatches, firstSubmits;
    QVariant finalWorkEnded, finalCompletion, arrivalTaken, arrivalStartedFrame;
    QVariant pressToHandler, handlerReturned, syncShownHold;
    QVariant firstEvaluate, firstLayHost, firstLayDevice, firstSyncHeld, firstCompose;
    QVariant finalCompletionEnded, penUpHandler, strokePaints, strokePaintMax, penUpPaints, penUpPaintMax, penUpPaintTotal;
    QVariant strokeMainEvents, strokeMainBusy, strokeMainLongest, penUpMainEvents, penUpMainBusy, penUpMainLongest;
    // Each as {at, ms, what}, at in ms since the window opened.
    const auto mainEvents = [](const MainThreadEventProbe::Report& report, QVariant* events, QVariant* busy, QVariant* longest) {
        if (!report.valid) {
            return;
        }
        *events = QVariant::fromValue<qulonglong>(report.events);
        *busy = report.busyMs;
        QVariantList list;
        for (const MainThreadEventProbe::Event& event : report.longest) {
            QVariantMap entry;
            entry.insert(QString::fromUtf8("at"), event.startMs);
            entry.insert(QString::fromUtf8("ms"), event.ms);
            entry.insert(QString::fromUtf8("what"), event.what);
            list.push_back(entry);
        }
        *longest = list;
    };
    if (timing.begun) {
        const TexturePaintBase::PaintPhaseStats& begin = timing.phaseAtBegin;
        firstQueued = at(timing.penDownAt, now.firstPaintQueuedAtNs);
        pressToHandler = since(timing.strokePressAt, timing.penDownAt);
        handlerReturned = since(timing.penDownAt, timing.penDownReturnedAt);
        firstStarted = at(timing.penDownAt, now.firstPaintStartedAtNs);
        firstSubmitted = at(timing.penDownAt, now.firstPaintSubmittedAtNs);
        if (firstSubmitted.isValid()) {
            firstHandOff = QString::fromUtf8(TexturePaintBase::handOffReasonName(now.firstHandOff));
            firstDabs = QVariant::fromValue<qulonglong>(now.firstPaintDabs);
            firstDabMisses = QVariant::fromValue<qulonglong>(now.firstPaintDabMisses);
            firstDabsWithoutPages = QVariant::fromValue<qulonglong>(now.firstPaintDabsWithoutPages);
            firstEmptyBatches = QVariant::fromValue<qulonglong>(now.firstPaintEmptyBatches);
            firstSubmits = QVariant::fromValue<qulonglong>(now.firstPaintSubmits);
            firstEvaluate = ms(now.firstEvaluateNs);
            firstLayHost = ms(now.firstLayHostNs);
            firstLayDevice = ms(now.firstLayDeviceNs);
            firstSyncHeld = ms(now.firstSyncHeldNs);
            firstCompose = ms(now.firstComposeNs);
        }
        strokePaints = QVariant::fromValue<qulonglong>(timing.strokePaints);
        strokePaintMax = timing.strokePaintMaxMs;
        balance = ms(now.balanceNs - begin.balanceNs);
        balanceEvicted = QVariant::fromValue<qulonglong>(now.balancePagesEvicted - begin.balancePagesEvicted);
        syncPublishHost = ms(now.syncPublishHostNs - begin.syncPublishHostNs);
        if (timing.penUp) {
            finalQueued = at(timing.penUpAt, now.finalPaintQueuedAtNs);
            finalStarted = at(timing.penUpAt, now.finalPaintStartedAtNs);
            finalEnded = at(timing.penUpAt, now.finalPaintEndedAtNs);
            if (finalEnded.isValid()) {
                finalEvaluate = ms(now.finalEvaluateNs);
                finalLayHost = ms(now.finalLayHostNs);
                finalLayDevice = ms(now.finalLayDeviceNs);
                finalSyncHeld = ms(now.finalSyncHeldNs);
                finalCompose = ms(now.finalComposeNs);
                finalHandOff = QString::fromUtf8(TexturePaintBase::handOffReasonName(now.finalHandOff));
            }
            finalPublished = at(timing.penUpAt, now.finalDeliveryPublishedAtNs);
            finalWorkEnded = at(timing.penUpAt, now.finalWorkEndedAtNs);
            finalCompletion = at(timing.penUpAt, now.finalCompletionAtNs);
            finalCompletionEnded = at(timing.penUpAt, now.finalCompletionEndedAtNs);
            if (timing.penUpHandlerMs >= 0.) {
                penUpHandler = timing.penUpHandlerMs;
            }
            penUpPaints = QVariant::fromValue<qulonglong>(timing.penUpPaints);
            penUpPaintMax = timing.penUpPaintMaxMs;
            penUpPaintTotal = timing.penUpPaintTotalMs;
            mainEvents(timing.mainDuringStroke, &strokeMainEvents, &strokeMainBusy, &strokeMainLongest);
            mainEvents(MainThreadEventProbe::report(), &penUpMainEvents, &penUpMainBusy, &penUpMainLongest);
            if (timing.haveArrival) {
                arrivalTaken = since(timing.penUpAt, timing.lastArrival);
                arrivalStartedFrame = timing.arrivalStartedFrame;
            }
            finalWritten = at(timing.penUpAt, _imp->renderer.getLiveLastDeliveryWrittenAtNs());
            nonFinalHandOff = at(timing.penUpAt, now.nonFinalHandOffAtNs);
            catchUpPaint = at(timing.penUpAt, now.catchUpPaintAtNs);
            // The stroke's final delivery, once published after pen-up: when it was written here and
            // the frame that first showed it.
            const bool finalOfStroke = (now.finalDeliverySequence != 0) && at(timing.penUpAt, now.finalDeliveryPublishedAtNs).isValid();
            if (finalOfStroke) {
                finalSequence = QVariant::fromValue<qulonglong>(now.finalDeliverySequence);
                if (_imp->renderer.getLiveFinalSequence() == now.finalDeliverySequence) {
                    finalSequenceWritten = at(timing.penUpAt, _imp->renderer.getLiveFinalWrittenAtNs());
                }
                if (timing.haveFinalFrame && (timing.shownFinalSequence == now.finalDeliverySequence)) {
                    finalSequenceFrame = since(timing.penUpAt, timing.finalFrame);
                }
            }
            /*
             * The final frame shows the final delivery; a later frame counts only when it changed
             * pixels: a delivery of texels laid since the one before, or host texels that differ
             * from those the view held, known only while the views compare them.
             */
            const bool counting = LivePaintGl::countsHostTexelsChanged();
            if (counting) {
                hostChanged = QVariant::fromValue<qulonglong>(_imp->renderer.getLiveHostTexelsChanged() - timing.hostTexelsChangedAtPenUp);
                if (timing.haveChangedHostFrame) {
                    toChangedHost = since(timing.penUpAt, timing.lastChangedHostFrame);
                }
            }
            std::optional<Clock::time_point> last;
            const auto later = [&last](bool have, Clock::time_point frame) {
                if (have && (!last || (frame > *last))) {
                    last = frame;
                }
            };
            later(finalSequenceFrame.isValid(), timing.finalFrame);
            later(timing.haveLaidFrame, timing.lastLaidFrame);
            later(counting ? timing.haveChangedHostFrame : timing.haveHostFrame, counting ? timing.lastChangedHostFrame : timing.lastHostFrame);
            if (last) {
                toFinalPixels = since(timing.penUpAt, *last);
            }
            if (timing.haveDeviceFrame) {
                toDevice = since(timing.penUpAt, timing.lastDeviceFrame);
            }
            if (timing.haveHostFrame) {
                toHost = since(timing.penUpAt, timing.lastHostFrame);
            }
            toIdle = at(timing.penUpAt, now.paintIdleAtNs);
            if (timing.refreshOverlaysMs >= 0.) {
                refreshOverlays = timing.refreshOverlaysMs;
            }
            syncStart = at(timing.penUpAt, now.syncStartedAtNs);
            syncLanded = at(timing.penUpAt, now.syncLandedAtNs);
            syncRewritten = at(timing.penUpAt, now.syncRewrittenAtNs);
            trimStart = at(timing.penUpAt, now.trimStartedAtNs);
            trimEnd = at(timing.penUpAt, now.trimEndedAtNs);
            if (syncStart.isValid()) {
                syncShownHold = ms(now.syncShownHoldNs);
            }
        }
    }
    {
        static const char* const arrivalNames[] = { "natronStrokeArrivalsStarted", "natronStrokeArrivalsRunning", "natronStrokeArrivalsInFlight", "natronStrokeArrivalsReady", "natronStrokeArrivalsRefused" };
        static_assert(sizeof(arrivalNames) / sizeof(arrivalNames[0]) == Implementation::StrokeTiming::eArrivalOutcomes, "a name per outcome");
        for (int outcome = 0; outcome < Implementation::StrokeTiming::eArrivalOutcomes; ++outcome) {
            setProperty(arrivalNames[outcome], timing.begun ? QVariant::fromValue<qulonglong>(timing.arrivals[outcome]) : QVariant());
        }
    }
    // The frames from the press to the first frame showing the stroke's paint, relative to the press.
    QVariantList penDownFrames;
    if (timing.begun) {
        const auto toNs = [](Clock::time_point at) {
            return (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
        };
        const quint64 fromNs = toNs(timing.strokePressAt);
        const quint64 untilNs = toNs(timing.haveFirstFrame ? timing.firstPatchFrame : (timing.penUp ? timing.penUpAt : Clock::now()));
        const auto relative = [fromNs](quint64 ns) {
            return QVariant((static_cast<double>(ns) - static_cast<double>(fromNs)) / 1e6);
        };
        for (const SceneViewportRenderer::FrameTimes& frame : _imp->renderer.getFrameTimes(fromNs, untilNs)) {
            QVariantMap entry;
            entry[QString::fromUtf8("startMs")] = relative(frame.startNs);
            entry[QString::fromUtf8("endMs")] = relative(frame.endNs);
            entry[QString::fromUtf8("passes")] = frame.passes;
            entry[QString::fromUtf8("streamBytes")] = QVariant::fromValue<qulonglong>(frame.streamBytes);
            entry[QString::fromUtf8("streamMs")] = ms(frame.streamNs);
            entry[QString::fromUtf8("deliveries")] = QVariant::fromValue<qulonglong>(frame.deliveries);
            entry[QString::fromUtf8("consumeMs")] = ms(frame.consumeNs);
            entry[QString::fromUtf8("chooseMs")] = ms(frame.chooseNs);
            entry[QString::fromUtf8("importMs")] = ms(frame.importNs);
            entry[QString::fromUtf8("waitMs")] = ms(frame.waitNs);
            entry[QString::fromUtf8("writeMs")] = ms(frame.writeNs);
            entry[QString::fromUtf8("mipsMs")] = ms(frame.mipsNs);
            entry[QString::fromUtf8("warmMs")] = ms(frame.warmNs);
            entry[QString::fromUtf8("executeMs")] = ms(frame.executeNs);
            penDownFrames.push_back(entry);
        }
    }
    setProperty("natronPenDownFrames", timing.begun ? QVariant(penDownFrames) : QVariant());
    setProperty("natronPenDownPressToHandlerMs", pressToHandler);
    setProperty("natronPenDownHandlerReturnedMs", handlerReturned);
    setProperty("natronPenUpSyncShownHoldMs", syncShownHold);
    setProperty("natronStrokeFirstPaintQueuedMs", firstQueued);
    setProperty("natronStrokeFirstPaintStartedMs", firstStarted);
    setProperty("natronStrokeFirstPaintSubmittedMs", firstSubmitted);
    setProperty("natronStrokeFirstHandOff", firstHandOff);
    setProperty("natronStrokeFinalPaintQueuedMs", finalQueued);
    setProperty("natronStrokeFinalPaintStartedMs", finalStarted);
    setProperty("natronStrokeFinalPaintEndedMs", finalEnded);
    setProperty("natronStrokeFinalEvaluateMs", finalEvaluate);
    setProperty("natronStrokeFinalLayHostMs", finalLayHost);
    setProperty("natronStrokeFinalLayDeviceMs", finalLayDevice);
    setProperty("natronStrokeFinalSyncHeldMs", finalSyncHeld);
    setProperty("natronStrokeFinalComposeMs", finalCompose);
    setProperty("natronStrokeFinalHandOff", finalHandOff);
    setProperty("natronStrokeFinalDeliveryPublishedMs", finalPublished);
    setProperty("natronStrokeFinalDeliveryWrittenMs", finalWritten);
    setProperty("natronPenUpFinalDeliverySeq", finalSequence);
    setProperty("natronPenUpFinalDeliveryWrittenMs", finalSequenceWritten);
    setProperty("natronPenUpFinalDeliveryFrameMs", finalSequenceFrame);
    setProperty("natronPenUpNonFinalHandOffMs", nonFinalHandOff);
    setProperty("natronPenUpCatchUpPaintMs", catchUpPaint);
    setProperty("natronStrokeFinalWorkEndedMs", finalWorkEnded);
    setProperty("natronStrokeFinalCompletionMs", finalCompletion);
    setProperty("natronPenUpLastArrivalTakenMs", arrivalTaken);
    setProperty("natronPenUpLastArrivalStartedFrame", arrivalStartedFrame);
    setProperty("natronStrokeFirstPaintDabs", firstDabs);
    setProperty("natronStrokeFirstPaintDabMisses", firstDabMisses);
    setProperty("natronStrokeFirstPaintDabsWithoutPages", firstDabsWithoutPages);
    setProperty("natronStrokeFirstPaintEmptyBatches", firstEmptyBatches);
    setProperty("natronStrokeFirstPaintSubmits", firstSubmits);
    setProperty("natronPenUpHostTexelsChanged", hostChanged);
    setProperty("natronPenUpToChangedHostFrameMs", toChangedHost);
    setProperty("natronPenUpToFinalPixelsFrameMs", toFinalPixels);
    setProperty("natronPenUpToFinalDeviceFrameMs", toDevice);
    setProperty("natronPenUpToHostFrameMs", toHost);
    setProperty("natronPenUpToIdleMs", toIdle);
    setProperty("natronStrokeRefreshOverlaysMs", refreshOverlays);
    setProperty("natronStrokeSyncStartMs", syncStart);
    setProperty("natronStrokeSyncLandedMs", syncLanded);
    setProperty("natronStrokeSyncRewrittenMs", syncRewritten);
    setProperty("natronStrokeSyncPublishHostMs", syncPublishHost);
    setProperty("natronStrokeBalanceMs", balance);
    setProperty("natronStrokeBalanceEvictedPages", balanceEvicted);
    setProperty("natronStrokeTrimStartMs", trimStart);
    setProperty("natronStrokeTrimEndMs", trimEnd);
    setProperty("natronStrokeFirstEvaluateMs", firstEvaluate);
    setProperty("natronStrokeFirstLayHostMs", firstLayHost);
    setProperty("natronStrokeFirstLayDeviceMs", firstLayDevice);
    setProperty("natronStrokeFirstSyncHeldMs", firstSyncHeld);
    setProperty("natronStrokeFirstComposeMs", firstCompose);
    setProperty("natronStrokeFinalCompletionEndedMs", finalCompletionEnded);
    setProperty("natronPenUpHandlerMs", penUpHandler);
    setProperty("natronStrokePaints", strokePaints);
    setProperty("natronStrokePaintMaxMs", strokePaintMax);
    setProperty("natronPenUpPaints", penUpPaints);
    setProperty("natronPenUpPaintMaxMs", penUpPaintMax);
    setProperty("natronPenUpPaintTotalMs", penUpPaintTotal);
    setProperty("natronStrokeMainEvents", strokeMainEvents);
    setProperty("natronStrokeMainBusyMs", strokeMainBusy);
    setProperty("natronStrokeMainLongest", strokeMainLongest);
    setProperty("natronPenUpMainEvents", penUpMainEvents);
    setProperty("natronPenUpMainBusyMs", penUpMainBusy);
    setProperty("natronPenUpMainLongest", penUpMainLongest);
}

void
SceneViewport::countHostTexelsChanged(bool count)
{
    LivePaintGl::setCountHostTexelsChanged(count);
}

void
SceneViewport::refreshPaintCounters()
{
    publishPaintCounters();
    publishPaintAttribution();
}

QVariantMap
SceneViewport::measureMallocTrim()
{
    const qlonglong before = residentKb();
    malloc_trim(0);
    const qlonglong after = residentKb();
    setProperty("natronRssBeforeTrimKb", before);
    setProperty("natronRssAfterTrimKb", after);
    QVariantMap measured;
    measured.insert(QString::fromUtf8("rssBeforeKb"), before);
    measured.insert(QString::fromUtf8("rssAfterKb"), after);

    return measured;
}

bool
SceneViewport::dumpMallocInfo(const QString& path)
{
    const std::filesystem::path file(path.toStdString());
    std::error_code ignored;
    if (file.has_parent_path()) {
        std::filesystem::create_directories(file.parent_path(), ignored);
    }
    FILE* out = std::fopen(file.c_str(), "w");
    if (!out) {
        return false;
    }
    const bool ok = (malloc_info(0, out) == 0);
    return (std::fclose(out) == 0) && ok;
}

void
SceneViewport::onSynced(U64 serial,
                        bool ok,
                        const QString& error,
                        const SceneViewportRenderer::FrameBounds& bounds,
                        U64 awaitedMatch)
{
    _imp->syncedSerial = std::max(_imp->syncedSerial, serial);
    ++_imp->syncCount;
    if (_imp->syncTimer.isValid() && (_imp->syncedSerial >= _imp->requestedSerial)) {
        _imp->lastSyncMs = _imp->syncTimer.elapsed();
        _imp->syncTimer.invalidate();
    }
    publishPaintCounters();
    _imp->editedPivotDirty = true;
    const bool firstOfNode = (_imp->newNodeSerial != 0) && (serial >= _imp->newNodeSerial);
    if (firstOfNode) {
        _imp->newNodeSerial = 0;
    }
    // Any other sync draws with the policy the view has until the new one lands: playback and
    // scrubbing never stop drawing. An overtaken one is drawn at once too.
    if (firstOfNode && (serial == _imp->requestedSerial) && (awaitedMatch != 0) && ((awaitedMatch > _imp->appliedMatch) || (_imp->drawStates && (_imp->drawStates->getOutstandingCount() > 0)))) {
        holdStageUntilMatch(awaitedMatch);
    }
    wakeLoadsAskedBeforeStage();
    // The synced stage may name another renderer for Scene Default.
    followSceneRenderer();
    if (_imp->previewAwaitsSync && (serial > _imp->previewSerial)) {
        // A good sync normally drops the preview with the stage update; this covers a failed one
        // and one synced before the drag's write was known to the renderer.
        _imp->previewAwaitsSync = false;
        _imp->previewTimer->stop();
        _imp->clearPreview();
        update();
    }
    if (componentsPickable() && !_imp->componentSelection.empty() && (_imp->geoDisplay->componentConvert() != _imp->highlightConvert)) {
        const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
        if (convert && convert->detail()) {
            const GeoComponentSelection pruned = pruneComponentSelection(*convert->detail(), _imp->componentSelection);
            if (pruned != _imp->componentSelection) {
                setComponentSelection(pruned);
            }
        }
        refreshComponentState();
    }
    if (_imp->geoPickOwed && _imp->geoDisplay->hasGeometry()) {
        publishGeoPick();
    }
    serviceDeferredInput();
    if (serial != _imp->requestedSerial) {
        // A newer request is on its way, but this one is drawn meanwhile: in playback each frame's
        // request is overtaken by the next before its sync ends, so drawing only caught-up syncs
        // would draw almost none. The renderer is consistent: the stage at the frame whose
        // textures were just rendered.
        publishState();
        if (ok) {
            update();
        }
        noteDrawPolicySettled();

        return;
    }
    _imp->error = ok ? _imp->requestedError : error;
    if (_imp->lockedMoveAwaitsSync && !_imp->cameraLock.active && (serial > _imp->lockedMoveSerial)) {
        // The stage has the written move: the camera's prim is where the view shows it.
        _imp->lockedMoveAwaitsSync = false;
        _imp->renderer.clearLookThroughTransform();
    }
    if (ok && _imp->renderer.hasScene() && !_imp->renderer.isFramed()) {
        _imp->renderer.applyFrameBounds(bounds);
        endLockOutsideLookThrough();
    }
    // With natronSceneLastPaintMs, lets a benchmark time an edit to the frame that shows it.
    setProperty("natronSceneSyncedAtMs", QVariant::fromValue<qlonglong>(QDateTime::currentMSecsSinceEpoch()));
    onFrameHoldCleared();
    Q_EMIT sceneSynced();
    noteDrawPolicySettled();
}

void
SceneViewport::followSceneRenderer()
{
    if (_imp->renderThreadBusy()) {
        _imp->followSceneOwed = true;

        return;
    }
    _imp->followSceneOwed = false;
    bool changed = false;
    bool busy = false;
    if (_imp->usesRenderThread && _imp->glInitialized && context()) {
        // Waiting here would wait out whatever the render thread runs before the job, a frame's
        // pass included.
        _imp->followSceneRunning = true;
        Implementation* imp = _imp.get();
        _imp->postToRenderThread([this, imp]() {
            bool jobBusy = false;
            bool jobChanged = false;
            runLogged("following the scene's renderer", [imp, &jobBusy, &jobChanged]() { jobChanged = imp->renderer.followSceneRenderer(&jobBusy); });
            // Dropped by Qt if the widget is gone by then.
            imp->postToView([this, jobChanged, jobBusy]() { onSceneRendererFollowed(jobChanged, jobBusy); });
        });

        return;
    }
    if (_imp->glInitialized && context()) {
        runWithEngineContext([this, &changed, &busy]() { changed = _imp->renderer.followSceneRenderer(&busy); });
    } else {
        changed = _imp->renderer.followSceneRenderer(&busy);
    }
    if (busy) {
        // A sync or a load holds the viewer lock, for as long as tens of seconds on a large stage.
        _imp->followSceneOwed = true;

        return;
    }
    if (changed) {
        publishState();
        publishActiveRenderer();
        update();
    }
}

void
SceneViewport::onSceneRendererFollowed(bool changed,
                                       bool busy)
{
    // Set by a followSceneRenderer() that came while the job ran, which may have been the holder
    // of the lock letting go after the job found it held.
    const bool askedMeanwhile = _imp->followSceneOwed;

    _imp->followSceneRunning = false;
    _imp->followSceneOwed = busy || askedMeanwhile;
    if (changed) {
        publishActiveRenderer();
    }
    if (_imp->renderThreadBusy()) {
        refreshPaintHold();

        return;
    }
    if (askedMeanwhile) {
        followSceneRenderer();
    }
    onFrameHoldCleared();
}

bool
SceneViewport::isSceneSynced() const
{
    if ((_imp->syncedSerial != _imp->requestedSerial) || (_imp->framingDone != _imp->framingRequested) || _imp->policyHeld() || !_imp->policyEdits.empty()) {
        return false;
    }
    // A view nobody sees takes nothing in until it is shown.
    const bool awaitsEngine = _imp->usesRenderThread && isVisible() && (width() > 0) && (height() > 0);

    if (awaitsEngine && (_imp->standInMode == Settings::eSceneStandInModeAlways)) {
        // No frame ever comes: the boxes are what shows the stage.
        return !_imp->renderThreadBusy() && _imp->renderer.isStandInListComplete();
    }

    // Between a fill's frame and the paint presenting it no frame is due, yet prims are still to come.
    const bool filling = (_imp->renderer.getActiveRendererId() == kRenderDelegateStormId) && _imp->renderer.isDrawFilling();

    return !awaitsEngine || (!_imp->renderThreadBusy() && !_imp->renderer.needsBackgroundFrame() && !_imp->presentPacer.pending() && !filling);
}

bool
SceneViewport::isStageSynced() const
{
    return _imp->syncedSerial == _imp->requestedSerial;
}

namespace {
// Storm draws for most of a second a frame on software GL, and the GUI thread waits out such a
// frame in a paint or, behind it on the GPU, when it next composes. Scripts need each frame's
// start and cost to tell a stall around the frames from the frames themselves, and the passes it
// ran and whether the fill was complete when it began to tell work from contention.
void
publishStormFrame(QObject* view,
                  double startMs,
                  double costMs,
                  int passes,
                  bool fillCompleteAtStart)
{
    // Several frames can begin between two polls; the list lets a poller find each of them.
    QVariantList frames = view->property("natronSceneStormFrames").toList();
    frames.append(QVariant(QVariantList { startMs, costMs, passes, fillCompleteAtStart }));
    while (frames.size() > 16) {
        frames.removeFirst();
    }
    view->setProperty("natronSceneStormFrames", frames);
    view->setProperty("natronSceneStormPaints", QVariant::fromValue<qulonglong>(view->property("natronSceneStormPaints").toULongLong() + 1));
}

// The clock and precision a script's own wall time has, so a frame starting in the same
// millisecond as a poll is still ordered against it.
double
epochMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count();
}
} // anonymous namespace

void
SceneViewport::startBackgroundFrame()
{
    /*
     * One frame on the GPU at a time, as the render loop watches one fence. A finished frame is
     * otherwise shown first, as the paint that shows it is held behind the next. Live paint may
     * render ahead while it waits, into the third target: finished in time, that frame replaces the
     * waiting one at the same vertical blank, where starting after the present would show it a
     * blank later.
     */
    const bool renderAhead = _imp->liveDeliveryOwed && _imp->presentPacer.mayRenderAhead();
    if (!_imp->usesRenderThread || _imp->renderThreadBusy() || (_imp->presentPacer.pending() && !renderAhead) || _imp->engineRetry->isActive() || !isVisible() || (_imp->syncedSerial < _imp->paintHeldUntilSerial) || _imp->stageAwaitsTakeIn() || _imp->policyHeld()) {
        return;
    }
    const int target = _imp->presentPacer.backTarget();
    if (target < 0) {
        return;
    }
    const qreal dpr = devicePixelRatio();
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    const QVariantList view = _imp->paintedView(w, h);
    _imp->noteView(view);
    _imp->updateStandInLatch(view);
    if (_imp->standInHoldsFrames()) {
        return;
    }
    bool viewOnly = false;
    if (!_imp->renderer.prepareBackgroundFrame(w, h, &viewOnly)) {
        return;
    }
    _imp->backgroundFrameRunning = true;
    _imp->liveDeliveryOwed = false;
    _imp->backgroundFrameViewOnly = viewOnly;
    _imp->backgroundFrameTintOnly = _imp->renderer.isBackgroundFrameTintOnly();
    if (!viewOnly) {
        _imp->composingClock.start();
        _imp->composingTimer->start();
    }
    Implementation* imp = _imp.get();
    const U64 generation = _imp->renderContextGeneration;
    Implementation::PresentFrame frame;
    frame.postedAt = std::chrono::steady_clock::now();
    frame.width = w;
    frame.height = h;
    frame.view = _imp->paintedView(w, h);
    frame.tintOnly = _imp->backgroundFrameTintOnly;
    _imp->runningFrameView = frame.view;
    _imp->runningFrameStopped = false;
    Implementation::RenderLoop* loop = _imp->renderLoop.get();
    _imp->postToRenderThread([this, imp, loop, target, w, h, generation, frame]() {
        const double startMs = epochMs();
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const unsigned long long loadEditsBefore = imp->renderer.getDrawFilterStats().absorbedLoadEdits;
        bool converged = false;
        bool rendered = false;
        runLogged("rendering a frame", [imp, target, w, h, &converged, &rendered]() { rendered = imp->renderer.renderBackgroundFrame(imp->ensureRenderTarget(target, w, h), &converged); });
        const int passes = imp->renderer.getLastFramePasses();
        const bool fillCompleteAtStart = imp->renderer.wasFillCompleteAtLastFrameStart();
        GLsync fence = nullptr;
        if (rendered) {
            fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        }
        // A fence asked after without a flush has to reach the GPU first, and the commands must be
        // on their way before this thread goes idle.
        glFlush();
        const double costMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        Implementation::PresentFrame finished = frame;
        finished.startedAt = start;
        finished.status = converged ? SceneViewportRenderer::eRenderStatusDone : SceneViewportRenderer::eRenderStatusRefining;
        // Read here: draw changes posted after the frame are taken in by the render thread before
        // the main thread hears of the frame.
        const SceneViewportRenderer::DrawFilterStats finishedStats = imp->renderer.getDrawFilterStats();
        finished.absorbed = finishedStats.absorbed;
        finished.tookInLoad = (finishedStats.absorbedLoadEdits != loadEditsBefore);
        finished.live = imp->renderer.getLiveStamp();
        const auto done = [this, rendered, converged, fence, generation, target, finished, startMs, costMs, passes, fillCompleteAtStart]() {
            if (rendered) {
                publishStormFrame(this, startMs, costMs, passes, fillCompleteAtStart);
            }
            const bool shown = fence && (generation == _imp->renderContextGeneration) && _imp->usesRenderThread;
            if (shown) {
                Implementation::PresentFrame submitted = finished;
                submitted.renderedAt = std::chrono::steady_clock::now();
                _imp->presentPacer.submitted(fence, std::move(submitted), target);
                _imp->submittedTintOnly = finished.tintOnly;
                _imp->liveArrivalsTaken = std::max(_imp->liveArrivalsTaken, finished.live.arrivalsTaken);
                // Notices taken while it rendered owe no frame for what it wrote.
                if (_imp->liveDeliveryOwed && (_imp->liveOwedArrivals <= _imp->liveArrivalsTaken)) {
                    _imp->liveDeliveryOwed = false;
                }
                _imp->presentHoldEnd = std::chrono::steady_clock::now() + kPresentHoldLimit;
            }
            // A frame never shown leaves the view to render again, or none would start for it.
            if (!shown || !converged) {
                _imp->renderer.forgetBackgroundView();
            }
            if (!rendered) {
                _imp->retryIfEngineHeldUp();
            }
            onBackgroundFrameDone();
        };
        if (fence) {
            // Before the main thread has the fence to release, and asked after only once this job
            // is over, so done reaches the main thread first.
            loop->watch(fence);
        }
        // Dropped by Qt if the widget is gone by then.
        imp->postToView(done);
    });
    publishState();
}

void
SceneViewport::onBackgroundFrameDone()
{
    if (SceneDrawTiming* timing = _imp->renderer.drawTiming()) {
        timing->frameDone(std::chrono::steady_clock::now());
    }
    _imp->backgroundFrameRunning = false;
    _imp->backgroundFrameViewOnly = false;
    _imp->backgroundFrameTintOnly = false;
    if (!_imp->rendererSwitchRunning) {
        _imp->composingTimer->stop();
    }
    // The stage may have changed again while the frame ran.
    onFrameHoldCleared();
}

void
SceneViewport::refreshPaintHold()
{
    if (_imp->backgroundFrameRunning && !_imp->runningFrameStopped) {
        const qreal dpr = devicePixelRatio();
        if (_imp->paintedView(int(width() * dpr), int(height() * dpr)) != _imp->runningFrameView) {
            // The paints stay held for the rest of its passes, a still view however the camera
            // moves; ended at the next pass, what it has drawn is shown and a frame of the view
            // now starts.
            _imp->runningFrameStopped = true;
            _imp->renderer.stopBackgroundFrame();
        }
    }
    const bool hold = _imp->holdsPaints();

    if (hold != _imp->paintsHeld) {
        _imp->paintsHeld = hold;
        // Whether the window shows the last frame as it is, for scripts: held, it does however
        // many composes are asked for.
        setProperty("natronScenePaintsHeld", hold);
        if (!hold) {
            update();
        }
    }
    if (hold && !_imp->holdPoll->isActive()) {
        _imp->holdPoll->start();
    }
}

void
SceneViewport::startOwedFrame()
{
    if (!_imp->frameStartOwed) {
        return;
    }
    _imp->frameStartOwed = false;
    _imp->frameStartFallback->stop();
    _imp->frameLatchTimer->stop();
    Implementation* imp = _imp.get();
    startBackgroundFrame();
    if (!imp->renderThreadBusy() && !imp->presentPacer.inFlight() && !imp->stageAwaitsTakeIn() && imp->renderer.needsBackgroundFrame() && !imp->standInHoldsFrames()) {
        // A sync or a load holds the viewer lock and asks for no paint if it edits nothing.
        update();
    }
}

void
SceneViewport::rebuildRenderContext()
{
    Implementation* imp = _imp.get();
    U64 shareGeneration = 0;

    ++imp->renderContextGeneration;
    ++imp->renderContextRebuilds;
    {
        std::lock_guard<std::mutex> lock(imp->rebuildShareMutex);
        imp->rebuildShare = context();
        shareGeneration = ++imp->rebuildShareGeneration;
    }
    imp->postToRenderThread([this, imp, shareGeneration]() {
        // The viewer lock is taken here, not on the main thread: a sync may hold it for seconds.
        QOpenGLContextGroup* group = nullptr;
        runLogged("making the render context", [imp, shareGeneration, &group]() {
            imp->releaseRenderContext(false);
            std::lock_guard<std::mutex> lock(imp->rebuildShareMutex);
            if (imp->rebuildShare && (imp->rebuildShareGeneration == shareGeneration)) {
                group = imp->makeRenderContext(imp->rebuildShare);
            }
        });
        // Dropped by Qt if the widget is gone by then.
        imp->postToView([this, shareGeneration, group]() { onRenderContextRebuilt(shareGeneration, group); });
    });
}

void
SceneViewport::onRenderContextRebuilt(U64 shareGeneration,
                                      QOpenGLContextGroup* group)
{
    --_imp->renderContextRebuilds;
    bool latest = false;
    {
        std::lock_guard<std::mutex> lock(_imp->rebuildShareMutex);
        latest = (shareGeneration == _imp->rebuildShareGeneration);
    }
    // A later rebuild, or the next initializeGL(), answers for the newer widget context.
    if (latest && !group) {
        // The loop stays, idle, until the widget goes: joining it here could wait on the viewer
        // lock for draw changes still queued. The engine is made again in the widget's context.
        _imp->usesRenderThread = false;
        _imp->backgroundFrameRunning = false;
        _imp->renderSurface.reset();
    }
    onFrameHoldCleared();
}

void
SceneViewport::onEngineReleased()
{
    _imp->engineReleaseRunning = false;
    onFrameHoldCleared();
}

void
SceneViewport::serviceOwedEngineWork()
{
    if (_imp->usesRenderThread) {
        return;
    }
    if (_imp->engineReleaseOwed) {
        const bool storm = _imp->engineReleaseOwedStorm;
        bool released = true;
        if (_imp->glInitialized && context()) {
            runWithEngineContext([this, storm, &released]() { released = storm ? _imp->renderer.tryReleaseGL() : _imp->renderer.tryReleaseStormEngine(); });
        }
        if (released) {
            _imp->engineReleaseOwed = false;
            publishState();
            update();
        }
    }
    if (_imp->rendererIdOwed) {
        bool switched = false;
        const std::string renderer = *_imp->rendererIdOwed;
        runWithEngineContext([this, &renderer, &switched]() { switched = _imp->renderer.trySetRendererId(renderer); });
        if (!switched) {
            return;
        }
        const QString id = _imp->rendererIdOwedName;
        _imp->rendererIdOwed.reset();
        publishState();
        _imp->announcedRenderer = _imp->renderer.getActiveRendererId();
        Q_EMIT rendererChanged(id);
        update();
    }
}

void
SceneViewport::onDrawChangesTakenIn()
{
    if (_imp->drawJobsQueued > 0) {
        --_imp->drawJobsQueued;
    }
    if (_imp->renderThreadBusy()) {
        // The job still running hears of its own end, and that clears its hold.
        publishState();

        return;
    }
    onFrameHoldCleared();
}

void
SceneViewport::onFrameHoldCleared()
{
    if ((_imp->heldMatch != 0) && !_imp->policyHeld()) {
        // Its release comes back here with the stage no longer held.
        releasePolicyHold();

        return;
    }
    if (_imp->followSceneOwed || _imp->renderer.hasPendingRendererSwitch()) {
        followSceneRenderer();
    }
    startBackgroundFrame();
    serviceDeferredInput();
    publishState();
    refreshPaintHold();
    update();
}

void
SceneViewport::pollPresent()
{
    // Until the render thread has found the fence signalled, no context is made current to ask:
    // that would wait on the driver for the render thread's work.
    if (!_imp->presentPacer.inFlight() || !_imp->presentPacer.poll()) {
        return;
    }
    if (Implementation::PresentFrame* waiting = _imp->presentPacer.waiting()) {
        _imp->noteFrameReady(*waiting);
    }
    if (_imp->liveDeliveryOwed) {
        startBackgroundFrame();
    }
    refreshPaintHold();
    serviceDeferredInput();
    update();
}

void
SceneViewport::onStageLoadsServiced(const SceneViewportRenderer::FrameBounds& bounds,
                                    U64 loadEditCount,
                                    U64 loadRound)
{
    _imp->takenLoadEditCount = std::max(_imp->takenLoadEditCount, loadEditCount);
    _imp->loadRoundsServiced = std::max(_imp->loadRoundsServiced, loadRound);
    if (!_imp->renderer.hasPendingStageLoads()) {
        forgetRestoredLoads();
    }
    if (!bounds.empty && !_imp->renderer.isFramed()) {
        _imp->renderer.applyFrameBounds(bounds);
        endLockOutsideLookThrough();
    }
    onFrameHoldCleared();
    Q_EMIT stageLoadsChanged();
    noteDrawPolicySettled();
}
void
SceneViewport::serviceDeferredInput()
{
    serviceOwedEngineWork();
    if (_imp->previewClearOwed) {
        _imp->clearPreview();
        if (!_imp->previewClearOwed) {
            update();
        }
    }
    if (_imp->cameraFromViewOwed) {
        _imp->cameraFromViewOwed = false;
        createCameraFromView();
    }
    if (_imp->handle != SceneGizmo::kNoHandle) {
        if (_imp->handleMoveOwed) {
            dragHandle(_imp->handleMovePos);
        }
        if (_imp->handleEndOwed && !_imp->handleChangeStale) {
            _imp->handleEndOwed = false;
            endHandleDrag();
        }
    }
    const Implementation::PressView view = _imp->currentView(this);
    const qreal dpr = devicePixelRatio();
    const auto publishDeferred = [this](const char* outcome) {
        setProperty("natronSceneDeferredClicks", int(_imp->deferredSelections.size()));
        if (outcome) {
            setProperty("natronSceneDeferredClickOutcome", QString::fromUtf8(outcome));
        }
    };
    while (!_imp->deferredSelections.empty()) {
        const Implementation::DeferredSelection deferred = _imp->deferredSelections.front();
        bool busy = false;
        if (deferred.view == view) {
            if (deferred.checkHandle) {
                const GfVec2d pixel = Implementation::toPixel(this, deferred.pos);
                if (_imp->renderer.hitTestTransformHandles(pixel[0], pixel[1], int(width() * dpr), int(height() * dpr), &busy) != SceneGizmo::kNoHandle) {
                    _imp->deferredSelections.pop_front();
                    publishDeferred("handle");
                    continue;
                }
                if (busy) {
                    _imp->retryIfEngineHeldUp();
                    publishDeferred(nullptr);

                    return;
                }
            }
            if (deferred.drawn && _imp->pickAwaitsFill()) {
                awaitFill();
                publishDeferred(nullptr);

                return;
            }
            if (deferred.components) {
                const GeoComponentSelection picked = deferred.marquee ? pickComponentsIn(deferred.rect, &busy) : pickComponentsAt(deferred.pos, &busy);
                if (busy) {
                    _imp->retryIfEngineHeldUp();
                    publishDeferred(nullptr);

                    return;
                }
                _imp->deferredSelections.pop_front();
                publishDeferred(picked.empty() ? "missed" : "picked");
                if (!picked.empty() || deferred.emptySelects) {
                    selectComponents(picked, deferred.mode);
                }
                continue;
            }
            QStringList paths;
            if (deferred.marquee) {
                paths = pickPrimsIn(deferred.rect, &busy);
            } else {
                const QString prim = pickPrimAt(deferred.pos, &busy);
                if (!prim.isEmpty()) {
                    paths.push_back(prim);
                }
            }
            if (busy) {
                _imp->retryIfEngineHeldUp();
                publishDeferred(nullptr);

                return;
            }
            _imp->deferredSelections.pop_front();
            publishDeferred(paths.isEmpty() ? "missed" : "picked");
            if (!paths.isEmpty() || deferred.emptySelects) {
                select(paths, deferred.mode);
            }
            continue;
        }
        // The view moved on: selecting what is there now is not what was clicked.
        _imp->deferredSelections.pop_front();
        publishDeferred("view moved");
    }
    publishDeferred(nullptr);
    if (_imp->button == Qt::NoButton) {
        return;
    }
    const bool navigated = _imp->dragging && (_imp->dragRole != Implementation::eDragRoleMarquee) && (_imp->dragRole != Implementation::eDragRoleNone);
    if (_imp->pressOwedHandle) {
        if (navigated || !(_imp->pressView == view)) {
            _imp->pressOwedHandle = false;
        } else {
            bool busy = false;
            if (beginHandleDrag(_imp->pressPos, &busy)) {
                const QPoint pos = _imp->lastPos;
                clearGesture();
                dragHandle(pos);

                return;
            }
            if (busy) {
                return;
            }
            _imp->pressOwedHandle = false;
        }
    }
    // Left owed if the view moved: the release drops it with the view it remembers.
    if (_imp->pressOwedPick && (_imp->pressView == view) && !(_imp->pressDrawn && _imp->pickAwaitsFill())) {
        bool busy = false;
        const QString prim = pickPrimAt(_imp->pressPos, &busy);
        if (!busy) {
            _imp->pressPrim = prim;
            _imp->pressOwedPick = false;
        }
    }
} // SceneViewport::serviceDeferredInput

void
SceneViewport::awaitFill()
{
    // A render thread's frames each end in onBackgroundFrameDone(), which retries; the widget's own
    // paints retry nothing.
    if (_imp->usesRenderThread) {
        startBackgroundFrame();
    } else if (!_imp->engineRetry->isActive()) {
        _imp->engineRetry->start();
    }
    update();
}

void
SceneViewport::runWithEngineContext(const std::function<void()>& fn)
{
    if (_imp->usesRenderThread) {
        _imp->callOnRenderThread(fn);
    } else {
        makeCurrent();
        fn();
        doneCurrent();
    }
}

bool
SceneViewport::isComposing() const
{
    return _imp->composesScene() || ((_imp->syncedSerial < _imp->requestedSerial) && !_imp->requestedPayload.isEmpty() && !_imp->renderer.hasScene());
}

void
SceneViewport::noteBlankPaint()
{
    // Counted for scripts: a paint that leaves a scene's view the background colour alone.
    if (_imp->renderer.hasScene() && _imp->renderer.getRendererError().empty()) {
        setProperty("natronSceneBlankPaints", QVariant::fromValue<qulonglong>(property("natronSceneBlankPaints").toULongLong() + 1));
    }
}

void
SceneViewport::paintComposingStatus()
{
    if (!_imp->presentedScene) {
        noteBlankPaint();
        float background[3];
        _imp->renderer.getBackgroundColor(background);
        glClearColor(background[0], background[1], background[2], 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    setProperty("natronSceneComposingPaints", QVariant::fromValue<qulonglong>(property("natronSceneComposingPaints").toULongLong() + 1));
    _imp->overlayContent = Implementation::eOverlayContentStatus;
}

void
SceneViewport::paintComposingStatusText(QPainter& painter)
{
    const QString text = tr("Composing scene...");
    QRect box = painter.fontMetrics().boundingRect(text).adjusted(-10, -6, 10, 6);
    box.moveCenter(rect().center());
    // Opaque, so that the frame kept under it does not show through the text.
    painter.fillRect(box, QColor(40, 40, 40));
    painter.setPen(QColor(200, 200, 200));
    painter.drawText(box, Qt::AlignCenter, text);
}

void
SceneViewport::setStaleCue(StaleCueStyleEnum style,
                           bool visible)
{
    if ((_imp->staleCueStyle == style) && (_imp->staleCueVisible == visible)) {
        return;
    }
    _imp->staleCueStyle = style;
    _imp->staleCueVisible = visible;
    if (!visible && (_imp->staleWorkPublished == eStaleWorkNone)) {
        _imp->staleCueWork = eStaleWorkNone;
    }
    setProperty("natronStaleCueVisible", visible);
    placeStaleCue();
}

bool
SceneViewport::isStaleCueVisible() const
{
    return _imp->staleCueVisible;
}

bool
SceneViewport::isOutOfDate() const
{
    return staleWork() != eStaleWorkNone;
}

void
SceneViewport::publishOutOfDate()
{
    const StaleWorkEnum work = staleWork();
    const bool outOfDate = (work != eStaleWorkNone);
    if (outOfDate) {
        _imp->staleCueWork = work;
        if (isVisible() && !_imp->outOfDatePoll->isActive()) {
            _imp->outOfDatePoll->start();
        }
    } else if (!_imp->staleCueVisible) {
        _imp->staleCueWork = eStaleWorkNone;
    }
    if (work != _imp->staleWorkPublished) {
        _imp->staleWorkPublished = work;
        const char* const workNames[] = { "", "loading", "budget", "drawStates", "scene", "rendering" };
        setProperty("natronSceneStaleWork", QString::fromUtf8(workNames[work]));
        placeStaleCue();
        update();
    }
    if (outOfDate == _imp->outOfDatePublished) {
        return;
    }
    _imp->outOfDatePublished = outOfDate;
    setProperty("natronSceneOutOfDate", outOfDate);
    Q_EMIT outOfDateChanged(outOfDate);
}

void
SceneViewport::publishGeoMarkers(const GeoLabelPaint& paint)
{
    QVariantMap guides;
    for (const auto& entry : _imp->geoDisplay->getGuideSummary()) {
        guides.insert(QString::fromStdString(entry.first),
                      QVariantList { entry.second.count, double(entry.second.width), QVariant::fromValue<qulonglong>(entry.second.version) });
    }
    setProperty("natronGeoGuides", guides);
    QVariantMap kinds;
    for (const auto& entry : paint.kinds) {
        kinds.insert(QString::fromStdString(entry.first), entry.second);
    }
    setProperty("natronGeoLabelKinds", kinds);
    setProperty("natronGeoLabelHeight", paint.height);
    if (paint.keepLabels) {
        QVariantList labels;
        for (const GeoLabelPaint::Label& label : paint.labels) {
            labels.push_back(QVariantList { QString::fromStdString(label.kind), label.text, label.x, label.y });
        }
        setProperty("natronGeoLabelList", labels);
    }
}

void
SceneViewport::publishGeoBounds()
{
    // Off unless a script sets natronGeoPublishBounds: the points of the geometry on screen, once
    // per conversion, so it can tell which edit the view ended on.
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
    if (convert == _imp->boundsConvert.lock()) {
        return;
    }
    _imp->boundsConvert = convert;
    if (!convert || !convert->detail() || convert->detail()->pointMap().empty()) {
        setProperty("natronGeoBounds", QVariant());

        return;
    }
    const GeoDetail& detail = *convert->detail();
    double low[3] = { std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max() };
    double high[3] = { std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest() };
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = detail.pointPosition(point);
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p[i]);
            high[i] = std::max(high[i], p[i]);
        }
    });
    setProperty("natronGeoBounds", QVariantList { low[0], low[1], low[2], high[0], high[1], high[2] });
}

namespace {
std::vector<std::string>
toStdPaths(const QStringList& paths)
{
    std::vector<std::string> result;

    result.reserve(paths.size());
    for (const QString& path : paths) {
        result.push_back(path.toStdString());
    }

    return result;
}

// Read only while draw timing is on, so the change costs the main thread nothing otherwise.
std::chrono::steady_clock::time_point
drawChangeStart(const SceneViewportRenderer& renderer)
{
    return renderer.drawTiming() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
}
} // anonymous namespace

void
SceneViewport::requestLoad(const QStringList& paths,
                           bool withDescendants)
{
    _imp->renderer.requestStageLoad(toStdPaths(paths), withDescendants);
    // Taking the mutex keeps the wake-up from falling between the thread's check and its wait.
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
    }
    _imp->loadWake.notify_one();
    publishState();
}

void
SceneViewport::publishDrawStats()
{
    const SceneViewportRenderer::DrawFilterStats stats = _imp->renderer.getDrawFilterStats();
    QVariantMap published;
    published[QString::fromUtf8("filterBound")] = stats.filterBound;
    published[QString::fromUtf8("revealing")] = stats.revealing;
    published[QString::fromUtf8("revealBatch")] = QVariant::fromValue<qulonglong>(stats.revealBatch);
    published[QString::fromUtf8("revealFixedMs")] = stats.revealFixedMs;
    published[QString::fromUtf8("revealPerPrimUs")] = stats.revealPerPrimUs;
    published[QString::fromUtf8("revealSteps")] = QVariant::fromValue<qulonglong>(stats.revealSteps);
    published[QString::fromUtf8("lastApplyMs")] = stats.lastApplyMs;
    published[QString::fromUtf8("ruleCount")] = QVariant::fromValue<qulonglong>(stats.ruleCount);
    published[QString::fromUtf8("posted")] = QVariant::fromValue<qulonglong>(stats.posted);
    published[QString::fromUtf8("absorbed")] = QVariant::fromValue<qulonglong>(stats.absorbed);
    published[QString::fromUtf8("inputAdded")] = QVariant::fromValue<qulonglong>(stats.inputAdded);
    published[QString::fromUtf8("inputRemoved")] = QVariant::fromValue<qulonglong>(stats.inputRemoved);
    published[QString::fromUtf8("inputDirtied")] = QVariant::fromValue<qulonglong>(stats.inputDirtied);
    published[QString::fromUtf8("hiddenSent")] = QVariant::fromValue<qulonglong>(stats.hiddenSent);
    published[QString::fromUtf8("shownSent")] = QVariant::fromValue<qulonglong>(stats.shownSent);
    published[QString::fromUtf8("visibilitySent")] = QVariant::fromValue<qulonglong>(stats.visibilitySent);
    published[QString::fromUtf8("heldInvisible")] = QVariant::fromValue<qulonglong>(stats.heldInvisible);
    published[QString::fromUtf8("maskedInstances")] = QVariant::fromValue<qulonglong>(stats.maskedInstances);
    published[QString::fromUtf8("lastInputAddedEpochMs")] = QVariant::fromValue<qlonglong>(stats.lastInputAddedEpochMs);
    published[QString::fromUtf8("stageEdits")] = QVariant::fromValue<qulonglong>(stats.stageEdits);
    published[QString::fromUtf8("stageLoadEdits")] = QVariant::fromValue<qulonglong>(stats.stageLoadEdits);
    published[QString::fromUtf8("stageNotices")] = QVariant::fromValue<qulonglong>(stats.stageNotices);
    published[QString::fromUtf8("resyncedPaths")] = QVariant::fromValue<qulonglong>(stats.resyncedPaths);
    published[QString::fromUtf8("infoOnlyPaths")] = QVariant::fromValue<qulonglong>(stats.infoOnlyPaths);
    setProperty("natronSceneDrawStats", published);
    const int boxes = _imp->renderer.getDrawnBoxCount();
    if ((boxes > 0) && (property("natronSceneDrawBoxes").toInt() == 0)) {
        setProperty("natronSceneFirstBoxesMs", QVariant::fromValue<qlonglong>(QDateTime::currentMSecsSinceEpoch()));
    }
    setProperty("natronSceneDrawBoxes", boxes);
    setProperty("natronSceneDrawMarkers", _imp->renderer.getDrawnMarkerCount());
}

void
SceneViewport::onDrawRulesMatched(U64 generation,
                                  U64 matchId,
                                  U64 serial,
                                  const SceneDrawStates::PolicyStates& policy)
{
    _imp->appliedMatch = std::max(_imp->appliedMatch, matchId);
    if ((generation > _imp->appliedDrawRulesGeneration) || ((generation == _imp->appliedDrawRulesGeneration) && (policy != _imp->appliedPolicy))) {
        _imp->appliedDrawRulesGeneration = generation;
        // The rows dropped from the policy are walked as well as the ones it now holds.
        const std::size_t rows = std::max(_imp->appliedPolicy.size(), policy.size());
        _imp->appliedPolicy = policy;
        editDrawStates([policy](SceneDrawStates* states) { return states->replacePolicyStates(policy); }, rows);
    }
    if (!_imp->policyEdits.empty() && (((serial != 0) && (serial >= _imp->policyEditsSerial)) || (generation >= _imp->policyEditsGeneration))) {
        runPolicyEdits();
    }
    releasePolicyHoldIfDone();
    noteDrawPolicySettled();
}

void
SceneViewport::onDrawRulesMatchDropped(U64 matchId)
{
    _imp->droppedMatch = std::max(_imp->droppedMatch, matchId);
    noteDrawPolicySettled();
}

bool
SceneViewport::isDrawPolicyPending() const
{
    const Implementation& imp = *_imp;

    return imp.policyHeld() || (imp.newNodeSerial != 0) || (imp.syncedSerial < imp.policyRequestSerial)
        || (std::max(imp.appliedMatch, imp.droppedMatch) < imp.matchesIssued.load())
        || (imp.loadRoundsServiced < imp.loadRoundsTaken.load())
        || (imp.drawStates && (imp.drawStates->getOutstandingCount() > 0)) || !imp.policyEdits.empty();
}

void
SceneViewport::noteDrawPolicySettled()
{
    if (!isDrawPolicyPending() && !_imp->renderer.hasOutstandingStageLoads()) {
        Q_EMIT drawPolicySettled();
    }
}

void
SceneViewport::holdStageUntilMatch(U64 matchId)
{
    _imp->heldMatch = std::max(_imp->heldMatch, matchId);
    _imp->renderer.setStageHeld(true);
    if (!_imp->policyHoldTimer->isActive()) {
        // Bounded from when the hold begins, so that a slow match never leaves the stage out long.
        _imp->policyHoldTimer->start();
    }
}

void
SceneViewport::editWithGraphPolicy(const std::function<void()>& edit)
{
    _imp->policyEdits.push_back(edit);
    // A request made from now on is evaluated with the graph edit, as are rules published after it.
    _imp->policyEditsSerial = _imp->requestedSerial + 1;
    {
        std::lock_guard<std::mutex> lock(_imp->drawRulesMutex);
        _imp->policyEditsGeneration = _imp->drawRulesGeneration + 1;
    }
    if (!_imp->policyEditsTimer->isActive()) {
        // Bounded from the first edit waiting, so that a graph edit leading to no match still shows.
        _imp->policyEditsTimer->start();
    }
}

void
SceneViewport::runPolicyEdits()
{
    _imp->policyEditsTimer->stop();
    std::vector<std::function<void()>> edits;
    edits.swap(_imp->policyEdits);
    for (const std::function<void()>& edit : edits) {
        edit();
    }
    noteDrawPolicySettled();
}

void
SceneViewport::releasePolicyHoldIfDone()
{
    if ((_imp->heldMatch != 0) && !_imp->policyHeld()) {
        releasePolicyHold();
    }
}

void
SceneViewport::releasePolicyHold()
{
    _imp->policyHoldTimer->stop();
    _imp->heldMatch = 0;
    _imp->renderer.setStageHeld(false);
    onFrameHoldCleared();
    noteDrawPolicySettled();
}

void
SceneViewport::deliverDrawChange(const SceneDrawChange& change)
{
    if (_imp->renderer.postDrawChange(change, _imp->drawRevealBatch) && _imp->usesRenderThread) {
        Implementation* imp = _imp.get();
        ++_imp->drawJobsQueued;
        // Set by GUI tests: the job throws before taking the change in, as a failing engine would.
        const bool fail = property("natronSceneFailNextDrawApply").toBool();
        if (fail) {
            setProperty("natronSceneFailNextDrawApply", false);
        }
        _imp->postToRenderThread([this, imp, fail]() {
            runLogged("taking in a draw state change", [imp, fail]() {
                if (fail) {
                    throw std::runtime_error("natronSceneFailNextDrawApply");
                }
                imp->renderer.applyPendingDrawDeltas();
            });
            // Dropped by Qt if the widget is gone by then.
            imp->postToView([this]() { onDrawChangesTakenIn(); });
        });
    }
    if (!change.delta.loads.empty()) {
        // Taking the mutex keeps the wake-up from falling between the thread's check and its wait.
        {
            std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
        }
        _imp->loadWake.notify_one();
    }
    publishState();
    update();
    releasePolicyHoldIfDone();
    if (!change.cancelledLoads.empty()) {
        Q_EMIT stageLoadsChanged();
    }
    Q_EMIT drawStatesChanged();
    noteDrawPolicySettled();
}

namespace {
bool
isDrawStatePath(const std::string& path)
{
    return SdfPath::IsValidPathString(path) && SdfPath(path).IsAbsoluteRootOrPrimPath();
}

struct DrawKey {
    const char* actionID;
    SceneDrawStateEnum state;
    // Whether the state goes on the parents of the rows rather than on the rows.
    bool toParent;
};

const DrawKey kDrawKeys[] = {
    { kShortcutIDActionViewer3DDrawPassThrough, eSceneDrawStatePassThrough, false },
    { kShortcutIDActionViewer3DDrawGeometry, eSceneDrawStateFull, false },
    { kShortcutIDActionViewer3DDrawLoadAndDraw, eSceneDrawStateLoadAll, false },
    { kShortcutIDActionViewer3DDrawParentBBox, eSceneDrawStateBBox, true },
};

const DrawKey*
drawKeyFor(Qt::KeyboardModifiers modifiers,
           int key)
{
    for (const DrawKey& drawKey : kDrawKeys) {
        if (matchesKeyBinding(drawKey.actionID, modifiers, key)) {
            return &drawKey;
        }
    }

    return nullptr;
}

/**
 * @brief The rows a draw state key acts on: for each selected prim, the row whose box stands for
 * it when the prim or an ancestor is boxed or hidden, the prim otherwise; with toParent, the
 * parents of those rows. So the down keys open the picked box, and the up key boxes the row above
 * it, again on each press.
 **/
std::vector<std::string>
drawKeyRows(const SceneDrawStates& states,
            const QStringList& selection,
            bool toParent)
{
    std::set<std::string> rows;

    for (const QString& selected : selection) {
        const std::string path = selected.toStdString();
        if (!SdfPath::IsValidPathString(path) || !SdfPath(path).IsPrimPath()) {
            continue;
        }
        SdfPath row(path);
        for (const SdfPath& prefix : row.GetPrefixes()) {
            const SceneDrawResolved resolved = states.resolve(prefix.GetString());
            if (!resolved.blocked && ((resolved.state == eSceneDrawStateBBox) || (resolved.state == eSceneDrawStateHidden))) {
                row = prefix;
                break;
            }
        }
        if (toParent) {
            row = row.GetParentPath();
            if (!row.IsPrimPath()) {
                continue;
            }
        }
        rows.insert(row.GetString());
    }

    return std::vector<std::string>(rows.begin(), rows.end());
}
} // anonymous namespace

void
SceneViewport::editDrawStates(const std::function<SceneDrawDelta(SceneDrawStates*)>& edit,
                              std::size_t rows)
{
    if (!_imp->drawStates) {
        return;
    }
    const std::chrono::steady_clock::time_point startedAt = drawChangeStart(_imp->renderer);
    // Nothing the stage still waits on or services came from an earlier change, so no change can
    // cancel it. A batch being serviced still takes cancels, for its follow-up loads.
    if (!_imp->renderer.hasOutstandingStageLoads()) {
        _imp->drawStates->forgetIssuedLoads();
    }
    _imp->drawStates->edit(edit, startedAt, rows);
}

void
SceneViewport::editDrawStateRows(const std::vector<SceneDrawRowEdit>& edits)
{
    if (!edits.empty()) {
        editDrawStates([edits](SceneDrawStates* states) { return states->editRows(edits); });
    }
}

namespace {
std::vector<std::string>
drawStatePaths(const QStringList& paths)
{
    std::vector<std::string> valid;
    for (const QString& path : paths) {
        const std::string pathString = path.toStdString();
        if (isDrawStatePath(pathString)) {
            valid.push_back(pathString);
        }
    }

    return valid;
}
} // anonymous namespace

bool
SceneViewport::setDrawStateOnRows(const QStringList& paths,
                                  const QString& state)
{
    SceneDrawStateEnum parsed = eSceneDrawStateFull;
    if (!sceneDrawStateFromName(state.toStdString(), &parsed)) {
        return false;
    }
    const std::vector<std::string> rows = drawStatePaths(paths);
    if (rows.size() != std::size_t(paths.size())) {
        return false;
    }
    std::vector<SceneDrawRowEdit> edits;
    for (const std::string& row : rows) {
        edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindSet, row, parsed });
    }
    editDrawStateRows(edits);

    return true;
}

void
SceneViewport::clearDrawStatesBelowRows(const QStringList& paths)
{
    std::vector<SceneDrawRowEdit> edits;
    for (const std::string& row : drawStatePaths(paths)) {
        edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindClearBelow, row, eSceneDrawStateFull });
    }
    editDrawStateRows(edits);
}

void
SceneViewport::resetDrawStatesToGraphOnRows(const QStringList& paths)
{
    std::vector<SceneDrawRowEdit> edits;
    for (const std::string& row : drawStatePaths(paths)) {
        edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindClearBelow, row, eSceneDrawStateFull });
        edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindClear, row, eSceneDrawStateFull });
    }
    editDrawStateRows(edits);
}

namespace {
enum RowScopeEnum {
    eRowScopeNone,
    eRowScopeSelected,
    eRowScopeBelow,
    eRowScopeKind
};

RowScopeEnum
parseRowScope(const QString& scope,
              TfToken* kind)
{
    if (scope == QString::fromUtf8("selected")) {
        return eRowScopeSelected;
    }
    if (scope == QString::fromUtf8("below")) {
        return eRowScopeBelow;
    }
    const TfToken token(scope.toStdString());
    if (isKindScope(token)) {
        *kind = token;

        return eRowScopeKind;
    }

    return eRowScopeNone;
}
} // anonymous namespace

QString
SceneViewport::loadRows(const QStringList& paths,
                        const QString& scope)
{
    TfToken kind;
    const RowScopeEnum parsed = parseRowScope(scope, &kind);
    const std::vector<std::string> rows = drawStatePaths(paths);

    if ((parsed == eRowScopeNone) || rows.empty() || (rows.size() != std::size_t(paths.size()))) {
        return QString();
    }
    if (parsed != eRowScopeKind) {
        requestLoad(paths, parsed == eRowScopeBelow);

        return SceneGraphModel::loadingText(rows.size(), scope);
    }
    if (!_imp->renderer.requestStageLoadToKind(rows, kind.GetString())) {
        return tr("No scene to load into yet");
    }
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
    }
    _imp->loadWake.notify_one();
    publishState();

    return SceneGraphModel::loadingText(rows.size(), scope);
}

QString
SceneViewport::unloadRows(const QStringList& paths,
                          const QString& scope)
{
    return unloadRows(paths, scope, nullptr);
}

QString
SceneViewport::unloadRows(const QStringList& paths,
                          const QString& scope,
                          bool* queued)
{
    if (queued) {
        *queued = false;
    }
    TfToken kind;
    const RowScopeEnum parsed = parseRowScope(scope, &kind);
    const std::vector<std::string> rows = drawStatePaths(paths);

    if ((parsed == eRowScopeNone) || (parsed == eRowScopeBelow) || rows.empty() || (rows.size() != std::size_t(paths.size()))) {
        return QString();
    }
    if (parsed == eRowScopeSelected) {
        requestUnload(paths);
        if (queued) {
            *queued = true;
        }

        return SceneGraphModel::unloadingText(rows.size(), scope);
    }
    forgetRestoredLoads();
    if (!_imp->renderer.requestStageUnloadBelowKind(rows, kind.GetString())) {
        return tr("No scene to unload from yet");
    }
    if (queued) {
        *queued = true;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
    }
    _imp->loadWake.notify_one();
    publishState();

    return SceneGraphModel::unloadingText(rows.size(), scope);
}

namespace {
std::vector<SceneDrawRowEdit>
scopedDrawEdits(const std::vector<std::string>& targets,
                bool clearBelow,
                SceneDrawStateEnum drawState,
                bool below)
{
    std::vector<SceneDrawRowEdit> edits;

    for (const std::string& target : targets) {
        if (clearBelow) {
            edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindClearBelow, target, eSceneDrawStateFull });
            continue;
        }
        edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindSet, target, drawState });
        if (below) {
            edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindClearBelow, target, eSceneDrawStateFull });
        }
    }

    return edits;
}
} // anonymous namespace

QString
SceneViewport::setDrawStateOnRowsScoped(const QStringList& paths,
                                        const QString& state,
                                        const QString& scope)
{
    TfToken kind;
    const RowScopeEnum parsed = parseRowScope(scope, &kind);
    const bool clearBelow = (state == QString::fromUtf8("clearBelow"));
    SceneDrawStateEnum drawState = eSceneDrawStateFull;
    const std::vector<std::string> rows = drawStatePaths(paths);

    if ((parsed == eRowScopeNone) || (!clearBelow && !sceneDrawStateFromName(state.toStdString(), &drawState)) || (clearBelow && (parsed == eRowScopeBelow))
        || rows.empty() || (rows.size() != std::size_t(paths.size()))) {
        return QString();
    }
    // Its edits are not made yet: the new command replaces it.
    _imp->scopedDrawTimer->stop();
    _imp->scopedDraw.reset();
    if (parsed == eRowScopeKind) {
        std::unique_ptr<Implementation::ScopedDraw> run(new Implementation::ScopedDraw);
        run->walker.reset(new SceneKindWalker(toSdfPaths(rows), kind));
        run->clearBelow = clearBelow;
        run->state = drawState;
        run->scope = scope;
        run->rows = rows.size();
        _imp->scopedDraw = std::move(run);

        return stepScopedDraw();
    }
    editDrawStateRows(scopedDrawEdits(rows, clearBelow, drawState, parsed == eRowScopeBelow));
    const QString targetsText = SceneGraphModel::rowsText(rows.size());
    if (clearBelow) {
        return tr("States cleared below %1").arg(targetsText);
    }
    if (parsed == eRowScopeBelow) {
        return tr("%1 set on %2, states below cleared").arg(SceneGraphModel::drawStateLabel(drawState), targetsText);
    }

    return tr("%1 set on %2").arg(SceneGraphModel::drawStateLabel(drawState), targetsText);
}

QString
SceneViewport::stepScopedDraw()
{
    Implementation::ScopedDraw* run = _imp->scopedDraw.get();

    if (!run) {
        return QString();
    }
    QElapsedTimer clock;
    clock.start();
    const int budgetMs = _imp->scopedDrawSliceMs;
    bool otherStage = false;
    bool done = false;
    const bool read = _imp->renderer.tryReadStage([&](const SceneStage* stage) {
        const UsdStageRefPtr shown = stage ? stage->getStage() : UsdStageRefPtr();
        const U64 editCount = shown ? stage->getEditCount() : 0;
        if (!run->stageRead) {
            run->stageRead = true;
            run->stage = shown;
            run->editCount = editCount;
        } else if (!shown || (get_pointer(shown) != get_pointer(run->stage)) || (editCount != run->editCount)) {
            otherStage = true;

            return;
        }
        if (!shown) {
            done = true;

            return;
        }
        done = run->walker->walk(shown, [&clock, budgetMs]() { return clock.elapsed() >= budgetMs; }, (budgetMs > 0) ? kScopedDrawPollPrims : 1);
    });
    const QString kindPlural = SceneGraphModel::kindPluralText(run->scope);
    const QString rowsText = SceneGraphModel::rowsText(run->rows);

    if (otherStage) {
        _imp->scopedDraw.reset();
        const QString text = tr("Stopped: the scene changed, nothing was changed");
        Q_EMIT scopedDrawProgress(text, false);

        return text;
    }
    const SceneKindWalkResult& walk = run->walker->getResult();
    if (!done) {
        // A load holding the stage is waited out rather than spun on.
        _imp->scopedDrawTimer->setInterval(read ? 0 : kScopedDrawBusyMs);
        _imp->scopedDrawTimer->start();
        const QString found = SceneGraphModel::kindCountText(run->scope, walk.matches.size());
        const QString text = run->clearBelow ? tr("Clearing states below the %1 under %2: %3 found so far; Esc stops").arg(kindPlural, rowsText, found)
                                             : tr("Setting %1 on the %2 under %3: %4 found so far; Esc stops")
                                                   .arg(SceneGraphModel::drawStateLabel(run->state), kindPlural, rowsText, found);
        Q_EMIT scopedDrawProgress(text, true);

        return text;
    }
    std::vector<std::string> targets;
    for (const SdfPath& match : walk.matches) {
        targets.push_back(match.GetString());
    }
    QString skippedText;
    const std::size_t skipped = walk.unloadedPassThrough.size();
    if (skipped == 1) {
        skippedText = tr("; 1 unloaded payload skipped");
    } else if (skipped > 1) {
        skippedText = tr("; %1 unloaded payloads skipped").arg(skipped);
    }
    const bool clearBelow = run->clearBelow;
    const SceneDrawStateEnum drawState = run->state;
    const QString targetsText = tr("%1 under %2").arg(SceneGraphModel::kindCountText(run->scope, targets.size()), rowsText);
    _imp->scopedDraw.reset();
    QString text;
    if (targets.empty()) {
        text = tr("No loaded %1 under %2%3").arg(kindPlural, rowsText, skippedText);
    } else {
        editDrawStateRows(scopedDrawEdits(targets, clearBelow, drawState, false));
        text = clearBelow ? tr("States cleared below %1%2").arg(targetsText, skippedText)
                          : tr("%1 set on %2%3").arg(SceneGraphModel::drawStateLabel(drawState), targetsText, skippedText);
    }
    Q_EMIT scopedDrawProgress(text, false);

    return text;
} // SceneViewport::stepScopedDraw

void
SceneViewport::cancelScopedDraw()
{
    if (!_imp->scopedDraw) {
        return;
    }
    _imp->scopedDrawTimer->stop();
    _imp->scopedDraw.reset();
    Q_EMIT scopedDrawProgress(tr("Stopped: nothing was changed"), false);
}

bool
SceneViewport::isScopedDrawRunning() const
{
    return bool(_imp->scopedDraw);
}

void
SceneViewport::setScopedDrawSliceMs(int ms)
{
    _imp->scopedDrawSliceMs = std::max(0, ms);
}

bool
SceneViewport::setDrawState(const QString& path,
                            const QString& state)
{
    const std::string pathString = path.toStdString();
    SceneDrawStateEnum parsed = eSceneDrawStateFull;
    if (!sceneDrawStateFromName(state.toStdString(), &parsed) || !isDrawStatePath(pathString)) {
        return false;
    }
    editDrawStates([pathString, parsed](SceneDrawStates* states) { return states->setState(pathString, parsed); });

    return true;
}

void
SceneViewport::clearDrawState(const QString& path)
{
    const std::string pathString = path.toStdString();
    if (isDrawStatePath(pathString)) {
        editDrawStates([pathString](SceneDrawStates* states) { return states->clearState(pathString); });
    }
}

void
SceneViewport::clearDrawStatesBelow(const QString& path)
{
    const std::string pathString = path.toStdString();
    if (isDrawStatePath(pathString)) {
        editDrawStates([pathString](SceneDrawStates* states) { return states->clearStatesBelow(pathString); });
    }
}

void
SceneViewport::resetDrawStatesToGraph(const QString& path)
{
    const std::string pathString = path.toStdString();
    if (!isDrawStatePath(pathString)) {
        return;
    }
    if (pathString == "/") {
        clearDrawStates();

        return;
    }
    resetDrawStatesToGraphOnRows(QStringList(path));
}

void
SceneViewport::clearDrawStates()
{
    editDrawStates([](SceneDrawStates* states) { return states->clearAllStates(); });
}

QString
SceneViewport::resolvedDrawState(const QString& path) const
{
    SceneDrawResolved resolved { eSceneDrawStateFull, eSceneDrawOriginDefault, false };
    if (_imp->drawStates) {
        const std::string pathString = path.toStdString();
        _imp->drawStates->read([&resolved, &pathString](const SceneDrawStates& states) { resolved = states.resolve(pathString); });
    }

    return QString::fromUtf8(sceneDrawStateName(resolved.state));
}

bool
SceneViewport::tryReadDrawStates(const std::function<void(const SceneDrawStates&)>& read) const
{
    return _imp->drawStates && _imp->drawStates->tryRead(read);
}

void
SceneViewport::setDrawRevealBatch(int prims)
{
    _imp->drawRevealBatch = (prims < 0) ? SceneViewportRenderer::kRevealPaced : std::size_t(prims);
}

void
SceneViewport::setDrawFillBatch(int prims)
{
    _imp->renderer.setDrawFillBatch((prims > 0) ? std::size_t(prims) : 0);
}

void
SceneViewport::setDrawTimingTrace(bool trace)
{
    if (SceneDrawTiming* timing = _imp->renderer.drawTiming()) {
        timing->setTraceNext(trace);
    }
}

void
SceneViewport::requestUnload(const QStringList& paths)
{
    forgetRestoredLoads();
    _imp->renderer.requestStageUnload(toStdPaths(paths));
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
    }
    _imp->loadWake.notify_one();
    publishState();
}

void
SceneViewport::wakeLoadsAskedBeforeStage()
{
    // The first sync's stage took the loads asked for before it, which woke no load thread.
    if (!_imp->renderer.hasPendingStageLoads()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
    }
    _imp->loadWake.notify_one();
}

void
SceneViewport::forgetRestoredLoads()
{
    std::lock_guard<std::mutex> lock(_imp->restoredLoadsMutex);
    _imp->restoredLoads.clear();
}

void
SceneViewport::saveSceneView(Serialization::SceneViewSerialization* serialization) const
{
    std::shared_ptr<const SceneDrawStateQueue::SetStates> states;
    if (_imp->drawStates) {
        states = _imp->drawStates->getSetStates();
    }
    SceneLoadRules rules;
    _imp->renderer.getStageLoadRules(&rules);
    {
        std::lock_guard<std::mutex> lock(_imp->restoredLoadsMutex);
        rules.insert(_imp->restoredLoads.begin(), _imp->restoredLoads.end());
    }
    for (const std::pair<std::string, std::string>& failure : _imp->renderer.getStageLoadFailures()) {
        // Under an "all" rule the stage still asks for it; anywhere else the rules have lost it.
        SceneLoadRuleEnum governing = eSceneLoadRuleNone;
        for (SdfPath prefix(failure.first); !prefix.IsEmpty(); prefix = prefix.GetParentPath()) {
            const SceneLoadRules::const_iterator found = rules.find(prefix.GetString());
            if (found != rules.end()) {
                governing = (found->first == failure.first) ? eSceneLoadRuleOnly : found->second;
                break;
            }
        }
        if (governing == eSceneLoadRuleNone) {
            rules[failure.first] = eSceneLoadRuleOnly;
        }
    }
    sceneViewToSerialization(states ? *states : SceneDrawStateQueue::SetStates(), rules, serialization);
}

std::vector<std::pair<std::string, SceneDrawStates::Stored>>
SceneViewport::getSetDrawStates() const
{
    std::shared_ptr<const SceneDrawStateQueue::SetStates> states;
    if (_imp->drawStates) {
        states = _imp->drawStates->getSetStates();
    }

    return states ? *states : SceneDrawStateQueue::SetStates();
}

void
SceneViewport::replaceSetDrawStates(const std::vector<std::pair<std::string, SceneDrawStates::Stored>>& states)
{
    editDrawStates([states](SceneDrawStates* drawStates) { return drawStates->replaceSetStates(states); }, states.size());
}

void
SceneViewport::mergeSetDrawStates(const std::vector<std::pair<std::string, SceneDrawStates::Stored>>& states)
{
    editDrawStates([states](SceneDrawStates* drawStates) { return drawStates->mergeSetStates(states); }, states.size());
}

void
SceneViewport::clearSetDrawStates(const std::vector<std::string>& paths)
{
    editDrawStates([paths](SceneDrawStates* drawStates) { return drawStates->clearSetStates(paths); }, paths.size());
}

bool
SceneViewport::hasSetDrawStates() const
{
    const std::shared_ptr<const SceneDrawStateQueue::SetStates> states = _imp->drawStates ? _imp->drawStates->getSetStates() : std::shared_ptr<const SceneDrawStateQueue::SetStates>();

    return states && !states->empty();
}

void
SceneViewport::restoreSceneView(const Serialization::SceneViewSerialization& serialization)
{
    std::vector<std::pair<std::string, SceneDrawStates::Stored>> states;
    SceneLoadRules rules;
    sceneViewFromSerialization(serialization, &states, &rules);
    editDrawStates([states](SceneDrawStates* drawStates) { return drawStates->replaceSetStates(states); }, states.size());
    {
        std::lock_guard<std::mutex> lock(_imp->restoredLoadsMutex);
        _imp->restoredLoads = rules;
    }
    for (const SceneDrawLoadRequest& load : sceneLoadRequestsFor(rules)) {
        _imp->renderer.requestStageLoad(std::vector<std::string>(1, load.path), load.withDescendants, load.excluded);
    }
    wakeLoadsAskedBeforeStage();
    publishState();
}

void
SceneViewport::cancelPendingLoads()
{
    forgetRestoredLoads();
    _imp->renderer.cancelStageLoads();
    publishState();
    Q_EMIT stageLoadsChanged();
    noteDrawPolicySettled();
}

namespace {
bool
sameLoadSet(const SceneLoadSetPtr& a,
            const SceneLoadSetPtr& b)
{
    return (a == b) || (a && b && (*a == *b));
}

bool
sameReach(const SceneLoadReachPtr& a,
          const SceneLoadReachPtr& b)
{
    return (a == b) || (a && b && (a->getPrefixes() == b->getPrefixes()));
}
} // anon namespace

void
SceneViewport::setScene(const ScenePayload& payload,
                        double frame,
                        double framesPerSecond)
{
    const NodePtr viewed = _imp->viewedNodeProvider ? _imp->viewedNodeProvider() : NodePtr();
    // The very scene asked for last, which a node painting into textures that keep their address
    // evaluates to again, leaves nothing to sync: the textures were patched in place. A viewer
    // geometry layer also keeps its stack across new details, but only a sync refreshes it.
    const ScenePayload& requested = _imp->requestedPayload;
    const bool stageCurrent = (_imp->syncedSerial < _imp->requestedSerial) || (_imp->error.isEmpty() && _imp->renderer.hasScene());
    if (!payload.isEmpty() && payload.isSameStack(requested) && (payload.getStackHash() == requested.getStackHash()) && (payload.getDrawRules() == requested.getDrawRules())
        && _imp->requestedError.isEmpty() && stageCurrent && (frame == _imp->frame) && (framesPerSecond == _imp->framesPerSecond) && (viewed == _imp->sceneNode.lock())
        && !_imp->previewAwaitsSync && !_imp->lockedMoveAwaitsSync && sameLoadSet(_imp->requestedLoadSet, _imp->sentLoadSet) && sameReach(_imp->requestedReach, _imp->sentReach)
        && GeoViewerLayer::findLayers(payload).empty()) {
        _imp->requestedLoadSet.reset();
        _imp->requestedReach.reset();

        return;
    }
    _imp->frame = frame;
    _imp->framesPerSecond = framesPerSecond;
    // The same stack as asked for last most likely leaves the stage as it is, so a frame rendering it
    // goes on. It still goes through the worker, which syncs what the stage really holds and
    // passes on what the scene was evaluated for.
    const bool keepsFrame = !payload.isEmpty() && _imp->requestedError.isEmpty() && !_imp->requestedLiveTextures && payload.isSameStack(_imp->requestedPayload);
    const bool newNode = viewed != _imp->sceneNode.lock();
    _imp->sceneNode = viewed;
    requestSync(payload, QString(), keepsFrame);
    if (newNode && !payload.isEmpty()) {
        _imp->newNodeSerial = _imp->requestedSerial;
    }
}

void
SceneViewport::setFrame(double frame,
                        double framesPerSecond)
{
    if ((frame != _imp->frame) && !_imp->cameraLock.active) {
        // A written move holds at its own frame only; an animated camera is elsewhere at others.
        _imp->lockedMoveAwaitsSync = false;
        _imp->renderer.clearLookThroughTransform();
    }
    if ((frame != _imp->frame) && (_imp->handle == SceneGizmo::kNoHandle)) {
        _imp->previewAwaitsSync = false;
        _imp->previewTimer->stop();
        _imp->clearPreview();
    }
    _imp->frame = frame;
    _imp->framesPerSecond = framesPerSecond;
    if (_imp->requestedLiveTextures) {
        // The same scene, through the worker, which renders the frame's textures first.
        requestSync(_imp->requestedPayload, _imp->requestedError);

        return;
    }
    _imp->renderer.setFrame(frame, framesPerSecond);
    update();
}

void
SceneViewport::setSceneEvaluatedFor(const SceneLoadSetPtr& loadSet,
                                    const SceneLoadReachPtr& reach)
{
    _imp->requestedLoadSet = loadSet;
    _imp->requestedReach = reach;
}

void
SceneViewport::setLoadSetEvaluator(const SceneViewportRenderer::LoadSetEvaluator& evaluate,
                                   const SceneViewportRenderer::LoadSetCommitted& committed)
{
    // The load thread outlives the view, and the owner that gave these may go with it: past the
    // view's destructor they are not called. One under way finishes.
    Implementation* imp = _imp.get();
    SceneViewportRenderer::LoadSetEvaluator gatedEvaluate;
    SceneViewportRenderer::LoadSetCommitted gatedCommitted;
    if (evaluate) {
        gatedEvaluate = [imp, evaluate](const SceneLoadSetPtr& loadSet, ScenePayload* payload, SceneLoadReachPtr* reach) {
            return imp->isViewOpen() && evaluate(loadSet, payload, reach);
        };
    }
    if (committed) {
        gatedCommitted = [imp, committed](const SceneLoadSetPtr& loadSet, bool reevaluate) {
            std::lock_guard<std::mutex> lock(imp->viewMutex);
            if (imp->openView) {
                committed(loadSet, reevaluate);
            }
        };
    }
    _imp->renderer.setLoadSetEvaluator(gatedEvaluate, gatedCommitted);
}

void
SceneViewport::setError(const QString& message)
{
    // Shown at once; the stage lets go of the scene's layers once the worker syncs it empty. The
    // engine stays.
    _imp->error = message;
    requestSync(ScenePayload(), message);
    update();
}

void
SceneViewport::setHudMessages(const QStringList& messages)
{
    if (_imp->hudMessages != messages) {
        _imp->hudMessages = messages;
        updateOverlay();
    }
}

void
SceneViewport::setRenderCameraPath(const QString& path)
{
    _imp->renderCameraPath = path;
}

void
SceneViewport::clearScene()
{
    _imp->error.clear();
    _imp->hudMessages.clear();
    // A viewer showing images hides this, and a hidden view is not painted to let its refinement
    // engine go.
    _imp->renderer.releaseRefinement();
    // The next scene's cost is its own.
    _imp->lastFullFrameMs = -1.;
    _imp->overBudget = false;
    _imp->standInLatched = false;
    requestSync(ScenePayload(), QString());
    update();
}

// Lets GUI tests and scripts read the state through the widget.
void
SceneViewport::publishFrameHolds()
{
    // Each gate that keeps a new frame from starting now: a viewer that stays grey shows which
    // one never cleared.
    QStringList holds;
    if (_imp->backgroundFrameRunning) {
        holds.push_back(QString::fromUtf8("frameRunning"));
    }
    if (_imp->drawJobsQueued > 0) {
        holds.push_back(QString::fromUtf8("drawJobsQueued:%1").arg(_imp->drawJobsQueued));
    }
    if (_imp->rendererSwitchRunning || _imp->followSceneRunning || (_imp->renderContextRebuilds > 0) || _imp->engineReleaseRunning) {
        holds.push_back(QString::fromUtf8("renderThreadBusy"));
    }
    if (_imp->presentPacer.pending()) {
        holds.push_back(QString::fromUtf8("presentPending"));
    }
    if (_imp->syncedSerial < _imp->paintHeldUntilSerial) {
        holds.push_back(QString::fromUtf8("paintHeld"));
    }
    if (_imp->stageAwaitsTakeIn()) {
        holds.push_back(QString::fromUtf8("stageAwaitsTakeIn"));
    }
    if (_imp->policyHeld()) {
        holds.push_back(QString::fromUtf8("policyHeld"));
    } else if (_imp->renderer.isStageHeld()) {
        holds.push_back(QString::fromUtf8("stageHeld"));
    }
    if (_imp->standInHoldsFrames()) {
        holds.push_back(QString::fromUtf8("standIn"));
    }
    if (!_imp->renderer.isFillComplete()) {
        holds.push_back(QString::fromUtf8("filling"));
    }
    setProperty("natronSceneFrameHolds", holds);
}

void
SceneViewport::publishState()
{
    setProperty("natronSceneError", _imp->error);
    {
        QVariantMap tileRenders;
        for (const std::pair<const int, std::size_t>& count : LiveTextureStore::instance().getRenderCounts()) {
            tileRenders.insert(QString::number(count.first), QVariant::fromValue<qulonglong>(count.second));
        }
        setProperty("natronLiveTextureRenders", tileRenders);
    }
    setProperty("natronSceneShown", _imp->renderer.hasScene());
    publishPaintCounters();
    setProperty("natronSceneSynced", isSceneSynced());
    setProperty("natronSceneComposing", isComposing());
    publishOutOfDate();
    // The payload loads: whether requests wait, how many commits edited the stage, how long the last
    // batch held the viewer lock, and each failed prim's path and error.
    setProperty("natronSceneLoadsPending", _imp->renderer.hasPendingStageLoads());
    const SceneViewportRenderer::LoadHoldEnum hold = _imp->renderer.getStageLoadHold();
    const char* const holdNames[] = { "", "budget", "memory" };
    const QString held = QString::fromUtf8(holdNames[hold]);
    if (property("natronSceneLoadsHeld").toString() != held) {
        setProperty("natronSceneLoadsHeld", held);
        update();
    }
    setProperty("natronSceneLoadedFaces", QVariant::fromValue<qulonglong>(_imp->renderer.getLoadedFaces()));
    setProperty("natronSceneLoadEdits", QVariant::fromValue<qulonglong>(_imp->renderer.getStageLoadEditCount()));
    setProperty("natronSceneLoadedLayers", QVariant::fromValue<qulonglong>(_imp->loadedLayerCount));
    setProperty("natronSceneLoadHoldMs", _imp->renderer.getLastStageLoadHoldMs());
    setProperty("natronSceneMainWaitMs", _imp->renderer.getMainThreadWaitMs());
    setProperty("natronSceneMainWaitMaxMs", _imp->renderer.getMainThreadWaitMaxMs());
    publishDrawStats();
    publishFrameHolds();
    {
        QVariantList failures;
        for (const std::pair<std::string, std::string>& failure : _imp->renderer.getStageLoadFailures()) {
            failures.push_back(QVariantList { QString::fromStdString(failure.first), QString::fromStdString(failure.second) });
        }
        setProperty("natronSceneLoadFailures", failures);
    }
    // How many scenes were handed to the worker: navigation alone must not add to it.
    setProperty("natronSceneSyncRequests", QVariant::fromValue<qulonglong>(_imp->requestedSerial));
    setProperty("natronSceneLookThrough", QString::fromStdString(_imp->renderer.getLookThroughCamera()));
    setProperty("natronSceneEngineCount", QVariant::fromValue<qulonglong>(_imp->renderer.getEngineCount()));
    // A release posted or owed has let go of the engine, as far as anyone may use it.
    setProperty("natronSceneEngineHeld", _imp->renderer.hasEngine() && !_imp->engineReleasePending());
    setProperty("natronSceneEngineDeferred", _imp->renderer.isEngineDeferred());
    // How many engine builds in a row were deferred: a count that keeps growing is a starved view.
    setProperty("natronSceneEngineDeferrals", QVariant::fromValue<qulonglong>(_imp->renderer.getEngineDeferrals()));
    setProperty("natronSceneEnginesRetired", _imp->renderer.hasRetiredEngines());
    setProperty("natronSceneRenderThread", _imp->usesRenderThread);
    if (_imp->retiredRetry && _imp->renderer.hasRetiredEngines() && !_imp->retiredRetry->isActive()) {
        _imp->retiredRetry->start();
    }
    // The free camera's view (perspective, front, back, right, left, top or bottom), its clip
    // planes (automatic, near, far), whether the view is locked to the camera looked through, and
    // why the last move of a locked camera could not be made.
    setProperty("natronSceneViewMode", QString::fromUtf8(viewModeName(_imp->renderer.getViewMode())));
    const SceneViewportRenderer::ClipPlanes& clip = _imp->renderer.getClipPlanes();
    setProperty("natronSceneClip", QVariantList { clip.automatic, clip.nearClip, clip.farClip });
    setProperty("natronSceneLockView", _imp->lockView);
    setProperty("natronSceneLockMessage", _imp->lockMessage);
    setProperty("natronSceneRenderer", QString::fromStdString(_imp->renderer.getRendererId()));
    // The delegate rendering: the chosen one, or for Scene Default the one the stage's prim names.
    setProperty("natronSceneActiveRenderer", QString::fromStdString(_imp->renderer.getActiveRendererId()));
    setProperty("natronSceneRendererError", QString::fromStdString(_imp->renderer.getRendererError()));
    // The display settings: the draw mode's and lighting mode's script names, and the proxy,
    // render and guide purposes shown.
    setProperty("natronSceneDrawMode", QString::fromUtf8(drawModeName(_imp->renderer.getDrawMode())));
    setProperty("natronSceneShowGrid", _imp->renderer.getShowGrid());
    setProperty("natronSceneShowGuides", _imp->renderer.getShowGuides());
    setProperty("natronSceneGuideSize", _imp->renderer.getGuideSize());
    setProperty("natronScenePurposes", QVariantList { _imp->renderer.getShowProxy(), _imp->renderer.getShowRender(), _imp->renderer.getShowGuidePurpose() });
    setProperty("natronSceneLighting", QString::fromUtf8(lightingModeName(_imp->renderer.getLightingMode())));
    // The transform widget's tool, frame and origin, by script name.
    setProperty("natronSceneTransformTool", QString::fromUtf8(transformToolName(_imp->renderer.getTransformTool())));
    setProperty("natronSceneTransformSpace", QString::fromUtf8(transformSpaceName(_imp->renderer.getTransformSpace())));
    setProperty("natronSceneTransformPivot", QString::fromUtf8(transformPivotName(_imp->renderer.getTransformPivot())));
    // The handle options: pivot-move mode, size, persistent and detached.
    setProperty("natronSceneTransformPivotMode", _imp->renderer.isTransformPivotMode());
    setProperty("natronSceneTransformHandleScale", _imp->renderer.getTransformHandleScale());
    setProperty("natronSceneTransformPersistent", _imp->renderer.isTransformPersistent());
    setProperty("natronSceneTransformDetached", _imp->renderer.isTransformDetached());
    publishSnapState();
    publishRefineState();
    syncDisplayActions();
}

void
SceneViewport::publishRefineState()
{
    const SceneViewportRenderer::RefineStatus status = _imp->renderer.getRefineStatus();

    setProperty("natronSceneRefining", status.active && !status.stopped && !status.converged);
    setProperty("natronSceneRefinementStopped", status.stopped);
    setProperty("natronSceneRefineConverged", status.converged);
    setProperty("natronSceneRendererWarning", status.warning);
    setProperty("natronSceneSamples", status.active ? status.samples : -1);
    setProperty("natronSceneDrawnSamples", status.active ? status.drawnSamples : -1);
    setProperty("natronSceneMaxSamples", _imp->renderer.getMaxSamples());
    setProperty("natronSceneRestartCount", QVariant::fromValue<qulonglong>(status.restarts));
    setProperty("natronSceneRefineFrames", QVariant::fromValue<qulonglong>(status.frames));
    setProperty("natronSceneUploadMs", _imp->renderer.getLastUploadMs());
    setProperty("natronSceneUploadPixels", _imp->renderer.getLastUploadPixels());
    // The lighting the view renders with, "scene" or "headlight": natronSceneLighting is the mode
    // asked for, which a delegate without a light at the camera renders with the stage's lights.
    const bool headlight = status.active ? status.headlight : !_imp->renderer.isSceneLit();
    setProperty("natronSceneLightingEffective", QString::fromUtf8(headlight ? "headlight" : "scene"));
    setProperty("natronSceneFramePath", QString::fromStdString(_imp->renderer.getLastFramePath()));
    setProperty("natronSceneHandoffUnsupported", _imp->renderer.isHandoffUnsupported());
    setProperty("natronSceneHandoffBest", QString::fromStdString(_imp->renderer.getHandoffBest()));
    setProperty("natronSceneHandoffError", QString::fromStdString(_imp->renderer.getHandoffError()));
    Q_EMIT refineStateChanged();
}

// Keeps what it last published if an edit holds the stage; the paint that edit asks for publishes.
void
SceneViewport::publishTransformState()
{
    const qreal dpr = devicePixelRatio();
    std::vector<int> handles;
    std::vector<double> pixels, frame;
    bool busy = false;
    _imp->renderer.getDrawnTransformHandles(int(width() * dpr), int(height() * dpr), &handles, &pixels, &frame, &busy);
    if (busy) {
        return;
    }
    QVariantList drawn;
    for (std::size_t i = 0; i < handles.size(); ++i) {
        drawn.push_back(QVariantList { handles[i], pixels[2 * i] / dpr, pixels[2 * i + 1] / dpr });
    }
    setProperty("natronSceneTransformHandles", drawn);
    QVariantList frameValues;
    for (double v : frame) {
        frameValues.push_back(v);
    }
    setProperty("natronSceneTransformFrame", frameValues);
}

const QString&
SceneViewport::getError() const
{
    return _imp->error;
}

SceneViewportRenderer&
SceneViewport::getRenderer()
{
    return _imp->renderer;
}

void
SceneViewport::setDrawMode(SceneViewportRenderer::DrawModeEnum mode)
{
    _imp->renderer.setDrawMode(mode);
    publishState();
    update();
}

void
SceneViewport::setShowGrid(bool show)
{
    _imp->renderer.setShowGrid(show);
    publishState();
    update();
}

void
SceneViewport::setShowGuides(bool show)
{
    _imp->renderer.setShowGuides(show);
    publishState();
    update();
}

void
SceneViewport::setShowPurposes(bool proxy,
                               bool render,
                               bool guide)
{
    _imp->renderer.setShowProxy(proxy);
    _imp->renderer.setShowRender(render);
    _imp->renderer.setShowGuidePurpose(guide);
    publishState();
    update();
}

void
SceneViewport::setLightingMode(SceneViewportRenderer::LightingModeEnum mode)
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    if (settings) {
        // Its settingChanged brings every other 3D view along.
        settings->setViewer3DLighting((Settings::Viewer3DLightingEnum)mode);
    }
    _imp->renderer.setLightingMode(mode);
    publishState();
    update();
}

void
SceneViewport::setRendererId(const QString& id)
{
    const std::string renderer = id.toStdString();
    if (!_imp->usesRenderThread) {
        ++_imp->rendererSwitchLatest;
        _imp->rendererSwitchRunning = false;
        // A sync may hold the viewer lock for seconds: the switch waits for it to let go instead.
        _imp->rendererIdOwed = renderer;
        _imp->rendererIdOwedName = id;
        serviceOwedEngineWork();

        return;
    }
    // The render thread may be seconds into a frame of the renderer being left: the frame ends
    // before its next pass, and the switch goes on the render thread with nobody waiting for it.
    _imp->renderer.cancelBackgroundFrame();
    const U64 serial = ++_imp->rendererSwitchLatest;
    _imp->rendererSwitchRunning = true;
    if (!_imp->composingTimer->isActive()) {
        _imp->composingClock.start();
        _imp->composingTimer->start();
    }
    Implementation* imp = _imp.get();
    _imp->postToRenderThread([this, imp, renderer, id, serial]() {
        if (imp->rendererSwitchLatest != serial) {
            return;
        }
        runLogged("switching the renderer", [imp, &renderer]() { imp->renderer.setRendererId(renderer); });
        // Dropped by Qt if the widget is gone by then.
        imp->postToView([this, id, serial]() { onRendererSwitched(id, serial); });
    });
    publishState();
}

void
SceneViewport::onRendererSwitched(const QString& id,
                                  U64 serial)
{
    if (serial != _imp->rendererSwitchLatest) {
        return;
    }
    _imp->rendererSwitchRunning = false;
    if (!_imp->backgroundFrameRunning) {
        _imp->composingTimer->stop();
    }
    _imp->announcedRenderer = _imp->renderer.getActiveRendererId();
    Q_EMIT rendererChanged(id);
    if (_imp->followSceneOwed || _imp->renderer.hasPendingRendererSwitch()) {
        followSceneRenderer();
    }
    startBackgroundFrame();
    serviceDeferredInput();
    publishState();
    update();
}

void
SceneViewport::publishActiveRenderer()
{
    // Under Scene Default the delegate follows the stage's prim: the render row follows it.
    const std::string& active = _imp->renderer.getActiveRendererId();

    if (_imp->announcedRenderer != active) {
        _imp->announcedRenderer = active;
        setProperty("natronSceneActiveRenderer", QString::fromStdString(active));
        Q_EMIT rendererChanged(QString::fromStdString(_imp->renderer.getRendererId()));
    }
}

void
SceneViewport::setMaxSamples(int samples)
{
    _imp->renderer.setMaxSamples(samples);
    publishRefineState();
    update();
}

void
SceneViewport::setRenderEverything(bool on)
{
    _imp->renderer.setRenderEverything(on);
    if (on) {
        // Taking the mutex keeps the wake-up from falling between the thread's check and its wait.
        {
            std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
        }
        _imp->loadWake.notify_one();
        publishState();
    }
    update();
}

void
SceneViewport::setRefinementPaused(bool paused)
{
    _imp->renderer.setRefinementPaused(paused);
    publishRefineState();
    update();
}

void
SceneViewport::setGeoDisplayOptions(const GeoDisplayOptions& options)
{
    if (!_imp->geoDisplay->setOptions(options)) {
        return;
    }
    if (!_imp->requestedPayload.isEmpty()) {
        requestSync(_imp->requestedPayload, _imp->requestedError);
    }
    update();
}

void
SceneViewport::setDisplayTransform(const SceneViewportRenderer::DisplayTransform& transform)
{
    _imp->renderer.setDisplayTransform(transform);
    update();
}

void
SceneViewport::setLookThroughCamera(const QString& path)
{
    if (_imp->cameraLock.active) {
        endCameraLock();
    }
    _imp->lockedMoveAwaitsSync = false;
    _imp->renderer.setLookThroughCamera(path.toStdString());
    if (!path.isEmpty()) {
        {
            std::lock_guard<std::mutex> lock(_imp->queueMutex);
            _imp->pendingPivot = true;
        }
        _imp->queueChanged.notify_one();
    }
    endLockOutsideLookThrough();
    _imp->lockMessage.clear();
    publishState();
    update();
}

void
SceneViewport::requestFraming(const std::vector<std::string>& selection)
{
    {
        std::lock_guard<std::mutex> lock(_imp->queueMutex);
        _imp->pendingFramingId = ++_imp->framingRequested;
        _imp->pendingFramingSelection = selection;
    }
    _imp->queueChanged.notify_one();
    publishState();
}

void
SceneViewport::onFramingComputed(U64 id,
                                 const SceneViewportRenderer::FrameBounds& bounds)
{
    serviceDeferredInput();
    // A later request was taken with this one or follows it, and its answer is on its way.
    if (id != _imp->framingRequested) {
        return;
    }
    _imp->framingDone = id;
    // For scripts: the world bounds of what the stage draws, as the framing found them.
    setProperty("natronSceneFramedBounds", bounds.empty ? QVariant() : QVariant(QVariantList { bounds.min[0], bounds.min[1], bounds.min[2], bounds.max[0], bounds.max[1], bounds.max[2] }));
    _imp->renderer.applyFrameBounds(bounds);
    endLockOutsideLookThrough();
    publishState();
    update();
}

void
SceneViewport::frameScene()
{
    requestFraming(std::vector<std::string>());
}

void
SceneViewport::frameSelection()
{
    requestFraming(_imp->renderer.getSelectedPrims());
}

bool
SceneViewport::pickwalk(PickwalkEnum direction)
{
    const QStringList selection = getSelection();
    if (selection.isEmpty() || !_imp->renderer.hasScene()) {
        return true;
    }
    QStringList walked;
    QHash<QString, QString> remembered = _imp->pickwalkChildren;
    const bool read = _imp->renderer.tryReadStage([&](const SceneStage* stage) {
        const UsdStageRefPtr usdStage = stage ? stage->getStage() : UsdStageRefPtr();
        if (!usdStage) {
            walked = selection;

            return;
        }
        const Usd_PrimFlagsPredicate predicate = childPredicate();
        struct SiblingList {
            std::vector<QString> paths;
            QHash<QString, std::size_t> index;
        };
        std::map<SdfPath, SiblingList> siblingLists;
        std::vector<QString> targets;
        targets.reserve(std::size_t(selection.size()));
        for (const QString& path : selection) {
            QString target = path;
            const std::string pathString = path.toStdString();
            const UsdPrim prim = SdfPath::IsValidPathString(pathString) ? usdStage->GetPrimAtPath(SdfPath(pathString)) : UsdPrim();
            if (prim) {
                const UsdPrim parent = prim.GetParent();
                switch (direction) {
                case ePickwalkParent:
                    if (parent && !parent.IsPseudoRoot()) {
                        target = QString::fromStdString(parent.GetPath().GetString());
                        remembered.insert(target, path);
                    }
                    break;
                case ePickwalkChild: {
                    const std::string last = remembered.value(path).toStdString();
                    UsdPrim child;
                    if (SdfPath::IsValidPathString(last)) {
                        const SdfPath lastPath(last);
                        if (lastPath.GetParentPath() == prim.GetPath()) {
                            child = usdStage->GetPrimAtPath(lastPath);
                        }
                    }
                    if (!child || !predicate(child)) {
                        const UsdPrimSiblingRange children = prim.GetFilteredChildren(predicate);
                        child = children.empty() ? UsdPrim() : *children.begin();
                    }
                    if (child) {
                        target = QString::fromStdString(child.GetPath().GetString());
                    }
                    break;
                }
                case ePickwalkPrevSibling:
                case ePickwalkNextSibling: {
                    const UsdPrim container = parent ? parent : usdStage->GetPseudoRoot();
                    auto found = siblingLists.find(container.GetPath());
                    if (found == siblingLists.end()) {
                        SiblingList list;
                        for (const UsdPrim& sibling : container.GetFilteredChildren(predicate)) {
                            list.index.insert(QString::fromStdString(sibling.GetPath().GetString()), list.paths.size());
                            list.paths.push_back(QString::fromStdString(sibling.GetPath().GetString()));
                        }
                        found = siblingLists.emplace(container.GetPath(), std::move(list)).first;
                    }
                    const SiblingList& siblings = found->second;
                    const auto it = siblings.index.constFind(path);
                    if (it != siblings.index.constEnd()) {
                        const std::ptrdiff_t count = std::ptrdiff_t(siblings.paths.size());
                        const std::ptrdiff_t step = (direction == ePickwalkNextSibling) ? 1 : -1;
                        target = siblings.paths[std::size_t((std::ptrdiff_t(it.value()) + step + count) % count)];
                    }
                    break;
                }
                }
            }
            targets.push_back(target);
        }
        // Prims that walk onto the same target keep its last place, so the prim walked from the
        // current one stays last and current.
        QSet<QString> placed;
        placed.reserve(int(targets.size()));
        std::vector<QString> ordered;
        ordered.reserve(targets.size());
        for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
            if (!placed.contains(*it)) {
                placed.insert(*it);
                ordered.push_back(*it);
            }
        }
        walked.reserve(int(ordered.size()));
        for (auto it = ordered.rbegin(); it != ordered.rend(); ++it) {
            walked.push_back(*it);
        }
    });
    if (!read) {
        return false;
    }
    _imp->pickwalkChildren = remembered;
    select(walked, eSelectionModeReplace);

    return true;
}

bool
SceneViewport::pickMustWait()
{
    // The engine is busy for as long as a background frame runs, and a stage change not yet taken
    // in would have the pick do that frame's work on the render thread, with the main thread
    // waiting for it. Asking for the frame here brings the retry that follows it. A pick behind a
    // frame still on the GPU would have the main thread wait for the GPU; the poll that finds it
    // done retries. Under the Always stand-in no frame comes, and the pick takes the change in.
    // A frame owed only to draw a selection change goes after the pick, which would otherwise
    // wait for it: the pick hits the same prims with or without the tint. A tint-only frame
    // already running or on the GPU renders no pass, so the pick queues behind it and stays
    // synchronous.
    const bool stageFrame = _imp->renderer.needsStageFrame();
    if (stageFrame || !_imp->renderer.needsBackgroundFrame()) {
        startBackgroundFrame();
    }
    const bool tintRunning = _imp->backgroundFrameRunning && _imp->backgroundFrameTintOnly;
    const bool busy = tintRunning ? _imp->renderThreadBusyBesideFrames() : _imp->renderThreadBusy();
    const bool onGpu = _imp->presentPacer.inFlight() && !_imp->submittedTintOnly;

    return busy || onGpu || (_imp->usesRenderThread && stageFrame && (_imp->standInMode != Settings::eSceneStandInModeAlways));
}

namespace {
// The viewer's display binding authors its preview materials under this root; they are no part of the scene.
bool
isUnderPreviewRoot(const std::string& path)
{
    const std::string root = kSceneDisplayBindingRootPath;

    return (path.compare(0, root.size(), root) == 0) && ((path.size() == root.size()) || (path[root.size()] == '/'));
}
} // namespace

QString
SceneViewport::pickPrimAt(const QPoint& pos,
                          bool* busy)
{
    std::string path;

    if (_imp->glInitialized && _imp->renderer.hasScene() && context()) {
        if (pickMustWait()) {
            if (busy) {
                *busy = true;
            }

            return QString();
        }
        const qreal dpr = devicePixelRatio();
        const int x = int(pos.x() * dpr);
        const int y = int(pos.y() * dpr);
        const int w = int(width() * dpr);
        const int h = int(height() * dpr);
        runWithEngineContext([&]() { path = _imp->renderer.pick(x, y, w, h, busy); });
    }
    if (isUnderPreviewRoot(path)) {
        return QString();
    }

    return QString::fromStdString(path);
}

QStringList
SceneViewport::pickPrimsIn(const QRect& rect,
                           bool* busy)
{
    std::vector<std::string> paths;

    if (_imp->glInitialized && _imp->renderer.hasScene() && context()) {
        if (pickMustWait()) {
            if (busy) {
                *busy = true;
            }

            return QStringList();
        }
        const qreal dpr = devicePixelRatio();
        const QRect r = rect.normalized();
        const int left = int(r.left() * dpr);
        const int top = int(r.top() * dpr);
        const int right = int((r.right() + 1) * dpr) - 1;
        const int bottom = int((r.bottom() + 1) * dpr) - 1;
        const int w = int(width() * dpr);
        const int h = int(height() * dpr);
        runWithEngineContext([&]() { paths = _imp->renderer.pickRect(left, top, right, bottom, w, h, busy); });
    }

    paths.erase(std::remove_if(paths.begin(), paths.end(), [](const std::string& path) { return isUnderPreviewRoot(path); }), paths.end());

    return toStringList(paths);
}

void
SceneViewport::select(const QStringList& paths,
                      SelectionModeEnum mode)
{
    QStringList selection = getSelection();

    switch (mode) {
    case eSelectionModeReplace:
        selection = paths;
        break;
    case eSelectionModeAdd:
        // An added prim already selected becomes the current one.
        for (const QString& path : paths) {
            selection.removeAll(path);
            selection.push_back(path);
        }
        break;
    case eSelectionModeToggle:
        for (const QString& path : paths) {
            if (selection.contains(path)) {
                selection.removeAll(path);
            } else {
                selection.push_back(path);
            }
        }
        break;
    }
    setSelection(selection);
}

void
SceneViewport::selectPaths(const QStringList& paths)
{
    select(paths, eSelectionModeReplace);
}

void
SceneViewport::setSelection(const QStringList& paths)
{
    if (paths == getSelection()) {
        return;
    }
    std::vector<std::string> p;
    for (const QString& path : paths) {
        p.push_back(path.toStdString());
    }
    _imp->renderer.setSelectedPrims(p);
    _imp->editedPivotDirty = true;
    setProperty("natronSceneSelection", paths);
    publishGeoPick();
    update();
    Q_EMIT selectionChanged(paths);
}

void
SceneViewport::publishGeoPick()
{
    const std::vector<std::string> paths = _imp->renderer.getSelectedPrims();
    QVariantList picks;
    for (const std::string& path : paths) {
        GeoViewerLayer::Pick pick;
        if (_imp->geoDisplay->pickPrimitives(path, &pick)) {
            QVariantList primitives;
            for (GeoIndex index : pick.primitives) {
                primitives.push_back(QVariant::fromValue<qlonglong>(index));
            }
            picks.push_back(QVariantList { QString::fromStdString(pick.primPath), primitives });
        }
    }
    setProperty("natronGeoPick", picks);
    _imp->geoPickOwed = !paths.empty() && !_imp->geoDisplay->hasGeometry();
}

QStringList
SceneViewport::getSelection() const
{
    return toStringList(_imp->renderer.getSelectedPrims());
}

void
SceneViewport::setGeoPickMode(GeoComponentEnum mode)
{
    if (mode == _imp->geoPickMode) {
        return;
    }
    _imp->geoPickMode = mode;
    clearHover(false);
    scheduleHover(_imp->hoverThrottle.invalidate(_imp->hoverClock.elapsed()));
    GeoComponentSelection converted;
    converted.type = mode;
    if ((mode != eGeoComponentObjects) && !_imp->componentSelection.empty()) {
        const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
        if (convert && convert->detail()) {
            converted = convertedSelection(*convert->detail(), _imp->componentSelection, mode);
        }
    }
    const bool changed = (converted.elements != _imp->componentSelection.elements) || (converted.edges != _imp->componentSelection.edges);
    _imp->componentSelection = converted;
    refreshComponentState();
    Q_EMIT geoPickModeChanged(int(mode));
    if (changed) {
        Q_EMIT componentSelectionChanged();
    }
}

void
SceneViewport::convertComponentSelection(GeoComponentEnum mode)
{
    setGeoPickMode(mode);
}

void
SceneViewport::expandComponentSelection(int steps)
{
    if (!componentsPickable() || _imp->componentSelection.empty() || (steps == 0)) {
        return;
    }
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
    if (!convert || !convert->detail()) {
        return;
    }
    setComponentSelection(expandedSelection(*convert->detail(), _imp->componentSelection, steps));
}

GeoComponentEnum
SceneViewport::getGeoPickMode() const
{
    return _imp->geoPickMode;
}

void
SceneViewport::setGeometryContext(bool geometry)
{
    if (geometry == _imp->geometryContext) {
        return;
    }
    _imp->geometryContext = geometry;
    clearSceneComponentHighlight();
    refreshComponentState();
}

bool
SceneViewport::isGeometryContext() const
{
    return _imp->geometryContext;
}

bool
SceneViewport::componentsPickable() const
{
    return _imp->geometryContext && (_imp->geoPickMode != eGeoComponentObjects);
}

const GeoComponentSelection&
SceneViewport::getComponentSelection() const
{
    return _imp->componentSelection;
}

void
SceneViewport::setComponentSelection(const GeoComponentSelection& selection)
{
    if (selection == _imp->componentSelection) {
        return;
    }
    _imp->componentSelection = selection;
    refreshComponentState();
    Q_EMIT componentSelectionChanged();
}

void
SceneViewport::setSceneComponentHighlight(const std::string& primPath,
                                          GeoAttribClassEnum cls,
                                          std::vector<GeoIndex> indices)
{
    if (_imp->geometryContext || indices.empty() || primPath.empty() || ((cls != eGeoAttribClassPoint) && (cls != eGeoAttribClassPrimitive))) {
        clearSceneComponentHighlight();

        return;
    }
    const int count = int(indices.size());
    std::vector<std::pair<std::string, std::vector<GeoIndex>>> points, faces;
    ((cls == eGeoAttribClassPoint) ? points : faces).emplace_back(primPath, std::move(indices));
    _imp->displayHighlightCount = count;
    _imp->renderer.setDisplayHighlight(std::move(points), std::move(faces));
    setProperty("natronSceneHighlightCount", count);
    update();
}

void
SceneViewport::clearSceneComponentHighlight()
{
    if (_imp->displayHighlightCount == 0) {
        return;
    }
    _imp->displayHighlightCount = 0;
    _imp->renderer.setDisplayHighlight({}, {});
    setProperty("natronSceneHighlightCount", 0);
    update();
}

void
SceneViewport::setPickedComponents(const GeoComponentSelection& selection)
{
    const bool modeChanged = selection.type != _imp->geoPickMode;
    if (!modeChanged && (selection == _imp->componentSelection)) {
        return;
    }
    const bool changed = selection != _imp->componentSelection;
    _imp->geoPickMode = selection.type;
    _imp->componentSelection = selection;
    refreshComponentState();
    if (modeChanged) {
        Q_EMIT geoPickModeChanged(int(selection.type));
    }
    if (changed) {
        Q_EMIT componentSelectionChanged();
    }
}

bool
SceneViewport::componentSelectionFromPattern(const GeoDetail& detail,
                                             GeoComponentEnum type,
                                             const std::string& pattern,
                                             GeoComponentSelection* selection,
                                             std::string* error)
{
    selection->type = type;
    selection->elements.clear();
    selection->edges.clear();
    if (type == eGeoComponentEdges) {
        std::set<GeoEdge> edges;
        if (!geoSelectEdges(detail, pattern, &edges, error)) {
            return false;
        }
        selection->edges = edgesToNumbers(detail, std::vector<GeoEdge>(edges.begin(), edges.end()));

        return true;
    }
    if (type == eGeoComponentObjects) {
        return true;
    }
    const GeoAttribClassEnum cls = (type == eGeoComponentPoints) ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
    GeoElementMask mask;
    if (!geoSelectElements(detail, cls, pattern, &mask, error)) {
        return false;
    }
    selection->elements = numbersFromMask(detail, cls, mask);

    return true;
}

GeoDetailConstPtr
SceneViewport::shownDetail() const
{
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();

    return convert ? convert->detail() : GeoDetailConstPtr();
}

bool
SceneViewport::isReselecting() const
{
    return _imp->reselecting;
}

void
SceneViewport::beginReselect(const GeoComponentSelection& selection)
{
    if (!_imp->reselecting) {
        _imp->reselectPickMode = _imp->geoPickMode;
        _imp->reselectSelection = _imp->componentSelection;
    }
    _imp->reselecting = true;
    setProperty("natronGeoReselecting", true);
    // Not setGeoPickMode(): the selection is in the numbers of the geometry to come, so nothing is converted.
    const GeoComponentEnum previous = _imp->geoPickMode;
    _imp->geoPickMode = selection.type;
    _imp->componentSelection = selection;
    refreshComponentState();
    if (previous != selection.type) {
        Q_EMIT geoPickModeChanged(int(selection.type));
    }
    Q_EMIT componentSelectionChanged();
}

void
SceneViewport::setReselectLoading(bool loading)
{
    _imp->reselectLoading = loading;
    setProperty("natronGeoReselectLoading", loading);
    if (!loading) {
        _imp->hasQueuedPattern = false;
        _imp->queuedPattern.clear();
    }
}

bool
SceneViewport::applyQueuedPattern(const GeoDetail& detail,
                                  std::string* error)
{
    const bool queued = _imp->hasQueuedPattern;
    const std::string pattern = _imp->queuedPattern;
    setReselectLoading(false);

    return !queued || applyPattern(detail, pattern, error);
}

void
SceneViewport::endReselect()
{
    if (!_imp->reselecting) {
        return;
    }
    _imp->reselecting = false;
    setProperty("natronGeoReselecting", false);
    setReselectLoading(false);
    const GeoComponentEnum previous = _imp->geoPickMode;
    _imp->geoPickMode = _imp->reselectPickMode;
    _imp->componentSelection = _imp->reselectSelection;
    _imp->reselectSelection = GeoComponentSelection();
    refreshComponentState();
    if (previous != _imp->geoPickMode) {
        Q_EMIT geoPickModeChanged(int(_imp->geoPickMode));
    }
    Q_EMIT componentSelectionChanged();
}

void
SceneViewport::selectComponents(const GeoComponentSelection& picked,
                                SelectionModeEnum mode)
{
    GeoComponentSelection selection;
    selection.type = picked.type;
    if ((mode == eSelectionModeReplace) || (_imp->componentSelection.type != picked.type)) {
        selection = picked;
    } else {
        GeoComponentSelection current = _imp->componentSelection;
        GeoComponentSelection added = picked;
        current.normalize();
        added.normalize();
        if (mode == eSelectionModeAdd) {
            std::set_union(current.elements.begin(), current.elements.end(), added.elements.begin(), added.elements.end(), std::back_inserter(selection.elements));
            std::set_union(current.edges.begin(), current.edges.end(), added.edges.begin(), added.edges.end(), std::back_inserter(selection.edges));
        } else {
            std::set_symmetric_difference(current.elements.begin(), current.elements.end(), added.elements.begin(), added.elements.end(), std::back_inserter(selection.elements));
            std::set_symmetric_difference(current.edges.begin(), current.edges.end(), added.edges.begin(), added.edges.end(), std::back_inserter(selection.edges));
        }
    }
    selection.normalize();
    _imp->componentLead = picked;
    setComponentSelection(selection);
}

namespace {

// Escape closes it and hands the keys back to the view.
class PatternField
    : public QLineEdit {
public:
    explicit PatternField(QWidget* parent)
        : QLineEdit(parent)
    {
    }

private:
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL
    {
        if (e->key() == Qt::Key_Escape) {
            hide();
            if (QWidget* view = parentWidget()) {
                view->setFocus(Qt::OtherFocusReason);
            }
            e->accept();

            return;
        }
        QLineEdit::keyPressEvent(e);
        // QLineEdit ignores Enter after returnPressed; passed on, it would also end a reselect in the view.
        if ((e->key() == Qt::Key_Return) || (e->key() == Qt::Key_Enter)) {
            e->accept();
        }
    }
};

} // anonymous namespace

void
SceneViewport::openPatternSelect()
{
    if (!_imp->patternField) {
        QLineEdit* field = new PatternField(this);
        field->setObjectName(QString::fromUtf8("geoPatternField"));
        field->setPlaceholderText(tr("Pattern, such as 0-9 group1 @P.y>0"));
        field->setToolTip(tr("Selects the components of the pick mode the group pattern matches. Enter selects, Escape closes."));
        field->setClearButtonEnabled(true);
        // Native, so that it shows above the present window rather than under it.
        field->setAttribute(Qt::WA_NativeWindow);
        QObject::connect(field, &QLineEdit::returnPressed, this, [this, field]() {
            std::string error;
            if (selectByPattern(field->text().trimmed().toStdString(), &error)) {
                field->hide();
                setFocus(Qt::OtherFocusReason);
            } else {
                field->setToolTip(QString::fromStdString(error));
                setProperty("natronGeoPatternError", QString::fromStdString(error));
            }
        });
        _imp->patternField = field;
    }
    QLineEdit* field = _imp->patternField;
    const int width = std::min(TO_DPIX(360), std::max(TO_DPIX(120), this->width() - TO_DPIX(12)));
    field->setGeometry((this->width() - width) / 2, TO_DPIY(6), width, field->sizeHint().height());
    setProperty("natronGeoPatternError", QString());
    field->show();
    field->raise();
    field->selectAll();
    field->setFocus(Qt::ShortcutFocusReason);
}

bool
SceneViewport::selectByPattern(const std::string& pattern,
                               std::string* error)
{
    if (_imp->reselectLoading) {
        _imp->hasQueuedPattern = true;
        _imp->queuedPattern = pattern;

        return true;
    }
    const GeoDetailConstPtr detail = shownDetail();
    if (!detail) {
        *error = tr("No geometry is shown.").toStdString();

        return false;
    }

    return applyPattern(*detail, pattern, error);
}

bool
SceneViewport::applyPattern(const GeoDetail& detail,
                            const std::string& pattern,
                            std::string* error)
{
    const GeoComponentEnum type = (_imp->geoPickMode == eGeoComponentObjects) ? eGeoComponentPoints : _imp->geoPickMode;
    GeoComponentSelection selection;
    if (!componentSelectionFromPattern(detail, type, pattern, &selection, error)) {
        return false;
    }
    if (type == _imp->geoPickMode) {
        setComponentSelection(selection);
    } else {
        setPickedComponents(selection);
    }

    return true;
}

GeoComponentSelection
SceneViewport::pickComponentsAt(const QPoint& pos,
                                bool* busy)
{
    GeoComponentSelection selection;
    selection.type = _imp->geoPickMode;
    if (!componentsPickable() || !_imp->glInitialized || !_imp->renderer.hasScene() || !context()) {
        return selection;
    }
    if (pickMustWait()) {
        if (busy) {
            *busy = true;
        }

        return selection;
    }
    const qreal dpr = devicePixelRatio();
    const int x = int(pos.x() * dpr);
    const int y = int(pos.y() * dpr);
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    // A face is under the pointer or not; a point or an edge is a few pixels wide at most.
    const int radius = (selection.type == eGeoComponentPrimitives) ? 0 : int(std::lround(kComponentPickRadius * dpr));
    if (selection.type == eGeoComponentPoints) {
        return pointsProjectedIn(*_imp->geoDisplay, _imp->renderer, w, h, QRectF(x - radius + 0.5, y - radius + 0.5, 2 * radius, 2 * radius), true);
    }
    std::vector<GeoViewerLayer::ComponentHit> hits;
    runWithEngineContext([&]() { hits = _imp->renderer.pickComponents(selection.type, x - radius, y - radius, x + radius, y + radius, w, h, true, busy); });
    _imp->geoDisplay->mapComponentHits(hits, true, &selection);
    if (selection.empty() && (selection.type == eGeoComponentPrimitives) && !(busy && *busy)) {
        selection.elements = pickedPackedUsdPrimitives(*_imp->geoDisplay, _imp->renderer, w, h, QRectF(x, y, 1, 1), true);
    }
    if (selection.empty() && (selection.type != eGeoComponentPrimitives) && !(busy && *busy)) {
        std::vector<GeoViewerLayer::ComponentHit> faces;
        runWithEngineContext([&]() { faces = _imp->renderer.pickComponents(eGeoComponentPrimitives, x - radius, y - radius, x + radius, y + radius, w, h, false, busy); });
        if (!(busy && *busy)) {
            selection = componentsOfPickedFaces(*_imp->geoDisplay, _imp->renderer, faces, selection.type, w, h,
                                                QRectF(x - radius, y - radius, 2 * radius + 1, 2 * radius + 1), true);
        }
    }
    if (selection.empty() && (selection.type == eGeoComponentEdges) && !(busy && *busy)) {
        // A click inside a face picks that face's edge nearest the pointer, however far it is.
        std::vector<GeoViewerLayer::ComponentHit> face;
        runWithEngineContext([&]() { face = _imp->renderer.pickComponents(eGeoComponentPrimitives, x, y, x, y, w, h, true, busy); });
        if (!(busy && *busy)) {
            const double span = 2. * std::max(w, h);
            selection = componentsOfPickedFaces(*_imp->geoDisplay, _imp->renderer, face, selection.type, w, h,
                                                QRectF(x + 0.5 - span, y + 0.5 - span, 2. * span, 2. * span), true);
        }
    }

    return selection;
}

GeoComponentSelection
SceneViewport::pickComponentsIn(const QRect& rect,
                                bool* busy)
{
    GeoComponentSelection selection;
    selection.type = _imp->geoPickMode;
    if (!componentsPickable() || !_imp->glInitialized || !_imp->renderer.hasScene() || !context()) {
        return selection;
    }
    if (pickMustWait()) {
        if (busy) {
            *busy = true;
        }

        return selection;
    }
    const qreal dpr = devicePixelRatio();
    const QRect r = rect.normalized();
    const int left = int(r.left() * dpr);
    const int top = int(r.top() * dpr);
    const int right = int((r.right() + 1) * dpr) - 1;
    const int bottom = int((r.bottom() + 1) * dpr) - 1;
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    if (selection.type == eGeoComponentPoints) {
        return pointsProjectedIn(*_imp->geoDisplay, _imp->renderer, w, h, QRectF(left, top, right - left + 1, bottom - top + 1), false);
    }
    std::vector<GeoViewerLayer::ComponentHit> hits;
    runWithEngineContext([&]() { hits = _imp->renderer.pickComponents(selection.type, left, top, right, bottom, w, h, false, busy); });
    _imp->geoDisplay->mapComponentHits(hits, false, &selection);
    if ((selection.type == eGeoComponentPrimitives) && !(busy && *busy)) {
        const std::vector<GeoIndex> packed = pickedPackedUsdPrimitives(*_imp->geoDisplay, _imp->renderer, w, h,
                                                                       QRectF(left, top, right - left + 1, bottom - top + 1), false);
        selection.elements.insert(selection.elements.end(), packed.begin(), packed.end());
        selection.normalize();
    }
    if ((selection.type != eGeoComponentPrimitives) && !(busy && *busy)) {
        std::vector<GeoViewerLayer::ComponentHit> faces;
        runWithEngineContext([&]() { faces = _imp->renderer.pickComponents(eGeoComponentPrimitives, left, top, right, bottom, w, h, false, busy); });
        if (busy && *busy) {
            return selection;
        }
        const GeoComponentSelection onFaces = componentsOfPickedFaces(*_imp->geoDisplay, _imp->renderer, faces, selection.type, w, h,
                                                                      QRectF(left, top, right - left + 1, bottom - top + 1), false);
        selection.elements.insert(selection.elements.end(), onFaces.elements.begin(), onFaces.elements.end());
        selection.edges.insert(selection.edges.end(), onFaces.edges.begin(), onFaces.edges.end());
        selection.normalize();
    }

    return selection;
}

std::string
SceneViewport::componentSelectionPattern(const GeoDetail& detail,
                                         const GeoComponentSelection& selection,
                                         bool collapseFull)
{
    if (selection.empty()) {
        return std::string();
    }
    if (selection.type == eGeoComponentEdges) {
        const std::vector<GeoEdge> edges = edgesFromNumbers(detail, selection.edges);

        return geoEncodeEdgePattern(detail, edges, true);
    }
    if (selection.type == eGeoComponentObjects) {
        return std::string();
    }
    const GeoAttribClassEnum cls = (selection.type == eGeoComponentPoints) ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;

    return geoEncodePattern(detail, cls, maskFromNumbers(detail, cls, selection.elements), true, collapseFull);
}

GeoComponentSelection
SceneViewport::convertedComponentSelection(const GeoDetail& detail,
                                           const GeoComponentSelection& selection,
                                           GeoComponentEnum type)
{
    return convertedSelection(detail, selection, type);
}

void
SceneViewport::createFromSelection(const QStringList& paths)
{
    if (!componentsPickable()) {
        createFromPrims(paths);

        return;
    }
    if (!_imp->selectionActions.createFromComponents) {
        return;
    }
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
    const GeoDetailConstPtr detail = convert ? convert->detail() : GeoDetailConstPtr();
    // Without the geometry the numbers were picked on, they can't be carried to another class.
    const GeoComponentSelection selection = detail ? _imp->componentSelection : GeoComponentSelection();
    _imp->selectionActions.createFromComponents(detail, selection);
}

void
SceneViewport::createFromPrims(const QStringList& paths)
{
    if (!_imp->geometryContext) {
        if (_imp->selectionActions.createFromSelection) {
            _imp->selectionActions.createFromSelection(paths);
        }

        return;
    }
    if (!_imp->selectionActions.createFromComponents) {
        return;
    }
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
    const GeoDetailConstPtr detail = convert ? convert->detail() : GeoDetailConstPtr();
    GeoComponentSelection selection;
    selection.type = eGeoComponentPrimitives;
    if (detail) {
        for (const QString& path : paths) {
            GeoViewerLayer::Pick pick;
            if (GeoViewerLayer::pickPrimitives(*convert, path.toStdString(), &pick)) {
                selection.elements.insert(selection.elements.end(), pick.primitives.begin(), pick.primitives.end());
            }
        }
        selection.normalize();
    }
    _imp->selectionActions.createFromComponents(detail, selection);
}

void
SceneViewport::refreshComponentState()
{
    const bool pickable = componentsPickable();
    GeoComponentSelection shown;
    shown.type = _imp->geoPickMode;
    if (pickable && (_imp->componentSelection.type == _imp->geoPickMode)) {
        shown = _imp->componentSelection;
    }
    if (_imp->geoDisplay->setComponentState(pickable ? _imp->geoPickMode : eGeoComponentObjects, shown) && !_imp->requestedPayload.isEmpty()) {
        // Only the guides change: the stage keeps the payload it has.
        {
            std::lock_guard<std::mutex> lock(_imp->queueMutex);
            _imp->pendingStageEdit = true;
        }
        _imp->queueChanged.notify_one();
    }
    refreshComponentHighlight();

    setProperty("natronGeoPickMode", QString::fromUtf8(geoPickModeName(_imp->geoPickMode)));
    setProperty("natronGeoComponents", pickable);
    const GeoComponentSelection& selection = _imp->componentSelection;
    setProperty("natronGeoSelectionCount", int(selection.elements.size() + selection.edges.size()));
    QString pattern;
    const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
    if (convert && convert->detail()) {
        pattern = QString::fromStdString(componentSelectionPattern(*convert->detail(), selection));
    }
    setProperty("natronGeoSelection", pattern);
    update();
} // SceneViewport::refreshComponentState

void
SceneViewport::refreshComponentHighlight()
{
    const bool pickable = componentsPickable();
    const std::shared_ptr<const GeoUsdConvert> convert = pickable ? _imp->geoDisplay->componentConvert() : std::shared_ptr<const GeoUsdConvert>();
    std::vector<std::pair<std::string, std::vector<int>>> edges, faces;
    if (convert && (_imp->componentSelection.type == _imp->geoPickMode)) {
        if (_imp->componentSelection.type == eGeoComponentEdges) {
            edges = GeoViewerLayer::componentHighlights(*convert, _imp->componentSelection);
        } else if (_imp->componentSelection.type == eGeoComponentPrimitives) {
            faces = GeoViewerLayer::componentHighlights(*convert, _imp->componentSelection);
        }
    }
    if (convert != _imp->highlightConvert) {
        // Indices into the geometry replaced name other components, or none.
        clearHover(false);
        scheduleHover(_imp->hoverThrottle.invalidate(_imp->hoverClock.elapsed()));
    }
    _imp->highlightConvert = convert;
    _imp->renderer.setComponentHighlight(pickable, std::move(edges), std::move(faces));
    update();
}

void
SceneViewport::setTransformNodeProvider(const std::function<NodePtr()>& provider)
{
    _imp->transformNodeProvider = provider;
    update();
}

NodePtr
SceneViewport::getHandleNode() const
{
    return _imp->transformNodeProvider ? _imp->transformNodeProvider() : NodePtr();
}

bool
SceneViewport::drawsHandleOf(const NodePtr& node) const
{
    if (!node) {
        return false;
    }
    if (dynamic_cast<USDEditTransform*>(node->getEffectInstance().get())) {
        return !_imp->geometryContext;
    }
    const std::string id = node->getPluginID();
    if (!_imp->geometryContext || ((id != PLUGINID_NATRON_GEOTRANSFORM) && (id != PLUGINID_NATRON_GEOUVPROJECT) && (id != PLUGINID_NATRON_GEOPRIMITIVE))) {
        return false;
    }
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(node->getEffectInstance().get());
    std::vector<GeoNodeHandle> handles;

    return native && native->getGeoNodeHandles(_imp->frame, &handles) && !handles.empty();
}

void
SceneViewport::setPaintNodeProvider(const std::function<NodePtr()>& provider)
{
    _imp->paintNodeProvider = provider;
}

void
SceneViewport::setAttribPaintNodeProvider(const std::function<NodePtr()>& provider)
{
    if (!_imp->attribPaint) {
        _imp->attribPaint = std::make_unique<GeoAttribPaintTool>(this);
        _imp->attribPaint->setUndoHistory([this]() { return _imp->undoHistory.data(); });
    }
    _imp->attribPaint->setProvider(provider);
}

void
SceneViewport::refreshAttribPaintTarget()
{
    if (_imp->attribPaint) {
        _imp->attribPaint->followTarget();
    }
}

void
SceneViewport::setTransformTarget(const std::shared_ptr<SceneTransformTarget>& target)
{
    _imp->transformTarget = target;
}

void
SceneViewport::setTransformTool(int tool)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    if ((tool == SceneTransform::eToolNodeHandle) && !getHandleNode()) {
        return;
    }
    _imp->renderer.setTransformTool(tool);
    _imp->renderer.setHighlightedTransformHandle(SceneGizmo::kNoHandle);
    _imp->editedPivotDirty = true;
    publishState();
    update();
}

bool
SceneViewport::offersTransformTool(int tool) const
{
    return (tool != SceneTransform::eToolNodeHandle) || bool(getHandleNode());
}

void
SceneViewport::leaveNodeHandleToolWithoutNode()
{
    if ((_imp->renderer.getTransformTool() == SceneTransform::eToolNodeHandle) && !getHandleNode()) {
        setTransformTool(SceneTransform::eToolSelect);
    }
}

int
SceneViewport::getTransformTool() const
{
    return _imp->renderer.getTransformTool();
}

void
SceneViewport::cycleTransformTool()
{
    const int tool = _imp->renderer.getTransformTool();

    setTransformTool(((tool >= SceneTransform::eToolTranslate) && (tool < SceneTransform::eToolTransform)) ? tool + 1 : SceneTransform::eToolTranslate);
}

void
SceneViewport::setTransformSpace(int space)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    if (const KnobChoicePtr knob = _imp->editSpaceKnob()) {
        // A GeoEdit has no parent space; Local keeps Local Frame by Connectivity.
        if (space == SceneTransform::eSpaceParent) {
            return;
        }
        const int oldValue = knob->getValue();
        int newValue = oldValue;
        if (space == SceneTransform::eSpaceWorld) {
            newValue = (int)eGeoEditSpaceGlobal;
        } else if (oldValue == (int)eGeoEditSpaceGlobal) {
            newValue = (int)eGeoEditSpaceLocalFrame;
        }
        const NodePtr node = _imp->optionsNode.lock();
        if (node && (newValue != oldValue)) {
            SetChoiceKnobCommand* command = new SetChoiceKnobCommand(knob, oldValue, newValue, tr("Set %1 Transform Space").arg(QString::fromUtf8(node->getLabel().c_str())));
            if (_imp->undoHistory) {
                _imp->undoHistory->push(command, UndoScope(UndoScope::holderForNode(node)));
            } else {
                command->redo();
                delete command;
            }
        }
    }
    _imp->renderer.setTransformSpace(space);
    publishState();
    update();
}

void
SceneViewport::setTransformPivot(int pivot)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    _imp->renderer.setTransformPivot(pivot);
    _imp->editedPivotDirty = true;
    _imp->refreshEditedPivot();
    publishState();
    update();
}

void
SceneViewport::setTransformPivotMode(bool pivotMode)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    _imp->renderer.setTransformPivotMode(pivotMode);
    _imp->renderer.setHighlightedTransformHandle(SceneGizmo::kNoHandle);
    publishState();
    update();
}

void
SceneViewport::setTransformHandleScale(double scale)
{
    if ((_imp->handle != SceneGizmo::kNoHandle) || !(scale > 0.) || !std::isfinite(scale)) {
        return;
    }
    _imp->renderer.setTransformHandleScale(scale);
    if (SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr()) {
        settings->setViewer3DHandleSize(scale);
    }
    publishState();
    update();
}

void
SceneViewport::setTransformPersistent(bool persistent)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    _imp->renderer.setTransformPersistent(persistent);
    _imp->editedPivotDirty = true;
    publishState();
    update();
}

void
SceneViewport::setTransformDetached(bool detached)
{
    if (_imp->handle != SceneGizmo::kNoHandle) {
        return;
    }
    _imp->renderer.setTransformDetached(detached);
    publishState();
    update();
}

bool
SceneViewport::keyTransforms()
{
    SceneTransformDrag drag;
    bool busy = false;
    bool keyed = false;

    if (_imp->renderer.getSelectionTransformPrims(_imp->frame, &drag, &busy) && _imp->transformTarget) {
        keyed = _imp->transformTarget->keyTransforms(drag);
    }
    if (!keyed) {
        showTransformMessage(busy ? tr("The scene is loading: nothing was keyed") : tr("Nothing to key: the selection's handles drive no transform knobs"));
    }

    return keyed;
}

void
SceneViewport::showTransformMessage(const QString& message)
{
    _imp->transformMessage = message;
    setProperty("natronSceneTransformMessage", message);
    if (!_imp->transformMessageTimer) {
        _imp->transformMessageTimer = new QTimer(this);
        _imp->transformMessageTimer->setSingleShot(true);
        _imp->transformMessageTimer->setInterval(3000);
        QObject::connect(_imp->transformMessageTimer, &QTimer::timeout, this, [this]() {
            _imp->transformMessage.clear();
            updateOverlay();
        });
    }
    _imp->transformMessageTimer->start();
    updateOverlay();
}

void
SceneViewport::setViewedNodeProvider(const std::function<NodePtr()>& provider)
{
    _imp->viewedNodeProvider = provider;
}

namespace {
struct PolygonBudgetKnobs {
    bool on = false;
    bool loadBudget = false;
    U64 loadLimit = 0;
    SceneViewportRenderer::BudgetSettings settings;
    SceneViewportRenderer::BudgetBoxesEnum budgetBoxes = SceneViewportRenderer::eBudgetBoxesBoxWire;
};

double
viewerKnobNumber(const NodePtr& node,
                 const char* name,
                 double fallback)
{
    const KnobIPtr knob = node ? node->getKnobByName(name) : KnobIPtr();

    if (KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knob.get())) {
        return isBool->getValue() ? 1. : 0.;
    }
    if (KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get())) {
        return isInt->getValue();
    }
    if (KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get())) {
        return isDouble->getValue();
    }

    return fallback;
}

void
setViewerKnobNumber(const NodePtr& node,
                    const char* name,
                    double value)
{
    const KnobIPtr knob = node ? node->getKnobByName(name) : KnobIPtr();

    if (KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knob.get())) {
        isBool->setValue(value != 0.);
    } else if (KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get())) {
        isInt->setValue(int(value));
    } else if (KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get())) {
        isDouble->setValue(value);
    }
}

// Without a Viewer node, the budget is off.
PolygonBudgetKnobs
readPolygonBudgetKnobs(const NodePtr& node)
{
    PolygonBudgetKnobs knobs;

    if (!node) {
        return knobs;
    }
    knobs.on = viewerKnobNumber(node, kViewerParamPolygonBudget, 0.) != 0.;
    knobs.settings.limit = (unsigned long long)std::max(0., viewerKnobNumber(node, kViewerParamPolygonLimit, double(knobs.settings.limit)));
    knobs.loadBudget = viewerKnobNumber(node, kViewerParamLoadBudget, 0.) != 0.;
    knobs.loadLimit = U64(std::max(0., viewerKnobNumber(node, kViewerParamLoadLimit, 0.)));
    knobs.settings.countWholeScene = viewerKnobNumber(node, kViewerParamCountWholeScene, 0.) != 0.;
    knobs.settings.cullDistance = viewerKnobNumber(node, kViewerParamCullDistance, 0.);
    knobs.settings.fractionDistance = viewerKnobNumber(node, kViewerParamFractionDistance, 0.);
    knobs.settings.fractionPercent = viewerKnobNumber(node, kViewerParamFractionPercent, knobs.settings.fractionPercent);
    const int budgetBoxes = int(viewerKnobNumber(node, kViewerParamBudgetBoxes, 0.));
    if ((budgetBoxes >= SceneViewportRenderer::eBudgetBoxesBoxWire) && (budgetBoxes <= SceneViewportRenderer::eBudgetBoxesOff)) {
        knobs.budgetBoxes = SceneViewportRenderer::BudgetBoxesEnum(budgetBoxes);
    }

    return knobs;
}
} // anon namespace

void
SceneViewport::setPolygonBudgetKnobs(const std::function<NodePtr()>& viewerNode,
                                     const std::function<void(const QString& text, const std::function<void()>& apply)>& edit)
{
    _imp->budgetNodeProvider = viewerNode;
    _imp->budgetEdit = edit;
    refreshPolygonBudget();
}

void
SceneViewport::refreshPolygonBudget()
{
    const PolygonBudgetKnobs knobs = readPolygonBudgetKnobs(_imp->budgetNodeProvider ? _imp->budgetNodeProvider() : NodePtr());

    _imp->renderer.setBudgetBoxes(knobs.budgetBoxes);
    if (knobs.on) {
        _imp->cameraIdleTimer->start();
    } else {
        _imp->cameraIdleTimer->stop();
        _imp->renderer.stopBudget();
    }
    if (_imp->renderer.setLoadFaceLimit(knobs.loadBudget ? knobs.loadLimit : U64(0))) {
        // Taking the mutex keeps the wake-up from falling between the thread's check and its wait.
        {
            std::lock_guard<std::mutex> lock(_imp->loadWakeMutex);
        }
        _imp->loadWake.notify_one();
        publishState();
    }
    update();
}

void
SceneViewport::onCameraIdle()
{
    const PolygonBudgetKnobs knobs = readPolygonBudgetKnobs(_imp->budgetNodeProvider ? _imp->budgetNodeProvider() : NodePtr());

    // Before the first frame there is no camera to solve for; that frame starts the timer again.
    if (knobs.on && _imp->renderer.requestBudget(knobs.settings)) {
        publishOutOfDate();
    }
}

void
SceneViewport::editPolygonBudgetKnob(const char* name,
                                     const QString& text,
                                     double value)
{
    const NodePtr node = _imp->budgetNodeProvider ? _imp->budgetNodeProvider() : NodePtr();

    if (!node) {
        return;
    }
    const std::string knobName(name);
    const std::function<void()> apply = [node, knobName, value]() { setViewerKnobNumber(node, knobName.c_str(), value); };
    if (_imp->budgetEdit) {
        _imp->budgetEdit(text, apply);
    } else {
        apply();
    }
    refreshPolygonBudget();
}

void
SceneViewport::publishBudget()
{
    const NodePtr node = _imp->budgetNodeProvider ? _imp->budgetNodeProvider() : NodePtr();
    const bool on = node && (viewerKnobNumber(node, kViewerParamPolygonBudget, 0.) != 0.);
    const unsigned long long cameraSerial = _imp->renderer.getFrameCameraSerial();

    if (cameraSerial != _imp->seenFrameCamera) {
        _imp->seenFrameCamera = cameraSerial;
        if (on) {
            _imp->cameraIdleTimer->start();
        }
    }
    const SceneViewportRenderer::BudgetStats stats = _imp->renderer.getBudgetStats();
    QString hud;
    if (on && (stats.serial != 0)) {
        hud = tr("Budget: %1 / %2 polys, %3 demoted, %4 culled").arg(stats.drawn).arg(stats.limit).arg(stats.demoted).arg(stats.culled);
        if (!stats.aloneOverLimit.empty()) {
            QString alone = QString::fromStdString(stats.aloneOverLimit);
            if (stats.aloneOverLimitInstance >= 0) {
                alone += QString::fromUtf8("[%1]").arg(stats.aloneOverLimitInstance);
            }
            hud += tr(" (%1 alone exceeds the limit)").arg(alone);
        }
    }
    QVariantMap published;
    published[QString::fromUtf8("on")] = on;
    published[QString::fromUtf8("bound")] = stats.bound;
    published[QString::fromUtf8("serial")] = QVariant::fromValue<qulonglong>(stats.serial);
    published[QString::fromUtf8("requested")] = QVariant::fromValue<qulonglong>(stats.requested);
    published[QString::fromUtf8("solved")] = QVariant::fromValue<qulonglong>(stats.solved);
    published[QString::fromUtf8("countsDiscarded")] = QVariant::fromValue<qulonglong>(stats.countsDiscarded);
    published[QString::fromUtf8("counted")] = QVariant::fromValue<qulonglong>(stats.counted);
    published[QString::fromUtf8("drawn")] = QVariant::fromValue<qulonglong>(stats.drawn);
    published[QString::fromUtf8("limit")] = QVariant::fromValue<qulonglong>(stats.limit);
    published[QString::fromUtf8("demoted")] = QVariant::fromValue<qulonglong>(stats.demoted);
    published[QString::fromUtf8("culled")] = QVariant::fromValue<qulonglong>(stats.culled);
    published[QString::fromUtf8("aloneOverLimit")] = QString::fromStdString(stats.aloneOverLimit);
    published[QString::fromUtf8("aloneOverLimitInstance")] = QVariant::fromValue<qlonglong>(stats.aloneOverLimitInstance);
    published[QString::fromUtf8("hidden")] = QVariant::fromValue<qulonglong>(stats.hidden);
    published[QString::fromUtf8("masked")] = QVariant::fromValue<qulonglong>(stats.masked);
    published[QString::fromUtf8("facedMeshes")] = QVariant::fromValue<qulonglong>(stats.facedMeshes);
    published[QString::fromUtf8("held")] = QVariant::fromValue<qulonglong>(stats.held);
    published[QString::fromUtf8("applies")] = QVariant::fromValue<qulonglong>(stats.applies);
    published[QString::fromUtf8("budgetBoxFrames")] = QVariant::fromValue<qulonglong>(stats.budgetBoxFrames);
    published[QString::fromUtf8("budgetBoxDrops")] = QVariant::fromValue<qulonglong>(stats.budgetBoxDrops);
    published[QString::fromUtf8("budgetBoxCount")] = QVariant::fromValue<qulonglong>(stats.budgetBoxCount);
    published[QString::fromUtf8("budgetBoxInstances")] = QVariant::fromValue<qulonglong>(stats.budgetBoxInstances);
    published[QString::fromUtf8("budgetBoxMarkers")] = QVariant::fromValue<qulonglong>(stats.budgetBoxMarkers);
    published[QString::fromUtf8("heldBoxCount")] = QVariant::fromValue<qulonglong>(stats.heldBoxCount);
    published[QString::fromUtf8("heldBoxFrames")] = QVariant::fromValue<qulonglong>(stats.heldBoxFrames);
    published[QString::fromUtf8("heldBareFrames")] = QVariant::fromValue<qulonglong>(stats.heldBareFrames);
    published[QString::fromUtf8("cameraSerial")] = QVariant::fromValue<qulonglong>(cameraSerial);
    published[QString::fromUtf8("idlePending")] = _imp->cameraIdleTimer->isActive();
    published[QString::fromUtf8("hud")] = hud;
    published[QString::fromUtf8("eye")] = QVariantList { stats.eye[0], stats.eye[1], stats.eye[2] };
    published[QString::fromUtf8("demoteDistance")] = stats.demoteDistance;
    published[QString::fromUtf8("countMs")] = stats.countMs;
    published[QString::fromUtf8("countReadMs")] = stats.countReadMs;
    published[QString::fromUtf8("unitsComputed")] = QVariant::fromValue<qulonglong>(stats.unitsComputed);
    published[QString::fromUtf8("solveMs")] = stats.solveMs;
    published[QString::fromUtf8("boxesMs")] = stats.boxesMs;
    published[QString::fromUtf8("solvesDiscarded")] = QVariant::fromValue<qulonglong>(stats.solvesDiscarded);
    published[QString::fromUtf8("solvesRefused")] = QVariant::fromValue<qulonglong>(stats.solvesRefused);
    published[QString::fromUtf8("stopToSolveMs")] = stats.stopToSolveMs;
    published[QString::fromUtf8("requestToSolveMs")] = stats.requestToSolveMs;
    published[QString::fromUtf8("solveToApplyMs")] = stats.solveToApplyMs;
    published[QString::fromUtf8("applyMs")] = stats.applyMs;
    published[QString::fromUtf8("firstFrameMs")] = stats.firstFrameMs;
    published[QString::fromUtf8("stopToFrameMs")] = stats.stopToFrameMs;
    published[QString::fromUtf8("stopToFrameFrames")] = QVariant::fromValue<qulonglong>(stats.stopToFrameFrames);
    QVariantMap spans;
    for (const std::pair<const std::string, SceneViewportRenderer::BudgetStats::Span>& span : stats.spans) {
        QVariantMap entry;
        entry[QString::fromUtf8("lastMs")] = span.second.lastMs;
        entry[QString::fromUtf8("maxMs")] = span.second.maxMs;
        entry[QString::fromUtf8("totalMs")] = span.second.totalMs;
        entry[QString::fromUtf8("count")] = QVariant::fromValue<qulonglong>(span.second.count);
        spans[QString::fromStdString(span.first)] = entry;
    }
    published[QString::fromUtf8("spans")] = spans;
    const auto pathList = [](const std::vector<std::string>& paths) {
        QStringList list;
        for (const std::string& path : paths) {
            list.push_back(QString::fromStdString(path));
        }

        return list;
    };
    published[QString::fromUtf8("demotedPaths")] = pathList(stats.demotedPaths);
    published[QString::fromUtf8("culledPaths")] = pathList(stats.culledPaths);
    published[QString::fromUtf8("fractionedPaths")] = pathList(stats.fractionedPaths);
    setProperty("natronSceneBudget", published);
} // publishBudget

SceneViewport::StaleWorkEnum
SceneViewport::staleWork() const
{
    const Implementation& imp = *_imp;

    if (imp.requestedPayload.isEmpty() && imp.requestedError.isEmpty() && !imp.renderer.hasScene()) {
        return eStaleWorkNone;
    }
    if (imp.renderer.hasOutstandingStageLoads() || (imp.loadRoundsServiced < imp.loadRoundsTaken.load())) {
        return eStaleWorkLoading;
    }
    const bool drawable = imp.renderer.hasScene() && imp.error.isEmpty() && imp.renderer.getRendererError().empty();
    // While the camera is still to rest the budget held is the one meant for the frames drawn.
    if (drawable && !imp.cameraIdleTimer->isActive() && imp.renderer.isBudgetOutstanding()) {
        const NodePtr node = imp.budgetNodeProvider ? imp.budgetNodeProvider() : NodePtr();
        if (node && (viewerKnobNumber(node, kViewerParamPolygonBudget, 0.) != 0.)) {
            return eStaleWorkBudget;
        }
    }
    if (isDrawPolicyPending()) {
        return eStaleWorkDrawStates;
    }
    // An engine owed while another thread builds or destroys its own updates the scene as well.
    if ((imp.syncedSerial < imp.requestedSerial) || imp.stageAwaitsTakeIn() || imp.composesScene() || imp.renderer.isEngineDeferred()) {
        return eStaleWorkScene;
    }
    // A frame for the camera alone is left out, as is another delegate's refinement: neither
    // stands for work on what the view shows.
    const bool storm = (imp.renderer.getActiveRendererId() == kRenderDelegateStormId);
    if (drawable && (imp.renderer.needsBackgroundFrame() || (imp.drawJobsQueued > 0) || (storm && (!imp.renderer.isFillComplete() || imp.renderer.isUploadingBudgetBoxes())))) {
        return eStaleWorkRendering;
    }

    return eStaleWorkNone;
}

QString
SceneViewport::staleWorkText(StaleWorkEnum work) const
{
    const QChar ellipsis(0x2026);

    switch (work) {
    case eStaleWorkLoading:
        return tr("Loading payloads%1").arg(ellipsis);
    case eStaleWorkBudget:
        return tr("Applying budget%1").arg(ellipsis);
    case eStaleWorkDrawStates:
        return tr("Applying draw states%1").arg(ellipsis);
    case eStaleWorkScene:
        return tr("Updating scene%1").arg(ellipsis);
    case eStaleWorkRendering:
        return tr("Rendering%1").arg(ellipsis);
    case eStaleWorkNone:
        break;
    }

    return QString();
}

namespace {

constexpr int kHudInsetX = 8;
constexpr int kHudInsetY = 6;

// The block the HUD text takes, in view coordinates; null with no lines.
QRect
sceneHudRect(const QFontMetrics& metrics, const QStringList& lines, int viewWidth)
{
    if (lines.isEmpty()) {
        return QRect();
    }
    int widest = 0;
    for (const QString& line : lines) {
        widest = std::max(widest, metrics.horizontalAdvance(line));
    }
    return QRect(kHudInsetX, kHudInsetY, std::min(widest, std::max(0, viewWidth - 2 * kHudInsetX)), int(lines.size()) * metrics.height());
}

} // namespace

void
SceneViewport::placeStaleCue()
{
    Implementation& imp = *_imp;
    const QRect hudRect = sceneHudRect(fontMetrics(), imp.hudLines, width());
    if (property("natronSceneHudRect").toRect() != hudRect) {
        setProperty("natronSceneHudRect", hudRect);
    }
    const StaleCueStyleEnum style = imp.staleCueStyle;
    const bool shown = !isHidden() && isVisible() && (style != eStaleCueStyleOff);
    const QString text = imp.staleCueVisible ? staleWorkText(imp.staleCueWork) : QString();

    if (property("natronSceneStaleCueText").toString() != text) {
        setProperty("natronSceneStaleCueText", text);
    }
    SceneStaleCue cue;
    cue.style = style;
    cue.visible = imp.staleCueVisible;
    cue.text = text;
    const QRect area = rect();
    if (shown) {
        // Sized for the longest line, so that the cue keeps its place from one line to the next.
        const QFontMetrics metrics = fontMetrics();
        int textWidth = 0;
        for (int work = eStaleWorkLoading; work <= eStaleWorkRendering; ++work) {
            textWidth = std::max(textWidth, metrics.horizontalAdvance(staleWorkText(StaleWorkEnum(work))));
        }
        const int radius = int(std::ceil(StaleCueLook::kDotRadius));
        const int inset = int(StaleCueLook::kDotInset);
        const int height = std::max(metrics.height() + SceneStaleCue::kShadowOffset, 2 * radius) + 2 * SceneStaleCue::kCornerPad;
        const int width = textWidth + SceneStaleCue::kShadowOffset + SceneStaleCue::kTextGap + 2 * radius + 2 * SceneStaleCue::kCornerPad;
        const int right = area.right() + 1 - inset + SceneStaleCue::kCornerPad;
        const int centreY = area.top() + inset + radius;
        const int pad = SceneStaleCue::kCornerPad;
        QRect corner(right - width, centreY - height / 2, width, height);
        bool fits = true;
        if (!hudRect.isNull()) {
            if (corner.adjusted(pad, pad, -pad, -pad).intersects(hudRect)) {
                corner.moveTop(hudRect.bottom() + 1 - pad);
                // Below the HUD or nowhere: a cue clipped to a sliver, or over the text, says nothing.
                fits = area.contains(corner.adjusted(pad, pad, -pad, -pad));
            }
        }
        if (fits) {
            cue.corner = corner.intersected(area);
        }
        if (style == eStaleCueStyleSubtleOutline) {
            const int line = std::max(1, int(std::ceil(StaleCueLook::kOutlineWidth)));
            cue.edges = {
                QRect(area.left(), area.top(), area.width(), line),
                QRect(area.left(), area.bottom() + 1 - line, area.width(), line),
                QRect(area.left(), area.top() + line, line, std::max(0, area.height() - 2 * line)),
                QRect(area.right() + 1 - line, area.top() + line, line, std::max(0, area.height() - 2 * line)),
            };
        }
    }
    // For scripts: where the corner part is drawn in the view, null when it is not.
    if (property("natronSceneStaleCueRect").toRect() != cue.corner) {
        setProperty("natronSceneStaleCueRect", cue.corner);
    }
    if (!(cue == imp.staleCue)) {
        imp.staleCue = cue;
        updateOverlay();
    }
} // placeStaleCue

void
SceneViewport::setSelectionActions(const SelectionActions& actions)
{
    _imp->selectionActions = actions;
}

void
SceneViewport::setArmedPick(const QString& label)
{
    _imp->armedPick = label;
    setProperty("natronSceneArmedPick", label);
    update();
}

void
SceneViewport::setCameraNodeProvider(const std::function<NodePtr(const std::string&)>& provider)
{
    _imp->cameraNodeProvider = provider;
}

void
SceneViewport::setUndoHistory(UndoHistory* history)
{
    _imp->undoHistory = history;
}

void
SceneViewport::setViewMode(SceneViewportRenderer::ViewModeEnum mode)
{
    _imp->renderer.setViewMode(mode);
    endLockOutsideLookThrough();
    publishState();
    update();
}

void
SceneViewport::setClipPlanes(const SceneViewportRenderer::ClipPlanes& planes)
{
    _imp->renderer.setClipPlanes(planes);
    publishState();
    update();
}

void
SceneViewport::setLockView(bool locked)
{
    if (_imp->cameraLock.active) {
        endCameraLock();
    }
    _imp->lockView = locked;
    _imp->lockMessage.clear();
    publishState();
    update();
}

bool
SceneViewport::isLockView() const
{
    return _imp->lockView;
}

void
SceneViewport::lockViewToCamera()
{
    const std::string current = _imp->renderer.getLookThroughCamera();

    if (!current.empty()) {
        setLockView(true);

        return;
    }
    const std::vector<std::string> paths = _imp->renderer.getStageCameraPaths();
    if (paths.empty()) {
        _imp->lockView = false;
        _imp->lockMessage = tr("The scene has no camera to lock the view to");
        publishState();
        update();

        return;
    }
    if (paths.size() == 1) {
        lockViewToCamera(QString::fromStdString(paths.front()));

        return;
    }
    // Later: a key press or the context menu that asked may still be under way.
    QMetaObject::invokeMethod(this, [this, paths]() { showLockCameraMenu(paths); }, Qt::QueuedConnection);
}

void
SceneViewport::lockViewToCamera(const QString& path)
{
    setLookThroughCamera(path);
    setLockView(!path.isEmpty());
}

void
SceneViewport::showLockCameraMenu(const std::vector<std::string>& paths)
{
    clearGesture();
    Menu menu(this);
    menu.setObjectName(QString::fromUtf8("SceneLockCameraMenu"));
    for (const std::string& path : paths) {
        const QString qpath = QString::fromStdString(path);
        QAction* action = menu.addAction(qpath);
        QObject::connect(action, &QAction::triggered, this, [this, qpath]() {
            lockViewToCamera(qpath);
        });
    }
    QPoint pos = mapFromGlobal(QCursor::pos());
    if (!rect().contains(pos)) {
        pos = rect().center();
    }
    menu.exec(mapToGlobal(pos));
    clearGesture();
}

bool
SceneViewport::navigatesLockedCamera() const
{
    return _imp->lockView && !_imp->renderer.getLookThroughCamera().empty();
}

void
SceneViewport::endLockOutsideLookThrough()
{
    if (!_imp->renderer.getLookThroughCamera().empty()) {
        return;
    }
    if (_imp->cameraLock.active) {
        endCameraLock();
    }
    if (_imp->lockView) {
        _imp->lockView = false;
        _imp->lockMessage.clear();
        publishState();
    }
}

bool
SceneViewport::beginCameraLock()
{
    Implementation::CameraLock& lock = _imp->cameraLock;

    lock = Implementation::CameraLock();
    const std::string path = _imp->renderer.getLookThroughCamera();
    NodePtr node = _imp->cameraNodeProvider ? _imp->cameraNodeProvider(path) : NodePtr();
    KnobDoublePtr translate, rotate, scale, uniformScale;
    KnobChoicePtr rotateOrder;
    if (node) {
        translate = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamTranslate));
        rotate = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamRotate));
        scale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamScale));
        uniformScale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamUniformScale));
        rotateOrder = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kSceneParamRotateOrder));
    }
    const qreal dpr = devicePixelRatio();
    SceneViewportRenderer::CameraPose pose;
    bool poseBusy = false;
    const bool havePose = _imp->renderer.getViewPose(int(width() * dpr), int(height() * dpr), &pose, &poseBusy);
    // Not refused: the next move of the drag or the wheel tries again.
    if (poseBusy) {
        return false;
    }
    const double frame = _imp->frame;
    GfVec3d s(1.);
    if (scale && uniformScale) {
        const double uniform = uniformScale->getValueAtTime(frame, 0);
        s = GfVec3d(scale->getValueAtTime(frame, 0) * uniform, scale->getValueAtTime(frame, 1) * uniform, scale->getValueAtTime(frame, 2) * uniform);
    }
    const bool scaled = (std::abs(s[0]) > 1e-12) && (std::abs(s[1]) > 1e-12) && (std::abs(s[2]) > 1e-12);
    if (!translate || !rotate || !rotateOrder || !havePose || !scaled) {
        // The view stays locked to the camera and does not move for a camera read from a
        // file.
        lock.refused = true;
        _imp->lockMessage = tr("%1 has no Camera node to move: the view is locked to it").arg(QString::fromStdString(path));
        publishState();
        update();

        return false;
    }
    lock.active = true;
    lock.node = node;
    lock.translate = translate;
    lock.rotate = rotate;
    lock.frame = frame;
    for (int i = 0; i < 6; ++i) {
        const KnobDoublePtr& knob = (i < 3) ? translate : rotate;
        const int dimension = i % 3;
        lock.oldValues[i] = knob->getValueAtTime(frame, dimension);
        lock.newValues[i] = lock.oldValues[i];
        lock.animated[i] = knob->isAnimated(dimension);
        lock.hadKey[i] = lock.animated[i] && (knob->getKeyFrameIndex(ViewSpec::current(), dimension, frame) >= 0);
    }
    lock.scale = s;
    lock.rotateOrder = (SceneRotateOrderEnum)rotateOrder->getValue();
    const GfMatrix4d local = SceneNodeAuthoring::composeTransformMatrix(GfVec3d(lock.oldValues[0], lock.oldValues[1], lock.oldValues[2]),
                                                                        GfVec3d(lock.oldValues[3], lock.oldValues[4], lock.oldValues[5]),
                                                                        s, GfVec3d(0.), lock.rotateOrder);
    lock.world = loadMatrix(pose.cameraToWorld);
    lock.parentInverse = loadMatrix(pose.parentToWorld).GetInverse();
    // world = inner * local * parentToWorld: what the ops after the node's add.
    const GfMatrix4d inner = lock.world * lock.parentInverse * local.GetInverse();
    lock.innerInverse = inner.GetInverse();
    lock.pivotDepth = pose.pivotDepth;
    lock.viewHeight = pose.viewHeight;
    lock.orthographic = pose.orthographic;
    _imp->lockMessage.clear();
    publishState();

    return true;
} // SceneViewport::beginCameraLock

void
SceneViewport::moveLockedCamera(int navigation,
                                const QPoint& delta,
                                double dollyFactor)
{
    Implementation::CameraLock& lock = _imp->cameraLock;
    KnobDoublePtr translate = lock.translate.lock();
    KnobDoublePtr rotate = lock.rotate.lock();
    NodePtr node = lock.node.lock();

    if (!lock.active || !translate || !rotate || !node) {
        return;
    }
    const GfMatrix4d& world = lock.world;
    const GfVec3d right = world.TransformDir(GfVec3d(1., 0., 0.)).GetNormalized();
    const GfVec3d up = world.TransformDir(GfVec3d(0., 1., 0.)).GetNormalized();
    const GfVec3d back = world.TransformDir(GfVec3d(0., 0., 1.)).GetNormalized();
    const GfVec3d eye = world.ExtractTranslation();
    const double depth = lock.pivotDepth;
    GfMatrix4d move(1.);

    // The free camera's gestures, turned into a move of the camera in the world.
    switch (navigation) {
    case Implementation::eDragRoleTumble: {
        const GfVec3d worldUp = _imp->renderer.isUpAxisZ() ? GfVec3d(0., 0., 1.) : GfVec3d(0., 1., 0.);
        const double azimuth = -delta.x() * 0.4;
        // The eye's elevation above the pivot stays within the free camera's.
        const double elevation = radiansToDegrees(std::asin(std::max(-1., std::min(1., GfDot(back, worldUp)))));
        const double target = std::max(kMinElevation, std::min(kMaxElevation, elevation + delta.y() * 0.4));
        const GfVec3d centre = eye - back * depth;
        GfMatrix4d turn;
        turn.SetRotate(GfRotation(worldUp, azimuth));
        const GfVec3d turnedRight = turn.TransformDir(right).GetNormalized();
        GfMatrix4d tilt;
        tilt.SetRotate(GfRotation(turnedRight, -(target - elevation)));
        move = GfMatrix4d().SetTranslate(-centre) * turn * tilt * GfMatrix4d().SetTranslate(centre);
        break;
    }
    case Implementation::eDragRolePan: {
        const double unitsPerPixel = (lock.orthographic ? lock.viewHeight : lock.viewHeight * depth) / std::max(height(), 1);
        move.SetTranslate(-right * (delta.x() * unitsPerPixel) + up * (delta.y() * unitsPerPixel));
        break;
    }
    case Implementation::eDragRoleDolly:
        if (dollyFactor > 0.) {
            // An orthographic camera only moves: its aperture, not its distance, sets its zoom.
            move.SetTranslate(back * (depth * (dollyFactor - 1.)));
            lock.pivotDepth = std::max(depth * dollyFactor, 1e-9);
        }
        break;
    default:
        return;
    }
    lock.world = world * move;

    const GfMatrix4d local = lock.innerInverse * lock.world * lock.parentInverse;
    GfMatrix4d rotation(1.);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            rotation[i][j] = local[i][j] / lock.scale[i];
        }
    }
    const GfVec3d t = local.ExtractTranslation();
    const GfVec3d r = SceneNodeAuthoring::decomposeRotationMatrix(rotation, lock.rotateOrder, GfVec3d(lock.newValues[3], lock.newValues[4], lock.newValues[5]));
    for (int i = 0; i < 6; ++i) {
        lock.newValues[i] = (i < 3) ? t[i] : r[i - 3];
    }
    double cameraToWorld[16];
    std::copy(lock.world.data(), lock.world.data() + 16, cameraToWorld);
    _imp->renderer.setLookThroughTransform(cameraToWorld);
} // SceneViewport::moveLockedCamera

void
SceneViewport::endCameraLock()
{
    Implementation::CameraLock lock = _imp->cameraLock;

    _imp->cameraLock = Implementation::CameraLock();
    _imp->wheelMoveTimer->stop();
    NodePtr node = lock.node.lock();
    if (!lock.active) {
        return;
    }
    if (!node) {
        if (!_imp->lockedMoveAwaitsSync) {
            _imp->renderer.clearLookThroughTransform();
        }

        return;
    }
    std::vector<LockedCameraMoveCommand::Dimension> dimensions;
    for (int i = 0; i < 6; ++i) {
        if (lock.newValues[i] == lock.oldValues[i]) {
            continue;
        }
        LockedCameraMoveCommand::Dimension d;
        d.knob = (i < 3) ? lock.translate : lock.rotate;
        d.dimension = i % 3;
        d.oldValue = lock.oldValues[i];
        d.newValue = lock.newValues[i];
        d.animated = lock.animated[i];
        d.hadKey = lock.hadKey[i];
        dimensions.push_back(d);
    }
    if (dimensions.empty()) {
        // Unless an earlier move still waits for its scene, the prim is where the view shows it.
        if (!_imp->lockedMoveAwaitsSync) {
            _imp->renderer.clearLookThroughTransform();
        }

        return;
    }
    // Before the write, which may request the scene that has it before returning.
    _imp->lockedMoveSerial = _imp->requestedSerial;
    _imp->lockedMoveAwaitsSync = true;
    EffectInstancePtr effect = node->getEffectInstance();
    if (effect) {
        effect->beginChanges();
    }
    for (const LockedCameraMoveCommand::Dimension& d : dimensions) {
        if (KnobDoublePtr knob = d.knob.lock()) {
            setCameraKnobValue(knob, d.dimension, lock.frame, d.animated, d.newValue);
        }
    }
    if (effect) {
        effect->endChanges();
    }
    LockedCameraMoveCommand* command = new LockedCameraMoveCommand(node, lock.frame, dimensions, tr("Move %1").arg(QString::fromUtf8(node->getLabel().c_str())));
    if (_imp->undoHistory) {
        _imp->undoHistory->push(command, UndoScope(UndoScope::holderForNode(node)));
    } else {
        // The edits are made: without a history there is nothing to record them in.
        delete command;
    }
} // SceneViewport::endCameraLock

NodePtr
SceneViewport::createCameraFromView()
{
    NodePtr viewed = _imp->viewedNodeProvider ? _imp->viewedNodeProvider() : NodePtr();
    AppInstancePtr app = viewed ? viewed->getApp() : AppInstancePtr();
    const qreal dpr = devicePixelRatio();
    SceneViewportRenderer::CameraPose pose;
    bool poseBusy = false;

    if (!app || !_imp->renderer.getViewPose(int(width() * dpr), int(height() * dpr), &pose, &poseBusy)) {
        _imp->cameraFromViewOwed = poseBusy;

        return NodePtr();
    }
    const GfMatrix4d cameraToWorld = loadMatrix(pose.cameraToWorld);
    // A stage camera may be scaled: the new one keeps its orientation alone.
    GfMatrix4d rotation(1.);
    for (int i = 0; i < 3; ++i) {
        const GfVec3d axis = GfVec3d(cameraToWorld[i][0], cameraToWorld[i][1], cameraToWorld[i][2]).GetNormalized();
        for (int j = 0; j < 3; ++j) {
            rotation[i][j] = axis[j];
        }
    }
    GfVec3d eye = cameraToWorld.ExtractTranslation();
    double nearClip = pose.nearClip;
    double farClip = pose.farClip;
    if (pose.orthographic && _imp->renderer.getLookThroughCamera().empty()) {
        // Backed off as the orthographic view is, so that it sees what lies behind its eye too.
        const double backOff = pose.pivotDepth * 500.;
        eye += GfVec3d(rotation[2][0], rotation[2][1], rotation[2][2]) * backOff;
        nearClip = _imp->renderer.getClipPlanes().automatic ? backOff * 1e-3 : backOff + nearClip;
        farClip += backOff;
    }
    const GfVec3d rotate = SceneNodeAuthoring::decomposeRotationMatrix(rotation, eSceneRotateOrderXYZ, GfVec3d(0.));

    CreateNodeArgs args(PLUGINID_NATRON_USDCAMERA, viewed->getGroup());
    double x = 0., y = 0.;
    viewed->getPosition(&x, &y);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x + 150., 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y, 1);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.addParamDefaultValueN<double>(kSceneParamTranslate, std::vector<double> { eye[0], eye[1], eye[2] });
    args.addParamDefaultValueN<double>(kSceneParamRotate, std::vector<double> { rotate[0], rotate[1], rotate[2] });
    args.addParamDefaultValue<int>(kSceneParamRotateOrder, (int)eSceneRotateOrderXYZ);
    // The knobs are in millimetres; a film back 24 mm high, with the lens that gives the view's
    // field of view, or for an orthographic camera an aperture of the view's height: USD reads
    // apertures in tenths of a scene unit, which the camera node makes 100 x metersPerUnit mm.
    const double verticalAperture = pose.orthographic ? pose.viewHeight * 1000. * app->getProject()->getProjectMetersPerUnit() : 24.;
    args.addParamDefaultValue<int>(kUSDCameraParamProjection, pose.orthographic ? 1 : 0);
    args.addParamDefaultValue<double>(kUSDCameraParamVerticalAperture, verticalAperture);
    args.addParamDefaultValue<double>(kUSDCameraParamHorizontalAperture, verticalAperture * pose.aspect);
    if (!pose.orthographic) {
        args.addParamDefaultValue<double>(kUSDCameraParamFocalLength, verticalAperture / std::max(pose.viewHeight, 1e-9));
    }
    args.addParamDefaultValue<double>(kUSDCameraParamNear, nearClip);
    args.addParamDefaultValue<double>(kUSDCameraParamFar, farClip);

    return app->createNode(args);
} // SceneViewport::createCameraFromView

void
SceneViewport::refreshComponentHandles()
{
    if (_imp->renderer.isComponentTransformDrag()) {
        return;
    }
    NodePtr node;
    KnobStringPtr knob;
    GeoEditData data;
    GeoDetailConstPtr detail;
    GeoEditTargets targets;
    const bool found = _imp->findComponentEdit(&node, &knob, &data, &detail, &targets);
    _imp->watchOptions(_imp->viewedGeoEdit(), this);
    const GeoEdit* effect = found ? dynamic_cast<const GeoEdit*>(node->getEffectInstance().get()) : nullptr;
    const std::vector<GeoEditIsland> none;
    const std::vector<GeoEditIsland>& islands = effect ? _imp->findIslands(detail, effect->getOptions()) : none;
    if (islands.empty()) {
        _imp->renderer.clearComponentHandles();

        return;
    }
    const GeoEditFrame& frame = islands.front().frame;
    double axes[9];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            axes[i * 3 + j] = frame.axes[i][j];
        }
    }
    _imp->renderer.setComponentHandles(frame.origin.data(), axes, true);
}

bool
SceneViewport::resolveGeoHandle(NodePtr* node,
                                GeoNodeHandle* handle,
                                bool* creates,
                                QString* problem) const
{
    const int tool = _imp->renderer.getTransformTool();
    *creates = false;
    if (!_imp->geometryContext || (tool == SceneTransform::eToolSelect)) {
        return false;
    }
    const double time = _imp->frame;
    const auto handleOf = [time](const NodePtr& candidate, GeoNodeHandle* found) {
        const NativeEffectBase* native = candidate ? dynamic_cast<const NativeEffectBase*>(candidate->getEffectInstance().get()) : nullptr;
        std::vector<GeoNodeHandle> handles;
        if (!native || !native->getGeoNodeHandles(time, &handles) || handles.empty()) {
            return false;
        }
        *found = handles.front();

        return true;
    };
    if (tool == SceneTransform::eToolNodeHandle) {
        *node = getHandleNode();

        return handleOf(*node, handle);
    }
    NodePtr viewed = _imp->viewedNodeProvider ? _imp->viewedNodeProvider() : NodePtr();
    if (!viewed) {
        return false;
    }
    const GeoDetailConstPtr detail = shownDetail();
    const GeoComponentSelection selection = (_imp->geoPickMode == eGeoComponentObjects) ? GeoComponentSelection() : _imp->componentSelection;
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    const Settings::Viewer3DTransformTargetEnum policy = settings ? settings->getViewer3DTransformTarget() : Settings::eViewer3DTransformTargetOwner;

    switch (policy) {
    case Settings::eViewer3DTransformTargetOwner:
        *node = findGeoHandleOwner(viewed, detail.get(), selection);
        if (!*node) {
            *problem = tr("Nothing to move: no GeoTransform upstream transforms this selection");

            return false;
        }

        return handleOf(*node, handle);
    case Settings::eViewer3DTransformTargetOpenEdit:
        *node = getHandleNode();
        if (!handleOf(*node, handle)) {
            *problem = tr("Nothing to move: open the panel of a geometry node with handles");

            return false;
        }

        return true;
    case Settings::eViewer3DTransformTargetAlwaysEdit:
        break;
    }
    // The GeoTransform whose panel is open (as the drag that made one leaves it), else the viewed
    // one, is edited when it is enabled and its group is exactly the selection; otherwise a new
    // one is made on release, its pivot at the centre of what it moves.
    for (const NodePtr& candidate : { getHandleNode(), viewed }) {
        if (!candidate || (candidate->getPluginID() != PLUGINID_NATRON_GEOTRANSFORM) || candidate->isNodeDisabled()) {
            continue;
        }
        KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(candidate->getKnobByName(kGeoTransformParamGroup));
        const bool emptyGroup = !group || QString::fromStdString(group->getValue()).trimmed().isEmpty();
        if ((emptyGroup ? selection.empty() : geoTransformGroupMatches(candidate, detail.get(), selection)) && handleOf(candidate, handle)) {
            *node = candidate;

            return true;
        }
    }
    std::array<double, 3> centre = { 0., 0., 0. };
    if (detail) {
        GeoComponentSelection whole = selection;
        std::string error;
        if (whole.empty()) {
            SceneViewport::componentSelectionFromPattern(*detail, eGeoComponentPoints, std::string(), &whole, &error);
        }
        if (!GeoEdit::centre(*detail, GeoEdit::targets(*detail, whole), &centre)) {
            centre = { 0., 0., 0. };
        }
    }
    *handle = GeoNodeHandle();
    handle->origin = centre;
    for (int i = 0; i < 3; ++i) {
        GeoNodeHandle::Vec3 axis = { 0., 0., 0. };
        axis[std::size_t(i)] = 1.;
        handle->axes[std::size_t(i)] = axis;
        handle->rotateAxes[std::size_t(i)] = axis;
        handle->scaleAxes[std::size_t(i)] = axis;
        handle->bindings[std::size_t(i)].push_back(GeoNodeHandle::Binding());
        handle->bindings[std::size_t(3 + i)].push_back(GeoNodeHandle::Binding());
        handle->bindings[std::size_t(6 + i)].push_back(GeoNodeHandle::Binding());
    }
    handle->bindings[GeoNodeHandle::kUniformScalePart].push_back(GeoNodeHandle::Binding());
    *node = viewed;
    *creates = true;

    return true;
} // SceneViewport::resolveGeoHandle

void
SceneViewport::refreshGeoHandles()
{
    if (_imp->renderer.isGeoTransformDrag()) {
        return;
    }
    if (_imp->renderer.hasComponentHandles()) {
        // Picked components of a viewed GeoEdit drag with their own handles, which win.
        _imp->renderer.clearGeoHandles();
        _imp->geoHandleNode.reset();
        _imp->geoHandleProblem.clear();
        syncTransformChoices();

        return;
    }
    // Paints come with every camera move; the search upstream and the centre of the whole
    // geometry are only redone when something they read has changed.
    GeoHandleResolution& cached = _imp->geoHandleResolution;
    const NodePtr viewed = _imp->viewedNodeProvider ? _imp->viewedNodeProvider() : NodePtr();
    const NodePtr open = getHandleNode();
    const GeoDetailConstPtr detail = shownDetail();
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    const int policy = settings ? (int)settings->getViewer3DTransformTarget() : (int)Settings::eViewer3DTransformTargetOwner;
    const int tool = _imp->renderer.getTransformTool();
    const int pivot = _imp->renderer.getTransformPivot();
    const int space = _imp->renderer.getTransformSpace();
    const U64 viewedMarks = viewed ? viewed->getHashMarkCount() : 0;
    const U64 openMarks = open ? open->getHashMarkCount() : 0;
    const bool upToDate = cached.valid && (cached.geometryContext == _imp->geometryContext) && (cached.tool == tool) && (cached.policy == policy)
        && (cached.frame == _imp->frame) && (cached.viewed.lock() == viewed) && (cached.viewedMarks == viewedMarks)
        && (cached.open.lock() == open) && (cached.openMarks == openMarks) && (cached.detail == detail)
        && (cached.pickMode == _imp->geoPickMode) && (cached.selection == _imp->componentSelection) && (cached.pivot == pivot)
        && (cached.space == space) && (!cached.found || cached.node.lock());
    if (!upToDate) {
        NodePtr resolvedNode;
        cached.handle = GeoNodeHandle();
        cached.recentre.clear();
        cached.creates = false;
        cached.problem.clear();
        cached.found = resolveGeoHandle(&resolvedNode, &cached.handle, &cached.creates, &cached.problem);
        const bool picked = (_imp->geoPickMode != eGeoComponentObjects) && !_imp->componentSelection.empty();
        std::array<double, 3> centre;
        if (cached.found && !cached.creates && picked && detail && (pivot == SceneTransform::ePivotSelectionCentre)
            && GeoEdit::centre(*detail, GeoEdit::targets(*detail, _imp->componentSelection), &centre)) {
            GeoNodeHandle recentred;
            if (geoHandleRecentre(cached.handle, centre, &recentred, &cached.recentre)) {
                cached.handle = recentred;
            }
        }
        // Local on picked components is the frame of their normals, as a GeoEdit's Local Frame
        // orients it by default; without picked components it is the transform's own.
        GeoEditFrame componentFrame;
        const bool componentLocal = cached.found && picked && detail && (space == SceneTransform::eSpaceLocal)
            && GeoEdit::localFrame(*detail, _imp->componentSelection, eGeoEditFrameMethodComponent, &componentFrame);
        if (cached.found && !cached.creates) {
            // Geometry has no parent space: Parent is greyed out for it and taken as World.
            cached.handle = componentLocal ? geoHandleInFrame(cached.handle, componentFrame.axes)
                                           : geoHandleInSpace(cached.handle, (space == SceneTransform::eSpaceLocal) ? eGeoHandleSpaceLocal : eGeoHandleSpaceWorld);
        } else if (componentLocal) {
            // The GeoTransform made on release starts unturned, so its boxes stay on the world axes.
            cached.handle.axes = componentFrame.axes;
            cached.handle.rotateAxes = componentFrame.axes;
        }
        cached.node = resolvedNode;
        cached.geometryContext = _imp->geometryContext;
        cached.tool = tool;
        cached.policy = policy;
        cached.frame = _imp->frame;
        cached.viewed = viewed;
        cached.viewedMarks = viewedMarks;
        cached.open = open;
        cached.openMarks = openMarks;
        cached.detail = detail;
        cached.pickMode = _imp->geoPickMode;
        cached.selection = _imp->componentSelection;
        cached.pivot = pivot;
        cached.space = space;
        cached.valid = true;
    }
    const NodePtr node = cached.node.lock();
    const GeoNodeHandle& handle = cached.handle;
    const bool creates = cached.creates;
    const QString problem = cached.problem;
    if (!cached.found) {
        _imp->renderer.clearGeoHandles();
        _imp->geoHandleNode.reset();
        syncTransformChoices();
        if (problem != _imp->geoHandleProblem) {
            _imp->geoHandleProblem = problem;
            if (!problem.isEmpty()) {
                // This runs from paints; the message's own repaint comes after.
                QMetaObject::invokeMethod(this, [this, problem]() { showTransformMessage(problem); }, Qt::QueuedConnection);
            }
        }

        return;
    }
    _imp->geoHandleProblem.clear();
    std::array<bool, 13> readOnly {};
    const bool pivotMode = _imp->renderer.isTransformPivotMode();
    for (int part = 0; part < GeoNodeHandle::kNumParts; ++part) {
        readOnly[std::size_t(part)] = !creates && geoHandlePartReadOnly(handle, part, pivotMode);
    }
    _imp->geoHandleNode = node;
    _imp->geoHandle = handle;
    _imp->geoHandleRecentre = cached.recentre;
    _imp->geoHandleCreates = creates;
    _imp->renderer.setGeoHandles(handle, readOnly);
    syncTransformChoices();
} // SceneViewport::refreshGeoHandles

void
SceneViewport::refreshTransformHandles()
{
    refreshComponentHandles();
    refreshGeoHandles();
    NodePtr node;
    USDEditTransform* effect = _imp->getTransformNode(&node);
    if (node.get() != _imp->shownHandleNode) {
        _imp->shownHandleNode = node.get();
        // A panel opening or closing changes the node; this runs from paints, so the tool and the
        // bars hear of it after.
        const auto onHandleNodeChanged = [this]() {
            leaveNodeHandleToolWithoutNode();
            syncDisplayActions();
        };
        QMetaObject::invokeMethod(this, onHandleNodeChanged, Qt::QueuedConnection);
    }
    std::string primPath, opName;

    if (!effect || !effect->getHandleTarget(&primPath, &opName)) {
        _imp->renderer.clearTransformHandles();

        return;
    }
    const SceneTransformKnobs& knobs = effect->getTransformKnobs();
    KnobDoublePtr translate = knobs.translate.lock();
    KnobDoublePtr rotate = knobs.rotate.lock();
    KnobDoublePtr scale = knobs.scale.lock();
    KnobDoublePtr uniformScale = knobs.uniformScale.lock();
    KnobChoicePtr rotateOrder = knobs.rotateOrder.lock();
    KnobDoublePtr pivot = effect->getPivotKnob();
    if (!translate || !rotate || !scale || !uniformScale || !rotateOrder || !pivot) {
        _imp->renderer.clearTransformHandles();

        return;
    }
    SceneViewportRenderer::TransformHandles handles;
    handles.primPath = primPath;
    handles.opName = opName;
    for (int d = 0; d < 3; ++d) {
        handles.translate[d] = translate->getValueAtTime(_imp->frame, d);
        handles.rotate[d] = rotate->getValueAtTime(_imp->frame, d);
        handles.scale[d] = scale->getValueAtTime(_imp->frame, d);
        handles.pivot[d] = pivot->getValueAtTime(_imp->frame, d);
    }
    handles.uniformScale = uniformScale->getValueAtTime(_imp->frame, 0);
    handles.rotateOrder = rotateOrder->getValue();
    std::vector<std::string> paths, opNames;
    effect->getMatchedPrims(&paths, &opNames);
    for (std::size_t i = 0; i < paths.size(); ++i) {
        SceneViewportRenderer::TransformHandles::Target target;
        target.primPath = paths[i];
        target.opName = opNames[i];
        handles.otherTargets.push_back(target);
    }
    _imp->renderer.setTransformHandles(handles);
} // SceneViewport::refreshTransformHandles

void
SceneViewport::releaseEngine()
{
    // The engine's GL objects belong to its context, and releaseGL() takes the viewer lock, so the
    // worker is not syncing into the stage the engine listens to while it goes.
    // Another delegate's render holds host memory and keeps going; only the Storm engine kept
    // behind it goes.
    const bool storm = RenderDelegates::isStorm(_imp->renderer.getActiveRendererId());
    if (_imp->glInitialized && context() && _imp->usesRenderThread) {
        // A background frame would hold the render thread for the rest of its passes.
        _imp->renderer.cancelBackgroundFrame();
        // The overlays' GL objects are the widget's context's, which the next paint has current:
        // making it current here would wait out a render on the driver.
        _imp->overlayGLReleaseOwed = _imp->overlayGLReleaseOwed || storm;
        _imp->engineReleaseRunning = true;
        Implementation* imp = _imp.get();
        // The render thread waits for the viewer lock, which a sync may hold for seconds.
        _imp->postToRenderThread([this, imp, storm]() {
            runLogged("releasing the engine", [imp, storm]() {
                if (storm) {
                    imp->renderer.releaseEngineGL(false);
                } else {
                    imp->renderer.releaseStormEngine();
                }
            });
            // Dropped by Qt if the widget is gone by then.
            imp->postToView([this]() { onEngineReleased(); });
        });
    } else if (_imp->glInitialized && context()) {
        _imp->engineReleaseOwed = true;
        _imp->engineReleaseOwedStorm = storm;
        serviceOwedEngineWork();
    }
    if (storm) {
        _imp->renderer.releaseRefinement();
    }
    if (_imp->requestedLiveTextures) {
        // Free GPU Memory emptied the store too, and only the worker's sync renders textures.
        requestSync(_imp->requestedPayload, _imp->requestedError);
        _imp->paintHeldUntilSerial = _imp->requestedSerial;
    } else {
        publishState();
    }
    // A hidden view makes its engine when it is next shown.
    update();
}

void
SceneViewport::releaseDeviceUpload()
{
    if (_imp->glInitialized && context()) {
        makeCurrent();
        _imp->renderer.releaseDeviceUpload();
        doneCurrent();
    }
}

void
SceneViewport::update()
{
    _imp->composeOwed = true;
    postCompose();
}

void
SceneViewport::updateOverlay()
{
    _imp->overlayOwed = true;
    postCompose();
}

void
SceneViewport::postCompose()
{
    if (_imp->composePosted) {
        return;
    }
    _imp->composePosted = true;
    QMetaObject::invokeMethod(this, [this]() {
        _imp->composePosted = false;
        if (_imp->composeOwed || _imp->overlayOwed) {
            compose(false);
        } }, Qt::QueuedConnection);
}

QOpenGLContext*
SceneViewport::context() const
{
    return _imp->viewContext.get();
}

bool
SceneViewport::makeCurrent()
{
    if (!_imp->viewContext || !_imp->viewContext->makeCurrent(_imp->viewSurface.get())) {
        return false;
    }
    if (_imp->composeFbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, _imp->composeFbo);
    }

    return true;
}

void
SceneViewport::doneCurrent()
{
    if (_imp->viewContext) {
        _imp->viewContext->doneCurrent();
    }
}

GLuint
SceneViewport::defaultFramebufferObject() const
{
    return _imp->composeFbo;
}

void
SceneViewport::ensureView()
{
    Implementation* imp = _imp.get();
    if (imp->viewContext || imp->viewFailed) {
        return;
    }
    const QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    std::unique_ptr<QOffscreenSurface> surface(new QOffscreenSurface(screen()));
    surface->setFormat(format);
    surface->create();
    std::unique_ptr<QOpenGLContext> viewContext(new QOpenGLContext());
    viewContext->setFormat(format);
    viewContext->setScreen(screen());
    if (QOpenGLContext* global = QOpenGLContext::globalShareContext()) {
        viewContext->setShareContext(global);
    }
    if (!surface->isValid() || !viewContext->create() || !viewContext->makeCurrent(surface.get())) {
        imp->viewFailed = true;
        qWarning() << "SceneViewport: no GL context could be made for the scene view";

        return;
    }
    imp->viewSurface = std::move(surface);
    imp->viewContext = std::move(viewContext);
    ScenePresentWindow* window = new ScenePresentWindow(imp->viewContext.get());
    imp->presentWindow = window;
    QWidget* container = QWidget::createWindowContainer(window, this);
    container->setObjectName(QString::fromUtf8("natronScenePresent"));
    container->setFocusPolicy(Qt::NoFocus);
    // The view takes the input: the window is transparent to it, and the container passes it on.
    container->setAttribute(Qt::WA_TransparentForMouseEvents);
    // A native sibling over the view (the group list, the pattern field) or a scroll area above it
    // (a floating pane) makes the container native, and then its own window gets the pointer:
    // without tracking, Qt drops the hover moves there instead of passing them up to the view.
    container->setMouseTracking(true);
    // Drops are for the widgets around the view; the container would hand them to the window,
    // which takes none.
    container->setAcceptDrops(false);
    window->setInputSink([this](QEvent* e) { forwardPresentInput(e); });
    imp->presentContainer = container;
    layout()->addWidget(container);
    {
        const qreal dpr = devicePixelRatio();
        window->setFrameSize(int(width() * dpr), int(height() * dpr));
    }
    QObject::connect(window, &ScenePresentWindow::frameSwapped, this, [this](quint64 serial, qint64 swappedAtNs) {
        onFrameSwapped(serial, swappedAtNs);
    });
    QObject::connect(window, &ScenePresentWindow::composeWanted, this, [this]() {
        // A compose refused, or a window exposed anew, waits for no swap.
        _imp->swappedSerial = _imp->composeSerial;
        update();
    });
    container->show();
    // Widgets made over the view before it had its window stay above it.
    for (QWidget* child : findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        if ((child != container) && child->testAttribute(Qt::WA_NativeWindow)) {
            child->raise();
        }
    }
    initializeView();
}

void
SceneViewport::forwardPresentInput(QEvent* e)
{
    // How many reached the window, which a GUI test expects to stay zero.
    setProperty("natronScenePresentWindowInput", property("natronScenePresentWindowInput").toInt() + 1);
    QWidget* container = _imp->presentContainer;
    if (!container) {
        e->ignore();

        return;
    }
    const auto toView = [this, container](const QPointF& p) { return container->mapTo(this, p); };
    const auto toWindow = [this](const QPointF& p) { return mapTo(window(), p); };
    switch (e->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove: {
        const QMouseEvent* m = static_cast<const QMouseEvent*>(e);
        const QPointF at = toView(m->position());
        QMouseEvent forwarded(m->type(), at, toWindow(at), m->globalPosition(), m->button(), m->buttons(), m->modifiers(), m->pointingDevice());
        forwarded.setTimestamp(m->timestamp());
        // Sent rather than posted by the window system, the press would not move the focus.
        if ((e->type() == QEvent::MouseButtonPress) && (focusPolicy() & Qt::ClickFocus) && !hasFocus()) {
            setFocus(Qt::MouseFocusReason);
        }
        QCoreApplication::sendEvent(this, &forwarded);
        e->setAccepted(forwarded.isAccepted());
        break;
    }
    case QEvent::Wheel: {
        const QWheelEvent* w = static_cast<const QWheelEvent*>(e);
        const QPointF at = toView(w->position());
        QWheelEvent forwarded(at, w->globalPosition(), w->pixelDelta(), w->angleDelta(), w->buttons(), w->modifiers(), w->phase(), w->inverted(), Qt::MouseEventNotSynthesized, w->pointingDevice());
        forwarded.setTimestamp(w->timestamp());
        QCoreApplication::sendEvent(this, &forwarded);
        e->setAccepted(forwarded.isAccepted());
        break;
    }
    case QEvent::TabletPress:
    case QEvent::TabletMove:
    case QEvent::TabletRelease: {
        const QTabletEvent* t = static_cast<const QTabletEvent*>(e);
        QTabletEvent forwarded(t->type(), t->pointingDevice(), toView(t->position()), t->globalPosition(), t->pressure(), float(t->xTilt()), float(t->yTilt()), float(t->tangentialPressure()), t->rotation(),
                               float(t->z()), t->modifiers(), t->button(), t->buttons());
        forwarded.setTimestamp(t->timestamp());
        // Left unaccepted, it comes back as a mouse event, as from the window system.
        forwarded.setAccepted(false);
        QCoreApplication::sendEvent(this, &forwarded);
        e->setAccepted(forwarded.isAccepted());
        break;
    }
    case QEvent::Enter: {
        const QEnterEvent* enter = static_cast<const QEnterEvent*>(e);
        const QPointF at = toView(enter->position());
        QEnterEvent forwarded(at, toWindow(at), enter->globalPosition(), enter->pointingDevice());
        QCoreApplication::sendEvent(this, &forwarded);
        break;
    }
    case QEvent::Leave: {
        QEvent forwarded(QEvent::Leave);
        QCoreApplication::sendEvent(this, &forwarded);
        break;
    }
    case QEvent::ContextMenu: {
        const QContextMenuEvent* menu = static_cast<const QContextMenuEvent*>(e);
        QContextMenuEvent forwarded(menu->reason(), toView(QPointF(menu->pos())).toPoint(), menu->globalPos(), menu->modifiers());
        QCoreApplication::sendEvent(this, &forwarded);
        e->setAccepted(forwarded.isAccepted());
        break;
    }
    default:
        e->ignore();
        break;
    }
}

void
SceneViewport::initializeView()
{
    setProperty("natronGlInitCount", property("natronGlInitCount").toInt() + 1);
    setProperty("natronGlSwapInterval", context()->format().swapInterval());
    setProperty("natronScenePresentThreaded", _imp->presentWindow->presentsOnItsThread());
    _imp->glInitialized = true;
    if (_imp->prepareRenderThread(context())) {
        // Until the render thread reports its context, frames wait and composes show the background.
        rebuildRenderContext();
    }
}

void
SceneViewport::releaseView()
{
    Implementation* imp = _imp.get();
    if (!imp->viewContext) {
        return;
    }
    const bool current = makeCurrent();
    if (imp->presentWindow) {
        // Its thread reads the compose target until it stops.
        imp->presentWindow->shutDown();
    }
    if (imp->glInitialized) {
        imp->releaseGLResources(context());
        imp->glInitialized = false;
    }
    if (current || makeCurrent()) {
        imp->releaseComposeTarget();
    }
    doneCurrent();
    imp->viewContext.reset();
    imp->viewSurface.reset();
}

void
SceneViewport::compose(bool forGrab)
{
    Implementation* imp = _imp.get();
    if (!imp->presentWindow || !isVisible()) {
        return;
    }
    if (!forGrab && !imp->presentWindow->isPresentable()) {
        // The exposure that makes it presentable asks again.
        return;
    }
    // A repaint of the overlays alone draws nothing in the view's context, so held paints do not
    // hold it.
    bool full = imp->composeOwed || forGrab;
    if (full && imp->holdsPaints()) {
        imp->composeOwed = true;
        refreshPaintHold();
        if (forGrab || !imp->overlayOwed) {
            return;
        }
        full = false;
    }
    if (!forGrab && (imp->swappedSerial < imp->composeSerial)) {
        if (!imp->swapWait->isActive()) {
            imp->swapWait->start();
        }

        return;
    }
    const qreal dpr = devicePixelRatio();
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    if ((w <= 0) || (h <= 0)) {
        return;
    }
    if (!full) {
        if ((w != imp->composeWidth) || (h != imp->composeHeight)) {
            // The frame the window has is of another size, which only a compose replaces.
            return;
        }
        imp->overlayOwed = false;
        paintOverlayImage();
        if (!imp->overlayUnshown) {
            return;
        }
        if (imp->presentWindow->presentsOnItsThread()) {
            const std::uint64_t serial = imp->presentWindow->presentAgain(imp->composeSerial + 1);
            if (serial) {
                imp->composeSerial = std::max(imp->composeSerial, serial);
                imp->overlayUnshown = false;
                imp->swapWait->start();
            }

            return;
        }
        if (imp->holdsPaints()) {
            // Presenting inline makes the view's context current, which held paints are not to do;
            // the compose after the hold shows the overlays.
            return;
        }
    }
    if (!makeCurrent()) {
        return;
    }
    if (!imp->presentWindow->beginCompose()) {
        // The window's thread is reading the target; it asks for the compose once done.
        if (full) {
            imp->composeOwed = true;
        } else {
            imp->overlayOwed = true;
        }

        return;
    }
    if (full) {
        imp->composeOwed = false;
        imp->overlayOwed = false;
        if ((w != imp->composeWidth) || (h != imp->composeHeight)) {
            imp->makeComposeTarget(w, h);
            // A new target, with nothing of the old image in it.
            imp->presentedScene = false;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, imp->composeFbo);
        glViewport(0, 0, w, h);
        ++imp->composeSerial;
        paintGL();
        paintOverlayImage();
    } else {
        // The same target again, which the window shows with the new overlays over it.
        ++imp->composeSerial;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, imp->composeFbo);
    imp->presentWindow->present(imp->composeTexture, w, h, imp->composeSerial);
    imp->overlayUnshown = false;
    imp->swapWait->start();
}

bool
SceneViewport::paintOverlayImage()
{
    Implementation* imp = _imp.get();
    const qreal dpr = devicePixelRatio();
    const QSize size(int(width() * dpr), int(height() * dpr));
    if (size.isEmpty() || !imp->presentWindow) {
        return false;
    }
    QImage image;
    std::swap(image, imp->overlaySpare);
    // The window may still hold the spare, to upload it; painting into it then would copy it.
    if ((image.size() != size) || !image.isDetached()) {
        image = QImage(size, QImage::Format_ARGB32_Premultiplied);
    }
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setPen(palette().color(foregroundRole()));
        painter.setBackground(palette().brush(backgroundRole()));
        painter.setFont(font());
        painter.setRenderHint(QPainter::TextAntialiasing);
        switch (imp->overlayContent) {
        case Implementation::eOverlayContentNone:
            break;
        case Implementation::eOverlayContentStatus:
            paintComposingStatusText(painter);
            break;
        case Implementation::eOverlayContentFull:
            paintOverlay(painter);
            break;
        }
        imp->staleCue.paint(painter);
    }
    SceneOverlayRect damage { 0, 0, size.width(), size.height() };
    if (imp->overlayShown.size() == size) {
        damage = sceneOverlayDamage(imp->overlayShown.constBits(), imp->overlayShown.bytesPerLine(), image.constBits(), image.bytesPerLine(), size.width(), size.height());
    }
    if (damage.empty()) {
        imp->overlaySpare = std::move(image);

        return false;
    }
    imp->presentWindow->setOverlay(image, damage);
    imp->overlayUnshown = true;
    imp->overlaySpare = std::move(imp->overlayShown);
    imp->overlayShown = std::move(image);
    setProperty("natronSceneOverlayPaints", QVariant::fromValue<qulonglong>(property("natronSceneOverlayPaints").toULongLong() + 1));

    return true;
}

QImage
SceneViewport::readComposed()
{
    Implementation* imp = _imp.get();
    compose(true);
    if (!imp->composeFbo || !makeCurrent()) {
        return QImage();
    }
    QImage image;
    {
        StormGLStateGuard guard;
        image = ScenePresentWindow::readBack(imp->composeTexture, imp->composeWidth, imp->composeHeight, imp->overlayShown);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, imp->composeFbo);
    image.setDevicePixelRatio(devicePixelRatio());

    return image;
}

void
SceneViewport::onFrameSwapped(quint64 serial,
                              qint64 swappedAtNs)
{
    Implementation* imp = _imp.get();
    using Clock = Implementation::StrokeTiming::Clock;
    imp->swappedSerial = std::max<std::uint64_t>(imp->swappedSerial, serial);
    // Frames the window has shown, for GUI tests: a hidden view shows none, one shown again does.
    setProperty("natronSceneSwappedFrames", QVariant::fromValue<qulonglong>(property("natronSceneSwappedFrames").toULongLong() + 1));
    if (imp->swappedSerial >= imp->composeSerial) {
        imp->swapWait->stop();
    }
    const Clock::time_point swappedAt(std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(swappedAtNs)));
    // A compose dropped before its swap showed nothing; the frame swapped shows all it had and more.
    std::size_t done = 0;
    for (const Implementation::ComposedNote& note : imp->composedNotes) {
        if (note.serial > serial) {
            break;
        }
        ++done;
        if (note.serial != serial) {
            continue;
        }
        imp->strokeTiming.noteFrame(note.live, note.timed ? &note.times : nullptr, swappedAt);
        if (note.live.finalSequence && (note.live.finalSequence != imp->shownFinalSequence)) {
            imp->shownFinalSequence = note.live.finalSequence;
            LivePaintFeed::instance().noteFinalShown(note.live.finalSequence);
        }
    }
    imp->composedNotes.erase(imp->composedNotes.begin(), imp->composedNotes.begin() + std::ptrdiff_t(done));
    // A frame started before the swap would hold the driver while the swap waits on the display.
    if (imp->painting && imp->frameStartOwed && !imp->backgroundFrameRunning) {
        const int latch = int(imp->frameLatch.latchMs(refreshPeriodMs(this), kFrameLatchMarginMs));
        if (latch > 0) {
            if (!imp->frameLatchTimer->isActive()) {
                imp->frameLatchTimer->start(latch);
            }
        } else {
            startOwedFrame();
        }
    } else {
        startOwedFrame();
    }
    if (imp->composeOwed || imp->overlayOwed) {
        postCompose();
    }
}

void
SceneViewport::paintEvent(QPaintEvent* /*e*/)
{
    // On screen the present window shows the view; another device is a grab or a render().
    QPaintDevice* target = redirected(nullptr);
    QBackingStore* store = backingStore();
    if (!target || (store && (target == store->paintDevice()))) {
        // A repaint asked for through QWidget, by Qt or a script, asks for a compose.
        update();

        return;
    }
    const QImage image = readComposed();
    QPainter painter(this);
    if (image.isNull()) {
        painter.fillRect(rect(), Qt::black);

        return;
    }
    painter.drawImage(rect(), image);
}

void
SceneViewport::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    if (_imp->presentWindow) {
        const qreal dpr = devicePixelRatio();
        _imp->presentWindow->setFrameSize(int(width() * dpr), int(height() * dpr));
    }
    update();
}

void
SceneViewport::paintGL()
{
    // Every exit counts, as a frame with queued patches may leave early.
    struct StrokeFrameNote {
        SceneViewport::Implementation* imp;
        Implementation::StrokeTiming::Clock::time_point start = Implementation::StrokeTiming::Clock::now();
        ~StrokeFrameNote()
        {
            imp->strokeTiming.notePaint(std::chrono::duration<double, std::milli>(Implementation::StrokeTiming::Clock::now() - start).count());
            // A render-thread frame carries what its render wrote, which a later frame may already
            // have added to; another renderer's frame is drawn in this paint.
            const bool framed = imp->usesRenderThread && (imp->renderer.getActiveRendererId() == kRenderDelegateStormId);
            SceneViewportRenderer::LiveStamp live = imp->strokeTiming.lastStamp;
            Implementation::StrokeTiming::FrameTimes times;
            const Implementation::StrokeTiming::FrameTimes* frameTimes = nullptr;
            if (!framed) {
                live = imp->renderer.getLiveStamp();
            } else if (imp->frontFrame) {
                live = imp->frontFrame->live;
                times = Implementation::StrokeTiming::FrameTimes { imp->frontFrame->postedAt, imp->frontFrame->renderedAt, imp->frontFrame->readyAt };
                frameTimes = &times;
            }
            imp->strokeTiming.lastStamp = live;
            Implementation::ComposedNote note;
            note.live = live;
            note.timed = (frameTimes != nullptr);
            if (frameTimes) {
                note.times = *frameTimes;
            }
            note.serial = imp->composeSerial;
            imp->composedNotes.push_back(note);
        }
    } strokeFrameNote { _imp.get() };
    NodeCreationStageLog::Scope creationStage("sceneViewportPaint");
    _imp->refreshEditedPivot();
    if (_imp->overlayGLReleaseOwed) {
        _imp->overlayGLReleaseOwed = false;
        _imp->renderer.releaseOverlayGL();
    }
    if (_imp->usesRenderThread && ((_imp->renderContextRebuilds > 0) || _imp->engineReleaseRunning)) {
        // A paint outside the hold, as a framebuffer grab: the render thread is making its context or
        // releasing GL objects the overlays and the refinement share, and the next paint after it
        // shows the scene. The compose target keeps the frame it shows meanwhile.
        if (_imp->presentedScene) {
            return;
        }
        noteBlankPaint();
        float background[3];
        _imp->renderer.getBackgroundColor(background);
        glClearColor(background[0], background[1], background[2], 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        _imp->overlayContent = Implementation::eOverlayContentNone;

        return;
    }
    if (_imp->syncedSerial < _imp->paintHeldUntilSerial) {
        // onSynced asks for the repaint.
        return;
    }
    const qreal dpr = devicePixelRatio();
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    Implementation* imp = _imp.get();
    const bool stormOnRenderThread = imp->usesRenderThread && (imp->renderer.getActiveRendererId() == kRenderDelegateStormId);
    // A frame the render thread finished since the last paint, which this one is the first to show.
    std::optional<Implementation::PresentFrame> fresh;
    // Boxes over a cleared view stand for the scene, in place of any frame.
    bool standInShown = false;
    // Nothing of a frame to show: no scene, a renderer that failed, or a stage held out of frames
    // with no frame from before the hold to keep up.
    const bool blank = (w <= 0) || (h <= 0) || !imp->renderer.hasScene() || (imp->renderer.isStageHeld() && !(stormOnRenderThread && imp->frontFrame)) || !imp->renderer.getRendererError().empty();
    if (!stormOnRenderThread) {
        imp->presentPacer.clear();
        imp->frontFrame.reset();
        imp->standInLatched = false;
        imp->renderer.setStandIn(false, imp->standInByModel);
    } else if ((w > 0) && (h > 0)) {
        imp->presentPacer.poll();
        fresh = imp->presentPacer.takeReady();
        if (fresh) {
            imp->noteFrameReady(*fresh);
            imp->frontFrame = fresh;
            if (fresh->tookInLoad) {
                // Its cost is the load's sync, which would clear the view to boxes at every load chunk.
                ++imp->loadFramesSkipped;
                setProperty("natronSceneLoadFramesSkipped", qulonglong(imp->loadFramesSkipped));
            } else {
                imp->noteFullFrame(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fresh->startedAt).count());
                setProperty("natronSceneLastFullFrameMs", imp->lastFullFrameMs);
            }
        }
        const QVariantList view = imp->paintedView(w, h);
        imp->noteView(view);
        imp->updateStandInLatch(view);
        imp->renderer.setStandIn(imp->standInWanted(), imp->standInByModel);
        imp->renderer.setFill(imp->standInMode != Settings::eSceneStandInModeOff, imp->standInBudgetMs);
        standInShown = !blank && !imp->renderer.isStageHeld() && ((imp->standInMode == Settings::eSceneStandInModeAlways) || imp->standInLatched);
        // The paint never renders: a frame for this camera and size starts on the render thread
        // once this compose is swapped, and the poll that finds it finished asks for
        // the paint that shows it. Until then the last frame stays up, whatever camera or size it
        // was made for.
        if (!imp->frameStartOwed) {
            imp->frameStartOwed = true;
            imp->frameStartFallback->start();
        }
        if (imp->standInLatched && imp->viewMoving()) {
            // The camera's moves ask for paints until it stops; this one is for the refill after.
            imp->standInRefillTimer->start(std::max<int>(0, int(imp->standInRefillDelayMs - imp->viewStillClock.elapsed())) + 1);
        }
        if (!imp->frontFrame && !blank && !standInShown) {
            if (!imp->backgroundFrameRunning && !imp->presentPacer.pending()) {
                // No frame to show and none coming: the one this paint owes must render, whatever
                // view the renderer last took a frame for.
                imp->renderer.forgetBackgroundView();
            }
            if (!imp->presentedScene || (imp->composingShowsStatus() && imp->composingClock.isValid() && (imp->composingClock.elapsed() >= kComposingStatusDelayMs))) {
                paintComposingStatus();
            }

            return;
        }
    }
    // The last state published may have seen the frame this paint took still on its way.
    publishFrameHolds();
    const bool stormPaint = (_imp->renderer.getActiveRendererId() == kRenderDelegateStormId);
    const double paintStartMs = epochMs();
    const std::chrono::steady_clock::time_point paintStart = std::chrono::steady_clock::now();
    // The cost is that of the paint that rendered the frame: a frame rendered ahead, in the
    // background, is shown by a later paint, which costs next to nothing.
    const auto publishPaintedStormFrame = [this, stormPaint, paintStartMs, paintStart]() {
        if (stormPaint) {
            publishStormFrame(this, paintStartMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - paintStart).count(), _imp->renderer.getLastFramePasses(), _imp->renderer.wasFillCompleteAtLastFrameStart());
        }
    };
    refreshTransformHandles();
    followPaintNode();
    {
        // The free camera this paint draws with, for scripts: pivot x, y, z, distance, azimuth,
        // elevation and vertical field of view.
        const SceneViewportRenderer::FreeCamera& camera = _imp->renderer.getFreeCamera();
        setProperty("natronSceneFreeCamera", QVariantList { camera.pivot[0], camera.pivot[1], camera.pivot[2], camera.distance, camera.azimuth, camera.elevation, camera.fovY });
        // A tumble turns an orthographic view to perspective.
        setProperty("natronSceneViewMode", QString::fromUtf8(viewModeName(camera.viewMode)));
        // Free navigation stops looking through a camera.
        setProperty("natronSceneLookThrough", QString::fromStdString(_imp->renderer.getLookThroughCamera()));
    }
    _imp->renderer.setRecordDrawnGuides(property("natronSceneRecordGuides").toBool());
    _imp->renderer.setRecordDrawnBoxes(property("natronSceneRecordBoxes").toBool());
    _imp->renderer.setRecordBudget(property("natronSceneRecordBudget").toBool());
    SceneViewportRenderer::RenderStatusEnum status = SceneViewportRenderer::eRenderStatusBusy;
    // Whether this paint shows a Storm frame no paint showed before.
    bool newStormFrame = false;
    if (_imp->usesRenderThread && (_imp->renderer.getActiveRendererId() != kRenderDelegateStormId)) {
        // The delegate's frames are made on the refinement's thread, and drawing one needs no
        // engine: waiting on the render thread for it would hold the event loop for two thread
        // wake-ups on processors the delegate keeps busy, at every frame it refines.
        status = _imp->renderer.renderRefinementIfIdle(defaultFramebufferObject(), w, h);
    } else if (_imp->usesRenderThread) {
        const GLuint fbo = defaultFramebufferObject();
        if (imp->frontFrame && !blank && !standInShown) {
            imp->presentRenderTarget(fbo, w, h);
            status = imp->frontFrame->status;
            newStormFrame = bool(fresh);
        } else {
            if (!standInShown) {
                noteBlankPaint();
            }
            float background[3];
            imp->renderer.getBackgroundColor(background);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glClearColor(background[0], background[1], background[2], 1.f);
            glClearDepth(1.);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            status = SceneViewportRenderer::eRenderStatusDone;
        }
        if (imp->renderer.hasScene() && imp->renderer.getRendererError().empty()) {
            // Drawn here at the camera of this paint, not into the frame, so that they keep up with
            // the pointer however long the frame takes.
            imp->renderer.drawOverlays(fbo, w, h, standInShown);
        }
    } else {
        status = _imp->renderer.renderIfIdle(defaultFramebufferObject(), w, h);
        // A busy paint drew nothing and is left out, or it would hide the cost of the next one.
        if (status != SceneViewportRenderer::eRenderStatusBusy) {
            publishPaintedStormFrame();
            newStormFrame = stormPaint;
        }
    }
    if (status == SceneViewportRenderer::eRenderStatusBusy) {
        // The worker is syncing; it asks for a repaint when it is done. The refinement passing
        // holds the lock too, and asks for one only once it has a frame: this paint's camera or
        // size must still reach it.
        if (!_imp->presentedScene && isComposing()) {
            paintComposingStatus();
        }
        if (_imp->renderer.getActiveRendererId() != kRenderDelegateStormId) {
            QTimer::singleShot(10, this, [this]() { update(); });
        } else {
            _imp->retryIfEngineHeldUp();
        }

        return;
    }
    _imp->presentedScene = _imp->renderer.hasScene() && (!_imp->renderer.isStageHeld() || (stormOnRenderThread && imp->frontFrame && !standInShown));
    // Only a paint showing a frame newer than the last one shows more of a reveal.
    if ((_imp->renderer.isDrawRevealing() || _imp->renderer.isDrawFilling()) && (!stormOnRenderThread || fresh)) {
        _imp->renderer.noteDrawRevealPresented();
        const int yieldMs = _imp->renderer.getRevealYieldMs();
        if (yieldMs > 0) {
            // The camera's own moves ask for the paints meanwhile.
            QTimer::singleShot(yieldMs, this, [this]() { update(); });
        } else {
            update();
        }
    }
    if (_imp->renderer.hasPendingRendererSwitch()) {
        // A sync landed between the last one followed and this paint.
        QTimer::singleShot(0, this, [this]() { followSceneRenderer(); });
    }
    bool converged = (status == SceneViewportRenderer::eRenderStatusDone);
    if (standInShown) {
        // Always shows the boxes for good once they answer the stage; During Interaction's stand
        // in for a frame still to come.
        converged = (imp->standInMode == Settings::eSceneStandInModeAlways) && imp->renderer.isStandInListComplete() && !imp->renderThreadBusy();
    } else if (stormOnRenderThread && imp->frontFrame && !blank) {
        // A frame for an older camera, size or stage is shown until the newer one lands, but is not
        // the frame of the state now.
        converged = converged && (imp->frontFrame->view == imp->paintedView(w, h)) && !imp->renderer.needsBackgroundFrame() && !imp->composesScene()
            && (imp->drawJobsQueued == 0) && !imp->presentPacer.inFlight();
    }
    // A frame of a fill still coming in is not the frame of the scene.
    // The fill is the Storm engine's, which another delegate leaves where it was.
    const bool fillComplete = !stormPaint || _imp->renderer.isFillComplete();
    converged = converged && fillComplete && !_imp->renderer.isUploadingBudgetBoxes();
    const SceneViewportRenderer::CameraExposure exposure = _imp->renderer.getCameraExposure();
    if (!(exposure == _imp->announcedExposure)) {
        _imp->announcedExposure = exposure;
        setProperty("natronSceneCameraExposure", QVariantList { exposure.authored, exposure.stops, exposure.scale });
        // The toolbar label changing inside this paint could relayout the viewer around it.
        QTimer::singleShot(0, this, [this]() { Q_EMIT cameraExposureChanged(); });
    }
    const SceneViewportRenderer::RefineStatus refine = _imp->renderer.getRefineStatus();
    publishRefineState();
    publishTransformState();
    publishDrawStats();
    publishBudget();
    if (_imp->renderer.isUploadingBudgetBoxes()) {
        update();
    }
    // A render-thread frame is shown after its render, once the GPU has finished it, and shows
    // the changes it took in then.
    const unsigned long long absorbed = (stormOnRenderThread && imp->frontFrame) ? imp->frontFrame->absorbed : _imp->renderer.getDrawFilterStats().absorbed;
    if (SceneDrawTiming* timing = _imp->renderer.drawTiming()) {
        if (timing->presented(absorbed, std::chrono::steady_clock::now())) {
            setProperty("natronSceneDrawTimings", timing->records());
        }
    }
    // The deltas the frame on screen took in, unlike the stats, which also change on the way to it.
    setProperty("natronSceneDrawPresented", QVariant::fromValue<qulonglong>(absorbed));
    // Whether this paint showed the stand-in, and how many boxes and markers it drew; and how many
    // paints drew something, which a benchmark counts frames by while no full frame comes.
    setProperty("natronSceneStandIn", standInShown);
    setProperty("natronSceneStandInBoxes", standInShown ? _imp->renderer.getStandInBoxCount() : 0);
    // How much of the geometry Hydra has been given has come in, and whether nothing, textures
    // included, is still to come and this paint's frame is the finished one.
    setProperty("natronSceneFillProgress", _imp->renderer.getFillProgress());
    setProperty("natronSceneFillComplete", converged);
    setProperty("natronScenePaintCount", QVariant::fromValue<qulonglong>(property("natronScenePaintCount").toULongLong() + 1));
    // How many paints showed a Storm frame new to the screen, which a benchmark counts frames by
    // while the camera moves and no frame is the finished one of the view.
    if (newStormFrame) {
        setProperty("natronScenePresentedFrames", QVariant::fromValue<qulonglong>(property("natronScenePresentedFrames").toULongLong() + 1));
    }
    // Whatever published the state last may have seen a frame still on its way to the screen,
    // and the paint that shows it is the last thing to run.
    setProperty("natronSceneSynced", isSceneSynced());
    // The engine is made at the first render in a context.
    setProperty("natronSceneEngineCount", QVariant::fromValue<qulonglong>(_imp->renderer.getEngineCount()));
    // A release posted or owed has let go of the engine, as far as anyone may use it.
    setProperty("natronSceneEngineHeld", _imp->renderer.hasEngine() && !_imp->engineReleasePending());
    setProperty("natronSceneEngineDeferred", _imp->renderer.isEngineDeferred());
    setProperty("natronSceneEngineDeferrals", QVariant::fromValue<qulonglong>(_imp->renderer.getEngineDeferrals()));
    const QString renderError = QString::fromStdString(_imp->renderer.takeRenderError());
    if (!renderError.isEmpty()) {
        _imp->error = renderError;
        publishState();
    }
    const QString rendererError = QString::fromStdString(_imp->renderer.getRendererError());
    setProperty("natronSceneRendererError", rendererError);
    const QString cameraWarning = QString::fromStdString(_imp->renderer.getCameraWarning());
    setProperty("natronSceneCameraWarning", cameraWarning);
    if (_imp->announcedRenderer != _imp->renderer.getActiveRendererId()) {
        // The render row shown or hidden resizes this widget, which inside its paint would resize
        // the present window under the frame being composed.
        QTimer::singleShot(0, this, [this]() { publishActiveRenderer(); });
    }
    // Whether the stage's own lights lit this paint, and the guides it drew: path, kind and a
    // point on each in widget pixels.
    setProperty("natronSceneSceneLit", _imp->renderer.isSceneLit());
    {
        QVariantList guides;
        for (const SceneViewportRenderer::DrawnGuide& guide : _imp->renderer.getDrawnGuides()) {
            guides.push_back(QVariantList { QString::fromStdString(guide.path), QString::fromStdString(guide.kind), guide.x / dpr, guide.y / dpr });
        }
        setProperty("natronSceneGuides", guides);
        QVariantList drawnBoxes;
        for (const SceneViewportRenderer::DrawnBox& box : _imp->renderer.getDrawnBoxes()) {
            drawnBoxes.push_back(QVariantList { QString::fromStdString(box.path), QString::fromStdString(box.kind), box.highlighted,
                                                box.x / dpr, box.y / dpr, box.left / dpr, box.top / dpr, box.right / dpr, box.bottom / dpr });
        }
        setProperty("natronSceneBoxes", drawnBoxes);
    }

    if (_imp->error.isEmpty() && rendererError.isEmpty() && isComposing() && _imp->composingShowsStatus()) {
        paintComposingStatus();
    }
    _imp->overlayContent = Implementation::eOverlayContentFull;
    publishOutOfDate();
    if (converged) {
        // When the last finished frame was drawn, for benchmarks and scripts.
        setProperty("natronSceneLastPaintMs", QVariant::fromValue<qlonglong>(QDateTime::currentMSecsSinceEpoch()));
    } else if ((status == SceneViewportRenderer::eRenderStatusRefining) && !stormOnRenderThread) {
        update();
    }
    // eRenderStatusWaiting: the background render's listener asks for the next paint.
} // paintGL

void
SceneViewport::paintOverlay(QPainter& painter)
{
    const qreal dpr = devicePixelRatio();
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    const QString rendererError = QString::fromStdString(_imp->renderer.getRendererError());
    const QString cameraWarning = QString::fromStdString(_imp->renderer.getCameraWarning());
    const SceneViewportRenderer::RefineStatus refine = _imp->renderer.getRefineStatus();
    {
        // For scripts: the numbers painted, the in-place refreshes of the viewed geometry with the
        // resyncs they caused, and the frame the geometry shown was evaluated at.
        GeoLabelPaint labelPaint;
        labelPaint.keepLabels = property("natronGeoPublishLabels").toBool();
        double viewProjection[16];
        if (_imp->error.isEmpty() && rendererError.isEmpty() && !isComposing() && _imp->renderer.hasScene() && _imp->renderer.getDrawnView(viewProjection, nullptr, nullptr)) {
            _imp->geoDisplay->paintLabels(painter, viewProjection, width(), height(), &labelPaint);
        }
        // Guides shown near the pointer follow it, rebuilt by at most one stage edit a frame.
        if (_imp->geoDisplay->nearPointerEditOwed()) {
            {
                std::lock_guard<std::mutex> lock(_imp->queueMutex);
                _imp->pendingStageEdit = true;
            }
            _imp->queueChanged.notify_one();
        }
        setProperty("natronGeoLabels", labelPaint.painted);
        publishGeoMarkers(labelPaint);
        setProperty("natronGeoRefreshes", QVariant::fromValue<qulonglong>(_imp->geoDisplay->getRefreshCount()));
        setProperty("natronGeoRefreshResyncs", QVariant::fromValue<qulonglong>(_imp->geoDisplay->getRefreshResyncCount()));
        setProperty("natronGeoSdfMeshes", _imp->geoDisplay->getSdfSurfaceCount());
        setProperty("natronGeoSdfPending", _imp->geoDisplay->getSdfPendingCount());
        int geoFrame = 0;
        setProperty("natronGeoFrame", _imp->geoDisplay->getRefreshFrame(&geoFrame) ? QVariant(geoFrame) : QVariant());
        if (property("natronGeoPublishBounds").toBool()) {
            publishGeoBounds();
        }
    }
    QStringList hudLines;
    if (!_imp->error.isEmpty() || !rendererError.isEmpty()) {
        painter.setPen(QColor(230, 90, 80));
        painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, _imp->error.isEmpty() ? rendererError : _imp->error);
    } else if (isComposing() && _imp->composingShowsStatus()) {
        paintComposingStatusText(painter);
    } else if (_imp->renderer.hasScene()) {
        QString mode;
        for (const DrawModeEntry& entry : kDrawModes) {
            if (entry.mode == _imp->renderer.getDrawMode()) {
                mode = shortcutText(entry.label);
            }
        }
        const std::string& camera = _imp->renderer.getLookThroughCamera();
        QString view = tr("Free camera");
        if (!camera.empty()) {
            view = QString::fromStdString(camera);
        } else if (_imp->renderer.getViewMode() != SceneViewportRenderer::eViewModePerspective) {
            for (const ViewModeEntry& entry : kViewModes) {
                if (entry.mode == _imp->renderer.getViewMode()) {
                    view = shortcutText(entry.label);
                }
            }
        }
        if (navigatesLockedCamera()) {
            view += tr(" (locked)");
        }
        QString hud = tr("%1 | %2 | time %3")
                          .arg(mode)
                          .arg(view)
                          .arg(_imp->renderer.getTimeCode(), 0, 'g', 6);
        if (refine.active) {
            // The samples of the frame shown, against the cap.
            const QString drawn = (refine.drawnSamples >= 0) ? QString::number(refine.drawnSamples) : QString::fromUtf8("-");
            if (refine.maxSamples > 0) {
                hud += tr(" | %1 / %2 samples").arg(drawn).arg(refine.maxSamples);
            } else {
                hud += tr(" | %1 samples").arg(drawn);
            }
            if (refine.stopped) {
                hud += tr(" (paused)");
            }
            if (refine.headlightAsked && !refine.headlight) {
                hud += tr(" | no headlight: scene lights");
            }
        }
        if (property("natronSceneHud").toString() != hud) {
            setProperty("natronSceneHud", hud);
        }
        painter.setPen(QColor(200, 200, 200));
        painter.drawText(rect().adjusted(kHudInsetX, kHudInsetY, -kHudInsetX, -kHudInsetY), Qt::AlignLeft | Qt::AlignTop, hud);
        const QString budgetHud = property("natronSceneBudget").toMap().value(QString::fromUtf8("hud")).toString();
        if (property("natronSceneBudgetHud").toString() != budgetHud) {
            setProperty("natronSceneBudgetHud", budgetHud);
        }
        hudLines << hud;
        if (!budgetHud.isEmpty()) {
            painter.setPen(QColor(217, 115, 242));
            painter.drawText(rect().adjusted(kHudInsetX, kHudInsetY + painter.fontMetrics().height(), -kHudInsetX, -kHudInsetY), Qt::AlignLeft | Qt::AlignTop, budgetHud);
            hudLines << budgetHud;
        }
        QString heldHud;
        switch (_imp->renderer.getStageLoadHold()) {
        case SceneViewportRenderer::eLoadHoldBudget:
            heldHud = tr("Load limit reached %1 load again to override (%2 polys loaded)").arg(QChar(0x2014)).arg(_imp->renderer.getLoadedFaces());
            break;
        case SceneViewportRenderer::eLoadHoldMemory:
            heldHud = tr("Loading stopped %1 system memory is low").arg(QChar(0x2014));
            break;
        case SceneViewportRenderer::eLoadHoldNone:
            break;
        }
        if (property("natronSceneLoadsHeldHud").toString() != heldHud) {
            setProperty("natronSceneLoadsHeldHud", heldHud);
        }
        if (!heldHud.isEmpty()) {
            painter.setPen(QColor(230, 160, 80));
            painter.drawText(rect().adjusted(kHudInsetX, kHudInsetY + int(hudLines.size()) * painter.fontMetrics().height(), -kHudInsetX, -kHudInsetY), Qt::AlignLeft | Qt::AlignTop, heldHud);
            hudLines << heldHud;
        }
        if (!_imp->hudMessages.isEmpty()) {
            painter.setPen(QColor(200, 200, 200));
            painter.drawText(rect().adjusted(kHudInsetX, kHudInsetY + int(hudLines.size()) * painter.fontMetrics().height(), -kHudInsetX, -kHudInsetY), Qt::AlignLeft | Qt::AlignTop, _imp->hudMessages.join(QLatin1Char('\n')));
            hudLines << _imp->hudMessages;
        }
        if (refine.active && !refine.warning.isEmpty()) {
            painter.setPen(QColor(230, 160, 80));
            painter.drawText(rect().adjusted(kHudInsetX, kHudInsetY + int(hudLines.size()) * painter.fontMetrics().height(), -kHudInsetX, -kHudInsetY), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, refine.warning);
            hudLines << refine.warning;
        }
        if (!_imp->lockMessage.isEmpty()) {
            painter.setPen(QColor(230, 160, 80));
            painter.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignLeft | Qt::AlignBottom, _imp->lockMessage);
        }
        if (!cameraWarning.isEmpty()) {
            painter.setPen(QColor(230, 160, 80));
            const int above = _imp->lockMessage.isEmpty() ? 6 : 24;
            painter.drawText(rect().adjusted(8, 6, -8, -above), Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, cameraWarning);
        }
    }
    SceneViewportRenderer::CameraPose pose;
    drawPaintOverlays(painter, _imp->renderer.getViewPose(w, h, &pose), pose);
    if (_imp->attribPaint) {
        _imp->attribPaint->drawOverlay(painter, _imp->attribPaintView(this), _imp->cursorPos, _imp->cursorInside, _imp->attribPaintDisplayed());
    }
    if (!_imp->transformMessage.isEmpty()) {
        painter.setPen(QColor(240, 170, 80));
        painter.drawText(rect().adjusted(8, 6, -8, -48), Qt::AlignHCenter | Qt::AlignBottom, _imp->transformMessage);
    }
    if (!_imp->armedPick.isEmpty()) {
        painter.setPen(QColor(240, 170, 80));
        painter.drawText(rect().adjusted(8, 6, -8, -28), Qt::AlignHCenter | Qt::AlignBottom, tr("Pick for %1: select prims, Enter writes them, Esc cancels").arg(_imp->armedPick));
    }
    if (_imp->dragging && (_imp->dragRole == Implementation::eDragRoleMarquee)) {
        painter.setPen(QPen(QColor(230, 230, 230), 1., Qt::DashLine));
        painter.setBrush(QColor(255, 255, 255, 30));
        painter.drawRect(QRect(_imp->pressPos, _imp->lastPos).normalized());
    }
    if (hudLines != _imp->hudLines) {
        _imp->hudLines = hudLines;
        placeStaleCue();
    }
} // paintOverlay

namespace {
bool
isPaintBrushTool(RotoToolEnum tool)
{
    switch (tool) {
    case eRotoToolSolidBrush:
    case eRotoToolEraserBrush:
    case eRotoToolClone:
    case eRotoToolReveal:
    case eRotoToolBlur:
    case eRotoToolSharpen:
    case eRotoToolSmear:
    case eRotoToolDodge:
    case eRotoToolBurn:

        return true;
    default:

        return false;
    }
}

bool
sameViewCamera(const SceneRaster::ExplicitCamera& a,
               const SceneViewportRenderer::CameraPose& b)
{
    const auto close = [](double x, double y) { return std::abs(x - y) <= 1e-5 * (1. + std::abs(x)); };
    for (int i = 0; i < 16; ++i) {
        if (!close(a.cameraToWorld[i], b.cameraToWorld[i])) {
            return false;
        }
    }

    return (a.orthographic == b.orthographic) && close(a.viewHeight, b.viewHeight) && close(a.aspect, b.aspect);
}

// The display encoding of a linear value, from a table: a buffer holds a million pixels or more.
unsigned char
encodeDisplay(float linear)
{
    static const std::vector<unsigned char> table = []() {
        std::vector<unsigned char> t(4097);
        for (std::size_t i = 0; i < t.size(); ++i) {
            const double v = (double)i / 4096.;
            const double e = (v <= 0.0031308) ? 12.92 * v : 1.055 * std::pow(v, 1. / 2.4) - 0.055;
            t[i] = (unsigned char)std::lround(std::min(1., std::max(0., e)) * 255.);
        }

        return t;
    }();
    const float c = std::min(1.f, std::max(0.f, linear));

    return table[(std::size_t)(c * 4096.f + 0.5f)];
}

// Drops held on the main thread, which the teardown of a node or roto item its last reference
// ends expects.
void
releaseOnMainThread(std::shared_ptr<void> held)
{
    QCoreApplication* app = QCoreApplication::instance();

    if (!held || !app || (QThread::currentThread() == app->thread())) {
        return;
    }
    QMetaObject::invokeMethod(app, [held = std::move(held)]() mutable { held.reset(); }, Qt::QueuedConnection);
}

// The overlay of buffer over area, a rectangle of the image's rows counted top-down.
QImage
overlayImage(const TexturePaintBase::SessionBuffer& buffer,
             const QRect& area)
{
    const bool consistent = (buffer.width > 0) && (buffer.height > 0) && (buffer.rgba.size() == (std::size_t)buffer.width * buffer.height * 4) && (buffer.touched.size() == (std::size_t)buffer.width * buffer.height) && (buffer.erase.empty() || (buffer.erase.size() == (std::size_t)buffer.width * buffer.height));
    if (!consistent || area.isEmpty() || !QRect(0, 0, buffer.width, buffer.height).contains(area)) {
        return QImage();
    }
    QImage image(area.width(), area.height(), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        return QImage();
    }
    for (int y = 0; y < area.height(); ++y) {
        // Buffers are bottom-up.
        const std::size_t row = (std::size_t)(buffer.height - 1 - (area.y() + y)) * buffer.width + (std::size_t)area.x();
        QRgb* out = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < area.width(); ++x) {
            const std::size_t i = row + x;
            // Where the strokes left the view as it is, an Eraser stroke still shows: the view
            // is the unpainted base the texture under the overlay goes back to.
            const float erased = buffer.erase.empty() ? 0.f : std::min(1.f, std::max(0.f, buffer.erase[i]));
            if (!buffer.touched[i] && (erased <= 0.f)) {
                out[x] = 0;
                continue;
            }
            const float* p = &buffer.rgba[i * 4];
            // A plane without alpha reads 0 there.
            const float a = (p[3] > 0.f) ? std::min(1.f, p[3]) : 1.f;
            const int alpha = (int)std::lround(a * (buffer.touched[i] ? 1.f : erased) * 255.f);
            // The strokes are premultiplied, which qPremultiply() would do again after the display
            // encoding: soft edges over a transparent view, as in Paint Only, would darken.
            const float unpremultiply = (p[3] > 0.f) ? 1.f / a : 1.f;
            out[x] = qPremultiply(qRgba(encodeDisplay(p[0] * unpremultiply), encodeDisplay(p[1] * unpremultiply), encodeDisplay(p[2] * unpremultiply), alpha));
        }
    }

    return image;
}

QImage
throughPreviewImage(const std::vector<float>& rgba,
                    int width,
                    int height)
{
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    if ((width <= 0) || (height <= 0) || (rgba.size() != (std::size_t)width * height * 4) || image.isNull()) {
        return QImage();
    }
    for (int y = 0; y < height; ++y) {
        // The preview is bottom-up.
        const float* p = rgba.data() + (std::size_t)(height - 1 - y) * width * 4;
        QRgb* out = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < width; ++x, p += 4) {
            const float a = std::min(1.f, std::max(0.f, p[3]));
            if (a <= 0.f) {
                out[x] = 0;
                continue;
            }
            // Premultiplied, so encoded unpremultiplied: qPremultiply() would otherwise darken soft edges twice.
            out[x] = qPremultiply(qRgba(encodeDisplay(p[0] / a), encodeDisplay(p[1] / a), encodeDisplay(p[2] / a), (int)std::lround(a * 255.f)));
        }
    }

    return image;
}

} // anon namespace

void
SceneViewport::Implementation::renderThroughPreview(const NodeWPtr& weakNode,
                                                    const AbortableRenderInfoPtr& abortInfo,
                                                    const AbortableRenderInfoPtr& throughAbort,
                                                    PaintJob* job)
{
    const ThroughRequest& request = job->through.request;
    std::vector<float> rgba;
    bool ok = false;
    double aspect = 0.;
    {
        NodePtr paintNode = weakNode.lock();
        EffectInstancePtr effect = paintNode ? paintNode->getEffectInstance() : EffectInstancePtr();
        TexturePaintBase* texturePaint = dynamic_cast<TexturePaintBase*>(effect.get());
        NodePtr input = paintNode ? paintNode->getInput(request.input) : NodePtr();
        if (texturePaint && !abortInfo->isAborted() && !throughAbort->isAborted()) {
            aspect = PaintThrough::inputAspect(input ? input->getEffectInstance() : EffectInstancePtr(), request.time, ViewIdx(0));
            ok = texturePaint->renderPaintThroughPreview(job->throughOwner, request.input, request.camera, request.width, request.height, request.time, throughAbort, &rgba);
        }
        releaseOnMainThread(std::move(input));
        releaseOnMainThread(std::move(effect));
        releaseOnMainThread(std::move(paintNode));
    }
    job->throughAborted = abortInfo->isAborted() || throughAbort->isAborted();
    if (ok && !job->throughAborted) {
        job->through.image = throughPreviewImage(rgba, request.width, request.height);
        job->through.inputAspect = aspect;
        job->throughRendered = !job->through.image.isNull();
    }
}

void
SceneViewport::followPaintNode()
{
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    if (node == _imp->paintHostNode.lock()) {
        return;
    }
    for (const QMetaObject::Connection& connection : _imp->paintConnections) {
        QObject::disconnect(connection);
    }
    _imp->paintConnections.clear();
    _imp->paintOverlays.clear();
    _imp->throughPreview = Implementation::ThroughPreview();
    endPaintThroughDrag(false);
    ++_imp->paintEpoch;
    _imp->abortPaintJob();
    _imp->paintHostNode = node;
    _imp->bakeFraction = 0.;
    _imp->bakeLabel.clear();
    if (!effect) {
        return;
    }
    USDTexturePaintBaker* baker = effect->getBaker();
    if (!baker) {
        return;
    }
    baker->getLastProgress(&_imp->bakeFraction, &_imp->bakeLabel);
    if (RotoCurveContextPtr context = node->getCurveContext()) {
        _imp->paintConnections.push_back(QObject::connect(context.get(), &RotoCurveContext::itemInserted, this, [this](int, int) { schedulePaintRefresh(); }));
        _imp->paintConnections.push_back(QObject::connect(context.get(), &RotoCurveContext::itemRemoved, this, [this](const RotoItemPtr&, int) { schedulePaintRefresh(); }));
    }
    // The preview follows the knobs it is rendered from; drawing finds what changed and asks for a refresh.
    std::vector<KnobIPtr> previewKnobs;
    const std::pair<int, int> throughInputs = effect->paintThroughInputs();
    for (int i = 0; i < throughInputs.second; ++i) {
        const PaintThrough::Knobs knobs = effect->getPaintThroughKnobs(throughInputs.first + i);
        previewKnobs.push_back(knobs.projection.lock());
        previewKnobs.push_back(knobs.camera.path.lock());
        previewKnobs.push_back(knobs.fitMode.lock());
        previewKnobs.push_back(knobs.translate.lock());
        previewKnobs.push_back(knobs.rotate.lock());
        previewKnobs.push_back(knobs.scale.lock());
    }
    previewKnobs.push_back(node->getKnobByName("previewOpacity"));
    for (const KnobIPtr& knob : effect->getSourceKnobs()) {
        previewKnobs.push_back(knob);
    }
    if (const RotoPaintInteractPtr paint = effect->getPaintInteract()) {
        previewKnobs.push_back(paint->sourceTypeChoice.lock());
    }
    for (const KnobIPtr& knob : previewKnobs) {
        const std::shared_ptr<KnobSignalSlotHandler> handler = knob ? knob->getSignalSlotHandler() : std::shared_ptr<KnobSignalSlotHandler>();
        if (handler) {
            _imp->paintConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this]() { update(); }));
        }
    }
    _imp->paintConnections.push_back(QObject::connect(baker, &USDTexturePaintBaker::progress, this, [this](double fraction, const QString& label) {
        _imp->bakeFraction = fraction;
        _imp->bakeLabel = label;
        update();
    }));
    _imp->paintConnections.push_back(QObject::connect(baker, &USDTexturePaintBaker::bakeFinished, this, [this](bool, quint64) {
        refreshPaintOverlays();
        update();
    }));
    _imp->paintConnections.push_back(QObject::connect(baker, &USDTexturePaintBaker::idle, this, [this]() {
        refreshPaintOverlays();
        update();
    }));
    schedulePaintRefresh();
}

void
SceneViewport::schedulePaintRefresh()
{
    if (!_imp->paintRefreshTimer->isActive()) {
        _imp->paintRefreshTimer->start();
    }
}

void
SceneViewport::refreshPaintOverlays()
{
    _imp->paintRefreshTimer->stop();
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    if (!effect) {
        ++_imp->paintEpoch;
        _imp->abortPaintJob();
        if (!_imp->paintOverlays.empty() || (_imp->throughPreview.request.input >= 0)) {
            _imp->paintOverlays.clear();
            _imp->throughPreview = Implementation::ThroughPreview();
            update();
        }

        return;
    }
    if (_imp->paintJobRunning) {
        _imp->paintJobAgain = true;

        return;
    }
    const double time = _imp->frame;
    const ViewIdx view(0);
    const std::list<ImageLayerDesc> planes = effect->getOutputPlanes(time, view);
    const RotoLayerPtr current = effect->getViewInteract()->getCurrentSession();
    std::vector<RotoLayerPtr> wanted;
    // A Direct session's strokes are in the texture once their pages are published: only what is
    // not yet is overlaid. During a pen stroke the pages are patched into the texture as they are
    // laid, so the overlay never shows: the baker always trails the pen by a few points.
    const bool directShown = current && (TexturePaintBase::getSessionPaintModel(current) == TexturePaintBase::ePaintModelDirect) && (effect->isDirectSessionPatchedLive(current, time, view) || effect->isDirectSessionPublished(current, time, view));
    if (current && !TexturePaintBase::isSessionFrozen(current) && !directShown) {
        wanted.push_back(current);
    }
    for (const RotoLayerPtr& session : effect->getSessions()) {
        if ((session != current) && !TexturePaintBase::isSessionFrozen(session) && effect->isSessionBakePending(session)) {
            wanted.push_back(session);
        }
    }

    Implementation::PaintJob job;
    bool anyRender = false;
    for (const RotoLayerPtr& session : wanted) {
        Implementation::PaintJobEntry entry;
        entry.session = session;
        for (const Implementation::PaintOverlay& overlay : _imp->paintOverlays) {
            if (overlay.session.lock() == session) {
                entry.fallback = overlay;
                entry.hasFallback = true;
            }
        }
        // A closed session no longer changes: the image it had when it closed stays until its bake lands.
        if (entry.hasFallback && (session != current)) {
            job.sessions.push_back(std::move(entry));
            continue;
        }
        entry.cache = entry.hasFallback ? entry.fallback.cache : std::shared_ptr<TexturePaintBase::SessionBufferCache>();
        if (!entry.cache) {
            entry.cache = std::make_shared<TexturePaintBase::SessionBufferCache>();
        }
        if (!planes.empty() && TexturePaintBase::getSessionCamera(session, &entry.camera)) {
            entry.viewNode = effect->getSessionView(session);
            entry.render = !entry.viewNode.expired();
        }
        anyRender |= entry.render;
        job.sessions.push_back(std::move(entry));
    }
    {
        const qreal dpr = devicePixelRatio();
        SceneViewportRenderer::CameraPose pose;
        if (_imp->renderer.getViewPose(std::max(1, int(width() * dpr)), std::max(1, int(height() * dpr)), &pose)) {
            Implementation::ThroughRequest request;
            if (_imp->makeThroughRequest(effect, pose, width(), height(), &request)) {
                job.through.request = request;
                job.throughOwner = _imp.get();
                job.renderThrough = !Implementation::sameThroughRequest(request, _imp->throughPreview.request);
                // Only the main thread may create the view or set its knobs and inputs; the render then changes none.
                if (job.renderThrough && !effect->configurePaintThroughPreview(job.throughOwner, request.input, request.camera, request.time)) {
                    job.renderThrough = false;
                }
            } else if (_imp->throughPreview.request.input >= 0) {
                _imp->throughPreview = Implementation::ThroughPreview();
                update();
            }
        }
    }
    anyRender |= job.renderThrough;
    if (!anyRender) {
        _imp->applyPaintJob(&job);
        update();

        return;
    }

    const ImageLayerDesc plane = planes.empty() ? ImageLayerDesc::getRGBAComponents() : planes.back();
    _imp->paintJobRunning = true;
    _imp->paintJobEpoch = _imp->paintEpoch;
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    _imp->paintJobAbort = abortInfo;
    const AbortableRenderInfoPtr throughAbort = AbortableRenderInfo::create(true, 0);
    _imp->throughJobRunning = job.renderThrough;
    _imp->throughJobRequest = job.through.request;
    _imp->throughJobAbort = job.renderThrough ? throughAbort : AbortableRenderInfoPtr();
    const NodeWPtr weakNode = node;
    _imp->paintJobWatcher->setFuture(QtConcurrent::run([weakNode, abortInfo, throughAbort, time, view, plane, job = std::move(job)]() mutable {
        for (Implementation::PaintJobEntry& entry : job.sessions) {
            if (!entry.render || abortInfo->isAborted()) {
                continue;
            }
            std::string error;
            bool ok = false;
            {
                // Held for the render alone, so that a node deleted meanwhile goes as soon as it
                // ends, and released on the main thread in case these are the last references.
                NodePtr paintNode = weakNode.lock();
                NodePtr viewNode = entry.viewNode.lock();
                RotoLayerPtr session = entry.session.lock();
                EffectInstancePtr effect = paintNode ? paintNode->getEffectInstance() : EffectInstancePtr();
                TexturePaintBase* texturePaint = dynamic_cast<TexturePaintBase*>(effect.get());
                ok = texturePaint && viewNode && session && texturePaint->updateSessionBufferFrom(viewNode, session, plane, time, view, entry.cache.get(), &error, abortInfo);
                releaseOnMainThread(std::move(session));
                releaseOnMainThread(std::move(effect));
                releaseOnMainThread(std::move(viewNode));
                releaseOnMainThread(std::move(paintNode));
            }
            if (!ok) {
                continue;
            }
            const TexturePaintBase::SessionBufferCache& cache = *entry.cache;
            if (cache.full) {
                entry.image = overlayImage(cache.buffer, QRect(0, 0, cache.buffer.width, cache.buffer.height));
            } else if (cache.dirty.isNull()) {
                entry.unchanged = true;
            } else {
                // The buffer is bottom-up, the image top-down.
                const QRect rows(cache.dirty.x1, cache.buffer.height - cache.dirty.y2, cache.dirty.width(), cache.dirty.height());
                entry.patch = overlayImage(cache.buffer, rows);
                entry.patchAt = rows.topLeft();
            }
            // An overlay that could not be converted falls back to one behind the buffer.
            if (!entry.unchanged && entry.image.isNull() && entry.patch.isNull()) {
                entry.cache->reset();
            }
        }
        if (job.renderThrough) {
            Implementation::renderThroughPreview(weakNode, abortInfo, throughAbort, &job);
        }

        return job;
    }));
}

void
SceneViewport::drawPaintOverlays(QPainter& painter,
                                 bool poseKnown,
                                 const SceneViewportRenderer::CameraPose& pose)
{
    drawPaintThroughPreview(painter, poseKnown, pose);
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    int quads = 0;
    // The buffers were painted through a camera; once the view moved away they are not drawn, and the bake landing shows the paint.
    if (effect && poseKnown) {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (const Implementation::PaintOverlay& overlay : _imp->paintOverlays) {
            if (sameViewCamera(overlay.camera, pose)) {
                painter.drawImage(rect(), overlay.image);
                ++quads;
            }
        }
        painter.restore();
    }
    setProperty("natronScenePaintOverlayDrawn", quads > 0);
    setProperty("natronScenePaintOverlayCount", quads);

    QVariantList ring;
    const RotoPaintInteractPtr paint = effect ? effect->getPaintInteract() : RotoPaintInteractPtr();
    if (paint && _imp->cursorInside && isPaintBrushTool(paint->selectedTool)) {
        const double radius = std::max(1., paint->sizeSpinbox.lock()->getValue() / 2. / devicePixelRatio());
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(0, 0, 0, 200), 3.));
        painter.drawEllipse(_imp->cursorPos, radius, radius);
        painter.setPen(QPen(QColor(255, 255, 255, 230), 1.));
        painter.drawEllipse(_imp->cursorPos, radius, radius);
        painter.restore();
        ring = QVariantList { _imp->cursorPos.x(), _imp->cursorPos.y(), radius };
    }
    setProperty("natronScenePaintBrushRing", ring);

    QVariantList cloneSource;
    if (paint && poseKnown && isPaintBrushTool(paint->selectedTool)) {
        USDTexturePaintInteract* view = effect->getViewInteract();
        // Paint space spans the view with the camera's aspect, so one logical pixel is the same number of units in x and y.
        const double unitsPerPixel = USDTexturePaintView::paintSpaceBounds(pose.aspect).width() / std::max(1, width());
        double u = 0.;
        double v = 0.;
        double offsetX = 0.;
        double offsetY = 0.;
        QPointF centre;
        bool show = false;
        if (view->getPendingCloneSource(&u, &v)) {
            centre = QPointF(u * width(), (1. - v) * height());
            show = true;
        } else if (_imp->cursorInside && view->getCloneOffset(&offsetX, &offsetY) && (unitsPerPixel > 0.)) {
            centre = _imp->cursorPos + QPointF(offsetX / unitsPerPixel, -offsetY / unitsPerPixel);
            show = true;
        }
        if (show) {
            const double radius = std::max(1., paint->sizeSpinbox.lock()->getValue() / 2. / devicePixelRatio());
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setBrush(Qt::NoBrush);
            for (int pass = 0; pass < 2; ++pass) {
                painter.setPen(pass ? QPen(QColor(120, 220, 255, 230), 1.) : QPen(QColor(0, 0, 0, 200), 3.));
                painter.drawEllipse(centre, radius, radius);
                painter.drawLine(QPointF(centre.x() - radius, centre.y()), QPointF(centre.x() + radius, centre.y()));
                painter.drawLine(QPointF(centre.x(), centre.y() - radius), QPointF(centre.x(), centre.y() + radius));
            }
            painter.restore();
            cloneSource = QVariantList { centre.x(), centre.y(), radius };
        }
    }
    setProperty("natronScenePaintCloneSource", cloneSource);

    const bool baking = effect && effect->isShowingBakeProgress();
    setProperty("natronScenePaintBakeFraction", baking ? _imp->bakeFraction : -1.);
    if (baking) {
        const int barHeight = 3;
        const double fraction = std::min(1., std::max(0., _imp->bakeFraction));
        const QRect bar(0, height() - barHeight, width(), barHeight);
        painter.save();
        painter.fillRect(bar, QColor(0, 0, 0, 160));
        painter.fillRect(QRect(bar.left(), bar.top(), (int)std::lround(bar.width() * fraction), barHeight), QColor(120, 200, 255));
        painter.setPen(QColor(220, 220, 220));
        const QString label = _imp->bakeLabel.isEmpty() ? tr("Baking") : _imp->bakeLabel;
        painter.drawText(rect().adjusted(8, 6, -8, -barHeight - 4), Qt::AlignLeft | Qt::AlignBottom, tr("%1 (%2%)").arg(label).arg((int)std::lround(fraction * 100.)));
        painter.restore();
    }
}

namespace {
// The view-pixel transform taking where placement `from` puts the input to where `to` does, in a
// width x height view: y down, over the paint space the view shows.
QTransform
throughPlacementTransform(const PaintThrough::Placement& from,
                          const PaintThrough::Placement& to,
                          double inputAspect,
                          double width,
                          double height)
{
    const double sessionAspect = width / height;
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(sessionAspect);
    const QTransform toPixels(width / bounds.width(), 0., 0., -height / bounds.height(), 0., height);
    const PaintThrough::Matrix3 a = PaintThrough::placementToPaintSpace(from, inputAspect, sessionAspect);
    const PaintThrough::Matrix3 b = PaintThrough::placementToPaintSpace(to, inputAspect, sessionAspect);
    // Matrix3 acts on column vectors; QTransform on row vectors, composed left to right.
    const QTransform fromPlaced(a[0], a[3], a[1], a[4], a[2], a[5]);
    const QTransform toPlaced(b[0], b[3], b[1], b[4], b[2], b[5]);
    bool invertible = false;
    const QTransform unplace = fromPlaced.inverted(&invertible);

    if (!invertible) {
        return QTransform();
    }

    return toPixels.inverted() * unplace * toPlaced * toPixels;
}
} // anon namespace

void
SceneViewport::drawPaintThroughPreview(QPainter& painter,
                                       bool poseKnown,
                                       const SceneViewportRenderer::CameraPose& pose)
{
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    Implementation::ThroughRequest wanted;
    const bool wants = effect && poseKnown && _imp->makeThroughRequest(effect, pose, width(), height(), &wanted);
    bool drawn = false;
    QVariantList handles;

    if (!wants) {
        if (_imp->throughJobRunning && _imp->throughJobAbort) {
            _imp->throughJobAbort->setAborted();
        }
        if (_imp->throughPreview.request.input >= 0) {
            _imp->throughPreview = Implementation::ThroughPreview();
        }
    } else {
        if (_imp->throughJobRunning && _imp->throughJobAbort && !Implementation::sameThroughCamera(_imp->throughJobRequest, wanted)) {
            _imp->throughJobAbort->setAborted();
        }
        const bool rendering = _imp->throughJobRunning && Implementation::sameThroughRequest(_imp->throughJobRequest, wanted);
        if (!rendering && !Implementation::sameThroughRequest(_imp->throughPreview.request, wanted)) {
            schedulePaintRefresh();
        }
        const Implementation::ThroughPreview& shown = _imp->throughPreview;
        const bool dragging = (_imp->throughHandle != PaintThroughHandles::eHandleNone) && (_imp->throughInput == wanted.input);
        const PaintThrough::Placement placement = dragging ? _imp->throughDragPlacement : wanted.placement;
        const bool screen = (wanted.mode == PaintThrough::eProjectionViewport);
        if (!shown.image.isNull() && (shown.request.input == wanted.input) && Implementation::sameThroughCamera(shown.request, wanted)) {
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.setOpacity(std::min(1., std::max(0., effect->getPreviewOpacity())));
            // A moved placement shows at once, by moving the image rendered at the previous one until the next render lands.
            if (screen && (shown.inputAspect > 0.)) {
                painter.setTransform(throughPlacementTransform(shown.request.placement, placement, shown.inputAspect, width(), height()), true);
            }
            painter.drawImage(rect(), shown.image);
            painter.restore();
            drawn = true;
        }
        if (screen && (shown.request.input == wanted.input) && (shown.inputAspect > 0.)) {
            PaintThroughHandles::View view;
            view.inputAspect = shown.inputAspect;
            view.width = width();
            view.height = height();
            double leverX = 0., leverY = 0.;
            const std::vector<PaintThroughHandles::HandlePosition> positions = PaintThroughHandles::computeHandles(placement, view, &leverX, &leverY);
            QPointF corners[4];
            QPointF rotate;
            for (const PaintThroughHandles::HandlePosition& position : positions) {
                const QPointF at(position.x, position.y);
                if ((position.handle >= PaintThroughHandles::eHandleCornerBottomLeft) && (position.handle <= PaintThroughHandles::eHandleCornerTopLeft)) {
                    corners[position.handle - PaintThroughHandles::eHandleCornerBottomLeft] = at;
                } else if (position.handle == PaintThroughHandles::eHandleRotate) {
                    rotate = at;
                }
                handles.push_back(QVariant(QVariantList { (int)position.handle, position.x, position.y }));
            }
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setBrush(Qt::NoBrush);
            for (int pass = 0; pass < 2; ++pass) {
                painter.setPen(pass ? QPen(QColor(255, 200, 80), 1.) : QPen(QColor(0, 0, 0, 180), 3.));
                painter.drawPolygon(corners, 4);
                painter.drawLine(QPointF(leverX, leverY), rotate);
            }
            const double half = PaintThroughHandles::kHandleHalfSizePixels;
            for (const PaintThroughHandles::HandlePosition& position : positions) {
                const bool active = dragging && (position.handle == _imp->throughHandle);
                painter.setPen(QPen(QColor(0, 0, 0, 200), 1.));
                painter.setBrush(active ? QColor(255, 255, 255) : QColor(255, 200, 80));
                const QRectF box(position.x - half, position.y - half, 2. * half, 2. * half);
                if (position.handle == PaintThroughHandles::eHandleRotate) {
                    painter.drawEllipse(box);
                } else {
                    painter.drawRect(box);
                }
            }
            painter.restore();
        }
    }
    setProperty("natronScenePaintThroughPreviewDrawn", drawn);
    setProperty("natronScenePaintThroughHandles", handles);
} // SceneViewport::drawPaintThroughPreview

bool
SceneViewport::beginPaintThroughDrag(const QPointF& pos)
{
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    int input = -1;
    PaintThroughHandles::View view;
    PaintThrough::Placement placement;
    const PaintThroughHandles::HandleEnum handle = effect ? _imp->hitThroughHandle(effect, pos, width(), height(), &input, &view, &placement) : PaintThroughHandles::eHandleNone;

    if (handle == PaintThroughHandles::eHandleNone) {
        return false;
    }
    _imp->throughHandle = handle;
    _imp->throughNode = node;
    _imp->throughInput = input;
    _imp->throughTime = _imp->frame;
    _imp->throughView = view;
    _imp->throughPressPos = pos;
    _imp->throughPressPlacement = placement;
    _imp->throughDragPlacement = placement;
    _imp->throughMoved = false;
    update();

    return true;
}

void
SceneViewport::dragPaintThrough(const QPointF& pos)
{
    if (_imp->throughHandle == PaintThroughHandles::eHandleNone) {
        return;
    }
    _imp->throughDragPlacement = PaintThroughHandles::dragTo(_imp->throughHandle, _imp->throughPressPlacement, _imp->throughView, _imp->throughPressPos.x(), _imp->throughPressPos.y(), pos.x(), pos.y());
    _imp->throughMoved = true;
    update();
}

void
SceneViewport::endPaintThroughDrag(bool commit)
{
    if (_imp->throughHandle == PaintThroughHandles::eHandleNone) {
        return;
    }
    _imp->throughHandle = PaintThroughHandles::eHandleNone;
    const NodePtr node = _imp->throughNode.lock();
    _imp->throughNode.reset();
    TexturePaintBase* effect = node ? dynamic_cast<TexturePaintBase*>(node->getEffectInstance().get()) : nullptr;
    if (commit && _imp->throughMoved && effect) {
        effect->setPaintThroughPlacement(_imp->throughInput, _imp->throughDragPlacement, _imp->throughTime);
    }
    _imp->throughMoved = false;
    update();
}

namespace {
// Pen events are stamped as the 2D viewer stamps them, so strokes painted in either view time alike.
double
paintTimestamp(const QInputEvent* e)
{
    return (double)e->timestamp() / 1000000.;
}
} // anon namespace

bool
SceneViewport::pressSetsCloneSource(const QPointF& pos,
                                    Qt::MouseButton button,
                                    Qt::KeyboardModifiers modifiers)
{
    // The paint node is offered this press before navigation so a clone-source click is never taken
    // as a tumble, whatever the preset binds.
    if (!viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DSetCloneSource, mouseBindingModifiers(modifiers, _imp->spaceHeld), button)) {
        return false;
    }
    NodePtr cloneNode;
    TexturePaintBase* cloneEffect = _imp->getPaintNode(&cloneNode);
    if (!cloneEffect) {
        return false;
    }
    const double u = pos.x() / std::max(1, width());
    const double v = 1. - pos.y() / std::max(1, height());
    if (!cloneEffect->getViewInteract()->setCloneSource(u, v)) {
        return false;
    }
    clearGesture();
    update();

    return true;
}

void
SceneViewport::mousePressEvent(QMouseEvent* e)
{
    // Another button pressed during a stroke or a paint-through handle drag starts nothing.
    if (_imp->painting || (_imp->throughHandle != PaintThroughHandles::eHandleNone)) {
        e->accept();

        return;
    }
    clearHover(true);
    // A handle drag is still to be written, and this press would start over it.
    if (_imp->handleEndOwed) {
        e->accept();

        return;
    }
    if (_imp->attribPaint) {
        _imp->attribPaint->followTarget();
        if (_imp->attribPaint->isBusy()) {
            e->accept();

            return;
        }
        if (_imp->attribPaint->target()) {
            const Qt::KeyboardModifiers modifiers = mouseBindingModifiers(e->modifiers(), _imp->spaceHeld);
            const bool navigationBinding = viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DTumble, modifiers, e->button())
                || viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DPan, modifiers, e->button()) || viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DDolly, modifiers, e->button());
            if (!navigationBinding
                && _imp->attribPaint->press(_imp->attribPaintView(this), e->position(), 1., paintTimestamp(e), _imp->frame, e->button(), e->modifiers(), false, _imp->attribPaintDisplayed())) {
                clearGesture();
                e->accept();

                return;
            }
        }
    }
    if (pressSetsCloneSource(e->position(), e->button(), e->modifiers())) {
        e->accept();

        return;
    }
    // Clicks still waiting go first, whichever way this one turns out.
    serviceDeferredInput();
    const bool queued = !_imp->deferredSelections.empty();
    bool handleOwed = false;
    // Ctrl alone may be down: it asks for increments, and a press that misses every handle still
    // goes on as the Ctrl binding it is.
    if ((e->button() == Qt::LeftButton) && ((e->modifiers() & ~Qt::ControlModifier) == Qt::NoModifier) && !_imp->spaceHeld) {
        if (queued) {
            handleOwed = true;
        } else if (beginHandleDrag(e->position().toPoint(), &handleOwed)) {
            _imp->dragModifiers = e->modifiers();
            e->accept();

            return;
        }
    }
    clearGesture();
    const Qt::KeyboardModifiers modifiers = mouseBindingModifiers(e->modifiers(), _imp->spaceHeld);
    const Qt::MouseButton button = e->button();
    Implementation::DragRoleEnum role = Implementation::eDragRoleNone;
    if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DTumble, modifiers, button)) {
        role = Implementation::eDragRoleTumble;
    } else if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DPan, modifiers, button)) {
        role = Implementation::eDragRolePan;
    } else if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DDolly, modifiers, button)) {
        role = Implementation::eDragRoleDolly;
    } else if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DMarquee, modifiers, button)) {
        role = Implementation::eDragRoleMarquee;
    }
    // Painting takes a plain left press from selection and marquee, never from navigation.
    const bool navigationRole = (role == Implementation::eDragRoleTumble) || (role == Implementation::eDragRolePan) || (role == Implementation::eDragRoleDolly);
    if ((button == Qt::LeftButton) && (modifiers == Qt::NoModifier) && !navigationRole && beginPaintThroughDrag(e->position())) {
        e->accept();

        return;
    }
    if ((button == Qt::LeftButton) && (modifiers == Qt::NoModifier) && !navigationRole && beginPaint(e->position(), 1., paintTimestamp(e))) {
        e->accept();

        return;
    }
    bool clickSelects = true;
    SelectionModeEnum mode = eSelectionModeReplace;
    if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DSelect, modifiers, button)) {
        mode = eSelectionModeReplace;
    } else if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DAddToSelection, modifiers, button)) {
        mode = eSelectionModeAdd;
    } else if (viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DToggleSelection, modifiers, button)) {
        mode = eSelectionModeToggle;
    } else {
        clickSelects = false;
    }
    // Adding or toggling by drag is a marquee of that mode, unless the drag is bound to another role.
    if (clickSelects && (mode != eSelectionModeReplace) && (role == Implementation::eDragRoleNone)) {
        role = Implementation::eDragRoleMarquee;
    }
    if ((role == Implementation::eDragRoleNone) && !clickSelects && !handleOwed) {
        // A right press with no binding opens the context menu.
        QWidget::mousePressEvent(e);

        return;
    }
    const QPoint pos = e->position().toPoint();
    // A marquee may start on a prim: a drag selects by rectangle wherever it starts,
    // and a release without a drag selects what is under the press.
    bool pickOwed = false;
    // Components are picked at the release, which knows whether the press was a click or a marquee.
    if (clickSelects && !componentsPickable()) {
        if (queued) {
            pickOwed = true;
        } else {
            _imp->pressPrim = pickPrimAt(pos, &pickOwed);
        }
    }
    _imp->pressOwedHandle = handleOwed;
    _imp->pressOwedPick = pickOwed;
    _imp->pressView = _imp->currentView(this);
    _imp->pressDrawn = !_imp->renderer.isDrawFilling();
    _imp->button = button;
    _imp->pressPos = pos;
    _imp->lastPos = pos;
    _imp->dragging = false;
    _imp->dragRole = role;
    _imp->clickSelects = clickSelects;
    _imp->selectionMode = mode;
    // A plain right press bound to a gesture defers the context menu to a release without a drag.
    _imp->menuOnRelease = (button == Qt::RightButton) && (modifiers == Qt::NoModifier);
    e->accept();
}

void
SceneViewport::mouseMoveEvent(QMouseEvent* e)
{
    _imp->cursorPos = e->position();
    _imp->cursorInside = true;
    if (_imp->paintHostNode.lock()) {
        updateOverlay();
    }
    if (_imp->attribPaint) {
        if (_imp->attribPaint->isBusy()) {
            // A release that went elsewhere still ends the stroke.
            if (!_imp->attribPaint->isTabletGesture() && !(e->buttons() & (Qt::LeftButton | Qt::MiddleButton))) {
                _imp->attribPaint->release(_imp->undoHistory.data(), _imp->frame);
            } else {
                _imp->attribPaint->move(e->position(), 1., paintTimestamp(e), false);
            }
            e->accept();

            return;
        }
        if (_imp->attribPaint->target()) {
            updateOverlay();
        }
    }
    const QPoint pos = e->position().toPoint();

    if (_imp->geoDisplay->setPointer(true, e->position().x(), e->position().y())) {
        update();
    }

    if (_imp->handle != SceneGizmo::kNoHandle) {
        _imp->dragModifiers = e->modifiers();
        if (!_imp->handleEndOwed) {
            dragHandle(pos);
        }
        e->accept();

        return;
    }
    if (_imp->throughHandle != PaintThroughHandles::eHandleNone) {
        // A release that went elsewhere still ends the drag where it was.
        if (e->buttons() & Qt::LeftButton) {
            dragPaintThrough(e->position());
        } else {
            endPaintThroughDrag(true);
        }
        e->accept();

        return;
    }
    if (_imp->painting) {
        if (!_imp->tabletPainting) {
            if (e->buttons() & Qt::LeftButton) {
                continuePaint(e->position(), 1., paintTimestamp(e));
            } else {
                endPaint();
            }
        }
        e->accept();

        return;
    }
    // A release that went to a popup or another window never reaches this widget.
    if ((_imp->button != Qt::NoButton) && !(e->buttons() & _imp->button)) {
        clearGesture();
    }
    if (_imp->button == Qt::NoButton) {
        highlightHandleAt(pos);
        hoverMoved(pos);
        maybePreparePaint();
        QWidget::mouseMoveEvent(e);

        return;
    }
    if (!_imp->dragging && ((pos - _imp->pressPos).manhattanLength() < 4)) {
        return;
    }
    const bool firstMove = !_imp->dragging;
    _imp->dragging = true;
    clearHover(true);
    const QPoint delta = pos - _imp->lastPos;
    _imp->lastPos = pos;

    const bool navigates = (_imp->dragRole == Implementation::eDragRoleTumble) || (_imp->dragRole == Implementation::eDragRolePan) || (_imp->dragRole == Implementation::eDragRoleDolly);
    if (navigates && firstMove) {
        closePaintSession();
    }
    if (navigates && navigatesLockedCamera()) {
        if (!_imp->cameraLock.active && !_imp->cameraLock.refused) {
            beginCameraLock();
        }
        if (_imp->cameraLock.active) {
            moveLockedCamera(_imp->dragRole, delta, std::exp(-(delta.x() + delta.y()) * 0.01));
        }
        update();
        e->accept();

        return;
    }

    switch (_imp->dragRole) {
    case Implementation::eDragRoleTumble:
        _imp->renderer.tumble(-delta.x() * 0.4, delta.y() * 0.4);
        break;
    case Implementation::eDragRolePan:
        _imp->renderer.pan(delta.x(), delta.y(), height());
        break;
    case Implementation::eDragRoleDolly:
        _imp->renderer.dolly(std::exp(-(delta.x() + delta.y()) * 0.01));
        break;
    case Implementation::eDragRoleMarquee:
    case Implementation::eDragRoleNone:
        break;
    }
    if (navigates) {
        endLockOutsideLookThrough();
    }
    if (_imp->dragRole == Implementation::eDragRoleMarquee) {
        updateOverlay();
    } else {
        update();
    }
    e->accept();
}

void
SceneViewport::mouseReleaseEvent(QMouseEvent* e)
{
    if (_imp->attribPaint && _imp->attribPaint->isBusy()) {
        if (!_imp->attribPaint->isTabletGesture() && !(e->buttons() & (Qt::LeftButton | Qt::MiddleButton))) {
            _imp->attribPaint->release(_imp->undoHistory.data(), _imp->frame);
        }
        e->accept();

        return;
    }
    if (_imp->handle != SceneGizmo::kNoHandle) {
        // A Ctrl change whose key event went elsewhere still reaches the drag through the release.
        if (!_imp->handleEndOwed && ((e->modifiers() & Qt::ControlModifier) != (_imp->dragModifiers & Qt::ControlModifier))) {
            _imp->dragModifiers = e->modifiers();
            dragHandle(_imp->handleLastPos);
        }
        endHandleDrag();
        const QPoint releasePos = e->position().toPoint();
        scheduleHover(_imp->hoverThrottle.resume(releasePos.x(), releasePos.y(), _imp->hoverClock.elapsed()));
        e->accept();

        return;
    }
    if (_imp->throughHandle != PaintThroughHandles::eHandleNone) {
        if (e->button() == Qt::LeftButton) {
            dragPaintThrough(e->position());
            endPaintThroughDrag(true);
        }
        e->accept();

        return;
    }
    if (_imp->painting) {
        if (!_imp->tabletPainting && (e->button() == Qt::LeftButton)) {
            endPaint();
        }
        e->accept();

        return;
    }
    if ((_imp->button == Qt::NoButton) || (e->button() != _imp->button)) {
        e->accept();

        return;
    }
    const bool dragged = _imp->dragging;
    const Implementation::DragRoleEnum role = _imp->dragRole;
    const bool clickSelects = _imp->clickSelects;
    const SelectionModeEnum mode = _imp->selectionMode;
    const QString pressPrim = _imp->pressPrim;
    const bool menu = _imp->menuOnRelease;
    const QRect marquee = QRect(_imp->pressPos, e->position().toPoint()).normalized();
    Implementation::DeferredSelection deferred;
    deferred.pos = _imp->pressPos;
    deferred.rect = marquee;
    deferred.checkHandle = _imp->pressOwedHandle;
    deferred.mode = mode;
    deferred.view = _imp->pressView;
    deferred.drawn = _imp->pressDrawn;
    const bool owed = _imp->pressOwedPick || _imp->pressOwedHandle;
    clearGesture();

    const bool marqueeSelects = dragged && (role == Implementation::eDragRoleMarquee);
    const bool clickSelectsHere = (!dragged || (role == Implementation::eDragRoleNone)) && clickSelects;
    if (componentsPickable() && (marqueeSelects || clickSelectsHere)) {
        deferred.components = true;
        deferred.marquee = marqueeSelects;
        if (marqueeSelects) {
            deferred.checkHandle = false;
        } else {
            deferred.emptySelects = !dragged;
        }
        _imp->deferredSelections.push_back(deferred);
        serviceDeferredInput();
    } else if (dragged && (role == Implementation::eDragRoleMarquee)) {
        bool busy = !_imp->deferredSelections.empty() || (deferred.drawn && _imp->pickAwaitsFill());
        QStringList paths;
        if (!busy) {
            paths = pickPrimsIn(marquee, &busy);
        }
        if (busy) {
            deferred.marquee = true;
            deferred.checkHandle = false;
            _imp->deferredSelections.push_back(deferred);
            serviceDeferredInput();
        } else {
            select(paths, mode);
        }
    } else if ((!dragged || (role == Implementation::eDragRoleNone)) && clickSelects && owed) {
        deferred.emptySelects = !dragged;
        _imp->deferredSelections.push_back(deferred);
        serviceDeferredInput();
    } else if (!dragged && clickSelects) {
        select(pressPrim.isEmpty() ? QStringList() : QStringList(pressPrim), mode);
    } else if (dragged && clickSelects && (role == Implementation::eDragRoleNone) && !pressPrim.isEmpty()) {
        // A drag that no binding gives a role is a click on the prim it started from.
        select(QStringList(pressPrim), mode);
    } else if (!dragged && menu) {
        showContextMenu(e->globalPosition().toPoint());
    }
    const QPoint releasePos = e->position().toPoint();
    scheduleHover(_imp->hoverThrottle.resume(releasePos.x(), releasePos.y(), _imp->hoverClock.elapsed()));
    e->accept();
}

void
SceneViewport::clearGesture()
{
    const bool marquee = _imp->dragging && (_imp->dragRole == Implementation::eDragRoleMarquee);

    // The end of a drag, wherever its release went.
    endCameraLock();
    _imp->button = Qt::NoButton;
    _imp->dragging = false;
    _imp->dragRole = Implementation::eDragRoleNone;
    _imp->clickSelects = false;
    _imp->pressPrim.clear();
    _imp->menuOnRelease = false;
    _imp->pressOwedHandle = false;
    _imp->pressOwedPick = false;
    if (marquee) {
        updateOverlay();
    }
}

bool
SceneViewport::beginPaint(const QPointF& pos,
                          double pressure,
                          double timestamp)
{
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    if (!effect) {
        return false;
    }
    const qreal dpr = devicePixelRatio();
    const int w = std::max(1, int(width() * dpr));
    const int h = std::max(1, int(height() * dpr));
    SceneViewportRenderer::CameraPose pose;
    if (!_imp->renderer.getViewPose(w, h, &pose)) {
        return false;
    }
    SceneRaster::ExplicitCamera camera;
    std::copy(pose.cameraToWorld, pose.cameraToWorld + 16, camera.cameraToWorld);
    camera.viewHeight = pose.viewHeight;
    camera.aspect = pose.aspect;
    camera.orthographic = pose.orthographic;
    camera.nearClip = pose.nearClip;
    camera.farClip = pose.farClip;
    const double u = pos.x() / std::max(1, width());
    const double v = 1. - pos.y() / std::max(1, height());
    const Implementation::StrokeTiming::Clock::time_point inputAt = Implementation::StrokeTiming::Clock::now();
    MainThreadEventProbe::arm();
    if (!effect->getViewInteract()->penDown(camera, w, h, u, v, pressure, timestamp, _imp->frame)) {
        return false;
    }
    _imp->paintNode = node;
    _imp->painting = true;
    _imp->strokeTiming.begin(_imp->renderer.getLivePatchUploadCount(), _imp->renderer.getLiveStrokeDeliveryCount(),
                             _imp->renderer.getLiveStamp().laidFromNs, inputAt);
    publishStrokeTiming(false);
    schedulePaintRefresh();

    return true;
}

void
SceneViewport::maybePreparePaint()
{
    NodePtr node;
    TexturePaintBase* effect = _imp->getPaintNode(&node);
    const RotoPaintInteractPtr paint = effect ? effect->getPaintInteract() : RotoPaintInteractPtr();
    const NodePtr previous = _imp->prepareNode.lock();
    const bool brush = paint && isPaintBrushTool(paint->selectedTool);
    if (previous && ((previous != node) || !brush)) {
        if (TexturePaintBase* last = dynamic_cast<TexturePaintBase*>(previous->getEffectInstance().get())) {
            last->cancelPaintPrepare();
        }
        _imp->prepareNode.reset();
        _imp->prepareTool = -1;
        _imp->prepareCameraTimer->stop();
        _imp->prepareShownTimer->stop();
    }
    if (!brush || !_imp->cursorInside || _imp->painting || (effect->getPaintModel() != TexturePaintBase::ePaintModelDirect)) {
        return;
    }
    const qreal dpr = devicePixelRatio();
    SceneViewportRenderer::CameraPose pose;
    if (!_imp->renderer.getViewPose(std::max(1, int(width() * dpr)), std::max(1, int(height() * dpr)), &pose)) {
        return;
    }
    SceneRaster::ExplicitCamera camera;
    std::copy(pose.cameraToWorld, pose.cameraToWorld + 16, camera.cameraToWorld);
    camera.viewHeight = pose.viewHeight;
    camera.aspect = pose.aspect;
    camera.orthographic = pose.orthographic;
    camera.nearClip = pose.nearClip;
    camera.farClip = pose.farClip;
    const int tool = (int)paint->selectedTool;
    if ((_imp->prepareNode.lock() == node) && (_imp->prepareTool == tool)) {
        if (!USDTexturePaintInteract::sameCamera(camera, _imp->prepareCamera)) {
            _imp->prepareCameraTimer->start();
        }

        return;
    }
    _imp->prepareNode = node;
    _imp->prepareTool = tool;
    _imp->prepareCamera = camera;
    effect->requestPaintPrepare(camera, _imp->frame, ViewIdx(0), false, true);
    _imp->prepareShownTimer->start();
}

void
SceneViewport::checkPaintPrepareShown()
{
    const NodePtr node = _imp->prepareNode.lock();
    TexturePaintBase* effect = node ? dynamic_cast<TexturePaintBase*>(node->getEffectInstance().get()) : nullptr;
    if (!effect || effect->isPaintPrepared()) {
        _imp->prepareShownTimer->stop();

        return;
    }
    const quint64 generation = effect->getPaintPrepareGeneration();
    if (generation != _imp->prepareShownGeneration) {
        _imp->prepareShownGeneration = generation;
        _imp->prepareWarmAsked = false;
        _imp->prepareDoneSeenNs = 0;
    }
    if (!effect->isPaintPrepareWorkDone()) {
        if (!effect->isPaintPrepareActive()) {
            _imp->prepareShownTimer->stop();
        }

        return;
    }
    // A view that cannot draw has nothing to wait for; the stroke pays what drawing would have.
    if (!isVisible()) {
        effect->notePaintPrepareShown(generation);
        _imp->prepareShownTimer->stop();

        return;
    }
    const auto draw = [this]() {
        if (_imp->usesRenderThread) {
            startBackgroundFrame();
        } else {
            update();
        }
    };
    const bool presented = !_imp->backgroundFrameRunning && !_imp->presentPacer.pending() && !_imp->presentPacer.inFlight();
    const bool shown = presented && !_imp->renderer.needsBackgroundFrame() && isSceneSynced() && !isOutOfDate();
    if (!_imp->prepareWarmAsked) {
        // The warm writes to the textures the renderer holds, so the scene is drawn first.
        if (!shown) {
            draw();

            return;
        }
        // The frame this asks for starts after the work was done, so it draws what the work left.
        _imp->prepareDoneSeenNs = (quint64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        _imp->renderer.requestLivePaintWarm();
        _imp->prepareWarmAsked = true;
        draw();

        return;
    }
    if (!_imp->renderer.isLivePaintWarm() || !shown || (_imp->renderer.getLastFrameStartNs() < _imp->prepareDoneSeenNs)) {
        draw();

        return;
    }
    quint64 warmNs = 0;
    quint64 executeNs = 0;
    for (const SceneViewportRenderer::FrameTimes& frame : _imp->renderer.getFrameTimes(_imp->prepareDoneSeenNs, std::numeric_limits<quint64>::max())) {
        warmNs += frame.warmNs;
        executeNs = std::max(executeNs, frame.executeNs);
    }
    setProperty("natronPaintPrepareWarmMs", warmNs / 1e6);
    setProperty("natronPaintPrepareExecuteMs", executeNs / 1e6);
    effect->notePaintPrepareShown(generation);
    _imp->prepareShownTimer->stop();
}

void
SceneViewport::continuePaint(const QPointF& pos,
                             double pressure,
                             double timestamp)
{
    const NodePtr node = _imp->paintNode.lock();
    TexturePaintBase* effect = node ? dynamic_cast<TexturePaintBase*>(node->getEffectInstance().get()) : nullptr;
    if (!_imp->painting || !effect) {
        return;
    }
    const Implementation::StrokeTiming::Clock::time_point inputAt = Implementation::StrokeTiming::Clock::now();
    const double u = pos.x() / std::max(1, width());
    const double v = 1. - pos.y() / std::max(1, height());
    (void)effect->getViewInteract()->penMotion(u, v, pressure, timestamp);
    _imp->strokeTiming.noteMove(inputAt);
    schedulePaintRefresh();
}

void
SceneViewport::endPaint()
{
    const NodePtr node = _imp->paintNode.lock();
    TexturePaintBase* effect = node ? dynamic_cast<TexturePaintBase*>(node->getEffectInstance().get()) : nullptr;
    const bool painting = _imp->painting;

    _imp->painting = false;
    _imp->tabletPainting = false;
    _imp->paintNode.reset();
    if (painting) {
        _imp->strokeTiming.mainDuringStroke = MainThreadEventProbe::report();
        MainThreadEventProbe::arm(kPenUpProbeSpanMs);
        _imp->strokeTiming.active = false;
        _imp->strokeTiming.notePenUp(_imp->renderer.getLiveHostTexelsChanged());
        publishStrokeTiming(true);
    }
    if (painting && effect) {
        const Implementation::StrokeTiming::Clock::time_point penUpAt = Implementation::StrokeTiming::Clock::now();
        (void)effect->getViewInteract()->penUp();
        const Implementation::StrokeTiming::Clock::time_point refreshAt = Implementation::StrokeTiming::Clock::now();
        _imp->strokeTiming.penUpHandlerMs = std::chrono::duration<double, std::milli>(refreshAt - penUpAt).count();
        refreshPaintOverlays();
        _imp->strokeTiming.refreshOverlaysMs = std::chrono::duration<double, std::milli>(Implementation::StrokeTiming::Clock::now() - refreshAt).count();
    }
}

void
SceneViewport::closePaintSession()
{
    endPaint();
    NodePtr node;
    if (TexturePaintBase* effect = _imp->getPaintNode(&node)) {
        const bool hadSession = (bool)effect->getViewInteract()->getCurrentSession();
        (void)effect->getViewInteract()->closeSession(_imp->frame);
        if (hadSession) {
            refreshPaintOverlays();
        }
    }
}

bool
SceneViewport::beginHandleDrag(const QPoint& pos,
                               bool* busy)
{
    // For scripts: the handle the press, then each move, dragged; -1 when none did.
    setProperty("natronSceneDraggedHandle", SceneGizmo::kNoHandle);
    refreshTransformHandles();
    _imp->refreshEditedPivot();
    const qreal dpr = devicePixelRatio();
    const int w = int(width() * dpr);
    const int h = int(height() * dpr);
    const GfVec2d pixel = Implementation::toPixel(this, pos);
    const int handle = _imp->renderer.hitTestTransformHandles(pixel[0], pixel[1], w, h, busy);
    if (handle == SceneGizmo::kNoHandle) {
        return false;
    }
    NodePtr node;
    if (_imp->renderer.hasComponentHandles()) {
        KnobStringPtr knob;
        GeoEditTargets targets;
        if (!_imp->findComponentEdit(&node, &knob, &_imp->componentBase, &_imp->componentDetail, &targets)) {
            return false;
        }
        const GeoEdit* effect = dynamic_cast<const GeoEdit*>(node->getEffectInstance().get());
        const GeoEditOptions options = effect->getOptions();
        _imp->componentIslands = _imp->findIslands(_imp->componentDetail, options);
        if (_imp->componentIslands.empty()) {
            _imp->componentDetail.reset();

            return false;
        }
        _imp->componentHandleFrame = Implementation::toGizmoFrame(_imp->componentIslands.front().frame);
        _imp->componentBaseText = knob->getValue();
        _imp->componentPeakNormals.clear();
        if (handle == kComponentPeakHandle) {
            for (const GeoEditIsland& island : _imp->componentIslands) {
                _imp->componentPeakNormals.push_back(GeoEdit::peakNormals(*_imp->componentDetail, island.targets));
            }
        }
    } else if (_imp->renderer.hasGeoHandles()) {
        node = _imp->geoHandleNode.lock();
        if (!node) {
            return false;
        }
    } else {
        bool selectionBusy = false;
        const bool selection = _imp->renderer.hasSelectionHandles(&selectionBusy);
        if (selectionBusy) {
            if (busy) {
                *busy = true;
            }

            return false;
        }
        if (!selection && !_imp->getTransformNode(&node)) {
            return false;
        }
    }
    if (!_imp->renderer.beginTransformDrag(handle, pixel[0], pixel[1], w, h, busy)) {
        _imp->componentDetail.reset();
        _imp->componentIslands.clear();
        _imp->componentPeakNormals.clear();

        return false;
    }
    if (_imp->renderer.isGeoTransformDrag()) {
        beginGeoDrag();
    }
    _imp->previewClearOwed = false;
    _imp->handleMoveOwed = false;
    _imp->handleChangeStale = false;
    _imp->handleEndOwed = false;
    _imp->previewTimer->stop();
    _imp->previewAwaitsSync = false;
    _imp->handle = handle;
    _imp->handleNode = node;
    _imp->handleChange = SceneTransform::Change();
    _imp->handleChanged = false;
    if (_imp->renderer.isComponentTransformDrag()) {
        showComponentFalloff();
    }
    setProperty("natronSceneDraggedHandle", handle);
    _imp->dragModifiers = Qt::NoModifier;
    _imp->handleLastPos = pos;
    if (_imp->snapHeld) {
        _imp->snapHoldUsed = true;
    }
    setProperty("natronSceneSnapGridSpacing", _imp->renderer.getDragGridSpacing());
    update();

    return true;
} // SceneViewport::beginHandleDrag

void
SceneViewport::dragHandle(const QPoint& pos)
{
    const qreal dpr = devicePixelRatio();
    const GfVec2d pixel = Implementation::toPixel(this, pos);
    SceneTransform::Change change;
    bool busy = false;

    _imp->handleMoveOwed = false;
    _imp->handleChangeStale = false;
    _imp->handleLastPos = pos;
    if ((_imp->handle == SceneGizmo::kNoHandle) || !_imp->renderer.getTransformDragChange(pixel[0], pixel[1], int(width() * dpr), int(height() * dpr), &change, &busy, _imp->currentSnap())) {
        if (busy) {
            _imp->handleMoveOwed = true;
            _imp->handleChangeStale = true;
            _imp->handleMovePos = pos;
        } else {
            setProperty("natronSceneDraggedHandle", SceneGizmo::kNoHandle);
        }

        return;
    }
    // Only drawn: writing the nodes on every move would evaluate the graph and sync the scene
    // each time, and the prims would only move as fast as that round trip.
    _imp->handleChange = change;
    _imp->handleChanged = true;
    if (_imp->renderer.isComponentTransformDrag() || (_imp->renderer.isGeoTransformDrag() && !_imp->geoDragCreates)) {
        // Written as it goes, the latest move at each write: the geometry shown is the node's
        // output, with no stage-side preview.
        _imp->renderer.previewTransformDrag(change, &busy);
        if (!_imp->componentWriteTimer->isActive()) {
            _imp->componentWriteTimer->start();
        }
        update();

        return;
    }
    _imp->renderer.previewTransformDrag(change, &busy);
    if (busy) {
        _imp->handleMoveOwed = true;
        _imp->handleMovePos = pos;
    }
    update();
}

void
SceneViewport::endHandleDrag()
{
    if (_imp->handle == SceneGizmo::kNoHandle) {
        return;
    }
    if (_imp->handleChangeStale) {
        dragHandle(_imp->handleMovePos);
        // The drag can't be written until its last move is measured; it ends when that can be.
        if (_imp->handleChangeStale) {
            _imp->handleEndOwed = true;

            return;
        }
    }
    _imp->handleMoveOwed = false;
    _imp->handleEndOwed = false;
    const SceneTransform::Change change = _imp->handleChange;
    const bool changed = _imp->handleChanged;
    // Before any write, which may request the scene that has it before returning.
    const U64 serial = _imp->requestedSerial;
    bool written = false;
    bool editedPivot = false;
    const bool components = _imp->renderer.isComponentTransformDrag();
    const bool geo = _imp->renderer.isGeoTransformDrag();

    if (components) {
        _imp->componentWriteTimer->stop();
        // Also when nothing changed, as Escape does, to take back what the drag wrote.
        written = writeComponentDrag(changed ? change : SceneTransform::Change(), true);
        if (_imp->geoDisplay->setFalloff({})) {
            _imp->requestGuideEdit();
        }
    } else if (geo) {
        _imp->componentWriteTimer->stop();
        written = writeGeoDrag(changed ? change : SceneTransform::Change(), true);
    } else if (changed) {
        if (_imp->renderer.isPivotTransformDrag()) {
            SceneTransformDrag drag;
            if (_imp->renderer.getPivotDrag(change, _imp->frame, &drag)) {
                editedPivot = true;
                _imp->rememberEditedPivot(drag);
                if (_imp->transformTarget && !property("natronSceneTransformRecordOnly").toBool()) {
                    _imp->transformTarget->commitPivot(drag);
                }
            }
        } else if (_imp->renderer.isSelectionTransformDrag()) {
            SceneTransformDrag drag;
            if (_imp->renderer.getTransformDrag(change, _imp->frame, &drag)) {
                _imp->transformRecorder.commit(drag);
                QVariantList delta;
                for (int i = 0; i < 16; ++i) {
                    delta.push_back(drag.delta[i]);
                }
                QStringList paths;
                for (const SceneTransformPrim& prim : drag.prims) {
                    paths.push_back(QString::fromStdString(prim.path));
                }
                setProperty("natronSceneTransformDelta", QVariantList { QString::fromUtf8(transformToolName(drag.tool)), paths, delta });
                setProperty("natronSceneTransformDrags", _imp->transformRecorder.getCount());
                if (_imp->transformTarget && !property("natronSceneTransformRecordOnly").toBool()) {
                    written = _imp->transformTarget->commit(drag);
                }
            }
        } else {
            written = commitOpHandleDrag(change);
        }
    }
    _imp->renderer.endTransformDrag();
    _imp->handle = SceneGizmo::kNoHandle;
    _imp->handleNode.reset();
    _imp->handleChange = SceneTransform::Change();
    _imp->handleChanged = false;
    if (editedPivot) {
        // Refused while a handle is dragged, so only once the drag is over.
        setTransformPivot(SceneTransform::ePivotEdited);
    }
    _imp->componentDetail.reset();
    _imp->componentIslands.clear();
    _imp->componentPeakNormals.clear();
    _imp->geoDragEdits.clear();
    _imp->geoDragDetail.reset();
    _imp->geoDragSelection = GeoComponentSelection();
    if (written && !components && !geo && (_imp->syncedSerial <= serial)) {
        // The preview stays until the scene with the written drag is shown.
        _imp->renderer.clearTransformPreviewAfter(serial);
        _imp->previewAwaitsSync = true;
        _imp->previewSerial = serial;
        _imp->previewTimer->start();
    } else {
        _imp->clearPreview();
    }
    // The switch to Select is refused while a drag is under way, so a panel closed mid-drag is
    // only acted on here.
    leaveNodeHandleToolWithoutNode();
    update();
} // SceneViewport::endHandleDrag

bool
SceneViewport::commitOpHandleDrag(const SceneTransform::Change& drag)
{
    NodePtr node = _imp->handleNode.lock();
    USDEditTransform* effect = node ? dynamic_cast<USDEditTransform*>(node->getEffectInstance().get()) : nullptr;

    if (!effect) {
        return false;
    }
    const QString text = tr("Move %1").arg(QString::fromUtf8(node->getLabel().c_str()));
    double space[16], delta[16], uniformScale = 1.;
    if (_imp->renderer.getOpHandleDrag(drag, space, delta, &uniformScale)) {
        std::vector<SceneKnobEdit> edits;
        if (!makeSceneOpEdits(node, space, delta, uniformScale, _imp->frame, &edits) || edits.empty()) {
            return false;
        }
        applySceneKnobEdits(node, _imp->frame, edits, _imp->undoHistory.data(), text);

        return true;
    }
    const double change = drag.value;
    const SceneTransformKnobs& knobs = effect->getTransformKnobs();
    KnobDoublePtr knob;
    switch (SceneGizmo::getHandleKind(_imp->handle)) {
    case SceneGizmo::eHandleKindTranslate:
        knob = knobs.translate.lock();
        break;
    case SceneGizmo::eHandleKindRotate:
        knob = knobs.rotate.lock();
        break;
    case SceneGizmo::eHandleKindScale:
        knob = knobs.scale.lock();
        break;
    }
    if (!knob) {
        return false;
    }
    const int axis = SceneGizmo::getHandleAxis(_imp->handle);
    const double old = knob->getValueAtTime(_imp->frame, axis);
    const double value = (SceneGizmo::getHandleKind(_imp->handle) == SceneGizmo::eHandleKindScale) ? old * change : old + change;
    if (value == old) {
        return false;
    }
    applySceneKnobEdits(node, _imp->frame, { makeSceneKnobEdit(knob, axis, _imp->frame, value) }, _imp->undoHistory.data(), text);

    return true;
} // SceneViewport::commitOpHandleDrag

void
SceneViewport::showComponentFalloff()
{
    NodePtr node = _imp->handleNode.lock();
    const GeoEdit* effect = node ? dynamic_cast<const GeoEdit*>(node->getEffectInstance().get()) : nullptr;
    if (!effect || (effect->getOptions().softRadius <= 0.)) {
        return;
    }
    std::vector<std::pair<GeoIndex, float>> weights;
    for (const GeoEditIsland& island : _imp->componentIslands) {
        for (size_t i = 0; i < island.targets.points.size(); ++i) {
            weights.emplace_back(island.targets.points[i], float(island.targets.weight(i)));
        }
    }
    if (_imp->geoDisplay->setFalloff(std::move(weights))) {
        _imp->requestGuideEdit();
    }
}

bool
SceneViewport::writeComponentDrag(const SceneTransform::Change& change,
                                  bool commit)
{
    NodePtr node = _imp->handleNode.lock();
    GeoEdit* effect = node ? dynamic_cast<GeoEdit*>(node->getEffectInstance().get()) : nullptr;
    KnobStringPtr knob = effect ? effect->getEditsKnob() : KnobStringPtr();

    if (!knob || !_imp->componentDetail) {
        return false;
    }
    std::string text = _imp->componentBaseText;
    if ((change.value != 0.) || (change.second != 0.)) {
        GeoEditData data = _imp->componentBase;
        if (_imp->handle == kComponentPeakHandle) {
            for (std::size_t i = 0; (i < _imp->componentIslands.size()) && (i < _imp->componentPeakNormals.size()); ++i) {
                GeoEdit::peak(&data, *_imp->componentDetail, _imp->componentIslands[i].targets, _imp->componentPeakNormals[i], change.value);
            }
        } else {
            const GfMatrix4d delta = SceneTransformWidget::computeDelta(_imp->componentHandleFrame, _imp->handle, change.value, change.second);
            // Gf maps row vectors, the edits column vectors.
            GeoMatrix4 worldDelta;
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    worldDelta[r * 4 + c] = delta[c][r];
                }
            }
            GeoEdit::transformIslands(&data, *_imp->componentDetail, _imp->componentIslands, _imp->componentIslands.front().frame, worldDelta);
        }
        text = data.encode();
    }
    if (!commit || (text == _imp->componentBaseText)) {
        if (knob->getValue() != text) {
            knob->setValue(text, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, nullptr);
        }

        return false;
    }
    applySceneStringEdit(node, knob, _imp->componentBaseText, text, _imp->undoHistory.data(),
                         tr("Edit components of %1").arg(QString::fromUtf8(node->getLabel().c_str())));

    return true;
} // SceneViewport::writeComponentDrag

void
SceneViewport::beginGeoDrag()
{
    _imp->geoDragHandle = _imp->geoHandle;
    _imp->geoDragRecentre = _imp->geoHandleRecentre;
    _imp->geoDragCreates = _imp->geoHandleCreates;
    _imp->geoDragWritten = false;
    _imp->geoDragEdits.clear();
    _imp->geoDragDetail = shownDetail();
    _imp->geoDragSelection = (_imp->geoPickMode == eGeoComponentObjects) ? GeoComponentSelection() : _imp->componentSelection;
    if (_imp->geoDragCreates) {
        return;
    }
    const auto remember = [this](const GeoNodeHandle::Binding& b) {
        KnobDoublePtr knob = b.knob.lock();
        if (!knob) {
            return;
        }
        for (const SceneKnobEdit& edit : _imp->geoDragEdits) {
            if ((edit.knob.lock() == knob) && (edit.dimension == b.dimension)) {
                return;
            }
        }
        _imp->geoDragEdits.push_back(makeSceneKnobEdit(knob, b.dimension, _imp->frame, knob->getValueAtTime(_imp->frame, b.dimension)));
    };
    for (const std::vector<GeoNodeHandle::Binding>& part : _imp->geoDragHandle.bindings) {
        for (const GeoNodeHandle::Binding& b : part) {
            remember(b);
        }
    }
    if (_imp->geoDragHandle.hasPivot) {
        for (const GeoNodeHandle::Binding& b : _imp->geoDragHandle.pivot) {
            remember(b);
        }
    }
}

bool
SceneViewport::writeGeoDrag(const SceneTransform::Change& change,
                            bool commit)
{
    NodePtr node = _imp->handleNode.lock();
    if (!node) {
        return false;
    }
    const bool pivotMode = _imp->renderer.isTransformPivotMode();
    const bool moved = (change.value != SceneTransform::Change().value) || (change.second != SceneTransform::Change().second);
    UndoHistory* history = _imp->undoHistory.data();

    if (_imp->geoDragCreates) {
        // Nothing exists to preview on: the GeoTransform is made once the drag is let go.
        if (!commit || !moved) {
            return false;
        }
        const QString text = tr("Move %1").arg(QString::fromUtf8(node->getLabel().c_str()));
        if (history) {
            history->openStep(text);
        }
        bool written = false;
        NodePtr created = createGeoTransformAfter(node, _imp->geoDragDetail.get(), _imp->geoDragSelection, _imp->geoDragHandle.origin);
        const NativeEffectBase* native = created ? dynamic_cast<const NativeEffectBase*>(created->getEffectInstance().get()) : nullptr;
        std::vector<GeoNodeHandle> handles;
        std::vector<GeoHandleKnobValue> values;
        if (native && native->getGeoNodeHandles(_imp->frame, &handles) && !handles.empty()
            && computeGeoHandleValues(geoHandleInFrame(handles.front(), _imp->geoDragHandle.axes), _imp->handle, false, change.value, change.second, &values)) {
            std::vector<SceneKnobEdit> edits;
            for (const GeoHandleKnobValue& v : values) {
                edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, _imp->frame, v.value));
            }
            applySceneKnobEdits(created, _imp->frame, edits, history, text);
            written = true;
        }
        if (history) {
            history->closeStep();
        }

        return written || bool(created);
    }

    std::vector<GeoHandleKnobValue> values;
    if (moved && computeGeoHandleValues(_imp->geoDragHandle, _imp->handle, pivotMode, change.value, change.second, &values)) {
        // The handle was drawn on the picked components: the pivot goes there with the drag.
        for (const GeoHandleKnobValue& r : _imp->geoDragRecentre) {
            const bool dragged = std::any_of(values.begin(), values.end(), [&r](const GeoHandleKnobValue& v) { return (v.knob == r.knob) && (v.dimension == r.dimension); });
            if (!dragged) {
                values.push_back(r);
            }
        }
    } else {
        values.clear();
    }
    if (values.empty()) {
        // Escape, or a drag back to where it started, takes back what the drag wrote.
        if (_imp->geoDragWritten) {
            restoreSceneKnobEdits(node, _imp->frame, _imp->geoDragEdits);
            _imp->geoDragWritten = false;
        }

        return false;
    }
    std::vector<SceneKnobEdit> edits;
    for (const GeoHandleKnobValue& v : values) {
        for (const SceneKnobEdit& base : _imp->geoDragEdits) {
            if ((base.knob.lock() == v.knob) && (base.dimension == v.dimension)) {
                SceneKnobEdit edit = base;
                edit.newValue = v.value;
                edits.push_back(edit);
                break;
            }
        }
    }
    if (edits.empty()) {
        return false;
    }
    if (!commit) {
        applySceneKnobEdits(node, _imp->frame, edits, nullptr, QString());
        _imp->geoDragWritten = true;

        return false;
    }
    applySceneKnobEdits(node, _imp->frame, edits, history, tr("Move %1").arg(QString::fromUtf8(node->getLabel().c_str())));
    _imp->geoDragWritten = false;

    return true;
} // SceneViewport::writeGeoDrag

void
SceneViewport::highlightHandleAt(const QPoint& pos)
{
    const qreal dpr = devicePixelRatio();
    const GfVec2d pixel = Implementation::toPixel(this, pos);
    bool busy = false;
    const int handle = _imp->renderer.hitTestTransformHandles(pixel[0], pixel[1], int(width() * dpr), int(height() * dpr), &busy);

    // The highlight stays as it is: it can't tell what is under the pointer.
    if (!busy && (handle != _imp->renderer.getHighlightedTransformHandle())) {
        _imp->renderer.setHighlightedTransformHandle(handle);
        update();
    }
}

void
SceneViewport::hoverMoved(const QPoint& pos)
{
    const long long now = _imp->hoverClock.elapsed();
    // A release that went to a menu or another window never resumed it.
    if (_imp->hoverThrottle.isSuspended() && (_imp->handle == SceneGizmo::kNoHandle) && !_imp->handleEndOwed) {
        scheduleHover(_imp->hoverThrottle.resume(pos.x(), pos.y(), now));

        return;
    }
    scheduleHover(_imp->hoverThrottle.moved(pos.x(), pos.y(), now));
}

void
SceneViewport::scheduleHover(int delayMs)
{
    if (delayMs < 0) {
        return;
    }
    if (!_imp->hoverTimer->isActive() || (_imp->hoverTimer->remainingTime() > delayMs)) {
        _imp->hoverTimer->start(delayMs);
    }
}

void
SceneViewport::clearHover(bool suspend)
{
    if (suspend) {
        _imp->hoverThrottle.suspend();
        _imp->hoverTimer->stop();
    }
    if (_imp->renderer.hasHoverHighlight()) {
        _imp->renderer.setHoverHighlight(SceneHoverShape(), std::string());
        update();
    }
    if (!_imp->hoverText.isEmpty()) {
        _imp->hoverText.clear();
        setProperty("natronSceneHover", _imp->hoverText);
    }
}

void
SceneViewport::pickHover()
{
    const long long now = _imp->hoverClock.elapsed();
    if (!_imp->hoverThrottle.isOwed()) {
        return;
    }
    if (!_imp->hoverThrottle.due(now)) {
        scheduleHover(_imp->hoverThrottle.retryDelay(now));

        return;
    }
    // A press or a drag owns the pointer until its release.
    if ((_imp->button != Qt::NoButton) || (_imp->handle != SceneGizmo::kNoHandle) || _imp->handleEndOwed) {
        clearHover(true);

        return;
    }
    // Clicks waiting go first, and a wheel move is still being written.
    if (!_imp->deferredSelections.empty() || _imp->cameraLock.active || !isVisible()) {
        scheduleHover(_imp->hoverThrottle.retryDelay(now));

        return;
    }
    const QPoint pos(_imp->hoverThrottle.x(), _imp->hoverThrottle.y());
    bool busy = false;
    SceneHoverShape shape;
    std::string prim;
    QString text;
    const qreal dpr = devicePixelRatio();
    const GfVec2d pixel = Implementation::toPixel(this, pos);
    // A press there drags the handle, so the handle is what it would pick.
    const bool onHandle = _imp->renderer.hitTestTransformHandles(pixel[0], pixel[1], int(width() * dpr), int(height() * dpr), &busy) != SceneGizmo::kNoHandle;
    if (!busy && !onHandle) {
        if (componentsPickable()) {
            const GeoComponentSelection picked = pickComponentsAt(pos, &busy);
            const std::shared_ptr<const GeoUsdConvert> convert = _imp->geoDisplay->componentConvert();
            if (!busy && !picked.empty() && convert && convert->detail()) {
                shape = sceneHoverShape(*convert->detail(), picked);
                text = QString::fromStdString(componentSelectionPattern(*convert->detail(), picked));
            }
        } else {
            const QString path = pickPrimAt(pos, &busy);
            if (!busy) {
                prim = path.toStdString();
                text = path;
            }
        }
    }
    if (busy) {
        scheduleHover(_imp->hoverThrottle.retryDelay(now));

        return;
    }
    _imp->hoverThrottle.picked(now, int(_imp->hoverClock.elapsed() - now));
    _imp->renderer.setHoverHighlight(shape, prim);
    if (text != _imp->hoverText) {
        _imp->hoverText = text;
        setProperty("natronSceneHover", text);
    }
    update();
} // SceneViewport::pickHover

void
SceneViewport::leaveEvent(QEvent* e)
{
    clearHover(false);
    _imp->hoverThrottle.left();
    _imp->cursorInside = false;
    if (_imp->geoDisplay->setPointer(false, 0., 0.)) {
        update();
    } else if (_imp->paintHostNode.lock() || (_imp->attribPaint && _imp->attribPaint->target())) {
        updateOverlay();
    }
    QWidget::leaveEvent(e);
}

void
SceneViewport::wheelEvent(QWheelEvent* e)
{
    // X11 turns a vertical wheel horizontal while Alt is held.
    const QPoint angle = e->angleDelta();
    const double steps = ((angle.y() != 0) ? angle.y() : angle.x()) / 120.;

    if (_imp->attribPaint && _imp->attribPaint->wheel(steps, e->modifiers(), _imp->undoHistory.data(), _imp->frame)) {
        e->accept();

        return;
    }
    if ((steps == 0.) || !viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DDollyWheel, mouseBindingModifiers(e->modifiers(), _imp->spaceHeld), Qt::NoButton)) {
        e->ignore();

        return;
    }
    closePaintSession();
    if (navigatesLockedCamera()) {
        // A run of wheel steps is one move, written once the wheel rests; a drag under way owns
        // the move and ends it itself.
        if (_imp->cameraLock.active || beginCameraLock()) {
            moveLockedCamera(Implementation::eDragRoleDolly, QPoint(), std::pow(0.85, steps));
            if (_imp->button == Qt::NoButton) {
                _imp->wheelMoveTimer->start();
            }
        }
        clearHover(false);
        update();
        e->accept();

        return;
    }
    _imp->renderer.dolly(std::pow(0.85, steps));
    endLockOutsideLookThrough();
    clearHover(false);
    update();
    e->accept();
}

bool
SceneViewport::event(QEvent* e)
{
    if ((e->type() == QEvent::MouseButtonPress) || (e->type() == QEvent::TabletPress)) {
        _imp->strokeTiming.pressEventAt = Implementation::StrokeTiming::Clock::now();
    }
    if ((e->type() == QEvent::DynamicPropertyChange) && (static_cast<QDynamicPropertyChangeEvent*>(e)->propertyName() == "natronSceneHoldEngineLifecycleMs")) {
        // Set by GUI tests: another thread holds the engine lifecycle section for that long, or
        // lets it go at 0.
        const int ms = property("natronSceneHoldEngineLifecycleMs").toInt();
        lifecycleHoldForTesting().reset();
        if (ms > 0) {
            lifecycleHoldForTesting().reset(new EngineLifecycle::HoldForTesting(ms));
        }
    }
    switch (e->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Hide:
    case QEvent::ParentChange:
        placeStaleCue();
        break;
    case QEvent::Show:
        ensureView();
        placeStaleCue();
        publishOutOfDate();
        update();
        break;
    default:
        break;
    }
    // The 3D viewer's keys win over the window shortcuts of the viewer tab around it.
    if (e->type() == QEvent::ShortcutOverride) {
        QKeyEvent* k = static_cast<QKeyEvent*>(e);
        if (matchesKeyBinding(kShortcutIDActionViewer3DFrameSelection, k->modifiers(), k->key()) || matchesKeyBinding(kShortcutIDActionViewer3DFrameAll, k->modifiers(), k->key())
            || matchesKeyBinding(kShortcutIDActionViewer3DLockView, k->modifiers(), k->key()) || (viewModeForKey(k->modifiers(), k->key()) >= 0)
            || (drawModeForKey(k->modifiers(), k->key()) >= 0) || matchesKeyBinding(kShortcutIDActionViewer3DShowGrid, k->modifiers(), k->key())
            || matchesKeyBinding(kShortcutIDActionViewer3DShowGuides, k->modifiers(), k->key()) || (isTransformKey(k->modifiers(), k->key()) && offersTransformTool(transformToolForKey(k->modifiers(), k->key())))
            || matchesKeyBinding(kShortcutIDActionViewer3DSetSelectionOnNode, k->modifiers(), k->key())
            || matchesKeyBinding(kShortcutIDActionViewer3DCreateFromSelection, k->modifiers(), k->key()) || drawKeyFor(k->modifiers(), k->key())
            || (pickwalkForKey(k->modifiers(), k->key()) >= 0)
            || (_imp->geometryContext && ((geoPickModeForKey(k->modifiers(), k->key()) >= 0) || (geoSelectionActionForKey(k->modifiers(), k->key()) >= 0)))
            || matchesKeyBinding(kShortcutIDActionViewer3DReselect, k->modifiers(), k->key())
            || matchesKeyBinding(kShortcutIDActionViewer3DPatternSelect, k->modifiers(), k->key())
            || (_imp->reselecting && isReselectKey(k->modifiers(), k->key()))
            || ((k->key() == Qt::Key_Escape) && ((_imp->handle != SceneGizmo::kNoHandle) || (_imp->throughHandle != PaintThroughHandles::eHandleNone)))
            || ((k->key() == Qt::Key_Space) && viewer3DMouseBindingsUseSpace())
            || matchesSnapHoldKey(k->modifiers(), k->key(), (_imp->snapHeld || (_imp->handle != SceneGizmo::kNoHandle))) || matchesKeyBinding(kShortcutIDActionViewer3DToggleSnap, k->modifiers(), k->key())) {
            e->accept();

            return true;
        }
        NodePtr paintNode;
        if (matchesKeyBinding(kShortcutIDActionViewer3DBakePaint, k->modifiers(), k->key()) && _imp->getPaintNode(&paintNode)) {
            e->accept();

            return true;
        }
    }
    // A pen's own events carry its pressure; ignored, they come back as mouse events without it.
    if ((e->type() == QEvent::TabletPress) || (e->type() == QEvent::TabletMove) || (e->type() == QEvent::TabletRelease)) {
        QTabletEvent* t = static_cast<QTabletEvent*>(e);
        _imp->cursorPos = t->position();
        _imp->cursorInside = true;
        if (_imp->attribPaint && _imp->attribPaint->isBusy()) {
            if (e->type() == QEvent::TabletMove) {
                if (_imp->attribPaint->move(t->position(), t->pressure(), paintTimestamp(t), true)) {
                    t->accept();

                    return true;
                }
            } else if (e->type() == QEvent::TabletRelease) {
                _imp->attribPaint->release(_imp->undoHistory.data(), _imp->frame);
                t->accept();

                return true;
            }
        }
        if (e->type() == QEvent::TabletPress) {
            // Accepted here, the press does not come back as a mouse press that would tumble.
            if (!_imp->painting && (_imp->throughHandle == PaintThroughHandles::eHandleNone) && !_imp->handleEndOwed && pressSetsCloneSource(t->position(), t->button(), t->modifiers())) {
                t->accept();

                return true;
            }
            const Qt::KeyboardModifiers modifiers = mouseBindingModifiers(t->modifiers(), _imp->spaceHeld);
            const bool navigationBinding = viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DTumble, modifiers, Qt::LeftButton) || viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DPan, modifiers, Qt::LeftButton)
                || viewer3DMatchesMouseBinding(kShortcutIDMouseViewer3DDolly, modifiers, Qt::LeftButton);
            if (_imp->attribPaint && !_imp->painting && (t->button() == Qt::LeftButton) && !navigationBinding && (_imp->handle == SceneGizmo::kNoHandle)) {
                _imp->attribPaint->followTarget();
                if (_imp->attribPaint->target()
                    && _imp->attribPaint->press(_imp->attribPaintView(this), t->position(), t->pressure(), paintTimestamp(t), _imp->frame, Qt::LeftButton, t->modifiers(), true, _imp->attribPaintDisplayed())) {
                    clearGesture();
                    t->accept();

                    return true;
                }
            }
            // A pen on a paint-through handle is left to come back as a mouse press, which drags it.
            NodePtr paintNode;
            TexturePaintBase* paintEffect = _imp->getPaintNode(&paintNode);
            int throughInput = -1;
            PaintThroughHandles::View throughView;
            PaintThrough::Placement throughPlacement;
            const bool onThroughHandle = paintEffect && (_imp->hitThroughHandle(paintEffect, t->position(), width(), height(), &throughInput, &throughView, &throughPlacement) != PaintThroughHandles::eHandleNone);
            if (!_imp->painting && (t->button() == Qt::LeftButton) && (modifiers == Qt::NoModifier) && !navigationBinding && (_imp->handle == SceneGizmo::kNoHandle)
                && (_imp->throughHandle == PaintThroughHandles::eHandleNone) && !onThroughHandle && beginPaint(t->position(), t->pressure(), paintTimestamp(t))) {
                clearGesture();
                _imp->tabletPainting = true;
                t->accept();

                return true;
            }
        } else if (_imp->tabletPainting) {
            if (e->type() == QEvent::TabletMove) {
                continuePaint(t->position(), t->pressure(), paintTimestamp(t));
            } else {
                endPaint();
            }
            t->accept();

            return true;
        }
    }
    // QWidget::event() spends Tab on moving the focus before keyPressEvent() sees it.
    if (e->type() == QEvent::KeyPress) {
        QKeyEvent* k = static_cast<QKeyEvent*>(e);
        if (matchesKeyBinding(kShortcutIDActionViewer3DCreateFromSelection, k->modifiers(), k->key())) {
            keyPressEvent(k);

            return true;
        }
    }

    return QWidget::event(e);
}

void
SceneViewport::keyPressEvent(QKeyEvent* e)
{
    if ((e->key() == Qt::Key_Control) && !e->isAutoRepeat() && (_imp->handle != SceneGizmo::kNoHandle)) {
        _imp->dragModifiers = e->modifiers() | Qt::ControlModifier;
        if (!_imp->handleEndOwed) {
            dragHandle(_imp->handleLastPos);
        }
    }
    NodePtr paintNode;
    if (matchesKeyBinding(kShortcutIDActionViewer3DBakePaint, e->modifiers(), e->key()) && _imp->getPaintNode(&paintNode)) {
        closePaintSession();
        e->accept();

        return;
    }
    if (_imp->reselecting && isReselectKey(e->modifiers(), e->key())) {
        const bool commit = (e->key() != Qt::Key_Escape);
        if (commit && _imp->selectionActions.commitReselect) {
            _imp->selectionActions.commitReselect(_imp->componentSelection);
        } else if (!commit && _imp->selectionActions.cancelReselect) {
            _imp->selectionActions.cancelReselect();
        } else {
            endReselect();
        }
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DReselect, e->modifiers(), e->key())) {
        if (_imp->selectionActions.reselect) {
            _imp->selectionActions.reselect();
        }
        e->accept();

        return;
    }
    // Whatever the view shows, so that the key never falls through to the viewer's Pause Updates,
    // whose default it shares.
    if (matchesKeyBinding(kShortcutIDActionViewer3DPatternSelect, e->modifiers(), e->key())) {
        openPatternSelect();
        e->accept();

        return;
    }
    if ((e->key() == Qt::Key_Space) && viewer3DMouseBindingsUseSpace()) {
        _imp->spaceHeld = true;
        e->accept();

        return;
    }
    if ((e->key() == Qt::Key_Escape) && (_imp->throughHandle != PaintThroughHandles::eHandleNone)) {
        endPaintThroughDrag(false);
        e->accept();

        return;
    }
    if (matchesSnapHoldKey(e->modifiers(), e->key(), (_imp->snapHeld || (_imp->handle != SceneGizmo::kNoHandle)))) {
        if (!e->isAutoRepeat()) {
            _imp->snapTapViewMode = viewModeForKey(e->modifiers(), e->key());
            _imp->snapHoldUsed = (_imp->handle != SceneGizmo::kNoHandle);
            setSnapHeld(true);
        }
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DToggleSnap, e->modifiers(), e->key())) {
        if (SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr()) {
            setSnap(!settings->getViewer3DSnap());
        }
        e->accept();

        return;
    }
    if ((e->key() == Qt::Key_Escape) && (_imp->handle != SceneGizmo::kNoHandle)) {
        // Drops the drag under way: nothing is written.
        _imp->handleChanged = false;
        endHandleDrag();
        clearGesture();
        e->accept();

        return;
    }
    const int tool = transformToolForKey(e->modifiers(), e->key());
    if ((tool >= 0) && offersTransformTool(tool)) {
        setTransformTool(tool);
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DCycleTool, e->modifiers(), e->key())) {
        cycleTransformTool();
        e->accept();

        return;
    }
    if (const DrawKey* drawKey = drawKeyFor(e->modifiers(), e->key())) {
        if (_imp->drawStates) {
            const QStringList selection = getSelection();
            const bool toParent = drawKey->toParent;
            const SceneDrawStateEnum state = drawKey->state;
            // The rows are found as the edit runs, so the key never waits on an edit under way and
            // acts on the states the edits before it left.
            editDrawStates([selection, toParent, state](SceneDrawStates* states) {
                std::vector<SceneDrawRowEdit> edits;
                for (const std::string& row : drawKeyRows(*states, selection, toParent)) {
                    edits.push_back(SceneDrawRowEdit { SceneDrawRowEdit::eKindSet, row, state });
                }

                return states->editRows(edits);
            });
        }
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DSetSelectionOnNode, e->modifiers(), e->key())) {
        if (_imp->selectionActions.setOnNode) {
            _imp->selectionActions.setOnNode(getSelection());
        }
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DCreateFromSelection, e->modifiers(), e->key())) {
        createFromSelection(getSelection());
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DToggleSpace, e->modifiers(), e->key())) {
        setTransformSpace((_imp->renderer.getTransformSpace() == SceneTransform::eSpaceLocal) ? SceneTransform::eSpaceWorld : SceneTransform::eSpaceLocal);
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DTogglePivot, e->modifiers(), e->key())) {
        setTransformPivot((_imp->renderer.getTransformPivot() == SceneTransform::ePivotCurrentPrim) ? SceneTransform::ePivotSelectionCentre : SceneTransform::ePivotCurrentPrim);
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DTogglePivotMode, e->modifiers(), e->key())) {
        setTransformPivotMode(!_imp->renderer.isTransformPivotMode());
        e->accept();

        return;
    }
    const bool bigger = matchesHandleSizeKey(kShortcutIDActionViewer3DHandleBigger, e->modifiers(), e->key());
    if (bigger || matchesHandleSizeKey(kShortcutIDActionViewer3DHandleSmaller, e->modifiers(), e->key())) {
        const double scale = _imp->renderer.getTransformHandleScale();
        setTransformHandleScale(bigger ? scale * kHandleScaleStep : std::max(kMinHandleScale, scale / kHandleScaleStep));
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DTogglePersistent, e->modifiers(), e->key())) {
        setTransformPersistent(!_imp->renderer.isTransformPersistent());
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DToggleDetach, e->modifiers(), e->key())) {
        setTransformDetached(!_imp->renderer.isTransformDetached());
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DKeyTransform, e->modifiers(), e->key())) {
        keyTransforms();
        e->accept();

        return;
    }
    const int pickwalkStep = pickwalkForKey(e->modifiers(), e->key());
    if (pickwalkStep >= 0) {
        // A busy stage drops the press: the key repeats, and the user sees nothing to wait for.
        pickwalk(PickwalkEnum(pickwalkStep));
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DFrameSelection, e->modifiers(), e->key())) {
        closePaintSession();
        frameSelection();
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DFrameAll, e->modifiers(), e->key())) {
        closePaintSession();
        frameScene();
        e->accept();

        return;
    }
    const int mode = viewModeForKey(e->modifiers(), e->key());
    if (mode >= 0) {
        closePaintSession();
        setViewMode((SceneViewportRenderer::ViewModeEnum)mode);
        e->accept();

        return;
    }
    const int pickMode = _imp->geometryContext ? geoPickModeForKey(e->modifiers(), e->key()) : -1;
    if (pickMode >= 0) {
        setGeoPickMode((GeoComponentEnum)pickMode);
        e->accept();

        return;
    }
    const int selectionAction = _imp->geometryContext ? geoSelectionActionForKey(e->modifiers(), e->key()) : -1;
    if (selectionAction >= 0) {
        runGeoSelectionAction(this, selectionAction);
        e->accept();

        return;
    }
    const int drawMode = drawModeForKey(e->modifiers(), e->key());
    if (drawMode >= 0) {
        setDrawMode((SceneViewportRenderer::DrawModeEnum)drawMode);
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DShowGrid, e->modifiers(), e->key())) {
        setShowGrid(!_imp->renderer.getShowGrid());
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DShowGuides, e->modifiers(), e->key())) {
        setShowGuides(!_imp->renderer.getShowGuides());
        e->accept();

        return;
    }
    if (matchesKeyBinding(kShortcutIDActionViewer3DLockView, e->modifiers(), e->key())) {
        closePaintSession();
        if (navigatesLockedCamera()) {
            setLockView(false);
        } else {
            lockViewToCamera();
        }
        e->accept();

        return;
    }
    // Everything else is the viewer tab's.
    e->ignore();
}

void
SceneViewport::keyReleaseEvent(QKeyEvent* e)
{
    if ((e->key() == Qt::Key_Control) && !e->isAutoRepeat() && (_imp->handle != SceneGizmo::kNoHandle)) {
        _imp->dragModifiers = e->modifiers() & ~Qt::ControlModifier;
        if (!_imp->handleEndOwed) {
            dragHandle(_imp->handleLastPos);
        }
    }
    if ((e->key() == Qt::Key_Space) && _imp->spaceHeld) {
        if (!e->isAutoRepeat()) {
            _imp->spaceHeld = false;
        }
        e->accept();

        return;
    }
    if (_imp->snapHeld && matchesSnapHoldKey(e->modifiers(), e->key(), (_imp->snapHeld || (_imp->handle != SceneGizmo::kNoHandle)))) {
        if (!e->isAutoRepeat()) {
            setSnapHeld(false);
            if (!_imp->snapHoldUsed && (_imp->snapTapViewMode >= 0)) {
                setViewMode((SceneViewportRenderer::ViewModeEnum)_imp->snapTapViewMode);
            }
        }
        e->accept();

        return;
    }
    e->ignore();
}

void
SceneViewport::focusOutEvent(QFocusEvent* e)
{
    // A key release that goes elsewhere never comes back. A mouse release only goes elsewhere
    // with another window or a popup; any other focus loss, such as a closing panel clearing
    // the focus, leaves the press's mouse grab here, so the release still ends the drag.
    const Qt::FocusReason reason = e->reason();
    if ((reason == Qt::ActiveWindowFocusReason) || (reason == Qt::PopupFocusReason)) {
        if (_imp->handle != SceneGizmo::kNoHandle) {
            endHandleDrag();
        }
        clearGesture();
    }
    // A paint stroke ends on any focus loss, its release then starting nothing.
    const bool painting = _imp->painting;
    endPaint();
    bool attribPainting = false;
    if (_imp->attribPaint) {
        attribPainting = _imp->attribPaint->release(_imp->undoHistory.data(), _imp->frame);
    }
    if (painting || attribPainting) {
        clearGesture();
    }
    _imp->spaceHeld = false;
    setSnapHeld(false);
    QWidget::focusOutEvent(e);
}

void
SceneViewport::contextMenuEvent(QContextMenuEvent* e)
{
    // A right press bound to a gesture is that gesture's.
    if ((e->reason() == QContextMenuEvent::Mouse) && (_imp->button != Qt::NoButton)) {
        e->accept();

        return;
    }
    showContextMenu(e->globalPos());
    e->accept();
}

namespace {

// Deletes what an earlier fill left in menu, its action groups included.
void
resetMenu(QMenu* menu)
{
    const QList<QActionGroup*> groups = menu->findChildren<QActionGroup*>(QString(), Qt::FindDirectChildrenOnly);
    menu->clear();
    qDeleteAll(groups);
}

} // anonymous namespace

void
SceneViewport::createDisplayActions()
{
    QActionGroup* tools = new QActionGroup(this);
    for (const TransformToolEntry& entry : kTransformTools) {
        QAction* action = new QAction(shortcutText(entry.label), this);
        action->setObjectName(QString::fromUtf8(entry.name));
        action->setCheckable(true);
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setActionGroup(tools);
        const int tool = entry.tool;
        QObject::connect(action, &QAction::triggered, this, [this, tool]() {
            setTransformTool(tool);
            // A tool change refused mid-drag publishes nothing, and must not leave the action checked.
            syncDisplayActions();
        });
        _imp->transformToolActions.push_back(action);
    }

    QActionGroup* spaces = new QActionGroup(this);
    for (const TransformChoiceEntry& entry : kTransformSpaces) {
        QAction* action = new QAction(tr(entry.label), this);
        action->setObjectName(QString::fromUtf8(entry.name));
        action->setCheckable(true);
        action->setActionGroup(spaces);
        const int space = entry.value;
        QObject::connect(action, &QAction::triggered, this, [this, space]() {
            setTransformSpace(space);
            syncDisplayActions();
        });
        _imp->transformSpaceActions.push_back(action);
    }
    QActionGroup* pivots = new QActionGroup(this);
    for (const TransformChoiceEntry& entry : kTransformPivots) {
        QAction* action = new QAction(tr(entry.label), this);
        action->setObjectName(QString::fromUtf8(entry.name));
        action->setCheckable(true);
        action->setActionGroup(pivots);
        const int pivot = entry.value;
        QObject::connect(action, &QAction::triggered, this, [this, pivot]() {
            setTransformPivot(pivot);
            syncDisplayActions();
        });
        _imp->transformPivotActions.push_back(action);
    }
    for (const TransformOptionEntry& entry : kTransformOptions) {
        QAction* action = new QAction(shortcutText(entry.label), this);
        action->setObjectName(QString::fromUtf8(entry.name));
        action->setCheckable(true);
        action->setShortcutContext(Qt::WidgetShortcut);
        const TransformOptionEnum option = entry.option;
        QObject::connect(action, &QAction::triggered, this, [this, option](bool on) {
            setTransformOption(this, option, on);
            syncDisplayActions();
        });
        _imp->transformOptionActions.push_back(action);
    }

    QActionGroup* modes = new QActionGroup(this);
    for (const DrawModeEntry& item : kDrawModes) {
        QAction* action = new QAction(shortcutText(item.label), this);
        action->setObjectName(QString::fromUtf8(item.name));
        action->setCheckable(true);
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setActionGroup(modes);
        const SceneViewportRenderer::DrawModeEnum mode = item.mode;
        QObject::connect(action, &QAction::triggered, this, [this, mode]() {
            setDrawMode(mode);
            syncDisplayActions();
        });
        _imp->drawModeActions.push_back(action);
    }

    const struct
    {
        const char* name;
        QString label;
    } purposeItems[] = {
        { "proxy", tr("Proxy") },
        { "render", tr("Render") },
        { "guide", tr("Guide") },
    };
    for (const auto& item : purposeItems) {
        QAction* action = new QAction(item.label, this);
        action->setObjectName(QString::fromUtf8(item.name));
        action->setCheckable(true);
        _imp->purposeActions.push_back(action);
    }
    for (QAction* action : _imp->purposeActions) {
        QObject::connect(action, &QAction::toggled, this, [this]() {
            const QList<QAction*>& shown = _imp->purposeActions;
            setShowPurposes(shown[0]->isChecked(), shown[1]->isChecked(), shown[2]->isChecked());
            syncDisplayActions();
        });
    }

    QActionGroup* lightingModes = new QActionGroup(this);
    for (const LightingModeEntry& entry : kLightingModes) {
        QAction* action = new QAction(tr(entry.label), this);
        action->setObjectName(QString::fromUtf8(entry.name));
        action->setCheckable(true);
        action->setActionGroup(lightingModes);
        const SceneViewportRenderer::LightingModeEnum mode = entry.mode;
        QObject::connect(action, &QAction::triggered, this, [this, mode]() {
            setLightingMode(mode);
            syncDisplayActions();
        });
        _imp->lightingActions.push_back(action);
    }

    _imp->showGridAction = new QAction(shortcutText(kShortcutDescActionViewer3DShowGrid), this);
    _imp->showGridAction->setObjectName(QString::fromUtf8("showGrid"));
    _imp->showGridAction->setCheckable(true);
    _imp->showGridAction->setShortcutContext(Qt::WidgetShortcut);
    QObject::connect(_imp->showGridAction, &QAction::toggled, this, [this](bool show) {
        setShowGrid(show);
        syncDisplayActions();
    });

    QAction* snap = new QAction(tr("Snapping"), this);
    snap->setObjectName(QString::fromUtf8("snap"));
    snap->setCheckable(true);
    snap->setShortcutContext(Qt::WidgetShortcut);
    QObject::connect(snap, &QAction::triggered, this, [this](bool on) {
        setSnap(on);
        syncDisplayActions();
    });
    _imp->snapActions.push_back(snap);
    QActionGroup* snapModes = new QActionGroup(this);
    const struct
    {
        Settings::Viewer3DSnapModeEnum mode;
        const char* name;
        QString label;
    } snapModeItems[] = {
        { Settings::eViewer3DSnapModeGrid, "snapGrid", tr("Grid") },
        { Settings::eViewer3DSnapModeIncrements, "snapIncrements", tr("Increments") },
    };
    for (const auto& item : snapModeItems) {
        QAction* action = new QAction(item.label, this);
        action->setObjectName(QString::fromUtf8(item.name));
        action->setCheckable(true);
        action->setActionGroup(snapModes);
        const Settings::Viewer3DSnapModeEnum mode = item.mode;
        QObject::connect(action, &QAction::triggered, this, [this, mode]() {
            setSnapMode((int)mode);
            syncDisplayActions();
        });
        _imp->snapActions.push_back(action);
    }
    refreshActionShortcuts();
} // createDisplayActions

void
SceneViewport::refreshActionShortcuts()
{
    for (int i = 0; i < _imp->transformToolActions.size(); ++i) {
        _imp->transformToolActions[i]->setShortcut(keySequenceOf(kTransformTools[i].actionID));
    }
    for (int i = 0; i < _imp->transformOptionActions.size(); ++i) {
        _imp->transformOptionActions[i]->setShortcut(keySequenceOf(kTransformOptions[i].actionID));
    }
    for (int i = 0; i < _imp->drawModeActions.size(); ++i) {
        _imp->drawModeActions[i]->setShortcut(keySequenceOf(kDrawModes[i].actionID));
    }
    if (_imp->showGridAction) {
        _imp->showGridAction->setShortcut(keySequenceOf(kShortcutIDActionViewer3DShowGrid));
    }
    if (!_imp->snapActions.isEmpty()) {
        _imp->snapActions[0]->setShortcut(keySequenceOf(kShortcutIDActionViewer3DToggleSnap));
    }
}

void
SceneViewport::syncTransformChoices()
{
    const bool geo = _imp->renderer.hasGeoHandles() && !_imp->renderer.hasComponentHandles();
    const bool creates = _imp->geoHandleCreates;
    const GeoNodeHandle& handle = _imp->geoHandle;
    // A GeoTransform made on release starts on world axes at the centre of what it moves.
    const bool spaced = creates || geoHandleHasSpace(handle);
    const bool editSpace = bool(_imp->editSpaceKnob());
    for (int i = 0; i < _imp->transformSpaceActions.size(); ++i) {
        const int space = kTransformSpaces[i].value;
        bool enabled = !geo || ((space != SceneTransform::eSpaceParent) && spaced);
        if (editSpace && (space == SceneTransform::eSpaceParent)) {
            enabled = false;
        }
        if (_imp->transformSpaceActions[i]->isEnabled() != enabled) {
            _imp->transformSpaceActions[i]->setEnabled(enabled);
        }
    }
    for (int i = 0; i < _imp->transformPivotActions.size(); ++i) {
        const int pivot = kTransformPivots[i].value;
        bool enabled = true;
        if (geo && creates) {
            enabled = (pivot == SceneTransform::ePivotSelectionCentre);
        } else if (geo) {
            enabled = handle.hasPivot && (pivot != SceneTransform::ePivotCurrentPrim);
        }
        if (_imp->transformPivotActions[i]->isEnabled() != enabled) {
            _imp->transformPivotActions[i]->setEnabled(enabled);
        }
    }
}

void
SceneViewport::syncDisplayActions()
{
    if (!_imp->showGridAction) {
        return;
    }
    const SceneViewportRenderer& renderer = _imp->renderer;
    const auto check = [](QAction* action, bool checked) {
        if (action->isChecked() != checked) {
            const QSignalBlocker blocker(action);
            action->setChecked(checked);
        }
    };
    const NodePtr handleNode = getHandleNode();
    for (int i = 0; i < _imp->transformToolActions.size(); ++i) {
        check(_imp->transformToolActions[i], renderer.getTransformTool() == kTransformTools[i].tool);
        if (kTransformTools[i].tool == SceneTransform::eToolNodeHandle) {
            QAction* action = _imp->transformToolActions[i];
            action->setEnabled(bool(handleNode));
            const NodeHandleTool* handleTool = handleNode ? NodeViewerContext::findHandleTool(handleNode->getPluginID()) : nullptr;
            const QString text = handleTool ? handleTool->label : shortcutText(kTransformTools[i].label);
            if (action->text() != text) {
                action->setText(text);
            }
        }
    }
    for (int i = 0; i < _imp->transformSpaceActions.size(); ++i) {
        check(_imp->transformSpaceActions[i], renderer.getTransformSpace() == kTransformSpaces[i].value);
    }
    for (int i = 0; i < _imp->transformPivotActions.size(); ++i) {
        check(_imp->transformPivotActions[i], renderer.getTransformPivot() == kTransformPivots[i].value);
    }
    syncTransformChoices();
    for (int i = 0; i < _imp->transformOptionActions.size(); ++i) {
        check(_imp->transformOptionActions[i], getTransformOption(renderer, kTransformOptions[i].option));
    }
    for (int i = 0; i < _imp->drawModeActions.size(); ++i) {
        check(_imp->drawModeActions[i], renderer.getDrawMode() == kDrawModes[i].mode);
    }
    check(_imp->purposeActions[0], renderer.getShowProxy());
    check(_imp->purposeActions[1], renderer.getShowRender());
    check(_imp->purposeActions[2], renderer.getShowGuidePurpose());
    for (int i = 0; i < _imp->lightingActions.size(); ++i) {
        check(_imp->lightingActions[i], renderer.getLightingMode() == kLightingModes[i].mode);
    }
    check(_imp->showGridAction, renderer.getShowGrid());
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    const bool snapOn = settings && settings->getViewer3DSnap();
    const int snapMode = settings ? (int)settings->getViewer3DSnapMode() : 0;
    if (_imp->snapActions.size() == 3) {
        check(_imp->snapActions[0], snapOn);
        check(_imp->snapActions[1], snapMode == (int)Settings::eViewer3DSnapModeGrid);
        check(_imp->snapActions[2], snapMode == (int)Settings::eViewer3DSnapModeIncrements);
    }

    const QString snapshot = QStringList {
        QString::number(renderer.getDrawMode()),
        QString::number(renderer.getShowGrid()),
        QString::number(renderer.getShowProxy()),
        QString::number(renderer.getShowRender()),
        QString::number(renderer.getShowGuidePurpose()),
        QString::number(renderer.getLightingMode()),
        QString::number(renderer.getTransformTool()),
        QString::number(renderer.getTransformSpace()),
        QString::number(renderer.getTransformPivot()),
        QString::number(renderer.isTransformPivotMode()),
        QString::number(renderer.isTransformPersistent()),
        QString::number(renderer.isTransformDetached()),
        QString::fromStdString(renderer.getRendererId()),
        QString::fromStdString(renderer.getActiveRendererId()),
        QString::fromStdString(renderer.getLookThroughCamera()),
        QString::number(renderer.getViewMode()),
        QString::number(_imp->lockView),
        QString::number(renderer.getClipPlanes().automatic),
        QString::number(quintptr(handleNode.get())),
        QString::number(snapOn),
        QString::number(snapMode),
    }
                                 .join(QLatin1Char('\n'));
    if (snapshot == _imp->displaySnapshot) {
        return;
    }
    _imp->displaySnapshot = snapshot;
    Q_EMIT displayStateChanged();
} // syncDisplayActions

const QList<QAction*>&
SceneViewport::getTransformToolActions() const
{
    return _imp->transformToolActions;
}

const QList<QAction*>&
SceneViewport::getTransformSpaceActions() const
{
    return _imp->transformSpaceActions;
}

const QList<QAction*>&
SceneViewport::getTransformPivotActions() const
{
    return _imp->transformPivotActions;
}

const QList<QAction*>&
SceneViewport::getTransformOptionActions() const
{
    return _imp->transformOptionActions;
}

const QList<QAction*>&
SceneViewport::getSnapActions() const
{
    return _imp->snapActions;
}

void
SceneViewport::setSnap(bool snap)
{
    if (SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr()) {
        if (settings->getViewer3DSnap() != snap) {
            settings->setViewer3DSnap(snap);
        }
    }
    publishSnapState();
    syncDisplayActions();
}

void
SceneViewport::setSnapMode(int mode)
{
    if (SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr()) {
        const Settings::Viewer3DSnapModeEnum snapMode = (mode == (int)Settings::eViewer3DSnapModeIncrements) ? Settings::eViewer3DSnapModeIncrements : Settings::eViewer3DSnapModeGrid;
        if (settings->getViewer3DSnapMode() != snapMode) {
            settings->setViewer3DSnapMode(snapMode);
        }
    }
    publishSnapState();
    syncDisplayActions();
}

bool
SceneViewport::isSnapping() const
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    return settings && (settings->getViewer3DSnap() != _imp->snapHeld);
}

void
SceneViewport::setSnapHeld(bool held)
{
    if (_imp->snapHeld == held) {
        return;
    }
    _imp->snapHeld = held;
    // The drag under way snaps the other way at once, not at the next move.
    if (_imp->handle != SceneGizmo::kNoHandle) {
        _imp->snapHoldUsed = true;
        if (!_imp->handleEndOwed) {
            dragHandle(_imp->handleLastPos);
        }
    }
    publishSnapState();
}

void
SceneViewport::publishSnapState()
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    const bool increments = settings && (settings->getViewer3DSnapMode() == Settings::eViewer3DSnapModeIncrements);

    setProperty("natronSceneSnap", isSnapping());
    setProperty("natronSceneSnapHeld", _imp->snapHeld);
    setProperty("natronSceneSnapMode", QString::fromUtf8(increments ? "increments" : "grid"));
}

const QList<QAction*>&
SceneViewport::getDrawModeActions() const
{
    return _imp->drawModeActions;
}

const QList<QAction*>&
SceneViewport::getPurposeActions() const
{
    return _imp->purposeActions;
}

const QList<QAction*>&
SceneViewport::getLightingActions() const
{
    return _imp->lightingActions;
}

QAction*
SceneViewport::getShowGridAction() const
{
    return _imp->showGridAction;
}

void
SceneViewport::setContextMenuExtender(const std::function<void(QMenu*)>& extend)
{
    _imp->contextMenuExtender = extend;
}

void
SceneViewport::populateRendererMenu(QMenu* renderers)
{
    resetMenu(renderers);
    QActionGroup* rendererGroup = new QActionGroup(renderers);
    const std::string& rendererId = _imp->renderer.getRendererId();
    {
        QAction* action = renderers->addAction(tr("Scene Default"));
        action->setCheckable(true);
        action->setChecked(rendererId == kRenderDelegateSceneDefaultId);
        action->setActionGroup(rendererGroup);
        action->setToolTip(tr("Renders with the renderer the scene's active render settings prim names, "
                              "Storm without one, and with that prim's settings for it."));
        QObject::connect(action, &QAction::triggered, this, [this]() {
            setRendererId(QString::fromUtf8(kRenderDelegateSceneDefaultId));
        });
        renderers->addSeparator();
    }
    for (const RenderDelegates::Delegate& delegate : RenderDelegates::list()) {
        QString label = QString::fromStdString(delegate.displayName);
        if (!delegate.available) {
            label = tr("%1 (unavailable)").arg(label);
        }
        QAction* action = renderers->addAction(label);
        action->setCheckable(true);
        action->setChecked(rendererId == delegate.id);
        action->setActionGroup(rendererGroup);
        if (!delegate.available) {
            action->setToolTip(QString::fromStdString(delegate.error));
        }
        const QString id = QString::fromStdString(delegate.id);
        QObject::connect(action, &QAction::triggered, this, [this, id]() {
            setRendererId(id);
        });
    }
} // populateRendererMenu

void
SceneViewport::populateLookThroughMenu(QMenu* lookThrough)
{
    resetMenu(lookThrough);
    QActionGroup* cameras = new QActionGroup(lookThrough);
    std::vector<std::string> paths = _imp->renderer.getStageCameraPaths();
    std::string renderCamera;
    if (!_imp->renderCameraPath.isEmpty()) {
        const std::string candidate = _imp->renderCameraPath.toStdString();
        if (std::find(paths.begin(), paths.end(), candidate) != paths.end()) {
            renderCamera = candidate;
            paths.erase(std::find(paths.begin(), paths.end(), candidate));
        }
    }
    const bool hasRenderCamera = !renderCamera.empty();
    paths.insert(paths.begin(), std::string());
    if (hasRenderCamera) {
        paths.insert(paths.begin(), renderCamera);
    }
    for (const std::string& path : paths) {
        QString label = path.empty() ? tr("Free Camera") : QString::fromStdString(path);
        if (hasRenderCamera && (path == renderCamera)) {
            label = tr("Render Camera (%1)").arg(label);
        }
        QAction* action = lookThrough->addAction(label);
        action->setCheckable(true);
        action->setChecked(_imp->renderer.getLookThroughCamera() == path);
        action->setActionGroup(cameras);
        const QString qpath = QString::fromStdString(path);
        QObject::connect(action, &QAction::triggered, this, [this, qpath]() {
            setLookThroughCamera(qpath);
        });
    }
    // Looking through a camera and locking to it in one pick.
    if (paths.size() > 1) {
        lookThrough->addSeparator();
    }
    for (const std::string& path : paths) {
        if (path.empty()) {
            continue;
        }
        const QString qpath = QString::fromStdString(path);
        QAction* action = lookThrough->addAction(tr("Lock to %1").arg(qpath));
        action->setCheckable(true);
        action->setChecked(navigatesLockedCamera() && (_imp->renderer.getLookThroughCamera() == path));
        QObject::connect(action, &QAction::triggered, this, [this, qpath]() {
            lockViewToCamera(qpath);
        });
    }
} // populateLookThroughMenu

void
SceneViewport::populateViewMenu(QMenu* views)
{
    resetMenu(views);
    QActionGroup* viewModes = new QActionGroup(views);
    for (const ViewModeEntry& entry : kViewModes) {
        QAction* action = views->addAction(shortcutText(entry.label));
        action->setCheckable(true);
        action->setChecked(_imp->renderer.getLookThroughCamera().empty() && (_imp->renderer.getViewMode() == entry.mode));
        action->setActionGroup(viewModes);
        action->setShortcut(keySequenceOf(entry.actionID));
        const SceneViewportRenderer::ViewModeEnum mode = entry.mode;
        QObject::connect(action, &QAction::triggered, this, [this, mode]() {
            setViewMode(mode);
        });
    }
}

void
SceneViewport::populateClippingMenu(QMenu* clipping)
{
    resetMenu(clipping);
    // The free camera's clip planes: typing a distance makes them absolute.
    QAction* automaticClip = clipping->addAction(tr("Automatic Clipping"));
    automaticClip->setObjectName(QString::fromUtf8("automaticClipping"));
    automaticClip->setCheckable(true);
    automaticClip->setChecked(_imp->renderer.getClipPlanes().automatic);
    double nearClip = 0., farClip = 0.;
    _imp->renderer.getFreeCameraClipRange(&nearClip, &farClip);
    QDoubleSpinBox* clipBoxes[2] = { nullptr, nullptr };
    const struct
    {
        const char* name;
        QString label;
        double value;
    } clipItems[] = {
        { "nearClip", tr("Near Clip"), nearClip },
        { "farClip", tr("Far Clip"), farClip },
    };
    for (int i = 0; i < 2; ++i) {
        QWidget* row = new QWidget(clipping);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(8, 2, 8, 2);
        layout->addWidget(new QLabel(clipItems[i].label, row));
        QDoubleSpinBox* box = new QDoubleSpinBox(row);
        box->setObjectName(QString::fromUtf8(clipItems[i].name));
        box->setDecimals(4);
        box->setRange(1e-4, 1e12);
        box->setValue(clipItems[i].value);
        box->setKeyboardTracking(false);
        layout->addWidget(box);
        QWidgetAction* action = new QWidgetAction(clipping);
        action->setDefaultWidget(row);
        clipping->addAction(action);
        clipBoxes[i] = box;
    }
    QDoubleSpinBox* nearBox = clipBoxes[0];
    QDoubleSpinBox* farBox = clipBoxes[1];
    auto applyClip = [this, nearBox, farBox, automaticClip]() {
        SceneViewportRenderer::ClipPlanes planes;
        planes.automatic = false;
        planes.nearClip = nearBox->value();
        planes.farClip = farBox->value();
        {
            const QSignalBlocker blocker(automaticClip);
            automaticClip->setChecked(false);
        }
        setClipPlanes(planes);
    };
    QObject::connect(nearBox, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyClip);
    QObject::connect(farBox, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyClip);
    QObject::connect(automaticClip, &QAction::toggled, this, [this, nearBox, farBox](bool automatic) {
        SceneViewportRenderer::ClipPlanes planes = _imp->renderer.getClipPlanes();
        planes.automatic = automatic;
        if (!automatic) {
            // Absolute planes start where the automatic ones are.
            _imp->renderer.getFreeCameraClipRange(&planes.nearClip, &planes.farClip);
        }
        setClipPlanes(planes);
        double n = 0., f = 0.;
        _imp->renderer.getFreeCameraClipRange(&n, &f);
        const QSignalBlocker nearBlocker(nearBox);
        const QSignalBlocker farBlocker(farBox);
        nearBox->setValue(n);
        farBox->setValue(f);
    });
} // populateClippingMenu

void
SceneViewport::showContextMenu(const QPoint& globalPos)
{
    // The menu takes the release, so no drag may outlive it.
    clearGesture();
    {
        const qreal dpr = devicePixelRatio();
        const GfVec2d pixel = Implementation::toPixel(this, mapFromGlobal(globalPos));
        bool busy = false;
        if (_imp->renderer.hasSelectionHandles(&busy)
            && (_imp->renderer.hitTestTransformHandles(pixel[0], pixel[1], int(width() * dpr), int(height() * dpr), &busy) != SceneGizmo::kNoHandle)) {
            showHandleMenu(globalPos);

            return;
        }
    }
    syncDisplayActions();
    refreshActionShortcuts();
    Menu menu(this);

    menu.addActions(_imp->drawModeActions);

    populateRendererMenu(menu.addMenu(tr("Renderer")));

    menu.addSeparator();
    populateLookThroughMenu(menu.addMenu(tr("Look Through")));
    populateViewMenu(menu.addMenu(tr("View")));

    QAction* lockView = menu.addAction(shortcutText(kShortcutDescActionViewer3DLockView));
    lockView->setCheckable(true);
    lockView->setChecked(navigatesLockedCamera());
    lockView->setShortcut(keySequenceOf(kShortcutIDActionViewer3DLockView));
    QObject::connect(lockView, &QAction::toggled, this, [this](bool locked) {
        if (locked) {
            lockViewToCamera();
        } else {
            setLockView(false);
        }
    });
    QAction* createCamera = menu.addAction(tr("Create Camera from View"));
    createCamera->setEnabled(bool(_imp->viewedNodeProvider) && _imp->renderer.hasScene());
    QObject::connect(createCamera, &QAction::triggered, this, [this]() {
        createCameraFromView();
    });

    menu.addSeparator();
    {
        const QStringList selection = getSelection();
        QAction* setOnNode = menu.addAction(tr(kShortcutDescActionViewer3DSetSelectionOnNode));
        setOnNode->setObjectName(QString::fromUtf8("sceneSetSelectionOnNode"));
        setOnNode->setShortcut(keySequenceOf(kShortcutIDActionViewer3DSetSelectionOnNode));
        const QString blocker = _imp->selectionActions.setOnNodeBlocker ? _imp->selectionActions.setOnNodeBlocker(selection) : QString();
        setOnNode->setEnabled(bool(_imp->selectionActions.setOnNode) && blocker.isEmpty());
        setOnNode->setToolTip(blocker);
        setOnNode->setStatusTip(blocker);
        QObject::connect(setOnNode, &QAction::triggered, this, [this, selection]() {
            if (_imp->selectionActions.setOnNode) {
                _imp->selectionActions.setOnNode(selection);
            }
        });
        QAction* create = menu.addAction(tr(kShortcutDescActionViewer3DCreateFromSelection));
        create->setObjectName(QString::fromUtf8("sceneCreateFromSelection"));
        create->setShortcut(keySequenceOf(kShortcutIDActionViewer3DCreateFromSelection));
        const bool canCreate = _imp->geometryContext ? bool(_imp->selectionActions.createFromComponents) : bool(_imp->selectionActions.createFromSelection);
        create->setEnabled(canCreate && _imp->renderer.hasScene());
        QObject::connect(create, &QAction::triggered, this, [this, selection]() {
            createFromSelection(selection);
        });
    }

    populateClippingMenu(menu.addMenu(tr("Clipping")));

    menu.addSeparator();
    QAction* frameSelected = menu.addAction(tr("Frame Selection"));
    frameSelected->setShortcut(keySequenceOf(kShortcutIDActionViewer3DFrameSelection));
    QObject::connect(frameSelected, &QAction::triggered, this, [this]() {
        frameSelection();
    });
    QAction* frame = menu.addAction(tr("Frame All"));
    frame->setShortcut(keySequenceOf(kShortcutIDActionViewer3DFrameAll));
    QObject::connect(frame, &QAction::triggered, this, [this]() {
        frameScene();
    });

    // The transform widget's tool, frame and origin.
    QMenu* transform = menu.addMenu(tr("Transform"));
    transform->addActions(_imp->transformToolActions);
    transform->addSeparator();
    transform->addActions(_imp->transformSpaceActions);
    transform->addSeparator();
    transform->addActions(_imp->transformPivotActions);
    transform->addSeparator();
    transform->addActions(_imp->transformOptionActions);
    QMenu* snapping = menu.addMenu(tr("Snapping"));
    snapping->addActions(_imp->snapActions.mid(0, 1));
    snapping->addSeparator();
    snapping->addActions(_imp->snapActions.mid(1));

    // The purposes and lights Storm draws with, and the overlays drawn over it.
    QMenu* display = menu.addMenu(tr("Display"));
    QMenu* purposes = display->addMenu(tr("Purposes"));
    purposes->addActions(_imp->purposeActions);
    QMenu* lighting = display->addMenu(tr("Lighting"));
    lighting->addActions(_imp->lightingActions);
    display->addSeparator();
    display->addAction(_imp->showGridAction);
    QAction* guides = display->addAction(shortcutText(kShortcutDescActionViewer3DShowGuides));
    guides->setCheckable(true);
    guides->setChecked(_imp->renderer.getShowGuides());
    guides->setShortcut(keySequenceOf(kShortcutIDActionViewer3DShowGuides));
    QObject::connect(guides, &QAction::toggled, this, [this](bool show) {
        setShowGuides(show);
    });
    if (_imp->budgetNodeProvider) {
        addPolygonBudgetMenu(&menu);
    }

    if (_imp->geometryContext) {
        QMenu* pick = menu.addMenu(tr("Pick"));
        QActionGroup* pickModes = new QActionGroup(pick);
        const char* const pickLabels[] = {
            kShortcutDescActionViewer3DPickObjects,
            kShortcutDescActionViewer3DPickPoints,
            kShortcutDescActionViewer3DPickEdges,
            kShortcutDescActionViewer3DPickPrimitives,
        };
        for (std::size_t i = 0; i < std::size(kGeoPickModes); ++i) {
            const GeoPickModeEntry& entry = kGeoPickModes[i];
            QAction* action = pick->addAction(shortcutText(pickLabels[i]));
            action->setObjectName(QString::fromUtf8(entry.name));
            action->setCheckable(true);
            action->setChecked(_imp->geoPickMode == entry.mode);
            action->setShortcut(keySequenceOf(entry.actionID));
            action->setActionGroup(pickModes);
            const GeoComponentEnum mode = entry.mode;
            QObject::connect(action, &QAction::triggered, this, [this, mode]() {
                setGeoPickMode(mode);
            });
        }
        menu.addSeparator();
        for (std::size_t i = 0; i < std::size(kGeoSelectionActions); ++i) {
            const GeoSelectionActionEntry& entry = kGeoSelectionActions[i];
            QAction* action = menu.addAction(shortcutText(entry.description));
            action->setShortcut(keySequenceOf(entry.actionID));
            action->setEnabled((entry.steps != 0) ? (componentsPickable() && !_imp->componentSelection.empty()) : true);
            const int index = int(i);
            QObject::connect(action, &QAction::triggered, this, [this, index]() {
                runGeoSelectionAction(this, index);
            });
        }
    }

    if (_imp->contextMenuExtender) {
        _imp->contextMenuExtender(&menu);
    }

    menu.exec(globalPos);
    clearGesture();
} // showContextMenu

void
SceneViewport::showHandleMenu(const QPoint& globalPos)
{
    syncDisplayActions();
    refreshActionShortcuts();
    Menu menu(this);
    menu.setObjectName(QString::fromUtf8("sceneHandleMenu"));

    QMenu* spaces = menu.addMenu(tr("Space"));
    spaces->addActions(_imp->transformSpaceActions);
    QMenu* pivots = menu.addMenu(tr("Pivot"));
    pivots->addActions(_imp->transformPivotActions);
    menu.addSeparator();
    menu.addActions(_imp->transformOptionActions);
    menu.addSeparator();
    QAction* bigger = menu.addAction(shortcutText(kShortcutDescActionViewer3DHandleBigger));
    bigger->setObjectName(QString::fromUtf8("handleBigger"));
    bigger->setShortcut(keySequenceOf(kShortcutIDActionViewer3DHandleBigger));
    QObject::connect(bigger, &QAction::triggered, this, [this]() {
        setTransformHandleScale(_imp->renderer.getTransformHandleScale() * kHandleScaleStep);
    });
    QAction* smaller = menu.addAction(shortcutText(kShortcutDescActionViewer3DHandleSmaller));
    smaller->setObjectName(QString::fromUtf8("handleSmaller"));
    smaller->setShortcut(keySequenceOf(kShortcutIDActionViewer3DHandleSmaller));
    QObject::connect(smaller, &QAction::triggered, this, [this]() {
        setTransformHandleScale(std::max(kMinHandleScale, _imp->renderer.getTransformHandleScale() / kHandleScaleStep));
    });
    menu.addSeparator();
    QAction* key = menu.addAction(shortcutText(kShortcutDescActionViewer3DKeyTransform));
    key->setObjectName(QString::fromUtf8("keyTransform"));
    key->setShortcut(keySequenceOf(kShortcutIDActionViewer3DKeyTransform));
    QObject::connect(key, &QAction::triggered, this, [this]() {
        keyTransforms();
    });
    menu.exec(globalPos);
}

// A view of the Viewer's knobs: each edit sets a knob, so it undoes like one.
void
SceneViewport::addPolygonBudgetMenu(QMenu* menu)
{
    const NodePtr node = _imp->budgetNodeProvider();

    if (!node) {
        return;
    }
    QMenu* budget = menu->addMenu(tr("Polygon Budget"));
    budget->setObjectName(QString::fromUtf8("polygonBudgetMenu"));
    const struct
    {
        const char* name;
        QString label;
    } toggles[] = {
        { kViewerParamPolygonBudget, tr("Polygon Budget") },
        { kViewerParamCountWholeScene, tr("Count Whole Scene") },
        { kViewerParamLoadBudget, tr("Load Budget") },
    };
    for (const auto& toggle : toggles) {
        QAction* action = budget->addAction(toggle.label);
        action->setObjectName(QString::fromUtf8(toggle.name));
        action->setCheckable(true);
        action->setChecked(viewerKnobNumber(node, toggle.name, 0.) != 0.);
        const char* name = toggle.name;
        const QString label = toggle.label;
        QObject::connect(action, &QAction::toggled, this, [this, name, label](bool on) {
            editPolygonBudgetKnob(name, label, on ? 1. : 0.);
        });
    }
    const auto addRow = [this, budget](const QString& label, QWidget* box) {
        QWidget* row = new QWidget(budget);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(8, 2, 8, 2);
        layout->addWidget(new QLabel(label, row));
        box->setParent(row);
        layout->addWidget(box);
        QWidgetAction* action = new QWidgetAction(budget);
        action->setDefaultWidget(row);
        budget->addAction(action);
    };
    const struct
    {
        const char* name;
        QString label;
    } limits[] = {
        { kViewerParamPolygonLimit, tr("Polygon Limit") },
        { kViewerParamLoadLimit, tr("Load Limit") },
    };
    // Face counts pass 2^31 on heavy scenes; a double counts every face exactly up to 2^53.
    const double largestExactCount = 9007199254740992.;
    for (const auto& limit : limits) {
        QDoubleSpinBox* box = new QDoubleSpinBox;
        box->setObjectName(QString::fromUtf8(limit.name));
        box->setDecimals(0);
        box->setRange(0., largestExactCount);
        box->setGroupSeparatorShown(true);
        box->setValue(viewerKnobNumber(node, limit.name, 0.));
        box->setKeyboardTracking(false);
        addRow(limit.label, box);
        const char* name = limit.name;
        const QString label = limit.label;
        QObject::connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, name, label](double value) {
            editPolygonBudgetKnob(name, label, value);
        });
    }
    const struct
    {
        const char* name;
        QString label;
        double maximum;
    } numbers[] = {
        { kViewerParamCullDistance, tr("Cull Distance"), 1e12 },
        { kViewerParamFractionDistance, tr("Fraction Distance"), 1e12 },
        { kViewerParamFractionPercent, tr("Fraction Percent"), 100. },
    };
    for (const auto& number : numbers) {
        QDoubleSpinBox* box = new QDoubleSpinBox;
        box->setObjectName(QString::fromUtf8(number.name));
        box->setDecimals(3);
        box->setRange(0., number.maximum);
        box->setValue(viewerKnobNumber(node, number.name, 0.));
        box->setKeyboardTracking(false);
        addRow(number.label, box);
        const char* name = number.name;
        const QString label = number.label;
        QObject::connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, name, label](double value) {
            editPolygonBudgetKnob(name, label, value);
        });
    }
    QMenu* budgetBoxSet = budget->addMenu(tr("Budget Boxes"));
    budgetBoxSet->setObjectName(QString::fromUtf8(kViewerParamBudgetBoxes));
    QActionGroup* budgetBoxGroup = new QActionGroup(budgetBoxSet);
    const struct
    {
        const char* name;
        QString label;
        SceneViewportRenderer::BudgetBoxesEnum value;
    } budgetBoxItems[] = {
        { "budgetBoxBoxWire", tr("Box Wire"), SceneViewportRenderer::eBudgetBoxesBoxWire },
        { "budgetBoxBoxShaded", tr("Box Shaded"), SceneViewportRenderer::eBudgetBoxesBoxShaded },
        { "budgetBoxMarker", tr("Marker"), SceneViewportRenderer::eBudgetBoxesMarker },
        { "budgetBoxOff", tr("Off"), SceneViewportRenderer::eBudgetBoxesOff },
    };
    const int current = int(viewerKnobNumber(node, kViewerParamBudgetBoxes, 0.));
    for (const auto& item : budgetBoxItems) {
        QAction* action = budgetBoxSet->addAction(item.label);
        action->setObjectName(QString::fromUtf8(item.name));
        action->setCheckable(true);
        action->setChecked(current == int(item.value));
        action->setActionGroup(budgetBoxGroup);
        const int value = int(item.value);
        QObject::connect(action, &QAction::triggered, this, [this, value]() {
            editPolygonBudgetKnob(kViewerParamBudgetBoxes, tr("Budget Boxes"), value);
        });
    }
} // addPolygonBudgetMenu

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_SceneViewport.cpp"
