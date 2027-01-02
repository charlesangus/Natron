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

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Gui/SceneGizmo.h"

#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/ray.h>

PXR_NAMESPACE_OPEN_SCOPE
class HdSceneIndexBase;
PXR_NAMESPACE_CLOSE_SCOPE

// The scene viewer's camera, light and volume guides, free of GL: which prims get one, their shapes
// as world-space line segments at a time, and which guide a pixel is on. Storm draws neither cameras
// nor lights, so the viewer draws these over its image; a volume's guide is its bounding box, which
// the viewer draws only while the volume is selected. Includes USD, so only SceneViewport.cpp,
// GeoDisplay.cpp and tests include it.

NATRON_NAMESPACE_ENTER

namespace SceneGuides {
enum GuideKindEnum {
    eGuideKindCamera = 0,
    eGuideKindDistantLight,
    eGuideKindSphereLight,
    eGuideKindRectLight,
    eGuideKindPortalLight,
    eGuideKindDiskLight,
    eGuideKindCylinderLight,
    eGuideKindDomeLight,
    eGuideKindOtherLight,
    // The bounding box of a volume's extent.
    eGuideKindVolume
};

// How far from a guide's drawn line a pixel may be and still be on it.
const double kHitTolerancePixels = 4.;

struct GuidePrim {
    PXR_NS::SdfPath path;
    GuideKindEnum kind = eGuideKindCamera;
};

struct Guide {
    std::string path;
    GuideKindEnum kind = eGuideKindCamera;
    // Pairs of points, one line segment per pair, in world space.
    std::vector<PXR_NS::GfVec3d> segments;
    // A volume's box in world space; empty for the other kinds.
    PXR_NS::GfBBox3d bounds;
};

// A file a volume's field reads, and which of its grids it binds: the one named gridName, else the
// one at gridIndex, else every grid of the file.
struct FieldFile {
    std::string path;
    std::string gridName;
    int gridIndex = -1;
};

// A volume the scene index serves with no stage behind it, kept as one box and the transforms of
// its instances rather than a guide per instance, so that a volume instanced many times costs a
// matrix per instance. Its guides are its box at each instance.
struct ServedVolume {
    // The path its primOrigin scenePath names, else its index path: what a pick of any of its
    // instances reports.
    std::string path;
    // The box its fields' files record around their grids, in its own space; empty until read.
    PXR_NS::GfRange3d box;
    std::vector<FieldFile> files;
    // The world transform of each instance Storm draws it at; one when nothing instances it.
    std::shared_ptr<const std::vector<PXR_NS::GfMatrix4d>> instances;
};

// The kind's script name, as "camera", "rectLight" or "volume".
const char* getGuideKindName(GuideKindEnum kind);

// The kind of guide prim gets. False if it gets none: it is neither a camera, a light nor a volume,
// or it is a gprim that carries the light API, which Storm draws itself.
bool getGuideKind(const PXR_NS::UsdPrim& prim, GuideKindEnum* kind);

// The prims of stage that get a guide, in traversal order, and in *hasLights whether stage has
// any UsdLux light, a gprim with the light API included. Depends only on the stage's composition,
// so a viewer keeps it until the stage changes.
std::vector<GuidePrim> findGuidePrims(const PXR_NS::UsdStageRefPtr& stage, bool* hasLights = nullptr);

// The box volume's fields' OpenVDB files record around their grids, in the volume's own space,
// with the files the field prims name at time; each field counts by its fieldName grid, or every
// grid of its file when it names none. Empty when no file can be read. Reads the files' grid
// metadata only, never voxels, through VolumeFields' cache, on the calling thread: never call it
// on the main thread, which goes through a VolumeFileBounds instead.
PXR_NS::GfRange3d computeVolumeFileBounds(const PXR_NS::UsdPrim& volume, PXR_NS::UsdTimeCode time);

// computeVolumeFileBounds() without waiting on a file: resolves the field files and reads their
// metadata on a thread of its own, keeping each read file's grids and each volume's box per
// time. Thread-safe.
class VolumeFileBounds {
public:
    // Calls its argument with the stage, under whatever lock reading it needs; a null stage when
    // there is none to read.
    using StageRead = std::function<void(const PXR_NS::UsdStageRefPtr& stage)>;
    using StageReader = std::function<void(const StageRead& read)>;

    // onRead is called on the reading thread each time a box lands.
    VolumeFileBounds(const StageReader& reader,
                     const std::function<void()>& onRead);
    // Waits for the read under way, if any.
    ~VolumeFileBounds();

    VolumeFileBounds(const VolumeFileBounds&) = delete;
    VolumeFileBounds& operator=(const VolumeFileBounds&) = delete;

    // volume's box at time as last read. When time has no box yet, or invalidate() has been
    // called since its read, a read is queued and the box last read for volume stands in
    // meanwhile: at time when there is one, else at any time, else empty.
    PXR_NS::GfRange3d bounds(const PXR_NS::UsdPrim& volume, PXR_NS::UsdTimeCode time);

    // Every box read so far goes stale and is read again when next asked for, the files' grids
    // too if a file changed on disk. For a change of the stage.
    void invalidate();

    // Grows each time a box lands, for a caller to tell when what it built from bounds() is out
    // of date.
    std::uint64_t generation() const;

    // Blocks until no read is queued or under way.
    void waitIdle();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

// The volume's box in its own space at time: its authored extent, else the box its fields' files
// record, through files when not null and computeVolumeFileBounds() otherwise.
PXR_NS::GfRange3d computeVolumeLocalBounds(const PXR_NS::UsdPrim& volume,
                                           PXR_NS::UsdTimeCode time,
                                           VolumeFileBounds* files);

// The twelve edges of box, in world space through localToWorld.
void buildBoxLines(const PXR_NS::GfRange3d& box,
                   const PXR_NS::GfMatrix4d& localToWorld,
                   std::vector<PXR_NS::GfVec3d>* segments);

// What findGuidePrims() finds, kept by path so that a load or an unload changes only the part of it
// at or below the paths it loaded or unloaded: the prims that get a guide, and every prim with the
// light API, each sorted by path.
struct GuideScan {
    std::vector<GuidePrim> guidePrims;
    std::vector<PXR_NS::SdfPath> lights;
};

// What a traversal of the stage, instance proxies included, meets at root and below it; nothing
// when the traversal does not reach root. The pseudo-root scans the whole stage.
GuideScan scanGuidesUnder(const PXR_NS::UsdPrim& root);

// Takes what scan holds at or below path away and puts found, a scanGuidesUnder() of path, in its
// place.
void replaceGuidesUnder(const PXR_NS::SdfPath& path, const GuideScan& found, GuideScan* scan);

// paths, in the order a traversal of stage meets them; those it does not reach go last, by path.
std::vector<PXR_NS::SdfPath> sortInTraversalOrder(const PXR_NS::UsdStageRefPtr& stage, std::vector<PXR_NS::SdfPath> paths);

// A camera's frustum from its apex out to length (a box from its plane out to length when it is
// orthographic), with the film-back rectangle at the far end and a triangle above it marking up.
void buildCameraLines(const PXR_NS::GfCamera& camera, double length, std::vector<PXR_NS::GfVec3d>* segments);

// The icon of a light of kind, in world space through localToWorld; a light with the shaping API
// and a cone angle below 90 degrees also gets its cone: a circle at length down -Z, joined to the
// origin by four lines, and a dashed circle inside it at the softness's inner angle when the
// softness is not zero. length sets the size of the
// parts the light's own attributes do not size (arrows, the dome icon).
void buildLightLines(const PXR_NS::UsdPrim& prim,
                     GuideKindEnum kind,
                     const PXR_NS::GfMatrix4d& localToWorld,
                     PXR_NS::UsdTimeCode time,
                     double length,
                     std::vector<PXR_NS::GfVec3d>* segments);

// The guides of prims at time. Invisible prims get none, nor does a volume with no box. A volume
// with no authored extent gets its box through volumeFiles as computeVolumeLocalBounds() does.
std::vector<Guide> buildGuides(const PXR_NS::UsdStageRefPtr& stage,
                               const std::vector<GuidePrim>& prims,
                               PXR_NS::UsdTimeCode time,
                               double length,
                               VolumeFileBounds* volumeFiles = nullptr);

// The volume prim index holds at path as a ServedVolume, its box left empty, reading no file: false
// when it is no visible volume, binds no field with a file, or is drawn at no instance. Its files
// are those of its bound fields, as served; its instances, drawnTransforms() of path.
bool collectServedVolume(const PXR_NS::HdSceneIndexBase& index,
                         const PXR_NS::SdfPath& path,
                         ServedVolume* volume);

// The box files record around the grids they bind, united; empty when none can be read or none has
// bounds. Reads the files' grid metadata through VolumeFields' cache, on the calling thread.
PXR_NS::GfRange3d readFieldFilesBounds(const std::vector<FieldFile>& files);

// Appends volume's guides to guides, one per instance; none while its box is empty.
void appendServedVolumeGuides(const ServedVolume& volume, std::vector<Guide>* guides);

// The world transforms Storm draws the prim index holds at path with, as the served volume guides
// are placed: one per instance, each the prim's xform, then that instance's transforms, then its
// instancer's xform and so on out through every instancer instancing it; one, the prim's xform,
// when nothing instances it. Empty when index holds no such prim or one of its instancers.
std::vector<PXR_NS::GfMatrix4d> drawnTransforms(const PXR_NS::HdSceneIndexBase& index,
                                                const PXR_NS::SdfPath& path);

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

// The entries of shown, indices into volumes, with an instance's box edge inside the pixel
// rectangle [lo, hi], or crossing it, as guidesInRect() finds a volume guide.
std::vector<int> servedVolumesInRect(const SceneGizmo::View& view,
                                     const std::vector<ServedVolume>& volumes,
                                     const std::vector<int>& shown,
                                     const PXR_NS::GfVec2d& lo,
                                     const PXR_NS::GfVec2d& hi);

// The index of the volume guide ray enters first, or -1, with in *enter and *exit the world points
// where ray enters and leaves its box, and in *distance, when not null, how far along ray it
// enters. A ray starting inside a box enters it at its origin.
int hitVolume(const PXR_NS::GfRay& ray,
              const std::vector<Guide>& guides,
              PXR_NS::GfVec3d* enter,
              PXR_NS::GfVec3d* exit,
              double* distance = nullptr);

// hitVolume() through the boxes of the volumes of volumes at shown's indices, at each of their
// instances: the index into volumes of the one ray enters first, or -1.
int hitVolume(const PXR_NS::GfRay& ray,
              const std::vector<ServedVolume>& volumes,
              const std::vector<int>& shown,
              PXR_NS::GfVec3d* enter,
              PXR_NS::GfVec3d* exit,
              double* distance = nullptr);
} // namespace SceneGuides

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEGUIDES_H
