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

#ifndef Engine_Nodes_Geometry_GeoPaintSurface_h
#define Engine_Nodes_Geometry_GeoPaintSurface_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPlanarSurface.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/UndoCommand.h"

#define PLUGINID_NATRON_GEOPAINTSURFACE "GeoPaintSurface"

#define kGeoPaintSurfaceParamResetAllChanges "resetAllChanges"
#define kGeoPaintSurfaceParamRadius "radius"
#define kGeoPaintSurfaceParamResolution "resolution"
#define kGeoPaintSurfaceParamProjectionCenter "projectionCenter"
#define kGeoPaintSurfaceParamProjectionDirection "projectionDirection"
#define kGeoPaintSurfaceParamPaintColor "paintColor"
#define kGeoPaintSurfaceParamEraseColor "eraseColor"
#define kGeoPaintSurfaceParamOpacity "opacity"
#define kGeoPaintSurfaceParamGeometryFile "geometryFile"
#define kGeoPaintSurfaceParamMoveStashToNewFile "moveStashToNewFile"
#define kGeoPaintSurfaceParamLoadStashFromFile "loadStashFromFile"
#define kGeoPaintSurfaceParamStash "stash"
#define kGeoPaintSurfaceParamTriangulate "triangulate"

// Where each point lies in its plane's frame (see geoPlanarFrame()).
#define kGeoPaintSurfaceAttribPlanePosition "paintPlanePosition"
// The unit normal of the plane a primitive lies in.
#define kGeoPaintSurfaceAttribPlaneNormal "paintPlaneNormal"
// The signed distance from the origin to the plane along its normal.
#define kGeoPaintSurfaceAttribPlaneOffset "paintPlaneOffset"

NATRON_NAMESPACE_ENTER

/**
 * @brief A plane strokes are painted in: its unit normal, a frame in it and its distance from the
 * origin along the normal.
 **/
struct GeoPaintSurfacePlane {
    std::array<double, 3> normal { 0., 1., 0. };
    std::array<double, 3> u { 1., 0., 0. };
    std::array<double, 3> v { 0., 0., -1. };
    double offset = 0.;

    GeoPlanarPoint toPlane(const std::array<double, 3>& world) const;
    std::array<double, 3> toWorld(const GeoPlanarPoint& p) const;
    // Whether other is this plane, to within rounding.
    bool matches(const GeoPaintSurfacePlane& other) const;
};

/**
 * @brief The plane through center facing direction. False when direction has no length.
 **/
bool geoPaintSurfacePlane(const std::array<double, 3>& center,
                          const std::array<double, 3>& direction,
                          GeoPaintSurfacePlane* plane);

/**
 * @brief The painted area of one plane.
 **/
struct GeoPaintSurfaceLayer {
    GeoPaintSurfacePlane plane;
    GeoPlanarRegion region;
};

typedef std::vector<GeoPaintSurfaceLayer> GeoPaintSurfaceLayers;

/**
 * @brief The layers as the node stores them: each polygon as one polygon primitive with its holes
 * bridged in, its points in double precision, with the plane attributes above.
 **/
GeoDetail geoPaintSurfaceStore(const GeoPaintSurfaceLayers& layers);

/**
 * @brief The inverse of geoPaintSurfaceStore(). False with error set for geometry it did not
 * write.
 **/
bool geoPaintSurfaceRead(const GeoDetail& stored,
                         GeoPaintSurfaceLayers* layers,
                         std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief What the node outputs for stored geometry: the stored polygons, one per connected area
 * with its holes bridged in, with a point normal N along the plane's normal and the plane
 * attributes kept. With triangulate, every polygon is cut into triangles instead, for consumers
 * that fan polygons and so misread concave ones.
 **/
GeoDetail geoPaintSurfaceOutput(const GeoDetail& stored,
                                bool triangulate);

/**
 * @brief Paints, or erases, a stroke of points in plane into layers: painting adds to the plane's
 * layer, or starts one; erasing takes from the plane's layer only, so an erase never reaches
 * another plane. Points are projected onto the plane. False when the layers are left unchanged,
 * with error set when that is because the polygon boolean failed.
 **/
bool geoPaintSurfaceStroke(GeoPaintSurfaceLayers* layers,
                           const GeoPaintSurfacePlane& plane,
                           std::span<const std::array<double, 3>> points,
                           double radius,
                           int resolution,
                           bool erase,
                           std::string* error = nullptr);

/**
 * @brief Polygons, holes and total area of the layers.
 **/
struct GeoPaintSurfaceSummary {
    int polygons = 0;
    int holes = 0;
    double area = 0.;
};

GeoPaintSurfaceSummary geoPaintSurfaceSummarize(const GeoPaintSurfaceLayers& layers);

/**
 * @brief A surface read from its stored form, so an edit that already has it need not decode the
 * stash again.
 **/
struct GeoPaintSurfaceDecoded {
    std::shared_ptr<const GeoPaintSurfaceLayers> layers;
    GeoDetailConstPtr stored;
    GeoPaintSurfaceSummary summary;
};

typedef std::shared_ptr<const GeoPaintSurfaceDecoded> GeoPaintSurfaceDecodedPtr;

/**
 * @brief What the project holds of a surface: the stored geometry, encoded, and the file read
 * when it holds none.
 **/
struct GeoPaintSurfaceState {
    std::string stash;
    std::string file;

    bool operator==(const GeoPaintSurfaceState& other) const = default;
};

/**
 * @brief One undo step of a GeoPaintSurface edit: puts the stash and the file path back as they
 * were before, or after, it. The history drops a step that changes neither. A decoded surface
 * given for a side is handed to the node with it, which then shows it without decoding.
 **/
class GeoPaintSurfaceEditCommand
    : public UndoCommand {
public:
    GeoPaintSurfaceEditCommand(const NodePtr& node,
                               const GeoPaintSurfaceState& before,
                               const GeoPaintSurfaceState& after,
                               const std::string& text,
                               const GeoPaintSurfaceDecodedPtr& beforeDecoded = GeoPaintSurfaceDecodedPtr(),
                               const GeoPaintSurfaceDecodedPtr& afterDecoded = GeoPaintSurfaceDecodedPtr());

    virtual void undo() OVERRIDE FINAL;
    virtual void redo() OVERRIDE FINAL;
    virtual bool isObsolete() const OVERRIDE FINAL;

private:
    void apply(const GeoPaintSurfaceState& state,
               const GeoPaintSurfaceDecodedPtr& decoded);

    NodeWPtr _node;
    GeoPaintSurfaceState _before;
    GeoPaintSurfaceState _after;
    GeoPaintSurfaceDecodedPtr _beforeDecoded;
    GeoPaintSurfaceDecodedPtr _afterDecoded;
};

/**
 * @brief A source of flat polygons painted with a round brush onto planes in space. Each stroke
 * is merged into, or cut out of, the area already painted on its plane, and the result is kept,
 * not the strokes. The surface lives in the project until Move Stash To New File writes it to
 * Geometry File, which is then read instead.
 **/
class GeoPaintSurface
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPAINTSURFACE,
        .label = "GeoPaintSurface",
        .description = "Paint flat areas onto a plane with a round brush in the 3D viewer, for instance "
                       "where to scatter on a terrain below. Left drag paints, Ctrl and left drag erases. "
                       "The node keeps the painted polygons, not the strokes.",
        .grouping = PLUGIN_GROUP_GEOMETRY_CREATE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPaintSurface.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPaintSurface(node);
    }

    explicit GeoPaintSurface(NodePtr node);
    virtual ~GeoPaintSurface();

    /**
     * @brief The undo step painting, or erasing, points in the plane of Projection Center and
     * Projection Direction, with Radius and Resolution, not yet applied. Null when it would
     * change nothing, or with error set when there is no plane or no surface to change.
     **/
    std::shared_ptr<GeoPaintSurfaceEditCommand> makeStrokeCommand(std::span<const std::array<double, 3>> points,
                                                                  bool erase,
                                                                  std::string* error);

    // Applies makeStrokeCommand()'s step and records it. False when nothing changed.
    bool applyStroke(std::span<const std::array<double, 3>> points,
                     bool erase,
                     std::string* error = nullptr);

    GeoPaintSurfaceState getEditState() const;
    // Sets the state; decoded, when given, must be what state's stash decodes to.
    void setEditState(const GeoPaintSurfaceState& state,
                      const GeoPaintSurfaceDecodedPtr& decoded = GeoPaintSurfaceDecodedPtr());

    /**
     * @brief The summary of the surface the node last read or was handed, without reading the
     * knobs or decoding anything, so it is cheap enough for every repaint. False before any.
     **/
    bool lastSummary(GeoPaintSurfaceSummary* summary) const;

    // The plane strokes go to now. False with error set when Projection Direction has no length.
    bool strokePlane(GeoPaintSurfacePlane* plane,
                     std::string* error) const;

    double brushRadius() const;
    void setBrushRadius(double radius);
    int brushResolution() const;
    std::array<double, 3> paintColor() const;
    std::array<double, 3> eraseColor() const;
    double brushOpacity() const;

    /**
     * @brief The surface the node shows: the stash, else Geometry File, else nothing. False with
     * error set when the one to read cannot be.
     **/
    bool currentLayers(std::shared_ptr<const GeoPaintSurfaceLayers>* layers,
                       std::string* error) const;

    // Writes the stash to Geometry File, or next to the project without one, and clears it.
    bool moveStashToNewFile(std::string* error);
    // Reads Geometry File into the stash and clears the path. An unreadable file changes nothing.
    bool loadStashFromFile(std::string* error);
    // Empties the surface as one undo step.
    void resetAllChanges();

private:
    struct Shown {
        std::string key;
        GeoPaintSurfaceDecodedPtr decoded;
        GeoDetailConstPtr output;
        bool outputTriangulated = false;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool shownSurface(const GeoPaintSurfaceState& state,
                      Shown* shown,
                      std::string* error) const;
    static std::string stashKey(const std::string& stash);
    bool fileKey(const std::string& path,
                 std::string* expanded,
                 std::string* key,
                 std::string* error) const;
    static bool decodeSurface(const GeoDetail& stored,
                              const std::string& source,
                              GeoPaintSurfaceDecodedPtr* decoded,
                              std::string* error);
    std::string expandPath(const std::string& path) const;
    std::string defaultFilePath(std::string* error) const;
    void pushEdit(const GeoPaintSurfaceState& after,
                  const std::string& text,
                  const GeoPaintSurfaceDecodedPtr& beforeDecoded = GeoPaintSurfaceDecodedPtr(),
                  const GeoPaintSurfaceDecodedPtr& afterDecoded = GeoPaintSurfaceDecodedPtr());
    std::string unusedFilePath(const std::string& path) const;

    KnobButtonWPtr _resetAllChanges;
    KnobDoubleWPtr _radius;
    KnobIntWPtr _resolution;
    KnobDoubleWPtr _projectionCenter;
    KnobDoubleWPtr _projectionDirection;
    KnobColorWPtr _paintColor;
    KnobColorWPtr _eraseColor;
    KnobDoubleWPtr _opacity;
    KnobOutputFileWPtr _geometryFile;
    KnobButtonWPtr _moveStashToNewFile;
    KnobButtonWPtr _loadStashFromFile;
    KnobStringWPtr _stash;
    KnobBoolWPtr _triangulate;

    mutable std::mutex _lock;
    mutable Shown _shown;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPaintSurface_h
