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

#ifndef Gui_GeoDisplay_h
#define Gui_GeoDisplay_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/ViewerMarkers.h"
#include "Engine/ViewerVisualisers.h"
#include "Gui/SceneStageEditor.h"

class QPainter;
class QPointF;

NATRON_NAMESPACE_ENTER

// A group of the shown detail drawn in its own colour: points as markers, edges and primitives as lines.
struct GeoHighlightGroup {
    GeoComponentEnum type = eGeoComponentPoints;
    std::string name;
    std::array<float, 3> colour = { 1.f, 0.4f, 0.1f };

    bool operator==(const GeoHighlightGroup&) const = default;
};

struct GeoDisplayOptions {
    ViewerMarkerOptions markers;
    std::vector<GeoHighlightGroup> highlightGroups;
    // How far the isosurface an SDF is shown as merges polygons on flat parts, 0 to 1.
    double sdfAdaptivity = kGeoVDBDisplayAdaptivity;
    std::vector<GeoVisualiser> visualisers;
    bool showVisualisers = true;

    bool operator==(const GeoDisplayOptions&) const = default;
};

// What painting the surfaces with the first active Colour visualiser found, for the panel that edits it.
struct GeoVisualiserPaint {
    // The visualiser painted, empty when none paints.
    std::optional<GeoVisualiser> visualiser;
    // The range its colours were mapped with, when it is ramped.
    bool hasRange = false;
    double rangeMin = 0.;
    double rangeMax = 1.;
    // Why it painted nothing, empty when it painted.
    std::string error;

    bool operator==(const GeoVisualiserPaint&) const = default;
};

// What a paint of the labels drew, for scripts to check.
struct GeoLabelPaint {
    struct Label {
        std::string kind;
        QString text;
        double x = 0.;
        double y = 0.;
    };

    int painted = 0;
    // How many labels of each kind were painted.
    std::map<std::string, int> kinds;
    // The tallest label's line height, in logical pixels.
    int height = 0;
    // Filled only when set beforehand, as the labels of a dense view are many.
    bool keepLabels = false;
    std::vector<Label> labels;
};

// A guide prim as last authored.
struct GeoGuideSummary {
    int count = 0;
    float width = 0.f;
    // Bumped each time the guide's points are authored again, and not when its width alone changes.
    U64 version = 0;
};

// One volume's isosurface as GeoDisplay::probeSdfSurfaces() reads it back.
struct GeoSdfSurfaceProbe {
    // A mesh's arrays, summarised; indices are checked against the points of the mesh they index.
    struct Arrays {
        long long points = 0;
        long long normals = 0;
        long long faces = 0;
        long long indices = 0;
        long long countSum = 0;
        // Indices below 0 or not below their mesh's point count, and faces of fewer than 3 vertices.
        long long badIndices = 0;
        long long badFaces = 0;
        bool hasBounds = false;
        GeoBounds bounds;
        // FNV-1a over the bytes of the points, counts and indices; 0 where not computed.
        U64 pointsDigest = 0;
        U64 countsDigest = 0;
        U64 indicesDigest = 0;
    };

    std::string path;
    bool ready = false;
    int grids = 0;
    double voxelSize = 0.;
    long long activeVoxels = 0;
    double adaptivity = 0.;
    // Whether the mesher's cache holds a mesh for every grid now; mesher and surfaceArrays sum them.
    bool cached = false;
    Arrays mesher;
    Arrays surfaceArrays;
    // The meshes last authored for the volume.
    Arrays authored;
    // What the overlay prim, or the guide layer's over, serves.
    bool served = false;
    Arrays servedArrays;
    // How many times the overlay prim's arrays were replaced, and that count as of the renderer's
    // last read of its points and of its topology, 0 until it reads the source serving them now;
    // all 0 for an over in the guide layer.
    U64 servedVersion = 0;
    U64 pointsReadVersion = 0;
    U64 topologyReadVersion = 0;
    // geoSdfToPolygons() of the grids at the same adaptivity, summed, when asked for.
    bool referenceMeshed = false;
    std::string referenceError;
    long long referencePoints = 0;
    long long referencePolygons = 0;
    bool referenceHasBounds = false;
    GeoBounds referenceBounds;
};

/**
 * @brief What a 3D view shows of the geometry it views besides the geometry: point and vertex
 * markers, point and primitive normals, hulls, tinted back faces, a highlighted group and the
 * bounds of packed USD primitives, as guide-purpose prims, and numbers, uvs and positions painted
 * over the frame. The guide prims go to the overlay of the scene index the geometry is served
 * from, or, with none, to a layer of their own stacked over the payload.
 *
 * Each element takes the marker settings of its category: Selected for the selected components,
 * Displayed for the rest. When the two differ, a guide is split into a prim for each, so that each
 * is drawn at its own size.
 *
 * While visualisers are shown, each active Marker visualiser draws the displayed detail's attribute
 * on its elements, at a point's position, a vertex's point or a primitive's centre. A Vector one is
 * a guide prim of a segment per element, as long as the value times the Displayed category's
 * vector scale and named Visualiser<n>Vectors; a Text one paints labels of the kind "visualiser",
 * kept to the elements its visibility mode allows. A missing or non-numeric attribute draws
 * nothing.
 *
 * In the same layer, a volume whose grids include a level set and no fog volume is shown as the
 * zero isosurface of its level sets: an over of the volume's prim retypes it as a mesh, so it is
 * lit, shaded and picked as the VDB primitives it was made from. The view alone shows it so; a
 * render of the stage gets the volume. Isosurfaces are meshed off the syncing thread and cached
 * by grid content and adaptivity; until a volume's are ready, its bounding box is drawn as a
 * guide, over the isosurface shown before if there was one.
 *
 * The geometry itself it serves from the scene index the view hands it, or, with none, from the
 * viewer's natrongeo layer stacked under the guides.
 *
 * The stage editing runs in the view's syncs; the options, labels and picks are for the main
 * thread.
 **/
class GeoDisplay
    : public SceneStageEditor {
public:
    GeoDisplay();
    ~GeoDisplay() override;

    GeoDisplay(const GeoDisplay&) = delete;
    GeoDisplay& operator=(const GeoDisplay&) = delete;

    // True if the options differ from those in force.
    bool setOptions(const GeoDisplayOptions& options);

    GeoDisplayOptions getOptions() const;

    ScenePayload stagedPayload(const ScenePayload& payload,
                               std::string* error) override;

    void prepareEdits() override;

    void prepareSharedEdits(const SceneStage& stage) override;

    bool editStage(SceneStage& stage,
                   bool* renderChanged) override;

    // The geometry, when it goes to a scene index: what editStage() would edit of it otherwise.
    bool editSceneIndex(SceneStage& stage,
                        bool* renderChanged) override;

    void finishEdits() override;

    bool hasPendingEdits() const override;

    bool setTimeCode(double timeCode) override;

    bool showsGuidePurpose() const override;

    void setGeometrySceneIndex(GeoSceneIndex* sceneIndex) override;

    std::shared_ptr<const SceneOverlayLines> overlayLines() const override;

    bool getStagedFrame(int* frame,
                        std::uint64_t* stagedAtNs) const override;

    /**
     * @brief Paints the labels turned on that land in view, over a widget of @p width by @p height
     * logical pixels drawn with @p viewProjection, a row-major matrix taking a world-space row
     * vector to clip space. At most a fixed number of labels per paint, of every kind together,
     * from the parts of the geometry in view, and a bounded number of anchors looked at to find
     * them; nothing hides a label behind geometry. Returns how many it painted.
     *
     * The view is also what markers shown near the pointer are measured in.
     **/
    int paintLabels(QPainter& painter,
                    const double viewProjection[16],
                    int width,
                    int height,
                    GeoLabelPaint* paint = nullptr) const;

    /**
     * @brief Paints the labels turned on of the viewed geometry laid out by its uv attribute
     * @p uvAttribute rather than in 3D, for the UV view: point numbers, positions and uvs at the
     * corner uvs, vertex numbers nudged toward their face's uv centre and primitive numbers at
     * it. @p uvToClip is a row-major matrix taking a (u, v, 0) row vector to clip space over a
     * widget of @p width by @p height logical pixels. Takes the 3D view's marker settings,
     * colours and label budget; labels shown near the pointer are measured from @p pointer, in
     * logical pixels, and hidden when it is null. Returns how many it painted.
     **/
    int paintUVLabels(QPainter& painter,
                      const std::string& uvAttribute,
                      const double uvToClip[16],
                      int width,
                      int height,
                      const QPointF* pointer,
                      GeoLabelPaint* paint = nullptr) const;

    /**
     * @brief Called on a pool thread when the UV view's labels are collected, which the next
     * paintUVLabels() paints; until then it paints none, or those of the same geometry before a
     * selection or marker change. Clearing it waits for a call in progress.
     **/
    void setUVLabelListener(const std::function<void()>& listener);

    /** @brief Whether a label turned on is shown near the pointer only, so a pointer move repaints. */
    bool labelsNearPointer() const;

    /**
     * @brief The pointer's position over the view in logical pixels, or that it left the view.
     * True if a marker shown near the pointer is on, so the view needs painting.
     **/
    bool setPointer(bool inside,
                    double x,
                    double y);

    /**
     * @brief The world size of one logical pixel of the view at the depth it turns about: the
     * camera's distance to its pivot for a perspective view, the view's height for an
     * orthographic one. Markers are sized in pixels from it. True if it moved enough that the
     * guides' widths are owed a resize, which the next sync makes without authoring their points
     * again.
     **/
    bool setViewScale(double worldPerPixel);

    // The point markers' diameter in logical pixels at the view scale last set; false while no
    // view scale is set or no point marker is drawn.
    bool getMarkerPixels(double* pixels) const;

    /**
     * @brief Whether the guides shown near the pointer are owed a rebuild for the pointer or view
     * the last paint saw, which the view's next sync makes.
     **/
    bool nearPointerEditOwed() const;

    // The guide prims last authored, by prim name.
    std::map<std::string, GeoGuideSummary> getGuideSummary() const;

    /**
     * @brief Display-only geometry nodes give the view, each under the name of the node it is
     * from: drawn as guide-purpose prims, in world space, in a layer of its own stacked over the
     * payload, and never part of anything a render of the stage sees. Over a stage that is not
     * viewer geometry, the stage's own guides show while any node guide does. Empty for none. True if
     * that changes what the next sync authors; whether the layer is staged at all can change
     * too, which only a sync of the payload brings, see hasNodeGuideLayer().
     **/
    bool setNodeGuides(std::vector<std::pair<std::string, GeoDetailConstPtr>> guides);

    // Whether the last staged payload holds the layer setNodeGuides() authors.
    bool hasNodeGuideLayer() const;

    // The identifier of the layer setNodeGuides() authors, empty before the first is staged.
    std::string getNodeGuideLayerIdentifier() const;

    // How many syncs brought the viewed geometry's layers to a new detail in place.
    U64 getRefreshCount() const;

    // How many details editStage() collected the viewed geometry's labels from, which it does only for a label shown.
    U64 getLabelCollectCount() const;

    // How many details prepareEdits() collected shown labels from ahead of the edit that takes them.
    U64 getPreparedLabelCollectCount() const;

    /**
     * @brief The prims those in-place edits rebuilt rather than edited: the geometry layer's prims
     * they resynced, and the guide prims they added or removed. A point edit rebuilds none.
     **/
    U64 getRefreshRebuildCount() const;

    /**
     * @brief The guide and isosurface prims those in-place edits gave a new source at the path
     * they were served at, which the renderer reads again in full; not rebuilds, as the prim stays.
     **/
    U64 getRefreshReaddCount() const;

    // The point count of the detail the last sync showed, from either path; -1 for none.
    long long getShownPointCount() const;

    // The frame the viewed geometry last synced was evaluated at; false before any.
    bool getRefreshFrame(int* frame) const;

    /**
     * @brief The displayColor the first active Colour visualiser paints the shown mesh, curves and
     * points prims with while visualisers are shown, as of the last sync; null when none paints,
     * or its attribute is missing. Remade only when the geometry, the scene index serving it or
     * that visualiser changes.
     **/
    std::shared_ptr<const SceneDisplayOverrides> displayOverrides() const override;

    // What the last surface paint found; its visualiser is empty when none paints.
    GeoVisualiserPaint surfacePaint() const;

    // Whether any geometry has been synced since the view last showed none.
    bool hasGeometry() const;

    // Whether the last sync stacked the viewer's natrongeo layer rather than leaving the geometry to
    // the scene index. Any thread.
    bool stagesGeometryLayer() const;

    // Collected again each time the convert the scene index serves changes, their boxes read
    // after, off the syncing thread.
    std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> servedVolumes() const override;

    /**
     * @brief Called on a reading thread when served volumes' boxes land, which servedVolumes()
     * then holds. Clearing it waits for a call in progress.
     **/
    void setServedVolumeListener(const std::function<void()>& listener);

    // Blocks until no box of a served volume is queued or being read.
    void waitServedVolumeBoxes();

    // The volumes the last sync showed as an isosurface, and those still waiting for theirs.
    int getSdfSurfaceCount() const;
    int getSdfPendingCount() const;

    /**
     * @brief For tests: whether syncs keep what probeSdfSurfaces() reads; off, as made, they keep
     * nothing. True when this turns it on, after which the next sync collects it.
     **/
    bool setSdfProbing(bool probing);

    // Whether probing was turned on and no sync has collected what probeSdfSurfaces() reads since.
    bool isSdfProbeOwed() const;

    /**
     * @brief For tests: each volume the last sync showed as an isosurface, read back at every
     * stage between its grids and what the renderer is served, while setSdfProbing() is on.
     * Leaves the mesher's cache order as it was; with @p withReference
     * it also meshes each grid with geoSdfToPolygons() at the viewer's adaptivity, on the calling
     * thread.
     **/
    std::vector<GeoSdfSurfaceProbe> probeSdfSurfaces(bool withReference) const;

    // For tests: called on the syncing thread once the geometry layer is refreshed, before the
    // detail served is read back. Set only while no sync runs.
    void setLayerRefreshedHook(const std::function<void()>& hook);

    // For tests: called on the meshing thread as each isosurface mesh of a volume starts.
    void setSdfMesherStartHook(const std::function<void()>& hook);

    // The same for USD volumes of the stage whose fields are level sets.
    int getLevelSetSurfaceCount() const;
    int getLevelSetPendingCount() const;

    /**
     * @brief Called on a reading or meshing thread when an isosurface is ready, which the next
     * editStage() authors, or when a USD level set needs another editStage(). Clearing it waits
     * for a call in progress.
     **/
    void setMeshListener(const std::function<void()>& listener);

    // Whether @p primPath is a prim drawn from the template, which nothing picks.
    static bool isTemplatePath(const std::string& primPath);

    // The primitives the prim at @p primPath of the geometry last synced was made from.
    bool pickPrimitives(const std::string& primPath,
                        GeoViewerLayer::Pick* pick) const;

    /**
     * @brief What the view picks and the components it has picked: picking points marks every
     * point, and picked points and packed primitives get guides of their own. True if that
     * changes what the next sync authors.
     **/
    bool setComponentState(GeoComponentEnum mode,
                           const GeoComponentSelection& selection);

    /**
     * @brief Points a drag moves partly, as point numbers with the share of the move each takes,
     * drawn coloured from blue for little to the selection colour for all of it; empty for none.
     * True if that changes what the next sync authors.
     **/
    bool setFalloff(std::vector<std::pair<GeoIndex, float>> weights);

    /**
     * @brief The conversion of the geometry last synced when it is the only geometry viewed, which
     * components are picked from; null otherwise.
     **/
    std::shared_ptr<const GeoUsdConvert> componentConvert() const;

    /**
     * @brief Adds to @p selection what @p hits land on, of its type: points through the point
     * guides, the rest as GeoViewerLayer::mapComponentHits() maps them.
     **/
    void mapComponentHits(const std::vector<GeoViewerLayer::ComponentHit>& hits,
                          bool firstOnly,
                          GeoComponentSelection* selection) const;

private:
    // stagedPayload() for the viewer geometry and its display layer alone.
    ScenePayload stagedGeometryPayload(const ScenePayload& payload,
                                       std::string* error);

    bool editGeometry(SceneStage& stage,
                      bool* renderChanged);

    bool hasGeometryEdits() const;

    struct Implementation;

    const std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_GeoDisplay_h
