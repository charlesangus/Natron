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

#include <algorithm>
#include <cmath>
#include <limits>

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOverlayPrepare.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/SceneViewport.h"
#include "Gui/ViewerGL.h"

NATRON_NAMESPACE_ENTER

namespace {
// How near a drawn handle, in device pixels, a press must be for the overlay to take it.
const double kSceneHandleRadiusPx = 10.;

// A row-major 4x4 matrix applied to row vectors, as the viewer hands its view projection over.
struct Mat4 {
    double m[16];
};

Mat4
matrixOf(const double m[16])
{
    Mat4 r;
    std::copy(m, m + 16, r.m);

    return r;
}

Mat4
identityMatrix()
{
    Mat4 r = {};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.;

    return r;
}

// Gauss-Jordan with partial pivoting; the identity when m is singular.
Mat4
inverseOf(const Mat4& m)
{
    double a[4][8];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            a[i][j] = m.m[i * 4 + j];
            a[i][4 + j] = (i == j) ? 1. : 0.;
        }
    }
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r) {
            if (std::abs(a[r][c]) > std::abs(a[pivot][c])) {
                pivot = r;
            }
        }
        if (a[pivot][c] == 0.) {
            return identityMatrix();
        }
        for (int j = 0; j < 8; ++j) {
            std::swap(a[c][j], a[pivot][j]);
        }
        const double d = a[c][c];
        for (int j = 0; j < 8; ++j) {
            a[c][j] /= d;
        }
        for (int r = 0; r < 4; ++r) {
            if (r == c) {
                continue;
            }
            const double f = a[r][c];
            for (int j = 0; j < 8; ++j) {
                a[r][j] -= f * a[c][j];
            }
        }
    }
    Mat4 r;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i * 4 + j] = a[i][4 + j];
        }
    }

    return r;
}

// The row vector (x, y, z, 1) times m, before any divide by w.
void
transformRow(const Mat4& m,
             double x,
             double y,
             double z,
             double out[4])
{
    for (int j = 0; j < 4; ++j) {
        out[j] = x * m.m[j] + y * m.m[4 + j] + z * m.m[8 + j] + m.m[12 + j];
    }
}

// The device pixel of world point p in a width x height view drawn with viewProjection.
bool
projectToPixel(const Mat4& viewProjection,
               int width,
               int height,
               const OverlayPointMap::SurfacePoint& p,
               double* x,
               double* y)
{
    double clip[4];
    transformRow(viewProjection, p.x, p.y, p.z, clip);
    if (!(clip[3] > 0.)) {
        return false;
    }
    *x = (clip[0] / clip[3] + 1.) * 0.5 * width;
    *y = (1. - clip[1] / clip[3]) * 0.5 * height;

    return true;
}

// The world ray under the device pixel (x, y), from the near plane on.
OverlayPointMap::SurfaceRay
pickRay(const SceneOverlayPenEvent& event)
{
    const Mat4 inverse = inverseOf(matrixOf(event.viewProjection));
    const double ndcX = 2. * event.x / std::max(1, event.width) - 1.;
    const double ndcY = 1. - 2. * event.y / std::max(1, event.height);
    double nearPoint[4];
    double farPoint[4];
    transformRow(inverse, ndcX, ndcY, -1., nearPoint);
    transformRow(inverse, ndcX, ndcY, 1., farPoint);
    OverlayPointMap::SurfaceRay ray;
    for (int i = 0; i < 3; ++i) {
        const double n = nearPoint[i] / nearPoint[3];
        const double f = farPoint[i] / farPoint[3];
        ray.origin[i] = n;
        ray.dir[i] = f - n;
    }

    return ray;
}

/**
 * The overlay units one screen pixel spans at overlay point p on its nearest surface: the inverse of
 * how far a unit step along each axis moves its image on screen.
 */
bool
pixelScaleAt(const OverlayPointMap::PreparedSurfacePath& path,
             const Point& p,
             const Mat4& viewProjection,
             int width,
             int height,
             double* scaleX,
             double* scaleY)
{
    std::vector<OverlayPointMap::SurfacePoint> base;
    double bx = 0., by = 0.;
    if (!OverlayPointMap::isUsable(path.mapToSurface(p, &base)) || base.empty() || !projectToPixel(viewProjection, width, height, base.front(), &bx, &by)) {
        return false;
    }
    double scales[2] = { 0., 0. };
    for (int axis = 0; axis < 2; ++axis) {
        Point q = p;
        (axis == 0 ? q.x : q.y) += 1.;
        std::vector<OverlayPointMap::SurfacePoint> hits;
        if (!OverlayPointMap::isUsable(path.mapToSurface(q, &hits)) || hits.empty()) {
            return false;
        }
        // The step's image on the surface base is on, not on another the projection reaches.
        const OverlayPointMap::SurfacePoint* nearest = &hits.front();
        double best = std::numeric_limits<double>::infinity();
        for (const OverlayPointMap::SurfacePoint& hit : hits) {
            const double d = std::hypot(std::hypot(hit.x - base.front().x, hit.y - base.front().y), hit.z - base.front().z);
            if (d < best) {
                best = d;
                nearest = &hit;
            }
        }
        double qx = 0., qy = 0.;
        if (!projectToPixel(viewProjection, width, height, *nearest, &qx, &qy)) {
            return false;
        }
        const double pixels = std::hypot(qx - bx, qy - by);
        if (!(pixels > 0.)) {
            return false;
        }
        scales[axis] = 1. / pixels;
    }
    *scaleX = scales[0];
    *scaleY = scales[1];

    return true;
}

float
channelOf(const OverlayColor& color,
          const OverlayDrawState& state,
          int channel)
{
    if (channel == 3) {
        return color.a;
    }
    if (color.nodeColor) {
        return (channel == 0) ? state.nodeR : ((channel == 1) ? state.nodeG : state.nodeB);
    }

    return (channel == 0) ? color.r : ((channel == 1) ? color.g : color.b);
}
} // anonymous namespace

void
ViewerTab::refreshSceneOverlays()
{
    SceneViewport* viewport = _imp->sceneViewport;
    if (!viewport) {
        return;
    }
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    const bool shown = isShowingScene() && app && !app->isClosing() && !app->isShowingDialog() && !isFileDialogViewer();
    // Gathering draws the overlays, with raw GL besides their lists, so it needs the viewer's context.
    ViewerGL* gl = _imp->viewer;
    for (auto& entry : _imp->sceneOverlays) {
        entry.second.used = false;
    }
    if (shown && gl && gl->isValid()) {
        const double time = app->getTimeLine()->currentFrame();
        const ViewIdx view = getCurrentView();
        double viewProjection[16];
        int width = 0, height = 0;
        const bool hasView = viewport->getRenderer().getDrawnView(viewProjection, &width, &height);
        const Mat4 drawn = hasView ? matrixOf(viewProjection) : identityMatrix();
        NodesList nodes;
        getGui()->getNodesEntitledForOverlays(nodes);
        gl->makeCurrent();
        for (NodesList::reverse_iterator it = nodes.rbegin(); it != nodes.rend(); ++it) {
            const NodePtr& node = *it;
            const OverlayPathResult placement = _imp->resolveOverlay(time, view, node);
            EffectInstancePtr effect = node->getEffectInstance();
            if (!effect || !placement.visible || !placement.surface || !placement.surface->render.expired() || _imp->isOverlayHiddenByViewerSlot(node)) {
                continue;
            }
            if (effect->hasOverlay() && !effect->hasOverlayDrawList() && std::dynamic_pointer_cast<OfxEffectInstance>(effect)) {
                continue;
            }
            EffectInstancePtr consumer = placement.surface->consumer.lock();
            NodePtr consumerNode = consumer ? consumer->getNode() : NodePtr();
            if (consumerNode) {
                QObject::connect(consumerNode.get(), SIGNAL(overlayMapChanged()), this, SLOT(refreshSceneOverlays()), Qt::UniqueConnection);
            }
            const OverlayPointMap::PreparedSurfacePathConstPtr path = _imp->surfacePathOf(node, *placement.surface, view);

            // Screen-sized parts of the lists are sized for the scale where the overlay last was.
            gl->clearPixelScaleOverride();
            const auto first = _imp->sceneOverlays.find(std::make_pair(node.get(), 0));
            double scaleX = 1., scaleY = 1.;
            if (path && hasView && (first != _imp->sceneOverlays.end()) && first->second.shown && !first->second.shown->anchors.empty()) {
                const OverlayDrawList::Point& source = first->second.shown->anchors.front().source;
                Point p;
                p.x = source.x;
                p.y = source.y;
                if (pixelScaleAt(*path, p, drawn, width, height, &scaleX, &scaleY)) {
                    gl->setPixelScaleOverride(scaleX, scaleY);
                }
            }
            gl->beginOverlayCollection();
            effect->setCurrentViewportForOverlays_public(gl);
            effect->setDrawingPassiveOverlay(_imp->hasInactiveNodeViewerContext(node));
            {
                HeldOverlayTimeScope heldTime(effect.get(), placement.held, placement.time, view);
                effect->drawOverlay_public(placement.time, RenderScale::identity, view);
            }
            effect->setDrawingPassiveOverlay(false);
            const std::vector<OverlayDrawList> lists = gl->takeCollectedOverlays();
            gl->clearPixelScaleOverride();
            const OverlayDrawState state = effect->getOverlayDrawState();

            const double step = OverlaySurfaceDraw::stepFor(1. / std::max(1e-9, std::min(scaleX, scaleY)), 2.);
            for (std::size_t i = 0; i < lists.size(); ++i) {
                ViewerTabPrivate::SceneOverlayEntry& entry = _imp->sceneOverlays[std::make_pair(node.get(), (int)i)];
                if (entry.node.lock() != node) {
                    entry = ViewerTabPrivate::SceneOverlayEntry();
                    entry.node = node;
                }
                if (!entry.mapper) {
                    entry.mapper.reset(new OverlaySurfaceDraw::Mapper());
                    ViewerTab* tab = this;
                    // Runs on a pool thread; the mapper, which this tab outlives, disarms it when destroyed.
                    entry.mapper->setLandedCallback([tab]() {
                        QMetaObject::invokeMethod(tab, "refreshSceneOverlays", Qt::QueuedConnection);
                    });
                }
                entry.shown = path ? entry.mapper->update(lists[i], path, step) : entry.mapper->mapped();
                entry.pending = !path || entry.mapper->pending();
                entry.state = state;
                entry.used = true;
            }
        }
        gl->doneCurrent();
    }
    for (auto it = _imp->sceneOverlays.begin(); it != _imp->sceneOverlays.end();) {
        if (it->second.used) {
            ++it;
        } else {
            it = _imp->sceneOverlays.erase(it);
        }
    }

    std::vector<const void*> posted;
    std::vector<float> colors;
    bool pending = false;
    for (const auto& entry : _imp->sceneOverlays) {
        pending = pending || entry.second.pending;
        posted.push_back(entry.second.shown.get());
        colors.push_back(entry.second.state.nodeR);
        colors.push_back(entry.second.state.nodeG);
        colors.push_back(entry.second.state.nodeB);
    }
    if ((posted == _imp->sceneOverlaysPosted) && (colors == _imp->sceneOverlayColorsPosted) && (pending == _imp->sceneOverlaysPendingPosted)) {
        return;
    }
    _imp->sceneOverlaysPosted = posted;
    _imp->sceneOverlayColorsPosted = colors;
    _imp->sceneOverlaysPendingPosted = pending;

    std::shared_ptr<SceneSurfaceOverlays> overlays = std::make_shared<SceneSurfaceOverlays>();
    overlays->pending = pending;
    for (const auto& entry : _imp->sceneOverlays) {
        const OverlaySurfaceDraw::MappedConstPtr& mapped = entry.second.shown;
        if (!mapped) {
            continue;
        }
        const OverlayDrawState& state = entry.second.state;
        for (const OverlaySurfaceDraw::WorldLine& line : mapped->lines) {
            SceneSurfaceOverlays::Line drawn;
            const OverlayColor color = line.nearest ? line.color : OverlaySurfaceDraw::faintColor(line.color);
            for (int c = 0; c < 4; ++c) {
                drawn.color[c] = channelOf(color, state, c);
            }
            drawn.width = line.width;
            for (const OverlayPointMap::SurfacePoint& p : line.points) {
                drawn.points.push_back(p.x);
                drawn.points.push_back(p.y);
                drawn.points.push_back(p.z);
            }
            overlays->lines.push_back(std::move(drawn));
        }
        for (const OverlaySurfaceDraw::WorldAnchor& anchor : mapped->anchors) {
            if (anchor.type == OverlayDrawList::ePrimitiveTypeText) {
                continue;
            }
            SceneSurfaceOverlays::Mark mark;
            const OverlayColor color = anchor.nearest ? anchor.color : OverlaySurfaceDraw::faintColor(anchor.color);
            for (int c = 0; c < 4; ++c) {
                mark.color[c] = channelOf(color, state, c);
            }
            mark.point[0] = anchor.point.x;
            mark.point[1] = anchor.point.y;
            mark.point[2] = anchor.point.z;
            mark.size = std::max(anchor.size, (anchor.type == OverlayDrawList::ePrimitiveTypeHandle) ? 5.f : 1.f);
            mark.handle = (anchor.type == OverlayDrawList::ePrimitiveTypeHandle) || (anchor.type == OverlayDrawList::ePrimitiveTypePoints);
            overlays->marks.push_back(mark);
        }
    }
    const bool empty = overlays->lines.empty() && overlays->marks.empty() && !overlays->pending;
    viewport->setSurfaceOverlays(empty ? std::shared_ptr<const SceneSurfaceOverlays>() : overlays);
} // ViewerTab::refreshSceneOverlays

bool
ViewerTab::onSceneOverlayPen(const SceneOverlayPenEvent& event)
{
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    if (!app || app->isClosing() || app->isShowingDialog() || !_imp->viewer) {
        return false;
    }
    const Mat4 viewProjection = matrixOf(event.viewProjection);
    const ViewIdx view = getCurrentView();
    const QPointF viewportPos(event.x, event.y);

    NodePtr node;
    Point handle;
    handle.x = 0.;
    handle.y = 0.;
    if (event.kind == SceneOverlayPenEvent::eKindPress) {
        double best = kSceneHandleRadiusPx;
        for (const auto& entry : _imp->sceneOverlays) {
            NodePtr candidate = entry.second.node.lock();
            if (!candidate || !entry.second.shown || _imp->hasInactiveNodeViewerContext(candidate)) {
                continue;
            }
            for (const OverlaySurfaceDraw::WorldAnchor& anchor : entry.second.shown->anchors) {
                double x = 0., y = 0.;
                if ((anchor.type == OverlayDrawList::ePrimitiveTypeText) || !projectToPixel(viewProjection, event.width, event.height, anchor.point, &x, &y)) {
                    continue;
                }
                const double d = std::hypot(x - event.x, y - event.y);
                if (d <= best) {
                    best = d;
                    node = candidate;
                    handle.x = anchor.source.x;
                    handle.y = anchor.source.y;
                }
            }
        }
        if (!node) {
            return false;
        }
        const double viewerTime = app->getTimeLine()->currentFrame();
        _imp->scenePenPlacement = _imp->resolveOverlay(viewerTime, view, node);
        // A retimed overlay takes no edits, as in the 2D viewer; a held one takes them at the held frame.
        if (!_imp->scenePenPlacement.visible || !_imp->scenePenPlacement.surface || ((_imp->scenePenPlacement.time != viewerTime) && !_imp->scenePenPlacement.held)) {
            return false;
        }
    } else {
        node = _imp->scenePenNode.lock();
        if (!node) {
            return false;
        }
    }
    const OverlayPathResult& placement = _imp->scenePenPlacement;
    const OverlayPointMap::PreparedSurfacePathConstPtr path = _imp->surfacePathOf(node, *placement.surface, view);
    Point mapped = handle;
    // A press lands on the handle picked: a projection reaches several surfaces, and the ray
    // through the pixel inverts to the image point of the nearest, which may be another handle's.
    const bool usable = path && ((event.kind == SceneOverlayPenEvent::eKindPress) || OverlayPointMap::isUsable(path->invertRay(pickRay(event), &mapped)));
    if (usable) {
        _imp->scenePenPosition = QPointF(mapped.x, mapped.y);
        _imp->scenePenHasScale = pixelScaleAt(*path, mapped, viewProjection, event.width, event.height, &_imp->scenePenScaleX, &_imp->scenePenScaleY);
    } else if (event.kind == SceneOverlayPenEvent::eKindPress) {
        return false;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    if (!effect) {
        _imp->scenePenNode.reset();

        return false;
    }
    ViewerGL* gl = _imp->viewer;
    if (_imp->scenePenHasScale) {
        gl->setPixelScaleOverride(_imp->scenePenScaleX, _imp->scenePenScaleY);
    }
    effect->setCurrentViewportForOverlays_public(gl);
    bool took = false;
    {
        HeldOverlayTimeScope heldTime(effect.get(), placement.held, placement.time, view);
        switch (event.kind) {
        case SceneOverlayPenEvent::eKindPress:
            took = effect->onOverlayPenDown_public(placement.time, RenderScale::identity, view, viewportPos, _imp->scenePenPosition, 1., event.timestamp, ePenTypeLMB);
            if (took) {
                _imp->scenePenNode = node;
            }
            break;
        case SceneOverlayPenEvent::eKindMove:
            took = effect->onOverlayPenMotion_public(placement.time, RenderScale::identity, view, viewportPos, _imp->scenePenPosition, 1., event.timestamp);
            break;
        case SceneOverlayPenEvent::eKindRelease:
            took = effect->onOverlayPenUp_public(placement.time, RenderScale::identity, view, viewportPos, _imp->scenePenPosition, 1., event.timestamp);
            _imp->scenePenNode.reset();
            EffectInstance::closeOverlayEditStep();
            break;
        }
    }
    gl->clearPixelScaleOverride();
    refreshSceneOverlays();

    return took || (event.kind != SceneOverlayPenEvent::eKindPress);
} // ViewerTab::onSceneOverlayPen

NATRON_NAMESPACE_EXIT
