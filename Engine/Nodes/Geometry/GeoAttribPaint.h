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

#ifndef Engine_Nodes_Geometry_GeoAttribPaint_h
#define Engine_Nodes_Geometry_GeoAttribPaint_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintOps.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBPAINT "GeoAttribPaint"

#define kGeoAttribPaintParamGroup "group"
#define kGeoAttribPaintParamDisplayGroup "displayGroup"
#define kGeoAttribPaintParamPaintOnDisplayedNode "paintOnDisplayedNode"
#define kGeoAttribPaintParamAttribute "attribute"
#define kGeoAttribPaintParamResetAllChanges "resetAllChanges"
#define kGeoAttribPaintParamLeftButtonOperation "leftButtonOperation"
#define kGeoAttribPaintParamShiftLeftButtonOperation "shiftLeftButtonOperation"
#define kGeoAttribPaintParamCtrlLeftButtonOperation "ctrlLeftButtonOperation"
#define kGeoAttribPaintParamMiddleButtonOperation "middleButtonOperation"
#define kGeoAttribPaintParamShiftMiddleButtonOperation "shiftMiddleButtonOperation"
#define kGeoAttribPaintParamCtrlMiddleButtonOperation "ctrlMiddleButtonOperation"
#define kGeoAttribPaintParamPaintMode "paintMode"
#define kGeoAttribPaintParamShape "shape"
#define kGeoAttribPaintParamForegroundColor "foregroundColor"
#define kGeoAttribPaintParamBackgroundColor "backgroundColor"
#define kGeoAttribPaintParamForegroundFloat "foregroundFloat"
#define kGeoAttribPaintParamBackgroundFloat "backgroundFloat"
#define kGeoAttribPaintParamForegroundInteger "foregroundInteger"
#define kGeoAttribPaintParamBackgroundInteger "backgroundInteger"
#define kGeoAttribPaintParamRadius "radius"
#define kGeoAttribPaintParamSpraySize "spraySize"
#define kGeoAttribPaintParamOpacity "opacity"
#define kGeoAttribPaintParamSoftEdge "softEdge"
#define kGeoAttribPaintParamConnectedOnly "connectedOnly"
#define kGeoAttribPaintParamFrontFaceOnly "frontFaceOnly"
#define kGeoAttribPaintParamVisibleOnly "visibleOnly"
#define kGeoAttribPaintParamVisibilityBias "visibilityBias"
#define kGeoAttribPaintParamOpacityPressure "opacityPressure"
#define kGeoAttribPaintParamRadiusPressure "radiusPressure"
#define kGeoAttribPaintParamShowBrushPath "showBrushPath"
#define kGeoAttribPaintParamAttributes "attributes"
#define kGeoAttribPaintParamResetAttribute "resetAttribute"
#define kGeoAttribPaintParamEnableMirroring "enableMirroring"
#define kGeoAttribPaintParamOrigin "origin"
#define kGeoAttribPaintParamDirection "direction"
#define kGeoAttribPaintParamRecacheMethod "recacheMethod"
#define kGeoAttribPaintParamRecacheStrokes "recacheStrokes"
#define kGeoAttribPaintParamSavePointCacheToProject "savePointCacheToProject"
#define kGeoAttribPaintParamBypassPointCache "bypassPointCache"
#define kGeoAttribPaintParamUpdatePointCacheOnStroke "updatePointCacheOnStroke"
#define kGeoAttribPaintParamClearStrokeHistory "clearStrokeHistory"
#define kGeoAttribPaintParamStrokesFile "strokesFile"
#define kGeoAttribPaintParamBakedGeometryFile "bakedGeometryFile"
#define kGeoAttribPaintParamMoveStrokesToFile "moveStrokesToFile"
#define kGeoAttribPaintParamLoadStrokesFromFile "loadStrokesFromFile"
#define kGeoAttribPaintParamMoveBakedGeometryToFile "moveBakedGeometryToFile"
#define kGeoAttribPaintParamLoadBakedGeometryFromFile "loadBakedGeometryFromFile"
#define kGeoAttribPaintParamStrokeGeometry "strokeGeometry"
#define kGeoAttribPaintParamBakedGeometry "bakedGeometry"
#define kGeoAttribPaintParamActiveStroke "activeStroke"

NATRON_NAMESPACE_ENTER

class GeoAttribPaintInteract;
struct GeoPaintMesh;

// One row of the Attributes table.
struct GeoAttribPaintAttribute {
    std::string name;
    GeoPaintAttribTypeEnum type = eGeoPaintAttribColor;

    bool operator==(const GeoAttribPaintAttribute& other) const = default;
};

/**
 * @brief Paints point attributes with a brush in the 3D view.
 *
 * Strokes are recorded (strokeGeometry) and played onto a point cache of one paint layer per
 * attribute, which the node keeps in memory (an LRU over point count and stroke set) and in
 * bakedGeometry. A cache made for another point count, or for no saved cache, is rebuilt by
 * replaying every stroke with Recache Method. The open stroke (activeStroke) is painted on top,
 * stamping only the samples added since the last cook.
 **/
class GeoAttribPaint
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBPAINT,
        .label = "GeoAttribPaint",
        .description = "Paint point attributes with a brush in the 3D view. List the attributes in the Attributes "
                       "table, open this node's panel and paint the geometry it shows. Strokes are recorded and "
                       "replayed onto a point cache, which is rebuilt when the input's point count changes.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribPaint.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribPaintParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribPaint(node);
    }

    explicit GeoAttribPaint(NodePtr node);
    virtual ~GeoAttribPaint();

    /**
     * @brief The input and its paint mesh, as the last cook saw them. Immutable and shared, so the
     * interact reads it from the main thread while a cook replaces it.
     **/
    struct PaintContext {
        GeoDetailConstPtr input;
        std::shared_ptr<const GeoPaintMesh> mesh;
        U64 inputHash = 0;
        // The node's output of that cook, null until it succeeded.
        GeoDetailConstPtr output;
    };

    // Null until a cook built one.
    std::shared_ptr<const PaintContext> getPaintContext() const WARN_UNUSED_RETURN;

    /**
     * @brief The rows of an Attributes table, checked: each a known type and a name that is a
     * valid identifier other than P, unique. False with @p error naming the first bad row.
     **/
    static bool parseAttributes(const std::list<std::vector<std::string>>& rows,
                                std::vector<GeoAttribPaintAttribute>* attributes,
                                std::string* error) WARN_UNUSED_RETURN;

    // The table's type id ("color", "float", "integer") of type.
    static const char* attribTypeId(GeoPaintAttribTypeEnum type);

    enum ReplayResultEnum {
        eReplayOK = 0,
        eReplayAborted,
        eReplayFailed,
    };

    /**
     * @brief Plays strokes [begin, end) onto @p cache over @p input, whose paint mesh is @p mesh:
     * each sample is placed with @p method (geoPaintPlaceSample), stamped (with its mirror pass in
     * a second application) and applied to the layer of its attribute, which is created or
     * re-created at @p input's point count. Strokes whose attribute is not one of @p attributes,
     * or has another type there, are skipped. @p skippedSamples counts the samples the method
     * could not place. Leaves the cache's strokesHash alone. eReplayAborted as soon as
     * @p aborted answers true, the cache partly painted.
     **/
    static ReplayResultEnum replayStrokes(const GeoDetail& input,
                                          const GeoPaintMesh& mesh,
                                          const std::vector<GeoAttribPaintAttribute>& attributes,
                                          const std::vector<GeoPaintStroke>& strokes,
                                          std::size_t begin,
                                          std::size_t end,
                                          GeoPaintRecacheEnum method,
                                          GeoPaintCache* cache,
                                          int* skippedSamples,
                                          const std::function<bool()>& aborted,
                                          std::string* error) WARN_UNUSED_RETURN;

    // The strokes replayed by cooks so far.
    std::uint64_t getReplayedStrokeCount() const WARN_UNUSED_RETURN
    {
        return _replayedStrokes.load();
    }

    /**
     * @brief Writes the bakedGeometry text a cook queued, if any. Main thread; also run from the
     * event loop after each cook that queued one.
     **/
    void applyPendingCacheWrite();

    /**
     * @brief The buttons of the Recache page, as their knobs run them. Main thread. False with
     * @p error set (and nothing changed) on failure; the buttons show it in a dialog.
     **/
    bool moveStrokesToFile(std::string* error) WARN_UNUSED_RETURN;
    bool loadStrokesFromFile(std::string* error) WARN_UNUSED_RETURN;
    bool moveBakedGeometryToFile(std::string* error) WARN_UNUSED_RETURN;
    bool loadBakedGeometryFromFile(std::string* error) WARN_UNUSED_RETURN;

    // The cache as the bakedGeometry knob stores it, with its stroke count.
    static bool encodeCache(const GeoPaintCache& cache,
                            std::size_t strokeCount,
                            std::string* encoded,
                            std::string* error) WARN_UNUSED_RETURN;
    static bool decodeCache(const std::string& encoded,
                            GeoPaintCache* cache,
                            std::size_t* strokeCount,
                            std::string* error) WARN_UNUSED_RETURN;

    // The attributes the table lists, checked; false with error for a bad table.
    bool getAttributes(std::vector<GeoAttribPaintAttribute>* attributes,
                       std::string* error) const WARN_UNUSED_RETURN;

    // The paint interact the 3D view drives. Main thread.
    GeoAttribPaintInteract* getInteract();

    /**
     * @brief While active, the viewer shows the Attribute in point Cd (see getViewerDisplayDetail()).
     * Main thread.
     **/
    void setVisualizationActive(bool active);
    bool isVisualizationActive() const WARN_UNUSED_RETURN
    {
        return _visualize.load();
    }

    /**
     * @brief @p output with point Cd showing @p attribute: a float as grey, a colour as itself, an
     * integer as a stable colour per value. With @p displayGroup, points @p group does not select
     * are red. Vertex and primitive Cd are dropped. @p output itself when it lacks the attribute.
     **/
    static GeoDetailConstPtr visualize(const GeoDetailConstPtr& output,
                                       const std::string& attribute,
                                       bool displayGroup,
                                       const std::string& group);

    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getViewerDisplayRevision() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The knobs the interact reads and writes.
    KnobStringPtr getStrokeGeometryKnob() const WARN_UNUSED_RETURN;
    KnobStringPtr getActiveStrokeKnob() const WARN_UNUSED_RETURN;

    // Writes a stroke set to strokeGeometry and clears activeStroke, without undo. Main thread.
    void commitStrokes(const std::string& strokes);

private:
    friend class GeoAttribPaintInteract;

    struct CacheEntry {
        std::shared_ptr<const GeoPaintCache> cache;
        std::size_t strokeCount = 0;
    };

    struct ActiveStencil {
        U64 inputHash = 0;
        GeoPaintStroke stroke;
        std::vector<float> weights;
        std::vector<float> mirrorWeights;
    };

    struct StrokeSet {
        U64 hash = 0;
        std::shared_ptr<const std::vector<GeoPaintStroke>> strokes;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    StatusEnum cook(const GeoRenderActionArgs& args,
                    GeoDetailConstPtr* outputDetail,
                    std::string* errorMessage,
                    std::vector<std::string>* warnings);

    std::list<std::vector<std::string>> readTable(const std::string& value) const;
    void refreshAttributeChoice();
    void onAttributesTableChanged();
    bool readStrokes(const std::string& text,
                     StrokeSet* out,
                     std::string* error) const;
    bool currentStrokes(StrokeSet* out,
                        std::string* error) const;
    bool currentCommittedCache(CacheEntry* out) const;
    // Whether entry's cache holds the result of the first entry.strokeCount strokes.
    static bool coversPrefix(const CacheEntry& entry,
                             const std::vector<GeoPaintStroke>& strokes);
    // Sets the strokes and makes cache, keyed as the result of their first covered, the committed one.
    void rewriteCommitted(const std::vector<GeoPaintStroke>& strokes,
                          const std::shared_ptr<const GeoPaintCache>& cache,
                          std::size_t covered,
                          bool clearActive,
                          bool undoable);
    // Writes the entry to bakedGeometry now. Main thread.
    void writeBaked(const CacheEntry& entry,
                    bool undoable);
    void setHidden(const KnobStringPtr& knob,
                   const std::string& value,
                   bool undoable);
    // Caller holds _lock.
    void insertLru(const std::shared_ptr<const GeoPaintCache>& cache,
                   std::size_t strokeCount);
    // Encodes the entry, or clears bakedGeometry for a null cache, from the main thread later.
    void queueCacheWrite(const CacheEntry& entry);
    void requestRecache();
    void resetAllChanges();
    void resetAttribute();
    void clearStrokeHistory();
    void bumpDisplayRevision();
    std::string defaultFilePath(const char* suffix,
                                std::string* error) const;
    std::string expandPath(const std::string& path) const;
    bool readFileDetail(const std::string& path,
                        std::shared_ptr<const GeoDetail>* detail,
                        std::string* error) const;
    bool currentBaked(CacheEntry* out,
                      std::string* error) const;
    bool isPainted(const std::string& name) const;
    void runFileButton(bool (GeoAttribPaint::*action)(std::string*),
                       const char* title);

    GeoGroupKnobs _group;
    KnobBoolWPtr _displayGroup;
    KnobBoolWPtr _paintOnDisplayedNode;
    KnobChoiceWPtr _attribute;
    KnobButtonWPtr _resetAllChanges;
    KnobRowTableWPtr _attributes;
    KnobButtonWPtr _resetAttribute;
    KnobChoiceWPtr _recacheMethod;
    KnobButtonWPtr _recacheStrokes;
    KnobBoolWPtr _savePointCache;
    KnobBoolWPtr _bypassPointCache;
    KnobBoolWPtr _updatePointCache;
    KnobButtonWPtr _clearStrokeHistory;
    KnobOutputFileWPtr _strokesFile;
    KnobOutputFileWPtr _bakedGeometryFile;
    KnobButtonWPtr _moveStrokesToFile;
    KnobButtonWPtr _loadStrokesFromFile;
    KnobButtonWPtr _moveBakedGeometryToFile;
    KnobButtonWPtr _loadBakedGeometryFromFile;
    KnobStringWPtr _strokeGeometry;
    KnobStringWPtr _bakedGeometry;
    KnobStringWPtr _activeStroke;

    mutable std::mutex _lock;
    std::shared_ptr<const PaintContext> _context;
    std::list<std::pair<std::pair<GeoIndex, U64>, CacheEntry>> _lru;
    // The committed cache of the last cook, with the hash of the strokes it holds.
    CacheEntry _committed;
    // The cache bakedGeometry holds or is about to hold.
    mutable std::shared_ptr<const GeoPaintCache> _persisted;
    std::optional<std::string> _pendingBaked;
    mutable StrokeSet _strokesMemo;
    mutable std::pair<U64, CacheEntry> _bakedMemo;
    std::shared_ptr<ActiveStencil> _active;
    // Per file path, its size and time stamp key and the detail read from it.
    mutable std::map<std::string, std::pair<U64, std::shared_ptr<const GeoDetail>>> _fileMemo;

    std::atomic<std::uint64_t> _recacheGeneration { 0 };
    std::atomic<bool> _forceReplay { false };
    std::atomic<std::uint64_t> _replayedStrokes { 0 };

    std::list<std::vector<std::string>> _lastTable;
    std::string _tableWarning;
    bool _editingTable = false;

    std::atomic<bool> _visualize { false };
    std::atomic<U64> _displayRevision { 0 };
    mutable std::mutex _displayLock;
    mutable GeoDetailConstPtr _displaySource;
    mutable std::string _displayKey;
    mutable GeoDetailConstPtr _displayResult;

    std::unique_ptr<GeoAttribPaintInteract> _interact;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPaint_h
