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

#include "GeoPin.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QtCore/QCoreApplication>
#include <QtCore/QThread>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kOpPrefix = "xformOp:transform:";
// Pin keys are matched to frames this closely, since frames travel through the table as text.
const double kFrameTolerance = 1e-6;
// Above zero: the focal solve's bound and the projection divide by the focal length.
const double kMinFocalLengthMillimetres = 1e-3;

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

KnobDoublePtr
createVectorKnob(GeoPinNode* holder,
                 const KnobPagePtr& page,
                 const QString& label,
                 const char* name,
                 const QString& toolTip,
                 int dimension,
                 double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label.toStdString(), dimension);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    for (int d = 0; d < dimension; ++d) {
        knob->setDefaultValue(defaultValue, d);
    }
    page->addKnob(knob);

    return knob;
}

KnobButtonPtr
createButton(GeoPinNode* holder,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             const QString& toolTip)
{
    KnobButtonPtr knob = AppManager::createKnob<KnobButton>(holder, label.toStdString());
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    page->addKnob(knob);

    return knob;
}

KnobChoicePtr
createRotateOrderKnob(GeoPinNode* holder,
                      const KnobPagePtr& page,
                      const QString& label,
                      const char* name,
                      const QString& toolTip)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label.toStdString());
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    std::vector<ChoiceOption> orders;
    for (const char* order : { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" }) {
        orders.push_back(ChoiceOption(order, order, ""));
    }
    knob->populateChoices(orders);
    knob->setDefaultValue((int)eGeoRotateOrderXYZ);
    knob->setAnimationEnabled(false);
    page->addKnob(knob);

    return knob;
}

bool
hasKeyAt(const KnobIPtr& knob,
         int dimension,
         double frame)
{
    const int count = knob->getKeyFramesCount(ViewSpec::all(), dimension);
    for (int i = 0; i < count; ++i) {
        double time = 0.;
        if (knob->getKeyFrameTime(ViewSpec::all(), i, dimension, &time) && (std::abs(time - frame) <= kFrameTolerance)) {
            return true;
        }
    }

    return false;
}

std::string
joinIds(const std::vector<int>& ids)
{
    QStringList parts;
    for (int id : ids) {
        parts.push_back(QString::number(id));
    }

    return parts.join(QString::fromUtf8(", ")).toStdString();
}

// Whether m's linear part is a rotation times a uniform scale, the only maps the solver's
// camera model admits between the solve space and the camera.
bool
isSimilarity(const GeoMatrix4& m)
{
    double lengths[3];
    for (int c = 0; c < 3; ++c) {
        lengths[c] = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
    }
    const double scale = std::max(lengths[0], std::max(lengths[1], lengths[2]));
    if (!(scale > 0.) || !std::isfinite(scale)) {
        return false;
    }
    const double tolerance = 1e-6 * scale * scale;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(lengths[a] - scale) > 1e-6 * scale) {
            return false;
        }
        for (int b = a + 1; b < 3; ++b) {
            const double dot = m[a] * m[b] + m[4 + a] * m[4 + b] + m[8 + a] * m[8 + b];
            if (std::abs(dot) > tolerance) {
                return false;
            }
        }
    }

    return true;
}

// Polygons of 3 or more vertices are the primitives GeoBVH places a uv on.
bool
isPinnablePrimitive(const GeoDetail& detail,
                    GeoIndex primitive)
{
    if ((primitive < 0) || (primitive >= detail.primitiveCount())) {
        return false;
    }
    const GeoOffset offset = detail.primitiveMap().offsetFromIndex(primitive);

    return (detail.primitiveType(offset) == eGeoPrimitivePolygon) && (detail.primitiveVertices(offset).count >= 3);
}

struct CameraSample {
    PXR_NS::GfMatrix4d transform;
    float focalLength = 50.f;
    float horizontalAperture = 20.955f;
    float verticalAperture = 15.2908f;
    float horizontalApertureOffset = 0.f;
    float verticalApertureOffset = 0.f;
    PXR_NS::GfVec2f clippingRange { 1.f, 1e6f };
};

// Authors a default when every sample holds the same value, so a still camera is not sampled.
template <typename T, typename GET>
bool
authorSamples(const PXR_NS::UsdAttribute& attribute,
              const SceneLayerEdit& edit,
              const std::vector<double>& frames,
              const std::vector<CameraSample>& samples,
              const GET& get)
{
    if (!attribute || samples.empty()) {
        return false;
    }
    const T first = get(samples.front());
    bool varies = false;
    for (std::size_t i = 1; (i < samples.size()) && !varies; ++i) {
        varies = !(get(samples[i]) == first);
    }
    if (!varies) {
        return attribute.Set(first);
    }
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (!attribute.Set(get(samples[i]), SceneNodeAuthoring::frameToTimeCode(edit, frames[i]))) {
            return false;
        }
    }

    return true;
}

QString
geoPinText(const char* text)
{
    return QCoreApplication::translate("GeoPinNode", text);
}

/**
 * @brief The camera at cameraPath of cameraScene, or its first camera when cameraPath is empty,
 * at each of frames, from one composed stage. *inputPath gets the path used.
 **/
bool
sampleInputCamera(const ScenePayload& cameraScene,
                  const std::string& cameraPath,
                  const SceneLoadSetPtr& loadSet,
                  const std::vector<double>& frames,
                  double framesPerSecond,
                  std::vector<PXR_NS::GfCamera>* cameras,
                  std::string* error)
{
    std::string inputPath = cameraPath;
    if (inputPath.empty()) {
        const std::vector<std::string> paths = GeoCameraProjection::cameraPaths(cameraScene, loadSet);
        if (paths.empty()) {
            *error = geoPinText("The Camera input holds no camera.").toStdString();

            return false;
        }
        inputPath = paths.front();
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(cameraScene, loadSet, error);
    const PXR_NS::UsdStageRefPtr inputStage = lease.getStage();
    if (!inputStage) {
        if (error->empty()) {
            *error = geoPinText("USD could not compose the Camera scene.").toStdString();
        }

        return false;
    }
    const PXR_NS::UsdGeomCamera input(inputStage->GetPrimAtPath(PXR_NS::SdfPath(inputPath)));
    if (!input) {
        *error = geoPinText("The Camera input has no camera at %1.").arg(QString::fromStdString(inputPath)).toStdString();

        return false;
    }
    cameras->clear();
    cameras->reserve(frames.size());
    for (double frame : frames) {
        cameras->push_back(input.GetCamera(PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(cameraScene, frame, framesPerSecond))));
    }

    return true;
}
} // anonymous namespace

struct GeoPinNode::Surface {
    GeoDetailConstPtr detail;
    // From the space the transform applies in to world space.
    GeoMatrix4 toWorld = geoMatrixIdentity();
};

struct GeoPinNode::FrameSolve {
    double frame = 0.;
    bool setupOk = false;
    std::string error;
    GeoPinModeEnum mode = eGeoPinModeGeometry;
    GeoMatrix4 toWorld = geoMatrixIdentity();
    GeoTransformParams params;
    bool solveScale = false;
    GeoPinSolveResult result;
    std::vector<int> solvedIds;
    std::vector<int> goneIds;
};

struct GeoPinNode::SolveJob {
    bool allKeyedFrames = false;
    // Read once, so that a Mode change mid-run cannot key some frames on the other mode's knobs.
    GeoPinModeEnum mode = eGeoPinModeGeometry;
    std::vector<double> frames;
    std::size_t next = 0;
    std::vector<GeoPinEditState> before;
    std::vector<GeoPinEntry> pins;
    std::size_t pinCount = 0;
    bool solveScale = false;
    bool solveFocal = false;
    std::vector<std::string> notes;
    std::vector<std::string> failures;
    std::string undoText;
    std::shared_ptr<std::atomic<bool>> abort = std::make_shared<std::atomic<bool>>(false);
    // Cancelled or done, and recorded as an undo step; the worker may not have ended yet.
    bool ended = false;
    std::shared_ptr<void> modal;
    std::thread worker;
};

bool
GeoPinEditState::operator==(const GeoPinEditState& other) const
{
    if (pins != other.pins) {
        return false;
    }
    for (std::size_t i = 0; i < dimensions.size(); ++i) {
        const Dimension& a = dimensions[i];
        const Dimension& b = other.dimensions[i];
        if ((a.animated != b.animated) || (a.keyed != b.keyed) || (a.value != b.value)) {
            return false;
        }
    }

    return true;
}

GeoPinEditCommand::GeoPinEditCommand(const NodePtr& node,
                                     const std::vector<double>& frames,
                                     const std::vector<GeoPinEditState>& before,
                                     const std::vector<GeoPinEditState>& after,
                                     const std::string& text)
    : UndoCommand(text)
    , _node(node)
    , _frames(frames)
    , _before(before)
    , _after(after)
{
}

void
GeoPinEditCommand::undo()
{
    apply(_before);
}

void
GeoPinEditCommand::redo()
{
    if (_firstRedo) {
        _firstRedo = false;

        return;
    }
    apply(_after);
}

void
GeoPinEditCommand::apply(const std::vector<GeoPinEditState>& states)
{
    const NodePtr node = _node.lock();
    GeoPinNode* effect = node ? dynamic_cast<GeoPinNode*>(node->getEffectInstance().get()) : nullptr;
    if (!effect) {
        return;
    }
    for (std::size_t i = 0; (i < _frames.size()) && (i < states.size()); ++i) {
        effect->setEditState(_frames[i], states[i]);
    }
}

const std::array<double, 2>*
GeoPinEntry::keyAt(double frame) const
{
    const std::map<double, std::array<double, 2>>::const_iterator it = keys.lower_bound(frame - kFrameTolerance);
    if ((it == keys.end()) || (it->first > frame + kFrameTolerance)) {
        return nullptr;
    }

    return &it->second;
}

GeoPinNode::GeoPinNode(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPinNode::~GeoPinNode()
{
    if (!_job) {
        return;
    }
    _job->abort->store(true);
    if (_job->worker.joinable()) {
        // The worker let go of the last reference to the node: it ends right after.
        if (_job->worker.get_id() == std::this_thread::get_id()) {
            _job->worker.detach();
        } else {
            _job->worker.join();
        }
    }
    if (_job->modal && qApp && (QThread::currentThread() != qApp->thread())) {
        std::shared_ptr<void> modal = std::move(_job->modal);
        QMetaObject::invokeMethod(qApp, [modal]() mutable { modal.reset(); }, Qt::QueuedConnection);
    }
}

const NodeSpec*
GeoPinNode::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
GeoPinNode::encodePins(const std::vector<GeoPinEntry>& pins)
{
    QJsonArray list;
    for (const GeoPinEntry& pin : pins) {
        QJsonObject object;
        object[QString::fromUtf8("id")] = pin.id;
        object[QString::fromUtf8("prim")] = (double)pin.primitive;
        object[QString::fromUtf8("uv")] = QJsonArray { pin.uv[0], pin.uv[1] };
        QJsonArray keys;
        for (const std::pair<const double, std::array<double, 2>>& key : pin.keys) {
            keys.push_back(QJsonArray { key.first, key.second[0], key.second[1] });
        }
        object[QString::fromUtf8("keys")] = keys;
        list.push_back(object);
    }
    QJsonObject root;
    root[QString::fromUtf8("version")] = 1;
    root[QString::fromUtf8("pins")] = list;

    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

bool
GeoPinNode::decodePins(const std::string& text,
                       std::vector<GeoPinEntry>* pins,
                       std::string* errorMessage)
{
    pins->clear();
    if (text.empty()) {
        return true;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(text), &parseError);
    if (!document.isObject()) {
        *errorMessage = tr("The pin table is not readable: %1.").arg(parseError.errorString()).toStdString();

        return false;
    }
    const QJsonValue list = document.object().value(QString::fromUtf8("pins"));
    if (!list.isArray()) {
        *errorMessage = tr("The pin table holds no pin list.").toStdString();

        return false;
    }
    for (const QJsonValue& value : list.toArray()) {
        const QJsonObject object = value.toObject();
        const QJsonArray uv = object.value(QString::fromUtf8("uv")).toArray();
        const QJsonValue prim = object.value(QString::fromUtf8("prim"));
        if (!value.isObject() || !prim.isDouble() || (uv.size() != 2) || !object.value(QString::fromUtf8("id")).isDouble()) {
            *errorMessage = tr("The pin table holds a malformed pin.").toStdString();
            pins->clear();

            return false;
        }
        GeoPinEntry pin;
        pin.id = object.value(QString::fromUtf8("id")).toInt();
        pin.primitive = (GeoIndex)prim.toDouble();
        pin.uv = { uv.at(0).toDouble(), uv.at(1).toDouble() };
        for (const QJsonValue& keyValue : object.value(QString::fromUtf8("keys")).toArray()) {
            const QJsonArray key = keyValue.toArray();
            if (key.size() != 3) {
                *errorMessage = tr("Pin %1 holds a malformed key.").arg(pin.id).toStdString();
                pins->clear();

                return false;
            }
            pin.keys[key.at(0).toDouble()] = { key.at(1).toDouble(), key.at(2).toDouble() };
        }
        pins->push_back(pin);
    }

    return true;
}

std::vector<GeoPinEntry>
GeoPinNode::getPins() const
{
    std::vector<GeoPinEntry> pins;
    std::string error;
    if (const KnobStringPtr knob = _pins.lock()) {
        if (!decodePins(knob->getValue(), &pins, &error)) {
            pins.clear();
        }
    }

    return pins;
}

void
GeoPinNode::setPins(const std::vector<GeoPinEntry>& pins)
{
    if (const KnobStringPtr knob = _pins.lock()) {
        knob->setValue(encodePins(pins));
    }
}

void
GeoPinNode::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode").toStdString());
    mode->setName(kGeoPinParamMode);
    mode->setHintToolTip(tr("What the solve moves: the geometry, through a fixed camera, or the camera, about the "
                            "geometry as Source places it. In Camera mode the node outputs a scene holding the solved "
                            "camera alone.")
                             .toStdString());
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("geometry", tr("Geometry").toStdString(),
                                 tr("Solve the transform of the geometry.").toStdString()));
    modes.push_back(ChoiceOption("camera", tr("Camera").toStdString(),
                                 tr("Solve the camera.").toStdString()));
    mode->populateChoices(modes);
    mode->setDefaultValue((int)eGeoPinModeGeometry);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobStringPtr primPath = createKnob<KnobString>(tr("Prim Path").toStdString());
    primPath->setName(kGeoPinParamPrimPath);
    primPath->setHintToolTip(tr("With a USD scene on Source: the mesh prim to pin. The solved transform is appended "
                                "to its transform ops.")
                                 .toStdString());
    primPath->setAnimationEnabled(false);
    primPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(primPath);
    _primPath = primPath;

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path").toStdString());
    cameraPath->setName(kGeoPinParamCameraPath);
    cameraPath->setHintToolTip(tr("The path of the camera prim in the scene on the Camera input. Empty uses the "
                                  "scene's first camera.")
                                   .toStdString());
    cameraPath->setAnimationEnabled(false);
    cameraPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(cameraPath);
    _cameraPath = cameraPath;

    KnobStringPtr outputCameraPath = createKnob<KnobString>(tr("Output Camera Path").toStdString());
    outputCameraPath->setName(kGeoPinParamOutputCameraPath);
    outputCameraPath->setHintToolTip(tr("Camera mode: the path of the camera prim the node outputs, the solved camera.")
                                         .toStdString());
    outputCameraPath->setDefaultValue("/cameras/geopin_cam");
    outputCameraPath->setAnimationEnabled(false);
    outputCameraPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(outputCameraPath);
    _outputCameraPath = outputCameraPath;

    KnobBoolPtr solveScale = createKnob<KnobBool>(tr("Solve Scale").toStdString());
    solveScale->setName(kGeoPinParamSolveScale);
    solveScale->setHintToolTip(tr("From three pins, solves Uniform Scale instead of the distance from the camera: "
                                  "through a fixed camera, a larger object further away looks the same, so only one "
                                  "of the two can be solved.")
                                   .toStdString());
    solveScale->setDefaultValue(false);
    solveScale->setAnimationEnabled(false);
    page->addKnob(solveScale);
    _solveScale = solveScale;

    KnobBoolPtr solveFocalLength = createKnob<KnobBool>(tr("Solve Focal Length").toStdString());
    solveFocalLength->setName(kGeoPinParamSolveFocalLength);
    solveFocalLength->setHintToolTip(tr("Camera mode: also solves Focal Length, keeping the aperture. It needs %1 pins "
                                        "keyed at the frame; with fewer the focal length is held, and the solve says so.")
                                         .arg(kMinPinsForFocal)
                                         .toStdString());
    solveFocalLength->setDefaultValue(false);
    solveFocalLength->setAnimationEnabled(false);
    page->addKnob(solveFocalLength);
    _solveFocalLength = solveFocalLength;

    KnobStringPtr pins = createKnob<KnobString>(tr("Pins").toStdString());
    pins->setName(kGeoPinParamPins);
    pins->setHintToolTip(tr("The pins: each one's point on the surface and the plate position it is keyed at, "
                            "per frame.")
                             .toStdString());
    pins->setAnimationEnabled(false);
    pins->setSecret(true);
    page->addKnob(pins);
    _pins = pins;

    _solveFrame = createButton(this, page, tr("Solve Frame"), kGeoPinParamSolveFrame,
                               tr("Solves the transform from the pins keyed at the current frame and keys it there; "
                                  "in Camera mode, Camera Translate, Camera Rotate and, with Solve Focal Length, "
                                  "Focal Length."));
    _solveKeyedFrames = createButton(this, page, tr("Solve Keyed Frames"), kGeoPinParamSolveKeyedFrames,
                                     tr("Solves and keys the transform at every frame a pin is keyed at, in order; "
                                        "in Camera mode, the camera knobs."));
    _clearPins = createButton(this, page, tr("Clear Pins"), kGeoPinParamClearPins,
                              tr("Removes every pin. The transform, or in Camera mode the camera knobs, keep "
                                 "their keys."));
    _removeKey = createButton(this, page, tr("Remove Key"), kGeoPinParamRemoveKey,
                              tr("Removes the pins' keys at the current frame, and the transform's key there, or "
                                 "in Camera mode the camera knobs' keys."));
    _exportCamera = createButton(this, page, tr("Export Camera"), kGeoPinParamExportCamera,
                                 tr("Camera mode: makes a USDCamera beside this node with the solved camera keyed on "
                                    "it, at every frame Camera Translate, Camera Rotate or Focal Length is keyed at. "
                                    "Its aperture and clipping are the Camera input's."));
    _exportTransform = createButton(this, page, tr("Export Transform"), kGeoPinParamExportTransform,
                                    tr("Geometry mode: makes a node beside this one, its input on the Source input's "
                                       "node, that moves the Source as this node does: a GeoTransform for native "
                                       "geometry, or for a USD scene a USDEditTransform appending the transform to "
                                       "the prim at Prim Path. Translate, Rotate, Scale, Uniform Scale and Pivot keep "
                                       "their keys, or their values where they have none, and the rotate order is "
                                       "copied. An expression or link is not carried: its value at the current "
                                       "frame is copied."));

    _translate = createVectorKnob(this, page, tr("Translate"), kGeoPinParamTranslate,
                                  tr("The move along the X, Y and Z axes, applied last. Solved."), 3, 0.);
    _rotate = createVectorKnob(this, page, tr("Rotate"), kGeoPinParamRotate,
                               tr("Rotations about the X, Y and Z axes, in degrees, applied in the rotate order. "
                                  "Solved."),
                               3, 0.);
    _scale = createVectorKnob(this, page, tr("Scale"), kGeoPinParamScale,
                              tr("Scale along the X, Y and Z axes, multiplied by the uniform scale. Not solved."), 3, 1.);
    _uniformScale = createVectorKnob(this, page, tr("Uniform Scale"), kGeoPinParamUniformScale,
                                     tr("Scale along every axis, multiplied into the scale. Solved when Solve Scale is "
                                        "on."),
                                     1, 1.);

    _rotateOrder = createRotateOrderKnob(this, page, tr("Rotate Order"), kGeoPinParamRotateOrder,
                                         tr("The order Rotate's three rotations are applied in: XYZ turns about X "
                                            "first, then Y, then Z."));

    _pivot = createVectorKnob(this, page, tr("Pivot"), kGeoPinParamPivot,
                              tr("The point the rotation and scale are about. Not solved."), 3, 0.);

    _cameraTranslate = createVectorKnob(this, page, tr("Camera Translate"), kGeoPinParamCameraTranslate,
                                        tr("Camera mode: the camera's position in world space. Solved. Until it or "
                                           "Camera Rotate has a key, the Camera input's camera is used."),
                                        3, 0.);
    _cameraRotate = createVectorKnob(this, page, tr("Camera Rotate"), kGeoPinParamCameraRotate,
                                     tr("Camera mode: the camera's rotations about the X, Y and Z axes, in degrees, "
                                        "applied in the camera rotate order. Solved. Until it or Camera Translate has a key, "
                                        "the Camera input's camera is used."),
                                     3, 0.);
    _cameraRotateOrder = createRotateOrderKnob(this, page, tr("Camera Rotate Order"), kGeoPinParamCameraRotateOrder,
                                               tr("Camera mode: the order Camera Rotate's three rotations are applied "
                                                  "in: XYZ turns about X first, then Y, then Z. The exported camera "
                                                  "uses it too."));
    _focalLength = createVectorKnob(this, page, tr("Focal Length"), kGeoPinParamFocalLength,
                                    tr("Camera mode: the camera's focal length, in millimetres, as USDCamera's. "
                                       "Solved when Solve Focal Length is on. Until it has a key, the Camera "
                                       "input's focal length is used."),
                                    1, 50.);
    _focalLength.lock()->setMinimum(kMinFocalLengthMillimetres);
    refreshModeKnobs();
}

GeoPinModeEnum
GeoPinNode::getMode() const
{
    const KnobChoicePtr mode = _mode.lock();

    return (mode && (mode->getValue() == (int)eGeoPinModeCamera)) ? eGeoPinModeCamera : eGeoPinModeGeometry;
}

void
GeoPinNode::refreshModeKnobs()
{
    const bool camera = getMode() == eGeoPinModeCamera;
    const KnobIPtr geometryKnobs[] = { _exportTransform.lock(), _solveScale.lock(), _translate.lock(), _rotate.lock(), _scale.lock(), _uniformScale.lock(), _rotateOrder.lock(), _pivot.lock() };
    for (const KnobIPtr& knob : geometryKnobs) {
        if (knob) {
            knob->setSecret(camera);
        }
    }
    const KnobIPtr cameraKnobs[] = { _exportCamera.lock(), _outputCameraPath.lock(), _solveFocalLength.lock(), _cameraTranslate.lock(), _cameraRotate.lock(), _cameraRotateOrder.lock(), _focalLength.lock() };
    for (const KnobIPtr& knob : cameraKnobs) {
        if (knob) {
            knob->setSecret(!camera);
        }
    }
}

void
GeoPinNode::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshModeKnobs();
    const NodePtr node = getNode();
    if (node && (node->getEffectiveOutputDataKind() != resolveOutputDataKind(nullptr))) {
        node->invalidateEffectiveOutputDataKindCache();
    }
}

DataKindEnum
GeoPinNode::resolveOutputDataKind(bool* isAmbiguous) const
{
    if (getMode() != eGeoPinModeCamera) {
        return NativeEffectBase::resolveOutputDataKind(isAmbiguous);
    }
    if (isAmbiguous) {
        *isAmbiguous = false;
    }

    return eDataKindScene;
}

bool
GeoPinNode::inputParticipatesInDataKindPropagation(int inputNb) const
{
    return (inputNb != kGeoPinInputSource) || (getMode() != eGeoPinModeCamera);
}

GeoTransformParams
GeoPinNode::getTransformParams(double time,
                               ViewSpec view) const
{
    GeoTransformParams p;
    for (int d = 0; d < 3; ++d) {
        p.translate[d] = valueAt<double>(_translate, p.translate[d], time, view, d);
        p.rotate[d] = valueAt<double>(_rotate, p.rotate[d], time, view, d);
        p.scale[d] = valueAt<double>(_scale, p.scale[d], time, view, d);
        p.pivot[d] = valueAt<double>(_pivot, p.pivot[d], time, view, d);
    }
    p.uniformScale = valueAt<double>(_uniformScale, p.uniformScale, time, view);
    const int order = valueAt<int>(_rotateOrder, (int)p.rotateOrder, time, view);
    if ((order >= eGeoRotateOrderXYZ) && (order <= eGeoRotateOrderZYX)) {
        p.rotateOrder = (GeoRotateOrderEnum)order;
    }

    return p;
}

GeoTransformParams
GeoPinNode::getSurfaceParams(double time,
                             ViewSpec view) const
{
    return (getMode() == eGeoPinModeCamera) ? GeoTransformParams() : getTransformParams(time, view);
}

GeoPinCameraParams
GeoPinNode::getCameraParams(double time,
                            ViewSpec view) const
{
    GeoPinCameraParams params;
    const KnobDoublePtr translate = _cameraTranslate.lock();
    const KnobDoublePtr rotate = _cameraRotate.lock();
    const KnobDoublePtr focalLength = _focalLength.lock();
    if (translate && rotate && (SceneNodeAuthoring::isAnimated(translate) || SceneNodeAuthoring::isAnimated(rotate))) {
        std::array<double, 3> t;
        std::array<double, 3> r;
        for (int d = 0; d < 3; ++d) {
            t[d] = translate->getValueAtTime(time, d, view);
            r[d] = rotate->getValueAtTime(time, d, view);
        }
        GeoRotateOrderEnum order = eGeoRotateOrderXYZ;
        const int orderValue = valueAt<int>(_cameraRotateOrder, (int)order, time, view);
        if ((orderValue >= eGeoRotateOrderXYZ) && (orderValue <= eGeoRotateOrderZYX)) {
            order = (GeoRotateOrderEnum)orderValue;
        }
        params.cameraToWorld = geoComposeTransform(t, r, { 1., 1., 1. }, { 0., 0., 0. }, order);
    }
    if (focalLength && SceneNodeAuthoring::isAnimated(focalLength)) {
        params.focalLength = focalLength->getValueAtTime(time, 0, view) / getMillimetresPerCameraUnit();
    }

    return params;
}

GeoPinCamera
GeoPinNode::cameraOf(const GeoPinSetup& setup,
                     const GeoPinCameraParams& params)
{
    GeoPinCamera camera = setup.inputCamera;
    if (params.cameraToWorld) {
        if (const std::optional<GeoMatrix4> worldToCamera = geoMatrixInverse(*params.cameraToWorld)) {
            camera.worldToCamera = geoMatrixMultiply(*worldToCamera, setup.toWorld);
        }
    }
    if (params.focalLength) {
        camera.focalLength = *params.focalLength;
    }

    return camera;
}

bool
GeoPinNode::inputRefusesDataKind(int inputNb,
                                 DataKindEnum kind,
                                 std::string* reason) const
{
    if ((inputNb != kGeoPinInputSource) || (kind == eDataKindGeometry) || (kind == eDataKindScene) || (kind == eDataKindPolymorphic)) {
        return false;
    }
    if (reason) {
        *reason = tr("%1 pins native geometry or a USD scene, not images.").arg(QString::fromUtf8(kNodeSpec.label.data(), (int)kNodeSpec.label.size())).toStdString();
    }

    return true;
}

std::string
GeoPinNode::getOpName() const
{
    return kOpPrefix + getScriptName_mt_safe();
}

void
GeoPinNode::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    // The op name is the node's name: the layer must be authored again under the new one.
    invalidateSceneLayer();
    if (NodePtr node = getNode()) {
        node->markHashDirty();
    }
}

void
GeoPinNode::appendNodeContentHash(ContentHasher& h) const
{
    h.appendString(getOpName());
}

std::string
GeoPinNode::getSolveReport() const
{
    std::lock_guard<std::mutex> l(_reportLock);

    return _solveReport;
}

void
GeoPinNode::setSolveReport(const std::string& report)
{
    {
        std::lock_guard<std::mutex> l(_reportLock);
        _solveReport = report;
    }
    showMessages();
}

void
GeoPinNode::showMessages()
{
    if (!getInput(kGeoPinInputCamera)) {
        setPersistentMessage(eMessageTypeError, tr("Connect a camera to the Camera input.").toStdString());

        return;
    }
    const std::string report = getSolveReport();
    if (report.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, report);
    }
}

bool
GeoPinNode::readSurface(double frame,
                        ViewIdx view,
                        Surface* surface,
                        std::string* errorMessage)
{
    const EffectInstancePtr source = getInput(kGeoPinInputSource);
    if (!source) {
        *errorMessage = tr("Connect geometry or a USD scene to the Source input.").toStdString();

        return false;
    }
    std::string inputError;
    if (!source->producesSceneData()) {
        GeoDetailConstPtr detail;
        if ((source->evaluateGeometry(EvaluateGeometryArgs(frame, view), &detail, &inputError) != eRenderRoIRetCodeOk) || !detail) {
            *errorMessage = inputError.empty() ? tr("The Source geometry could not be computed.").toStdString() : inputError;

            return false;
        }
        surface->detail = detail;
        surface->toWorld = geoMatrixIdentity();

        return true;
    }

    ScenePayload scene;
    if (source->evaluateScene(EvaluateSceneArgs(frame, view), &scene, &inputError) != eRenderRoIRetCodeOk) {
        *errorMessage = inputError.empty() ? tr("The Source scene could not be computed.").toStdString() : inputError;

        return false;
    }
    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    const SceneLoadSetPtr loadSet = SceneLoadSet::withPaths(SceneEvaluationContext::current().loadSet, std::vector<std::string>(1, path.GetString()));
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, loadSet, errorMessage);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the Source scene.").toStdString();
        }

        return false;
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
    if (!prim || !prim.IsA<PXR_NS::UsdGeomMesh>()) {
        *errorMessage = tr("The Source scene has no mesh at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(scene, frame, getApp()->getProjectFrameRate()));
    GeoDetailBuilder builder;
    std::vector<std::string> warnings;
    if (!geoUsdReadPrim(prim, time, nullptr, builder, &warnings, errorMessage)) {
        return false;
    }
    surface->detail = std::make_shared<const GeoDetail>(builder.finish());
    surface->toWorld = geoMatrixFromUsd(PXR_NS::UsdGeomXformable(prim).ComputeLocalToWorldTransform(time));

    return true;
} // GeoPinNode::readSurface

bool
GeoPinNode::readInputCamera(double frame,
                            ViewIdx view,
                            GeoPinCamera* camera,
                            std::string* errorMessage,
                            std::array<double, 2>* clippingRange)
{
    const EffectInstancePtr cameraInput = getInput(kGeoPinInputCamera);
    if (!cameraInput) {
        *errorMessage = tr("Connect a camera to the Camera input.").toStdString();

        return false;
    }
    ScenePayload scene;
    std::string inputError;
    if (cameraInput->evaluateScene(EvaluateSceneArgs(frame, view), &scene, &inputError) != eRenderRoIRetCodeOk) {
        *errorMessage = inputError.empty() ? tr("The Camera scene could not be computed.").toStdString() : inputError;

        return false;
    }
    const KnobStringPtr cameraPath = _cameraPath.lock();
    std::string usedPath;

    return GeoCameraProjection::pinholeCamera(scene, cameraPath ? cameraPath->getValue() : std::string(), frame,
                                              getApp()->getProjectFrameRate(), camera, &usedPath, errorMessage,
                                              SceneEvaluationContext::current().loadSet, clippingRange);
}

bool
GeoPinNode::readCamera(double frame,
                       ViewIdx view,
                       const Surface& surface,
                       GeoPinCamera* camera,
                       std::string* errorMessage,
                       std::array<double, 2>* clippingRange)
{
    if (!readInputCamera(frame, view, camera, errorMessage, clippingRange)) {
        return false;
    }

    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    int width = format.width();
    int height = format.height();
    double pixelAspect = format.getPixelAspectRatio();
    if (const EffectInstancePtr plate = getInput(kGeoPinInputPlate)) {
        if (const NodeMetadataConstPtr metadata = plate->getRenderMetadata(frame, view)) {
            const RectI& plateFormat = metadata->getOutputFormat();
            if (!plateFormat.isNull()) {
                width = plateFormat.width();
                height = plateFormat.height();
                pixelAspect = metadata->getPixelAspectRatio(-1);
            }
        }
    }
    camera->imageWidth = width;
    camera->imageHeight = height;
    camera->pixelAspect = (pixelAspect > 0.) ? pixelAspect : 1.;

    if (!isSimilarity(surface.toWorld)) {
        *errorMessage = tr("The prim's transform shears or scales unevenly; GeoPin cannot solve through it.").toStdString();

        return false;
    }
    if (!isSimilarity(camera->worldToCamera)) {
        *errorMessage = tr("The camera's transform shears or scales unevenly; GeoPin cannot solve through it.").toStdString();

        return false;
    }
    camera->worldToCamera = geoMatrixMultiply(camera->worldToCamera, surface.toWorld);

    return true;
} // GeoPinNode::readCamera

bool
GeoPinNode::getSolveCamera(double frame,
                           ViewIdx view,
                           GeoPinCamera* camera,
                           std::string* errorMessage)
{
    GeoPinSetup setup;
    if (!getSetup(frame, view, &setup, errorMessage)) {
        return false;
    }
    *camera = setup.camera;

    return true;
}

bool
GeoPinNode::getAnchors(double frame,
                       ViewIdx view,
                       const std::vector<GeoPinEntry>& pins,
                       std::vector<std::optional<std::array<double, 3>>>* anchors,
                       std::string* errorMessage)
{
    Surface surface;
    if (!readSurface(frame, view, &surface, errorMessage)) {
        return false;
    }
    const GeoTransformParams params = getSurfaceParams(frame, ViewSpec(view));
    anchors->clear();
    for (const GeoPinEntry& pin : pins) {
        anchors->push_back(anchorOf(*surface.detail, params, pin));
    }

    return true;
}

bool
GeoPinNode::getSetup(double frame,
                     ViewIdx view,
                     GeoPinSetup* setup,
                     std::string* errorMessage)
{
    const GeoPinModeEnum mode = getMode();

    return getSetup(frame, view, mode, (mode == eGeoPinModeCamera) ? getCameraParams(frame, ViewSpec(view)) : GeoPinCameraParams(), setup, errorMessage);
}

bool
GeoPinNode::getSetup(double frame,
                     ViewIdx view,
                     GeoPinModeEnum mode,
                     const GeoPinCameraParams& cameraParams,
                     GeoPinSetup* setup,
                     std::string* errorMessage)
{
    Surface surface;
    GeoPinSetup out;
    out.frame = frame;
    if (!readSurface(frame, view, &surface, errorMessage) || !readCamera(frame, view, surface, &out.camera, errorMessage, &out.clippingRange)) {
        return false;
    }
    out.toWorld = surface.toWorld;
    out.surface = surface.detail;
    out.mode = mode;
    out.inputCamera = out.camera;
    if (out.mode == eGeoPinModeCamera) {
        out.camera = cameraOf(out, cameraParams);
    }
    *setup = out;

    return true;
}

GeoPinWire
GeoPinNode::wireOf(const GeoDetail& surface)
{
    GeoPinWire wire;
    const std::vector<std::array<double, 3>> positions = geoPointPositions(surface);
    std::vector<std::uint32_t> pointIndex(positions.size(), std::numeric_limits<std::uint32_t>::max());
    std::vector<std::array<std::uint32_t, 2>> edges;
    const auto indexOf = [&](GeoOffset point) {
        std::uint32_t& index = pointIndex[(std::size_t)point];
        if (index == std::numeric_limits<std::uint32_t>::max()) {
            index = (std::uint32_t)wire.points.size();
            wire.points.push_back(positions[(std::size_t)point]);
        }

        return index;
    };
    surface.primitiveMap().forEachLive([&](GeoIndex primitive, GeoOffset offset) {
        if (!isPinnablePrimitive(surface, primitive)) {
            return;
        }
        const GeoVertexRange range = surface.primitiveVertices(offset);
        for (GeoOffset v = 0; v < range.count; ++v) {
            const GeoOffset a = surface.vertexPoint(range.start + v);
            const GeoOffset b = surface.vertexPoint(range.start + (v + 1) % range.count);
            if ((a < 0) || (b < 0) || ((std::size_t)a >= positions.size()) || ((std::size_t)b >= positions.size()) || (a == b)) {
                continue;
            }
            const std::uint32_t ia = indexOf(a);
            const std::uint32_t ib = indexOf(b);
            edges.push_back({ std::min(ia, ib), std::max(ia, ib) });
        }
    });
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    wire.edges = std::move(edges);

    return wire;
}

double
GeoPinNode::getMillimetresPerCameraUnit() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const double metersPerUnit = project ? project->getProjectMetersPerUnit() : 1.;

    return (std::isfinite(metersPerUnit) && (metersPerUnit > 0.)) ? 100. * metersPerUnit : 100.;
}

bool
GeoPinNode::getSolveScale() const
{
    const KnobBoolPtr solveScale = _solveScale.lock();

    return solveScale && solveScale->getValue();
}

bool
GeoPinNode::getSolveFocalLength() const
{
    const KnobBoolPtr solveFocalLength = _solveFocalLength.lock();

    return solveFocalLength && solveFocalLength->getValue();
}

GeoPinPose
GeoPinNode::poseOf(const GeoTransformParams& params)
{
    const GeoMatrix4 rotation = geoComposeTransform({ 0., 0., 0. }, params.rotate, { 1., 1., 1. }, { 0., 0., 0. }, params.rotateOrder);
    GeoPinPose pose;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            pose.rotation[(std::size_t)(r * 3 + c)] = rotation[(std::size_t)(r * 4 + c)];
        }
        pose.translation[r] = params.translate[r] + params.pivot[r];
    }
    pose.scale = params.uniformScale;

    return pose;
}

std::optional<std::array<double, 3>>
GeoPinNode::anchorOf(const GeoDetail& surface,
                     const GeoTransformParams& params,
                     const GeoPinEntry& pin)
{
    const std::shared_ptr<const GeoBVH> bvh = surface.bvh();
    std::array<double, 3> p;
    if (!bvh || !isPinnablePrimitive(surface, pin.primitive) || !bvh->position(pin.primitive, pin.uv, p)) {
        return std::nullopt;
    }
    std::array<double, 3> anchor;
    for (int d = 0; d < 3; ++d) {
        anchor[d] = params.scale[d] * (p[d] - params.pivot[d]);
    }

    return anchor;
}

bool
GeoPinNode::pickSurface(const GeoPinSetup& setup,
                        const GeoTransformParams& params,
                        const std::array<double, 2>& pixel,
                        GeoIndex* primitive,
                        std::array<double, 2>* uv)
{
    const GeoPinCamera& camera = setup.camera;
    if (!setup.surface || !(camera.imageWidth > 0) || !(camera.horizontalAperture > 0.) || !(camera.focalLength > 0.) || !(camera.pixelAspect > 0.)) {
        return false;
    }
    const std::shared_ptr<const GeoBVH> bvh = setup.surface->bvh();
    if (!bvh) {
        return false;
    }
    GeoMatrix4 surfaceToAnchor = geoMatrixIdentity();
    for (int d = 0; d < 3; ++d) {
        surfaceToAnchor[(std::size_t)(d * 4 + d)] = params.scale[d];
        surfaceToAnchor[(std::size_t)(d * 4 + 3)] = -params.scale[d] * params.pivot[d];
    }
    const GeoMatrix4 surfaceToCamera = geoMatrixMultiply(camera.worldToCamera, geoMatrixMultiply(geoPinPoseMatrix(poseOf(params)), surfaceToAnchor));
    const std::optional<GeoMatrix4> cameraToSurface = geoMatrixInverse(surfaceToCamera);
    if (!cameraToSurface) {
        return false;
    }
    // The inverse of the projection GeoPinSolve.h documents, at a depth of one.
    const double filmPerPixel = camera.horizontalAperture / camera.imageWidth;
    const double filmX = (pixel[0] - 0.5 * camera.imageWidth) * filmPerPixel + camera.horizontalApertureOffset;
    const double filmY = (pixel[1] - 0.5 * camera.imageHeight) * filmPerPixel / camera.pixelAspect + camera.verticalApertureOffset;
    const std::array<double, 3> origin = geoTransformPoint(*cameraToSurface, { 0., 0., 0. });
    const std::array<double, 3> ahead = geoTransformPoint(*cameraToSurface, { filmX / camera.focalLength, filmY / camera.focalLength, -1. });
    const std::array<double, 3> direction { ahead[0] - origin[0], ahead[1] - origin[1], ahead[2] - origin[2] };
    const GeoBVH::Hit hit = bvh->intersect(origin, direction);
    if ((hit.primitive < 0) || !isPinnablePrimitive(*setup.surface, hit.primitive)) {
        return false;
    }
    *primitive = hit.primitive;
    *uv = hit.uv;

    return true;
}

GeoPinSolveResult
GeoPinNode::solvePins(const GeoPinSetup& setup,
                      const GeoTransformParams& params,
                      bool solveScale,
                      bool solveFocal,
                      const std::vector<GeoPinEntry>& pins,
                      const std::atomic<bool>* abort,
                      std::vector<int>* solvedIds,
                      std::vector<int>* goneIds)
{
    solvedIds->clear();
    goneIds->clear();
    std::vector<GeoPin> solverPins;
    for (const GeoPinEntry& pin : pins) {
        const std::optional<std::array<double, 3>> anchor = setup.surface ? anchorOf(*setup.surface, params, pin) : std::nullopt;
        if (!anchor) {
            goneIds->push_back(pin.id);
            continue;
        }
        const std::array<double, 2>* pixel = pin.keyAt(setup.frame);
        if (!pixel) {
            continue;
        }
        GeoPin solverPin;
        solverPin.anchor = *anchor;
        solverPin.pixel = *pixel;
        solverPins.push_back(solverPin);
        solvedIds->push_back(pin.id);
    }
    GeoPinSolveOptions options;
    if (setup.mode == eGeoPinModeCamera) {
        options.target = GeoPinSolveTarget::eCameraPose;
        options.solveFocal = solveFocal;
        options.focalReference = setup.inputCamera.focalLength;
    } else {
        options.solveScale = solveScale;
    }
    options.abort = abort;
    if (solverPins.empty()) {
        GeoPinSolveResult result;
        result.pose = poseOf(params);
        result.camera = setup.camera;
        result.status = GeoPinSolveStatus::eNoUsablePins;

        return result;
    }

    return geoPinSolve(setup.camera, solverPins, poseOf(params), options);
}

bool
GeoPinNode::applyPose(double frame,
                      const GeoTransformParams& params,
                      const GeoPinPose& pose,
                      bool solveScale)
{
    GeoMatrix4 rotation = geoMatrixIdentity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            rotation[(std::size_t)(r * 4 + c)] = pose.rotation[(std::size_t)(r * 3 + c)];
        }
    }
    const std::array<double, 3> angles = geoDecomposeRotation(rotation, params.rotateOrder, params.rotate);
    const KnobDoublePtr translate = _translate.lock();
    const KnobDoublePtr rotate = _rotate.lock();
    const KnobDoublePtr uniformScale = _uniformScale.lock();
    if (!translate || !rotate || !uniformScale) {
        return false;
    }
    for (int d = 0; d < 3; ++d) {
        translate->setValueAtTimeFromPlugin(frame, pose.translation[d] - params.pivot[d], ViewSpec::all(), d);
        rotate->setValueAtTimeFromPlugin(frame, angles[d], ViewSpec::all(), d);
    }
    if (solveScale) {
        uniformScale->setValueAtTimeFromPlugin(frame, pose.scale, ViewSpec::all(), 0);
    }

    return true;
}

bool
GeoPinNode::applyCamera(double frame,
                        const GeoMatrix4& toWorld,
                        const GeoPinSolveResult& result)
{
    const KnobDoublePtr translate = _cameraTranslate.lock();
    const KnobDoublePtr rotate = _cameraRotate.lock();
    const KnobDoublePtr focalLength = _focalLength.lock();
    const std::optional<GeoMatrix4> cameraToSolve = geoMatrixInverse(result.camera.worldToCamera);
    if (!translate || !rotate || !focalLength || !cameraToSolve) {
        return false;
    }
    const GeoMatrix4 cameraToWorld = geoMatrixMultiply(toWorld, *cameraToSolve);
    // A prim's uniform scale in toWorld carries into cameraToWorld, which the knobs cannot hold.
    GeoMatrix4 rotation = geoMatrixIdentity();
    for (int c = 0; c < 3; ++c) {
        const double length = std::sqrt(cameraToWorld[(std::size_t)c] * cameraToWorld[(std::size_t)c] + cameraToWorld[(std::size_t)(4 + c)] * cameraToWorld[(std::size_t)(4 + c)] + cameraToWorld[(std::size_t)(8 + c)] * cameraToWorld[(std::size_t)(8 + c)]);
        if (!(length > 0.)) {
            return false;
        }
        for (int r = 0; r < 3; ++r) {
            rotation[(std::size_t)(r * 4 + c)] = cameraToWorld[(std::size_t)(r * 4 + c)] / length;
        }
    }
    GeoRotateOrderEnum order = eGeoRotateOrderXYZ;
    const int orderValue = valueAt<int>(_cameraRotateOrder, (int)order, frame, ViewSpec(0));
    if ((orderValue >= eGeoRotateOrderXYZ) && (orderValue <= eGeoRotateOrderZYX)) {
        order = (GeoRotateOrderEnum)orderValue;
    }
    std::array<double, 3> hint;
    for (int d = 0; d < 3; ++d) {
        hint[d] = rotate->getValueAtTime(frame, d, ViewSpec(0));
    }
    const std::array<double, 3> angles = geoDecomposeRotation(rotation, order, hint);
    for (int d = 0; d < 3; ++d) {
        translate->setValueAtTimeFromPlugin(frame, cameraToWorld[(std::size_t)(d * 4 + 3)], ViewSpec::all(), d);
        rotate->setValueAtTimeFromPlugin(frame, angles[d], ViewSpec::all(), d);
    }
    if (result.focal == GeoPinFocalStatus::eSolved) {
        focalLength->setValueAtTimeFromPlugin(frame, result.camera.focalLength * getMillimetresPerCameraUnit(), ViewSpec::all(), 0);
    }

    return true;
}

GeoPinEditState
GeoPinNode::getEditState(double frame) const
{
    GeoPinEditState state;
    if (const KnobStringPtr pins = _pins.lock()) {
        state.pins = pins->getValue();
    }
    const KnobDoublePtr knobs[] = { _translate.lock(), _rotate.lock(), _uniformScale.lock(), _cameraTranslate.lock(), _cameraRotate.lock(), _focalLength.lock() };
    std::size_t index = 0;
    for (int k = 0; k < 6; ++k) {
        const KnobDoublePtr& knob = knobs[k];
        const int dimensions = ((k == 2) || (k == 5)) ? 1 : 3;
        for (int d = 0; d < dimensions; ++d, ++index) {
            if (!knob) {
                continue;
            }
            GeoPinEditState::Dimension& out = state.dimensions[index];
            out.animated = knob->isAnimated(d, ViewSpec(0));
            out.keyed = out.animated && hasKeyAt(knob, d, frame);
            out.value = knob->getValueAtTime(frame, d, ViewSpec(0));
        }
    }

    return state;
}

void
GeoPinNode::setEditState(double frame,
                         const GeoPinEditState& state)
{
    // Setting a dimension to what it holds would still re-key it.
    const GeoPinEditState current = getEditState(frame);
    beginChanges();
    if (const KnobStringPtr pins = _pins.lock()) {
        if (pins->getValue() != state.pins) {
            pins->setValue(state.pins);
        }
    }
    const KnobDoublePtr knobs[] = { _translate.lock(), _rotate.lock(), _uniformScale.lock(), _cameraTranslate.lock(), _cameraRotate.lock(), _focalLength.lock() };
    std::size_t index = 0;
    for (int k = 0; k < 6; ++k) {
        const KnobDoublePtr& knob = knobs[k];
        const int dimensions = ((k == 2) || (k == 5)) ? 1 : 3;
        for (int d = 0; d < dimensions; ++d, ++index) {
            if (!knob) {
                continue;
            }
            const GeoPinEditState::Dimension& in = state.dimensions[index];
            const GeoPinEditState::Dimension& now = current.dimensions[index];
            if ((in.animated == now.animated) && (in.keyed == now.keyed) && ((in.animated && !in.keyed) || (in.value == now.value))) {
                continue;
            }
            const KnobIPtr base = knob;
            if (!in.animated) {
                if (knob->isAnimated(d, ViewSpec(0))) {
                    base->removeAnimation(ViewSpec::all(), d);
                }
                knob->setValueFromPlugin(in.value, ViewSpec::all(), d);
            } else if (in.keyed) {
                knob->setValueAtTimeFromPlugin(frame, in.value, ViewSpec::all(), d);
            } else if (hasKeyAt(knob, d, frame)) {
                base->deleteValueAtTime(eCurveChangeReasonInternal, frame, ViewSpec::all(), d, false);
            }
        }
    }
    endChanges();
}

std::vector<GeoPinEditState>
GeoPinNode::getEditStates(const std::vector<double>& frames) const
{
    std::vector<GeoPinEditState> states;
    for (double frame : frames) {
        states.push_back(getEditState(frame));
    }

    return states;
}

void
GeoPinNode::pushEdit(const std::vector<double>& frames,
                     const std::vector<GeoPinEditState>& before,
                     const std::string& text)
{
    const std::vector<GeoPinEditState> after = getEditStates(frames);
    if (after == before) {
        return;
    }
    pushUndoCommand(new GeoPinEditCommand(getNode(), frames, before, after, text));
}

std::set<double>
GeoPinNode::keyedFrames(const std::vector<GeoPinEntry>& pins) const
{
    std::set<double> frames;
    for (const GeoPinEntry& pin : pins) {
        for (const std::pair<const double, std::array<double, 2>>& key : pin.keys) {
            frames.insert(key.first);
        }
    }

    return frames;
}

GeoPinNode::FrameSolve
GeoPinNode::computeFrame(double frame,
                         GeoPinModeEnum mode,
                         const GeoTransformParams& params,
                         const GeoPinCameraParams& cameraParams,
                         bool solveScale,
                         bool solveFocal,
                         const std::vector<GeoPinEntry>& pins,
                         const std::atomic<bool>* abort)
{
    FrameSolve out;
    out.frame = frame;
    out.params = params;
    out.solveScale = solveScale;
    GeoPinSetup setup;
    if (!getSetup(frame, ViewIdx(0), mode, cameraParams, &setup, &out.error)) {
        return out;
    }
    out.setupOk = true;
    out.mode = setup.mode;
    out.toWorld = setup.toWorld;
    out.result = solvePins(setup, params, solveScale, solveFocal, pins, abort, &out.solvedIds, &out.goneIds);

    return out;
}

bool
GeoPinNode::applyFrameSolve(const FrameSolve& solve,
                            std::vector<GeoPinEntry>* pins,
                            std::vector<std::string>* notes,
                            std::string* errorMessage)
{
    const double frame = solve.frame;
    if (!solve.setupOk) {
        *errorMessage = solve.error;

        return false;
    }
    const std::vector<int>& gone = solve.goneIds;
    if (!gone.empty()) {
        notes->push_back(tr("Pins %1 were removed: their primitives are gone from the Source.").arg(QString::fromStdString(joinIds(gone))).toStdString());
        const std::set<int> goneSet(gone.begin(), gone.end());
        pins->erase(std::remove_if(pins->begin(), pins->end(), [&goneSet](const GeoPinEntry& pin) { return goneSet.count(pin.id) != 0; }), pins->end());
    }
    if (solve.solvedIds.empty()) {
        *errorMessage = tr("No pin is keyed at frame %1.").arg(frame).toStdString();

        return false;
    }

    const GeoPinSolveResult& result = solve.result;
    std::vector<int> behind;
    for (std::size_t i = 0; (i < result.pins.size()) && (i < solve.solvedIds.size()); ++i) {
        if (result.pins[i].status == GeoPinStatus::eBehindCamera) {
            behind.push_back(solve.solvedIds[i]);
        }
    }
    if (!behind.empty()) {
        notes->push_back(tr("At frame %1, pins %2 are behind the camera and were left out.").arg(frame).arg(QString::fromStdString(joinIds(behind))).toStdString());
    }
    switch (result.status) {
    case GeoPinSolveStatus::eConverged:
    case GeoPinSolveStatus::eIterationLimit:
        break;
    case GeoPinSolveStatus::eNoUsablePins:
        *errorMessage = tr("No pin keyed at frame %1 is in front of the camera.").arg(frame).toStdString();

        return false;
    case GeoPinSolveStatus::eInvalidCamera:
        *errorMessage = tr("The camera cannot be solved through at frame %1.").arg(frame).toStdString();

        return false;
    case GeoPinSolveStatus::eCancelled:
    case GeoPinSolveStatus::eFailed:
        *errorMessage = tr("The solve failed at frame %1.").arg(frame).toStdString();

        return false;
    }
    if (result.focal == GeoPinFocalStatus::eHeldNeedsMorePins) {
        notes->push_back(tr("At frame %1, the focal length was held: solving it needs %2 pins, %3 were used.")
                             .arg(frame)
                             .arg(kMinPinsForFocal)
                             .arg(result.usedPins)
                             .toStdString());
    }
    const bool applied = (solve.mode == eGeoPinModeCamera) ? applyCamera(frame, solve.toWorld, result) : applyPose(frame, solve.params, result.pose, solve.solveScale);
    if (!applied) {
        *errorMessage = tr("The solve could not be keyed at frame %1.").arg(frame).toStdString();

        return false;
    }

    return true;
} // GeoPinNode::applyFrameSolve

bool
GeoPinNode::solveFrameNoReport(double frame,
                               std::vector<GeoPinEntry>* pins,
                               std::vector<std::string>* notes,
                               std::string* errorMessage)
{
    const GeoPinModeEnum mode = getMode();
    const GeoTransformParams params = (mode == eGeoPinModeCamera) ? GeoTransformParams() : getTransformParams(frame, ViewSpec(0));
    const FrameSolve solve = computeFrame(frame, mode, params, getCameraParams(frame, ViewSpec(0)), getSolveScale(), getSolveFocalLength(), *pins, nullptr);

    return applyFrameSolve(solve, pins, notes, errorMessage);
}

std::string
GeoPinNode::finishSolve(const std::vector<double>& frames,
                        const std::vector<GeoPinEditState>& before,
                        const std::vector<GeoPinEntry>& pins,
                        std::size_t pinCount,
                        const std::vector<std::string>& notes,
                        const std::vector<std::string>& failures,
                        const std::string& undoText)
{
    if (pins.size() != pinCount) {
        setPins(pins);
    }
    pushEdit(frames, before, undoText);
    QStringList lines;
    for (const std::string& note : notes) {
        lines.push_back(QString::fromStdString(note));
    }
    for (const std::string& failure : failures) {
        lines.push_back(QString::fromStdString(failure));
    }
    const std::string report = lines.join(QString::fromUtf8("\n")).toStdString();
    setSolveReport(report);

    return report;
}

bool
GeoPinNode::solveFrame(double frame,
                       std::string* report,
                       std::string* errorMessage)
{
    const std::vector<double> frames(1, frame);
    const std::vector<GeoPinEditState> before = getEditStates(frames);
    std::vector<GeoPinEntry> pins = getPins();
    const std::size_t pinCount = pins.size();
    std::vector<std::string> notes;
    const bool ok = solveFrameNoReport(frame, &pins, &notes, errorMessage);
    *report = finishSolve(frames, before, pins, pinCount, notes, std::vector<std::string>(), tr("Solve GeoPin Frame").toStdString());

    return ok;
}

bool
GeoPinNode::solveKeyedFrames(std::string* report,
                             std::string* errorMessage)
{
    std::vector<GeoPinEntry> pins = getPins();
    const std::size_t pinCount = pins.size();
    const std::set<double> frameSet = keyedFrames(pins);
    if (frameSet.empty()) {
        *errorMessage = tr("No pin is keyed at any frame.").toStdString();

        return false;
    }
    const std::vector<double> frames(frameSet.begin(), frameSet.end());
    const std::vector<GeoPinEditState> before = getEditStates(frames);
    std::vector<std::string> notes;
    std::vector<std::string> failures;
    for (double frame : frames) {
        std::string error;
        if (!solveFrameNoReport(frame, &pins, &notes, &error)) {
            failures.push_back(error);
        }
    }
    *report = finishSolve(frames, before, pins, pinCount, notes, failures, tr("Solve GeoPin Keyed Frames").toStdString());
    if (failures.size() == frames.size()) {
        *errorMessage = failures.front();

        return false;
    }

    return true;
} // GeoPinNode::solveKeyedFrames

bool
GeoPinNode::startSolve(double frame,
                       bool allKeyedFrames,
                       std::string* errorMessage)
{
    if (_job) {
        *errorMessage = (_job->ended ? tr("The cancelled solve is still stopping.") : tr("A solve is already running.")).toStdString();

        return false;
    }
    std::unique_ptr<SolveJob> job = std::make_unique<SolveJob>();
    job->allKeyedFrames = allKeyedFrames;
    job->pins = getPins();
    job->pinCount = job->pins.size();
    if (allKeyedFrames) {
        const std::set<double> frames = keyedFrames(job->pins);
        if (frames.empty()) {
            *errorMessage = tr("No pin is keyed at any frame.").toStdString();

            return false;
        }
        job->frames.assign(frames.begin(), frames.end());
    } else {
        job->frames.assign(1, frame);
    }
    job->before = getEditStates(job->frames);
    job->mode = getMode();
    job->solveScale = getSolveScale();
    job->solveFocal = getSolveFocalLength();
    job->undoText = (allKeyedFrames ? tr("Solve GeoPin Keyed Frames") : tr("Solve GeoPin Frame")).toStdString();
    _job = std::move(job);

    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    if (app && node) {
        app->progressStart(node, (allKeyedFrames ? tr("Solving the keyed frames...") : tr("Solving the frame...")).toStdString(), std::string(), true);
        const NodeWPtr weakNode = node;
        // Queued: cancelling drops the dialog, which is still in its own cancel handler.
        _job->modal = app->showProgressModal(node, (allKeyedFrames ? tr("Solve Keyed Frames") : tr("Solve Frame")).toStdString(), [weakNode]() {
            QMetaObject::invokeMethod(qApp, [weakNode]() {
                const NodePtr locked = weakNode.lock();
                GeoPinNode* effect = locked ? dynamic_cast<GeoPinNode*>(locked->getEffectInstance().get()) : nullptr;
                if (effect) {
                    effect->cancelSolve();
                } }, Qt::QueuedConnection);
        });
    }
    launchJobFrame();

    return true;
} // GeoPinNode::startSolve

void
GeoPinNode::launchJobFrame()
{
    SolveJob& job = *_job;
    const double frame = job.frames[job.next];
    // Read here, after the frames before it were keyed, so each solve starts from the last.
    const GeoPinModeEnum mode = job.mode;
    const GeoTransformParams params = (mode == eGeoPinModeCamera) ? GeoTransformParams() : getTransformParams(frame, ViewSpec(0));
    const GeoPinCameraParams cameraParams = getCameraParams(frame, ViewSpec(0));
    if (job.worker.joinable()) {
        job.worker.join();
    }
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const NodeWPtr weakNode = getNode();
    const std::vector<GeoPinEntry> pins = job.pins;
    const bool solveScale = job.solveScale;
    const bool solveFocal = job.solveFocal;
    const std::shared_ptr<std::atomic<bool>> abort = job.abort;
    // Only weak references outlive the frame: should the worker drop the last one, ~GeoPinNode
    // detaches it.
    job.worker = std::thread([weakSelf, weakNode, frame, mode, params, cameraParams, solveScale, solveFocal, pins, abort]() {
        const std::shared_ptr<FrameSolve> solve = std::make_shared<FrameSolve>();
        solve->frame = frame;
        {
            EffectInstancePtr self = weakSelf.lock();
            GeoPinNode* effect = dynamic_cast<GeoPinNode*>(self.get());
            if (effect && !abort->load()) {
                try {
                    *solve = effect->computeFrame(frame, mode, params, cameraParams, solveScale, solveFocal, pins, abort.get());
                } catch (const std::exception& e) {
                    solve->setupOk = false;
                    solve->error = e.what();
                }
            }
            appPTR->getAppTLS()->cleanupTLSForThread();
        }
        if (qApp) {
            QMetaObject::invokeMethod(qApp, [weakNode, solve]() {
                const NodePtr node = weakNode.lock();
                GeoPinNode* effect = node ? dynamic_cast<GeoPinNode*>(node->getEffectInstance().get()) : nullptr;
                if (effect) {
                    effect->onJobFrameSolved(*solve);
                } }, Qt::QueuedConnection);
        }
    });
} // GeoPinNode::launchJobFrame

void
GeoPinNode::onJobFrameSolved(const FrameSolve& solve)
{
    if (!_job) {
        return;
    }
    SolveJob& job = *_job;
    if (job.worker.joinable()) {
        job.worker.join();
    }
    if (job.ended) {
        _job.reset();

        return;
    }
    if (!job.abort->load()) {
        std::string error;
        if (!applyFrameSolve(solve, &job.pins, &job.notes, &error)) {
            job.failures.push_back(error);
        }
        ++job.next;
        if (job.next < job.frames.size()) {
            const NodePtr node = getNode();
            const AppInstancePtr app = getApp();
            const bool goOn = !app || !node || app->progressUpdate(node, (double)job.next / (double)job.frames.size());
            if (goOn && !job.abort->load()) {
                launchJobFrame();

                return;
            }
        }
    }
    endJob();
    _job.reset();
} // GeoPinNode::onJobFrameSolved

void
GeoPinNode::endJob()
{
    SolveJob& job = *_job;
    job.ended = true;
    const bool cancelled = job.abort->load();
    finishSolve(job.frames, job.before, job.pins, job.pinCount, job.notes,
                job.allKeyedFrames ? job.failures : std::vector<std::string>(), job.undoText);
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    if (app && node) {
        app->progressEnd(node);
    }
    job.modal.reset();
    if (!cancelled && !job.failures.empty() && (job.failures.size() == job.frames.size())) {
        message(eMessageTypeWarning, job.failures.front());
    }
}

void
GeoPinNode::cancelSolve()
{
    if (!_job || _job->ended) {
        return;
    }
    _job->abort->store(true);
    endJob();
}

bool
GeoPinNode::isSolving() const
{
    return _job && !_job->ended;
}

void
GeoPinNode::quitBackgroundWork(bool blocking)
{
    if (!_job) {
        return;
    }
    _job->abort->store(true);
    if (blocking && _job->worker.joinable() && (_job->worker.get_id() != std::this_thread::get_id())) {
        _job->worker.join();
    }
    // The node is going away: drop the dialog without recording the partial solve.
    if (!_job->ended && qApp && (QThread::currentThread() == qApp->thread())) {
        _job->ended = true;
        const NodePtr node = getNode();
        const AppInstancePtr app = getApp();
        if (app && node) {
            app->progressEnd(node);
        }
        _job->modal.reset();
    }
}

void
GeoPinNode::clearPins()
{
    const std::vector<double> frames(1, getCurrentTime());
    const std::vector<GeoPinEditState> before = getEditStates(frames);
    setPins(std::vector<GeoPinEntry>());
    pushEdit(frames, before, tr("Clear GeoPin Pins").toStdString());
    setSolveReport(std::string());
}

void
GeoPinNode::removeKey(double frame)
{
    const std::vector<double> frames(1, frame);
    const std::vector<GeoPinEditState> before = getEditStates(frames);
    const bool camera = getMode() == eGeoPinModeCamera;
    const KnobIPtr solved[] = { camera ? KnobIPtr(_cameraTranslate.lock()) : KnobIPtr(_translate.lock()),
                                camera ? KnobIPtr(_cameraRotate.lock()) : KnobIPtr(_rotate.lock()),
                                camera ? KnobIPtr(_focalLength.lock()) : KnobIPtr(_uniformScale.lock()) };
    for (const KnobIPtr& knob : solved) {
        if (!knob) {
            continue;
        }
        for (int d = 0; d < knob->getDimension(); ++d) {
            if (hasKeyAt(knob, d, frame)) {
                knob->deleteValueAtTime(eCurveChangeReasonInternal, frame, ViewSpec::all(), d, false);
            }
        }
    }
    std::vector<GeoPinEntry> pins = getPins();
    bool changed = false;
    for (GeoPinEntry& pin : pins) {
        std::map<double, std::array<double, 2>>::iterator it = pin.keys.lower_bound(frame - kFrameTolerance);
        while ((it != pin.keys.end()) && (it->first <= frame + kFrameTolerance)) {
            it = pin.keys.erase(it);
            changed = true;
        }
    }
    if (changed) {
        setPins(pins);
    }
    pushEdit(frames, before, tr("Remove GeoPin Key").toStdString());
}

bool
GeoPinNode::exportCamera(NodePtr* created,
                         std::string* errorMessage)
{
    const KnobDoublePtr translate = _cameraTranslate.lock();
    const KnobDoublePtr rotate = _cameraRotate.lock();
    const KnobDoublePtr focalLength = _focalLength.lock();
    const NodePtr node = getNode();
    if (!translate || !rotate || !focalLength || !node) {
        *errorMessage = tr("The camera knobs are missing.").toStdString();

        return false;
    }
    if (getMode() != eGeoPinModeCamera) {
        *errorMessage = tr("Export Camera needs the Camera mode.").toStdString();

        return false;
    }
    std::set<double> frames;
    for (const KnobDoublePtr& knob : { translate, rotate, focalLength }) {
        for (int d = 0; d < knob->getDimension(); ++d) {
            const int count = knob->getKeyFramesCount(ViewSpec::all(), d);
            for (int i = 0; i < count; ++i) {
                double time;
                if (knob->getKeyFrameTime(ViewSpec::all(), i, d, &time)) {
                    frames.insert(time);
                }
            }
        }
    }
    if (frames.empty()) {
        *errorMessage = tr("Camera Translate, Camera Rotate and Focal Length have no keys. Solve the camera at a frame first.").toStdString();

        return false;
    }
    if (!SceneNodeAuthoring::isAnimated(translate) && !SceneNodeAuthoring::isAnimated(rotate)) {
        *errorMessage = tr("Camera Translate and Camera Rotate have no keys. Solve the camera with them first.").toStdString();

        return false;
    }

    // The lens comes from the Camera input at every frame the output camera samples it at, so
    // an animated input lens exports as the node outputs it, not only at the solved frames.
    std::set<double> lensFrameSet = frames;
    {
        double first = 0.;
        double last = 0.;
        getApp()->getProject()->getFrameRange(&first, &last);
        for (double frame = std::ceil(first); frame <= std::max(std::ceil(first), std::floor(last)); frame += 1.) {
            lensFrameSet.insert(frame);
        }
    }
    const std::vector<double> lensFrames(lensFrameSet.begin(), lensFrameSet.end());
    std::vector<PXR_NS::GfCamera> lenses;
    {
        const EffectInstancePtr cameraInput = getInput(kGeoPinInputCamera);
        if (!cameraInput) {
            *errorMessage = tr("Connect a camera to the Camera input.").toStdString();

            return false;
        }
        ScenePayload cameraScene;
        std::string inputError;
        if (cameraInput->evaluateScene(EvaluateSceneArgs(lensFrames.front(), ViewIdx(0)), &cameraScene, &inputError) != eRenderRoIRetCodeOk) {
            *errorMessage = inputError.empty() ? tr("The Camera scene could not be computed.").toStdString() : inputError;

            return false;
        }
        const KnobStringPtr cameraPathKnob = _cameraPath.lock();
        const std::string cameraPath = cameraPathKnob ? cameraPathKnob->getValue() : std::string();
        const SceneLoadSetPtr loadSet = SceneLoadSet::withPaths(SceneEvaluationContext::current().loadSet,
                                                                std::vector<std::string>(1, cameraPath.empty() ? std::string("/") : cameraPath));
        if (!sampleInputCamera(cameraScene, cameraPath, loadSet, lensFrames, getApp()->getProjectFrameRate(), &lenses, errorMessage)) {
            return false;
        }
    }

    const NodeCollectionPtr group = node->getGroup();
    if (!group) {
        *errorMessage = tr("The node is in no graph.").toStdString();

        return false;
    }
    double x = 0.;
    double y = 0.;
    double width = 0.;
    double height = 0.;
    node->getPosition(&x, &y);
    node->getSize(&width, &height);
    CreateNodeArgs args(PLUGINID_NATRON_USDCAMERA, group);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x + width + 50., 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y, 1);
    const NodePtr camera = getApp()->createNode(args);
    if (!camera) {
        *errorMessage = tr("The USDCamera node could not be made.").toStdString();

        return false;
    }
    const KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamTranslate));
    const KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamRotate));
    const KnobChoicePtr cameraOrder = std::dynamic_pointer_cast<KnobChoice>(camera->getKnobByName(kSceneParamRotateOrder));
    const KnobDoublePtr cameraFocal = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamFocalLength));
    const KnobDoublePtr cameraAperture[] = { std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamHorizontalAperture)),
                                             std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamVerticalAperture)),
                                             std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamHorizontalApertureOffset)),
                                             std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamVerticalApertureOffset)) };
    const KnobDoublePtr cameraNear = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamNear));
    const KnobDoublePtr cameraFar = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamFar));
    bool complete = cameraTranslate && cameraRotate && cameraOrder && cameraFocal && cameraNear && cameraFar;
    for (const KnobDoublePtr& knob : cameraAperture) {
        complete = complete && knob;
    }
    if (!complete) {
        camera->destroyNode(true, false);
        *errorMessage = tr("The USDCamera node lacks a knob the export sets.").toStdString();

        return false;
    }

    const double toMillimetres = getMillimetresPerCameraUnit();
    const auto keyLens = [&lensFrames, &lenses](const KnobDoublePtr& knob, const std::function<double(const PXR_NS::GfCamera&)>& get) {
        bool constant = true;
        const double first = get(lenses.front());
        for (const PXR_NS::GfCamera& lens : lenses) {
            constant = constant && (get(lens) == first);
        }
        if (constant) {
            knob->setValue(first, ViewSpec::all(), 0);

            return;
        }
        for (std::size_t i = 0; i < lenses.size(); ++i) {
            knob->setValueAtTimeFromPlugin(lensFrames[i], get(lenses[i]), ViewSpec::all(), 0);
        }
    };

    cameraOrder->setValue(valueAt<int>(_cameraRotateOrder, (int)eGeoRotateOrderXYZ, *frames.begin(), ViewSpec(0)));
    for (double frame : frames) {
        for (int d = 0; d < 3; ++d) {
            cameraTranslate->setValueAtTimeFromPlugin(frame, translate->getValueAtTime(frame, d, ViewSpec(0)), ViewSpec::all(), d);
            cameraRotate->setValueAtTimeFromPlugin(frame, rotate->getValueAtTime(frame, d, ViewSpec(0)), ViewSpec::all(), d);
        }
    }
    if (SceneNodeAuthoring::isAnimated(focalLength)) {
        for (double frame : frames) {
            cameraFocal->setValueAtTimeFromPlugin(frame, focalLength->getValueAtTime(frame, 0, ViewSpec(0)), ViewSpec::all(), 0);
        }
    } else {
        keyLens(cameraFocal, [toMillimetres](const PXR_NS::GfCamera& c) { return c.GetFocalLength() * toMillimetres; });
    }
    keyLens(cameraAperture[0], [toMillimetres](const PXR_NS::GfCamera& c) { return c.GetHorizontalAperture() * toMillimetres; });
    keyLens(cameraAperture[1], [toMillimetres](const PXR_NS::GfCamera& c) { return c.GetVerticalAperture() * toMillimetres; });
    keyLens(cameraAperture[2], [toMillimetres](const PXR_NS::GfCamera& c) { return c.GetHorizontalApertureOffset() * toMillimetres; });
    keyLens(cameraAperture[3], [toMillimetres](const PXR_NS::GfCamera& c) { return c.GetVerticalApertureOffset() * toMillimetres; });
    keyLens(cameraNear, [](const PXR_NS::GfCamera& c) { return c.GetClippingRange().GetMin(); });
    keyLens(cameraFar, [](const PXR_NS::GfCamera& c) { return c.GetClippingRange().GetMax(); });
    if (created) {
        *created = camera;
    }

    return true;
} // GeoPinNode::exportCamera

namespace {
void
copyKnob(const KnobDoublePtr& from,
         const KnobDoublePtr& to)
{
    for (int d = 0; d < std::min(from->getDimension(), to->getDimension()); ++d) {
        to->setValue(from->getValue(d, ViewSpec(0)), ViewSpec::all(), d);
        const CurvePtr curve = from->getCurve(ViewSpec(0), d);
        if (curve && (curve->getKeyFramesCount() > 0)) {
            to->cloneCurve(ViewSpec::all(), d, *curve);
        }
    }
}
} // anon namespace

bool
GeoPinNode::exportTransform(NodePtr* created,
                            std::string* errorMessage)
{
    const KnobDoublePtr translate = _translate.lock();
    const KnobDoublePtr rotate = _rotate.lock();
    const KnobDoublePtr scale = _scale.lock();
    const KnobDoublePtr uniformScale = _uniformScale.lock();
    const KnobDoublePtr pivot = _pivot.lock();
    const KnobStringPtr primPathKnob = _primPath.lock();
    const NodePtr node = getNode();
    if (!translate || !rotate || !scale || !uniformScale || !pivot || !primPathKnob || !node) {
        *errorMessage = tr("The transform knobs are missing.").toStdString();

        return false;
    }
    if (getMode() != eGeoPinModeGeometry) {
        *errorMessage = tr("Export Transform needs the Geometry mode.").toStdString();

        return false;
    }
    const EffectInstancePtr sourceEffect = getInput(kGeoPinInputSource);
    const NodePtr sourceNode = node->getRealInput(kGeoPinInputSource);
    if (!sourceEffect || !sourceNode) {
        *errorMessage = tr("Connect geometry or a USD scene to the Source input.").toStdString();

        return false;
    }
    const bool scene = sourceEffect->producesSceneData();
    const std::string primPath = primPathKnob->getValue();
    if (scene && primPath.empty()) {
        *errorMessage = tr("Set Prim Path to the prim the transform applies to.").toStdString();

        return false;
    }
    const NodeCollectionPtr group = node->getGroup();
    if (!group) {
        *errorMessage = tr("The node is in no graph.").toStdString();

        return false;
    }
    double x = 0.;
    double y = 0.;
    double width = 0.;
    double height = 0.;
    node->getPosition(&x, &y);
    node->getSize(&width, &height);
    const char* pluginID = scene ? PLUGINID_NATRON_USDEDITTRANSFORM : PLUGINID_NATRON_GEOTRANSFORM;
    CreateNodeArgs args(pluginID, group);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x + width + 50., 0);
    args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y, 1);
    const NodePtr exported = getApp()->createNode(args);
    if (!exported) {
        *errorMessage = tr("The %1 node could not be made.").arg(QString::fromUtf8(pluginID)).toStdString();

        return false;
    }
    const KnobDoublePtr toTranslate = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(scene ? kSceneParamTranslate : kGeoTransformParamTranslate));
    const KnobDoublePtr toRotate = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(scene ? kSceneParamRotate : kGeoTransformParamRotate));
    const KnobDoublePtr toScale = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(scene ? kSceneParamScale : kGeoTransformParamScale));
    const KnobDoublePtr toUniformScale = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(scene ? kSceneParamUniformScale : kGeoTransformParamUniformScale));
    const KnobChoicePtr toRotateOrder = std::dynamic_pointer_cast<KnobChoice>(exported->getKnobByName(scene ? kSceneParamRotateOrder : kGeoTransformParamRotateOrder));
    const KnobDoublePtr toPivot = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(scene ? kUSDEditTransformParamPivot : kGeoTransformParamPivot));
    const KnobStringPtr toPattern = scene ? std::dynamic_pointer_cast<KnobString>(exported->getKnobByName(kUSDEditTransformParamPrimPattern)) : KnobStringPtr();
    const KnobChoicePtr toMode = scene ? std::dynamic_pointer_cast<KnobChoice>(exported->getKnobByName(kUSDEditTransformParamMode)) : KnobChoicePtr();
    if (!toTranslate || !toRotate || !toScale || !toUniformScale || !toRotateOrder || !toPivot || (scene && (!toPattern || !toMode))) {
        exported->destroyNode(true, false);
        *errorMessage = tr("The %1 node lacks a knob the export sets.").arg(QString::fromUtf8(pluginID)).toStdString();

        return false;
    }
    if (scene) {
        toPattern->setValue(primPath);
        toMode->setValue((int)USDEditTransform::eModeAppend);
    }
    toRotateOrder->setValue(valueAt<int>(_rotateOrder, (int)eGeoRotateOrderXYZ, getCurrentTime(), ViewSpec(0)));
    copyKnob(translate, toTranslate);
    copyKnob(rotate, toRotate);
    copyKnob(scale, toScale);
    copyKnob(uniformScale, toUniformScale);
    copyKnob(pivot, toPivot);
    exported->connectInput(sourceNode, 0);
    if (created) {
        *created = exported;
    }

    return true;
} // GeoPinNode::exportTransform

bool
GeoPinNode::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    // Without an interface, or off the main thread, nothing waits for a queued result.
    const AppInstancePtr app = getApp();
    const bool wait = !qApp || (QThread::currentThread() != qApp->thread()) || !app || app->isBackground();
    std::string report;
    std::string error;
    bool ok = true;
    if (k == _solveFrame.lock().get()) {
        ok = wait ? solveFrame(getCurrentTime(), &report, &error) : startSolve(getCurrentTime(), false, &error);
    } else if (k == _solveKeyedFrames.lock().get()) {
        ok = wait ? solveKeyedFrames(&report, &error) : startSolve(getCurrentTime(), true, &error);
    } else if (k == _clearPins.lock().get()) {
        clearPins();
    } else if (k == _removeKey.lock().get()) {
        removeKey(getCurrentTime());
    } else if (k == _exportCamera.lock().get()) {
        NodePtr created;
        ok = exportCamera(&created, &error);
    } else if (k == _exportTransform.lock().get()) {
        NodePtr created;
        ok = exportTransform(&created, &error);
    } else if (k == _mode.lock().get()) {
        refreshModeKnobs();
        if (const NodePtr node = getNode()) {
            // Which inputs the kind follows changes too, which the comparison of kinds alone misses.
            node->invalidateEffectiveOutputDataKindCache();
        }

        return true;
    } else {
        return false;
    }
    if (!ok) {
        message(eMessageTypeWarning, error);
    }

    return true;
}

StatusEnum
GeoPinNode::render(const RenderActionArgs& /*args*/)
{
    return eStatusFailed;
}

StatusEnum
GeoPinNode::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    if (!getInput(kGeoPinInputCamera)) {
        showMessages();
        if (errorMessage) {
            *errorMessage = tr("Connect a camera to the Camera input.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoTransformParams params = getTransformParams(args.time, args.view);
    const std::vector<GeoPinEntry> pins = getPins();
    std::vector<int> gone;
    if (const GeoDetailConstPtr input = args.getInputDetail(kGeoPinInputSource)) {
        for (const GeoPinEntry& pin : pins) {
            if (!isPinnablePrimitive(*input, pin.primitive)) {
                gone.push_back(pin.id);
            }
        }
    }
    if (gone.empty()) {
        showMessages();
    } else {
        setPersistentMessage(eMessageTypeWarning,
                             tr("Pins %1 sit on primitives the Source no longer has; the next solve removes them.")
                                 .arg(QString::fromStdString(joinIds(gone)))
                                 .toStdString());
    }

    return renderGeometryFromInput(args, kGeoPinInputSource, [this, &params](GeoDetailBuilder& detail, std::string* error) {
        RenderCancellation cancel(this);
        try {
            return GeoTransform::apply(detail, params, error, &cancel) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

StatusEnum
GeoPinNode::renderScene(const SceneRenderActionArgs& args,
                        ScenePayload* outputScene,
                        std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kGeoPinInputSource);
    if (!getInput(kGeoPinInputCamera)) {
        *errorMessage = tr("Connect a camera to the Camera input.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (getMode() == eGeoPinModeCamera) {
        return renderCameraScene(args, outputScene, errorMessage);
    }
    const KnobStringPtr primPathKnob = _primPath.lock();
    if (upstream.isEmpty() || !primPathKnob || primPathKnob->getValue().empty()) {
        *outputScene = upstream;
        if (!upstream.isEmpty()) {
            setPersistentMessage(eMessageTypeWarning, tr("Set Prim Path to the mesh to pin; the scene is passed through unchanged.").toStdString());
        } else {
            showMessages();
        }

        return eStatusOK;
    }
    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(primPathKnob, &path, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // What the layer reads of the input: the op name the prim takes and the op order it goes
    // after. Read here, so the layer is keyed on them alone.
    PXR_NS::TfToken opName;
    PXR_NS::VtTokenArray baseOrder;
    bool isMesh = false;
    std::vector<int> gone;
    {
        const SceneLoadSetPtr loadSet = SceneLoadSet::withPaths(args.getInputContext(kGeoPinInputSource).loadSet, std::vector<std::string>(1, path.GetString()));
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsA<PXR_NS::UsdGeomXformable>()) {
            *errorMessage = tr("The Source scene has no prim that can hold a transform at %1.").arg(QString::fromStdString(path.GetString())).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        std::string name = getOpName();
        for (int i = 2; prim.HasAttribute(PXR_NS::TfToken(name)); ++i) {
            name = getOpName() + "_" + std::to_string(i);
        }
        opName = PXR_NS::TfToken(name);
        const PXR_NS::UsdAttribute orderAttr = PXR_NS::UsdGeomXformable(prim).GetXformOpOrderAttr();
        if (orderAttr) {
            orderAttr.Get(&baseOrder);
        }
        isMesh = prim.IsA<PXR_NS::UsdGeomMesh>();
        const std::vector<GeoPinEntry> pins = isMesh ? getPins() : std::vector<GeoPinEntry>();
        if (!pins.empty()) {
            // The surface pins are placed on has one polygon per face, in order, so the face
            // counts alone tell which pins lost theirs.
            PXR_NS::VtIntArray counts;
            const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(upstream, args.time, getApp()->getProjectFrameRate()));
            PXR_NS::UsdGeomMesh(prim).GetFaceVertexCountsAttr().Get(&counts, time);
            for (const GeoPinEntry& pin : pins) {
                if ((pin.primitive < 0) || ((std::size_t)pin.primitive >= counts.size()) || (counts[(std::size_t)pin.primitive] < 3)) {
                    gone.push_back(pin.id);
                }
            }
        }
    }

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendString(path.GetString());
    facts.appendString(opName.GetString());
    facts.appendU64(baseOrder.size());
    for (const PXR_NS::TfToken& op : baseOrder) {
        facts.appendString(op.GetString());
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();

    SceneLayerMemo::AuthorFunc author = [this, path, opName, baseOrder](const SceneLayerEdit& edit,
                                                                        std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        const KnobIPtr transformKnobs[] = { _translate.lock(), _rotate.lock(), _scale.lock(), _uniformScale.lock(), _pivot.lock() };
        bool animated = false;
        for (const KnobIPtr& knob : transformKnobs) {
            if (!knob) {
                *error = tr("The node is being destroyed.").toStdString();

                return false;
            }
            animated = animated || SceneNodeAuthoring::isAnimated(knob);
        }
        auto matrixAt = [this](double frame) {
            const std::optional<GeoMatrix4> m = GeoTransform::matrix(getTransformParams(frame, ViewSpec(0)));

            return geoUsdMatrix(m ? *m : geoMatrixIdentity());
        };
        PXR_NS::UsdPrim prim = stage->OverridePrim(path);
        if (!prim) {
            *error = tr("USD could not author over %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
        const PXR_NS::UsdAttribute op = prim.CreateAttribute(opName, PXR_NS::SdfValueTypeNames->Matrix4d, false);
        if (!SceneNodeAuthoring::authorValue(op, edit, animated, matrixAt)) {
            *error = tr("USD could not author the transform of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
        PXR_NS::VtTokenArray opOrder = baseOrder;
        opOrder.push_back(opName);
        const PXR_NS::UsdAttribute orderAttr = prim.CreateAttribute(PXR_NS::UsdGeomTokens->xformOpOrder, PXR_NS::SdfValueTypeNames->TokenArray, false, PXR_NS::SdfVariabilityUniform);
        if (!orderAttr || !orderAttr.Set(opOrder)) {
            *error = tr("USD could not author the op order of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }

        return true;
    };

    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (!isMesh) {
        setPersistentMessage(eMessageTypeWarning,
                             tr("%1 is not a mesh: the transform applies, but pins cannot be placed or solved on it.")
                                 .arg(QString::fromStdString(path.GetString()))
                                 .toStdString());
    } else if (!gone.empty()) {
        setPersistentMessage(eMessageTypeWarning,
                             tr("Pins %1 sit on primitives the Source no longer has; the next solve removes them.")
                                 .arg(QString::fromStdString(joinIds(gone)))
                                 .toStdString());
    } else {
        showMessages();
    }

    return eStatusOK;
} // GeoPinNode::renderScene

StatusEnum
GeoPinNode::renderCameraScene(const SceneRenderActionArgs& args,
                              ScenePayload* outputScene,
                              std::string* errorMessage)
{
    const ScenePayload cameraScene = args.getInputScene(kGeoPinInputCamera);
    if (cameraScene.isEmpty()) {
        *errorMessage = tr("The Camera input holds no scene.").toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    PXR_NS::SdfPath outputPath;
    if (!SceneNodeAuthoring::getPrimPath(_outputCameraPath.lock(), &outputPath, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const KnobStringPtr cameraPathKnob = _cameraPath.lock();
    const std::string cameraPath = cameraPathKnob ? cameraPathKnob->getValue() : std::string();
    const SceneLoadSetPtr loadSet = SceneLoadSet::withPaths(args.getInputContext(kGeoPinInputCamera).loadSet,
                                                            std::vector<std::string>(1, cameraPath.empty() ? std::string("/") : cameraPath));

    ContentHasher facts;
    facts.appendU64(cameraScene.getStackHash());
    facts.appendString(cameraPath);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();

    SceneLayerMemo::AuthorFunc author = [this, cameraScene, cameraPath, loadSet, outputPath](const SceneLayerEdit& edit,
                                                                                             std::string* error) {
        std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(edit);
        if (frames.empty()) {
            frames.push_back(edit.firstFrame);
        }
        std::vector<CameraSample> samples;
        {
            std::vector<PXR_NS::GfCamera> inputs;
            if (!sampleInputCamera(cameraScene, cameraPath, loadSet, frames, edit.framesPerSecond, &inputs, error)) {
                return false;
            }
            for (std::size_t i = 0; i < frames.size(); ++i) {
                const double frame = frames[i];
                const PXR_NS::GfCamera& gf = inputs[i];
                const GeoPinCameraParams params = getCameraParams(frame, ViewSpec(0));
                CameraSample sample;
                sample.transform = params.cameraToWorld ? geoUsdMatrix(*params.cameraToWorld) : gf.GetTransform();
                sample.focalLength = (float)(params.focalLength ? *params.focalLength : gf.GetFocalLength());
                sample.horizontalAperture = gf.GetHorizontalAperture();
                sample.verticalAperture = gf.GetVerticalAperture();
                sample.horizontalApertureOffset = gf.GetHorizontalApertureOffset();
                sample.verticalApertureOffset = gf.GetVerticalApertureOffset();
                sample.clippingRange = PXR_NS::GfVec2f(gf.GetClippingRange().GetMin(), gf.GetClippingRange().GetMax());
                samples.push_back(sample);
            }
        }

        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, outputPath);
        if (!camera) {
            *error = tr("USD could not define a camera at %1.").arg(QString::fromStdString(outputPath.GetString())).toStdString();

            return false;
        }
        const PXR_NS::UsdGeomXformOp transformOp = camera.AddTransformOp();
        const bool authored = camera.CreateProjectionAttr().Set(PXR_NS::UsdGeomTokens->perspective)
            && authorSamples<PXR_NS::GfMatrix4d>(transformOp.GetAttr(), edit, frames, samples, [](const CameraSample& c) { return c.transform; })
            && authorSamples<float>(camera.CreateFocalLengthAttr(), edit, frames, samples, [](const CameraSample& c) { return c.focalLength; })
            && authorSamples<float>(camera.CreateHorizontalApertureAttr(), edit, frames, samples, [](const CameraSample& c) { return c.horizontalAperture; })
            && authorSamples<float>(camera.CreateVerticalApertureAttr(), edit, frames, samples, [](const CameraSample& c) { return c.verticalAperture; })
            && authorSamples<float>(camera.CreateHorizontalApertureOffsetAttr(), edit, frames, samples, [](const CameraSample& c) { return c.horizontalApertureOffset; })
            && authorSamples<float>(camera.CreateVerticalApertureOffsetAttr(), edit, frames, samples, [](const CameraSample& c) { return c.verticalApertureOffset; })
            && authorSamples<PXR_NS::GfVec2f>(camera.CreateClippingRangeAttr(), edit, frames, samples, [](const CameraSample& c) { return c.clippingRange; });
        if (!authored) {
            *error = tr("USD could not author the camera at %1.").arg(QString::fromStdString(outputPath.GetString())).toStdString();

            return false;
        }

        return true;
    };

    if (!emitSceneLayer(ScenePayload(), reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    showMessages();

    return eStatusOK;
} // GeoPinNode::renderCameraScene

NATRON_NAMESPACE_EXIT
