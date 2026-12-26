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

#include "USDCamera.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include <pxr/usd/usd/primRange.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NonTrappingMath.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
enum ProjectionEnum {
    eProjectionPerspective = 0,
    eProjectionOrthographic
};

// The open and close, in frames relative to the frame, of a shutter open for length frames and
// placed by position, which is not Custom.
void
placeShutter(int position,
             double length,
             double* open,
             double* close)
{
    length = std::max(0., length);
    switch (position) {
    case eUSDCameraShutterPositionStart:
        *open = 0.;
        *close = length;
        break;
    case eUSDCameraShutterPositionEnd:
        *open = -length;
        *close = 0.;
        break;
    default:
        *open = -0.5 * length;
        *close = 0.5 * length;
        break;
    }
}

// Where a knob goes: on a page, or in a group on one.
struct KnobSink {
    KnobPagePtr page;
    KnobGroupPtr group;

    KnobSink(const KnobPagePtr& p)
        : page(p)
    {
    }

    KnobSink(const KnobGroupPtr& g)
        : group(g)
    {
    }

    void add(const KnobIPtr& knob) const
    {
        if (group) {
            group->addKnob(knob);
        } else {
            page->addKnob(knob);
        }
    }
};

KnobDoublePtr
createLengthKnob(USDCamera* holder,
                 const KnobSink& page,
                 const QString& label,
                 const char* name,
                 const QString& toolTip,
                 double defaultValue,
                 double minimum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    page.add(knob);

    return knob;
}

KnobBoolPtr
createEditKnob(USDCamera* holder,
               const KnobSink& page,
               const QString& label,
               const char* name,
               const QString& toolTip)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(false);
    knob->setAnimationEnabled(false);
    page.add(knob);

    return knob;
}

// A project frame's timecode in the file: (frame + offset) x the file's time codes per second /
// the project frame rate, USDRead's mapping.
struct FileTime {
    double offset = 0.;
    double scale = 1.;

    PXR_NS::UsdTimeCode operator()(double frame) const
    {
        return PXR_NS::UsdTimeCode((frame + offset) * scale);
    }
};

FileTime
makeFileTime(const PXR_NS::UsdStageRefPtr& stage,
             double frameOffset,
             double framesPerSecond)
{
    const double timeCodesPerSecond = stage->GetTimeCodesPerSecond();
    FileTime time;

    time.offset = frameOffset;
    time.scale = timeCodesPerSecond / ((framesPerSecond > 0.) ? framesPerSecond : timeCodesPerSecond);

    return time;
}

// The cameras of stage, depth first.
std::vector<PXR_NS::SdfPath>
listCameras(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<PXR_NS::SdfPath> paths;

    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomCamera>()) {
            paths.push_back(prim.GetPath());
        }
    }

    return paths;
}

// The camera at cameraPath in the stage of file, or its first camera when cameraPath is empty.
PXR_NS::UsdGeomCamera
findFileCamera(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& file,
               const std::string& cameraPath,
               std::string* errorMessage)
{
    const QString fileName = QString::fromStdString(file);

    if (cameraPath.empty()) {
        const std::vector<PXR_NS::SdfPath> cameras = listCameras(stage);
        if (cameras.empty()) {
            *errorMessage = EffectInstance::tr("%1 holds no camera.").arg(fileName).toStdString();

            return PXR_NS::UsdGeomCamera();
        }

        return PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(cameras.front()));
    }
    const PXR_NS::SdfPath path = PXR_NS::SdfPath::IsValidPathString(cameraPath) ? PXR_NS::SdfPath(cameraPath) : PXR_NS::SdfPath();
    const PXR_NS::UsdPrim prim = (path.IsAbsolutePath() && path.IsPrimPath()) ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
    if (!prim || !prim.IsA<PXR_NS::UsdGeomCamera>()) {
        *errorMessage = EffectInstance::tr("%1 has no camera at %2.").arg(fileName).arg(QString::fromStdString(cameraPath)).toStdString();

        return PXR_NS::UsdGeomCamera();
    }

    return PXR_NS::UsdGeomCamera(prim);
}

// Authors to from the file attribute from, as time samples over the project range only if from
// may vary.
template <typename T>
bool
copyAttribute(const PXR_NS::UsdAttribute& from,
              const PXR_NS::UsdAttribute& to,
              const SceneLayerEdit& edit,
              const FileTime& fileTime)
{
    const auto valueAt = [&from, &fileTime](double frame) {
        T value {};

        from.Get(&value, fileTime(frame));

        return value;
    };

    return SceneNodeAuthoring::authorValue(to, edit, from.ValueMightBeTimeVarying(), valueAt);
}

// What multiplies a shutter offset in the file's time codes to give project frames.
double
shutterToFrames(const FileTime& fileTime)
{
    return (fileTime.scale > 0.) ? (1. / fileTime.scale) : 1.;
}

// Whether a and b are the same single-precision value, allowing for the knob's unit conversion.
bool
nearlyEqual(double a,
            double b)
{
    return std::abs(a - b) <= 1e-5 * std::max(1., std::max(std::abs(a), std::abs(b)));
}

// Whether the file attribute from holds a value equal() accepts at any frame of the project
// range or any time it is sampled at.
template <typename T, typename EQUAL>
bool
fileHolds(const PXR_NS::UsdAttribute& from,
          const SceneLayerEdit& edit,
          const FileTime& fileTime,
          const EQUAL& equal)
{
    T value {};

    if (!from.ValueMightBeTimeVarying()) {
        return from.Get(&value, fileTime(edit.firstFrame)) && equal(value);
    }
    for (double frame : SceneNodeAuthoring::getSampleFrames(edit)) {
        if (from.Get(&value, fileTime(frame)) && equal(value)) {
            return true;
        }
    }
    std::vector<double> times;
    from.GetTimeSamples(&times);
    for (double time : times) {
        if (from.Get(&value, PXR_NS::UsdTimeCode(time)) && equal(value)) {
            return true;
        }
    }

    return false;
}

/**
 * @brief Authors the file camera's world transform, its ancestors' flattened in, as xformable's
 * xformOp:transform: one time sample per frame of the project range, or its default when the
 * transform does not move over it.
 **/
bool
authorWorldTransform(const PXR_NS::UsdGeomCamera& fileCamera,
                     const PXR_NS::UsdGeomXformable& xformable,
                     const SceneLayerEdit& edit,
                     const FileTime& fileTime)
{
    const PXR_NS::UsdGeomXformOp op = xformable.MakeMatrixXform();

    if (!op) {
        return false;
    }
    const PXR_NS::UsdPrim prim = fileCamera.GetPrim();
    PXR_NS::UsdGeomXformCache cache;
    std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(edit);
    if (frames.empty()) {
        frames.push_back(edit.firstFrame);
    }
    std::vector<PXR_NS::GfMatrix4d> matrices;
    matrices.reserve(frames.size());
    bool moves = false;
    for (double frame : frames) {
        cache.SetTime(fileTime(frame));
        matrices.push_back(cache.GetLocalToWorldTransform(prim));
        moves = moves || (matrices.back() != matrices.front());
    }
    if (!moves) {
        return op.Set(matrices.front());
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (!op.Set(matrices[i], SceneNodeAuthoring::frameToTimeCode(edit, frames[i]))) {
            return false;
        }
    }

    return true;
}

// The translate, rotate (degrees, in rotateOrder) and scale knob values that compose matrix.
void
decomposeTransform(const PXR_NS::GfMatrix4d& matrix,
                   SceneRotateOrderEnum rotateOrder,
                   PXR_NS::GfVec3d* translate,
                   PXR_NS::GfVec3d* rotate,
                   PXR_NS::GfVec3d* scale)
{
    *translate = matrix.ExtractTranslation();
    PXR_NS::GfMatrix4d rotation(1.);
    for (int i = 0; i < 3; ++i) {
        const PXR_NS::GfVec3d row = matrix.GetRow3(i);
        (*scale)[i] = row.GetLength();
    }
    // A mirror is put on X.
    if (matrix.GetDeterminant3() < 0.) {
        (*scale)[0] = -(*scale)[0];
    }
    for (int i = 0; i < 3; ++i) {
        if ((*scale)[i] != 0.) {
            rotation.SetRow3(i, matrix.GetRow3(i) / (*scale)[i]);
        }
    }
    // Decompose() takes the axes last applied first.
    const PXR_NS::GfVec3d axes[3] = { PXR_NS::GfVec3d::XAxis(), PXR_NS::GfVec3d::YAxis(), PXR_NS::GfVec3d::ZAxis() };
    const int first = SceneNodeAuthoring::getRotateOrderAxis(rotateOrder, 0);
    const int second = SceneNodeAuthoring::getRotateOrderAxis(rotateOrder, 1);
    const int third = SceneNodeAuthoring::getRotateOrderAxis(rotateOrder, 2);
    const PXR_NS::GfVec3d angles = rotation.ExtractRotation().Decompose(axes[third], axes[second], axes[first]);
    (*rotate)[third] = angles[0];
    (*rotate)[second] = angles[1];
    (*rotate)[first] = angles[2];
}

// Shows value in dimension of knob, leaving a dimension that holds the user's keys or expression
// as it is: the file's value is shown only, and a group not being edited ignores the knobs.
void
setFileValue(const KnobDoublePtr& knob,
             int dimension,
             double value)
{
    if (knob->isAnimated(dimension) || !knob->getExpression(dimension).empty()) {
        return;
    }
    knob->setValue(value, ViewSpec::all(), dimension, true);
}

// What showFileValues() writes, read from the file at one time.
struct FileCameraValues {
    PXR_NS::GfMatrix4d world { 1. };
    PXR_NS::TfToken projection;
    float focalLength = 0.f;
    float horizontalAperture = 0.f;
    float verticalAperture = 0.f;
    float horizontalApertureOffset = 0.f;
    float verticalApertureOffset = 0.f;
    PXR_NS::GfVec2f clippingRange { 0.f, 0.f };
    float fStop = 0.f;
    float focusDistance = 0.f;
    double shutterOpen = 0.;
    double shutterClose = 0.;
    float exposure = 0.f;
    float exposureTime = 1.f;
    float exposureIso = 100.f;
    float exposureFStop = 1.f;
    float exposureResponsivity = 1.f;
};
} // anonymous namespace

// The file a file camera comes from.
struct USDCamera::FileCamera {
    SceneFileSource source;
    // Whether a read of the file for the knobs waits for SceneTeardown to be idle, and whether
    // one of those reads asked to select the first camera.
    std::atomic<bool> knobReadWaiting { false };
    std::atomic<bool> selectFirstWaiting { false };
};

// The knobs an authoring with Read From File reads, read once before it.
struct USDCamera::FileSettings {
    bool enabled = false;
    std::string path;
    // The selected camera's path, empty for the file's first.
    std::string cameraPath;
    double frameOffset = 0.;
    bool editTransform = false;
    bool editLens = false;
    bool editShutter = false;
    bool editClipping = false;
    bool editExposure = false;
};

USDCamera::USDCamera(NodePtr node)
    : NativeEffectBase(node)
    , _fileCamera(new FileCamera)
{
}

USDCamera::~USDCamera()
{
}

const NodeSpec*
USDCamera::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDCamera::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Camera"));
}

void
USDCamera::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobPagePtr lensPage = createKnob<KnobPage>(tr("Lens"));
    lensPage->setName(kUSDCameraPageLens);
    KnobPagePtr shutterPage = createKnob<KnobPage>(tr("Shutter And Exposure"));
    shutterPage->setName(kUSDCameraPageShutterAndExposure);

    const auto makeGroup = [this](const KnobPagePtr& parent, const QString& label, const char* name, bool opened) {
        KnobGroupPtr group = createKnob<KnobGroup>(label);
        group->setName(name);
        group->setDefaultValue(opened);
        parent->addKnob(group);

        return group;
    };
    KnobGroupPtr fileGroup;
    KnobGroupPtr transformGroup;
    KnobGroupPtr apertureGroup;
    KnobGroupPtr depthOfFieldGroup;
    KnobGroupPtr clippingGroup;
    KnobGroupPtr shutterGroup;
    KnobGroupPtr exposureGroup;

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Camera"), tr("The path of the camera prim the node authors."));

    fileGroup = makeGroup(page, tr("File"), kUSDCameraGroupFile, true);
    transformGroup = makeGroup(page, tr("Transform"), kUSDCameraGroupTransform, true);

    KnobBoolPtr readFromFile = createKnob<KnobBool>(tr("Read From File"));
    readFromFile->setName(kUSDCameraParamReadFromFile);
    readFromFile->setHintToolTip(tr("Takes the camera from a camera prim in a file, such as a tracked camera: its world "
                                    "transform, lens and clipping at every frame. The knobs show the file's values at the "
                                    "current frame; an Edit toggle lets a group's knobs override them."));
    readFromFile->setDefaultValue(false);
    readFromFile->setAnimationEnabled(false);
    fileGroup->addKnob(readFromFile);
    _readFromFile = readFromFile;

    KnobFilePtr file = createKnob<KnobFile>(tr("File"));
    file->setName(kUSDCameraParamFile);
    file->setHintToolTip(tr("The USD file (.usd, .usda, .usdc, .usdz) or Alembic file (.abc) holding the camera."));
    file->setFileExtensions({ "usd", "usda", "usdc", "usdz", "abc" });
    fileGroup->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kUSDCameraParamReload,
                                                    tr("Reads the file again, and every file it brings in, so the camera follows files changed on "
                                                       "disk. Each changed file is read again in place: every scene using it shows the new content. "
                                                       "Renders reading scenes are stopped or waited for first."));
    fileGroup->addKnob(reload);
    _reload = reload;

    KnobChoicePtr cameraPrim = createKnob<KnobChoice>(tr("Camera Prim"));
    cameraPrim->setName(kUSDCameraParamCameraPrim);
    cameraPrim->setHintToolTip(tr("The file's camera to read, by prim path. The first camera in the file by default."));
    cameraPrim->setAnimationEnabled(false);
    fileGroup->addKnob(cameraPrim);
    _cameraPrim = cameraPrim;

    KnobDoublePtr frameOffset = createKnob<KnobDouble>(tr("Frame Offset"));
    frameOffset->setName(kUSDCameraParamFrameOffset);
    frameOffset->setHintToolTip(tr("Frames added to the project frame before it is converted to the file's timecode: "
                                   "frame f reads the file at (f + offset) x the file's time codes per second / the "
                                   "project frame rate."));
    frameOffset->setAnimationEnabled(false);
    frameOffset->setDefaultValue(0.);
    fileGroup->addKnob(frameOffset);
    _frameOffset = frameOffset;

    _editTransform = createEditKnob(this, transformGroup, tr("Edit Transform"), kUSDCameraParamEditTransform,
                                    tr("Enables the transform knobs, which then move the file camera in its own space: "
                                       "they start at no change and act after the file's transform. Off shows the file's "
                                       "transform again."));
    _transform.create(this, transformGroup);

    _editLens = createEditKnob(this, lensPage, tr("Edit Lens"), kUSDCameraParamEditLens,
                               tr("Enables the lens knobs, from projection to focus distance, whose values then replace "
                                  "the file's. They start at the file's values at the current frame. Off shows the file's "
                                  "values again."));

    KnobChoicePtr projection = createKnob<KnobChoice>(tr("Projection"));
    projection->setName(kUSDCameraParamProjection);
    projection->setHintToolTip(tr("Perspective, or orthographic with the aperture as the width and height of the view."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("perspective", tr("Perspective").toStdString(), ""));
        options.push_back(ChoiceOption("orthographic", tr("Orthographic").toStdString(), ""));
        projection->populateChoices(options);
    }
    projection->setDefaultValue((int)eProjectionPerspective);
    projection->setAnimationEnabled(false);
    lensPage->addKnob(projection);
    _projection = projection;

    const double unbounded = -std::numeric_limits<double>::max();
    _focalLength = createLengthKnob(this, lensPage, tr("Focal Length"), kUSDCameraParamFocalLength,
                                    tr("The lens focal length, in millimetres."), 50., 0.);
    apertureGroup = makeGroup(lensPage, tr("Aperture"), kUSDCameraGroupAperture, true);
    _horizontalAperture = createLengthKnob(this, apertureGroup, tr("Horizontal Aperture"), kUSDCameraParamHorizontalAperture,
                                           tr("The width of the film back, in millimetres."), 36., 0.);
    _verticalAperture = createLengthKnob(this, apertureGroup, tr("Vertical Aperture"), kUSDCameraParamVerticalAperture,
                                         tr("The height of the film back, in millimetres."), 24., 0.);
    _horizontalApertureOffset = createLengthKnob(this, apertureGroup, tr("Horizontal Aperture Offset"), kUSDCameraParamHorizontalApertureOffset,
                                                 tr("Shifts the film back horizontally, in millimetres."), 0., unbounded);
    _verticalApertureOffset = createLengthKnob(this, apertureGroup, tr("Vertical Aperture Offset"), kUSDCameraParamVerticalApertureOffset,
                                               tr("Shifts the film back vertically, in millimetres."), 0., unbounded);
    depthOfFieldGroup = makeGroup(lensPage, tr("Depth Of Field"), kUSDCameraGroupDepthOfField, true);
    _fStop = createLengthKnob(this, depthOfFieldGroup, tr("F Stop"), kUSDCameraParamFStop,
                              tr("The lens aperture for depth of field. 0 turns depth of field off. It does not change "
                                 "brightness: Exposure F Stop does."),
                              0., 0.);
    _focusDistance = createLengthKnob(this, depthOfFieldGroup, tr("Focus Distance"), kUSDCameraParamFocusDistance,
                                      tr("The distance in focus, in scene units."), 0., 0.);
    clippingGroup = makeGroup(lensPage, tr("Clipping"), kUSDCameraGroupClipping, false);
    _editClipping = createEditKnob(this, clippingGroup, tr("Edit Clipping"), kUSDCameraParamEditClipping,
                                   tr("Enables Near and Far, whose values then replace the file's clipping range. They "
                                      "start at the file's values at the current frame. Off shows the file's values again."));
    _near = createLengthKnob(this, clippingGroup, tr("Near"), kUSDCameraParamNear,
                             tr("The near clipping distance, in scene units."), 0.1, 0.);
    _far = createLengthKnob(this, clippingGroup, tr("Far"), kUSDCameraParamFar,
                            tr("The far clipping distance, in scene units."), 10000., 0.);

    shutterGroup = makeGroup(shutterPage, tr("Shutter"), kUSDCameraGroupShutter, true);
    _editShutter = createEditKnob(this, shutterGroup, tr("Edit Shutter"), kUSDCameraParamEditShutter,
                                  tr("Enables the shutter knobs, whose values then replace the file's shutter. They start "
                                     "at the file's shutter at the current frame, under Custom. Off shows the file's "
                                     "shutter again."));
    _shutter = createLengthKnob(this, shutterGroup, tr("Shutter"), kUSDCameraParamShutter,
                                tr("How long the shutter is open, in frames. Storm's Motion Blur, on USDRenderSettings' Storm "
                                   "tab, and the other render delegates blur over it. Under Custom it shows Shutter Close minus Shutter "
                                   "Open."),
                                0.5, 0.);
    _shutter.lock()->setDisplayMaximum(1.);

    KnobChoicePtr shutterPosition = createKnob<KnobChoice>(tr("Shutter Position"));
    shutterPosition->setName(kUSDCameraParamShutterPosition);
    shutterPosition->setHintToolTip(tr("Where the shutter opens against the frame: Centred opens it Shutter / 2 before the "
                                       "frame and closes it Shutter / 2 after, Start opens it at the frame, End closes it at the "
                                       "frame. Custom sets Shutter Open and Shutter Close directly."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("centred", tr("Centred").toStdString(), ""));
        options.push_back(ChoiceOption("start", tr("Start").toStdString(), ""));
        options.push_back(ChoiceOption("end", tr("End").toStdString(), ""));
        options.push_back(ChoiceOption("custom", tr("Custom").toStdString(), ""));
        shutterPosition->populateChoices(options);
    }
    shutterPosition->setDefaultValue((int)eUSDCameraShutterPositionCentred);
    shutterGroup->addKnob(shutterPosition);
    _shutterPosition = shutterPosition;

    _shutterOpen = createLengthKnob(this, shutterGroup, tr("Shutter Open"), kUSDCameraParamShutterOpen,
                                    tr("When the shutter opens, in frames relative to the frame rendered: -0.25 opens it a "
                                       "quarter of a frame before. Written as the camera's shutter:open, which USDRender's "
                                       "Motion Blur for Storm and the other render delegates read. Set by Shutter and "
                                       "Shutter Position, and edited directly under Custom."),
                                    -0.25, unbounded);
    _shutterClose = createLengthKnob(this, shutterGroup, tr("Shutter Close"), kUSDCameraParamShutterClose,
                                     tr("When the shutter closes, in frames relative to the frame rendered, written as the "
                                        "camera's shutter:close. A Shutter Close not after Shutter Open renders without "
                                        "motion blur. Set by Shutter and Shutter Position, and edited directly under Custom."),
                                     0.25, unbounded);
    for (const KnobDoubleWPtr& weakShutter : { _shutterOpen, _shutterClose }) {
        KnobDoublePtr shutter = weakShutter.lock();
        shutter->setDisplayMinimum(-1.);
        shutter->setDisplayMaximum(1.);
    }

    exposureGroup = makeGroup(shutterPage, tr("Exposure"), kUSDCameraGroupExposure, true);
    _editExposure = createEditKnob(this, exposureGroup, tr("Edit Exposure"), kUSDCameraParamEditExposure,
                                   tr("Enables the exposure knobs, whose values then replace the file's. They start at the "
                                      "file's values at the current frame. Off shows the file's values again."));
    _exposure = createLengthKnob(this, exposureGroup, tr("Exposure"), kUSDCameraParamExposure,
                                 tr("The exposure in stops: each stop doubles the brightness of the light a render or the "
                                    "viewer shows. Left at its default and not animated, the camera authors no exposure."),
                                 0., unbounded);
    _exposureTime = createLengthKnob(this, exposureGroup, tr("Exposure Time"), kUSDCameraParamExposureTime,
                                     tr("The exposure time multiplier on brightness. 1 changes nothing. It does not set the "
                                        "shutter or motion blur: Shutter does."),
                                     1., 0.);
    _exposureIso = createLengthKnob(this, exposureGroup, tr("Exposure Iso"), kUSDCameraParamExposureIso,
                                    tr("The sensor sensitivity: brightness scales with Exposure Iso / 100, so 100 changes nothing."),
                                    100., 0.);
    _exposureFStop = createLengthKnob(this, exposureGroup, tr("Exposure F Stop"), kUSDCameraParamExposureFStop,
                                      tr("The aperture that sets brightness: brightness scales with 1 / Exposure F Stop squared, "
                                         "so 1 changes nothing. It does not change depth of field: F Stop does."),
                                      1., 0.);
    _exposureResponsivity = createLengthKnob(this, exposureGroup, tr("Exposure Responsivity"), kUSDCameraParamExposureResponsivity,
                                             tr("A multiplier on brightness for the sensor's response. 1 changes nothing."),
                                             1., 0.);

    KnobGroupPtr lensGroup = createKnob<KnobGroup>(tr("Lens Distortion Settings"));
    lensGroup->setName(kUSDCameraGroupLensDistortion);
    lensGroup->setHintToolTip(tr("The lens distortion authored on the camera, which nodes rendering through the camera can apply."));
    lensGroup->setDefaultValue(false);
    lensPage->addKnob(lensGroup);

    KnobBoolPtr lensDistortion = createKnob<KnobBool>(tr("Lens Distortion"));
    lensDistortion->setName(kUSDCameraParamLensDistortion);
    lensDistortion->setHintToolTip(tr("Authors a lens on the camera from the knobs below. Off authors none."));
    lensDistortion->setDefaultValue(false);
    lensDistortion->setAnimationEnabled(false);
    lensGroup->addKnob(lensDistortion);
    _lensDistortion = lensDistortion;

    KnobStringPtr lensName = createKnob<KnobString>(tr("Lens Name"));
    lensName->setName(kUSDCameraParamLensName);
    lensName->setHintToolTip(tr("The name of the lens prim, a child of the camera. It becomes the only lens the camera lists."));
    lensName->setDefaultValue("lens");
    lensName->setAnimationEnabled(false);
    lensGroup->addKnob(lensName);
    _lensName = lensName;

    _lens.create(this, lensGroup);

    refreshKnobStates();
} // USDCamera::initializeKnobs

std::vector<KnobIPtr>
USDCamera::getTransformKnobs() const
{
    return { _transform.translate.lock(), _transform.rotate.lock(), _transform.scale.lock(), _transform.uniformScale.lock(), _transform.rotateOrder.lock() };
}

std::vector<KnobIPtr>
USDCamera::getLensKnobs() const
{
    return { _projection.lock(), _focalLength.lock(), _horizontalAperture.lock(), _verticalAperture.lock(), _horizontalApertureOffset.lock(),
             _verticalApertureOffset.lock(), _fStop.lock(), _focusDistance.lock() };
}

std::vector<KnobIPtr>
USDCamera::getShutterKnobs() const
{
    return { _shutter.lock(), _shutterPosition.lock(), _shutterOpen.lock(), _shutterClose.lock() };
}

void
USDCamera::getShutterAtTime(double time,
                            double* open,
                            double* close) const
{
    KnobDoublePtr shutter = _shutter.lock();
    KnobChoicePtr shutterPosition = _shutterPosition.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();

    *open = 0.;
    *close = 0.;
    if (!shutter || !shutterPosition || !shutterOpen || !shutterClose) {
        return;
    }
    const int position = shutterPosition->getValueAtTime(time, 0);
    if (position == (int)eUSDCameraShutterPositionCustom) {
        *open = shutterOpen->getValueAtTime(time, 0);
        *close = shutterClose->getValueAtTime(time, 0);

        return;
    }
    placeShutter(position, shutter->getValueAtTime(time, 0), open, close);
}

bool
USDCamera::isShutterAnimated() const
{
    for (const KnobIPtr& knob : getShutterKnobs()) {
        if (SceneNodeAuthoring::isAnimated(knob)) {
            return true;
        }
    }

    return false;
}

void
USDCamera::showComputedShutter(double time)
{
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobBoolPtr editShutter = _editShutter.lock();
    KnobDoublePtr shutter = _shutter.lock();
    KnobChoicePtr shutterPosition = _shutterPosition.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();

    if (!readFromFile || !editShutter || !shutter || !shutterPosition || !shutterOpen || !shutterClose) {
        return;
    }
    // The file's shutter is shown by showFileValues().
    if (readFromFile->getValue() && !editShutter->getValue()) {
        return;
    }
    double open = 0.;
    double close = 0.;
    getShutterAtTime(time, &open, &close);
    // Each write calls knobChanged(), which shows the shutter again: unchanged values end it.
    const auto show = [](const KnobDoublePtr& knob, double value) {
        if (knob->getValue() != value) {
            setFileValue(knob, 0, value);
        }
    };
    if (shutterPosition->getValueAtTime(time, 0) == (int)eUSDCameraShutterPositionCustom) {
        show(shutter, close - open);
    } else {
        show(shutterOpen, open);
        show(shutterClose, close);
    }
}

std::vector<KnobIPtr>
USDCamera::getClippingKnobs() const
{
    return { _near.lock(), _far.lock() };
}

std::vector<KnobIPtr>
USDCamera::getExposureKnobs() const
{
    return { _exposure.lock(), _exposureTime.lock(), _exposureIso.lock(), _exposureFStop.lock(), _exposureResponsivity.lock() };
}

void
USDCamera::refreshKnobStates()
{
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobBoolPtr editTransform = _editTransform.lock();
    KnobBoolPtr editLens = _editLens.lock();
    KnobBoolPtr editShutter = _editShutter.lock();
    KnobBoolPtr editClipping = _editClipping.lock();
    KnobBoolPtr editExposure = _editExposure.lock();
    KnobChoicePtr shutterPosition = _shutterPosition.lock();

    if (!readFromFile || !editTransform || !editLens || !editShutter || !editClipping || !editExposure || !shutterPosition) {
        return;
    }
    const bool fromFile = readFromFile->getValue();
    const std::vector<KnobIPtr> fileKnobs = { _file.lock(), _reload.lock(), _cameraPrim.lock(), _frameOffset.lock(), editTransform, editLens, editShutter, editClipping, editExposure };
    for (const KnobIPtr& knob : fileKnobs) {
        if (knob) {
            knob->setSecret(!fromFile);
        }
    }
    // The file drives a group not being edited: its knobs only show the file's values, which
    // must neither key the node nor ask for a render as they follow the timeline.
    const auto drive = [](const std::vector<KnobIPtr>& knobs, bool driven) {
        for (const KnobIPtr& knob : knobs) {
            if (!knob) {
                continue;
            }
            knob->setAllDimensionsEnabled(!driven);
            if (knob->isHashExempt() != driven) {
                knob->setHashExempt(driven);
                knob->setEvaluateOnChange(!driven);
            }
        }
    };
    drive(getTransformKnobs(), fromFile && !editTransform->getValue());
    drive(getLensKnobs(), fromFile && !editLens->getValue());
    const bool fileShutter = fromFile && !editShutter->getValue();
    const bool custom = (shutterPosition->getValue() == (int)eUSDCameraShutterPositionCustom);
    drive({ shutterPosition }, fileShutter);
    drive({ _shutter.lock() }, fileShutter || custom);
    drive({ _shutterOpen.lock(), _shutterClose.lock() }, fileShutter || !custom);
    drive(getClippingKnobs(), fromFile && !editClipping->getValue());
    drive(getExposureKnobs(), fromFile && !editExposure->getValue());
} // USDCamera::refreshKnobStates

void
USDCamera::refreshCameraChoices(bool selectFirst)
{
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobFilePtr file = _file.lock();
    KnobChoicePtr cameraPrim = _cameraPrim.lock();

    if (!readFromFile || !file || !cameraPrim || !readFromFile->getValue()) {
        return;
    }
    const std::string path = file->getSingleFilePath();
    if (path.empty() || deferKnobReadWhileTeardownPending(selectFirst)) {
        return;
    }
    std::vector<ChoiceOption> options;
    {
        SceneWriteBarrier::ReadScope read;
        std::string error;
        PXR_NS::SdfLayerRefPtr layer = SceneFileSource::openLayer(path, &error);
        PXR_NS::UsdStageRefPtr stage = layer ? _fileCamera->source.getStage(layer) : PXR_NS::UsdStageRefPtr();
        // An unreadable file keeps the menu, and the selection, for the authoring to report.
        if (!stage) {
            return;
        }
        for (const PXR_NS::SdfPath& camera : listCameras(stage)) {
            options.push_back(ChoiceOption(camera.GetString(), "", ""));
        }
    }
    cameraPrim->populateChoices(options);
    if (selectFirst && !options.empty() && (cameraPrim->getActiveEntry().id.empty() || !cameraPrim->isActiveEntryPresentInEntries())) {
        cameraPrim->setValueFromID(options.front().id, 0);
    }
} // USDCamera::refreshCameraChoices

bool
USDCamera::deferKnobReadWhileTeardownPending(bool selectFirst)
{
    // Stating each file to tell a closed scene's stale layer from a current one would be disk
    // access on the main thread, so any pending teardown puts the read off.
    if (SceneTeardown::getPendingCount() == 0) {
        return false;
    }
    if (selectFirst) {
        _fileCamera->selectFirstWaiting = true;
    }
    if (_fileCamera->knobReadWaiting.exchange(true)) {
        return true;
    }
    const std::weak_ptr<EffectInstance> owner = weak_from_this();
    SceneTeardown::notifyWhenIdle([this, owner]() {
        const EffectInstancePtr alive = owner.lock();
        if (!alive) {
            return;
        }
        _fileCamera->knobReadWaiting = false;
        refreshCameraChoices(_fileCamera->selectFirstWaiting.exchange(false));
        showFileValues(getCurrentTime());
    });

    return true;
}

void
USDCamera::rekeyAfterTeardown()
{
    KnobFilePtr file = _file.lock();

    // Its hash holds the stamp the file had when the closed scene read it.
    if (file) {
        file->invalidateContentHash();
    }
    invalidateSceneLayer();
    clearActionsCache();
    clearPersistentMessage(false);
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
    refreshCameraChoices(false);
    showFileValues(getCurrentTime());
    evaluate(true, true);
}

void
USDCamera::showFileValues(double time)
{
    KnobBoolPtr editTransform = _editTransform.lock();
    KnobBoolPtr editLens = _editLens.lock();
    KnobBoolPtr editShutter = _editShutter.lock();
    KnobBoolPtr editClipping = _editClipping.lock();
    KnobBoolPtr editExposure = _editExposure.lock();

    if (!editTransform || !editLens || !editShutter || !editClipping || !editExposure) {
        return;
    }
    showFileValues(time, !editTransform->getValue(), !editLens->getValue(), !editShutter->getValue(), !editClipping->getValue(), !editExposure->getValue());
}

void
USDCamera::showFileValues(double time,
                          bool transform,
                          bool lens,
                          bool shutter,
                          bool clipping,
                          bool exposure)
{
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobFilePtr file = _file.lock();
    KnobChoicePtr cameraPrim = _cameraPrim.lock();
    KnobDoublePtr frameOffset = _frameOffset.lock();

    if (!readFromFile || !file || !cameraPrim || !frameOffset || !readFromFile->getValue() || (!transform && !lens && !shutter && !clipping && !exposure)) {
        return;
    }
    const std::string path = file->getSingleFilePath();
    if (path.empty() || deferKnobReadWhileTeardownPending(false)) {
        return;
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const double framesPerSecond = project ? project->getProjectFrameRate() : 0.;
    const double metersPerUnit = project ? project->getProjectMetersPerUnit() : 1.;

    // Read under the barrier, written after it: writing knobs may wait on renders.
    FileCameraValues values;
    {
        SceneWriteBarrier::ReadScope read;
        std::string error;
        PXR_NS::SdfLayerRefPtr layer = SceneFileSource::openLayer(path, &error);
        PXR_NS::UsdStageRefPtr stage = layer ? _fileCamera->source.getStage(layer) : PXR_NS::UsdStageRefPtr();
        if (!stage) {
            return;
        }
        const PXR_NS::UsdGeomCamera camera = findFileCamera(stage, path, cameraPrim->getActiveEntry().id, &error);
        if (!camera) {
            return;
        }
        const FileTime fileTimeMap = makeFileTime(stage, frameOffset->getValue(), framesPerSecond);
        const PXR_NS::UsdTimeCode fileTime = fileTimeMap(time);
        values.world = camera.ComputeLocalToWorldTransform(fileTime);
        camera.GetProjectionAttr().Get(&values.projection, fileTime);
        camera.GetFocalLengthAttr().Get(&values.focalLength, fileTime);
        camera.GetHorizontalApertureAttr().Get(&values.horizontalAperture, fileTime);
        camera.GetVerticalApertureAttr().Get(&values.verticalAperture, fileTime);
        camera.GetHorizontalApertureOffsetAttr().Get(&values.horizontalApertureOffset, fileTime);
        camera.GetVerticalApertureOffsetAttr().Get(&values.verticalApertureOffset, fileTime);
        camera.GetClippingRangeAttr().Get(&values.clippingRange, fileTime);
        camera.GetFStopAttr().Get(&values.fStop, fileTime);
        camera.GetFocusDistanceAttr().Get(&values.focusDistance, fileTime);
        camera.GetShutterOpenAttr().Get(&values.shutterOpen, fileTime);
        camera.GetShutterCloseAttr().Get(&values.shutterClose, fileTime);
        camera.GetExposureAttr().Get(&values.exposure, fileTime);
        camera.GetExposureTimeAttr().Get(&values.exposureTime, fileTime);
        camera.GetExposureIsoAttr().Get(&values.exposureIso, fileTime);
        camera.GetExposureFStopAttr().Get(&values.exposureFStop, fileTime);
        camera.GetExposureResponsivityAttr().Get(&values.exposureResponsivity, fileTime);
        values.shutterOpen *= shutterToFrames(fileTimeMap);
        values.shutterClose *= shutterToFrames(fileTimeMap);
    }

    beginChanges();
    if (transform) {
        KnobDoublePtr translate = _transform.translate.lock();
        KnobDoublePtr rotate = _transform.rotate.lock();
        KnobDoublePtr scale = _transform.scale.lock();
        KnobDoublePtr uniformScale = _transform.uniformScale.lock();
        KnobChoicePtr rotateOrder = _transform.rotateOrder.lock();
        if (translate && rotate && scale && uniformScale && rotateOrder) {
            PXR_NS::GfVec3d t, r, s;
            decomposeTransform(values.world, (SceneRotateOrderEnum)rotateOrder->getValue(), &t, &r, &s);
            for (int i = 0; i < 3; ++i) {
                setFileValue(translate, i, t[i]);
                setFileValue(rotate, i, r[i]);
                setFileValue(scale, i, s[i]);
            }
            setFileValue(uniformScale, 0, 1.);
        }
    }
    if (lens) {
        // The knobs' millimetres, at the project's units, as authoring them would write the file's values.
        const double cameraUnitsToMillimetres = 100. * metersPerUnit;
        KnobChoicePtr projection = _projection.lock();
        if (projection) {
            projection->setValue((values.projection == PXR_NS::UsdGeomTokens->orthographic) ? (int)eProjectionOrthographic : (int)eProjectionPerspective, ViewSpec::all(), 0, true);
        }
        const std::pair<KnobDoubleWPtr, double> lengths[] = {
            { _focalLength, values.focalLength * cameraUnitsToMillimetres },
            { _horizontalAperture, values.horizontalAperture * cameraUnitsToMillimetres },
            { _verticalAperture, values.verticalAperture * cameraUnitsToMillimetres },
            { _horizontalApertureOffset, values.horizontalApertureOffset * cameraUnitsToMillimetres },
            { _verticalApertureOffset, values.verticalApertureOffset * cameraUnitsToMillimetres },
            { _fStop, values.fStop },
            { _focusDistance, values.focusDistance },
        };
        for (const std::pair<KnobDoubleWPtr, double>& length : lengths) {
            KnobDoublePtr knob = length.first.lock();
            if (knob) {
                setFileValue(knob, 0, length.second);
            }
        }
    }
    if (shutter) {
        const std::pair<KnobDoubleWPtr, double> shutterValues[] = {
            { _shutterOpen, values.shutterOpen },
            { _shutterClose, values.shutterClose },
            { _shutter, values.shutterClose - values.shutterOpen },
        };
        for (const std::pair<KnobDoubleWPtr, double>& shutterValue : shutterValues) {
            KnobDoublePtr knob = shutterValue.first.lock();
            if (knob) {
                setFileValue(knob, 0, shutterValue.second);
            }
        }
    }
    if (clipping) {
        KnobDoublePtr nearKnob = _near.lock();
        KnobDoublePtr farKnob = _far.lock();
        if (nearKnob && farKnob) {
            setFileValue(nearKnob, 0, values.clippingRange[0]);
            setFileValue(farKnob, 0, values.clippingRange[1]);
        }
    }
    if (exposure) {
        const std::pair<KnobDoubleWPtr, double> exposureValues[] = {
            { _exposure, values.exposure },
            { _exposureTime, values.exposureTime },
            { _exposureIso, values.exposureIso },
            { _exposureFStop, values.exposureFStop },
            { _exposureResponsivity, values.exposureResponsivity },
        };
        for (const std::pair<KnobDoubleWPtr, double>& exposureValue : exposureValues) {
            KnobDoublePtr knob = exposureValue.first.lock();
            if (knob) {
                setFileValue(knob, 0, exposureValue.second);
            }
        }
    }
    endChanges();
} // USDCamera::showFileValues

void
USDCamera::onKnobsLoaded()
{
    refreshKnobStates();
    _lens.updateVisibility();
    refreshCameraChoices(false);
    showFileValues(getCurrentTime());
    showComputedShutter(getCurrentTime());
}

void
USDCamera::onEffectCreated(bool /*mayCreateFileDialog*/,
                           const CreateNodeArgs& /*args*/)
{
    // After the knobs are loaded, project or preset, and before any render.
    stampFileClosure();
}

void
USDCamera::stampFileClosure()
{
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobFilePtr file = _file.lock();
    const bool enabled = readFromFile && file && readFromFile->getValue();

    _fileCamera->source.load(enabled ? file->getSingleFilePath() : std::string());
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
}

void
USDCamera::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                             double time)
{
    NativeEffectBase::refreshExtraStateAfterTimeChanged(isPlayback, time);
    // Writing knobs during playback would only slow it down; the knobs catch up when it stops.
    if (!isPlayback) {
        showFileValues(time);
        showComputedShutter(time);
    }
}

bool
USDCamera::knobChanged(KnobI* k,
                       ValueChangedReasonEnum reason,
                       ViewSpec /*view*/,
                       double time,
                       bool /*originatedFromMainThread*/)
{
    AppInstancePtr app = getApp();
    const bool loading = app && app->getProject() && app->getProject()->isLoadingProject();

    if (!k || loading || (reason == eValueChangedReasonTimeChanged)) {
        return false;
    }
    if (_lens.isModel(k)) {
        _lens.updateVisibility();

        return true;
    }
    KnobBoolPtr readFromFile = _readFromFile.lock();
    KnobFilePtr file = _file.lock();
    KnobButtonPtr reload = _reload.lock();
    KnobChoicePtr cameraPrim = _cameraPrim.lock();
    KnobDoublePtr frameOffset = _frameOffset.lock();
    KnobBoolPtr editTransform = _editTransform.lock();
    KnobBoolPtr editLens = _editLens.lock();
    KnobBoolPtr editShutter = _editShutter.lock();
    KnobBoolPtr editClipping = _editClipping.lock();
    KnobBoolPtr editExposure = _editExposure.lock();
    KnobDoublePtr shutter = _shutter.lock();
    KnobChoicePtr shutterPosition = _shutterPosition.lock();
    KnobDoublePtr shutterOpen = _shutterOpen.lock();
    KnobDoublePtr shutterClose = _shutterClose.lock();
    if (!readFromFile || !file || !reload || !cameraPrim || !frameOffset || !editTransform || !editLens || !editShutter || !editClipping || !editExposure || !shutter || !shutterPosition
        || !shutterOpen || !shutterClose) {
        return false;
    }

    if (k == reload.get()) {
        // As USDRead: the node's hash moves once the layers hold the new content, and a reload
        // that ends inside this call leaves the render to the Reload bracket.
        const std::shared_ptr<bool> inCall = std::make_shared<bool>(true);
        _fileCamera->source.reload(file->getSingleFilePath(), weak_from_this(), [this, inCall](bool ok, const std::string& error, const std::vector<std::string>& reloaded) {
            KnobFilePtr reloadedFile = _file.lock();
            if (!ok) {
                setPersistentMessage(eMessageTypeError, tr("Reload failed: %1").arg(QString::fromStdString(error)).toStdString());
            } else {
                clearPersistentMessage(false);
            }
            purgeCaches();
            // Same as USDRead: the Reload bracket hashed this node before purgeCaches() moved its
            // hash inputs.
            NodePtr node = getNode();
            if (node) {
                node->markHashDirty();
            }
            SceneFileSource::reloadOtherReaders(reloaded, reloadedFile ? reloadedFile->getResolvedPath() : std::string(), this);
            // A camera gone from the file stays selected, so the node reports it.
            refreshCameraChoices(false);
            showFileValues(getCurrentTime());
            if (!*inCall) {
                evaluate(true, true);
            }
        });
        *inCall = false;

        return true;
    }
    if (k == readFromFile.get()) {
        stampFileClosure();
        refreshKnobStates();
        refreshCameraChoices(true);
        showFileValues(time);
        showComputedShutter(time);

        return true;
    }
    if (k == file.get()) {
        stampFileClosure();
        refreshCameraChoices(true);
        showFileValues(time);

        return true;
    }
    if ((k == cameraPrim.get()) || (k == frameOffset.get())) {
        showFileValues(time);

        return true;
    }
    if (k == editTransform.get()) {
        if (editTransform->getValue()) {
            // The knobs become an offset from the file's transform, starting at none.
            for (const KnobIPtr& knob : getTransformKnobs()) {
                if (knob && (knob != _transform.rotateOrder.lock())) {
                    for (int i = 0; i < knob->getDimension(); ++i) {
                        knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(i);
                    }
                }
            }
        } else {
            showFileValues(time, true, false, false, false, false);
        }
        refreshKnobStates();

        return true;
    }
    // Edit on starts from the file's values, off restores them.
    if (k == editLens.get()) {
        showFileValues(time, false, true, false, false, false);
        refreshKnobStates();

        return true;
    }
    if (k == editShutter.get()) {
        // The file's shutter need not be one Shutter Position places, so editing starts from it
        // under Custom.
        showFileValues(time, false, false, true, false, false);
        // A keyed or expression-driven Shutter Position is the user's: setting it would key it.
        if (editShutter->getValue() && readFromFile->getValue() && !SceneNodeAuthoring::isAnimated(shutterPosition)) {
            shutterPosition->setValue((int)eUSDCameraShutterPositionCustom);
        }
        refreshKnobStates();
        showComputedShutter(time);

        return true;
    }
    if (k == shutterPosition.get()) {
        refreshKnobStates();
        showComputedShutter(time);

        return true;
    }
    if ((k == shutter.get()) || (k == shutterOpen.get()) || (k == shutterClose.get())) {
        showComputedShutter(time);

        return true;
    }
    if (k == editClipping.get()) {
        showFileValues(time, false, false, false, true, false);
        refreshKnobStates();

        return true;
    }
    if (k == editExposure.get()) {
        showFileValues(time, false, false, false, false, true);
        refreshKnobStates();

        return true;
    }

    return false;
} // USDCamera::knobChanged

void
USDCamera::purgeCaches()
{
    KnobFilePtr file = _file.lock();

    if (file) {
        file->invalidateFileStamp();
    }
    _fileCamera->source.purgeStamps();
    invalidateSceneLayer();
    clearActionsCache();
}

void
USDCamera::purgeCachesKeepingFileStamps()
{
    // The layers stay as loaded; the next evaluation authors from them again.
    invalidateSceneLayer();
    clearActionsCache();
}

bool
USDCamera::refreshFileDependencies(const std::vector<std::string>& paths)
{
    if (!_fileCamera->source.refresh(paths)) {
        return false;
    }
    invalidateSceneLayer();
    clearActionsCache();
    // As after this node's own Reload.
    refreshCameraChoices(false);
    showFileValues(getCurrentTime());

    return true;
}

void
USDCamera::appendNodeContentHash(ContentHasher& h) const
{
    // The file's own stamp is in the File knob's hash; this covers every file it brings in.
    h.appendU64(_fileCamera->source.getDigest());
}

bool
USDCamera::authorLayer(const SceneLayerEdit& edit,
                       const FileSettings& file,
                       std::string* errorMessage) const
{
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }

    // The file camera, opened before this layer's stage so its diagnostics come first.
    PXR_NS::UsdGeomCamera fileCamera;
    FileTime fileTime;
    if (file.enabled) {
        PXR_NS::SdfLayerRefPtr fileLayer = SceneFileSource::openLayer(file.path, errorMessage);
        if (!fileLayer) {
            return false;
        }
        _fileCamera->source.hold(fileLayer);
        PXR_NS::UsdStageRefPtr fileStage = _fileCamera->source.getStage(fileLayer);
        if (!fileStage) {
            *errorMessage = tr("USD could not compose %1.").arg(QString::fromStdString(file.path)).toStdString();

            return false;
        }
        fileCamera = findFileCamera(fileStage, file.path, file.cameraPath, errorMessage);
        if (!fileCamera) {
            return false;
        }
        fileTime = makeFileTime(fileStage, file.frameOffset, edit.framesPerSecond);
    }

    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, path);
    if (!camera) {
        *errorMessage = tr("USD could not define a camera at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    if (file.enabled) {
        if (!authorWorldTransform(fileCamera, camera, edit, fileTime)) {
            *errorMessage = tr("USD could not author the transform of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
        // The knobs' ops follow the file's matrix in the op order, so they act in the camera's space.
        if (file.editTransform && !SceneNodeAuthoring::authorTransform(_transform, camera, edit, errorMessage)) {
            return false;
        }
    } else if (!SceneNodeAuthoring::authorTransform(_transform, camera, edit, errorMessage)) {
        return false;
    }

    KnobChoicePtr projection = _projection.lock();
    KnobDoublePtr focalLength = _focalLength.lock();
    KnobDoublePtr horizontalAperture = _horizontalAperture.lock();
    KnobDoublePtr verticalAperture = _verticalAperture.lock();
    KnobDoublePtr horizontalApertureOffset = _horizontalApertureOffset.lock();
    KnobDoublePtr verticalApertureOffset = _verticalApertureOffset.lock();
    KnobDoublePtr nearKnob = _near.lock();
    KnobDoublePtr farKnob = _far.lock();
    KnobDoublePtr fStop = _fStop.lock();
    KnobDoublePtr focusDistance = _focusDistance.lock();
    const std::vector<KnobIPtr> exposureKnobs = getExposureKnobs();
    if (std::find(exposureKnobs.begin(), exposureKnobs.end(), KnobIPtr()) != exposureKnobs.end()) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    if (!projection || !focalLength || !horizontalAperture || !verticalAperture || !horizontalApertureOffset || !verticalApertureOffset || !nearKnob || !farKnob || !fStop || !focusDistance
        || !_shutter.lock() || !_shutterPosition.lock() || !_shutterOpen.lock() || !_shutterClose.lock()) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }

    // Millimetres to tenths of a scene unit: a tenth of a scene unit is 100 x the project's
    // metersPerUnit mm.
    const double millimetresToCameraUnits = reciprocalOrInfinity(productOrInfinity(100., SceneNodeAuthoring::getMetersPerUnit(edit)));
    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    bool authored = true;
    const auto fileAttr = [&](PXR_NS::UsdAttribute (PXR_NS::UsdGeomCamera::*getter)() const) {
        return file.enabled ? (fileCamera.*getter)() : PXR_NS::UsdAttribute();
    };
    // The file's values are copied as they are, in its units: a units mismatch is only warned of.
    // An edited group overrides only the attributes whose knob was changed from what the file
    // holds, so the file's samples stay on the others.
    const auto authorLength = [&](const PXR_NS::UsdAttribute& from,
                                  const PXR_NS::UsdAttribute& to,
                                  const KnobDoublePtr& knob,
                                  double knobToFile) {
        if (file.enabled && (!file.editLens || (!isAnimated(knob) && fileHolds<float>(from, edit, fileTime, [&](float v) { return nearlyEqual(productOrInfinity(knob->getValue(), knobToFile), v); })))) {
            return copyAttribute<float>(from, to, edit, fileTime);
        }

        return authorValue(to, edit, isAnimated(knob), [&knob, knobToFile](double frame) {
            return knobValueAsFloat(productOrInfinity(knob->getValueAtTime(frame, 0), knobToFile));
        });
    };
    // Renderers read the shutter as a double, so it is copied and authored as one.
    const bool shutterAnimated = isShutterAnimated();
    const auto authorShutter = [&](const PXR_NS::UsdAttribute& from,
                                   const PXR_NS::UsdAttribute& to,
                                   bool closing) {
        const auto shutterAt = [this, closing](double frame) {
            double open = 0.;
            double close = 0.;

            getShutterAtTime(frame, &open, &close);

            return closing ? close : open;
        };
        // The file's offsets are in its time codes, the knobs' in project frames.
        const double toFrames = shutterToFrames(fileTime);
        if (file.enabled && (!file.editShutter || (!shutterAnimated && fileHolds<double>(from, edit, fileTime, [&](double v) { return nearlyEqual(shutterAt(edit.firstFrame), v * toFrames); })))) {
            return authorValue(to, edit, from.ValueMightBeTimeVarying(), [&from, &fileTime, toFrames](double frame) {
                double value = 0.;

                from.Get(&value, fileTime(frame));

                return value * toFrames;
            });
        }

        return authorValue(to, edit, shutterAnimated, shutterAt);
    };
    // An exposure attribute exists only when the file authors it or the knob is animated or off
    // its default: any authored one enables the viewer's camera exposure control.
    using ExposureGetter = PXR_NS::UsdAttribute (PXR_NS::UsdGeomCamera::*)() const;
    using ExposureCreator = PXR_NS::UsdAttribute (PXR_NS::UsdGeomCamera::*)(const PXR_NS::VtValue&, bool) const;
    const auto authorExposure = [&](ExposureGetter getter,
                                    ExposureCreator creator,
                                    const KnobDoublePtr& knob) {
        const PXR_NS::UsdAttribute from = fileAttr(getter);
        const bool fileAuthors = from && from.HasAuthoredValue();
        const auto toFile = [&](const PXR_NS::UsdAttribute& to) {
            return copyAttribute<float>(from, to, edit, fileTime);
        };
        const auto toKnob = [&](const PXR_NS::UsdAttribute& to) {
            return authorValue(to, edit, isAnimated(knob), [&knob](double frame) {
                return knobValueAsFloat(knob->getValueAtTime(frame, 0));
            });
        };
        if (fileAuthors && (!file.editExposure || (!isAnimated(knob) && fileHolds<float>(from, edit, fileTime, [&](float v) { return nearlyEqual(knob->getValue(), v); })))) {
            return toFile((camera.*creator)(PXR_NS::VtValue(), false));
        }
        const bool knobAuthors = (!file.enabled || file.editExposure) && (fileAuthors || isAnimated(knob) || (knob->getValue() != knob->getDefaultValue(0)));
        if (!knobAuthors) {
            return true;
        }

        return toKnob((camera.*creator)(PXR_NS::VtValue(), false));
    };
    {
        const PXR_NS::TfToken knobProjection = (projection->getValue() == (int)eProjectionOrthographic) ? PXR_NS::UsdGeomTokens->orthographic : PXR_NS::UsdGeomTokens->perspective;
        if (file.enabled && (!file.editLens || fileHolds<PXR_NS::TfToken>(fileAttr(&PXR_NS::UsdGeomCamera::GetProjectionAttr), edit, fileTime, [&](const PXR_NS::TfToken& v) { return v == knobProjection; }))) {
            authored = copyAttribute<PXR_NS::TfToken>(fileAttr(&PXR_NS::UsdGeomCamera::GetProjectionAttr), camera.CreateProjectionAttr(), edit, fileTime);
        } else {
            authored = camera.CreateProjectionAttr().Set(knobProjection);
        }
    }
    authored = authored
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetFocalLengthAttr), camera.CreateFocalLengthAttr(), focalLength, millimetresToCameraUnits)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetHorizontalApertureAttr), camera.CreateHorizontalApertureAttr(), horizontalAperture, millimetresToCameraUnits)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetVerticalApertureAttr), camera.CreateVerticalApertureAttr(), verticalAperture, millimetresToCameraUnits)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetHorizontalApertureOffsetAttr), camera.CreateHorizontalApertureOffsetAttr(), horizontalApertureOffset, millimetresToCameraUnits)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetVerticalApertureOffsetAttr), camera.CreateVerticalApertureOffsetAttr(), verticalApertureOffset, millimetresToCameraUnits)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetFStopAttr), camera.CreateFStopAttr(), fStop, 1.)
        && authorLength(fileAttr(&PXR_NS::UsdGeomCamera::GetFocusDistanceAttr), camera.CreateFocusDistanceAttr(), focusDistance, 1.)
        && authorShutter(fileAttr(&PXR_NS::UsdGeomCamera::GetShutterOpenAttr), camera.CreateShutterOpenAttr(), false)
        && authorShutter(fileAttr(&PXR_NS::UsdGeomCamera::GetShutterCloseAttr), camera.CreateShutterCloseAttr(), true);
    if (authored) {
        const bool clippingAnimated = isAnimated(nearKnob) || isAnimated(farKnob);
        const bool keepClipping = file.enabled
            && (!file.editClipping
                || (!clippingAnimated
                    && fileHolds<PXR_NS::GfVec2f>(fileAttr(&PXR_NS::UsdGeomCamera::GetClippingRangeAttr), edit, fileTime, [&](const PXR_NS::GfVec2f& v) {
                           return nearlyEqual(nearKnob->getValue(), v[0]) && nearlyEqual(farKnob->getValue(), v[1]);
                       })));
        if (keepClipping) {
            authored = copyAttribute<PXR_NS::GfVec2f>(fileAttr(&PXR_NS::UsdGeomCamera::GetClippingRangeAttr), camera.CreateClippingRangeAttr(), edit, fileTime);
        } else {
            authored = authorValue(camera.CreateClippingRangeAttr(), edit, clippingAnimated, [&nearKnob, &farKnob](double frame) {
                return PXR_NS::GfVec2f(knobValueAsFloat(nearKnob->getValueAtTime(frame, 0)), knobValueAsFloat(farKnob->getValueAtTime(frame, 0)));
            });
        }
    }
    authored = authored
        && authorExposure(&PXR_NS::UsdGeomCamera::GetExposureAttr, &PXR_NS::UsdGeomCamera::CreateExposureAttr, _exposure.lock())
        && authorExposure(&PXR_NS::UsdGeomCamera::GetExposureTimeAttr, &PXR_NS::UsdGeomCamera::CreateExposureTimeAttr, _exposureTime.lock())
        && authorExposure(&PXR_NS::UsdGeomCamera::GetExposureIsoAttr, &PXR_NS::UsdGeomCamera::CreateExposureIsoAttr, _exposureIso.lock())
        && authorExposure(&PXR_NS::UsdGeomCamera::GetExposureFStopAttr, &PXR_NS::UsdGeomCamera::CreateExposureFStopAttr, _exposureFStop.lock())
        && authorExposure(&PXR_NS::UsdGeomCamera::GetExposureResponsivityAttr, &PXR_NS::UsdGeomCamera::CreateExposureResponsivityAttr, _exposureResponsivity.lock());
    if (!authored) {
        *errorMessage = tr("USD could not author the camera at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    KnobBoolPtr lensDistortion = _lensDistortion.lock();
    KnobStringPtr lensName = _lensName.lock();
    if (!lensDistortion || !lensName) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    if (lensDistortion->getValue()) {
        SceneLens::LensValues lens;
        if (!_lens.fill(edit, &lens, errorMessage)) {
            return false;
        }
        std::string lensError;
        if (!SceneLens::authorLens(stage, path, lensName->getValue(), lens, SceneLens::eAddModeReplace, &lensError)) {
            *errorMessage = lensError;

            return false;
        }
    }

    return true;
} // USDCamera::authorLayer

StatusEnum
USDCamera::renderScene(const SceneRenderActionArgs& args,
                       ScenePayload* outputScene,
                       std::string* errorMessage)
{
    FileSettings file;
    {
        KnobBoolPtr readFromFile = _readFromFile.lock();
        file.enabled = readFromFile && readFromFile->getValue();
    }
    if (file.enabled) {
        KnobFilePtr fileKnob = _file.lock();
        KnobChoicePtr cameraPrim = _cameraPrim.lock();
        KnobDoublePtr frameOffset = _frameOffset.lock();
        KnobBoolPtr editTransform = _editTransform.lock();
        KnobBoolPtr editLens = _editLens.lock();
        KnobBoolPtr editShutter = _editShutter.lock();
        KnobBoolPtr editClipping = _editClipping.lock();
        KnobBoolPtr editExposure = _editExposure.lock();
        file.path = fileKnob ? fileKnob->getSingleFilePath() : std::string();
        if (file.path.empty()) {
            if (fileKnob && !fileKnob->getValue().empty()) {
                *errorMessage = tr("%1 names a frame sequence; USDCamera reads a single file.").arg(QString::fromStdString(fileKnob->getValue())).toStdString();
            } else {
                *errorMessage = tr("No camera file to read.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        file.cameraPath = cameraPrim ? cameraPrim->getActiveEntry().id : std::string();
        file.frameOffset = frameOffset ? frameOffset->getValue() : 0.;
        file.editTransform = editTransform && editTransform->getValue();
        file.editLens = editLens && editLens->getValue();
        file.editShutter = editShutter && editShutter->getValue();
        file.editClipping = editClipping && editClipping->getValue();
        file.editExposure = editExposure && editExposure->getValue();
    }

    const SceneFileSource::WalkResultEnum walked = file.enabled ? _fileCamera->source.walk(file.path) : SceneFileSource::eWalkUnchanged;
    if (walked == SceneFileSource::eWalkDeferred) {
        // Nothing memoizes an empty scene under this hash: the layer memo is not reached, and
        // the digest stays an unwalked one, which the re-key replaces.
        setPersistentMessage(eMessageTypeWarning, tr("Waiting for the previous scene to close.").toStdString());
        _fileCamera->source.rekeyWhenTeardownIdle(weak_from_this(), [this]() { rekeyAfterTeardown(); });

        return eStatusOK;
    }
    if (walked == SceneFileSource::eWalkDigestMoved) {
        NodePtr node = getNode();
        if (node) {
            node->markHashDirty();
        }
    }

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadNothing;
    if (!emitSceneLayer(ScenePayload(), reads, [this, file](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, file, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    std::string warning;
    double knobOpen = 0.;
    double knobClose = 0.;
    getShutterAtTime(args.time, &knobOpen, &knobClose);
    bool shutterNotAfter = (!file.enabled || file.editShutter) && (knobClose <= knobOpen);
    if (file.enabled) {
        // The file's units as its stage reads them, USD's fallbacks where it authors none.
        PXR_NS::UsdStageRefPtr fileStage = _fileCamera->source.getLastStage();
        AppInstancePtr app = getApp();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (shutterNotAfter && fileStage && !isShutterAnimated()) {
            // Knobs still holding the file's own shutter are copied, not authored by this node.
            std::string error;
            const PXR_NS::UsdGeomCamera fileCamera = findFileCamera(fileStage, file.path, file.cameraPath, &error);
            if (fileCamera) {
                const FileTime fileTimeMap = makeFileTime(fileStage, file.frameOffset, project ? project->getProjectFrameRate() : 0.);
                const PXR_NS::UsdTimeCode fileTime = fileTimeMap(args.time);
                double fileOpen = 0.;
                double fileClose = 0.;
                fileCamera.GetShutterOpenAttr().Get(&fileOpen, fileTime);
                fileCamera.GetShutterCloseAttr().Get(&fileClose, fileTime);
                const double toFrames = shutterToFrames(fileTimeMap);
                if (nearlyEqual(knobOpen, fileOpen * toFrames) && nearlyEqual(knobClose, fileClose * toFrames)) {
                    shutterNotAfter = false;
                }
            }
        }
        if (fileStage) {
            SceneMetadata metadata;
            metadata.upAxis = (PXR_NS::UsdGeomGetStageUpAxis(fileStage) == PXR_NS::UsdGeomTokens->z) ? SceneMetadata::eUpAxisZ : SceneMetadata::eUpAxisY;
            metadata.metersPerUnit = PXR_NS::UsdGeomGetStageMetersPerUnit(fileStage);
            const std::string unitsWarning = getSceneUnitsWarning(metadata, project);
            if (!unitsWarning.empty()) {
                warning = warning.empty() ? unitsWarning : (unitsWarning + "\n" + warning);
            }
        }
    }
    if (!file.enabled || file.editShutter) {
        // The knobs Shutter Position does not author show the authored shutter only while they
        // hold no keys: an animated one keeps showing its own curve.
        const KnobChoicePtr shutterPosition = _shutterPosition.lock();
        const bool custom = shutterPosition && (shutterPosition->getValueAtTime(args.time, 0) == (int)eUSDCameraShutterPositionCustom);
        std::string unauthored;
        if (custom && SceneNodeAuthoring::isAnimated(_shutter.lock())) {
            unauthored = tr("Shutter is animated, but under Custom Shutter Open and Close are authored: Shutter's keys are "
                            "not, and it does not show the authored shutter.")
                             .toStdString();
        } else if (!custom && (SceneNodeAuthoring::isAnimated(_shutterOpen.lock()) || SceneNodeAuthoring::isAnimated(_shutterClose.lock()))) {
            unauthored = tr("Shutter Open or Close is animated, but only under Custom are they authored: Shutter and Shutter "
                            "Position place the shutter, and the animated knobs do not show it.")
                             .toStdString();
        }
        if (!unauthored.empty()) {
            warning = warning.empty() ? unauthored : (warning + "\n" + unauthored);
        }
    }
    if (shutterNotAfter) {
        const std::string shutterWarning = tr("Shutter Close is not after Shutter Open: the camera renders without motion blur.").toStdString();
        warning = warning.empty() ? shutterWarning : (warning + "\n" + shutterWarning);
    }
    if (!warning.empty()) {
        setPersistentMessage(eMessageTypeWarning, warning);

        return eStatusOK;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDCamera::renderScene

NATRON_NAMESPACE_EXIT
