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

#include "SceneGizmo.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace SceneGizmo {
namespace {
    // Where the parts of a handle sit, in handle lengths from the origin.
    const double kArrowStart = 0.15;
    const double kArrowHead = 0.1;
    const double kRingRadius = 0.7;
    const double kBoxCentre = 0.5;
    const double kBoxHalfSide = 0.09;
    const int kRingSegments = 64;

    // The combined layout: arrows clear of the centre box, plane squares between them, boxes past
    // their tips and rings around everything, so that no part covers another from any side.
    const double kCombinedArrowStart = 0.2;
    const double kCombinedArrowTip = 0.75;
    const double kCombinedBoxCentre = 0.9;
    const double kCombinedBoxHalfSide = 0.07;
    const double kPlaneNear = 0.3;
    const double kPlaneFar = 0.5;
    const double kCombinedRingRadius = 1.15;
    // The centre box faces the camera, so it is a point drawn and picked this many pixels around.
    const double kCentreBoxHalfPixels = 7.;
    // Points tried along each segment of a handle for a pixel to aim at.
    const int kAimSamples = 8;

    // The order combined handles win in, lowest first.
    int
    getCombinedRank(HandleKindEnum kind)
    {
        switch (kind) {
        case eHandleKindUniformScale:
            return 0;
        case eHandleKindScale:
            return 1;
        case eHandleKindTranslate:
            return 2;
        case eHandleKindPlane:
            return 3;
        case eHandleKindRotate:
            return 4;
        }

        return 5;
    }

    GfVec3d
    unproject(const View& view,
              double ndcX,
              double ndcY,
              double ndcZ)
    {
        const GfVec4d p = GfVec4d(ndcX, ndcY, ndcZ, 1.) * view.inverseViewProjection;
        const double w = (std::abs(p[3]) > 1e-300) ? p[3] : 1e-300;

        return GfVec3d(p[0] / w, p[1] / w, p[2] / w);
    }

    void
    pixelToNdc(const View& view,
               const GfVec2d& pixel,
               double* x,
               double* y)
    {
        *x = 2. * pixel[0] / std::max(view.width, 1) - 1.;
        *y = 1. - 2. * pixel[1] / std::max(view.height, 1);
    }

    // Unit vectors *u and *v that make a right-handed basis with the unit vector n.
    void
    makeBasis(const GfVec3d& n,
              GfVec3d* u,
              GfVec3d* v)
    {
        const GfVec3d helper = (std::abs(n[0]) < 0.9) ? GfVec3d(1., 0., 0.) : GfVec3d(0., 1., 0.);

        *u = GfCross(n, helper).GetNormalized();
        *v = GfCross(n, *u);
    }

    double
    distanceToSegment(const GfVec2d& p,
                      const GfVec2d& a,
                      const GfVec2d& b)
    {
        const GfVec2d ab = b - a;
        const double lengthSquared = ab.GetLengthSq();
        double t = (lengthSquared > 0.) ? GfDot(p - a, ab) / lengthSquared : 0.;

        t = std::min(std::max(t, 0.), 1.);

        return (p - (a + ab * t)).GetLength();
    }

    // An axis shorter than this on screen points too nearly at the camera to drag along.
    const double kMinAxisPixels = 3.;

    /**
     * @brief The parameter s of the point origin + s * direction under pixel, measured on screen:
     * pixel is moved square onto the line's image, so motion across the line changes nothing, and
     * the ray through that foot meets the line. False if the line is (nearly) along the view.
     **/
    bool
    closestLineParameter(const View& view,
                         const GfVec3d& origin,
                         const GfVec3d& direction,
                         const GfVec2d& pixel,
                         double* s)
    {
        const double a = GfDot(direction, direction);

        if (a <= 0.) {
            return false;
        }
        // A handle's length along the line from origin, as the line's image is drawn.
        const GfVec3d tip = origin + direction * (worldSizeOfPixel(view, origin) * kHandleLengthPixels / std::sqrt(a));
        GfVec2d originPixel, tipPixel;
        if (!project(view, origin, &originPixel) || !project(view, tip, &tipPixel)) {
            return false;
        }
        const GfVec2d screenLine = tipPixel - originPixel;
        const double screenLengthSquared = screenLine.GetLengthSq();
        if (screenLengthSquared < kMinAxisPixels * kMinAxisPixels) {
            return false;
        }
        const GfVec2d foot = originPixel + screenLine * (GfDot(pixel - originPixel, screenLine) / screenLengthSquared);

        GfVec3d rayOrigin, rayDirection;
        pickRay(view, foot, &rayOrigin, &rayDirection);
        const double b = GfDot(direction, rayDirection);
        const double c = GfDot(rayDirection, rayDirection);
        const GfVec3d w = origin - rayOrigin;
        const double d = GfDot(direction, w);
        const double e = GfDot(rayDirection, w);
        const double denominator = a * c - b * b;
        if (denominator <= 1e-9 * a * c) {
            return false;
        }
        *s = (b * e - c * d) / denominator;

        return true;
    }

    // Where the ray through pixel meets the plane through origin with unit normal n.
    bool
    intersectPlane(const View& view,
                   const GfVec3d& origin,
                   const GfVec3d& n,
                   const GfVec2d& pixel,
                   GfVec3d* hit)
    {
        GfVec3d rayOrigin, rayDirection;

        pickRay(view, pixel, &rayOrigin, &rayDirection);
        const double facing = GfDot(n, rayDirection);
        if (std::abs(facing) < 1e-6) {
            return false;
        }
        const double t = GfDot(n, origin - rayOrigin) / facing;
        *hit = rayOrigin + rayDirection * t;

        return true;
    }

    bool
    isInsidePolygon(const std::vector<GfVec2d>& polygon,
                    const GfVec2d& p)
    {
        bool inside = false;

        for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
            const GfVec2d& a = polygon[i];
            const GfVec2d& b = polygon[j];
            if (((a[1] > p[1]) != (b[1] > p[1])) && (p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0])) {
                inside = !inside;
            }
        }

        return inside;
    }

    // How far pixel is from shape as drawn: 0 inside a filled one; the maximum double if no part
    // of it is in front of the camera.
    double
    getShapeDistance(const View& view,
                     const HandleShape& shape,
                     const GfVec2d& pixel)
    {
        const std::size_t n = shape.points.size();
        double distance = std::numeric_limits<double>::max();

        if (n == 1) {
            GfVec2d p;
            if (project(view, shape.points[0], &p)) {
                if (shape.filled) {
                    const double outside = std::max(std::abs(p[0] - pixel[0]), std::abs(p[1] - pixel[1])) - kCentreBoxHalfPixels;
                    distance = std::max(outside, 0.);
                } else {
                    distance = (p - pixel).GetLength();
                }
            }

            return distance;
        }
        std::vector<GfVec2d> projected(n);
        bool allProjected = true;
        for (std::size_t k = 0; k < n; ++k) {
            allProjected = project(view, shape.points[k], &projected[k]) && allProjected;
        }
        if (shape.filled && shape.closed && allProjected && (n >= 3) && isInsidePolygon(projected, pixel)) {
            return 0.;
        }
        const std::size_t numSegments = shape.closed ? n : ((n > 0) ? n - 1 : 0);
        for (std::size_t k = 0; (n > 1) && (k < numSegments); ++k) {
            GfVec2d a, b;
            if (project(view, shape.points[k], &a) && project(view, shape.points[(k + 1) % n], &b)) {
                distance = std::min(distance, distanceToSegment(pixel, a, b));
            }
        }

        return distance;
    }

    void
    buildCombinedHandles(const Frame& frame,
                         double length,
                         std::vector<HandleShape>* shapes)
    {
        GfVec3d axes[3];

        for (int i = 0; i < 3; ++i) {
            axes[i] = frame.axes[i].GetNormalized();
        }
        for (int i = 0; i < 3; ++i) {
            GfVec3d u, v;
            makeBasis(axes[i], &u, &v);

            HandleShape arrow;
            arrow.handle = makeHandle(eHandleKindTranslate, i);
            arrow.rank = getCombinedRank(eHandleKindTranslate);
            const GfVec3d tip = frame.origin + axes[i] * (kCombinedArrowTip * length);
            const GfVec3d back = tip - axes[i] * (kArrowHead * length);
            const double barb = 0.4 * kArrowHead * length;
            arrow.points = { frame.origin + axes[i] * (kCombinedArrowStart * length), tip, back + u * barb, tip, back - u * barb };
            shapes->push_back(arrow);

            const GfVec3d first = axes[getPlaneFirstAxis(i)];
            const GfVec3d second = axes[getPlaneSecondAxis(i)];
            HandleShape plane;
            plane.handle = makeHandle(eHandleKindPlane, i);
            plane.rank = getCombinedRank(eHandleKindPlane);
            plane.closed = true;
            plane.filled = true;
            plane.points = { frame.origin + (first * kPlaneNear + second * kPlaneNear) * length, frame.origin + (first * kPlaneFar + second * kPlaneNear) * length,
                             frame.origin + (first * kPlaneFar + second * kPlaneFar) * length, frame.origin + (first * kPlaneNear + second * kPlaneFar) * length };
            shapes->push_back(plane);

            const GfVec3d scaleAxis = frame.scaleAxes[i].GetNormalized();
            GfVec3d su, sv;
            makeBasis(scaleAxis, &su, &sv);
            HandleShape box;
            box.handle = makeHandle(eHandleKindScale, i);
            box.rank = getCombinedRank(eHandleKindScale);
            box.closed = true;
            box.filled = true;
            const GfVec3d centre = frame.origin + scaleAxis * (kCombinedBoxCentre * length);
            const double half = kCombinedBoxHalfSide * length;
            box.points = { centre + (su + sv) * half, centre + (su - sv) * half, centre - (su + sv) * half, centre - (su - sv) * half };
            shapes->push_back(box);

            const GfVec3d rotateAxis = frame.rotateAxes[i].GetNormalized();
            GfVec3d ru, rv;
            makeBasis(rotateAxis, &ru, &rv);
            HandleShape ring;
            ring.handle = makeHandle(eHandleKindRotate, i);
            ring.rank = getCombinedRank(eHandleKindRotate);
            ring.closed = true;
            for (int k = 0; k < kRingSegments; ++k) {
                const double angle = 2. * M_PI * k / kRingSegments;
                ring.points.push_back(frame.origin + (ru * std::cos(angle) + rv * std::sin(angle)) * (kCombinedRingRadius * length));
            }
            shapes->push_back(ring);
        }
        HandleShape centre;
        centre.handle = kUniformScaleHandle;
        centre.rank = getCombinedRank(eHandleKindUniformScale);
        centre.filled = true;
        centre.points = { frame.origin };
        shapes->push_back(centre);
    } // buildCombinedHandles
} // anonymous namespace

View::View(const GfMatrix4d& viewMatrix,
           const GfMatrix4d& projectionMatrix,
           int w,
           int h)
    : viewProjection(viewMatrix * projectionMatrix)
    , inverseViewProjection((viewMatrix * projectionMatrix).GetInverse())
    , width(std::max(w, 1))
    , height(std::max(h, 1))
{
}

bool
project(const View& view,
        const GfVec3d& world,
        GfVec2d* pixel)
{
    const GfVec4d clip = GfVec4d(world[0], world[1], world[2], 1.) * view.viewProjection;

    if (clip[3] <= 1e-12) {
        return false;
    }
    const double x = clip[0] / clip[3];
    const double y = clip[1] / clip[3];
    (*pixel)[0] = (x * 0.5 + 0.5) * view.width;
    (*pixel)[1] = (0.5 - y * 0.5) * view.height;

    return true;
}

void
pickRay(const View& view,
        const GfVec2d& pixel,
        GfVec3d* origin,
        GfVec3d* direction)
{
    double x, y;

    pixelToNdc(view, pixel, &x, &y);
    const GfVec3d nearPoint = unproject(view, x, y, -1.);
    const GfVec3d farPoint = unproject(view, x, y, 1.);
    *origin = nearPoint;
    *direction = (farPoint - nearPoint).GetNormalized();
}

double
worldSizeOfPixel(const View& view,
                 const GfVec3d& world)
{
    const GfVec4d clip = GfVec4d(world[0], world[1], world[2], 1.) * view.viewProjection;

    if (clip[3] <= 1e-12) {
        return 0.;
    }
    const double x = clip[0] / clip[3];
    const double y = clip[1] / clip[3];
    const double z = clip[2] / clip[3];

    return (unproject(view, x + 2. / view.width, y, z) - unproject(view, x, y, z)).GetLength();
}

Frame
computeFrame(const GfMatrix4d& space,
             const GfVec3d& translate,
             const GfVec3d& rotate,
             const GfVec3d& pivot,
             SceneRotateOrderEnum rotateOrder)
{
    Frame frame;
    const GfMatrix4d rotation = SceneNodeAuthoring::composeRotationMatrix(rotate, rotateOrder);

    // The op takes the pivot to pivot + translate; space places the op's result in the world.
    frame.origin = space.Transform(pivot + translate);
    for (int i = 0; i < 3; ++i) {
        GfVec3d axis(0.);
        axis[i] = 1.;
        frame.axes[i] = space.TransformDir(axis);
        frame.scaleAxes[i] = space.TransformDir(rotation.TransformDir(axis));
    }
    // The rotation is A * B * C over row vectors, the order's first axis A applying first.
    // Adding d to A's angle gives A(d) * A * B * C = A * B * C * (B * C)^-1 * A(d) * (B * C): a
    // turn by d about A's axis carried through B and C. So component i turns the prim about axis
    // i taken through the factors after it, and the last axis turns about itself.
    for (int position = 0; position < 3; ++position) {
        const int i = SceneNodeAuthoring::getRotateOrderAxis(rotateOrder, position);
        GfVec3d axis(0.);
        axis[i] = 1.;
        for (int later = position + 1; later < 3; ++later) {
            const int j = SceneNodeAuthoring::getRotateOrderAxis(rotateOrder, later);
            GfVec3d direction(0.);
            direction[j] = 1.;
            axis = GfMatrix4d(1.).SetRotate(GfRotation(direction, rotate[j])).TransformDir(axis);
        }
        frame.rotateAxes[i] = space.TransformDir(axis);
    }

    return frame;
}

bool
computeOpSpace(const UsdPrim& prim,
               const std::string& opName,
               double timeCode,
               GfMatrix4d* space)
{
    const UsdGeomXformable xformable(prim);

    if (!xformable) {
        return false;
    }
    bool resetsXformStack = false;
    const std::vector<UsdGeomXformOp> ops = xformable.GetOrderedXformOps(&resetsXformStack);
    const TfToken name(opName);
    std::size_t index = ops.size();
    for (std::size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].GetOpName() == name) {
            index = i;
            break;
        }
    }
    if (index == ops.size()) {
        return false;
    }
    const UsdTimeCode time(timeCode);
    // A point leaves the op, goes through the ops before it in the order, last first, then
    // through the parent's world transform.
    GfMatrix4d result(1.);
    for (std::size_t i = index; i > 0; --i) {
        result = result * ops[i - 1].GetOpTransform(time);
    }
    if (!resetsXformStack) {
        UsdGeomXformCache cache(time);
        result = result * cache.GetParentToWorldTransform(prim);
    }
    *space = result;

    return true;
}

double
getHandleLength(const View& view,
                const Frame& frame,
                double scale)
{
    return worldSizeOfPixel(view, frame.origin) * kHandleLengthPixels * scale;
}

std::vector<HandleShape>
buildHandles(const Frame& frame,
             double length,
             LayoutEnum layout)
{
    std::vector<HandleShape> shapes;

    if (layout == eLayoutCombined) {
        shapes.reserve(kNumAllHandles);
        buildCombinedHandles(frame, length, &shapes);

        return shapes;
    }
    shapes.reserve(kNumHandles);
    for (int i = 0; i < 3; ++i) {
        const GfVec3d axis = frame.axes[i].GetNormalized();
        GfVec3d u, v;
        makeBasis(axis, &u, &v);

        HandleShape arrow;
        arrow.handle = makeHandle(eHandleKindTranslate, i);
        const GfVec3d tip = frame.origin + axis * length;
        const GfVec3d back = tip - axis * (kArrowHead * length);
        const double barb = 0.4 * kArrowHead * length;
        arrow.points = { frame.origin + axis * (kArrowStart * length), tip, back + u * barb, tip, back - u * barb };
        shapes.push_back(arrow);

        const GfVec3d rotateAxis = frame.rotateAxes[i].GetNormalized();
        GfVec3d ru, rv;
        makeBasis(rotateAxis, &ru, &rv);
        HandleShape ring;
        ring.handle = makeHandle(eHandleKindRotate, i);
        ring.closed = true;
        for (int k = 0; k < kRingSegments; ++k) {
            const double angle = 2. * M_PI * k / kRingSegments;
            ring.points.push_back(frame.origin + (ru * std::cos(angle) + rv * std::sin(angle)) * (kRingRadius * length));
        }
        shapes.push_back(ring);

        const GfVec3d scaleAxis = frame.scaleAxes[i].GetNormalized();
        GfVec3d su, sv;
        makeBasis(scaleAxis, &su, &sv);
        HandleShape box;
        box.handle = makeHandle(eHandleKindScale, i);
        box.closed = true;
        const GfVec3d centre = frame.origin + scaleAxis * (kBoxCentre * length);
        const double half = kBoxHalfSide * length;
        // A square across the axis, so it shows from along the arrow as well as from the side.
        box.points = { centre + (su + sv) * half, centre + (su - sv) * half, centre - (su + sv) * half, centre - (su - sv) * half };
        shapes.push_back(box);
    }

    return shapes;
}

int
hitTest(const View& view,
        const std::vector<HandleShape>& shapes,
        const GfVec2d& pixel)
{
    int best = kNoHandle;
    double bestScore = std::numeric_limits<double>::max();

    for (const HandleShape& shape : shapes) {
        const double distance = getShapeDistance(view, shape, pixel);
        if (distance > kHitTolerancePixels) {
            continue;
        }
        double score = distance;
        if (shape.rank >= 0) {
            // Ranks further apart than any distance on a handle, so the rank decides first.
            score += shape.rank * (2. * kHitTolerancePixels + 1.);
        } else {
            // A box sits on its arrow: anywhere on the box picks the box. An arrow wins a tie
            // with a ring seen edge-on along it, as it is drawn over the rings.
            const HandleKindEnum kind = getHandleKind(shape.handle);
            score = (kind == eHandleKindScale) ? distance - kHitTolerancePixels : (kind == eHandleKindTranslate) ? distance - 0.5
                                                                                                                 : distance;
        }
        if (score < bestScore) {
            bestScore = score;
            best = shape.handle;
        }
    }

    return best;
}

namespace {
    bool
    getCombinedHandlePixel(const View& view,
                           const Frame& frame,
                           int handle,
                           double scale,
                           GfVec2d* pixel)
    {
        const std::vector<HandleShape> shapes = buildHandles(frame, getHandleLength(view, frame, scale), eLayoutCombined);
        const HandleShape* target = nullptr;

        for (const HandleShape& shape : shapes) {
            if (shape.handle == handle) {
                target = &shape;
            }
        }
        if (!target) {
            return false;
        }
        std::vector<GfVec2d> projected;
        for (const GfVec3d& p : target->points) {
            GfVec2d q;
            if (project(view, p, &q)) {
                projected.push_back(q);
            }
        }
        if (projected.empty()) {
            return false;
        }
        std::vector<GfVec2d> candidates;
        if (target->filled) {
            GfVec2d centroid(0.);
            for (const GfVec2d& q : projected) {
                centroid += q;
            }
            candidates.push_back(centroid / (double)projected.size());
        } else {
            const std::size_t n = projected.size();
            const std::size_t numSegments = target->closed ? n : ((n > 0) ? n - 1 : 0);
            for (std::size_t k = 0; k < numSegments; ++k) {
                for (int i = 0; i < kAimSamples; ++i) {
                    const double t = (i + 0.5) / kAimSamples;
                    candidates.push_back(projected[k] * (1. - t) + projected[(k + 1) % n] * t);
                }
            }
        }
        bool found = false;
        double bestClearance = -1.;
        for (const GfVec2d& candidate : candidates) {
            if (hitTest(view, shapes, candidate) != handle) {
                continue;
            }
            double clearance = std::numeric_limits<double>::max();
            for (const HandleShape& shape : shapes) {
                if (shape.handle != handle) {
                    clearance = std::min(clearance, getShapeDistance(view, shape, candidate));
                }
            }
            if (clearance > bestClearance) {
                bestClearance = clearance;
                *pixel = candidate;
                found = true;
            }
        }

        return found;
    } // getCombinedHandlePixel
} // anonymous namespace

bool
getHandlePixel(const View& view,
               const Frame& frame,
               int handle,
               GfVec2d* pixel,
               LayoutEnum layout,
               double scale)
{
    if (layout == eLayoutCombined) {
        return isHandle(handle) && getCombinedHandlePixel(view, frame, handle, scale, pixel);
    }
    if ((handle < 0) || (handle >= kNumHandles)) {
        return false;
    }
    const double length = getHandleLength(view, frame, scale);
    const int axis = getHandleAxis(handle);
    GfVec3d point;
    switch (getHandleKind(handle)) {
    case eHandleKindTranslate:
        // Near the tip, clear of the box and the rings.
        point = frame.origin + frame.axes[axis].GetNormalized() * (0.95 * length);
        break;
    case eHandleKindRotate: {
        GfVec3d u, v;
        makeBasis(frame.rotateAxes[axis].GetNormalized(), &u, &v);
        // On the ring, where buildHandles() draws it, half way between two of its basis directions.
        point = frame.origin + (u + v).GetNormalized() * (kRingRadius * length);
        break;
    }
    case eHandleKindScale:
        point = frame.origin + frame.scaleAxes[axis].GetNormalized() * (kBoxCentre * length);
        break;
    case eHandleKindPlane:
    case eHandleKindUniformScale:
        return false;
    }

    return project(view, point, pixel);
}

namespace {
    // The amounts (u, v) of a and b that sum closest to d. False if a and b are about parallel.
    bool
    solveInPlane(const GfVec3d& a,
                 const GfVec3d& b,
                 const GfVec3d& d,
                 double* u,
                 double* v)
    {
        const double aa = GfDot(a, a);
        const double ab = GfDot(a, b);
        const double bb = GfDot(b, b);
        const double determinant = aa * bb - ab * ab;
        if (determinant <= 1e-12 * aa * bb) {
            return false;
        }
        const double da = GfDot(d, a);
        const double db = GfDot(d, b);
        *u = (da * bb - db * ab) / determinant;
        *v = (db * aa - da * ab) / determinant;

        return true;
    }

    double
    roundToStep(double value,
                double step)
    {
        return (step > 0.) ? std::round(value / step) * step : value;
    }

    GfVec3d
    roundToGrid(const GfVec3d& point,
                double spacing)
    {
        return GfVec3d(roundToStep(point[0], spacing), roundToStep(point[1], spacing), roundToStep(point[2], spacing));
    }

    bool
    computeRawDragChange(const View& view,
                         const Frame& frame,
                         int handle,
                         const GfVec2d& pressPixel,
                         const GfVec2d& pixel,
                         double* change,
                         double* second)
    {
        if (!isHandle(handle)) {
            return false;
        }
        const int axis = getHandleAxis(handle);
        switch (getHandleKind(handle)) {
        case eHandleKindTranslate: {
            // The line is parametrised by translate units along the axis.
            double s0, s1;
            if (!closestLineParameter(view, frame.origin, frame.axes[axis], pressPixel, &s0) || !closestLineParameter(view, frame.origin, frame.axes[axis], pixel, &s1)) {
                return false;
            }
            *change = s1 - s0;

            return true;
        }
        case eHandleKindRotate: {
            const GfVec3d n = frame.rotateAxes[axis].GetNormalized();
            GfVec3d p0, p1;
            if (!intersectPlane(view, frame.origin, n, pressPixel, &p0) || !intersectPlane(view, frame.origin, n, pixel, &p1)) {
                return false;
            }
            const GfVec3d v0 = p0 - frame.origin;
            const GfVec3d v1 = p1 - frame.origin;
            if ((v0.GetLength() <= 0.) || (v1.GetLength() <= 0.)) {
                return false;
            }
            // Positive turns are counter-clockwise seen from the axis's tip, as GfRotation's.
            *change = std::atan2(GfDot(n, GfCross(v0, v1)), GfDot(v0, v1)) * 180. / M_PI;

            return true;
        }
        case eHandleKindScale: {
            const GfVec3d direction = frame.scaleAxes[axis].GetNormalized();
            double s0, s1;
            if (!closestLineParameter(view, frame.origin, direction, pressPixel, &s0) || !closestLineParameter(view, frame.origin, direction, pixel, &s1) || (std::abs(s0) < 1e-12)) {
                return false;
            }
            *change = std::max(s1 / s0, 0.001);

            return true;
        }
        case eHandleKindPlane: {
            // Least squares in the two translate axes, which a non-orthogonal op frame may skew.
            const GfVec3d a = frame.axes[getPlaneFirstAxis(axis)];
            const GfVec3d b = frame.axes[getPlaneSecondAxis(axis)];
            const GfVec3d n = GfCross(a, b);
            if (!second || (n.GetLength() <= 0.)) {
                return false;
            }
            GfVec3d p0, p1;
            if (!intersectPlane(view, frame.origin, n.GetNormalized(), pressPixel, &p0) || !intersectPlane(view, frame.origin, n.GetNormalized(), pixel, &p1)) {
                return false;
            }

            return solveInPlane(a, b, p1 - p0, change, second);
        }
        case eHandleKindUniformScale: {
            const GfVec2d moved = pixel - pressPixel;
            *change = std::max(1. + (moved[0] - moved[1]) / kHandleLengthPixels, 0.001);

            return true;
        }
        }

        return false;
    } // computeRawDragChange

    // The move of a translate or plane handle that lands snap.contact on snap.target, and the
    // turn to its normal; false for other handles or no target.
    bool
    snapToTarget(const Frame& frame,
                 int handle,
                 const SnapSettings& snap,
                 double* change,
                 double* second,
                 SnapResult* result)
    {
        if ((snap.target.kind == eSnapTargetNone) || !isHandle(handle)) {
            return false;
        }
        const int axis = getHandleAxis(handle);
        const GfVec3d wanted = snap.target.point - snap.contact;
        GfVec3d move;
        switch (getHandleKind(handle)) {
        case eHandleKindTranslate: {
            const GfVec3d& direction = frame.axes[axis];
            const double length2 = GfDot(direction, direction);
            if (!(length2 > 0.)) {
                return false;
            }
            const double along = GfDot(wanted, direction) / length2;
            move = direction * along;
            *change = along;
            break;
        }
        case eHandleKindPlane: {
            if (!second) {
                return false;
            }
            double u = 0., v = 0.;
            if (!solveInPlane(frame.axes[getPlaneFirstAxis(axis)], frame.axes[getPlaneSecondAxis(axis)], wanted, &u, &v)) {
                return false;
            }
            move = wanted;
            *change = u;
            *second = v;
            break;
        }
        default:
            return false;
        }
        GfMatrix4d delta(1.);
        delta.SetTranslate(move);
        const GfVec3d up = snap.up.GetNormalized();
        const GfVec3d normal = snap.target.normal.GetNormalized();
        if (snap.alignToNormal && (snap.target.kind == eSnapTargetSurface) && (up.GetLength() > 0.5) && (normal.GetLength() > 0.5)) {
            // The shortest turn taking up to the normal keeps the objects' heading about it.
            const GfVec3d landed = snap.contact + move;
            GfMatrix4d toOrigin(1.), turn(1.), back(1.);
            toOrigin.SetTranslate(-landed);
            turn.SetRotate(GfRotation(up, normal));
            back.SetTranslate(landed);
            delta = delta * toOrigin * turn * back;
        }
        if (result) {
            result->snapped = true;
            result->delta = delta;
        }

        return true;
    }
} // anonymous namespace

bool
computeDragChange(const View& view,
                  const Frame& frame,
                  int handle,
                  const GfVec2d& pressPixel,
                  const GfVec2d& pixel,
                  double* change,
                  double* second,
                  const SnapSettings& snap,
                  RotateTrack* track,
                  SnapResult* result)
{
    if (result) {
        *result = SnapResult();
    }
    if (snapToTarget(frame, handle, snap, change, second, result)) {
        return true;
    }
    if (!computeRawDragChange(view, frame, handle, pressPixel, pixel, change, second)) {
        return false;
    }
    if (track && (getHandleKind(handle) == eHandleKindRotate)) {
        if (track->valid) {
            // The principal angle differs from the last turn by the nearest multiple of 360.
            *change += 360. * std::round((track->degrees - *change) / 360.);
        }
        track->valid = true;
        track->degrees = *change;
    }
    if (snap.mode == eSnapModeNone) {
        return true;
    }
    const int axis = getHandleAxis(handle);
    const bool increments = (snap.mode == eSnapModeIncrements);
    switch (getHandleKind(handle)) {
    case eHandleKindTranslate: {
        if (increments) {
            *change = roundToStep(*change, snap.translateStep);
        } else if (snap.gridSpacing > 0.) {
            const GfVec3d& direction = frame.axes[axis];
            const double length2 = GfDot(direction, direction);
            if (length2 > 0.) {
                const GfVec3d target = roundToGrid(frame.origin + direction * *change, snap.gridSpacing);
                *change = GfDot(target - frame.origin, direction) / length2;
            }
        }
        break;
    }
    case eHandleKindPlane: {
        if (increments) {
            *change = roundToStep(*change, snap.translateStep);
            *second = roundToStep(*second, snap.translateStep);
        } else if (snap.gridSpacing > 0.) {
            const GfVec3d& a = frame.axes[getPlaneFirstAxis(axis)];
            const GfVec3d& b = frame.axes[getPlaneSecondAxis(axis)];
            const GfVec3d target = roundToGrid(frame.origin + a * *change + b * *second, snap.gridSpacing);
            double u, v;
            if (solveInPlane(a, b, target - frame.origin, &u, &v)) {
                *change = u;
                *second = v;
            }
        }
        break;
    }
    case eHandleKindRotate:
        if (increments) {
            *change = roundToStep(*change, snap.rotateStep);
        }
        break;
    case eHandleKindScale:
    case eHandleKindUniformScale:
        if (increments && (snap.scaleStep > 0.)) {
            *change = std::max(roundToStep(*change, snap.scaleStep), std::max(snap.scaleStep, 0.001));
        }
        break;
    }

    return true;
} // computeDragChange
} // namespace SceneGizmo

NATRON_NAMESPACE_EXIT
