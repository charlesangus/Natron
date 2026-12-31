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

#include "Gui/GeoAttribPaintTool.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <QUndoCommand>
#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QVariant>
#include <QtGui/QGuiApplication>
#include <QtGui/QKeyEvent>
#include <QtGui/QKeySequence>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPen>
#include <QtWidgets/QWidget>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaint.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintInteract.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Gui/Gui.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

namespace {
const double kPi = 3.14159265358979323846;
const int kBrushSegments = 48;

QString
trTool(const char* text)
{
    return QCoreApplication::translate("GeoAttribPaintTool", text);
}

GeoAttribPaint*
paintEffect(const NodePtr& node)
{
    return node ? dynamic_cast<GeoAttribPaint*>(node->getEffectInstance().get()) : nullptr;
}

GeoAttribPaintInteract*
interactOf(const NodePtr& node)
{
    GeoAttribPaint* effect = paintEffect(node);

    return effect ? effect->getInteract() : nullptr;
}

template <typename K>
std::shared_ptr<K>
knobOf(const NodePtr& node,
       const char* name)
{
    return node ? std::dynamic_pointer_cast<K>(node->getKnobByName(name)) : std::shared_ptr<K>();
}

int
shapeOf(const NodePtr& node)
{
    const KnobChoicePtr knob = knobOf<KnobChoice>(node, kGeoAttribPaintParamShape);

    return knob ? knob->getValue() : (int)eGeoPaintShapeSurface;
}

double
doubleOf(const NodePtr& node,
         const char* name)
{
    const KnobDoublePtr knob = knobOf<KnobDouble>(node, name);

    return knob ? knob->getValue() : 0.;
}

bool
boolOf(const NodePtr& node,
       const char* name)
{
    const KnobBoolPtr knob = knobOf<KnobBool>(node, name);

    return knob && knob->getValue();
}

bool
isDisabled(const NodePtr& node)
{
    const KnobBoolPtr knob = node ? node->getDisabledKnob() : KnobBoolPtr();

    return knob && knob->getValue();
}

// The knob a brush resize scales: Spray Size for the Screen shape, Radius otherwise.
KnobDoublePtr
brushSizeKnob(const NodePtr& node)
{
    return knobOf<KnobDouble>(node, (shapeOf(node) == (int)eGeoPaintShapeScreen) ? kGeoAttribPaintParamSpraySize : kGeoAttribPaintParamRadius);
}

QString
operationLabel(GeoPaintOperationEnum operation)
{
    switch (operation) {
    case eGeoPaintOperationPaintFG:
        return trTool("Paint FG");
    case eGeoPaintOperationSmooth:
        return trTool("Smooth");
    case eGeoPaintOperationErase:
        return trTool("Erase");
    case eGeoPaintOperationSampleFG:
        return trTool("Sample FG");
    case eGeoPaintOperationPaintBG:
        return trTool("Paint BG");
    case eGeoPaintOperationSampleBG:
        return trTool("Sample BG");
    }

    return QString();
}

QString
attributeOf(const NodePtr& node)
{
    const KnobChoicePtr knob = knobOf<KnobChoice>(node, kGeoAttribPaintParamAttribute);

    return knob ? QString::fromStdString(knob->getActiveEntry().id) : QString();
}

/**
 * @brief A stroke's change of strokeGeometry, and of Bypass Point Cache when the stroke turned it
 * off, already made when the command is pushed, so that the first redo does nothing.
 **/
class PaintStrokeCommand
    : public QUndoCommand {
public:
    PaintStrokeCommand(const NodePtr& node,
                       const std::string& before,
                       const std::string& after,
                       bool bypassTurnedOff,
                       const QString& text)
        : QUndoCommand(text)
        , _node(node)
        , _before(before)
        , _after(after)
        , _bypassTurnedOff(bypassTurnedOff)
    {
    }

    void undo() override
    {
        write(true);
    }

    void redo() override
    {
        if (_firstRedo) {
            _firstRedo = false;

            return;
        }
        write(false);
    }

private:
    void write(bool old)
    {
        const NodePtr node = _node.lock();
        GeoAttribPaint* effect = paintEffect(node);
        if (!effect) {
            return;
        }
        effect->beginChanges();
        if (const KnobStringPtr knob = effect->getStrokeGeometryKnob()) {
            knob->setValue(old ? _before : _after, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, nullptr);
        }
        if (_bypassTurnedOff) {
            if (const KnobBoolPtr bypass = knobOf<KnobBool>(node, kGeoAttribPaintParamBypassPointCache)) {
                bypass->setValue(old, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, nullptr);
            }
        }
        effect->endChanges();
    }

    NodeWPtr _node;
    std::string _before;
    std::string _after;
    bool _bypassTurnedOff;
    bool _firstRedo = true;
};

void
recordStroke(const NodePtr& node,
             const std::string& before,
             const std::string& after,
             bool bypassTurnedOff,
             UndoHistory* history)
{
    if (!node || !history || ((before == after) && !bypassTurnedOff)) {
        return;
    }
    const QString text = trTool("Paint %1 on %2").arg(attributeOf(node), QString::fromStdString(node->getLabel_mt_safe()));
    history->push(new PaintStrokeCommand(node, before, after, bypassTurnedOff, text), UndoScope(UndoScope::holderForNode(node)));
}

bool
isResizeModifiers(Qt::KeyboardModifiers modifiers)
{
    return (modifiers & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier)) == (Qt::ControlModifier | Qt::ShiftModifier);
}

bool
isPaintModifiers(Qt::KeyboardModifiers modifiers)
{
    const Qt::KeyboardModifiers held = modifiers & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);

    return (held == Qt::NoModifier) || (held == Qt::ShiftModifier) || (held == Qt::ControlModifier);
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
toWidget(const GeoAttribPaintTool::ViewState& view,
         double u,
         double v)
{
    return QPointF(u * view.width, (1. - v) * view.height);
}

// The circle of radius around centre in the plane through it facing normal, as view points.
// Empty when any of it is at or behind the camera.
std::vector<QPointF>
projectedCircle(const GeoAttribPaintTool::ViewState& view,
                const GeoPaintProjector& projector,
                const PXR_NS::GfVec3d& centre,
                PXR_NS::GfVec3d normal,
                double radius)
{
    std::vector<QPointF> points;
    if (normal.GetLength() < 1e-12) {
        return points;
    }
    normal.Normalize();
    const PXR_NS::GfVec3d helper = (std::fabs(normal[0]) < 0.9) ? PXR_NS::GfVec3d(1., 0., 0.) : PXR_NS::GfVec3d(0., 1., 0.);
    const PXR_NS::GfVec3d tangent = PXR_NS::GfCross(normal, helper).GetNormalized();
    const PXR_NS::GfVec3d bitangent = PXR_NS::GfCross(normal, tangent);
    points.reserve(kBrushSegments);
    for (int i = 0; i < kBrushSegments; ++i) {
        const double angle = 2. * kPi * i / kBrushSegments;
        const PXR_NS::GfVec3d world = centre + radius * (std::cos(angle) * tangent + std::sin(angle) * bitangent);
        double u = 0.;
        double v = 0.;
        if (!projector.project(world, &u, &v)) {
            return std::vector<QPointF>();
        }
        points.push_back(toWidget(view, u, v));
    }

    return points;
}

void
drawOutlined(QPainter& painter,
             const QColor& colour,
             Qt::PenStyle style,
             const std::function<void()>& draw)
{
    QPen shadow(QColor(0, 0, 0, 160), 3.);
    shadow.setStyle(style);
    painter.setPen(shadow);
    draw();
    QPen pen(colour, 1.5);
    pen.setStyle(style);
    painter.setPen(pen);
    draw();
}
} // anon namespace

GeoAttribPaintTool::GeoAttribPaintTool(QWidget* view)
    : QObject()
    , _view(view)
{
}

GeoAttribPaintTool::~GeoAttribPaintTool()
{
    // The view and its undo history are being destroyed: neither is used again.
    _view = nullptr;
    _history = nullptr;
    setBlockingUndo(false);
    setTarget(NodePtr());
}

void
GeoAttribPaintTool::setUndoHistory(const std::function<UndoHistory*()>& history)
{
    _history = history;
}

void
GeoAttribPaintTool::recordEndedStroke(const NodePtr& node,
                                      UndoHistory* history)
{
    GeoAttribPaintInteract* interact = interactOf(node);
    std::string before;
    std::string after;
    bool bypassTurnedOff = false;
    if (interact && interact->takeEndedStroke(&before, &after, &bypassTurnedOff)) {
        recordStroke(node, before, after, bypassTurnedOff, history ? history : (_history ? _history() : nullptr));
    }
}

void
GeoAttribPaintTool::setProvider(const std::function<NodePtr()>& provider)
{
    _provider = provider;
    followTarget();
}

bool
GeoAttribPaintTool::followTarget()
{
    const NodePtr node = _provider ? _provider() : NodePtr();
    if (node == _target.lock()) {
        return false;
    }
    setTarget(node);

    return true;
}

NodePtr
GeoAttribPaintTool::target() const
{
    return _target.lock();
}

bool
GeoAttribPaintTool::isBusy() const
{
    return _gesture != eGestureNone;
}

bool
GeoAttribPaintTool::isTabletGesture() const
{
    return (_gesture != eGestureNone) && _tablet;
}

void
GeoAttribPaintTool::setTarget(const NodePtr& node)
{
    const NodePtr previous = _target.lock();
    if (previous) {
        if (GeoAttribPaintInteract* interact = interactOf(previous)) {
            if (interact->isPenDown()) {
                interact->endStroke();
            }
            recordEndedStroke(previous, nullptr);
        }
        if (GeoAttribPaint* effect = paintEffect(previous)) {
            effect->setVisualizationActive(false);
        }
    }
    QObject::disconnect(_disabledConnection);
    _disabledConnection = QMetaObject::Connection();
    endGesture();
    _message.clear();
    _target = node;
    if (node) {
        if (GeoAttribPaint* effect = paintEffect(node)) {
            effect->setVisualizationActive(true);
        }
        _disabledConnection = QObject::connect(node.get(), &Node::disabledKnobToggled, this, [this](bool disabled) {
            onDisabledToggled(disabled);
        });
    } else {
        publishInactive();
    }
    if (_view) {
        _view->update();
    }
}

void
GeoAttribPaintTool::onDisabledToggled(bool disabled)
{
    if (!disabled) {
        return;
    }
    const NodePtr node = _target.lock();
    if (GeoAttribPaintInteract* interact = interactOf(node)) {
        if (interact->isPenDown()) {
            interact->endStroke();
        }
        recordEndedStroke(node, nullptr);
    }
    // The button stays held so the rest of the drag starts nothing else.
    if (_gesture != eGestureNone) {
        _gesture = eGestureHeld;
    }
    setBlockingUndo(false);
    if (_view) {
        _view->update();
    }
}

void
GeoAttribPaintTool::endGesture()
{
    _gesture = eGestureNone;
    _button = Qt::NoButton;
    _tablet = false;
    setBlockingUndo(false);
}

void
GeoAttribPaintTool::setBlockingUndo(bool block)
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
GeoAttribPaintTool::eventFilter(QObject* watched,
                                QEvent* e)
{
    if (_blockingUndo && ((e->type() == QEvent::ShortcutOverride) || (e->type() == QEvent::KeyPress))) {
        const QKeyEvent* key = static_cast<const QKeyEvent*>(e);
        if (isUndoOrRedo(key)) {
            // Accepting the override makes Qt deliver the key as a key press instead of firing the
            // shortcut; the press is then dropped here.
            e->accept();

            return true;
        }
    }

    return QObject::eventFilter(watched, e);
}

bool
GeoAttribPaintTool::press(const ViewState& view,
                          const QPointF& pos,
                          double pressure,
                          double timestamp,
                          double time,
                          Qt::MouseButton button,
                          Qt::KeyboardModifiers modifiers,
                          bool tablet,
                          const GeoDetailConstPtr& displayed)
{
    if (_gesture != eGestureNone) {
        return true;
    }
    const NodePtr node = _target.lock();
    GeoAttribPaintInteract* interact = interactOf(node);
    if (!interact || ((button != Qt::LeftButton) && (button != Qt::MiddleButton))) {
        return false;
    }
    if (button == Qt::LeftButton && isResizeModifiers(modifiers)) {
        const KnobDoublePtr knob = brushSizeKnob(node);
        if (!knob) {
            return false;
        }
        _gesture = eGestureResize;
        _button = button;
        _tablet = tablet;
        _lastPos = pos;
        _resizeStart = knob->getValue();

        return true;
    }
    if (!isPaintModifiers(modifiers)) {
        return false;
    }
    _button = button;
    _tablet = tablet;
    _lastPos = pos;
    if (isDisabled(node)) {
        _gesture = eGestureHeld;
        _message = trTool("The node is disabled.");
        if (_view) {
            _view->update();
        }

        return true;
    }
    if (!view.valid) {
        _gesture = eGestureHeld;

        return true;
    }
    if (interact->isPenDown()) {
        interact->endStroke();
    }
    recordEndedStroke(node, nullptr);
    const double u = pos.x() / std::max(1, view.width);
    const double v = 1. - pos.y() / std::max(1, view.height);
    const bool began = interact->penDown(view.camera, view.pixelWidth, view.pixelHeight, u, v, pressure, timestamp, time, button, modifiers, displayed);
    _message = QString::fromStdString(interact->message());
    if (began && interact->isPenDown()) {
        _gesture = eGestureStroke;
        setBlockingUndo(true);
    } else {
        _gesture = eGestureHeld;
    }
    if (_view) {
        _view->update();
    }

    return true;
}

bool
GeoAttribPaintTool::move(const QPointF& pos,
                         double pressure,
                         double timestamp,
                         bool tablet)
{
    if (_gesture == eGestureNone) {
        return false;
    }
    if (tablet != _tablet) {
        return true;
    }
    const NodePtr node = _target.lock();
    switch (_gesture) {
    case eGestureStroke: {
        GeoAttribPaintInteract* interact = interactOf(node);
        if (interact && interact->isPenDown() && _view) {
            const double u = pos.x() / std::max(1, _view->width());
            const double v = 1. - pos.y() / std::max(1, _view->height());
            interact->penMotion(u, v, pressure, timestamp);
        }
        break;
    }
    case eGestureResize: {
        if (GeoAttribPaintInteract* interact = interactOf(node)) {
            interact->resizeBrush(std::exp((pos.x() - _lastPos.x()) * 0.01));
        }
        break;
    }
    case eGestureHeld:
    case eGestureNone:
        break;
    }
    _lastPos = pos;
    if (_view) {
        _view->update();
    }

    return true;
}

bool
GeoAttribPaintTool::release(UndoHistory* history,
                            double frame)
{
    if (_gesture == eGestureNone) {
        return false;
    }
    const GestureEnum gesture = _gesture;
    endGesture();
    const NodePtr node = _target.lock();
    if (gesture == eGestureStroke) {
        GeoAttribPaint* effect = paintEffect(node);
        GeoAttribPaintInteract* interact = effect ? effect->getInteract() : nullptr;
        std::string before;
        std::string after;
        bool bypassTurnedOff = false;
        if (interact && interact->penUp(&before, &after, &bypassTurnedOff)) {
            recordStroke(node, before, after, bypassTurnedOff, history);
        }
    } else if (gesture == eGestureResize) {
        const KnobDoublePtr knob = brushSizeKnob(node);
        if (knob) {
            const double value = knob->getValue();
            if (value != _resizeStart) {
                SceneKnobEdit edit = makeSceneKnobEdit(knob, 0, frame, value);
                edit.oldValue = _resizeStart;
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
GeoAttribPaintTool::wheel(double steps,
                          Qt::KeyboardModifiers modifiers,
                          UndoHistory* history,
                          double frame)
{
    const NodePtr node = _target.lock();
    GeoAttribPaintInteract* interact = interactOf(node);
    if (!interact || !isResizeModifiers(modifiers) || (_gesture != eGestureNone)) {
        return false;
    }
    const KnobDoublePtr knob = brushSizeKnob(node);
    if (!knob || (steps == 0.)) {
        return true;
    }
    const double start = knob->getValue();
    interact->resizeBrush(std::pow(1.1, steps));
    const double value = knob->getValue();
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
GeoAttribPaintTool::publishInactive()
{
    if (!_view) {
        return;
    }
    _view->setProperty("natronGeoAttribPaintTarget", QString());
    _view->setProperty("natronGeoAttribPaintCursor", QVariant());
    _view->setProperty("natronGeoAttribPaintPath", 0);
    _view->setProperty("natronGeoAttribPaintHud", QString());
    _view->setProperty("natronGeoAttribPaintMessage", QString());
}

void
GeoAttribPaintTool::drawOverlay(QPainter& painter,
                                const ViewState& view,
                                const QPointF& cursor,
                                bool cursorInside,
                                const GeoDetailConstPtr& displayed)
{
    const NodePtr node = _target.lock();
    GeoAttribPaint* effect = paintEffect(node);
    GeoAttribPaintInteract* interact = effect ? effect->getInteract() : nullptr;
    if (_view) {
        _view->setProperty("natronGeoAttribPaintTarget", node ? QString::fromStdString(node->getScriptName_mt_safe()) : QString());
    }
    if (!interact) {
        if (_view) {
            _view->setProperty("natronGeoAttribPaintCursor", QVariant());
            _view->setProperty("natronGeoAttribPaintPath", 0);
            _view->setProperty("natronGeoAttribPaintHud", QString());
            _view->setProperty("natronGeoAttribPaintMessage", QString());
        }

        return;
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);

    PXR_NS::GfFrustum frustum;
    const bool projectable = view.valid && geoPaintFrustum(view.camera, &frustum);
    const GeoPaintProjector projector(projectable ? frustum : PXR_NS::GfFrustum());
    const QColor brushColour(255, 214, 64);

    QVariantList cursorState;
    if (cursorInside && view.valid) {
        const double u = cursor.x() / std::max(1, view.width);
        const double v = 1. - cursor.y() / std::max(1, view.height);
        GeoAttribPaintInteract::BrushPreview preview;
        if (interact->brushPreview(view.camera, view.pixelWidth, view.pixelHeight, u, v, displayed, &preview)) {
            const int shape = shapeOf(node);
            const PXR_NS::GfVec3d centre(preview.position[0], preview.position[1], preview.position[2]);
            double drawnRadius = 0.;
            if (shape == (int)eGeoPaintShapeScreen) {
                drawnRadius = preview.radius / std::max(1e-6, view.devicePixelRatio);
                drawOutlined(painter, brushColour, Qt::SolidLine, [&]() {
                    painter.drawEllipse(cursor, drawnRadius, drawnRadius);
                });
            } else if (shape == (int)eGeoPaintShapeFill) {
                const QPointF at = cursor;
                drawOutlined(painter, brushColour, Qt::SolidLine, [&]() {
                    painter.drawLine(at + QPointF(-8., 0.), at + QPointF(8., 0.));
                    painter.drawLine(at + QPointF(0., -8.), at + QPointF(0., 8.));
                });
            } else if (shape == (int)eGeoPaintShapeNearestPoint) {
                if (preview.hasHit && projectable) {
                    double hu = 0.;
                    double hv = 0.;
                    if (projector.project(centre, &hu, &hv)) {
                        const QPointF at = toWidget(view, hu, hv);
                        drawOutlined(painter, brushColour, Qt::SolidLine, [&]() {
                            painter.drawEllipse(at, 4., 4.);
                        });
                    }
                }
            } else if (preview.hasHit && projectable) {
                // Volume reaches every point within the radius, so its outline faces the camera;
                // Surface follows the surface hit.
                PXR_NS::GfVec3d normal(preview.normal[0], preview.normal[1], preview.normal[2]);
                if ((shape == (int)eGeoPaintShapeVolume) || (normal.GetLength() < 1e-12)) {
                    normal = projector.towardCamera(centre);
                }
                const std::vector<QPointF> outer = projectedCircle(view, projector, centre, normal, preview.radius);
                if (!outer.empty()) {
                    drawOutlined(painter, brushColour, Qt::SolidLine, [&]() {
                        painter.drawPolygon(outer.data(), (int)outer.size());
                    });
                    double maxDistance = 0.;
                    double hu = 0.;
                    double hv = 0.;
                    if (projector.project(centre, &hu, &hv)) {
                        const QPointF at = toWidget(view, hu, hv);
                        for (const QPointF& p : outer) {
                            maxDistance = std::max(maxDistance, std::hypot(p.x() - at.x(), p.y() - at.y()));
                        }
                    }
                    drawnRadius = maxDistance;
                }
                const double core = preview.radius * (1. - std::clamp(doubleOf(node, kGeoAttribPaintParamSoftEdge), 0., 1.));
                if (core > 0.) {
                    const std::vector<QPointF> inner = projectedCircle(view, projector, centre, normal, core);
                    if (!inner.empty()) {
                        drawOutlined(painter, brushColour, Qt::DashLine, [&]() {
                            painter.drawPolygon(inner.data(), (int)inner.size());
                        });
                    }
                }
            }
            if (!preview.hasHit && (shape != (int)eGeoPaintShapeScreen)) {
                const QPointF at = cursor;
                drawOutlined(painter, QColor(200, 200, 200), Qt::DotLine, [&]() {
                    painter.drawEllipse(at, 6., 6.);
                });
            }
            cursorState << cursor.x() << cursor.y() << drawnRadius << preview.hasHit;
        }
    }

    int pathPoints = 0;
    if (interact->isPenDown() && projectable && boolOf(node, kGeoAttribPaintParamShowBrushPath)) {
        QPainterPath path;
        for (const GeoPaintSample& sample : interact->openStroke().samples) {
            if (!sample.hasHit) {
                continue;
            }
            double u = 0.;
            double v = 0.;
            if (!projector.project(PXR_NS::GfVec3d(sample.hitPosition[0], sample.hitPosition[1], sample.hitPosition[2]), &u, &v)) {
                continue;
            }
            const QPointF at = toWidget(view, u, v);
            if (pathPoints == 0) {
                path.moveTo(at);
            } else {
                path.lineTo(at);
            }
            ++pathPoints;
        }
        if (pathPoints > 0) {
            drawOutlined(painter, QColor(255, 120, 64), Qt::SolidLine, [&]() {
                painter.drawPath(path);
            });
        }
    }

    const Qt::MouseButton hudButton = (_gesture != eGestureNone) ? _button : Qt::LeftButton;
    const QString hud = trTool("%1  %2").arg(operationLabel(interact->operationFor(hudButton, QGuiApplication::queryKeyboardModifiers())), attributeOf(node));
    const QRect hudRect = QRect(0, 0, view.width, view.height).adjusted(8, 6, -8, -6);
    painter.setPen(QColor(0, 0, 0, 160));
    painter.drawText(hudRect.translated(1, 1), Qt::AlignRight | Qt::AlignTop, hud);
    painter.setPen(brushColour);
    painter.drawText(hudRect, Qt::AlignRight | Qt::AlignTop, hud);
    if (!_message.isEmpty()) {
        const QRect messageRect = hudRect.adjusted(0, painter.fontMetrics().height() + 2, 0, 0);
        painter.setPen(QColor(0, 0, 0, 160));
        painter.drawText(messageRect.translated(1, 1), Qt::AlignRight | Qt::AlignTop, _message);
        painter.setPen(QColor(255, 150, 40));
        painter.drawText(messageRect, Qt::AlignRight | Qt::AlignTop, _message);
    }
    painter.restore();

    if (_view) {
        _view->setProperty("natronGeoAttribPaintCursor", cursorState.isEmpty() ? QVariant() : QVariant(cursorState));
        _view->setProperty("natronGeoAttribPaintPath", pathPoints);
        _view->setProperty("natronGeoAttribPaintHud", hud);
        _view->setProperty("natronGeoAttribPaintMessage", _message);
    }
}

void
geoMaskDisplayFollowPanels(Gui* gui)
{
    static std::vector<NodeWPtr> shown;

    std::vector<NodePtr> wanted;
    if (gui) {
        const std::list<DockablePanel*> panels = gui->getVisiblePanels_mt_safe();
        for (DockablePanel* dockable : panels) {
            NodeSettingsPanel* panel = dynamic_cast<NodeSettingsPanel*>(dockable);
            const NodeGuiPtr nodeGui = panel ? panel->getNode() : NodeGuiPtr();
            const NodePtr node = nodeGui ? nodeGui->getNode() : NodePtr();
            if (node && node->isActivated() && dynamic_cast<GeoMaskDisplayNode*>(node->getEffectInstance().get())) {
                wanted.push_back(node);
            }
        }
    }
    for (const NodeWPtr& weak : shown) {
        const NodePtr node = weak.lock();
        if (node && (std::find(wanted.begin(), wanted.end(), node) == wanted.end())) {
            if (GeoMaskDisplayNode* display = dynamic_cast<GeoMaskDisplayNode*>(node->getEffectInstance().get())) {
                display->setMaskDisplayActive(false);
            }
        }
    }
    shown.clear();
    for (const NodePtr& node : wanted) {
        if (GeoMaskDisplayNode* display = dynamic_cast<GeoMaskDisplayNode*>(node->getEffectInstance().get())) {
            display->setMaskDisplayActive(true);
        }
        shown.push_back(node);
    }
}

NATRON_NAMESPACE_EXIT
