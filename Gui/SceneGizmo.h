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

#ifndef NATRON_GUI_SCENEGIZMO_H
#define NATRON_GUI_SCENEGIZMO_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

// The geometry of the scene viewer's transform handles, free of GL: where the handles of a
// USDEditTransform's op sit in the world, which handle a pixel is on, and the knob change a drag
// from one pixel to another makes. Includes USD, so only SceneViewport.cpp and tests include it.

NATRON_NAMESPACE_ENTER

namespace SceneGizmo {
enum HandleKindEnum {
    eHandleKindTranslate = 0, // an arrow along an axis
    eHandleKindRotate, // a ring about an axis
    eHandleKindScale, // a box on an axis
    eHandleKindPlane, // a square moving in the plane across an axis, of the two other axes
    eHandleKindUniformScale // the centre box, scaling along every axis; its axis is 0
};

// A handle is kind * 3 + axis (0 for X, 1 for Y, 2 for Z).
const int kNoHandle = -1;
// The axis handles: arrows, rings and boxes.
const int kNumHandles = 9;
const int kUniformScaleHandle = 12;
// Every handle, the combined set's planes and centre box included.
const int kNumAllHandles = 13;

inline bool
isHandle(int handle)
{
    return (handle >= 0) && (handle < kNumAllHandles);
}

// The handles of one tool, or every part at once, laid out so that none covers another.
enum LayoutEnum {
    eLayoutSingle = 0,
    eLayoutCombined
};

inline int
makeHandle(HandleKindEnum kind,
           int axis)
{
    return (int)kind * 3 + axis;
}

inline HandleKindEnum
getHandleKind(int handle)
{
    return (HandleKindEnum)(handle / 3);
}

inline int
getHandleAxis(int handle)
{
    return handle % 3;
}

// The handles' length, in pixels.
const double kHandleLengthPixels = 90.;
// How far from a handle's drawn line a pixel may be and still be on it.
const double kHitTolerancePixels = 6.;

/**
 * @brief A camera's view of the world in a width x height view whose pixels are counted from the
 * top left. The matrices are Gf (row-vector) matrices, as GfFrustum computes them.
 **/
struct View {
    PXR_NS::GfMatrix4d viewProjection;
    PXR_NS::GfMatrix4d inverseViewProjection;
    int width = 1;
    int height = 1;

    View() = default;

    View(const PXR_NS::GfMatrix4d& viewMatrix,
         const PXR_NS::GfMatrix4d& projectionMatrix,
         int w,
         int h);
};

// The pixel world projects to. False, with *pixel unset, if world is behind the camera.
bool project(const View& view, const PXR_NS::GfVec3d& world, PXR_NS::GfVec2d* pixel);

// The ray from the camera through pixel: *origin on the near plane, *direction unit length.
void pickRay(const View& view, const PXR_NS::GfVec2d& pixel, PXR_NS::GfVec3d* origin, PXR_NS::GfVec3d* direction);

// The world length one pixel spans across the view at the depth of world.
double worldSizeOfPixel(const View& view, const PXR_NS::GfVec3d& world);

/**
 * @brief Where an op's handles sit. origin is the op's pivot after the op's move; axes[i] is the
 * world direction, and length, that one unit of translate along axis i moves the prim by;
 * rotateAxes[i] is the world direction the prim turns about when component i of rotate grows:
 * axis i turned by the rotations that follow it in the rotate order; scaleAxes[i] is the world
 * direction of the prim's axis i after the op's rotation, the direction scale along axis i
 * stretches it in.
 **/
struct Frame {
    PXR_NS::GfVec3d origin;
    PXR_NS::GfVec3d axes[3];
    PXR_NS::GfVec3d rotateAxes[3];
    PXR_NS::GfVec3d scaleAxes[3];
};

/**
 * @brief The frame of an op with translate, rotate (degrees, in rotateOrder) and pivot, whose
 * result space is placed in the world by space (a Gf matrix).
 **/
Frame computeFrame(const PXR_NS::GfMatrix4d& space,
                   const PXR_NS::GfVec3d& translate,
                   const PXR_NS::GfVec3d& rotate,
                   const PXR_NS::GfVec3d& pivot,
                   SceneRotateOrderEnum rotateOrder);

/**
 * @brief The matrix that places the result of the op of prim named opName in the world at
 * timeCode: the ops before it in the prim's op order applied to the parent's world transform, or
 * to nothing if the order resets the transform stack. False if the prim has no such op.
 **/
bool computeOpSpace(const PXR_NS::UsdPrim& prim,
                    const std::string& opName,
                    double timeCode,
                    PXR_NS::GfMatrix4d* space);

// A handle as a world-space polyline, with the handles a viewer draws and picks.
struct HandleShape {
    int handle = kNoHandle;
    std::vector<PXR_NS::GfVec3d> points;
    bool closed = false;
    // A closed polygon picked anywhere inside, not only on its outline.
    bool filled = false;
    // In the combined layout, the order handles win in when several are under a pixel, lowest
    // first; -1 in the single layout, where the nearest wins.
    int rank = -1;
};

/**
 * @brief The handles of frame, length world units long: the nine axis handles in the single
 * layout; in the combined one, arrows, plane squares between them, boxes past the arrow tips, a
 * centre box and rings around everything.
 **/
std::vector<HandleShape> buildHandles(const Frame& frame, double length, LayoutEnum layout = eLayoutSingle);

// The handle length that is kHandleLengthPixels times scale long on screen at the frame's origin.
double getHandleLength(const View& view, const Frame& frame, double scale = 1.);

/**
 * @brief The handle drawn under pixel, within kHitTolerancePixels or inside a filled one, or
 * kNoHandle. Combined handles win by rank, then the nearest. Otherwise the nearest wins, except
 * that a scale box wins over the arrow it sits on, and an arrow over a ring within half a pixel of
 * it.
 **/
int hitTest(const View& view, const std::vector<HandleShape>& shapes, const PXR_NS::GfVec2d& pixel);

/**
 * @brief A point on handle, as a pixel, to aim at: in the single layout the middle of it; in the
 * combined one the point of it that picks it farthest from the other handles. False if it is
 * behind the camera or not drawn in layout.
 **/
bool getHandlePixel(const View& view, const Frame& frame, int handle, PXR_NS::GfVec2d* pixel, LayoutEnum layout = eLayoutSingle, double scale = 1.);

enum SnapModeEnum {
    eSnapModeNone = 0,
    // Translate lands the frame's origin on the world grid; rotate and scale are free.
    eSnapModeGrid,
    // Every kind of change goes in whole steps.
    eSnapModeIncrements
};

enum SnapTargetKindEnum {
    eSnapTargetNone = 0,
    // A point on a drawn surface, with the surface's normal there.
    eSnapTargetSurface,
    // A drawn mesh point.
    eSnapTargetVertex,
    // The nearest point of a drawn mesh edge.
    eSnapTargetEdge
};

/**
 * @brief A world point of the scene a translate drag lands on, found by the caller under the
 * pointer. normal is the surface's unit normal, for an edge the unit direction along it, and
 * otherwise zero; only a surface's is turned to.
 **/
struct SnapTarget {
    SnapTargetKindEnum kind = eSnapTargetNone;
    PXR_NS::GfVec3d point = PXR_NS::GfVec3d(0.);
    PXR_NS::GfVec3d normal = PXR_NS::GfVec3d(0.);
};

/**
 * @brief How a drag's change is rounded. gridSpacing is in world units; translateStep is in
 * translate units along an axis, rotateStep in degrees, scaleStep a step of the scale factor. A
 * spacing or step that is not positive leaves its kind of change free.
 *
 * A target, when it has a kind, wins over mode for arrows and planes: contact, the world point of
 * the dragged objects that lands on it as they were at the press, goes to the target, and with
 * alignToNormal the objects turn about the landed contact so that up, their world up direction at
 * the press, follows the target's normal.
 **/
struct SnapSettings {
    SnapModeEnum mode = eSnapModeNone;
    double gridSpacing = 0.;
    double translateStep = 0.;
    double rotateStep = 0.;
    double scaleStep = 0.;
    SnapTarget target;
    PXR_NS::GfVec3d contact = PXR_NS::GfVec3d(0.);
    bool alignToNormal = false;
    PXR_NS::GfVec3d up = PXR_NS::GfVec3d(0., 1., 0.);
};

/**
 * @brief A drag snapped to a target: delta is the world change (a Gf matrix, W -> W * delta) it
 * makes, which a turn to the target's normal leaves no single knob change for.
 **/
struct SnapResult {
    bool snapped = false;
    PXR_NS::GfMatrix4d delta = PXR_NS::GfMatrix4d(1.);
};

/**
 * @brief The last turn a ring drag measured, which the next is unwrapped against: the angle
 * between two pixels is only known modulo 360 degrees, and a drag may go round past half a turn.
 **/
struct RotateTrack {
    bool valid = false;
    double degrees = 0.;
};

/**
 * @brief The knob change dragging handle from pressPixel to pixel makes, for the frame the op had
 * at the press: for an arrow, the amount added to translate along its axis; for a ring, the
 * degrees added to its component of rotate, measured about the ring's axis; for a box, the factor scale along its axis is
 * multiplied by (at least 0.001); for a plane, the amounts along the first and second of
 * the other two axes, in *change and *second; for the centre box, the factor every axis is
 * multiplied by, growing as the drag goes right or up. False if the drag says nothing, such as a
 * ring seen edge-on, or if a plane is dragged without second.
 *
 * snap rounds the change. Grid snapping moves the world point the origin is dragged to onto the
 * nearest grid point, then back onto the line or plane the handle moves in, so a tilted axis
 * stops where it passes closest to the grid. Increments round the change itself, a scale factor
 * to at least one step, or 0.001 if that is smaller. A ring's turn follows track, if given,
 * across the successive calls of one drag, so that it continues past 180 degrees.
 *
 * With a snap target, an arrow moves contact to the point of its line nearest the target, and a
 * plane moves contact onto the target itself, out of the plane, *change and *second then being
 * the part of that move in the plane. *result, if given, says whether the target was used and the
 * world change it makes, turn included; true even where the pointer alone says nothing.
 **/
bool computeDragChange(const View& view,
                       const Frame& frame,
                       int handle,
                       const PXR_NS::GfVec2d& pressPixel,
                       const PXR_NS::GfVec2d& pixel,
                       double* change,
                       double* second = nullptr,
                       const SnapSettings& snap = SnapSettings(),
                       RotateTrack* track = nullptr,
                       SnapResult* result = nullptr);

// The axes the plane handle across axis moves along: the one after it, then the one after that.
inline int
getPlaneFirstAxis(int axis)
{
    return (axis + 1) % 3;
}

inline int
getPlaneSecondAxis(int axis)
{
    return (axis + 2) % 3;
}
} // namespace SceneGizmo

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEGIZMO_H
