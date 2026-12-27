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

#include "GeoMerge.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <QThreadPool>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Loop/GeoForEachBench.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoAttribClassEnum kAllClasses[] = {
    eGeoAttribClassPoint,
    eGeoAttribClassVertex,
    eGeoAttribClassPrimitive,
    eGeoAttribClassDetail,
};

const char*
className(GeoAttribClassEnum cls)
{
    switch (cls) {
    case eGeoAttribClassPoint:
        return "point";
    case eGeoAttribClassVertex:
        return "vertex";
    case eGeoAttribClassPrimitive:
        return "primitive";
    case eGeoAttribClassDetail:
        return "detail";
    }

    return "";
}

// One merged attribute: its final description and the input whose default it carries.
struct MergedAttribute {
    GeoAttributeDesc desc;
    std::size_t defaultInput;
};

struct ClassUnion {
    std::vector<MergedAttribute> attributes;

    MergedAttribute* find(const std::string& name)
    {
        for (MergedAttribute& a : attributes) {
            if (a.desc.name == name) {
                return &a;
            }
        }

        return nullptr;
    }
};

std::vector<std::size_t>
sequence(std::size_t first,
         std::size_t count)
{
    std::vector<std::size_t> out(count);
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = first + i;
    }

    return out;
}

bool
compatible(const GeoAttribute& src,
           const GeoAttributeDesc& dst)
{
    return src.isArray() == dst.isArray && (src.storage() == eGeoStorageString) == (dst.storage == eGeoStorageString) && (src.storage() == eGeoStorageDict) == (dst.storage == eGeoStorageDict);
}

// Where the elements of one appended input went.
struct AppendedInput {
    std::vector<std::size_t> srcOffsets[3];
    std::size_t dstBegin[3] = { 0, 0, 0 };
    std::vector<GeoOffset> pointRemap;
    std::vector<GeoOffset> vertexRemap;
    std::vector<GeoOffset> primitiveRemap;
};

// Every appended input's destination, fixed before anything is written so that the topology
// arrays and the attribute values of different inputs can be filled concurrently.
struct MergeLayout {
    std::vector<AppendedInput> pieces;
    std::size_t base[3] = { 0, 0, 0 };
    std::size_t total[3] = { 0, 0, 0 };
    std::vector<std::size_t> begins[3];
    std::vector<GeoPrimitiveTypeEnum> types;
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
};

void
collectSourceOffsets(const GeoDetail& in,
                     AppendedInput& out)
{
    out.srcOffsets[eGeoAttribClassPoint] = geoLiveOffsets(in.pointMap());
    std::vector<std::size_t>& primitives = out.srcOffsets[eGeoAttribClassPrimitive];
    primitives = geoLiveOffsets(in.primitiveMap());
    std::vector<std::size_t>& vertices = out.srcOffsets[eGeoAttribClassVertex];
    for (std::size_t prim : primitives) {
        const GeoVertexRange range = in.primitiveVertices(GeoOffset(prim));
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            vertices.push_back(std::size_t(v));
        }
    }
}

void
layOutInput(const GeoDetail& in,
            AppendedInput& piece,
            MergeLayout& layout)
{
    const std::vector<std::size_t>& points = piece.srcOffsets[eGeoAttribClassPoint];
    const std::vector<std::size_t>& vertices = piece.srcOffsets[eGeoAttribClassVertex];
    const std::vector<std::size_t>& primitives = piece.srcOffsets[eGeoAttribClassPrimitive];

    piece.pointRemap.assign(std::size_t(in.pointMap().offsetSize()), -1);
    for (std::size_t i = 0; i < points.size(); ++i) {
        piece.pointRemap[points[i]] = GeoOffset(piece.dstBegin[eGeoAttribClassPoint] + i);
    }

    piece.vertexRemap.assign(std::size_t(in.vertexMap().offsetSize()), -1);
    const std::size_t vertexSlot = piece.dstBegin[eGeoAttribClassVertex] - layout.base[eGeoAttribClassVertex];
    for (std::size_t j = 0; j < vertices.size(); ++j) {
        piece.vertexRemap[vertices[j]] = GeoOffset(piece.dstBegin[eGeoAttribClassVertex] + j);
        layout.corners[vertexSlot + j] = piece.pointRemap[std::size_t(in.vertexPoint(GeoOffset(vertices[j])))];
    }

    piece.primitiveRemap.assign(std::size_t(in.primitiveMap().offsetSize()), -1);
    const std::size_t primitiveSlot = piece.dstBegin[eGeoAttribClassPrimitive] - layout.base[eGeoAttribClassPrimitive];
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        const GeoOffset prim = GeoOffset(primitives[i]);
        piece.primitiveRemap[primitives[i]] = GeoOffset(piece.dstBegin[eGeoAttribClassPrimitive] + i);
        layout.types[primitiveSlot + i] = in.primitiveType(prim);
        layout.counts[primitiveSlot + i] = std::int32_t(in.primitiveVertices(prim).count);
    }
}

void
appendLaidOutTopology(GeoDetailBuilder& builder,
                      const MergeLayout& layout)
{
    if (layout.total[eGeoAttribClassPoint] > 0) {
        const GeoOffset first = builder.appendPoints(GeoIndex(layout.total[eGeoAttribClassPoint]));
        if (std::size_t(first) != layout.base[eGeoAttribClassPoint]) {
            throw std::logic_error("GeoMerge: the appended points do not start where they were laid out");
        }
    }

    // Primitives go in runs of one type, so the appended ones keep the inputs' order.
    std::size_t i = 0;
    std::size_t vertexCursor = 0;
    while (i < layout.types.size()) {
        const GeoPrimitiveTypeEnum type = layout.types[i];
        const std::size_t runBegin = i;
        const std::size_t runVertexBegin = vertexCursor;
        for (; i < layout.types.size() && layout.types[i] == type; ++i) {
            vertexCursor += std::size_t(layout.counts[i]);
        }
        const GeoOffset first = builder.appendPrimitives(type,
                                                         std::span<const std::int32_t>(layout.counts.data() + runBegin, i - runBegin),
                                                         std::span<const GeoOffset>(layout.corners.data() + runVertexBegin, vertexCursor - runVertexBegin));
        if (std::size_t(first) != layout.base[eGeoAttribClassPrimitive] + runBegin) {
            throw std::logic_error("GeoMerge: the appended primitives do not start where they were laid out");
        }
    }
    if (std::size_t(builder.detail().vertexMap().offsetSize()) != layout.base[eGeoAttribClassVertex] + layout.total[eGeoAttribClassVertex]) {
        throw std::logic_error("GeoMerge: the appended vertices do not end where they were laid out");
    }
}

bool
isNumericStorage(GeoStorageEnum storage)
{
    return storage == eGeoStorageInt32 || storage == eGeoStorageInt64 || storage == eGeoStorageFloat32 || storage == eGeoStorageFloat64;
}

template <typename F>
void
visitNumeric(GeoStorageEnum storage,
             F&& f)
{
    switch (storage) {
    case eGeoStorageInt32:
        f(std::int32_t());
        break;
    case eGeoStorageInt64:
        f(std::int64_t());
        break;
    case eGeoStorageFloat32:
        f(float());
        break;
    case eGeoStorageFloat64:
        f(double());
        break;
    case eGeoStorageDict:
    case eGeoStorageString:
        break;
    }
}

// One merged point, vertex or primitive attribute and, per appended input, the attribute its
// values come from, or null for the merged default.
struct AttributeCopy {
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    GeoAttribute* dst = nullptr;
    const GeoAttribute* defaults = nullptr;
    std::vector<const GeoAttribute*> sources;
    // Plain numeric values are written page by page from several threads; strings, dicts and
    // arrays intern into per-attribute tables and pools, so one thread fills them in input order.
    bool paged = false;
};

struct CopyJob {
    std::size_t attribute;
    std::size_t pageBegin;
    std::size_t pageEnd;
};

// What geoFillWithDefaultOf() leaves in an element: the default converted like a copied value,
// or the destination's own default when the source default is not a plain number.
template <typename D>
std::array<D, GeoAttribute::kMaxTupleSize>
convertedDefault(const GeoAttribute& defaults,
                 const GeoAttribute& dst)
{
    std::array<D, GeoAttribute::kMaxTupleSize> out {};
    if (defaults.isArray() || !isNumericStorage(defaults.storage())) {
        dst.getDefault<D>(std::span<D>(out.data(), std::size_t(dst.tupleSize())));

        return out;
    }
    const int shared = std::min(defaults.tupleSize(), dst.tupleSize());
    visitNumeric(defaults.storage(), [&](auto zero) {
        using S = decltype(zero);
        std::array<S, GeoAttribute::kMaxTupleSize> in {};
        defaults.template getDefault<S>(std::span<S>(in.data(), std::size_t(defaults.tupleSize())));
        for (int c = 0; c < shared; ++c) {
            out[std::size_t(c)] = static_cast<D>(in[std::size_t(c)]);
        }
    });

    return out;
}

// Writes the same values geoCopyAttributeElements() and geoFillWithDefaultOf() would, but only
// into pages [pageBegin, pageEnd), so disjoint page ranges can be written concurrently.
template <typename D>
void
copyPages(const AttributeCopy& copy,
          const MergeLayout& layout,
          std::size_t pageBegin,
          std::size_t pageEnd)
{
    const std::vector<std::size_t>& begins = layout.begins[copy.cls];
    const std::size_t rangeBegin = layout.base[copy.cls];
    const std::size_t rangeEnd = rangeBegin + layout.total[copy.cls];
    const std::size_t dstTuple = std::size_t(copy.dst->tupleSize());
    const std::array<D, GeoAttribute::kMaxTupleSize> fallback = convertedDefault<D>(*copy.defaults, *copy.dst);
    std::tuple<std::vector<std::int32_t>, std::vector<std::int64_t>, std::vector<float>, std::vector<double>> buffers;

    for (std::size_t page = pageBegin; page < pageEnd; ++page) {
        const std::size_t pageStart = page << kGeoPageBits;
        const std::size_t lo = std::max(pageStart, rangeBegin);
        const std::size_t hi = std::min(pageStart + kGeoPageSize, rangeEnd);
        if (lo >= hi) {
            continue;
        }
        D* data = copy.dst->pageForWriting<D>(page);
        // Empty inputs share their begin with the next one, so the input holding lo is the last
        // whose begin is not past it.
        std::size_t k = std::size_t(std::upper_bound(begins.begin(), begins.end(), lo) - begins.begin()) - 1;
        for (; k < begins.size() && begins[k] < hi; ++k) {
            const std::vector<std::size_t>& srcOffsets = layout.pieces[k].srcOffsets[copy.cls];
            const std::size_t segmentBegin = std::max(lo, begins[k]);
            const std::size_t segmentEnd = std::min(hi, begins[k] + srcOffsets.size());
            if (segmentBegin >= segmentEnd) {
                continue;
            }
            const std::size_t n = segmentEnd - segmentBegin;
            D* out = data + (segmentBegin - pageStart) * dstTuple;
            const GeoAttribute* src = copy.sources[k];
            if (!src) {
                for (std::size_t i = 0; i < n; ++i) {
                    std::copy_n(fallback.data(), dstTuple, out + i * dstTuple);
                }
                continue;
            }
            const std::span<const std::size_t> offsets(srcOffsets.data() + (segmentBegin - begins[k]), n);
            const std::size_t srcTuple = std::size_t(src->tupleSize());
            visitNumeric(src->storage(), [&](auto zero) {
                using S = decltype(zero);
                if constexpr (std::is_same_v<S, D>) {
                    if (srcTuple == dstTuple) {
                        src->template copyDense<S>(offsets, std::span<S>(out, n * dstTuple));

                        return;
                    }
                }
                std::vector<S>& in = std::get<std::vector<S>>(buffers);
                in.resize(n * srcTuple);
                src->template copyDense<S>(offsets, std::span<S>(in));
                const std::size_t shared = std::min(srcTuple, dstTuple);
                for (std::size_t i = 0; i < n; ++i) {
                    for (std::size_t c = 0; c < dstTuple; ++c) {
                        out[i * dstTuple + c] = c < shared ? static_cast<D>(in[i * srcTuple + c]) : D(0);
                    }
                }
            });
        }
    }
}

void
copyWholeAttribute(const AttributeCopy& copy,
                   const MergeLayout& layout,
                   RenderCancellation& cancel)
{
    for (std::size_t k = 0; k < layout.pieces.size(); ++k) {
        if (cancel.check()) {
            return;
        }
        const AppendedInput& piece = layout.pieces[k];
        const std::vector<std::size_t>& srcOffsets = piece.srcOffsets[copy.cls];
        if (srcOffsets.empty()) {
            continue;
        }
        const std::size_t begin = piece.dstBegin[copy.cls];
        if (copy.sources[k]) {
            geoCopyAttributeElements(*copy.sources[k], srcOffsets, *copy.dst, sequence(begin, srcOffsets.size()));
        } else {
            geoFillWithDefaultOf(*copy.defaults, *copy.dst, begin, begin + srcOffsets.size());
        }
    }
}

int
mergeThreadCount()
{
    const int budget = AppTLS::currentThreadBudget();

    return budget > 0 ? budget : QThreadPool::globalInstance()->maxThreadCount();
}

template <typename T, typename AddFn>
void
remapSharedRefs(GeoDetailBuilder& builder,
                const GeoDetail& in,
                const AppendedInput& appended,
                const char* refAttr,
                std::span<const std::shared_ptr<const T>> table,
                AddFn add)
{
    const GeoAttribute* source = in.findAttribute(eGeoAttribClassPrimitive, refAttr);
    if (!source || source->storage() != eGeoStorageInt32 || source->isArray()) {
        return;
    }
    std::vector<std::pair<std::size_t, std::int32_t>> remapped;
    for (std::size_t prim : appended.srcOffsets[eGeoAttribClassPrimitive]) {
        const std::int32_t index = source->get<std::int32_t>(prim);
        if (index <= 0 || std::size_t(index) > table.size()) {
            continue;
        }
        const std::int32_t merged = add(table[std::size_t(index - 1)]) + 1;
        remapped.emplace_back(std::size_t(appended.primitiveRemap[prim]), merged);
    }
    GeoAttribute* target = builder.attributeForWriting(eGeoAttribClassPrimitive, refAttr);
    if (!target || target->storage() != eGeoStorageInt32 || target->isArray()) {
        return;
    }
    for (const auto& [prim, index] : remapped) {
        target->set<std::int32_t>(prim, index);
    }
}

void
remapSharedTables(GeoDetailBuilder& builder,
                  const GeoDetail& in,
                  const AppendedInput& appended)
{
    remapSharedRefs(builder, in, appended, kGeoPackedDetailAttr, in.sharedDetails(),
                    [&](const GeoDetailConstPtr& shared) { return builder.addSharedDetail(shared); });
    remapSharedRefs(builder, in, appended, kGeoVDBGridAttr, in.sharedGrids(),
                    [&](const GeoVDBGridConstPtr& grid) { return builder.addSharedGrid(grid); });
}

void
mergeGroups(GeoDetailBuilder& builder,
            const GeoDetail& in,
            const AppendedInput& appended)
{
    const std::pair<GeoAttribClassEnum, const std::vector<GeoOffset>*> classes[] = {
        { eGeoAttribClassPoint, &appended.pointRemap },
        { eGeoAttribClassVertex, &appended.vertexRemap },
        { eGeoAttribClassPrimitive, &appended.primitiveRemap },
    };
    for (const auto& [cls, remap] : classes) {
        for (const std::string& name : in.groupNames(cls)) {
            const GeoElementGroup* source = in.findGroup(cls, name);
            if (!source) {
                continue;
            }
            std::vector<GeoOffset> members;
            source->forEachLiveMember(in.indexMap(cls), [&](GeoIndex /*index*/, GeoOffset offset) {
                const GeoOffset mapped = (*remap)[std::size_t(offset)];
                if (mapped >= 0) {
                    members.push_back(mapped);
                }
            });
            builder.addGroup(cls, name).add(members);
        }
    }
    for (const std::string& name : in.edgeGroupNames()) {
        const GeoEdgeGroup* source = in.findEdgeGroup(name);
        if (!source) {
            continue;
        }
        std::vector<GeoEdge> edges;
        for (const GeoEdge& e : source->edges()) {
            if (!in.pointMap().isLive(e.p0) || !in.pointMap().isLive(e.p1)) {
                continue;
            }
            edges.emplace_back(appended.pointRemap[std::size_t(e.p0)], appended.pointRemap[std::size_t(e.p1)]);
        }
        builder.addEdgeGroup(name).add(edges);
    }
}

// Appends details[1..] to the builder, which already holds details[0] and every merged
// attribute. Returns false when cancelled, leaving the builder partly written.
bool
appendInputs(GeoDetailBuilder& builder,
             const std::vector<const GeoDetail*>& details,
             const ClassUnion (&unions)[kGeoAttribClassCount],
             const std::function<bool()>& cancelled)
{
    constexpr GeoAttribClassEnum elementClasses[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive };
    constexpr std::size_t kPagesPerJob = 4;
    RenderCancellation cancel(cancelled);
    const int threads = mergeThreadCount();

    MergeLayout layout;
    layout.pieces.resize(details.size() - 1);
    const int pieceCount = int(layout.pieces.size());
    parallelForCancellable(pieceCount, threads, cancel, [&](int k) {
        collectSourceOffsets(*details[std::size_t(k) + 1], layout.pieces[std::size_t(k)]);
    });
    if (cancel.check()) {
        return false;
    }

    for (GeoAttribClassEnum cls : elementClasses) {
        layout.base[cls] = std::size_t(builder.detail().indexMap(cls).offsetSize());
        layout.begins[cls].resize(layout.pieces.size());
        std::size_t cursor = layout.base[cls];
        for (std::size_t k = 0; k < layout.pieces.size(); ++k) {
            layout.pieces[k].dstBegin[cls] = cursor;
            layout.begins[cls][k] = cursor;
            cursor += layout.pieces[k].srcOffsets[cls].size();
        }
        layout.total[cls] = cursor - layout.base[cls];
    }
    layout.types.resize(layout.total[eGeoAttribClassPrimitive]);
    layout.counts.resize(layout.total[eGeoAttribClassPrimitive]);
    layout.corners.resize(layout.total[eGeoAttribClassVertex]);
    parallelForCancellable(pieceCount, threads, cancel, [&](int k) {
        layOutInput(*details[std::size_t(k) + 1], layout.pieces[std::size_t(k)], layout);
    });
    if (cancel.check()) {
        return false;
    }
    appendLaidOutTopology(builder, layout);
    layout.types = std::vector<GeoPrimitiveTypeEnum>();
    layout.counts = std::vector<std::int32_t>();
    layout.corners = std::vector<GeoOffset>();

    std::vector<AttributeCopy> copies;
    for (GeoAttribClassEnum cls : elementClasses) {
        if (layout.total[cls] == 0) {
            continue;
        }
        for (const MergedAttribute& merged : unions[cls].attributes) {
            GeoAttribute* dst = builder.attributeForWriting(cls, merged.desc.name);
            if (!dst) {
                continue;
            }
            AttributeCopy copy;
            copy.cls = cls;
            copy.dst = dst;
            copy.defaults = details[merged.defaultInput]->findAttribute(cls, merged.desc.name);
            copy.sources.resize(layout.pieces.size());
            for (std::size_t k = 0; k < layout.pieces.size(); ++k) {
                const GeoAttribute* src = details[k + 1]->findAttribute(cls, merged.desc.name);
                copy.sources[k] = (src && compatible(*src, merged.desc)) ? src : nullptr;
            }
            copy.paged = isNumericStorage(dst->storage()) && !dst->isArray() && (dst->desc() == merged.desc);
            if (copy.paged) {
                dst->makePageTableUnique();
            }
            copies.push_back(std::move(copy));
        }
    }

    // The attributes filled by one thread go first, so they start before the page jobs.
    std::vector<CopyJob> jobs;
    for (std::size_t a = 0; a < copies.size(); ++a) {
        if (!copies[a].paged) {
            jobs.push_back({ a, 0, 0 });
        }
    }
    for (std::size_t a = 0; a < copies.size(); ++a) {
        if (!copies[a].paged) {
            continue;
        }
        const GeoAttribClassEnum cls = copies[a].cls;
        const std::size_t firstPage = layout.base[cls] >> kGeoPageBits;
        const std::size_t pageEnd = ((layout.base[cls] + layout.total[cls] - 1) >> kGeoPageBits) + 1;
        for (std::size_t page = firstPage; page < pageEnd; page += kPagesPerJob) {
            jobs.push_back({ a, page, std::min(page + kPagesPerJob, pageEnd) });
        }
    }
    parallelForCancellable(int(jobs.size()), threads, cancel, [&](int j) {
        const CopyJob& job = jobs[std::size_t(j)];
        const AttributeCopy& copy = copies[job.attribute];
        if (!copy.paged) {
            copyWholeAttribute(copy, layout, cancel);

            return;
        }
        visitNumeric(copy.dst->storage(), [&](auto zero) {
            copyPages<decltype(zero)>(copy, layout, job.pageBegin, job.pageEnd);
        });
    });
    if (cancel.check()) {
        return false;
    }
    // Page writes leave every touched page dense; uniform ones go back to shared constant pages
    // as fill() and scatterDense() would have kept them.
    parallelForCancellable(int(copies.size()), threads, cancel, [&](int a) {
        const AttributeCopy& copy = copies[std::size_t(a)];
        if (copy.paged) {
            copy.dst->endWriting();
            copy.dst->compactConstantPages();
        }
    });
    if (cancel.check()) {
        return false;
    }

    // Shared tables number their entries in first-seen order and groups list members in input
    // order, so both stay serial.
    for (std::size_t k = 0; k < layout.pieces.size(); ++k) {
        if (cancel.check()) {
            return false;
        }
        remapSharedTables(builder, *details[k + 1], layout.pieces[k]);
        mergeGroups(builder, *details[k + 1], layout.pieces[k]);
    }

    return true;
}

bool
isShadingAttribute(const GeoAttribute& attribute)
{
    if (!isNumericStorage(attribute.storage())) {
        return false;
    }
    const GeoTypeInfoEnum type = attribute.typeInfo();

    return type == eGeoTypeInfoNormal || type == eGeoTypeInfoColour || type == eGeoTypeInfoTextureCoord || attribute.name() == "N" || attribute.name() == "Cd" || attribute.name() == "uv";
}

unsigned
classBit(GeoAttribClassEnum cls)
{
    return 1u << unsigned(cls);
}

// The finest class of @p mask, the one a renderer reads first.
GeoAttribClassEnum
finestClass(unsigned mask)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive }) {
        if (mask & classBit(cls)) {
            return cls;
        }
    }

    return eGeoAttribClassDetail;
}

bool
hasPointsNoPrimitiveUses(const GeoDetail& detail)
{
    std::vector<char> used(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    for (std::size_t v : geoLiveOffsets(detail.vertexMap())) {
        used[std::size_t(detail.vertexPoint(GeoOffset(v)))] = 1;
    }
    for (std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if (!used[p]) {
            return true;
        }
    }

    return false;
}

// Whether the inputs holding @p name on the detail hold different values there, compared as the
// merged attribute would store them: converted to the storage and tuple size the inputs promote
// to, so values the merge cannot tell apart count as equal and values it keeps apart do not.
bool
detailValuesDiffer(const std::vector<const GeoDetail*>& details,
                   const std::string& name)
{
    std::vector<const GeoAttribute*> held;
    std::optional<GeoAttributeDesc> promoted;
    for (const GeoDetail* detail : details) {
        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassDetail, name);
        if (!attribute || (attribute->size() == 0)) {
            continue;
        }
        promoted = promoted ? geoPromotedDesc(*promoted, attribute->desc()) : std::optional<GeoAttributeDesc>(attribute->desc());
        if (!promoted) {
            return false;
        }
        held.push_back(attribute);
    }
    if (held.size() < 2) {
        return false;
    }

    bool differ = false;
    visitNumeric(promoted->storage, [&](auto dstZero) {
        using D = decltype(dstZero);
        const std::size_t dstTuple = std::size_t(promoted->tupleSize);
        std::vector<D> first;
        std::vector<D> value;
        for (std::size_t i = 0; (i < held.size()) && !differ; ++i) {
            const GeoAttribute& attribute = *held[i];
            const std::size_t srcTuple = std::size_t(attribute.tupleSize());
            visitNumeric(attribute.storage(), [&](auto srcZero) {
                using S = decltype(srcZero);
                std::vector<S> in;
                if (attribute.isArray()) {
                    attribute.getArray<S>(0, in);
                } else {
                    in.resize(srcTuple);
                    for (std::size_t c = 0; c < srcTuple; ++c) {
                        in[c] = attribute.get<S>(0, int(c));
                    }
                }
                const std::size_t tuples = in.size() / srcTuple;
                value.assign(tuples * dstTuple, D(0));
                for (std::size_t t = 0; t < tuples; ++t) {
                    for (std::size_t c = 0; c < srcTuple; ++c) {
                        value[t * dstTuple + c] = static_cast<D>(in[t * srcTuple + c]);
                    }
                }
            });
            if (i == 0) {
                first.swap(value);
            } else {
                differ = (value != first);
            }
        }
    });

    return differ;
}

// One shading attribute the inputs hold on different classes or with different detail values,
// the classes each input holds it on, and the one class the merge puts it on.
struct ShadingClass {
    std::string name;
    std::vector<unsigned> masks;
    GeoAttribClassEnum target = eGeoAttribClassDetail;
};

std::vector<ShadingClass>
shadingClasses(const std::vector<const GeoDetail*>& details,
               std::vector<std::optional<bool>>& loosePoints)
{
    std::vector<ShadingClass> found;
    for (std::size_t k = 0; k < details.size(); ++k) {
        for (GeoAttribClassEnum cls : kAllClasses) {
            for (std::size_t i = 0; i < details[k]->attributeCount(cls); ++i) {
                const GeoAttribute& attribute = details[k]->attribute(cls, i);
                if (!isShadingAttribute(attribute)) {
                    continue;
                }
                auto it = std::find_if(found.begin(), found.end(), [&](const ShadingClass& s) { return s.name == attribute.name(); });
                if (it == found.end()) {
                    found.push_back({ attribute.name(), std::vector<unsigned>(details.size(), 0u), eGeoAttribClassDetail });
                    it = found.end() - 1;
                }
                it->masks[k] |= classBit(cls);
            }
        }
    }
    const auto loose = [&](std::size_t k) {
        if (!loosePoints[k]) {
            loosePoints[k] = hasPointsNoPrimitiveUses(*details[k]);
        }

        return *loosePoints[k];
    };

    std::vector<ShadingClass> differing;
    for (ShadingClass& s : found) {
        unsigned first = 0;
        bool agree = true;
        for (unsigned mask : s.masks) {
            if (mask == 0) {
                continue;
            }
            if (first == 0) {
                first = mask;
            }
            agree = agree && (mask == first) && ((mask & (mask - 1)) == 0);
        }
        // The merged detail holds one value, so inputs that disagree on it each keep theirs on
        // their own primitives.
        const bool spreadDetail = agree && (first == classBit(eGeoAttribClassDetail)) && detailValuesDiffer(details, s.name);
        if (agree && !spreadDetail) {
            continue;
        }
        bool vertex = false;
        bool point = false;
        bool primitive = spreadDetail;
        for (unsigned mask : s.masks) {
            if (mask == 0) {
                continue;
            }
            const GeoAttribClassEnum finest = finestClass(mask);
            vertex = vertex || (finest == eGeoAttribClassVertex);
            point = point || (finest == eGeoAttribClassPoint);
            primitive = primitive || (finest == eGeoAttribClassPrimitive);
        }
        if (vertex || (point && primitive)) {
            s.target = eGeoAttribClassVertex;
        } else if (point) {
            s.target = eGeoAttribClassPoint;
        } else if (primitive) {
            s.target = eGeoAttribClassPrimitive;
            // A point cloud's detail value spread over primitives would be lost, and on its points
            // it would leave the primitives of the other inputs with zeros on theirs.
            for (std::size_t k = 0; k < details.size(); ++k) {
                if ((finestClass(s.masks[k]) == eGeoAttribClassDetail) && (s.masks[k] != 0) && loose(k)) {
                    s.target = eGeoAttribClassVertex;
                    break;
                }
            }
        } else {
            continue;
        }
        differing.push_back(std::move(s));
    }

    return differing;
}

// The input with every differing shading attribute moved to its merge class, or null when the
// input already holds each of them there alone, or on vertices and points when it has loose points.
// Values that sit on points no primitive uses have no vertices to go to, so such an input keeps
// them on its points beside its vertices; export reads the finest class each prim has.
GeoDetailConstPtr
withShadingClasses(const GeoDetail& in,
                   std::size_t k,
                   const std::vector<ShadingClass>& classes,
                   std::optional<bool>& loosePoints)
{
    std::optional<GeoDetailBuilder> builder;
    for (const ShadingClass& s : classes) {
        const unsigned mask = s.masks[k];
        if ((mask == 0) || (mask == classBit(s.target))) {
            continue;
        }
        const GeoAttribClassEnum finest = finestClass(mask);
        bool keepPoints = (s.target == eGeoAttribClassVertex) && ((mask & classBit(eGeoAttribClassPoint)) || (finest == eGeoAttribClassDetail));
        if (keepPoints && !loosePoints) {
            loosePoints = hasPointsNoPrimitiveUses(in);
        }
        keepPoints = keepPoints && *loosePoints;
        // An earlier merge of a point cloud leaves exactly this pair, which is already settled.
        if (keepPoints && (mask == (classBit(eGeoAttribClassVertex) | classBit(eGeoAttribClassPoint)))) {
            continue;
        }
        if (!builder) {
            builder.emplace(in);
        }
        if ((finest != s.target) && !geoSpreadAttribute(*builder, finest, s.target, s.name)) {
            continue;
        }
        if (keepPoints && (finest == eGeoAttribClassDetail)) {
            geoSpreadAttribute(*builder, eGeoAttribClassDetail, eGeoAttribClassPoint, s.name);
        }
        for (GeoAttribClassEnum cls : kAllClasses) {
            if ((cls == s.target) || (keepPoints && (cls == eGeoAttribClassPoint)) || !(mask & classBit(cls))) {
                continue;
            }
            builder->removeAttribute(cls, s.name);
        }
    }
    if (!builder) {
        return GeoDetailConstPtr();
    }

    return std::make_shared<const GeoDetail>(builder->finish());
}
} // anonymous namespace

GeoDetail
GeoMerge::merge(std::span<const GeoDetailConstPtr> inputs,
                std::vector<std::string>* warnings)
{
    return *merge(inputs, warnings, std::function<bool()>());
}

std::optional<GeoDetail>
GeoMerge::merge(std::span<const GeoDetailConstPtr> inputs,
                std::vector<std::string>* warnings,
                const std::function<bool()>& cancelled)
{
    std::vector<const GeoDetail*> details;
    for (const GeoDetailConstPtr& input : inputs) {
        if (input) {
            details.push_back(input.get());
        }
    }
    if (details.empty()) {
        return GeoDetail();
    }
    if (details.size() == 1) {
        return *details.front();
    }

    GeoForEachBench::ScopedTimer unionTimer(GeoForEachBench::eCounterMergeUnion);
    std::vector<std::optional<bool>> loosePoints(details.size());
    const std::vector<ShadingClass> shading = shadingClasses(details, loosePoints);
    std::vector<GeoDetailConstPtr> adjusted;
    if (!shading.empty()) {
        adjusted.resize(details.size());
        for (std::size_t k = 0; k < details.size(); ++k) {
            if (cancelled && cancelled()) {
                return std::nullopt;
            }
            adjusted[k] = withShadingClasses(*details[k], k, shading, loosePoints[k]);
            if (adjusted[k]) {
                details[k] = adjusted[k].get();
            }
        }
    }

    bool precision64 = false;
    ClassUnion unions[kGeoAttribClassCount];
    for (std::size_t k = 0; k < details.size(); ++k) {
        if (cancelled && cancelled()) {
            return std::nullopt;
        }
        const GeoDetail& in = *details[k];
        precision64 = precision64 || in.pointPrecision64();
        for (GeoAttribClassEnum cls : kAllClasses) {
            for (std::size_t i = 0; i < in.attributeCount(cls); ++i) {
                const GeoAttributeDesc& desc = in.attribute(cls, i).desc();
                MergedAttribute* merged = unions[cls].find(desc.name);
                if (!merged) {
                    unions[cls].attributes.push_back({ desc, k });
                    continue;
                }
                if (merged->desc == desc) {
                    continue;
                }
                const std::optional<GeoAttributeDesc> promoted = geoPromotedDesc(merged->desc, desc);
                if (promoted) {
                    merged->desc = *promoted;
                } else if (warnings) {
                    warnings->push_back(std::string("The ") + className(cls) + " attribute \"" + desc.name + "\" of input " + std::to_string(k + 1) + " cannot be combined with that of input " + std::to_string(merged->defaultInput + 1) + "; its values are dropped.");
                }
            }
        }
    }
    if (MergedAttribute* p = unions[eGeoAttribClassPoint].find(GeoDetail::kPositionName)) {
        p->desc = GeoDetail::positionDesc(precision64);
    }

    GeoDetailBuilder builder(*details.front());
    builder.setPointPrecision64(precision64);
    for (GeoAttribClassEnum cls : kAllClasses) {
        for (const MergedAttribute& merged : unions[cls].attributes) {
            const GeoAttribute* existing = builder.detail().findAttribute(cls, merged.desc.name);
            if (existing) {
                if (!(existing->desc() == merged.desc)) {
                    geoConformAttribute(builder, cls, merged.desc);
                }
                continue;
            }
            const GeoAttribute& source = *details[merged.defaultInput]->findAttribute(cls, merged.desc.name);
            GeoAttribute& added = builder.addAttribute(cls, merged.desc);
            if (cls == eGeoAttribClassDetail) {
                const std::size_t zero = 0;
                geoCopyAttributeElements(source, std::span<const std::size_t>(&zero, 1), added, std::span<const std::size_t>(&zero, 1));
            } else {
                geoAdoptDefault(source, added);
            }
        }
    }

    unionTimer.stop();

    GeoForEachBench::ScopedTimer appendTimer(GeoForEachBench::eCounterMergeAppend);
    if (!appendInputs(builder, details, unions, cancelled)) {
        return std::nullopt;
    }
    appendTimer.stop();

    const GeoForEachBench::ScopedTimer finishTimer(GeoForEachBench::eCounterMergeFinish);

    // Detail values come from one input, but the prims and attributes read are those every input read.
    const std::pair<const char*, bool> readLists[] = { { kGeoUsdReadPrimsAttr, false }, { kGeoUsdReadAttributesAttr, true } };
    for (const auto& [listName, sorted] : readLists) {
        GeoAttribute* readList = builder.attributeForWriting(eGeoAttribClassDetail, listName);
        if (!readList || (readList->storage() != eGeoStorageString) || !readList->isArray()) {
            continue;
        }
        std::vector<std::string> all;
        std::set<std::string> seen;
        for (const GeoDetail* in : details) {
            const GeoAttribute* listed = in->findAttribute(eGeoAttribClassDetail, listName);
            if (!listed || (listed->storage() != eGeoStorageString) || !listed->isArray()) {
                continue;
            }
            std::vector<std::string> paths;
            listed->getStringArray(0, paths);
            for (std::string& path : paths) {
                if (seen.insert(path).second) {
                    all.push_back(std::move(path));
                }
            }
        }
        if (sorted) {
            all.assign(seen.begin(), seen.end());
        }
        readList->setStringArray(0, std::span<const std::string>(all.data(), all.size()));
    }

    return builder.finish();
}

GeoMerge::GeoMerge(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMerge::~GeoMerge()
{
}

const NodeSpec*
GeoMerge::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMerge::initializeKnobs()
{
}

StatusEnum
GeoMerge::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    std::vector<GeoDetailConstPtr> inputs;
    for (int i = 0; i < kGeoMergeInputCount; ++i) {
        inputs.push_back(args.getInputDetail(i));
    }
    std::vector<std::string> warnings;
    try {
        *outputDetail = std::make_shared<const GeoDetail>(merge(inputs, &warnings));
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return eStatusFailed;
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
