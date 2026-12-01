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

#ifndef NATRON_GUI_SCENEGUIDES_H
#define NATRON_GUI_SCENEGUIDES_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <limits>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Gui/SceneGizmo.h"

#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/ray.h>

// The scene viewer's camera, light and volume guides, free of GL: which prims get one, their shapes
// as world-space line segments at a time, and which guide a pixel is on. Storm draws neither cameras
// nor lights, so the viewer draws these over its image; a volume's guide is its bounding box, which
// the viewer draws only while the volume is selected. Includes USD, so only SceneViewport.cpp and
// tests include it.

NATRON_NAMESPACE_ENTER

namespace SceneGuides {
enum GuideKindEnum {
    eGuideKindCamera = 0,
    eGuideKindDistantLight,
    eGuideKindSphereLight,
    eGuideKindRectLight,
    eGuideKindDiskLight,
    eGuideKindCylinderLight,
    eGuideKindDomeLight,
    eGuideKindOtherLight,
    eGuideKindVolume
};

// How far from a guide's drawn line a pixel may be and still be on it.
const double kHitTolerancePixels = 4.;

struct GuidePrim {
    PXR_NS::SdfPath path;
    GuideKindEnum kind = eGuideKindCamera;
    // A volume with no authored extent: the box its fields' files record, in the volume's own
    // space. Empty when the volume has an extent, or its files record none or cannot be read.
    PXR_NS::GfRange3d fileBounds;
};

struct Guide {
    std::string path;
    GuideKindEnum kind = eGuideKindCamera;
    // Pairs of points, one line segment per pair, in world space.
    std::vector<PXR_NS::GfVec3d> segments;
    // A volume's box in world space; empty for the other kinds.
    PXR_NS::GfBBox3d bounds;
};

// The kind's script name, as "camera", "rectLight" or "volume".
const char* getGuideKindName(GuideKindEnum kind);

// The kind of guide prim gets. False if it gets none: it is neither a camera, a light nor a volume,
// or it is a gprim that carries the light API, which Storm draws itself.
bool getGuideKind(const PXR_NS::UsdPrim& prim, GuideKindEnum* kind);

// The prims of stage that get a guide, in traversal order, and in *hasLights whether stage has
// any UsdLux light, a gprim with the light API included. Depends only on the stage's composition
// and the files of the volumes with no authored extent, so a viewer keeps it until the stage
// changes. Reads those files' grid metadata, through VolumeFields' cache: never call it on the
// main thread.
std::vector<GuidePrim> findGuidePrims(const PXR_NS::UsdStageRefPtr& stage, bool* hasLights = nullptr);

// The box volume's fields' OpenVDB files record around their grids, in the volume's own space,
// with the files the field prims name at the earliest time; each field counts by its fieldName
// grid, or every grid of its file when it names none. Empty when no file can be read. Reads the
// files' grid metadata only, never voxels.
PXR_NS::GfRange3d computeVolumeFileBounds(const PXR_NS::UsdPrim& volume);

// The volume's box in its own space at time: its authored extent, else fileBounds.
PXR_NS::GfRange3d computeVolumeLocalBounds(const PXR_NS::UsdPrim& volume,
                                           PXR_NS::UsdTimeCode time,
                                           const PXR_NS::GfRange3d& fileBounds);

// The twelve edges of box, in world space through localToWorld.
void buildBoxLines(const PXR_NS::GfRange3d& box,
                   const PXR_NS::GfMatrix4d& localToWorld,
                   std::vector<PXR_NS::GfVec3d>* segments);

// A camera's frustum from its apex out to length (a box from its plane out to length when it is
// orthographic), with the film-back rectangle at the far end and a triangle above it marking up.
void buildCameraLines(const PXR_NS::GfCamera& camera, double length, std::vector<PXR_NS::GfVec3d>* segments);

// The icon of a light of kind, in world space through localToWorld. length sets the size of the
// parts the light's own attributes do not size (arrows, the dome icon).
void buildLightLines(const PXR_NS::UsdPrim& prim,
                     GuideKindEnum kind,
                     const PXR_NS::GfMatrix4d& localToWorld,
                     PXR_NS::UsdTimeCode time,
                     double length,
                     std::vector<PXR_NS::GfVec3d>* segments);

// The guides of prims at time. Invisible prims get none, nor does a volume with no box.
std::vector<Guide> buildGuides(const PXR_NS::UsdStageRefPtr& stage,
                               const std::vector<GuidePrim>& prims,
                               PXR_NS::UsdTimeCode time,
                               double length);

// The index of the guide nearest pixel within kHitTolerancePixels, or -1; *world is the point hit.
// Guides at skipPath are ignored, as are volume guides: hitVolume() picks a volume by its inside. A
// segment whose point nearest pixel lies beyond maxDepth, in normalized device depth, is hidden
// there by what the view drew and is skipped, so where segments meet, the one drawn on top is hit.
int hitTest(const SceneGizmo::View& view,
            const std::vector<Guide>& guides,
            const PXR_NS::GfVec2d& pixel,
            const std::string& skipPath,
            PXR_NS::GfVec3d* world,
            double maxDepth = std::numeric_limits<double>::infinity());

// The guides with a segment end inside the pixel rectangle [lo, hi], or crossing it.
std::vector<int> guidesInRect(const SceneGizmo::View& view,
                              const std::vector<Guide>& guides,
                              const PXR_NS::GfVec2d& lo,
                              const PXR_NS::GfVec2d& hi,
                              const std::string& skipPath);

// The index of the volume guide ray enters first, or -1, with in *enter and *exit the world points
// where ray enters and leaves its box. A ray starting inside a box enters it at its origin.
int hitVolume(const PXR_NS::GfRay& ray,
              const std::vector<Guide>& guides,
              PXR_NS::GfVec3d* enter,
              PXR_NS::GfVec3d* exit);
} // namespace SceneGuides

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEGUIDES_H
