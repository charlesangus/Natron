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

#include "Gui/GeoPinTool.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

#include <QFutureWatcher>
#include <QUndoCommand>
#include <QtConcurrentRun>
#include <QtCore/QCoreApplication>
#include <QtCore/QStringList>
#include <QtCore/QVariantMap>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPen>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/ViewerInstance.h"
#include "Gui/SceneViewport.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

namespace {
// How close to a pin's marker, in widget pixels, a press grabs it.
const double kGrabRadius = 8.;

QString
toolText(const char* text)
{
    return QCoreApplication::translate("GeoPinTool", text);
}

QString
joinIds(const std::vector<int>& ids)
{
    QStringList parts;
    for (int id : ids) {
        parts.push_back(QString::number(id));
    }

    return parts.join(QString::fromUtf8(", "));
}

QString
statusName(GeoPinSolveStatus status)
{
    switch (status) {
    case GeoPinSolveStatus::eConverged:
        return QString::fromUtf8("converged");
    case GeoPinSolveStatus::eIterationLimit:
        return QString::fromUtf8("iterationLimit");
    case GeoPinSolveStatus::eCancelled:
        return QString::fromUtf8("cancelled");
    case GeoPinSolveStatus::eNoUsablePins:
        return QString::fromUtf8("noUsablePins");
    case GeoPinSolveStatus::eInvalidCamera:
        return QString::fromUtf8("invalidCamera");
    case GeoPinSolveStatus::eFailed:
        return QString::fromUtf8("failed");
    }

    return QString();
}

bool
sameCamera(const GeoPinCamera& a,
           const GeoPinCamera& b)
{
    return (a.worldToCamera == b.worldToCamera) && (a.focalLength == b.focalLength) && (a.horizontalAperture == b.horizontalAperture)
        && (a.verticalAperture == b.verticalAperture) && (a.horizontalApertureOffset == b.horizontalApertureOffset)
        && (a.verticalApertureOffset == b.verticalApertureOffset) && (a.imageWidth == b.imageWidth) && (a.imageHeight == b.imageHeight)
        && (a.pixelAspect == b.pixelAspect);
}

bool
solved(GeoPinSolveStatus status)
{
    return (status == GeoPinSolveStatus::eConverged) || (status == GeoPinSolveStatus::eIterationLimit);
}

// The engine's GeoPin edit step, on the view's undo history.
class GeoPinToolEditCommand
    : public QUndoCommand {
public:
    GeoPinToolEditCommand(const NodePtr& node,
                          double frame,
                          const GeoPinEditState& before,
                          const GeoPinEditState& after,
                          const QString& text)
        : QUndoCommand(text)
        , _edit(node, std::vector<double>(1, frame), std::vector<GeoPinEditState>(1, before), std::vector<GeoPinEditState>(1, after), text.toStdString())
    {
    }

    void undo() override
    {
        _edit.undo();
    }

    void redo() override
    {
        _edit.redo();
    }

private:
    GeoPinEditCommand _edit;
};
} // anonymous namespace

bool
GeoPinTool::SetupKey::operator==(const SetupKey& other) const
{
    if ((node.lock() != other.node.lock()) || (primPath != other.primPath) || (cameraPath != other.cameraPath) || (mode != other.mode) || (frame != other.frame)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if ((inputs[i].lock() != other.inputs[i].lock()) || (marks[i] != other.marks[i])) {
            return false;
        }
    }

    return true;
}

GeoPinTool::GeoPinTool(SceneViewport* view)
    : QObject(view)
    , _view(view)
{
    _setupWatcher = new QFutureWatcher<SetupRead>(this);
    QObject::connect(_setupWatcher, &QFutureWatcher<SetupRead>::finished, this, [this]() { onSetupRead(); });
    _solveWatcher = new QFutureWatcher<SolveRun>(this);
    QObject::connect(_solveWatcher, &QFutureWatcher<SolveRun>::finished, this, [this]() { onSolveDone(); });
}

GeoPinTool::~GeoPinTool()
{
    if (_solveAbort) {
        _solveAbort->store(true);
    }
}

void
GeoPinTool::setProvider(const std::function<NodePtr()>& provider)
{
    _provider = provider;
    followTarget();
}

void
GeoPinTool::setViewerNodeGetter(const std::function<NodePtr()>& getter)
{
    _viewerNode = getter;
}

void
GeoPinTool::setUndoHistory(const std::function<UndoHistory*()>& history)
{
    _history = history;
}

NodePtr
GeoPinTool::target() const
{
    return _target.lock();
}

GeoPinNode*
GeoPinTool::effect() const
{
    const NodePtr node = _target.lock();

    return node ? dynamic_cast<GeoPinNode*>(node->getEffectInstance().get()) : nullptr;
}

bool
GeoPinTool::followTarget()
{
    NodePtr node = _provider ? _provider() : NodePtr();
    if (node && (!node->isActivated() || !dynamic_cast<GeoPinNode*>(node->getEffectInstance().get()))) {
        node.reset();
    }
    if (node == _target.lock()) {
        if (node) {
            checkSetup();
        }

        return false;
    }
    setTarget(node);

    return true;
}

void
GeoPinTool::setTarget(const NodePtr& node)
{
    endSession();
    _target = node;
    if (node) {
        const auto again = [this]() { QMetaObject::invokeMethod(this, [this]() { followTarget(); }, Qt::QueuedConnection); };
        _targetConnections.push_back(QObject::connect(node.get(), &Node::settingsPanelClosed, this, again));
        _targetConnections.push_back(QObject::connect(node.get(), &Node::deactivated, this, again));
        // The pins, the solved transform and the solved camera also change outside the tool's own
        // gestures, by an undo, the panel or a script, and what the tool shows has to follow. The
        // look-through follows a camera knob mid-gesture too, as a drag solves continuously.
        const char* const followed[] = { kGeoPinParamPins, kGeoPinParamTranslate, kGeoPinParamRotate, kGeoPinParamScale, kGeoPinParamUniformScale, kGeoPinParamMode, kGeoPinParamRotateOrder, kGeoPinParamCameraTranslate, kGeoPinParamCameraRotate, kGeoPinParamCameraRotateOrder, kGeoPinParamFocalLength };
        for (const char* name : followed) {
            const KnobIPtr knob = node->getKnobByName(name);
            const KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
            if (handler) {
                _targetConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
                    checkSetup();
                    syncCamera();
                    if (_gesture == eGestureNone) {
                        publish();
                        _view->update();
                    } }, Qt::QueuedConnection));
            }
        }
        checkSetup();
    }
    publish();
    _view->update();
}

void
GeoPinTool::endSession()
{
    for (const QMetaObject::Connection& connection : _targetConnections) {
        QObject::disconnect(connection);
    }
    _targetConnections.clear();
    _queued.reset();
    if (_gesture != eGestureNone) {
        cancelSolve();
        commitGesture();
    }
    cancelSolve();
    ++_setupGeneration;
    _setupRunning = false;
    _setupAgain = false;
    _keyRequested = false;
    _setup.reset();
    _wire.reset();
    _wireCache.reset();
    _wireEdgesDrawn = 0;
    _setupError.clear();
    _lastSolve.reset();
    _selected = -1;

    const NodePtr node = _target.lock();
    const NodePtr viewerNode = _viewerNode ? _viewerNode() : NodePtr();
    ViewerInstance* viewer = viewerNode ? dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get()) : nullptr;
    if (viewer && node && _plateOverridden && (viewer->getPlateOverrideOwner() == node)) {
        viewer->clearPlateSourceOverride(node);
    }
    _plateOverridden = false;
    _plateSource.reset();

    if (!_lookThroughLabel.empty()) {
        // A view the user moved off the node's camera is left where they put it.
        if (looksThrough()) {
            const std::string previous = _previousLookThrough.value_or(std::string());
            _view->setLookThroughCamera(QString::fromStdString(previous));
            if (_previousLockView && !previous.empty()) {
                _view->setLockView(true);
            }
        }
        _lookThroughLabel.clear();
    }
    _previousLookThrough.reset();
    _previousLockView = false;
    _lookThroughPublished = false;
    if (_previousDrawMode) {
        if (_view->getRenderer().getDrawMode() == SceneViewportRenderer::eDrawModeWireframe) {
            _view->setDrawMode((SceneViewportRenderer::DrawModeEnum)*_previousDrawMode);
        }
        _previousDrawMode.reset();
    }
}

void
GeoPinTool::setFrame(double frame)
{
    if (frame == _frame) {
        return;
    }
    _queued.reset();
    if (_gesture != eGestureNone) {
        cancelSolve();
        commitGesture();
    }
    cancelSolve();
    _frame = frame;
    _lastSolve.reset();
    if (_target.lock()) {
        checkSetup();
        publish();
    }
}

bool
GeoPinTool::isActive() const
{
    GeoPinNode* pin = effect();

    return _target.lock() && _setup && (_setup->frame == _frame) && pin && (_setup->mode == pin->getMode()) && looksThrough();
}

bool
GeoPinTool::looksThrough() const
{
    return !_lookThroughLabel.empty() && _view->getRenderer().looksThroughExternal(_lookThroughLabel);
}

QString
GeoPinTool::lookThroughLabel() const
{
    return QString::fromStdString(_lookThroughLabel);
}

bool
GeoPinTool::lookThroughAgain()
{
    if (!_target.lock() || !_setup || _lookThroughLabel.empty()) {
        return false;
    }
    applyView(true);
    touched();

    return looksThrough();
}

bool
GeoPinTool::isBusy() const
{
    return _gesture != eGestureNone;
}

bool
GeoPinTool::isDragging() const
{
    return (_gesture == eGestureDrag) || _queued.has_value();
}

GeoPinTool::SetupKey
GeoPinTool::currentKey() const
{
    SetupKey key;
    const NodePtr node = _target.lock();
    key.node = node;
    key.frame = _frame;
    if (!node) {
        return key;
    }
    for (int i = 0; i < 3; ++i) {
        const NodePtr input = node->getInput(i);
        key.inputs[i] = input;
        key.marks[i] = input ? input->getHashMarkCount() : 0;
    }
    if (const KnobStringPtr prim = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoPinParamPrimPath))) {
        key.primPath = prim->getValue();
    }
    if (const KnobStringPtr camera = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoPinParamCameraPath))) {
        key.cameraPath = camera->getValue();
    }
    if (const KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPinParamMode))) {
        key.mode = mode->getValue();
    }

    return key;
}

void
GeoPinTool::checkSetup()
{
    if (!_target.lock()) {
        return;
    }
    const SetupKey key = currentKey();
    if (_keyRequested && (key == _requestedKey)) {
        return;
    }
    // A solve under way works in the old mode's knobs; it ends here rather than keying them.
    if (_keyRequested && (key.mode != _requestedKey.mode)) {
        _queued.reset();
        if (_gesture != eGestureNone) {
            cancelSolve();
            commitGesture();
        }
        cancelSolve();
        _lastSolve.reset();
    }
    _requestedKey = key;
    _keyRequested = true;
    requestSetup();
    applyPlate();
}

void
GeoPinTool::refresh()
{
    _keyRequested = false;
    followTarget();
}

void
GeoPinTool::requestSetup()
{
    if (_setupRunning) {
        _setupAgain = true;

        return;
    }
    const NodePtr node = _target.lock();
    if (!node) {
        return;
    }
    _setupRunning = true;
    _setupAgain = false;
    const unsigned long long generation = ++_setupGeneration;
    const NodeWPtr weak = node;
    const double frame = _frame;
    GeoPinNode* pin = effect();
    const GeoPinModeEnum mode = pin ? pin->getMode() : eGeoPinModeGeometry;
    const GeoPinCameraParams cameraParams = (pin && (mode == eGeoPinModeCamera)) ? pin->getCameraParams(frame, ViewSpec(0)) : GeoPinCameraParams();
    _setupWatcher->setFuture(QtConcurrent::run([weak, frame, generation, mode, cameraParams]() {
        SetupRead read;
        read.generation = generation;
        const NodePtr locked = weak.lock();
        GeoPinNode* effect = locked ? dynamic_cast<GeoPinNode*>(locked->getEffectInstance().get()) : nullptr;
        if (!effect) {
            read.error = "The GeoPin node is gone.";

            return read;
        }
        read.ok = effect->getSetup(frame, ViewIdx(0), mode, cameraParams, &read.setup, &read.error);
        if (read.ok && (mode == eGeoPinModeCamera) && read.setup.surface) {
            read.wire = std::make_shared<const GeoPinWire>(GeoPinNode::wireOf(*read.setup.surface));
        }

        return read;
    }));
}

void
GeoPinTool::onSetupRead()
{
    const SetupRead read = _setupWatcher->result();
    if (read.generation != _setupGeneration) {
        return;
    }
    _setupRunning = false;
    ++_setupCount;
    if (read.ok) {
        _setup = read.setup;
        _wire = read.wire;
        _setupError.clear();
    } else {
        _setup.reset();
        _wire.reset();
        _setupError = read.error;
    }
    if (_setupAgain) {
        requestSetup();
    }
    applyView();
    publish();
    _view->update();
}

void
GeoPinTool::applyView(bool force)
{
    const NodePtr node = _target.lock();
    if (!node || !_setup) {
        return;
    }
    const GeoPinCamera& camera = _setup->camera;
    if (!(camera.imageWidth > 0) || !(camera.imageHeight > 0) || !(camera.pixelAspect > 0.)) {
        return;
    }
    const std::optional<GeoMatrix4> cameraToSolve = geoMatrixInverse(camera.worldToCamera);
    if (!cameraToSolve) {
        return;
    }
    const GeoMatrix4 cameraToWorld = geoMatrixMultiply(_setup->toWorld, *cameraToSolve);
    SceneViewportRenderer::ExternalCamera external;
    // Gf matrices act on row vectors; GeoMatrix4 acts on column vectors.
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            external.cameraToWorld[r * 4 + c] = cameraToWorld[(std::size_t)(c * 4 + r)];
        }
    }
    external.focalLength = camera.focalLength;
    external.horizontalAperture = camera.horizontalAperture;
    // So that the gate is the plate's format, as GeoPinSolve.h maps it.
    external.verticalAperture = camera.horizontalAperture * camera.imageHeight / (camera.imageWidth * camera.pixelAspect);
    external.horizontalApertureOffset = camera.horizontalApertureOffset;
    external.verticalApertureOffset = camera.verticalApertureOffset;
    external.nearClip = _setup->clippingRange[0];
    external.farClip = _setup->clippingRange[1];

    const bool starting = _lookThroughLabel.empty();
    if (starting) {
        _lookThroughLabel = toolText("%1 Camera").arg(QString::fromStdString(node->getLabel_mt_safe())).toStdString();
        _previousLookThrough = _view->getRenderer().getLookThroughCamera();
        _previousLockView = _view->isLockView();
    } else if (!force && !looksThrough()) {
        // Left for another view: following the camera again would undo that.
        return;
    }
    _view->lookThroughExternal(QString::fromStdString(_lookThroughLabel), external);
    if (starting) {
        const SceneViewportRenderer::DrawModeEnum mode = _view->getRenderer().getDrawMode();
        if (mode != SceneViewportRenderer::eDrawModeWireframe) {
            _previousDrawMode = (int)mode;
            _view->setDrawMode(SceneViewportRenderer::eDrawModeWireframe);
        }
    }
}

void
GeoPinTool::applyPlate()
{
    const NodePtr node = _target.lock();
    const NodePtr viewerNode = _viewerNode ? _viewerNode() : NodePtr();
    ViewerInstance* viewer = viewerNode ? dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get()) : nullptr;
    if (!node || !viewer) {
        return;
    }
    const NodePtr plate = node->getInput(kGeoPinInputPlate);
    if (plate) {
        if (!_plateOverridden || (plate != _plateSource.lock()) || (viewer->getPlateOverrideOwner() != node)) {
            viewer->setPlateSourceOverride(node, plate);
            _plateOverridden = true;
            _plateSource = plate;
        }
    } else if (_plateOverridden) {
        if (viewer->getPlateOverrideOwner() == node) {
            viewer->clearPlateSourceOverride(node);
        }
        _plateOverridden = false;
        _plateSource.reset();
    }
}

GeoTransformParams
GeoPinTool::currentParams() const
{
    GeoPinNode* pin = effect();

    return pin ? pin->getSurfaceParams(_frame, ViewSpec(0)) : GeoTransformParams();
}

void
GeoPinTool::syncCamera()
{
    GeoPinNode* pin = effect();
    if (!pin || !_setup || (_setup->mode != eGeoPinModeCamera) || (_setup->frame != _frame)) {
        return;
    }
    const GeoPinCamera camera = GeoPinNode::cameraOf(*_setup, pin->getCameraParams(_frame, ViewSpec(0)));
    if ((camera.worldToCamera == _setup->camera.worldToCamera) && (camera.focalLength == _setup->camera.focalLength)) {
        return;
    }
    _setup->camera = camera;
    applyView();
    _view->update();
}

std::vector<GeoPinEntry>
GeoPinTool::shownPins() const
{
    if (_gesture != eGestureNone) {
        return _working;
    }
    GeoPinNode* pin = effect();

    return pin ? pin->getPins() : std::vector<GeoPinEntry>();
}

std::optional<std::array<double, 2>>
GeoPinTool::widgetToPixel(const QPointF& pos) const
{
    if (!_setup) {
        return std::nullopt;
    }
    const GeoPinCamera& camera = _setup->camera;
    const double dpr = _view->devicePixelRatio();
    const int pixelWidth = std::max(1, int(_view->width() * dpr));
    const int pixelHeight = std::max(1, int(_view->height() * dpr));
    if (!(camera.imageWidth > 0) || !(camera.imageHeight > 0) || !(camera.horizontalAperture > 0.) || !(camera.pixelAspect > 0.)) {
        return std::nullopt;
    }
    // The view fits the gate's height and centres it, as the renderer conforms a camera's window.
    const double aspect = double(pixelWidth) / double(pixelHeight);
    const double gateHeight = camera.horizontalAperture * camera.imageHeight / (camera.imageWidth * camera.pixelAspect);
    const double filmX = (pos.x() / std::max(1, _view->width()) - 0.5) * gateHeight * aspect;
    const double filmY = (0.5 - pos.y() / std::max(1, _view->height())) * gateHeight;
    const double pixelsPerFilm = camera.imageWidth / camera.horizontalAperture;

    return std::array<double, 2> { 0.5 * camera.imageWidth + pixelsPerFilm * filmX, 0.5 * camera.imageHeight + pixelsPerFilm * camera.pixelAspect * filmY };
}

std::optional<QPointF>
GeoPinTool::pixelToWidget(const std::array<double, 2>& pixel) const
{
    if (!_setup) {
        return std::nullopt;
    }
    const GeoPinCamera& camera = _setup->camera;
    const double dpr = _view->devicePixelRatio();
    const int pixelWidth = std::max(1, int(_view->width() * dpr));
    const int pixelHeight = std::max(1, int(_view->height() * dpr));
    if (!(camera.imageWidth > 0) || !(camera.imageHeight > 0) || !(camera.horizontalAperture > 0.) || !(camera.pixelAspect > 0.)) {
        return std::nullopt;
    }
    const double aspect = double(pixelWidth) / double(pixelHeight);
    const double gateHeight = camera.horizontalAperture * camera.imageHeight / (camera.imageWidth * camera.pixelAspect);
    const double pixelsPerFilm = camera.imageWidth / camera.horizontalAperture;
    const double filmX = (pixel[0] - 0.5 * camera.imageWidth) / pixelsPerFilm;
    const double filmY = (pixel[1] - 0.5 * camera.imageHeight) / (pixelsPerFilm * camera.pixelAspect);

    return QPointF((0.5 + filmX / (gateHeight * aspect)) * _view->width(), (0.5 - filmY / gateHeight) * _view->height());
}

namespace {
struct PinPlace {
    const std::array<double, 2>* key = nullptr;
    std::optional<std::array<double, 2>> projected;
    bool anchored = false;
};

PinPlace
placeOf(const GeoPinSetup& setup,
        const GeoTransformParams& params,
        const GeoPinEntry& pin,
        double frame)
{
    PinPlace place;
    place.key = pin.keyAt(frame);
    const std::optional<std::array<double, 3>> anchor = setup.surface ? GeoPinNode::anchorOf(*setup.surface, params, pin) : std::nullopt;
    place.anchored = bool(anchor);
    if (anchor) {
        place.projected = geoPinProject(setup.camera, geoPinPoseApply(GeoPinNode::poseOf(params), *anchor));
    }

    return place;
}
} // anonymous namespace

int
GeoPinTool::pinAt(const QPointF& pos) const
{
    if (!_setup) {
        return -1;
    }
    const GeoTransformParams params = currentParams();
    int best = -1;
    double bestDistance = kGrabRadius;
    for (const GeoPinEntry& pin : shownPins()) {
        const PinPlace place = placeOf(*_setup, params, pin, _frame);
        const std::optional<std::array<double, 2>> marker = place.key ? std::optional<std::array<double, 2>>(*place.key) : place.projected;
        if (!marker) {
            continue;
        }
        const std::optional<QPointF> shown = pixelToWidget(*marker);
        if (!shown) {
            continue;
        }
        const double distance = std::hypot(shown->x() - pos.x(), shown->y() - pos.y());
        if (distance <= bestDistance) {
            bestDistance = distance;
            best = pin.id;
        }
    }

    return best;
}

bool
GeoPinTool::press(const QPointF& pos)
{
    if (_gesture == eGestureDrag) {
        return true;
    }
    if (_gesture == eGestureCommitting) {
        // Taken only where it would start a drag, so other clicks still reach the view.
        if (_queued) {
            return true;
        }
        const std::optional<std::array<double, 2>> pixel = widgetToPixel(pos);
        GeoIndex primitive = -1;
        std::array<double, 2> uv { 0., 0. };
        if (!isActive() || !pixel || ((pinAt(pos) < 0) && !GeoPinNode::pickSurface(*_setup, currentParams(), *pixel, &primitive, &uv))) {
            return false;
        }
        _queued = QueuedPress();
        _queued->press = pos;

        return true;
    }
    followTarget();
    GeoPinNode* pinNode = effect();
    if (!isActive() || !pinNode) {
        return false;
    }
    const std::optional<std::array<double, 2>> pixel = widgetToPixel(pos);
    if (!pixel) {
        return false;
    }
    std::vector<GeoPinEntry> pins = pinNode->getPins();
    const int hit = pinAt(pos);
    _added = false;
    _grabOffset = QPointF(0., 0.);
    if (hit >= 0) {
        const GeoTransformParams params = currentParams();
        for (const GeoPinEntry& pin : pins) {
            if (pin.id != hit) {
                continue;
            }
            const PinPlace place = placeOf(*_setup, params, pin, _frame);
            const std::optional<std::array<double, 2>> marker = place.key ? std::optional<std::array<double, 2>>(*place.key) : place.projected;
            const std::optional<QPointF> shown = marker ? pixelToWidget(*marker) : std::nullopt;
            if (shown) {
                _grabOffset = *shown - pos;
            }
        }
        _selected = hit;
    } else {
        GeoIndex primitive = -1;
        std::array<double, 2> uv { 0., 0. };
        if (!GeoPinNode::pickSurface(*_setup, currentParams(), *pixel, &primitive, &uv)) {
            if (_selected >= 0) {
                _selected = -1;
                publish();
                _view->update();
            }

            return false;
        }
        GeoPinEntry pin;
        for (const GeoPinEntry& other : pins) {
            pin.id = std::max(pin.id, other.id + 1);
        }
        pin.primitive = primitive;
        pin.uv = uv;
        pin.keys[_frame] = *pixel;
        pins.push_back(pin);
        _selected = pin.id;
        _added = true;
    }
    _before = pinNode->getEditState(_frame);
    _working = pins;
    _gesture = eGestureDrag;
    _moved = false;
    touched();

    return true;
} // GeoPinTool::press

bool
GeoPinTool::move(const QPointF& pos)
{
    if (_gesture != eGestureDrag) {
        if (_queued && !_queued->released) {
            _queued->move = pos;
        }

        return _queued.has_value();
    }
    const std::optional<std::array<double, 2>> pixel = widgetToPixel(pos + _grabOffset);
    if (!pixel || !looksThrough()) {
        return true;
    }
    for (GeoPinEntry& pin : _working) {
        if (pin.id != _selected) {
            continue;
        }
        if (std::array<double, 2>* key = const_cast<std::array<double, 2>*>(pin.keyAt(_frame))) {
            *key = *pixel;
        } else {
            pin.keys[_frame] = *pixel;
        }
    }
    _moved = true;
    scheduleSolve();
    touched();

    return true;
}

bool
GeoPinTool::release()
{
    if (_gesture != eGestureDrag) {
        if (_queued) {
            _queued->released = true;
        }

        return _queued.has_value();
    }
    if (_solveRunning || _solveAgain) {
        _gesture = eGestureCommitting;
        touched();
    } else {
        commitGesture();
    }

    return true;
}

void
GeoPinTool::scheduleSolve()
{
    if (!_setup) {
        return;
    }
    if (_solveRunning) {
        _solveAgain = true;

        return;
    }
    startSolve();
}

void
GeoPinTool::startSolve()
{
    GeoPinNode* pinNode = effect();
    if (!pinNode || !_setup || (_setup->mode != pinNode->getMode())) {
        _solveAgain = false;
        if (!_solveRunning && (_gesture == eGestureCommitting)) {
            commitGesture();
        }

        return;
    }
    const GeoPinSetup setup = *_setup;
    const GeoTransformParams params = currentParams();
    const bool solveScale = pinNode->getSolveScale();
    const bool solveFocal = pinNode->getSolveFocalLength();
    const std::vector<GeoPinEntry> pins = shownPins();
    const std::shared_ptr<std::atomic<bool>> abort = std::make_shared<std::atomic<bool>>(false);
    _solveAbort = abort;
    const unsigned long long generation = ++_solveGeneration;
    const double frame = _frame;
    _solveRunning = true;
    _solveAgain = false;
    _solveWatcher->setFuture(QtConcurrent::run([setup, params, solveScale, solveFocal, pins, abort, generation, frame]() {
        SolveRun run;
        run.generation = generation;
        run.params = params;
        run.solveScale = solveScale;
        run.mode = setup.mode;
        run.toWorld = setup.toWorld;
        run.frame = frame;
        run.result = GeoPinNode::solvePins(setup, params, solveScale, solveFocal, pins, abort.get(), &run.solvedIds, &run.goneIds);

        return run;
    }));
}

void
GeoPinTool::onSolveDone()
{
    const SolveRun run = _solveWatcher->result();
    if (run.generation != _solveGeneration) {
        return;
    }
    _solveRunning = false;
    GeoPinNode* pinNode = effect();
    if (pinNode && (run.frame == _frame) && (run.mode == pinNode->getMode())) {
        if (solved(run.result.status)) {
            const bool applied = (run.mode == eGeoPinModeCamera) ? pinNode->applyCamera(run.frame, run.toWorld, run.result) : pinNode->applyPose(run.frame, run.params, run.result.pose, run.solveScale);
            if (applied) {
                ++_solveCount;
            }
        }
        _lastSolve = run;
    }
    if (_solveAgain) {
        startSolve();
    } else if (_gesture == eGestureCommitting) {
        commitGesture();
        if (_queued) {
            const QueuedPress queued = *_queued;
            _queued.reset();
            if (press(queued.press)) {
                if (queued.move) {
                    move(*queued.move);
                }
                if (queued.released) {
                    release();
                }
            }
        }
    }
    touched();
}

void
GeoPinTool::cancelSolve()
{
    if (_solveAbort) {
        _solveAbort->store(true);
    }
    ++_solveGeneration;
    _solveRunning = false;
    _solveAgain = false;
}

void
GeoPinTool::commitGesture()
{
    const NodePtr node = _target.lock();
    GeoPinNode* pinNode = effect();
    if (!node || !pinNode) {
        endGesture();

        return;
    }
    std::vector<GeoPinEntry> pins = _working;
    QStringList notes;
    if (_setup && _setup->surface) {
        const GeoTransformParams params = currentParams();
        std::vector<int> gone;
        std::vector<GeoPinEntry> kept;
        for (const GeoPinEntry& pin : pins) {
            if (GeoPinNode::anchorOf(*_setup->surface, params, pin)) {
                kept.push_back(pin);
            } else {
                gone.push_back(pin.id);
            }
        }
        if (!gone.empty()) {
            notes.push_back(toolText("Pins %1 were removed: their primitives are gone from the Source.").arg(joinIds(gone)));
            pins = kept;
            if (std::find(gone.begin(), gone.end(), _selected) != gone.end()) {
                _selected = -1;
            }
        }
    }
    if (_moved && _lastSolve && (_lastSolve->frame == _frame)) {
        std::vector<int> behind;
        for (std::size_t i = 0; (i < _lastSolve->result.pins.size()) && (i < _lastSolve->solvedIds.size()); ++i) {
            if (_lastSolve->result.pins[i].status == GeoPinStatus::eBehindCamera) {
                behind.push_back(_lastSolve->solvedIds[i]);
            }
        }
        if (!behind.empty()) {
            notes.push_back(toolText("At frame %1, pins %2 are behind the camera and were left out.").arg(_frame).arg(joinIds(behind)));
        }
        if (_lastSolve->result.focal == GeoPinFocalStatus::eHeldNeedsMorePins) {
            notes.push_back(toolText("At frame %1, the focal length was held: solving it needs %2 pins, %3 were used.")
                                .arg(_frame)
                                .arg(kMinPinsForFocal)
                                .arg(_lastSolve->result.usedPins));
        }
    }
    const std::string text = GeoPinNode::encodePins(pins);
    if (text != _before.pins) {
        pinNode->setPins(pins);
    }
    const GeoPinEditState after = pinNode->getEditState(_frame);
    const bool added = _added;
    endGesture();
    if (_before == after) {
        return;
    }
    pinNode->setSolveReport(notes.join(QString::fromUtf8("\n")).toStdString());
    UndoHistory* history = _history ? _history() : nullptr;
    if (history) {
        history->push(new GeoPinToolEditCommand(node, _frame, _before, after, added ? toolText("Add GeoPin Pin") : toolText("Move GeoPin Pin")),
                      UndoScope(UndoScope::holderForNode(node)));
    }
} // GeoPinTool::commitGesture

void
GeoPinTool::endGesture()
{
    _gesture = eGestureNone;
    _working.clear();
    _moved = false;
    _added = false;
    touched();
}

bool
GeoPinTool::deleteSelected()
{
    const NodePtr node = _target.lock();
    GeoPinNode* pinNode = effect();
    if (!node || !pinNode || (_gesture != eGestureNone) || (_selected < 0)) {
        return false;
    }
    std::vector<GeoPinEntry> pins = pinNode->getPins();
    const std::size_t count = pins.size();
    const int id = _selected;
    pins.erase(std::remove_if(pins.begin(), pins.end(), [id](const GeoPinEntry& pin) { return pin.id == id; }), pins.end());
    _selected = -1;
    if (pins.size() == count) {
        touched();

        return false;
    }
    const GeoPinEditState before = pinNode->getEditState(_frame);
    pinNode->setPins(pins);
    const GeoPinEditState after = pinNode->getEditState(_frame);
    if (UndoHistory* history = _history ? _history() : nullptr) {
        history->push(new GeoPinToolEditCommand(node, _frame, before, after, toolText("Remove GeoPin Pin")), UndoScope(UndoScope::holderForNode(node)));
    }
    touched();

    return true;
}

bool
GeoPinTool::selectPin(int id)
{
    if (_gesture != eGestureNone) {
        return false;
    }
    bool found = id < 0;
    for (const GeoPinEntry& pin : shownPins()) {
        found = found || (pin.id == id);
    }
    if (!found) {
        return false;
    }
    _selected = id;
    touched();

    return true;
}

void
GeoPinTool::touched()
{
    publish();
    _view->update();
}

void
GeoPinTool::draw(QPainter& painter)
{
    const NodePtr node = _target.lock();
    if (!node) {
        return;
    }
    // Upstream edits repaint the view; the inputs are compared after the paint, not during it.
    if (!_checkQueued) {
        _checkQueued = true;
        QMetaObject::invokeMethod(this, [this]() {
            _checkQueued = false;
            checkSetup(); }, Qt::QueuedConnection);
    }
    const bool looking = looksThrough();
    if (looking != _lookThroughPublished) {
        _lookThroughPublished = looking;
        QMetaObject::invokeMethod(this, [this]() { publish(); }, Qt::QueuedConnection);
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QString hud;
    if (_setup && !_lookThroughLabel.empty() && !looking) {
        // Pins placed through another view would land where the node's camera does not see them.
        hud = toolText("GeoPin: pick %1 in the view menu to place pins").arg(QString::fromStdString(_lookThroughLabel));
    } else if (!_setup) {
        hud = _setupError.empty() ? toolText("GeoPin: reading the inputs") : toolText("GeoPin: %1").arg(QString::fromStdString(_setupError));
    } else if (_lastSolve && !solved(_lastSolve->result.status) && (_lastSolve->result.status != GeoPinSolveStatus::eCancelled)) {
        hud = toolText("GeoPin: the solve failed (%1)").arg(statusName(_lastSolve->result.status));
    } else if (_setup->mode == eGeoPinModeCamera) {
        hud = toolText("GeoPin: click the surface to add a pin, drag a pin to solve the camera, Delete removes the selected pin");
    } else {
        hud = toolText("GeoPin: click the surface to add a pin, drag a pin to solve, Delete removes the selected pin");
    }
    const QColor good(90, 220, 120);
    const QColor ignored(235, 70, 60);
    const QColor anchorColour(240, 200, 60);
    int wireEdges = 0;
    if (looking && _setup && _wire && (_setup->mode == eGeoPinModeCamera)) {
        const double dpr = _view->devicePixelRatio();
        if (!_wireCache || (_wireCache->wire != _wire) || !sameCamera(_wireCache->camera, _setup->camera) || (_wireCache->width != _view->width())
            || (_wireCache->height != _view->height()) || (_wireCache->devicePixelRatio != dpr)) {
            WireCache cache;
            cache.wire = _wire;
            cache.camera = _setup->camera;
            cache.width = _view->width();
            cache.height = _view->height();
            cache.devicePixelRatio = dpr;
            std::vector<std::optional<QPointF>> points;
            points.reserve(_wire->points.size());
            for (const std::array<double, 3>& point : _wire->points) {
                const std::optional<std::array<double, 2>> pixel = geoPinProject(_setup->camera, point);
                points.push_back(pixel ? pixelToWidget(*pixel) : std::nullopt);
            }
            for (const std::array<std::uint32_t, 2>& edge : _wire->edges) {
                const std::optional<QPointF>& a = points[edge[0]];
                const std::optional<QPointF>& b = points[edge[1]];
                if (a && b) {
                    cache.path.moveTo(*a);
                    cache.path.lineTo(*b);
                    ++cache.edges;
                }
            }
            _wireCache = std::move(cache);
        }
        wireEdges = _wireCache->edges;
        painter.setPen(QPen(QColor(120, 190, 255, 170), 1.));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(_wireCache->path);
    }
    if (wireEdges != _wireEdgesDrawn) {
        _wireEdgesDrawn = wireEdges;
        _view->setProperty("natronGeoPinWireEdges", _wireEdgesDrawn);
    }
    if (_setup && looking) {
        const GeoTransformParams params = currentParams();
        for (const GeoPinEntry& pin : shownPins()) {
            const PinPlace place = placeOf(*_setup, params, pin, _frame);
            const bool used = place.anchored && place.projected;
            const std::optional<QPointF> key = place.key ? pixelToWidget(*place.key) : std::nullopt;
            const std::optional<QPointF> projected = place.projected ? pixelToWidget(*place.projected) : std::nullopt;
            const bool selected = pin.id == _selected;
            if (key && projected) {
                painter.setPen(QPen(anchorColour, 1.));
                painter.drawLine(*key, *projected);
            }
            if (projected) {
                painter.setPen(QPen(anchorColour, 1.5));
                painter.setBrush(Qt::NoBrush);
                painter.drawLine(*projected + QPointF(-4., -4.), *projected + QPointF(4., 4.));
                painter.drawLine(*projected + QPointF(-4., 4.), *projected + QPointF(4., -4.));
            }
            const std::optional<QPointF> marker = key ? key : projected;
            if (!marker) {
                continue;
            }
            const QColor colour = used ? good : ignored;
            painter.setPen(QPen(selected ? QColor(255, 255, 255) : QColor(20, 20, 20), selected ? 2. : 1.));
            painter.setBrush(key ? QBrush(colour) : QBrush(Qt::NoBrush));
            const double radius = selected ? 6. : 5.;
            painter.drawEllipse(*marker, radius, radius);
            if (!key) {
                painter.setPen(QPen(colour, 1.5, Qt::DashLine));
                painter.drawEllipse(*marker, radius, radius);
            }
            painter.setPen(colour);
            painter.drawText(*marker + QPointF(8., -6.), QString::number(pin.id));
        }
    }
    painter.setPen(QColor(230, 230, 230));
    painter.drawText(_view->rect().adjusted(8, 6, -8, -6), Qt::AlignRight | Qt::AlignTop, hud);
    painter.restore();
}

void
GeoPinTool::publish()
{
    const NodePtr node = _target.lock();
    _view->setProperty("natronGeoPinNode", node ? QString::fromStdString(node->getScriptName_mt_safe()) : QString());
    _view->setProperty("natronGeoPinActive", isActive());
    _view->setProperty("natronGeoPinError", QString::fromStdString(_setupError));
    _view->setProperty("natronGeoPinLookThrough", looksThrough());
    _view->setProperty("natronGeoPinSelected", _selected);
    _view->setProperty("natronGeoPinBusy", isBusy());
    _view->setProperty("natronGeoPinSolving", _solveRunning);
    _view->setProperty("natronGeoPinSolveCount", _solveCount);
    _view->setProperty("natronGeoPinSetupCount", _setupCount);
    _view->setProperty("natronGeoPinWireEdges", _wireEdgesDrawn);
    _view->setProperty("natronGeoPinSolveStatus", _lastSolve ? statusName(_lastSolve->result.status) : QString());
    _view->setProperty("natronGeoPinRms", _lastSolve ? QVariant(_lastSolve->result.rmsError) : QVariant());
    QVariantList list;
    if (node && _setup) {
        const GeoTransformParams params = currentParams();
        for (const GeoPinEntry& pin : shownPins()) {
            const PinPlace place = placeOf(*_setup, params, pin, _frame);
            QVariantMap entry;
            entry[QString::fromUtf8("id")] = pin.id;
            entry[QString::fromUtf8("primitive")] = QVariant::fromValue<qlonglong>(pin.primitive);
            entry[QString::fromUtf8("uv")] = QVariantList { pin.uv[0], pin.uv[1] };
            entry[QString::fromUtf8("keyed")] = place.key != nullptr;
            entry[QString::fromUtf8("used")] = place.anchored && bool(place.projected);
            entry[QString::fromUtf8("anchored")] = place.anchored;
            if (place.key) {
                entry[QString::fromUtf8("key")] = QVariantList { (*place.key)[0], (*place.key)[1] };
                if (const std::optional<QPointF> shown = pixelToWidget(*place.key)) {
                    entry[QString::fromUtf8("keyWidget")] = QVariantList { shown->x(), shown->y() };
                }
            }
            if (place.projected) {
                entry[QString::fromUtf8("projected")] = QVariantList { (*place.projected)[0], (*place.projected)[1] };
                if (const std::optional<QPointF> shown = pixelToWidget(*place.projected)) {
                    entry[QString::fromUtf8("projectedWidget")] = QVariantList { shown->x(), shown->y() };
                }
                if (place.key) {
                    entry[QString::fromUtf8("error")] = std::hypot((*place.key)[0] - (*place.projected)[0], (*place.key)[1] - (*place.projected)[1]);
                }
            }
            QVariantList frames;
            for (const std::pair<const double, std::array<double, 2>>& key : pin.keys) {
                frames.push_back(key.first);
            }
            entry[QString::fromUtf8("frames")] = frames;
            list.push_back(entry);
        }
    }
    _view->setProperty("natronGeoPinPins", list);
} // GeoPinTool::publish

NATRON_NAMESPACE_EXIT
