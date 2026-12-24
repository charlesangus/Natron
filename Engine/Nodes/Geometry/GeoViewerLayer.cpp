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

#include "GeoViewerLayer.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <utility>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Settings.h"

#include "Engine/Nodes/Geometry/GeoSdfData.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

std::atomic<U64> nextViewerLayerId(1);

// Past either bound, the frames held longest go first. Held frames sit outside the cache budget,
// so the bytes bound is what keeps animated heavy geometry from pinning memory.
const std::size_t kMaxHeldFrames = 64;

// A quarter of the geometry cache budget, read per check so a preference change applies at once.
// Without settings (no application) only the frame bound applies.
std::size_t
maxHeldBytes()
{
    if (!appPTR) {
        return std::numeric_limits<std::size_t>::max();
    }
    const SettingsPtr settings = appPTR->getCurrentSettings();
    if (!settings) {
        return std::numeric_limits<std::size_t>::max();
    }
    return std::size_t(settings->getMaximumGeoDetailCacheSize() / 4);
}

} // namespace

struct GeoViewerLayer::Slot {
    struct Held {
        GeoDetailConstPtr detail;
        NodeWPtr sourceNode;
        U64 sourceHash = 0;
        std::optional<Template> templateEntry;
        U64 order = 0;
        std::size_t bytes = 0;
    };

    std::mutex mutex;
    // Under mutex.
    GeoDetailConstPtr detail = std::make_shared<const GeoDetail>();
    NodeWPtr sourceNode;
    U64 sourceHash = 0;
    std::optional<Template> templateEntry;
    int frame = 0;
    bool hasFrame = false;
    std::map<int, Held> held;
    U64 nextOrder = 0;
    // Whether serve() or serveFrame() has set detail.
    bool served = false;
    // What the layer or readDetail() last read.
    int providedFrame = 0;
    bool hasProvidedFrame = false;
};

GeoViewerLayer::GeoViewerLayer(const std::string& consumer)
    : _key("geoviewer" + std::to_string(nextViewerLayerId.fetch_add(1)))
    , _consumer(consumer.empty() ? std::string("viewer") : consumer)
    , _identifier(GeoLayers::identifier(_key, std::string(), std::string(), _consumer))
    , _slot(std::make_shared<Slot>())
{
    const std::weak_ptr<Slot> weakSlot = _slot;
    GeoLayers::setProvider(_key, [weakSlot]() {
        const std::shared_ptr<Slot> slot = weakSlot.lock();
        if (!slot) {
            return GeoDetailConstPtr();
        }
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->providedFrame = slot->frame;
        slot->hasProvidedFrame = slot->hasFrame;

        return slot->detail; }, _consumer);
}

GeoViewerLayer::~GeoViewerLayer()
{
    GeoLayers::removeProvider(_key, _consumer);
}

const std::string&
GeoViewerLayer::getIdentifier() const
{
    return _identifier;
}

void
GeoViewerLayer::serve(const GeoDetailConstPtr& detail)
{
    std::lock_guard<std::mutex> lock(_slot->mutex);
    _slot->detail = detail ? detail : std::make_shared<const GeoDetail>();
    _slot->sourceNode.reset();
    _slot->sourceHash = 0;
    _slot->templateEntry.reset();
    _slot->hasFrame = false;
    _slot->held.clear();
    _slot->served = true;
}

void
GeoViewerLayer::serveFrame(const GeoDetailConstPtr& detail,
                           int frame,
                           bool sequential,
                           const NodeWPtr& sourceNode,
                           U64 sourceHash,
                           const std::optional<Template>& templateEntry)
{
    {
        std::lock_guard<std::mutex> lock(_slot->mutex);
        if (!sequential) {
            _slot->held.clear();
        }
        Slot::Held& held = _slot->held[frame];
        held.detail = detail ? detail : std::make_shared<const GeoDetail>();
        held.sourceNode = sourceNode;
        held.sourceHash = sourceHash;
        held.templateEntry = templateEntry;
        if (!_slot->served) {
            _slot->templateEntry = templateEntry;
            _slot->detail = held.detail;
            _slot->sourceNode = sourceNode;
            _slot->sourceHash = sourceHash;
            _slot->served = true;
        }
        held.order = _slot->nextOrder++;
        held.bytes = held.detail->getSizeInBytes();
        std::size_t total = 0;
        for (const auto& entry : _slot->held) {
            total += entry.second.bytes;
        }
        const std::size_t heldBytesCap = maxHeldBytes();
        // The frame just evaluated always stays, however large.
        while ((_slot->held.size() > 1) && ((_slot->held.size() > kMaxHeldFrames) || (total > heldBytesCap))) {
            auto oldest = _slot->held.end();
            for (auto it = _slot->held.begin(); it != _slot->held.end(); ++it) {
                if ((it->second.order != held.order) && ((oldest == _slot->held.end()) || (it->second.order < oldest->second.order))) {
                    oldest = it;
                }
            }
            total -= oldest->second.bytes;
            _slot->held.erase(oldest);
        }
    }
}

bool
GeoViewerLayer::showFrame(int frame)
{
    std::lock_guard<std::mutex> lock(_slot->mutex);
    const auto found = _slot->held.find(frame);
    if (found == _slot->held.end()) {
        return false;
    }
    const GeoDetailConstPtr detail = found->second.detail;
    const U64 shownOrder = found->second.order;
    _slot->sourceNode = found->second.sourceNode;
    _slot->sourceHash = found->second.sourceHash;
    const std::optional<Template> shownTemplate = found->second.templateEntry;
    const GeoDetailConstPtr previousTemplate = _slot->templateEntry ? _slot->templateEntry->detail : GeoDetailConstPtr();
    _slot->templateEntry = shownTemplate;
    _slot->held.erase(found);
    // Frames the timeline has passed are never shown by playback, so letting them sit would pin
    // them until the next non-sequential evaluation. The direction is read off the last frame shown.
    // Looping playback evaluates the frames past the wrap before the timeline gets there, and
    // they lie behind it in that direction: a frame evaluated after this one is ahead and stays.
    const bool backwards = _slot->hasFrame && (frame < _slot->frame);
    for (auto it = _slot->held.begin(); it != _slot->held.end();) {
        if ((it->second.order < shownOrder) && (backwards ? (it->first > frame) : (it->first < frame))) {
            it = _slot->held.erase(it);
        } else {
            ++it;
        }
    }
    const GeoDetailConstPtr shownTemplateDetail = shownTemplate ? shownTemplate->detail : GeoDetailConstPtr();
    const bool changed = (detail != _slot->detail) || (shownTemplateDetail != previousTemplate) || !_slot->hasFrame || (_slot->frame != frame);
    _slot->detail = detail;
    _slot->frame = frame;
    _slot->hasFrame = true;

    return changed;
}

bool
GeoViewerLayer::openLayer(ScenePayload* payload,
                          std::string* errorMessage)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_payload.isEmpty()) {
        if (!GeoLayers::registerPlugin(errorMessage)) {
            return false;
        }
        // No stage composes the layer before this payload exists, so opening it here races no
        // reader.
        TfErrorMark mark;
        const SdfLayerRefPtr layer = SdfLayer::FindOrOpen(_identifier);
        if (!layer) {
            if (errorMessage) {
                *errorMessage = "The viewer could not open its geometry layer " + _identifier;
            }
            mark.Clear();

            return false;
        }
        // The stack is the same at every frame, so a stage synced to it again edits nothing.
        _payload = SceneOps::appendLayer(ScenePayload(), layer, U64(std::hash<std::string>()(_identifier)));
    }
    if (payload) {
        *payload = _payload;
    }

    return true;
}

void
GeoViewerLayer::closeLayer()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _payload = ScenePayload();
}

bool
GeoViewerLayer::refreshLayer(bool* edited,
                             std::string* errorMessage)
{
    if (edited) {
        *edited = false;
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_payload.isEmpty()) {
            return true;
        }
    }

    return GeoLayers::refresh(_identifier, errorMessage, edited);
}

std::shared_ptr<const GeoUsdConvert>
GeoViewerLayer::layerConvert() const
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_payload.isEmpty()) {
            return std::shared_ptr<const GeoUsdConvert>();
        }
    }

    return geoLayerConvert(SdfLayer::Find(_identifier));
}

GeoDetailConstPtr
GeoViewerLayer::getDetail(NodeWPtr* sourceNode,
                          U64* sourceHash) const
{
    std::lock_guard<std::mutex> lock(_slot->mutex);
    if (sourceNode) {
        *sourceNode = _slot->sourceNode;
    }
    if (sourceHash) {
        *sourceHash = _slot->sourceHash;
    }

    return _slot->detail;
}

std::optional<GeoViewerLayer::Template>
GeoViewerLayer::getTemplate() const
{
    std::lock_guard<std::mutex> lock(_slot->mutex);

    return _slot->templateEntry;
}

GeoDetailConstPtr
GeoViewerLayer::readDetail(NodeWPtr* sourceNode)
{
    std::lock_guard<std::mutex> lock(_slot->mutex);
    if (sourceNode) {
        *sourceNode = _slot->sourceNode;
    }
    _slot->providedFrame = _slot->frame;
    _slot->hasProvidedFrame = _slot->hasFrame;

    return _slot->detail;
}

bool
GeoViewerLayer::getServedFrame(int* frame) const
{
    std::lock_guard<std::mutex> lock(_slot->mutex);
    if (frame) {
        *frame = _slot->providedFrame;
    }

    return _slot->hasProvidedFrame;
}

bool
GeoViewerLayer::pickPrimitives(const GeoUsdConvert& convert,
                               const std::string& primPath,
                               Pick* pick)
{
    if (primPath.empty() || !SdfPath::IsValidPathString(primPath) || !convert.detail()) {
        return false;
    }
    // A pick inside an instancer's prototypes lands below the prim the partition authors.
    for (SdfPath path = SdfPath(primPath).GetPrimPath(); !path.IsEmpty() && (path != SdfPath::AbsoluteRootPath()); path = path.GetParentPath()) {
        const int partition = convert.specPartition(path);
        if ((partition < 0) || (convert.partitionPath(std::size_t(partition)) != path)) {
            continue;
        }
        if (pick) {
            const GeoIndexMap& primitives = convert.detail()->primitiveMap();
            pick->primPath = path.GetString();
            pick->primitives.clear();
            for (std::size_t offset : convert.partitionPrimitives(std::size_t(partition))) {
                pick->primitives.push_back(primitives.indexFromOffset(GeoOffset(offset)));
            }
            std::sort(pick->primitives.begin(), pick->primitives.end());
        }

        return true;
    }

    return false;
}

bool
GeoViewerLayer::partitionBounds(const GeoUsdConvert& convert,
                                std::size_t partition,
                                GeoBounds* bounds)
{
    if (!convert.detail() || (partition >= convert.partitionCount())) {
        return false;
    }
    const GeoDetail& detail = *convert.detail();
    constexpr double inf = std::numeric_limits<double>::infinity();
    GeoBounds out;
    out.min = { inf, inf, inf };
    out.max = { -inf, -inf, -inf };
    bool any = false;
    const GeoIndexMap& points = detail.pointMap();
    const auto addPoint = [&](GeoOffset point, double pad) {
        if ((point < 0) || (point >= points.offsetSize()) || !points.isLive(point)) {
            return;
        }
        const std::array<double, 3> p = detail.pointPosition(point);
        for (int i = 0; i < 3; ++i) {
            out.min[i] = std::min(out.min[i], p[i] - pad);
            out.max[i] = std::max(out.max[i], p[i] + pad);
        }
        any = true;
    };
    // The served extent of a points prim pads each point by its own half width, as
    // UsdGeomPoints::ComputeExtent does, so one wide point does not widen the others.
    const std::vector<std::size_t>& loosePoints = convert.partitionPoints(partition);
    VtValue widths;
    if (convert.partitionKind(partition) == eGeoUsdPrimPoints) {
        convert.field(convert.partitionPath(partition).AppendProperty(UsdGeomTokens->widths), SdfFieldKeys->Default, &widths);
    }
    const GeoUsdPointPadding padding(widths, true, loosePoints.size());
    const GeoIndexMap& primitives = detail.primitiveMap();
    for (std::size_t offset : convert.partitionPrimitives(partition)) {
        const GeoOffset primitive = GeoOffset(offset);
        if ((primitive >= primitives.offsetSize()) || !primitives.isLive(primitive)) {
            continue;
        }
        const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
        if (geoPrimitiveIsPacked(type) || (type == eGeoPrimitiveVDB)) {
            const GeoBounds nested = (type == eGeoPrimitiveVDB) ? geoVDBBounds(detail, primitive) : geoPackedWorldBounds(detail, primitive);
            out = any ? geoUnionBounds(out, nested) : nested;
            any = true;
            continue;
        }
        const GeoVertexRange vertices = detail.primitiveVertices(primitive);
        for (GeoOffset vertex = vertices.start; vertex < vertices.start + vertices.count; ++vertex) {
            addPoint(detail.vertexPoint(vertex), 0.);
        }
    }
    for (std::size_t i = 0; i < loosePoints.size(); ++i) {
        addPoint(GeoOffset(loosePoints[i]), padding.isUniform() ? 0. : double(padding(i)));
    }
    if (!any) {
        return false;
    }
    if (padding.isUniform()) {
        const double pad = convert.partitionWidthPadding(partition);
        for (int i = 0; i < 3; ++i) {
            out.min[i] -= pad;
            out.max[i] += pad;
        }
    }
    if (bounds) {
        *bounds = out;
    }

    return true;
} // GeoViewerLayer::partitionBounds

bool
GeoViewerLayer::primBounds(const GeoUsdConvert& convert,
                           const std::string& primPath,
                           GeoBounds* bounds)
{
    if (primPath.empty() || !SdfPath::IsValidPathString(primPath) || !convert.detail()) {
        return false;
    }
    const SdfPath path = SdfPath(primPath).GetPrimPath();
    std::vector<std::size_t> partitions;
    for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
        const SdfPath& at = convert.partitionPath(partition);
        // An override sits at its packed USD source's path, anywhere in the hierarchy, so an
        // ancestor's selection would otherwise frame it alone instead of the ancestor.
        if ((convert.partitionKind(partition) == eGeoUsdPrimOverride) ? (at == path) : at.HasPrefix(path)) {
            partitions.push_back(partition);
        }
    }
    if (partitions.empty()) {
        for (SdfPath at = path.GetParentPath(); !at.IsEmpty() && (at != SdfPath::AbsoluteRootPath()); at = at.GetParentPath()) {
            const int partition = convert.specPartition(at);
            if ((partition >= 0) && (convert.partitionPath(std::size_t(partition)) == at)) {
                partitions.push_back(std::size_t(partition));
                break;
            }
        }
    }
    GeoBounds out;
    bool any = false;
    for (std::size_t partition : partitions) {
        GeoBounds b;
        if (partitionBounds(convert, partition, &b)) {
            out = any ? geoUnionBounds(out, b) : b;
            any = true;
        }
    }
    if (any && bounds) {
        *bounds = out;
    }

    return any;
} // GeoViewerLayer::primBounds

void
GeoComponentSelection::normalize()
{
    std::sort(elements.begin(), elements.end());
    elements.erase(std::unique(elements.begin(), elements.end()), elements.end());
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
}

namespace {

// The partition authoring exactly the prim at @p path, -1 for none.
int
partitionAt(const GeoUsdConvert& convert,
            const SdfPath& path)
{
    const int partition = convert.specPartition(path);

    return ((partition >= 0) && (convert.partitionPath(std::size_t(partition)) == path)) ? partition : -1;
}

int
partitionAt(const GeoUsdConvert& convert,
            const std::string& path)
{
    if (path.empty() || !SdfPath::IsValidPathString(path)) {
        return -1;
    }

    return partitionAt(convert, SdfPath(path));
}

// Where each face of a mesh partition starts in its face-vertex list, the total last. The renderer
// numbers a mesh's edges face by face, a face's first edge at its first face-vertex.
std::vector<std::size_t>
faceStarts(const GeoDetail& detail,
           const std::vector<std::size_t>& primitives)
{
    std::vector<std::size_t> starts;
    starts.reserve(primitives.size() + 1);
    std::size_t at = 0;
    for (std::size_t offset : primitives) {
        starts.push_back(at);
        at += std::size_t(std::max<GeoOffset>(0, detail.primitiveVertices(GeoOffset(offset)).count));
    }
    starts.push_back(at);

    return starts;
}

// The number of the packed primitive a hit on a whole prim lands on, kInvalidIndex for none.
GeoIndex
packedPrimitive(const GeoUsdConvert& convert,
                const GeoViewerLayer::ComponentHit& hit)
{
    const GeoIndexMap& primitives = convert.detail()->primitiveMap();
    // GeoSceneIndex serves a native instances partition as an instancer at the partition's path,
    // whose instance i is the partition's i-th primitive, just as a point instancer's is.
    for (const std::pair<std::string, int>& instancer : hit.instancers) {
        const int partition = partitionAt(convert, instancer.first);
        if (partition < 0) {
            continue;
        }
        const GeoUsdPrimKindEnum instancing = convert.partitionKind(std::size_t(partition));
        if ((instancing != eGeoUsdPrimInstancer) && (instancing != eGeoUsdPrimNativeInstances)) {
            continue;
        }
        const std::vector<std::size_t>& offsets = convert.partitionPrimitives(std::size_t(partition));
        if ((instancer.second >= 0) && (std::size_t(instancer.second) < offsets.size())) {
            return primitives.indexFromOffset(GeoOffset(offsets[std::size_t(instancer.second)]));
        }
    }
    // A native instance is the partition's child instance_<i>, made from its i-th primitive; a
    // packed USD primitive is an over on its source prim, whose descendants it draws.
    static const std::string kInstancePrefix = "instance_";
    std::vector<std::string> paths { hit.primPath };
    for (const std::pair<std::string, int>& instancer : hit.instancers) {
        paths.push_back(instancer.first);
    }
    for (const std::string& start : paths) {
        if (start.empty() || !SdfPath::IsValidPathString(start)) {
            continue;
        }
        SdfPath child;
        for (SdfPath path = SdfPath(start).GetPrimPath(); !path.IsEmpty() && (path != SdfPath::AbsoluteRootPath()); child = path, path = path.GetParentPath()) {
            const int partition = partitionAt(convert, path);
            if (partition < 0) {
                continue;
            }
            const GeoUsdPrimKindEnum kind = convert.partitionKind(std::size_t(partition));
            if (kind == eGeoUsdPrimOverride) {
                const std::vector<std::size_t>& offsets = convert.partitionPrimitives(std::size_t(partition));
                if (!offsets.empty()) {
                    return primitives.indexFromOffset(GeoOffset(offsets.front()));
                }
            } else if ((kind == eGeoUsdPrimNativeInstances) && !child.IsEmpty()) {
                const std::string& name = child.GetName();
                std::size_t instance = 0;
                if (name.compare(0, kInstancePrefix.size(), kInstancePrefix) == 0) {
                    const char* first = name.data() + kInstancePrefix.size();
                    const char* last = name.data() + name.size();
                    const std::from_chars_result parsed = std::from_chars(first, last, instance);
                    const std::vector<std::size_t>& offsets = convert.partitionPrimitives(std::size_t(partition));
                    if ((parsed.ec == std::errc()) && (parsed.ptr == last) && (instance < offsets.size())) {
                        return primitives.indexFromOffset(GeoOffset(offsets[instance]));
                    }
                }
            }
            break;
        }
    }

    return GeoIndexMap::kInvalidIndex;
}

} // namespace

void
GeoViewerLayer::mapComponentHits(const GeoUsdConvert& convert,
                                 const std::vector<ComponentHit>& hits,
                                 bool firstOnly,
                                 GeoComponentSelection* selection)
{
    if (!selection || !convert.detail()) {
        return;
    }
    const GeoDetail& detail = *convert.detail();
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& primitives = detail.primitiveMap();
    std::map<int, std::vector<std::size_t>> starts;
    for (const ComponentHit& hit : hits) {
        const std::size_t before = selection->elements.size() + selection->edges.size();
        const int partition = partitionAt(convert, hit.primPath);
        const GeoUsdPrimKindEnum kind = (partition >= 0) ? convert.partitionKind(std::size_t(partition)) : eGeoUsdPrimOverride;
        if (selection->type == eGeoComponentEdges) {
            if ((hit.index < 0) || (kind != eGeoUsdPrimMesh)) {
                continue;
            }
            const std::vector<std::size_t>& offsets = convert.partitionPrimitives(std::size_t(partition));
            std::vector<std::size_t>& faces = starts[partition];
            if (faces.empty()) {
                faces = faceStarts(detail, offsets);
            }
            const std::size_t edge = std::size_t(hit.index);
            if (edge >= faces.back()) {
                continue;
            }
            const std::size_t face = std::size_t(std::upper_bound(faces.begin(), faces.end(), edge) - faces.begin()) - 1;
            const GeoVertexRange vertices = detail.primitiveVertices(GeoOffset(offsets[face]));
            const GeoOffset local = GeoOffset(edge - faces[face]);
            const GeoOffset a = detail.vertexPoint(vertices.start + local);
            const GeoOffset b = detail.vertexPoint(vertices.start + ((local + 1) % vertices.count));
            const GeoIndex ia = points.indexFromOffset(a);
            const GeoIndex ib = points.indexFromOffset(b);
            if ((ia >= 0) && (ib >= 0) && (ia != ib)) {
                selection->edges.push_back(GeoEdge(ia, ib));
            }
        } else if (selection->type == eGeoComponentPrimitives) {
            if (hit.index >= 0) {
                if ((kind != eGeoUsdPrimMesh) && (kind != eGeoUsdPrimCurves) && (kind != eGeoUsdPrimBezierCurves) && (kind != eGeoUsdPrimBezierCurvesClosed)) {
                    continue;
                }
                const std::vector<std::size_t>& offsets = convert.partitionPrimitives(std::size_t(partition));
                if (std::size_t(hit.index) < offsets.size()) {
                    const GeoIndex primitive = primitives.indexFromOffset(GeoOffset(offsets[std::size_t(hit.index)]));
                    if (primitive >= 0) {
                        selection->elements.push_back(primitive);
                    }
                }
            } else {
                const GeoIndex primitive = packedPrimitive(convert, hit);
                if (primitive >= 0) {
                    selection->elements.push_back(primitive);
                }
            }
        }
        if (firstOnly && (selection->elements.size() + selection->edges.size() > before)) {
            break;
        }
    }
    selection->normalize();
} // GeoViewerLayer::mapComponentHits

std::vector<std::pair<std::string, std::vector<int>>>
GeoViewerLayer::componentHighlights(const GeoUsdConvert& convert,
                                    const GeoComponentSelection& selection)
{
    std::vector<std::pair<std::string, std::vector<int>>> highlights;
    if (!convert.detail() || selection.empty()) {
        return highlights;
    }
    const GeoDetail& detail = *convert.detail();
    if (selection.type == eGeoComponentPrimitives) {
        const GeoIndexMap& primitives = detail.primitiveMap();
        std::vector<char> selected(std::size_t(std::max<GeoOffset>(0, primitives.offsetSize())), 0);
        for (GeoIndex index : selection.elements) {
            const GeoOffset offset = primitives.offsetFromIndex(index);
            if ((offset >= 0) && (std::size_t(offset) < selected.size())) {
                selected[std::size_t(offset)] = 1;
            }
        }
        for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
            const GeoUsdPrimKindEnum kind = convert.partitionKind(partition);
            if ((kind != eGeoUsdPrimMesh) && (kind != eGeoUsdPrimCurves) && (kind != eGeoUsdPrimBezierCurves) && (kind != eGeoUsdPrimBezierCurvesClosed)) {
                continue;
            }
            std::vector<int> faces;
            const std::vector<std::size_t>& offsets = convert.partitionPrimitives(partition);
            for (std::size_t i = 0; i < offsets.size(); ++i) {
                if ((offsets[i] < selected.size()) && selected[offsets[i]]) {
                    faces.push_back(int(i));
                }
            }
            if (!faces.empty()) {
                highlights.emplace_back(convert.partitionPath(partition).GetString(), std::move(faces));
            }
        }
    } else if (selection.type == eGeoComponentEdges) {
        const GeoIndexMap& points = detail.pointMap();
        std::vector<GeoEdge> edges;
        edges.reserve(selection.edges.size());
        for (const GeoEdge& edge : selection.edges) {
            const GeoOffset a = points.offsetFromIndex(edge.p0);
            const GeoOffset b = points.offsetFromIndex(edge.p1);
            if ((a >= 0) && (b >= 0)) {
                edges.push_back(GeoEdge(a, b));
            }
        }
        std::sort(edges.begin(), edges.end());
        for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
            if (convert.partitionKind(partition) != eGeoUsdPrimMesh) {
                continue;
            }
            std::vector<int> indices;
            int edgeIndex = 0;
            for (std::size_t offset : convert.partitionPrimitives(partition)) {
                const GeoVertexRange vertices = detail.primitiveVertices(GeoOffset(offset));
                for (GeoOffset j = 0; j < vertices.count; ++j, ++edgeIndex) {
                    const GeoEdge edge(detail.vertexPoint(vertices.start + j), detail.vertexPoint(vertices.start + ((j + 1) % vertices.count)));
                    if (std::binary_search(edges.begin(), edges.end(), edge)) {
                        indices.push_back(edgeIndex);
                    }
                }
            }
            if (!indices.empty()) {
                highlights.emplace_back(convert.partitionPath(partition).GetString(), std::move(indices));
            }
        }
    }

    return highlights;
} // GeoViewerLayer::componentHighlights

NATRON_NAMESPACE_EXIT
