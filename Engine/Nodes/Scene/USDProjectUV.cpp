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

#include "USDProjectUV.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
attributeMightVary(const PXR_NS::UsdAttribute& attribute)
{
    return attribute && attribute.ValueMightBeTimeVarying();
}

bool
cameraMightVary(const PXR_NS::UsdGeomCamera& camera)
{
    return SceneProjectionCameras::transformMightVary(camera.GetPrim())
        || attributeMightVary(camera.GetProjectionAttr())
        || attributeMightVary(camera.GetFocalLengthAttr())
        || attributeMightVary(camera.GetHorizontalApertureAttr())
        || attributeMightVary(camera.GetVerticalApertureAttr())
        || attributeMightVary(camera.GetHorizontalApertureOffsetAttr())
        || attributeMightVary(camera.GetVerticalApertureOffsetAttr())
        || attributeMightVary(camera.GetClippingRangeAttr());
}

/**
 * @brief values, a primvar of interpolation interp on a mesh of the given topology, as one value
 * per face vertex. False when its size does not fit the interpolation.
 **/
template <typename T>
bool
expandToFaceVertices(const PXR_NS::VtArray<T>& values,
                     const PXR_NS::TfToken& interp,
                     const PXR_NS::VtIntArray& counts,
                     const PXR_NS::VtIntArray& faceVertexIndices,
                     std::vector<T>* out)
{
    out->clear();
    out->reserve(faceVertexIndices.size());
    if (interp == PXR_NS::UsdGeomTokens->constant) {
        if (values.empty()) {
            return false;
        }
        out->assign(faceVertexIndices.size(), values[0]);

        return true;
    }
    if (interp == PXR_NS::UsdGeomTokens->uniform) {
        if (values.size() != counts.size()) {
            return false;
        }
        for (std::size_t f = 0; f < counts.size(); ++f) {
            for (int v = 0; v < counts[f]; ++v) {
                out->push_back(values[f]);
            }
        }

        return true;
    }
    if ((interp == PXR_NS::UsdGeomTokens->vertex) || (interp == PXR_NS::UsdGeomTokens->varying)) {
        for (int index : faceVertexIndices) {
            if ((index < 0) || ((std::size_t)index >= values.size())) {
                return false;
            }
            out->push_back(values[index]);
        }

        return true;
    }
    if (interp == PXR_NS::UsdGeomTokens->faceVarying) {
        if (values.size() != faceVertexIndices.size()) {
            return false;
        }
        out->assign(values.begin(), values.end());

        return true;
    }

    return false;
} // expandToFaceVertices

// Outside the clip volume on one side, one bit per side, for the frustum culling test.
unsigned int
getOutcode(const PXR_NS::GfVec4d& clip)
{
    const double w = clip[3];
    unsigned int code = 0;

    for (int axis = 0; axis < 3; ++axis) {
        if (clip[axis] < -w) {
            code |= 1u << (2 * axis);
        }
        if (clip[axis] > w) {
            code |= 1u << (2 * axis + 1);
        }
    }

    return code;
}

// A face's normal from its points by Newell's method, unnormalized.
PXR_NS::GfVec3d
getFaceNormal(const PXR_NS::VtVec3fArray& points,
              const PXR_NS::VtIntArray& faceVertexIndices,
              std::size_t first,
              int count)
{
    PXR_NS::GfVec3d normal(0.);

    for (int v = 0; v < count; ++v) {
        const PXR_NS::GfVec3d a(points[faceVertexIndices[first + v]]);
        const PXR_NS::GfVec3d b(points[faceVertexIndices[first + ((v + 1) % count)]]);
        normal[0] += (a[1] - b[1]) * (a[2] + b[2]);
        normal[1] += (a[2] - b[2]) * (a[0] + b[0]);
        normal[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }

    return normal;
}

std::string
joinPaths(const std::vector<std::string>& paths)
{
    std::string joined;

    for (const std::string& path : paths) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += path;
    }

    return joined;
}

const double kTwoPi = 2. * M_PI;

QString
lensMessage(const std::string& message)
{
    return EffectInstance::tr("Lens: %1").arg(QString::fromStdString(message));
}

/**
 * @brief Moves *uv, a position over the format, from the undistorted aperture to where the lens map
 * puts it. False, leaving *uv, where the map has no position, the outside of the lens.
 **/
bool
sampleUndistortMap(const SceneLensMaps::Map& map,
                   const LensModels::Frame& frame,
                   double formatWidth,
                   double formatHeight,
                   PXR_NS::GfVec2d* uv)
{
    const double frameWidth = frame.x2 - frame.x1;
    const double frameHeight = frame.y2 - frame.y1;
    if (!(frameWidth > 0.) || !(frameHeight > 0.)) {
        return false;
    }
    double u = ((*uv)[0] * formatWidth - frame.x1) / frameWidth;
    double v = ((*uv)[1] * formatHeight - frame.y1) / frameHeight;
    if (!SceneLensMapBake::sampleMap(map, &u, &v)) {
        return false;
    }
    *uv = PXR_NS::GfVec2d((frame.x1 + u * frameWidth) / formatWidth, (frame.y1 + v * frameHeight) / formatHeight);

    return true;
}

// Whether both name the same maps, over the same region.
bool
isSameMap(const SceneLensSource::Resolved& a,
          const SceneLensSource::Resolved& b)
{
    return SceneLensMaps::isSameLens(a.maps, b.maps)
        && (a.frame.x1 == b.frame.x1) && (a.frame.y1 == b.frame.y1) && (a.frame.x2 == b.frame.x2) && (a.frame.y2 == b.frame.y2);
}
} // anonymous namespace

struct USDProjectUV::Settings {
    std::string pattern;
    std::string cameraPath;
    // A SceneLens menu id.
    std::string lensId;
    ProjectionEnum projection = eProjectionPerspective;
    PlaneEnum plane = ePlaneXY;
    ProjectOnEnum projectOn = eProjectOnBoth;
    bool frustumCulling = false;
    bool invertU = false;
    bool invertV = false;
    double uScale = 1.;
    double vScale = 1.;
    std::string primvarName;
    double aspect = 1.;
    // The format in pixels, which the lens spans as Fit Mode places the camera's aperture over it.
    double formatWidth = 1.;
    double formatHeight = 1.;
    double formatPar = 1.;
    HydraRender::FitModeEnum fit = HydraRender::eFitModeFill;
    bool useFrameHold = false;
    double frameHold = 1.;
};

namespace {
// Where the camera is at one frame: what the projection of a point needs of it.
struct CameraSample {
    // World to clip space, for Perspective (which also covers orthographic cameras).
    PXR_NS::GfMatrix4d viewProjection = PXR_NS::GfMatrix4d(1.);
    // World to the camera's space, and back, for the other projections.
    PXR_NS::GfMatrix4d worldToCamera = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfMatrix4d cameraToWorld = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfVec3d position = PXR_NS::GfVec3d(0.);
    bool orthographic = false;
    PXR_NS::GfVec3d viewDirection = PXR_NS::GfVec3d(0., 0., -1.);
};

// The UVs of one mesh: one sample, the default, or one per frame of the project range.
struct MeshUVs {
    PXR_NS::SdfPath path;
    std::vector<double> frames;
    std::vector<PXR_NS::VtVec2fArray> values;
    std::vector<PXR_NS::VtIntArray> indices;
};
} // anonymous namespace

struct USDProjectUV::Result {
    std::vector<MeshUVs> meshes;
    bool animated = false;
    bool matchedAny = false;
    std::size_t unsearched = 0;
    // What resolving the pattern's collection references warned about.
    std::vector<std::string> referenceWarnings;
    std::vector<std::string> nonMeshGprims;
    std::vector<std::string> malformedMeshes;
    std::size_t pointsBehind = 0;
    // Points the lens has no distorted position for, whose UVs stay undistorted.
    std::size_t pointsUndistorted = 0;
    // What the lens warns of at any frame it is read at.
    std::vector<std::string> lensWarnings;
    // Camera Path, when the camera scene has no camera there: no mesh gets UVs.
    std::string missingCamera;
    // What the result's reads reach, given to every evaluation that takes the result.
    std::vector<std::string> loadReach;
    U64 digest = 0;
};

struct USDProjectUV::Implementation {
    std::mutex lock;
    // The last result and what it was computed from, so an evaluation that changes nothing it
    // reads does not read the stages again.
    bool resultValid = false;
    U64 resultKey = 0;
    std::shared_ptr<const Result> result;
    PrimPatternCache matches;
    SceneLensSource::Cache lenses;
};

namespace {
/**
 * @brief The projection of the point at world position p (a mesh point) to (u, v), before the
 * inversion. behind is set for a Perspective point behind the camera, whose UV is clamped.
 **/
PXR_NS::GfVec2d
projectPoint(const PXR_NS::GfVec3d& p,
             const CameraSample& camera,
             USDProjectUV::ProjectionEnum projection,
             USDProjectUV::PlaneEnum plane,
             double uScale,
             double vScale,
             bool* behind,
             unsigned int* outcode)
{
    *behind = false;
    *outcode = 0;
    if (projection == USDProjectUV::eProjectionPerspective) {
        const PXR_NS::GfVec4d clip = PXR_NS::GfVec4d(p[0], p[1], p[2], 1.) * camera.viewProjection;
        *outcode = getOutcode(clip);
        const double w = clip[3];
        *behind = !(w > 0.);
        // A point behind the camera is divided by |w|, so it stays on its own side of the view
        // and clamps to the edge it is beyond, not to the opposite one.
        const double divisor = std::max(std::abs(w), 1e-12);
        PXR_NS::GfVec2d uv((clip[0] / divisor + 1.) * 0.5, (clip[1] / divisor + 1.) * 0.5);
        if (*behind) {
            uv[0] = std::clamp(uv[0], 0., 1.);
            uv[1] = std::clamp(uv[1], 0., 1.);
        }

        return uv;
    }
    const PXR_NS::GfVec3d q = camera.worldToCamera.Transform(p);
    switch (projection) {
    case USDProjectUV::eProjectionPlanar: {
        double a = q[0], b = q[1];
        if (plane == USDProjectUV::ePlaneYZ) {
            a = q[2];
            b = q[1];
        } else if (plane == USDProjectUV::ePlaneZX) {
            a = q[0];
            b = q[2];
        }

        return PXR_NS::GfVec2d(a / uScale + 0.5, b / vScale + 0.5);
    }
    case USDProjectUV::eProjectionSpherical: {
        const double length = q.GetLength();
        if (length <= 0.) {
            return PXR_NS::GfVec2d(0.5, 0.5);
        }
        const PXR_NS::GfVec3d n = q / length;
        const double phi = std::acos(std::clamp(-n[1], -1., 1.));
        double theta = -std::atan2(-n[0], n[2]);
        if (theta <= 0.) {
            theta += kTwoPi;
        }

        return PXR_NS::GfVec2d((theta / kTwoPi - 0.5) / uScale + 0.5, (phi / M_PI - 0.5) / vScale + 0.5);
    }
    case USDProjectUV::eProjectionCylindrical: {
        double theta = -std::atan2(-q[0], q[2]);
        if (theta <= 0.) {
            theta += kTwoPi;
        }

        return PXR_NS::GfVec2d((theta / kTwoPi - 0.5) / uScale + 0.5, q[1] * 0.5 / vScale + 0.5);
    }
    default:
        break;
    }

    return PXR_NS::GfVec2d(0., 0.);
} // projectPoint

// The direction from the world point p toward what projects onto it, for Project On.
PXR_NS::GfVec3d
getProjectorDirection(const PXR_NS::GfVec3d& p,
                      const CameraSample& camera,
                      USDProjectUV::ProjectionEnum projection,
                      USDProjectUV::PlaneEnum plane)
{
    switch (projection) {
    case USDProjectUV::eProjectionPerspective:
        return camera.orthographic ? -camera.viewDirection : camera.position - p;
    case USDProjectUV::eProjectionPlanar: {
        const PXR_NS::GfVec3d axis = (plane == USDProjectUV::ePlaneYZ) ? PXR_NS::GfVec3d(1., 0., 0.) : (plane == USDProjectUV::ePlaneZX) ? PXR_NS::GfVec3d(0., 1., 0.)
                                                                                                                                         : PXR_NS::GfVec3d(0., 0., 1.);

        return camera.cameraToWorld.TransformDir(axis);
    }
    case USDProjectUV::eProjectionCylindrical: {
        const PXR_NS::GfVec3d q = camera.worldToCamera.Transform(p);

        return camera.cameraToWorld.TransformDir(PXR_NS::GfVec3d(-q[0], 0., -q[2]));
    }
    default:
        return camera.position - p;
    }
}

/**
 * @brief The local normal of every face vertex of mesh at time: its authored normals
 * (primvars:normals before normals), else each face's geometric normal.
 **/
std::vector<PXR_NS::GfVec3f>
getFaceVertexNormals(const PXR_NS::UsdGeomMesh& mesh,
                     PXR_NS::UsdTimeCode time,
                     const PXR_NS::VtVec3fArray& points,
                     const PXR_NS::VtIntArray& counts,
                     const PXR_NS::VtIntArray& faceVertexIndices)
{
    std::vector<PXR_NS::GfVec3f> normals;
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(PXR_NS::TfToken("normals"));
    PXR_NS::VtVec3fArray authored;
    if (primvar && primvar.HasValue() && primvar.ComputeFlattened(&authored, time)
        && expandToFaceVertices(authored, primvar.GetInterpolation(), counts, faceVertexIndices, &normals)) {
        return normals;
    }
    const PXR_NS::UsdAttribute normalsAttr = mesh.GetNormalsAttr();
    if (normalsAttr && normalsAttr.HasValue() && normalsAttr.Get(&authored, time)
        && expandToFaceVertices(authored, mesh.GetNormalsInterpolation(), counts, faceVertexIndices, &normals)) {
        return normals;
    }
    PXR_NS::TfToken orientation;
    const bool leftHanded = mesh.GetOrientationAttr().Get(&orientation, time) && (orientation == PXR_NS::UsdGeomTokens->leftHanded);
    normals.clear();
    normals.reserve(faceVertexIndices.size());
    std::size_t first = 0;
    for (int count : counts) {
        PXR_NS::GfVec3d normal = getFaceNormal(points, faceVertexIndices, first, count);
        if (leftHanded) {
            normal = -normal;
        }
        for (int v = 0; v < count; ++v) {
            normals.push_back(PXR_NS::GfVec3f(normal));
        }
        first += (std::size_t)count;
    }

    return normals;
} // getFaceVertexNormals

/**
 * @brief The UVs the primvar named name already has on every face vertex of mesh at time, kept
 * where the projection does not reach. (0, 0) everywhere when it has none to keep.
 **/
std::vector<PXR_NS::GfVec2f>
getOriginalUVs(const PXR_NS::UsdGeomMesh& mesh,
               const PXR_NS::TfToken& name,
               PXR_NS::UsdTimeCode time,
               const PXR_NS::VtIntArray& counts,
               const PXR_NS::VtIntArray& faceVertexIndices)
{
    std::vector<PXR_NS::GfVec2f> uvs;
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(name);
    PXR_NS::VtVec2fArray values;
    if (primvar && primvar.HasValue() && (primvar.GetElementSize() == 1) && primvar.ComputeFlattened(&values, time)
        && expandToFaceVertices(values, primvar.GetInterpolation(), counts, faceVertexIndices, &uvs)) {
        return uvs;
    }
    uvs.assign(faceVertexIndices.size(), PXR_NS::GfVec2f(0.f));

    return uvs;
}
} // anonymous namespace

USDProjectUV::USDProjectUV(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation())
    , _cameraMenuRefreshPending(false)
{
    _cameraMenuRefresh.setRerun([this]() { return refreshCameraMenu(); });
}

USDProjectUV::~USDProjectUV()
{
}

void
USDProjectUV::quitBackgroundWork(bool blocking)
{
    _cameraMenuRefresh.quit(blocking);
}

const NodeSpec*
USDProjectUV::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDProjectUV::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _camera.create(this, page, kUSDProjectUVParamCamera, kUSDProjectUVParamCameraPath,
                   tr("The cameras of the Camera input's scene, or of the Scene input's when the Camera input is not "
                      "connected: picking one sets Camera Path to it."),
                   tr("The path of the camera to project through, on the Camera input's scene, or the Scene input's "
                      "when the Camera input is not connected. Empty, the first camera is used. A path the scene does "
                      "not have yet is kept, with a warning, and the scene passes through unchanged until a camera at "
                      "that path reaches the node."));

    KnobChoicePtr lens = createKnob<KnobChoice>(tr("Lens"));
    lens->setName(kUSDProjectUVParamLens);
    lens->setHintToolTip(tr("For Perspective: the camera's lens. Each point's UV is where the lens puts it on the distorted "
                            "plate, its aperture conformed to the Format by Fit Mode and read at Frame Hold under Use Frame "
                            "Hold. Only the points are distorted: the UVs are interpolated straight between them, so a "
                            "mesh needs enough vertices to follow the lens's curvature. Default is the camera's first lens; "
                            "None and a camera with no lens distort nothing."));
    lens->setMatchesExactID(true);
    lens->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(SceneLensSource::defaultLensId(), "Default", ""));
        options.push_back(ChoiceOption(SceneLensSource::noneLensId(), "None", ""));
        lens->populateChoices(options);
    }
    lens->setDefaultValue(0);
    page->addKnob(lens);
    _lens = lens;

    _primPattern.create(this, page, kUSDProjectUVParamPrimPattern, tr("Prim Pattern"),
                        tr("The meshes to project onto. Matched prims that are not geometry are skipped; matched "
                           "geometry that is not a mesh is named in a warning."));

    KnobChoicePtr projection = createKnob<KnobChoice>(tr("Projection"));
    projection->setName(kUSDProjectUVParamProjection);
    projection->setHintToolTip(tr("How points map to UVs. Pick the shape closest to the surface's."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("off", tr("Off").toStdString(),
                                       tr("The scene passes through unchanged.").toStdString()));
        options.push_back(ChoiceOption("perspective", tr("Perspective").toStdString(),
                                       tr("Where the point lands in the camera's aperture, conformed to the Format by Fit Mode: "
                                          "(0, 0) at the bottom left, (1, 1) at the top right.")
                                           .toStdString()));
        options.push_back(ChoiceOption("planar", tr("Planar").toStdString(),
                                       tr("The point's position on a plane of the camera's space, one scene unit across "
                                          "per U Scale and V Scale, centred on the camera.")
                                           .toStdString()));
        options.push_back(ChoiceOption("spherical", tr("Spherical").toStdString(),
                                       tr("The point's longitude and latitude about the camera: U turns once around the "
                                          "camera's Y axis, with 0.5 straight ahead, and V runs from bottom to top.")
                                           .toStdString()));
        options.push_back(ChoiceOption("cylindrical", tr("Cylindrical").toStdString(),
                                       tr("The point's longitude about the camera's Y axis, as Spherical, and its height "
                                          "along it: V runs from 0 to 1 over two scene units.")
                                           .toStdString()));
        projection->populateChoices(options);
    }
    projection->setDefaultValue((int)eProjectionPerspective);
    projection->setAnimationEnabled(false);
    page->addKnob(projection);
    _projection = projection;

    KnobChoicePtr plane = createKnob<KnobChoice>(tr("Plane"));
    plane->setName(kUSDProjectUVParamPlane);
    plane->setHintToolTip(tr("For Planar: the plane of the camera's space the points are projected onto, U along its first "
                             "axis and V along its second."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("xy", tr("XY").toStdString(), ""));
        options.push_back(ChoiceOption("yz", tr("YZ").toStdString(), ""));
        options.push_back(ChoiceOption("zx", tr("ZX").toStdString(), ""));
        plane->populateChoices(options);
    }
    plane->setDefaultValue((int)ePlaneXY);
    plane->setAnimationEnabled(false);
    page->addKnob(plane);
    _plane = plane;

    KnobChoicePtr projectOn = createKnob<KnobChoice>(tr("Project On"));
    projectOn->setName(kUSDProjectUVParamProjectOn);
    projectOn->setHintToolTip(tr("Which faces the projection falls on, by whether their normal faces the camera. A face vertex "
                                 "the projection does not fall on keeps the UV the mesh already has in the primvar, or "
                                 "(0, 0) if it has none."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("both", tr("Both").toStdString(), tr("Every face.").toStdString()));
        options.push_back(ChoiceOption("front", tr("Front").toStdString(), tr("Faces facing the camera.").toStdString()));
        options.push_back(ChoiceOption("back", tr("Back").toStdString(), tr("Faces facing away from the camera.").toStdString()));
        projectOn->populateChoices(options);
    }
    projectOn->setDefaultValue((int)eProjectOnBoth);
    projectOn->setAnimationEnabled(false);
    page->addKnob(projectOn);
    _projectOn = projectOn;

    KnobBoolPtr frustumCulling = createKnob<KnobBool>(tr("Frustum Culling"));
    frustumCulling->setName(kUSDProjectUVParamFrustumCulling);
    frustumCulling->setHintToolTip(tr("For Perspective: faces wholly outside the camera's view, its near and far clipping planes "
                                      "included, keep the UVs the mesh already has, as Project On does."));
    frustumCulling->setDefaultValue(false);
    frustumCulling->setAnimationEnabled(false);
    page->addKnob(frustumCulling);
    _frustumCulling = frustumCulling;

    KnobBoolPtr invertU = createKnob<KnobBool>(tr("Invert U"));
    invertU->setName(kUSDProjectUVParamInvertU);
    invertU->setHintToolTip(tr("Flips U: 1 - U."));
    invertU->setDefaultValue(false);
    invertU->setAnimationEnabled(false);
    page->addKnob(invertU);
    _invertU = invertU;

    KnobBoolPtr invertV = createKnob<KnobBool>(tr("Invert V"));
    invertV->setName(kUSDProjectUVParamInvertV);
    invertV->setHintToolTip(tr("Flips V: 1 - V."));
    invertV->setDefaultValue(false);
    invertV->setAnimationEnabled(false);
    page->addKnob(invertV);
    _invertV = invertV;

    KnobDoublePtr uScale = createKnob<KnobDouble>(tr("U Scale"));
    uScale->setName(kUSDProjectUVParamUScale);
    uScale->setHintToolTip(tr("For Planar, Spherical and Cylindrical: stretches the texture along U about its centre; 2 makes "
                              "it twice as wide."));
    uScale->setDefaultValue(1.);
    uScale->setMinimum(1e-6);
    uScale->setDisplayMinimum(0.);
    uScale->setDisplayMaximum(2.);
    uScale->setAnimationEnabled(false);
    page->addKnob(uScale);
    _uScale = uScale;

    KnobDoublePtr vScale = createKnob<KnobDouble>(tr("V Scale"));
    vScale->setName(kUSDProjectUVParamVScale);
    vScale->setHintToolTip(tr("For Planar, Spherical and Cylindrical: stretches the texture along V about its centre; 2 makes "
                              "it twice as tall."));
    vScale->setDefaultValue(1.);
    vScale->setMinimum(1e-6);
    vScale->setDisplayMinimum(0.);
    vScale->setDisplayMaximum(2.);
    vScale->setAnimationEnabled(false);
    page->addKnob(vScale);
    _vScale = vScale;

    KnobStringPtr primvarName = createKnob<KnobString>(tr("Primvar Name"));
    primvarName->setName(kUSDProjectUVParamPrimvarName);
    primvarName->setHintToolTip(tr("The texture coordinate primvar to write, without its primvars: prefix. st is the one "
                                   "UsdPreviewSurface textures read by default."));
    primvarName->setDefaultValue("st");
    primvarName->setAnimationEnabled(false);
    page->addKnob(primvarName);
    _primvarName = primvarName;

    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    formatKnobs.choice->setHintToolTip(tr("For Perspective: the format of the image the UVs will texture, which the camera's "
                                          "aperture is conformed to by Fit Mode."));
    _format = formatKnobs.choice;
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;

    KnobChoicePtr fitMode = createKnob<KnobChoice>(tr("Fit Mode"));
    fitMode->setName(kUSDProjectUVParamFitMode);
    fitMode->setHintToolTip(tr("For Perspective: how the camera's aperture is conformed to the Format when their shapes "
                               "differ, as in USDRender."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("fill", tr("Fill").toStdString(),
                                       tr("The aperture fills the format: the side that does not fit is cropped.").toStdString()));
        options.push_back(ChoiceOption("horizontal", tr("Horizontal").toStdString(),
                                       tr("The aperture's width fills the format's; its height is cropped or extended.").toStdString()));
        options.push_back(ChoiceOption("vertical", tr("Vertical").toStdString(),
                                       tr("The aperture's height fills the format's; its width is cropped or extended.").toStdString()));
        fitMode->populateChoices(options);
    }
    fitMode->setDefaultValue((int)HydraRender::eFitModeFill);
    fitMode->setAnimationEnabled(false);
    page->addKnob(fitMode);
    _fitMode = fitMode;

    KnobBoolPtr useFrameHold = createKnob<KnobBool>(tr("Use Frame Hold"));
    useFrameHold->setName(kUSDProjectUVParamUseFrameHold);
    useFrameHold->setHintToolTip(tr("Projects through the camera as it is at Frame Hold on every frame, so a moving camera "
                                    "leaves the projection where it was then. Meshes still move."));
    useFrameHold->setDefaultValue(false);
    useFrameHold->setAnimationEnabled(false);
    page->addKnob(useFrameHold);
    _useFrameHold = useFrameHold;

    KnobDoublePtr frameHold = createKnob<KnobDouble>(tr("Frame Hold"));
    frameHold->setName(kUSDProjectUVParamFrameHold);
    frameHold->setHintToolTip(tr("The frame the camera is held at when Use Frame Hold is on."));
    frameHold->setDefaultValue(1.);
    frameHold->setAnimationEnabled(false);
    page->addKnob(frameHold);
    _frameHold = frameHold;

    refreshProjectionKnobs();
} // USDProjectUV::initializeKnobs

void
USDProjectUV::refreshProjectionKnobs()
{
    KnobChoicePtr projectionKnob = _projection.lock();
    KnobBoolPtr useFrameHold = _useFrameHold.lock();
    if (!projectionKnob || !useFrameHold) {
        return;
    }
    const int projection = projectionKnob->getValue();
    const bool perspective = projection == (int)eProjectionPerspective;
    const bool mapped = projection > (int)eProjectionPerspective;
    auto enable = [](const KnobIPtr& knob, bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    enable(_plane.lock(), projection == (int)eProjectionPlanar);
    enable(_uScale.lock(), mapped);
    enable(_vScale.lock(), mapped);
    enable(_frustumCulling.lock(), perspective);
    enable(_format.lock(), perspective);
    enable(_fitMode.lock(), perspective);
    enable(_lens.lock(), perspective);
    enable(_frameHold.lock(), useFrameHold->getValue());
}

void
USDProjectUV::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshProjectionKnobs();
    scheduleCameraMenuRefresh();
}

void
USDProjectUV::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleCameraMenuRefresh();
}

void
USDProjectUV::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleCameraMenuRefresh();
}

bool
USDProjectUV::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    bool menuStale = false;
    if (_camera.knobChanged(k, reason, &menuStale)) {
        if (menuStale) {
            scheduleCameraMenuRefresh();
        }

        return true;
    }
    KnobChoicePtr projection = _projection.lock();
    KnobBoolPtr useFrameHold = _useFrameHold.lock();
    if ((projection && (k == projection.get())) || (useFrameHold && (k == useFrameHold.get()))) {
        refreshProjectionKnobs();

        return true;
    }

    return false;
}

void
USDProjectUV::scheduleCameraMenuRefresh()
{
    if (_cameraMenuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _cameraMenuRefreshPending = false;
        refreshCameraMenu(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDProjectUV::refreshCameraMenu()
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = _cameraMenuRefresh.getContext(this, &noViewer);
    int inputNb = 1;
    EffectInstancePtr input = getInput(inputNb);
    if (!input) {
        inputNb = 0;
        input = getInput(inputNb);
    }
    const double time = getCurrentTime();
    SceneEvaluationContext context = viewerContext;
    if (input) {
        context = SceneNodeAuthoring::getCameraMenuContext(viewerContext, _camera.getPath());
        if (!context.hasSameLoadSet(viewerContext)) {
            context.id = _cameraMenuRefresh.getMappedContextId();
        }
        context.reach = std::make_shared<SceneLoadReach>();
    }
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context, cameraPath = _camera.getPath()](const SceneMenuJob& job,
                                                                                                                             SceneMenuJob::Result* result) {
        // The cameras, then the ids and labels of the Lens menu.
        result->lists.resize(3);
        // The menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
            return;
        }
        for (const PXR_NS::SdfPath& path : HydraRender::cameraPaths(lease.getStage())) {
            result->lists[0].push_back(path.GetString());
        }
        result->unsearched = SceneNodeAuthoring::countMenuUnsearched(lease.getStage(), context);
        std::string camera = cameraPath;
        if (camera.empty() && !result->lists[0].empty()) {
            camera = result->lists[0].front();
        }
        const bool validPath = PXR_NS::SdfPath::IsValidPathString(camera) && PXR_NS::SdfPath(camera).IsAbsoluteRootOrPrimPath();
        for (const SceneLens::MenuEntry& entry : SceneLens::menuEntries(lease.getStage(), validPath ? PXR_NS::SdfPath(camera) : PXR_NS::SdfPath())) {
            result->lists[1].push_back(entry.id);
            result->lists[2].push_back(entry.label);
        }
    };

    return _cameraMenuRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyCameraMenu(job); });
}

bool
USDProjectUV::applyCameraMenu(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_cameraMenuRefresh.take(job)) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    const std::vector<std::string> none;
    _camera.refreshMenu(result.lists.empty() ? none : result.lists[0], false, result.unsearched, job->hasNoViewer());
    SceneLensSource::applyLensMenu(_lens.lock(), (result.lists.size() > 1) ? result.lists[1] : none, (result.lists.size() > 2) ? result.lists[2] : none,
                                   tr("The camera has no lens of this name: nothing is distorted until it has one.").toStdString());

    return true;
}

void
USDProjectUV::getFormat(double* width,
                        double* height,
                        double* par) const
{
    KnobIntPtr size = _formatSize.lock();
    KnobDoublePtr parKnob = _formatPar.lock();

    if (size && parKnob) {
        const int w = size->getValue(0);
        const int h = size->getValue(1);
        const double pixelAspect = parKnob->getValue();
        if ((w > 0) && (h > 0) && (pixelAspect > 0.)) {
            *width = w;
            *height = h;
            *par = pixelAspect;

            return;
        }
    }
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const bool valid = (format.width() > 0) && (format.height() > 0) && (format.getPixelAspectRatio() > 0.);
    *width = valid ? format.width() : 1.;
    *height = valid ? format.height() : 1.;
    *par = valid ? format.getPixelAspectRatio() : 1.;
}

SceneEvaluationContext
USDProjectUV::getSceneInputContext(int inputNb,
                                   const SceneEvaluationContext& ctx,
                                   double /*time*/,
                                   ViewIdx /*view*/) const
{
    return (inputNb == 1) ? SceneNodeAuthoring::getCameraInputContext(ctx, _camera.getPath()) : ctx;
}

void
USDProjectUV::mapSceneInputReach(int inputNb,
                                 double /*time*/,
                                 ViewIdx /*view*/,
                                 const std::vector<std::string>& in,
                                 std::vector<std::string>* out) const
{
    // A camera input read on its own context loads the same whatever the output loads.
    if (inputNb == 1) {
        out->clear();
    } else {
        *out = in;
    }
}

StatusEnum
USDProjectUV::renderScene(const SceneRenderActionArgs& args,
                          ScenePayload* outputScene,
                          std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const bool cameraInput = bool(getInput(1));
    const ScenePayload cameraScene = cameraInput ? args.getInputScene(1) : upstream;

    // Taken before any knob is read: a result computed from values an edit overtook must not be
    // memoized under the edit's key.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    KnobChoicePtr projectionKnob = _projection.lock();
    KnobChoicePtr planeKnob = _plane.lock();
    KnobChoicePtr projectOnKnob = _projectOn.lock();
    KnobBoolPtr frustumCullingKnob = _frustumCulling.lock();
    KnobBoolPtr invertUKnob = _invertU.lock();
    KnobBoolPtr invertVKnob = _invertV.lock();
    KnobDoublePtr uScaleKnob = _uScale.lock();
    KnobDoublePtr vScaleKnob = _vScale.lock();
    KnobStringPtr primvarKnob = _primvarName.lock();
    KnobChoicePtr fitKnob = _fitMode.lock();
    KnobBoolPtr useFrameHoldKnob = _useFrameHold.lock();
    KnobDoublePtr frameHoldKnob = _frameHold.lock();
    KnobChoicePtr lensKnob = _lens.lock();
    if (!projectionKnob || !planeKnob || !projectOnKnob || !frustumCullingKnob || !invertUKnob || !invertVKnob
        || !uScaleKnob || !vScaleKnob || !primvarKnob || !fitKnob || !useFrameHoldKnob || !frameHoldKnob || !lensKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    Settings settings;
    settings.pattern = _primPattern.getExpression();
    settings.cameraPath = _camera.getPath();
    settings.lensId = lensKnob->getActiveEntry().id;
    if (settings.lensId.empty()) {
        settings.lensId = SceneLensSource::defaultLensId();
    }
    settings.projection = (ProjectionEnum)std::clamp(projectionKnob->getValue(), (int)eProjectionOff, (int)eProjectionCylindrical);
    settings.plane = (PlaneEnum)std::clamp(planeKnob->getValue(), (int)ePlaneXY, (int)ePlaneZX);
    settings.projectOn = (ProjectOnEnum)std::clamp(projectOnKnob->getValue(), (int)eProjectOnBoth, (int)eProjectOnBack);
    settings.frustumCulling = frustumCullingKnob->getValue();
    settings.invertU = invertUKnob->getValue();
    settings.invertV = invertVKnob->getValue();
    settings.uScale = std::max(uScaleKnob->getValue(), 1e-6);
    settings.vScale = std::max(vScaleKnob->getValue(), 1e-6);
    settings.primvarName = primvarKnob->getValue();
    getFormat(&settings.formatWidth, &settings.formatHeight, &settings.formatPar);
    settings.aspect = settings.formatWidth * settings.formatPar / settings.formatHeight;
    const int fitValue = fitKnob->getValue();
    settings.fit = (fitValue == (int)HydraRender::eFitModeHorizontal) ? HydraRender::eFitModeHorizontal : (fitValue == (int)HydraRender::eFitModeVertical) ? HydraRender::eFitModeVertical
                                                                                                                                                           : HydraRender::eFitModeFill;
    settings.useFrameHold = useFrameHoldKnob->getValue();
    settings.frameHold = frameHoldKnob->getValue();

    if (!PrimSelector::validate(settings.pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if ((settings.projection == eProjectionOff) || upstream.isEmpty() || PrimSelector::isBlank(settings.pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (!settings.cameraPath.empty() && !(PXR_NS::SdfPath::IsValidPathString(settings.cameraPath) && PXR_NS::SdfPath(settings.cameraPath).IsAbsolutePath() && PXR_NS::SdfPath(settings.cameraPath).IsPrimPath())) {
        *errorMessage = tr("Camera Path \"%1\" is not an absolute prim path such as /World/Camera.").arg(QString::fromStdString(settings.cameraPath)).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(settings.primvarName)) {
        *errorMessage = tr("\"%1\" is not a valid primvar name.").arg(QString::fromStdString(settings.primvarName)).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    const bool lensWanted = (settings.projection == eProjectionPerspective) && (settings.lensId != SceneLensSource::noneLensId()) && !cameraScene.isEmpty();

    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(layerKey.framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendBool(cameraInput);
    keyHasher.appendU64(cameraScene.getContentHash());
    keyHasher.appendString(settings.cameraPath);
    keyHasher.appendDouble(settings.aspect);
    // The lens is read from the camera scene, whose hash covers its animation.
    keyHasher.appendString(settings.lensId);
    keyHasher.appendBool(lensWanted);
    if (lensWanted) {
        keyHasher.appendDouble(settings.formatWidth);
        keyHasher.appendDouble(settings.formatHeight);
        keyHasher.appendDouble(settings.formatPar);
        keyHasher.appendI64((std::int64_t)settings.fit);
    }
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    const U64 resultKey = keyHasher.finalize();

    std::shared_ptr<const Result> result;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        if (_imp->resultValid && (_imp->resultKey == resultKey)) {
            result = _imp->result;
        }
    }

    if (!result) {
        std::shared_ptr<Result> computed = std::make_shared<Result>();
        const SceneEvaluationContext context(args.context.id, args.context.loadSet, std::make_shared<SceneLoadReach>());
        const double fps = layerKey.framesPerSecond;
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);

        // The camera at every frame, or once when it holds still. Read first, and given back
        // before the scene is borrowed.
        std::vector<CameraSample> cameraSamples(1);
        bool cameraVaries = false;
        {
            SceneQueryPool::Lease lease;
            PXR_NS::UsdStageRefPtr stage;
            if (!cameraScene.isEmpty()) {
                // A named camera needs only the payloads on its path; looking for the first camera
                // searches the whole scene as the evaluation loads it, so any load can change it.
                const std::vector<std::string> cameraReach(1, settings.cameraPath.empty() ? std::string("/") : settings.cameraPath);
                // A Camera input on its own context (getSceneInputContext()) loads the same
                // whatever the output loads, so no load of the output reaches the camera.
                const bool cameraApart = cameraInput && !SceneNodeAuthoring::getCameraInputContext(SceneEvaluationContext(), settings.cameraPath).includesEverything();
                if (!cameraApart) {
                    context.reach->add(cameraReach);
                    if (args.context.reach) {
                        args.context.reach->add(cameraReach);
                    }
                }
                const SceneLoadSetPtr cameraLoadSet = cameraApart ? SceneLoadSet::withPaths(args.getInputContext(1).loadSet, cameraReach)
                                                                  : (settings.cameraPath.empty() ? context.loadSet : SceneLoadSet::withPaths(context.loadSet, cameraReach));
                lease = SceneQueryPool::instance().borrow(cameraScene, cameraLoadSet, errorMessage, [this]() { return aborted(); });
                stage = lease.getStage();
                if (!stage) {
                    if (lease.wasAborted()) {
                        return eStatusFailed;
                    }
                    if (errorMessage->empty()) {
                        *errorMessage = tr("USD could not compose the camera scene.").toStdString();
                    }
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
            }
            std::string cameraPath = settings.cameraPath;
            if (cameraPath.empty() && stage) {
                const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
                if (!cameras.empty()) {
                    cameraPath = cameras.front().GetString();
                }
            }
            if (cameraPath.empty()) {
                // Without a camera the other projections map in world space.
                if (settings.projection == eProjectionPerspective) {
                    *errorMessage = (cameraInput ? tr("The Camera input has no camera to project through.")
                                                 : tr("The scene has no camera to project through: connect one to the Camera input."))
                                        .toStdString();
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
            } else if (!stage || !PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(PXR_NS::SdfPath(cameraPath)))) {
                computed->missingCamera = cameraPath;
            } else {
                const PXR_NS::SdfPath path(cameraPath);
                const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(path));
                cameraVaries = !settings.useFrameHold && cameraMightVary(camera);
                std::vector<double> cameraFrames;
                if (settings.useFrameHold) {
                    cameraFrames.push_back(settings.frameHold);
                } else if (cameraVaries) {
                    cameraFrames = frames;
                } else {
                    cameraFrames.push_back(frames.front());
                }
                cameraSamples.clear();
                for (double frame : cameraFrames) {
                    const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(cameraScene, frame, fps));
                    PXR_NS::GfFrustum frustum;
                    if (!HydraRender::cameraFrustum(stage, path, time, settings.aspect, settings.fit, &frustum, errorMessage)) {
                        setPersistentMessage(eMessageTypeError, *errorMessage);

                        return eStatusFailed;
                    }
                    CameraSample sample;
                    sample.worldToCamera = frustum.ComputeViewMatrix();
                    sample.cameraToWorld = sample.worldToCamera.GetInverse();
                    sample.viewProjection = sample.worldToCamera * frustum.ComputeProjectionMatrix();
                    sample.position = frustum.GetPosition();
                    sample.orthographic = frustum.GetProjectionType() == PXR_NS::GfFrustum::Orthographic;
                    sample.viewDirection = frustum.ComputeViewDirection();
                    cameraSamples.push_back(sample);
                }
            }
        }

        // The lens at the frames the camera is read at, Frame Hold when held. A lens's model and
        // whether the camera has one never animate, so a lens that passes through is read once.
        std::vector<SceneLensSource::Resolved> lensSamples;
        // What a live lens map is rendered under.
        std::optional<SceneEvaluationContext> lensContext;
        if (lensWanted && computed->missingCamera.empty()) {
            const bool cameraApart = cameraInput && !SceneNodeAuthoring::getCameraInputContext(SceneEvaluationContext(), settings.cameraPath).includesEverything();
            lensContext.emplace(args.context.id, cameraApart ? args.getInputContext(1).loadSet : args.context.loadSet, std::shared_ptr<SceneLoadReach>());
            const SceneEvaluationContext::Scope scope(*lensContext);
            const LensModels::Frame format = { 0., 0., settings.formatWidth, settings.formatHeight, settings.formatPar };
            const std::vector<double> lensFrames = settings.useFrameHold ? std::vector<double>(1, settings.frameHold) : frames;
            const LiveTextureSourceList liveTextures = SceneOps::getLiveTextures(cameraScene);
            bool lensVaries = false;
            for (double frame : lensFrames) {
                SceneLensSource::Resolved resolved = SceneLensSource::resolveScene(cameraScene, frame, fps, settings.cameraPath, settings.lensId, format, (int)settings.fit, &_imp->lenses, [this]() { return aborted(); });
                if (resolved.aborted) {
                    return eStatusFailed;
                }
                if (resolved.status == SceneLensSource::Resolved::eStatusError) {
                    *errorMessage = lensMessage(resolved.message).toStdString();
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                const bool named = settings.lensId != SceneLensSource::defaultLensId();
                // Most cameras have no lens: only a lens the user named is worth a warning.
                const bool modelled = resolved.status == SceneLensSource::Resolved::eStatusModel;
                const bool mapped = resolved.status == SceneLensSource::Resolved::eStatusMaps;
                if (!resolved.message.empty() && (modelled || mapped || named)
                    && (std::find(computed->lensWarnings.begin(), computed->lensWarnings.end(), resolved.message) == computed->lensWarnings.end())) {
                    computed->lensWarnings.push_back(resolved.message);
                }
                if (!lensSamples.empty() && (resolved.status != lensSamples.front().status)) {
                    const bool mapEnds = (lensSamples.front().status == SceneLensSource::Resolved::eStatusMaps) && !modelled && !mapped;
                    *errorMessage = lensMessage((mapEnds ? tr("The lens has no map at frame %1.") : tr("The lens changes between a model, maps and none at frame %1.")).arg(frame).toStdString()).toStdString();
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                if (!lensSamples.empty()) {
                    lensVaries = lensVaries || (resolved.type != lensSamples.front().type) || (resolved.params != lensSamples.front().params)
                        || (mapped && !isSameMap(resolved, lensSamples.front()));
                }
                if (mapped) {
                    resolved.maps.frame = frame;
                    resolved.maps.liveTextures = liveTextures;
                }
                lensSamples.push_back(std::move(resolved));
                if (!modelled && !mapped) {
                    break;
                }
            }
            if (!lensVaries) {
                lensSamples.resize(1);
            }
            cameraVaries = cameraVaries || lensVaries;
        }

        SceneQueryPool::Lease lease;
        SceneNodeAuthoring::PatternMatches matches;
        if (computed->missingCamera.empty() && !SceneNodeAuthoring::matchPattern(&_imp->matches, upstream, settings.pattern, context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &matches, errorMessage)) {
            if (args.context.reach) {
                args.context.reach->add(context.reach->getPrefixes());
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const std::vector<PXR_NS::SdfPath>& found = matches.paths;
        if (!found.empty() && !lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, context.loadSet, errorMessage, [this]() { return aborted(); });
        }
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!found.empty() && !stage) {
            if (lease.wasAborted()) {
                return eStatusFailed;
            }
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        computed->matchedAny = !found.empty() || !computed->missingCamera.empty();
        computed->unsearched = matches.unsearched;
        computed->referenceWarnings = matches.warnings;
        computed->loadReach = context.reach->getPrefixes();
        const PXR_NS::TfToken primvarName(settings.primvarName);
        const bool filterFaces = (settings.projectOn != eProjectOnBoth) || (settings.frustumCulling && (settings.projection == eProjectionPerspective));

        struct ProjectedMesh {
            PXR_NS::UsdPrim prim;
            PXR_NS::UsdGeomMesh mesh;
            MeshUVs uvs;
            bool animated = false;
            std::vector<bool> behind;
            bool malformed = false;
        };
        std::vector<ProjectedMesh> projected;
        for (const PXR_NS::SdfPath& path : found) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            // A path under a payload this evaluation leaves unloaded matches without a prim to read.
            if (!prim) {
                continue;
            }
            const PXR_NS::UsdGeomMesh mesh(prim);
            if (!mesh) {
                if (prim.IsA<PXR_NS::UsdGeomGprim>()) {
                    computed->nonMeshGprims.push_back(path.GetString());
                }
                continue;
            }
            bool meshVaries = SceneProjectionCameras::transformMightVary(prim)
                || attributeMightVary(mesh.GetPointsAttr())
                || attributeMightVary(mesh.GetFaceVertexCountsAttr())
                || attributeMightVary(mesh.GetFaceVertexIndicesAttr());
            if (!meshVaries && (settings.projectOn != eProjectOnBoth)) {
                const PXR_NS::UsdGeomPrimvar normals = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("normals"));
                meshVaries = attributeMightVary(mesh.GetNormalsAttr()) || (normals && (attributeMightVary(normals.GetAttr()) || attributeMightVary(normals.GetIndicesAttr())));
            }
            if (!meshVaries && filterFaces) {
                const PXR_NS::UsdGeomPrimvar original = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(primvarName);
                meshVaries = original && (attributeMightVary(original.GetAttr()) || attributeMightVary(original.GetIndicesAttr()));
            }

            ProjectedMesh work;
            work.prim = prim;
            work.mesh = mesh;
            work.uvs.path = path;
            work.animated = meshVaries || cameraVaries;
            projected.push_back(std::move(work));
        }

        // A lens map can take as long to load as a live map takes to render, so the stage goes back
        // to the pool first: the points the map moves wait in UVs not yet inverted.
        struct MapPending {
            std::size_t mesh = 0;
            std::size_t sample = 0;
            const SceneLensSource::Resolved* lens = nullptr;
            std::vector<PXR_NS::GfVec2d> uvs;
            std::vector<bool> behind;
        };
        std::vector<MapPending> mapPending;
        for (std::size_t f = 0; f < frames.size(); ++f) {
            const double frame = frames[f];
            if (std::none_of(projected.begin(), projected.end(), [f](const ProjectedMesh& work) { return !work.malformed && (work.animated || (f == 0)); })) {
                break;
            }
            if (aborted()) {
                return eStatusFailed;
            }
            const SceneLensSource::Resolved* lens = lensSamples.empty() ? nullptr : &lensSamples[std::min(f, lensSamples.size() - 1)];
            const bool lensMapped = lens && (lens->status == SceneLensSource::Resolved::eStatusMaps);
            for (std::size_t m = 0; m < projected.size(); ++m) {
                ProjectedMesh& work = projected[m];
                if (work.malformed || (!work.animated && (f > 0))) {
                    continue;
                }
                const PXR_NS::UsdPrim& prim = work.prim;
                const PXR_NS::UsdGeomMesh& mesh = work.mesh;
                MeshUVs& uvs = work.uvs;
                const bool animated = work.animated;
                std::vector<bool>& behind = work.behind;
                bool& malformed = work.malformed;
                const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(upstream, frame, fps));
                const CameraSample& camera = cameraSamples[(cameraSamples.size() == 1) ? 0 : std::min(f, cameraSamples.size() - 1)];
                const bool lensActive = lens && (lens->status == SceneLensSource::Resolved::eStatusModel);
                PXR_NS::VtVec3fArray points;
                PXR_NS::VtIntArray counts;
                PXR_NS::VtIntArray faceVertexIndices;
                mesh.GetPointsAttr().Get(&points, time);
                mesh.GetFaceVertexCountsAttr().Get(&counts, time);
                mesh.GetFaceVertexIndicesAttr().Get(&faceVertexIndices, time);
                std::size_t total = 0;
                for (int count : counts) {
                    malformed = malformed || (count < 3);
                    total += (std::size_t)std::max(count, 0);
                }
                malformed = malformed || (total != faceVertexIndices.size());
                for (int index : faceVertexIndices) {
                    malformed = malformed || (index < 0) || ((std::size_t)index >= points.size());
                }
                if (malformed) {
                    continue;
                }

                const PXR_NS::GfMatrix4d toWorld = PXR_NS::UsdGeomImageable(prim).ComputeLocalToWorldTransform(time);
                std::vector<PXR_NS::GfVec3d> world(points.size());
                PXR_NS::VtVec2fArray values(points.size());
                std::vector<bool> pointBehind(points.size(), false);
                std::vector<PXR_NS::GfVec2d> lensUVs(lensMapped ? points.size() : 0);
                std::vector<unsigned int> outcodes(points.size(), 0);
                for (std::size_t i = 0; i < points.size(); ++i) {
                    world[i] = toWorld.Transform(PXR_NS::GfVec3d(points[i]));
                    bool isBehind = false;
                    unsigned int outcode = 0;
                    PXR_NS::GfVec2d uv = projectPoint(world[i], camera, settings.projection, settings.plane, settings.uScale, settings.vScale, &isBehind, &outcode);
                    if (lensActive && !isBehind) {
                        // The projection lands on the undistorted aperture; the plate is distorted.
                        LensModels::Sample distorted;
                        if (lens->model.map(LensModels::eDirectionDistort, uv[0] * settings.formatWidth, uv[1] * settings.formatHeight, &distorted)
                            && std::isfinite(distorted.x) && std::isfinite(distorted.y)) {
                            uv[0] = distorted.x / settings.formatWidth;
                            uv[1] = distorted.y / settings.formatHeight;
                        } else {
                            ++computed->pointsUndistorted;
                        }
                    }
                    if (lensMapped) {
                        lensUVs[i] = uv;
                    } else {
                        if (settings.invertU) {
                            uv[0] = 1. - uv[0];
                        }
                        if (settings.invertV) {
                            uv[1] = 1. - uv[1];
                        }
                    }
                    values[i] = PXR_NS::GfVec2f(uv);
                    pointBehind[i] = isBehind;
                    outcodes[i] = outcode;
                }

                // Which face vertices the projection falls on; the others keep the mesh's UVs.
                std::vector<bool> keep(faceVertexIndices.size(), false);
                if (filterFaces) {
                    std::vector<PXR_NS::GfVec3f> normals;
                    PXR_NS::GfMatrix4d normalToWorld;
                    if (settings.projectOn != eProjectOnBoth) {
                        normals = getFaceVertexNormals(mesh, time, points, counts, faceVertexIndices);
                        normalToWorld = toWorld.GetInverse().GetTranspose();
                    }
                    std::size_t first = 0;
                    for (int count : counts) {
                        bool culled = false;
                        if (settings.frustumCulling && (settings.projection == eProjectionPerspective)) {
                            unsigned int common = ~0u;
                            for (int v = 0; v < count; ++v) {
                                common &= outcodes[faceVertexIndices[first + v]];
                            }
                            culled = common != 0;
                        }
                        for (int v = 0; v < count; ++v) {
                            const std::size_t fv = first + v;
                            bool kept = culled;
                            if (!kept && (settings.projectOn != eProjectOnBoth)) {
                                const int point = faceVertexIndices[fv];
                                const PXR_NS::GfVec3d n = normalToWorld.TransformDir(PXR_NS::GfVec3d(normals[fv]));
                                const double facing = PXR_NS::GfDot(n, getProjectorDirection(world[point], camera, settings.projection, settings.plane));
                                kept = (settings.projectOn == eProjectOnFront) ? (facing < 0.) : (facing > 0.);
                            }
                            keep[fv] = kept;
                        }
                        first += (std::size_t)count;
                    }
                }

                PXR_NS::VtIntArray indices(faceVertexIndices.size());
                std::vector<PXR_NS::GfVec2f> originals;
                if (behind.size() != points.size()) {
                    behind.assign(points.size(), false);
                }
                for (std::size_t fv = 0; fv < faceVertexIndices.size(); ++fv) {
                    const int point = faceVertexIndices[fv];
                    if (!keep[fv]) {
                        indices[fv] = point;
                        if (pointBehind[point]) {
                            behind[point] = true;
                        }
                        continue;
                    }
                    if (originals.empty()) {
                        originals = getOriginalUVs(mesh, primvarName, time, counts, faceVertexIndices);
                    }
                    indices[fv] = (int)values.size();
                    values.push_back(originals[fv]);
                }
                if (animated) {
                    uvs.frames.push_back(frame);
                }
                if (lensMapped) {
                    MapPending pending;
                    pending.mesh = m;
                    pending.sample = uvs.values.size();
                    pending.lens = lens;
                    pending.uvs = std::move(lensUVs);
                    pending.behind = std::move(pointBehind);
                    mapPending.push_back(std::move(pending));
                }
                uvs.values.push_back(values);
                uvs.indices.push_back(indices);
            }
        }
        lease.release();

        // In frame order, so that only one frame's lens map is held and none is loaded twice.
        SceneLensMaps::MapConstPtr loadedMap;
        const SceneLensSource::Resolved* loadedLens = nullptr;
        for (const MapPending& pending : mapPending) {
            ProjectedMesh& work = projected[pending.mesh];
            if (work.malformed) {
                continue;
            }
            const SceneLensSource::Resolved& lens = *pending.lens;
            if (!loadedMap || !isSameMap(lens, *loadedLens)) {
                const SceneEvaluationContext::Scope scope(*lensContext);
                std::string mapError;
                loadedMap.reset();
                const SceneLensMaps::Status loaded = SceneLensMaps::load(lens.maps, SceneLensMaps::eDirectionUndistort, [this]() { return aborted(); }, &loadedMap, &mapError);
                if (loaded == SceneLensMaps::eStatusAborted) {
                    return eStatusFailed;
                }
                if (loaded != SceneLensMaps::eStatusLoaded) {
                    *errorMessage = lensMessage(mapError).toStdString();
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                loadedLens = &lens;
            }
            const LensModels::Frame lensMapFrame = SceneLensMaps::getFormatFrame(lens.maps, loadedMap->window, lens.frame);
            PXR_NS::VtVec2fArray& values = work.uvs.values[pending.sample];
            for (std::size_t i = 0; i < pending.behind.size(); ++i) {
                PXR_NS::GfVec2d uv = pending.uvs[i];
                if (!pending.behind[i] && !sampleUndistortMap(*loadedMap, lensMapFrame, settings.formatWidth, settings.formatHeight, &uv)) {
                    ++computed->pointsUndistorted;
                }
                if (settings.invertU) {
                    uv[0] = 1. - uv[0];
                }
                if (settings.invertV) {
                    uv[1] = 1. - uv[1];
                }
                values[i] = PXR_NS::GfVec2f(uv);
            }
        }
        for (ProjectedMesh& work : projected) {
            if (work.malformed) {
                computed->malformedMeshes.push_back(work.uvs.path.GetString());
                continue;
            }
            computed->pointsBehind += (std::size_t)std::count(work.behind.begin(), work.behind.end(), true);
            computed->animated = computed->animated || work.animated;
            computed->meshes.push_back(std::move(work.uvs));
        }
        projected.clear();

        ContentHasher digest;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &digest);
        digest.appendString(settings.primvarName);
        digest.appendU64(computed->meshes.size());
        for (const MeshUVs& uvs : computed->meshes) {
            digest.appendString(uvs.path.GetString());
            digest.appendU64(uvs.frames.size());
            for (double frame : uvs.frames) {
                digest.appendDouble(frame);
            }
            for (std::size_t s = 0; s < uvs.values.size(); ++s) {
                digest.appendU64(uvs.values[s].size());
                digest.appendBytes(uvs.values[s].cdata(), uvs.values[s].size() * sizeof(PXR_NS::GfVec2f));
                digest.appendU64(uvs.indices[s].size());
                digest.appendBytes(uvs.indices[s].cdata(), uvs.indices[s].size() * sizeof(int));
            }
        }
        computed->digest = digest.finalize();

        result = computed;
        SceneLayerMemo::Key keyNow;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, 0) && (keyNow == layerKey)) {
            std::lock_guard<std::mutex> l(_imp->lock);
            _imp->resultValid = true;
            _imp->resultKey = resultKey;
            _imp->result = result;
        }
    }
    if (args.context.reach) {
        args.context.reach->add(result->loadReach);
    }

    QStringList warnings;
    for (const std::string& lensWarning : result->lensWarnings) {
        warnings.push_back(lensMessage(lensWarning));
    }
    if (!result->missingCamera.empty()) {
        warnings.push_back(tr("No camera at %1 on the camera scene yet; the scene is passed through unchanged.")
                               .arg(QString::fromStdString(result->missingCamera)));
    }
    if (!result->matchedAny) {
        SceneNodeAuthoring::PatternMatches none;
        none.unsearched = result->unsearched;
        none.warnings = result->referenceWarnings;
        warnings.push_back(QString::fromStdString(SceneNodeAuthoring::describeNoMatch(settings.pattern, none, tr("the scene is passed through unchanged").toStdString())));
    } else if (!result->referenceWarnings.empty()) {
        SceneNodeAuthoring::PatternMatches matched;
        matched.warnings = result->referenceWarnings;
        warnings.push_back(QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(matched)));
    }
    if (!result->nonMeshGprims.empty()) {
        warnings.push_back(tr("These matched prims are not meshes and get no UVs: %1")
                               .arg(QString::fromStdString(joinPaths(result->nonMeshGprims))));
    }
    if (!result->malformedMeshes.empty()) {
        warnings.push_back(tr("These meshes have invalid topology and get no UVs: %1")
                               .arg(QString::fromStdString(joinPaths(result->malformedMeshes))));
    }
    if (result->pointsBehind > 0) {
        warnings.push_back(tr("%n point(s) lie behind the camera; their UVs are clamped to the edge of the frame.", "", (int)result->pointsBehind));
    }
    if (result->pointsUndistorted > 0) {
        warnings.push_back(tr("The lens has no distorted position for %n point sample(s); their UVs are left undistorted.", "", (int)result->pointsUndistorted));
    }

    if (result->meshes.empty()) {
        *outputScene = upstream;
    } else {
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = result->digest;
        reads.frameRange = result->animated;
        reads.valuesRead = true;
        reads.valuesReadUnder = layerKey;
        const std::string primvarName = settings.primvarName;
        SceneLayerMemo::AuthorFunc author = [result, primvarName](const SceneLayerEdit& edit,
                                                                  std::string* error) {
            PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
            if (!stage) {
                if (error->empty()) {
                    *error = tr("USD could not open the node's layer.").toStdString();
                }

                return false;
            }
            const PXR_NS::TfToken name(primvarName);
            for (const MeshUVs& uvs : result->meshes) {
                const PXR_NS::UsdPrim prim = stage->OverridePrim(uvs.path);
                const PXR_NS::UsdGeomPrimvar primvar = prim ? PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(name, PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->faceVarying, 1) : PXR_NS::UsdGeomPrimvar();
                bool authored = bool(primvar);
                if (authored && uvs.frames.empty()) {
                    authored = primvar.Set(uvs.values.front()) && primvar.SetIndices(uvs.indices.front());
                } else {
                    for (std::size_t s = 0; authored && (s < uvs.frames.size()); ++s) {
                        const PXR_NS::UsdTimeCode time = SceneNodeAuthoring::frameToTimeCode(edit, uvs.frames[s]);
                        authored = primvar.Set(uvs.values[s], time) && primvar.SetIndices(uvs.indices[s], time);
                    }
                }
                if (!authored) {
                    *error = tr("USD could not author the UVs of %1.").arg(QString::fromStdString(uvs.path.GetString())).toStdString();

                    return false;
                }
            }

            return true;
        };
        if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }

    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDProjectUV::renderScene

NATRON_NAMESPACE_EXIT
