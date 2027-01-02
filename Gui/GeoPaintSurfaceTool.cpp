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

#include "Gui/GeoPaintSurfaceTool.h"

#include <algorithm>
#include <cmath>

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QVariant>
#include <QtGui/QGuiApplication>
#include <QtGui/QKeyEvent>
#include <QtGui/QKeySequence>
#include <QtGui/QPainter>
#include <QtGui/QPen>
#include <QtWidgets/QWidget>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

namespace {
const double kPi = 3.14159265358979323846;
const int kBrushSegments = 48;

QString
trTool(const char* text)
{
    return QCoreApplication::translate("GeoPaintSurfaceTool", text);
}

GeoPaintSurface*
surfaceEffect(const NodePtr& node)
{
    return node ? dynamic_cast<GeoPaintSurface*>(node->getEffectInstance().get()) : nullptr;
}

KnobDoublePtr
radiusKnob(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kGeoPaintSurfaceParamRadius)) : KnobDoublePtr();
}

bool
isDisabled(const NodePtr& node)
{
    const KnobBoolPtr knob = node ? node->getDisabledKnob() : KnobBoolPtr();

    return knob && knob->getValue();
}

Qt::KeyboardModifiers
heldModifiers(Qt::KeyboardModifiers modifiers)
{
    return modifiers & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
}

bool
isUndoOrRedo(const QKeyEvent* e)
{
    if (e->matches(QKeySequence::Undo) || e->matches(QKeySequence::Redo)) {
        return true;
    }
    const QKeyCombination combination = e->keyCombination();

    return (combination == QKeyCombination(Qt::ControlModifier, Qt::Key_Z)) || (combination == QKeyCombination(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Z));
}

QPointF
toWidget(const GeoPaintSurfaceTool::ViewState& view,
         double u,
         double v)
{
    return QPointF(u * view.width, (1. - v) * view.height);
}

// Where the view's ray through pos meets plane. False when the ray runs along the plane, meets it
// behind the eye, or the view cannot be cast through.
bool
castOnPlane(const GeoPaintSurfaceTool::ViewState& view,
            const QPointF& pos,
            const GeoPaintSurfacePlane& plane,
            std::array<double, 3>* world)
{
    PXR_NS::GfFrustum frustum;
    if (!view.valid || !geoPaintFrustum(view.camera, &frustum)) {
        return false;
    }
    const double u = pos.x() / std::max(1, view.width);
    const double v = 1. - pos.y() / std::max(1, view.height);
    const PXR_NS::GfRay ray = frustum.ComputeRay(PXR_NS::GfVec2d(2. * u - 1., 2. * v - 1.));
    PXR_NS::GfVec3d direction = ray.GetDirection();
    if (!(direction.Normalize() > 0.) || !(PXR_NS::GfDot(direction, frustum.ComputeViewDirection()) > 0.)) {
        return false;
    }
    const PXR_NS::GfVec3d normal(plane.normal[0], plane.normal[1], plane.normal[2]);
    const double facing = PXR_NS::GfDot(normal, direction);
    // Closer to parallel than this, the hit runs off toward the horizon faster than a pixel.
    if (std::abs(facing) < 1e-4) {
        return false;
    }
    const PXR_NS::GfVec3d origin = ray.GetStartPoint();
    const double t = (plane.offset - PXR_NS::GfDot(normal, origin)) / facing;
    if (!(t > 0.) || !std::isfinite(t)) {
        return false;
    }
    const PXR_NS::GfVec3d hit = origin + t * direction;
    *world = { hit[0], hit[1], hit[2] };

    return std::isfinite(hit[0]) && std::isfinite(hit[1]) && std::isfinite(hit[2]);
}

// Ring, in plane coordinates, as view points. Empty when any of it is at or behind the camera.
std::vector<QPointF>
projectedRing(const GeoPaintSurfaceTool::ViewState& view,
              const GeoPaintProjector& projector,
              const GeoPaintSurfacePlane& plane,
              const GeoPlanarRing& ring)
{
    std::vector<QPointF> points;
    points.reserve(ring.size());
    for (const GeoPlanarPoint& p : ring) {
        const std::array<double, 3> world = plane.toWorld(p);
        double u = 0.;
        double v = 0.;
        if (!projector.project(PXR_NS::GfVec3d(world[0], world[1], world[2]), &u, &v)) {
            return std::vector<QPointF>();
        }
        points.push_back(toWidget(view, u, v));
    }

    return points;
}

QColor
colourOf(const std::array<double, 3>& rgb,
         double alpha)
{
    auto channel = [](double c) { return std::clamp(c, 0., 1.); };

    return QColor::fromRgbF((float)channel(rgb[0]), (float)channel(rgb[1]), (float)channel(rgb[2]), (float)std::clamp(alpha, 0., 1.));
}

void
drawOutlined(QPainter& painter,
             const QColor& colour,
             const std::function<void()>& draw)
{
    painter.setPen(QPen(QColor(0, 0, 0, (int)(160 * colour.alphaF())), 3.));
    draw();
    painter.setPen(QPen(colour, 1.5));
    draw();
}

void
drawShadowedText(QPainter& painter,
                 const QRect& rect,
                 int flags,
                 const QString& text,
                 const QColor& colour)
{
    painter.setPen(QColor(0, 0, 0, 160));
    painter.drawText(rect.translated(1, 1), flags, text);
    painter.setPen(colour);
    painter.drawText(rect, flags, text);
}
} // anon namespace

GeoPaintSurfaceTool::GeoPaintSurfaceTool(QWidget* view)
    : QObject()
    , _view(view)
{
}

GeoPaintSurfaceTool::~GeoPaintSurfaceTool()
{
    _view = nullptr;
    setBlockingUndo(false);
}

void
GeoPaintSurfaceTool::setProvider(const std::function<NodePtr()>& provider)
{
    _provider = provider;
    followTarget();
}

bool
GeoPaintSurfaceTool::followTarget()
{
    const NodePtr node = _provider ? _provider() : NodePtr();
    if (node == _target.lock()) {
        return false;
    }
    setTarget(node);

    return true;
}

NodePtr
GeoPaintSurfaceTool::target() const
{
    return _target.lock();
}

bool
GeoPaintSurfaceTool::isBusy() const
{
    return _gesture != eGestureNone;
}

void
GeoPaintSurfaceTool::setTarget(const NodePtr& node)
{
    endGesture();
    _message.clear();
    _strokes = 0;
    _target = node;
    if (!node) {
        publishInactive();
    }
    if (_view) {
        _view->update();
    }
}

void
GeoPaintSurfaceTool::endGesture()
{
    _gesture = eGestureNone;
    _points.clear();
    _hasLast = false;
    _previewPieces.clear();
    _previewImage = QImage();
    _previewDrawn = 0;
    _previewKey.clear();
    setBlockingUndo(false);
}

void
GeoPaintSurfaceTool::setBlockingUndo(bool block)
{
    if (block == _blockingUndo) {
        return;
    }
    _blockingUndo = block;
    if (QCoreApplication* app = QCoreApplication::instance()) {
        if (block) {
            app->installEventFilter(this);
        } else {
            app->removeEventFilter(this);
        }
    }
}

bool
GeoPaintSurfaceTool::eventFilter(QObject* watched,
                                 QEvent* e)
{
    if (_blockingUndo && ((e->type() == QEvent::ShortcutOverride) || (e->type() == QEvent::KeyPress))) {
        if (isUndoOrRedo(static_cast<const QKeyEvent*>(e))) {
            // Accepting the override makes Qt deliver the key as a key press instead of firing the
            // shortcut; the press is then dropped here.
            e->accept();

            return true;
        }
    }

    return QObject::eventFilter(watched, e);
}

void
GeoPaintSurfaceTool::addStrokePoint(const std::array<double, 3>& world)
{
    _last = world;
    _hasLast = true;
    if (!_points.empty()) {
        const std::array<double, 3>& previous = _points.back();
        const double dx = world[0] - previous[0];
        const double dy = world[1] - previous[1];
        const double dz = world[2] - previous[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) < _radius / 10.) {
            return;
        }
    }
    _points.push_back(world);
    std::vector<GeoPlanarPoint> newest;
    if (_points.size() >= 2) {
        newest.push_back(_plane.toPlane(_points[_points.size() - 2]));
    }
    newest.push_back(_plane.toPlane(_points.back()));
    for (GeoPlanarRing& piece : geoPlanarStrokePieces(newest, _radius, _resolution)) {
        _previewPieces.push_back(std::move(piece));
    }
}

void
GeoPaintSurfaceTool::drawPreviewPieces(const ViewState& view,
                                       const GeoPaintProjector& projector,
                                       const QColor& colour,
                                       std::size_t from)
{
    QPainter painter(&_previewImage);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colour);
    for (std::size_t i = from; i < _previewPieces.size(); ++i) {
        const std::vector<QPointF> ring = projectedRing(view, projector, _plane, _previewPieces[i]);
        if (!ring.empty()) {
            painter.drawPolygon(ring.data(), (int)ring.size());
        }
    }
    _previewDrawn = _previewPieces.size();
}

bool
GeoPaintSurfaceTool::press(const ViewState& view,
                           const QPointF& pos,
                           Qt::MouseButton button,
                           Qt::KeyboardModifiers modifiers)
{
    if (_gesture != eGestureNone) {
        return true;
    }
    const NodePtr node = _target.lock();
    GeoPaintSurface* effect = surfaceEffect(node);
    if (!effect || (button != Qt::LeftButton)) {
        return false;
    }
    const Qt::KeyboardModifiers held = heldModifiers(modifiers);
    _lastPos = pos;
    if (held == (Qt::ControlModifier | Qt::ShiftModifier)) {
        const KnobDoublePtr knob = radiusKnob(node);
        if (!knob) {
            return false;
        }
        _gesture = eGestureResize;
        _resizeStart = knob->getValue();

        return true;
    }
    if ((held != Qt::NoModifier) && (held != Qt::ControlModifier)) {
        return false;
    }
    _erase = (held == Qt::ControlModifier);
    _message.clear();
    std::string error;
    std::array<double, 3> world;
    if (isDisabled(node)) {
        _gesture = eGestureHeld;
        _message = trTool("The node is disabled.");
    } else if (!effect->strokePlane(&_plane, &error)) {
        _gesture = eGestureHeld;
        _message = QString::fromStdString(error);
    } else if (!castOnPlane(view, pos, _plane, &world)) {
        _gesture = eGestureHeld;
    } else {
        _gesture = eGestureStroke;
        _radius = effect->brushRadius();
        _resolution = effect->brushResolution();
        _points.clear();
        addStrokePoint(world);
        setBlockingUndo(true);
    }
    if (_view) {
        _view->update();
    }

    return true;
}

bool
GeoPaintSurfaceTool::move(const ViewState& view,
                          const QPointF& pos)
{
    if (_gesture == eGestureNone) {
        return false;
    }
    if (_gesture == eGestureStroke) {
        std::array<double, 3> world;
        if (castOnPlane(view, pos, _plane, &world)) {
            addStrokePoint(world);
        }
    } else if (_gesture == eGestureResize) {
        if (const KnobDoublePtr knob = radiusKnob(_target.lock())) {
            knob->setValue(_resizeStart * std::exp((pos.x() - _lastPos.x()) * 0.01));
        }
    }
    if (_view) {
        _view->update();
    }

    return true;
}

bool
GeoPaintSurfaceTool::release(UndoHistory* history,
                             double frame)
{
    if (_gesture == eGestureNone) {
        return false;
    }
    const GestureEnum gesture = _gesture;
    std::vector<std::array<double, 3>> points = _points;
    if (_hasLast && (points.empty() || (points.back() != _last))) {
        points.push_back(_last);
    }
    const bool erase = _erase;
    const double resizeStart = _resizeStart;
    endGesture();
    const NodePtr node = _target.lock();
    if (gesture == eGestureStroke) {
        GeoPaintSurface* effect = surfaceEffect(node);
        std::string error;
        if (effect && effect->applyStroke(points, erase, &error)) {
            ++_strokes;
        }
        _message = QString::fromStdString(error);
    } else if (gesture == eGestureResize) {
        const KnobDoublePtr knob = radiusKnob(node);
        if (knob) {
            const double value = knob->getValue();
            if (value != resizeStart) {
                SceneKnobEdit edit = makeSceneKnobEdit(knob, 0, frame, value);
                edit.oldValue = resizeStart;
                applySceneKnobEdits(node, frame, std::vector<SceneKnobEdit>(1, edit), history, trTool("Resize Brush"));
            }
        }
    }
    if (_view) {
        _view->update();
    }

    return true;
}

bool
GeoPaintSurfaceTool::wheel(double steps,
                           Qt::KeyboardModifiers modifiers,
                           UndoHistory* history,
                           double frame)
{
    const NodePtr node = _target.lock();
    const Qt::KeyboardModifiers held = heldModifiers(modifiers);
    if (!surfaceEffect(node) || (_gesture != eGestureNone) || ((held != Qt::NoModifier) && (held != Qt::ShiftModifier))) {
        return false;
    }
    const KnobDoublePtr knob = radiusKnob(node);
    if (!knob || (steps == 0.)) {
        return true;
    }
    const double start = knob->getValue();
    const double value = start * std::pow((held == Qt::ShiftModifier) ? 1.02 : 1.1, steps);
    if (value != start) {
        SceneKnobEdit edit = makeSceneKnobEdit(knob, 0, frame, value);
        edit.oldValue = start;
        applySceneKnobEdits(node, frame, std::vector<SceneKnobEdit>(1, edit), history, trTool("Resize Brush"));
    }
    if (_view) {
        _view->update();
    }

    return true;
}

void
GeoPaintSurfaceTool::publishInactive()
{
    if (!_view) {
        return;
    }
    _view->setProperty("natronGeoPaintSurfaceTarget", QString());
    _view->setProperty("natronGeoPaintSurfaceCursor", QVariant());
    _view->setProperty("natronGeoPaintSurfaceHint", QString());
}

void
GeoPaintSurfaceTool::publishSurface(const NodePtr& node)
{
    GeoPaintSurface* effect = surfaceEffect(node);
    if (!_view || !effect) {
        return;
    }
    GeoPaintSurfaceSummary summary;
    if (!effect->lastSummary(&summary)) {
        summary = GeoPaintSurfaceSummary();
    }
    _view->setProperty("natronGeoPaintSurfaceTarget", QString::fromStdString(node->getScriptName_mt_safe()));
    _view->setProperty("natronGeoPaintSurfacePolygons", summary.polygons);
    _view->setProperty("natronGeoPaintSurfaceHoles", summary.holes);
    _view->setProperty("natronGeoPaintSurfaceArea", summary.area);
    _view->setProperty("natronGeoPaintSurfaceStrokes", _strokes);
    _view->setProperty("natronGeoPaintSurfaceRadius", effect->brushRadius());
    _view->setProperty("natronGeoPaintSurfaceMessage", _message);
}

void
GeoPaintSurfaceTool::drawOverlay(QPainter& painter,
                                 const ViewState& view,
                                 const QPointF& cursor,
                                 bool cursorInside)
{
    const NodePtr node = _target.lock();
    GeoPaintSurface* effect = surfaceEffect(node);
    if (!effect) {
        publishInactive();

        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);

    PXR_NS::GfFrustum frustum;
    const bool projectable = view.valid && geoPaintFrustum(view.camera, &frustum);
    const GeoPaintProjector projector(projectable ? frustum : PXR_NS::GfFrustum());
    const double opacity = effect->brushOpacity();

    if (projectable && (_gesture == eGestureStroke) && !_previewPieces.empty()) {
        const std::array<double, 3> rgb = _erase ? effect->eraseColor() : effect->paintColor();
        const PXR_NS::GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();
        const PXR_NS::GfMatrix4d projection = frustum.ComputeProjectionMatrix();
        std::vector<double> key { (double)view.width, (double)view.height, view.devicePixelRatio, rgb[0], rgb[1], rgb[2] };
        key.insert(key.end(), viewMatrix.data(), viewMatrix.data() + 16);
        key.insert(key.end(), projection.data(), projection.data() + 16);
        if ((key != _previewKey) || _previewImage.isNull()) {
            _previewKey = key;
            const double ratio = std::max(view.devicePixelRatio, 1e-3);
            _previewImage = QImage(std::max(1, (int)std::ceil(view.width * ratio)), std::max(1, (int)std::ceil(view.height * ratio)),
                                   QImage::Format_ARGB32_Premultiplied);
            _previewImage.setDevicePixelRatio(ratio);
            _previewImage.fill(Qt::transparent);
            drawPreviewPieces(view, projector, colourOf(rgb, 1.), 0);
        } else if (_previewDrawn < _previewPieces.size()) {
            drawPreviewPieces(view, projector, colourOf(rgb, 1.), _previewDrawn);
        }
        // The pieces overlap, so they are drawn opaque and faded as one image; faded one by one,
        // their overlaps would show darker.
        painter.save();
        painter.setOpacity(std::clamp(0.5 * opacity, 0., 1.));
        painter.drawImage(QPointF(0., 0.), _previewImage);
        painter.restore();
    }

    QVariantList cursorState;
    GeoPaintSurfacePlane plane = _plane;
    std::string planeError;
    const bool hasPlane = (_gesture == eGestureStroke) || effect->strokePlane(&plane, &planeError);
    std::array<double, 3> centre;
    if (projectable && cursorInside && hasPlane && (_gesture != eGestureResize) && castOnPlane(view, cursor, plane, &centre)) {
        const double radius = (_gesture == eGestureStroke) ? _radius : effect->brushRadius();
        const GeoPlanarPoint at = plane.toPlane(centre);
        GeoPlanarRing circle;
        circle.reserve(kBrushSegments);
        for (int i = 0; i < kBrushSegments; ++i) {
            const double angle = 2. * kPi * i / kBrushSegments;
            circle.push_back({ at[0] + radius * std::cos(angle), at[1] + radius * std::sin(angle) });
        }
        const std::vector<QPointF> outline = projectedRing(view, projector, plane, circle);
        if (!outline.empty()) {
            cursorState = QVariantList() << centre[0] << centre[1] << centre[2];
            const bool erasing = (_gesture == eGestureStroke) ? _erase : (heldModifiers(QGuiApplication::queryKeyboardModifiers()) == Qt::ControlModifier);
            const QColor colour = colourOf(erasing ? effect->eraseColor() : effect->paintColor(), 1.);
            drawOutlined(painter, colour, [&]() { painter.drawPolygon(outline.data(), (int)outline.size()); });
        }
    } else if (_gesture == eGestureResize) {
        drawOutlined(painter, colourOf(effect->paintColor(), 1.), [&]() {
            painter.drawLine(_lastPos + QPointF(-8., 0.), _lastPos + QPointF(8., 0.));
        });
    }

    const QString hint = trTool("Left drag: paint    Ctrl+left drag: erase    Click: disc    "
                                "Wheel or Ctrl+Shift+drag: brush size    Shift+wheel: finer");
    const QRect area = QRect(0, 0, view.width, view.height).adjusted(8, 6, -8, -6);
    drawShadowedText(painter, area, Qt::AlignHCenter | Qt::AlignBottom, hint, QColor(230, 230, 230));
    QString status = trTool("Brush Radius %1").arg(effect->brushRadius(), 0, 'g', 4);
    if (!planeError.empty()) {
        status = QString::fromStdString(planeError);
    }
    drawShadowedText(painter, area, Qt::AlignRight | Qt::AlignTop, status, colourOf(effect->paintColor(), 1.));
    if (!_message.isEmpty()) {
        drawShadowedText(painter, area.adjusted(0, painter.fontMetrics().height() + 2, 0, 0), Qt::AlignRight | Qt::AlignTop, _message, QColor(255, 150, 40));
    }
    painter.restore();

    if (_view) {
        _view->setProperty("natronGeoPaintSurfaceCursor", cursorState.isEmpty() ? QVariant() : QVariant(cursorState));
        _view->setProperty("natronGeoPaintSurfaceHint", hint);
        _view->setProperty("natronGeoPaintSurfacePreview", (int)_previewPieces.size());
    }
    publishSurface(node);
}

NATRON_NAMESPACE_EXIT
