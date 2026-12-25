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

#include "GeoPinSolve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

#include <Eigen/Dense>

#include <ceres/ceres.h>
#include <ceres/rotation.h>

NATRON_NAMESPACE_ENTER

namespace {

typedef Eigen::Matrix<double, 3, 3, Eigen::RowMajor> Mat3;
typedef Eigen::Vector3d Vec3;

struct Intrinsics {
    double halfWidth;
    double halfHeight;
    double focal;
    double xPixelsPerFilm;
    double yPixelsPerFilm;
    double offsetX;
    double offsetY;
    double focalPixels;
};

bool
cameraUsable(const GeoPinCamera& camera)
{
    for (double v : camera.worldToCamera) {
        if (!std::isfinite(v)) {
            return false;
        }
    }

    return std::isfinite(camera.focalLength) && camera.focalLength > 0. && std::isfinite(camera.horizontalAperture) && camera.horizontalAperture > 0. && std::isfinite(camera.horizontalApertureOffset) && std::isfinite(camera.verticalApertureOffset) && camera.imageWidth > 0 && camera.imageHeight > 0 && std::isfinite(camera.pixelAspect) && camera.pixelAspect > 0.;
}

Intrinsics
intrinsicsOf(const GeoPinCamera& camera)
{
    Intrinsics in;
    in.halfWidth = 0.5 * camera.imageWidth;
    in.halfHeight = 0.5 * camera.imageHeight;
    in.focal = camera.focalLength;
    in.xPixelsPerFilm = camera.imageWidth / camera.horizontalAperture;
    in.yPixelsPerFilm = in.xPixelsPerFilm * camera.pixelAspect;
    in.offsetX = camera.horizontalApertureOffset;
    in.offsetY = camera.verticalApertureOffset;
    in.focalPixels = camera.focalLength * in.xPixelsPerFilm;

    return in;
}

template <typename T>
bool
projectCameraSpace(const Intrinsics& in,
                   const T p[3],
                   const T& focal,
                   double minDepth,
                   T pixel[2])
{
    const T depth = -p[2];
    if (!(depth >= T(minDepth))) {
        return false;
    }
    pixel[0] = T(in.halfWidth) + T(in.xPixelsPerFilm) * (focal * p[0] / depth - T(in.offsetX));
    pixel[1] = T(in.halfHeight) + T(in.yPixelsPerFilm) * (focal * p[1] / depth - T(in.offsetY));

    return true;
}

Mat3
linearOf(const GeoMatrix4& m)
{
    Mat3 a;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            a(r, c) = m[r * 4 + c];
        }
    }

    return a;
}

Vec3
translationOf(const GeoMatrix4& m)
{
    return Vec3(m[3], m[7], m[11]);
}

Mat3
rotationOf(const GeoPinPose& pose)
{
    return Eigen::Map<const Mat3>(pose.rotation.data());
}

Vec3
toVec(const std::array<double, 3>& v)
{
    return Vec3(v[0], v[1], v[2]);
}

// The pose's change is applied in camera space about the pins' centroid:
// camera = rotation * (scale * (start - centre)) + centre + translation.
struct PinCost {
    double fromCentre[3];
    double centre[3];
    double target[2];
    double sqrtWeight;
    double minDepth;
    Intrinsics in;

    template <typename T>
    bool operator()(const T* const rotation,
                    const T* const translation,
                    const T* const logScale,
                    const T* const logFocal,
                    T* residual) const
    {
        const T s = ceres::exp(logScale[0]);
        const T scaled[3] = { s * T(fromCentre[0]), s * T(fromCentre[1]), s * T(fromCentre[2]) };
        T rotated[3];
        ceres::AngleAxisRotatePoint(rotation, scaled, rotated);
        const T p[3] = { rotated[0] + T(centre[0]) + translation[0],
                         rotated[1] + T(centre[1]) + translation[1],
                         rotated[2] + T(centre[2]) + translation[2] };
        T pixel[2];
        const T focal = T(in.focal) * ceres::exp(logFocal[0]);
        if (!projectCameraSpace(in, p, focal, minDepth, pixel)) {
            return false;
        }
        const T k = T(sqrtWeight / in.focalPixels);
        residual[0] = k * (pixel[0] - T(target[0]));
        residual[1] = k * (pixel[1] - T(target[1]));

        return true;
    }
};

struct PriorCost {
    double weight;
    double inverseDepth;
    double rotationCentre[3] = { 0., 0., 0. };
    double translationCentre[3] = { 0., 0., 0. };
    double logScaleCentre = 0.;
    double logFocalCentre = 0.;

    template <typename T>
    bool operator()(const T* const rotation,
                    const T* const translation,
                    const T* const logScale,
                    const T* const logFocal,
                    T* residual) const
    {
        for (int i = 0; i < 3; ++i) {
            residual[i] = T(weight) * (rotation[i] - T(rotationCentre[i]));
            residual[3 + i] = T(weight * inverseDepth) * (translation[i] - T(translationCentre[i]));
        }
        residual[6] = T(weight) * (logScale[0] - T(logScaleCentre));
        residual[7] = T(weight) * (logFocal[0] - T(logFocalCentre));

        return true;
    }
};

class AbortCallback
    : public ceres::IterationCallback {
public:
    explicit AbortCallback(const std::atomic<bool>* abort)
        : _abort(abort)
    {
    }

    ceres::CallbackReturnType operator()(const ceres::IterationSummary&) override
    {
        return (_abort && _abort->load(std::memory_order_relaxed)) ? ceres::SOLVER_ABORT : ceres::SOLVER_CONTINUE;
    }

private:
    const std::atomic<bool>* _abort;
};

void
holdParameters(ceres::Problem& problem,
               double* block,
               int size,
               const std::vector<int>& held)
{
    if (held.empty()) {
        return;
    }
    if (int(held.size()) == size) {
        problem.SetParameterBlockConstant(block);

        return;
    }
#if (CERES_VERSION_MAJOR > 2) || ((CERES_VERSION_MAJOR == 2) && (CERES_VERSION_MINOR >= 1))
    problem.SetManifold(block, new ceres::SubsetManifold(size, held));
#else
    problem.SetParameterization(block, new ceres::SubsetParameterization(size, held));
#endif
}

// Bounds the focal solve to a factor of this either way of the reference focal length.
const double kFocalRange = 10.;

// A prior pulls every parameter it touches, so on its own it biases the well-pinned ones too, and
// the near-ambiguity between focal length and depth turns that small pull into a visible error.
// Re-solving with the prior moved to the last solution shrinks the bias along a direction the pins
// determine with strength s by (w / s)^2 per pass, while a direction the pins leave free (s near
// zero) keeps what the prior settled.
const int kPriorRecentringPasses = 3;

void
fillResiduals(const GeoPinCamera& camera,
              std::span<const GeoPin> pins,
              double minDepth,
              GeoPinSolveResult& result)
{
    double sum = 0.;
    int used = 0;
    const GeoMatrix4 objectToCamera = geoMatrixMultiply(camera.worldToCamera, geoPinPoseMatrix(result.pose));
    const Intrinsics in = intrinsicsOf(camera);
    for (std::size_t i = 0; i < pins.size(); ++i) {
        GeoPinResidual& out = result.pins[i];
        const std::array<double, 3> p = geoTransformPoint(objectToCamera, pins[i].anchor);
        double pixel[2];
        if (!projectCameraSpace(in, p.data(), in.focal, minDepth, pixel)) {
            continue;
        }
        out.projected = { pixel[0], pixel[1] };
        out.error = std::hypot(pixel[0] - pins[i].pixel[0], pixel[1] - pins[i].pixel[1]);
        if (out.status == GeoPinStatus::eUsed) {
            sum += out.error * out.error;
            ++used;
        }
    }
    if (used > 0) {
        result.rmsError = std::sqrt(sum / used);
    }
}

} // anon namespace

GeoMatrix4
geoPinPoseMatrix(const GeoPinPose& pose)
{
    GeoMatrix4 m = geoMatrixIdentity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r * 4 + c] = pose.scale * pose.rotation[r * 3 + c];
        }
        m[r * 4 + 3] = pose.translation[r];
    }

    return m;
}

std::array<double, 3>
geoPinPoseApply(const GeoPinPose& pose,
                const std::array<double, 3>& local)
{
    return geoTransformPoint(geoPinPoseMatrix(pose), local);
}

std::optional<std::array<double, 2>>
geoPinProject(const GeoPinCamera& camera,
              const std::array<double, 3>& world,
              double minDepth)
{
    if (!cameraUsable(camera)) {
        return std::nullopt;
    }
    const std::array<double, 3> p = geoTransformPoint(camera.worldToCamera, world);
    double pixel[2];
    if (!projectCameraSpace(intrinsicsOf(camera), p.data(), camera.focalLength, minDepth, pixel)) {
        return std::nullopt;
    }

    return std::array<double, 2> { pixel[0], pixel[1] };
}

GeoPinSolveResult
geoPinSolve(const GeoPinCamera& camera,
            std::span<const GeoPin> pins,
            const GeoPinPose& initial,
            const GeoPinSolveOptions& options)
{
    GeoPinSolveResult result;
    result.pose = initial;
    result.camera = camera;
    result.pins.resize(pins.size());

    const Mat3 cameraLinear = linearOf(camera.worldToCamera);
    const Vec3 cameraTranslation = translationOf(camera.worldToCamera);
    if (!cameraUsable(camera) || !(std::abs(cameraLinear.determinant()) > 1e-300)) {
        result.status = GeoPinSolveStatus::eInvalidCamera;

        return result;
    }
    const Mat3 cameraLinearInverse = cameraLinear.inverse();
    const double minDepth = options.minDepth;
    const Intrinsics in = intrinsicsOf(camera);

    const Mat3 startRotation = rotationOf(initial);
    const Vec3 startTranslation = toVec(initial.translation);
    std::vector<Vec3> start(pins.size());
    Vec3 centre = Vec3::Zero();
    for (std::size_t i = 0; i < pins.size(); ++i) {
        const GeoPin& pin = pins[i];
        const bool finite = std::isfinite(pin.anchor[0]) && std::isfinite(pin.anchor[1]) && std::isfinite(pin.anchor[2]) && std::isfinite(pin.pixel[0]) && std::isfinite(pin.pixel[1]) && std::isfinite(pin.weight);
        if (!finite || !(pin.weight > 0.)) {
            result.pins[i].status = GeoPinStatus::eInvalid;
            continue;
        }
        start[i] = cameraLinear * (initial.scale * (startRotation * toVec(pin.anchor)) + startTranslation) + cameraTranslation;
        if (!(-start[i].z() >= minDepth)) {
            result.pins[i].status = GeoPinStatus::eBehindCamera;
            continue;
        }
        result.pins[i].status = GeoPinStatus::eUsed;
        centre += start[i];
        ++result.usedPins;
    }

    if (result.usedPins == 0) {
        result.status = GeoPinSolveStatus::eNoUsablePins;
        fillResiduals(camera, pins, minDepth, result);

        return result;
    }
    if (options.abort && options.abort->load(std::memory_order_relaxed)) {
        result.status = GeoPinSolveStatus::eCancelled;
        fillResiduals(camera, pins, minDepth, result);

        return result;
    }
    centre /= double(result.usedPins);

    double rotation[3] = { 0., 0., 0. };
    double translation[3] = { 0., 0., 0. };
    double logScale[1] = { 0. };
    double logFocal[1] = { 0. };

    ceres::Problem problem;
    for (std::size_t i = 0; i < pins.size(); ++i) {
        if (result.pins[i].status != GeoPinStatus::eUsed) {
            continue;
        }
        PinCost* cost = new PinCost;
        const Vec3 fromCentre = start[i] - centre;
        for (int k = 0; k < 3; ++k) {
            cost->fromCentre[k] = fromCentre[k];
            cost->centre[k] = centre[k];
        }
        cost->target[0] = pins[i].pixel[0];
        cost->target[1] = pins[i].pixel[1];
        cost->sqrtWeight = std::sqrt(pins[i].weight);
        cost->minDepth = minDepth;
        cost->in = in;
        problem.AddResidualBlock(new ceres::AutoDiffCostFunction<PinCost, 2, 3, 3, 1, 1>(cost), nullptr, rotation, translation, logScale, logFocal);
    }
    PriorCost* prior = nullptr;
    if (options.priorWeight > 0.) {
        prior = new PriorCost;
        prior->weight = options.priorWeight;
        prior->inverseDepth = 1. / std::max(-centre.z(), minDepth);
        problem.AddResidualBlock(new ceres::AutoDiffCostFunction<PriorCost, 8, 3, 3, 1, 1>(prior), nullptr, rotation, translation, logScale, logFocal);
    }

    const bool cameraMode = options.target == GeoPinSolveTarget::eCameraPose;
    const bool scaleFree = !cameraMode && options.solveScale && result.usedPins >= 3;
    if (result.usedPins == 1) {
        holdParameters(problem, rotation, 3, { 0, 1, 2 });
        holdParameters(problem, translation, 3, { 2 });
        result.freeParameters = 2;
    } else if (result.usedPins == 2) {
        holdParameters(problem, rotation, 3, { 0, 1 });
        result.freeParameters = 4;
    } else if (scaleFree) {
        // Scaling about the camera centre leaves every projection unchanged, so scale and
        // depth cannot both be free: the pins' depth is kept and the scale solved instead.
        holdParameters(problem, translation, 3, { 2 });
        result.freeParameters = 6;
    } else {
        result.freeParameters = 6;
    }
    if (!scaleFree) {
        problem.SetParameterBlockConstant(logScale);
    }
    const bool focalFree = cameraMode && options.solveFocal && result.usedPins >= kMinPinsForFocal;
    if (cameraMode && options.solveFocal) {
        result.focal = focalFree ? GeoPinFocalStatus::eSolved : GeoPinFocalStatus::eHeldNeedsMorePins;
    }
    if (focalFree) {
        const double reference = (std::isfinite(options.focalReference) && (options.focalReference > 0.)) ? std::log(options.focalReference / camera.focalLength) : 0.;
        const double lower = reference - std::log(kFocalRange);
        const double upper = reference + std::log(kFocalRange);
        logFocal[0] = std::min(std::max(logFocal[0], lower), upper);
        problem.SetParameterLowerBound(logFocal, 0, lower);
        problem.SetParameterUpperBound(logFocal, 0, upper);
    } else {
        problem.SetParameterBlockConstant(logFocal);
    }

    AbortCallback abortCallback(options.abort);
    ceres::Solver::Options solverOptions;
    solverOptions.minimizer_type = ceres::TRUST_REGION;
    solverOptions.trust_region_strategy_type = ceres::LEVENBERG_MARQUARDT;
    solverOptions.linear_solver_type = ceres::DENSE_QR;
    solverOptions.max_num_iterations = std::max(options.maxIterations, 1);
    solverOptions.function_tolerance = 1e-16;
    solverOptions.gradient_tolerance = 1e-16;
    solverOptions.parameter_tolerance = 1e-14;
    solverOptions.num_threads = 1;
    solverOptions.logging_type = ceres::SILENT;
    solverOptions.minimizer_progress_to_stdout = false;
    solverOptions.callbacks.push_back(&abortCallback);

    ceres::Solver::Summary summary;
    ceres::Solve(solverOptions, &problem, &summary);
    result.iterations = summary.num_successful_steps + summary.num_unsuccessful_steps;
    bool reachedConvergence = summary.termination_type == ceres::CONVERGENCE;
    for (int pass = 0; prior && pass < kPriorRecentringPasses && summary.IsSolutionUsable(); ++pass) {
        if (options.abort && options.abort->load(std::memory_order_relaxed)) {
            break;
        }
        for (int k = 0; k < 3; ++k) {
            prior->rotationCentre[k] = rotation[k];
            prior->translationCentre[k] = translation[k];
        }
        prior->logScaleCentre = logScale[0];
        prior->logFocalCentre = logFocal[0];
        ceres::Solve(solverOptions, &problem, &summary);
        result.iterations += summary.num_successful_steps + summary.num_unsuccessful_steps;
        reachedConvergence = reachedConvergence && summary.termination_type == ceres::CONVERGENCE;
    }

    if (options.abort && options.abort->load(std::memory_order_relaxed)) {
        result.status = GeoPinSolveStatus::eCancelled;
        fillResiduals(camera, pins, minDepth, result);

        return result;
    }
    if (!summary.IsSolutionUsable()) {
        result.status = GeoPinSolveStatus::eFailed;
        fillResiduals(camera, pins, minDepth, result);

        return result;
    }
    result.status = reachedConvergence ? GeoPinSolveStatus::eConverged : GeoPinSolveStatus::eIterationLimit;

    Mat3 deltaRotation;
    ceres::AngleAxisToRotationMatrix(rotation, ceres::RowMajorAdapter3x3(deltaRotation.data()));
    const double deltaScale = std::exp(logScale[0]);
    const Vec3 deltaTranslation(translation[0], translation[1], translation[2]);

    const Mat3 solvedRotation = cameraLinearInverse * deltaRotation * cameraLinear * startRotation;
    const Vec3 startCameraOrigin = cameraLinear * startTranslation + cameraTranslation;
    const Vec3 solvedTranslation = cameraLinearInverse * (deltaScale * (deltaRotation * (startCameraOrigin - centre)) + centre + deltaTranslation - cameraTranslation);

    if (cameraMode) {
        // The same camera-space change that would move the object moves the camera instead:
        // worldToCamera becomes delta * worldToCamera, and the object keeps its initial pose.
        const Mat3 newLinear = deltaRotation * cameraLinear;
        const Vec3 newTranslation = deltaRotation * (cameraTranslation - centre) + centre + deltaTranslation;
        result.camera = camera;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                result.camera.worldToCamera[r * 4 + c] = newLinear(r, c);
            }
            result.camera.worldToCamera[r * 4 + 3] = newTranslation[r];
        }
        result.camera.focalLength = camera.focalLength * std::exp(logFocal[0]);
        fillResiduals(result.camera, pins, minDepth, result);

        return result;
    }

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            result.pose.rotation[r * 3 + c] = solvedRotation(r, c);
        }
        result.pose.translation[r] = solvedTranslation[r];
    }
    result.pose.scale = deltaScale * initial.scale;

    fillResiduals(camera, pins, minDepth, result);

    return result;
}

NATRON_NAMESPACE_EXIT
