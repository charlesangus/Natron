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

#include "GeoTransform.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <QString>
#include <QThreadPool>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {

enum TransformKindEnum {
    eTransformKindNone = 0,
    eTransformKindPoint,
    eTransformKindVector,
    eTransformKindNormal,
    eTransformKindQuaternion,
    eTransformKindMatrix3,
    eTransformKindMatrix4,
};

typedef std::array<double, 9> Matrix3;

struct TransformContext {
    GeoMatrix4 m;
    Matrix3 linear;
    // Cofactor of the linear part with the determinant's sign: the inverse transpose up to a
    // positive scale, defined even for a singular transform. Normals are renormalized after.
    Matrix3 normal;
    std::array<double, 4> rotation; // x, y, z, w
    bool keepVectorLengths;
};

Matrix3
linearPart(const GeoMatrix4& m)
{
    return { m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10] };
}

Matrix3
signedCofactor(const Matrix3& a)
{
    Matrix3 c = {
        a[4] * a[8] - a[5] * a[7],
        a[5] * a[6] - a[3] * a[8],
        a[3] * a[7] - a[4] * a[6],
        a[2] * a[7] - a[1] * a[8],
        a[0] * a[8] - a[2] * a[6],
        a[1] * a[6] - a[0] * a[7],
        a[1] * a[5] - a[2] * a[4],
        a[2] * a[3] - a[0] * a[5],
        a[0] * a[4] - a[1] * a[3],
    };
    const double det = a[0] * c[0] + a[1] * c[1] + a[2] * c[2];
    if (det < 0.) {
        for (double& v : c) {
            v = -v;
        }
    }

    return c;
}

std::array<double, 4>
quaternionFromRotation(const GeoMatrix4& r)
{
    const double r00 = r[0], r01 = r[1], r02 = r[2];
    const double r10 = r[4], r11 = r[5], r12 = r[6];
    const double r20 = r[8], r21 = r[9], r22 = r[10];
    const double trace = r00 + r11 + r22;
    std::array<double, 4> q;
    if (trace > 0.) {
        const double s = std::sqrt(trace + 1.) * 2.;
        q = { (r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s, 0.25 * s };
    } else if (r00 > r11 && r00 > r22) {
        const double s = std::sqrt(1. + r00 - r11 - r22) * 2.;
        q = { 0.25 * s, (r01 + r10) / s, (r02 + r20) / s, (r21 - r12) / s };
    } else if (r11 > r22) {
        const double s = std::sqrt(1. + r11 - r00 - r22) * 2.;
        q = { (r01 + r10) / s, 0.25 * s, (r12 + r21) / s, (r02 - r20) / s };
    } else {
        const double s = std::sqrt(1. + r22 - r00 - r11) * 2.;
        q = { (r02 + r20) / s, (r12 + r21) / s, 0.25 * s, (r10 - r01) / s };
    }

    return q;
}

void
multiply3(const Matrix3& a,
          const double* v,
          double* out)
{
    for (int r = 0; r < 3; ++r) {
        out[r] = a[r * 3] * v[0] + a[r * 3 + 1] * v[1] + a[r * 3 + 2] * v[2];
    }
}

double
length3(const double* v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

void
rescale3(double* v,
         double length)
{
    const double current = length3(v);
    if (current > 0.) {
        for (int c = 0; c < 3; ++c) {
            v[c] *= length / current;
        }
    }
}

void
transformTuple(TransformKindEnum kind,
               const TransformContext& ctx,
               double* v)
{
    double out[16];
    switch (kind) {
    case eTransformKindNone:
        return;
    case eTransformKindPoint:
        for (int r = 0; r < 3; ++r) {
            out[r] = ctx.m[r * 4] * v[0] + ctx.m[r * 4 + 1] * v[1] + ctx.m[r * 4 + 2] * v[2] + ctx.m[r * 4 + 3];
        }
        std::copy(out, out + 3, v);
        return;
    case eTransformKindVector: {
        const double length = length3(v);
        multiply3(ctx.linear, v, out);
        std::copy(out, out + 3, v);
        if (ctx.keepVectorLengths) {
            rescale3(v, length);
        }
        return;
    }
    case eTransformKindNormal: {
        const double length = length3(v);
        multiply3(ctx.normal, v, out);
        std::copy(out, out + 3, v);
        rescale3(v, length);
        return;
    }
    case eTransformKindQuaternion: {
        const double rx = ctx.rotation[0], ry = ctx.rotation[1], rz = ctx.rotation[2], rw = ctx.rotation[3];
        const double qx = v[0], qy = v[1], qz = v[2], qw = v[3];
        v[0] = rw * qx + rx * qw + ry * qz - rz * qy;
        v[1] = rw * qy - rx * qz + ry * qw + rz * qx;
        v[2] = rw * qz + rx * qy - ry * qx + rz * qw;
        v[3] = rw * qw - rx * qx - ry * qy - rz * qz;
        return;
    }
    case eTransformKindMatrix3:
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                out[r * 3 + c] = ctx.linear[r * 3] * v[c] + ctx.linear[r * 3 + 1] * v[3 + c] + ctx.linear[r * 3 + 2] * v[6 + c];
            }
        }
        std::copy(out, out + 9, v);
        return;
    case eTransformKindMatrix4: {
        GeoMatrix4 m;
        std::copy(v, v + 16, m.begin());
        m = geoMatrixMultiply(ctx.m, m);
        std::copy(m.begin(), m.end(), v);
        return;
    }
    }
}

TransformKindEnum
transformKind(const GeoAttribute& attribute)
{
    if (attribute.isArray() || (attribute.storage() != eGeoStorageFloat32 && attribute.storage() != eGeoStorageFloat64)) {
        return eTransformKindNone;
    }
    const int ts = attribute.tupleSize();
    switch (attribute.typeInfo()) {
    case eGeoTypeInfoPoint:
        return ts >= 3 ? eTransformKindPoint : eTransformKindNone;
    case eGeoTypeInfoVector:
        return ts >= 3 ? eTransformKindVector : eTransformKindNone;
    case eGeoTypeInfoNormal:
        return ts >= 3 ? eTransformKindNormal : eTransformKindNone;
    case eGeoTypeInfoQuaternion:
        return ts == 4 ? eTransformKindQuaternion : eTransformKindNone;
    case eGeoTypeInfoMatrix:
        return ts == 9 ? eTransformKindMatrix3 : ts == 16 ? eTransformKindMatrix4
                                                          : eTransformKindNone;
    default:
        return eTransformKindNone;
    }
}

static_assert(GeoIndexMap::kPageShift == int(kGeoPageBits), "index map pages and attribute pages must coincide");

// Below this many elements a class is transformed on the calling thread.
constexpr std::size_t kMinParallelElements = 16384;

/**
 * @brief The elements of one class a transform reaches: every live one when mask is null (map
 * null for the detail class, which has no holes), otherwise those the mask sets.
 **/
struct ClassSelection {
    const GeoIndexMap* map = nullptr;
    const GeoElementMask* mask = nullptr;
};

template <typename T>
void
transformPage(GeoAttribute& attribute,
              std::size_t pageIndex,
              const ClassSelection& selection,
              TransformKindEnum kind,
              const TransformContext& ctx)
{
    const std::size_t ts = std::size_t(attribute.tupleSize());
    const std::size_t first = pageIndex << kGeoPageBits;
    const std::size_t count = attribute.pageElementCount(pageIndex);
    const GeoPage* source = attribute.values().page(pageIndex).get();
    // Detached only on the first element that changes, so a page the transform leaves as it was
    // stays shared with the input detail.
    T* written = nullptr;
    double tuple[GeoAttribute::kMaxTupleSize];
    T result[GeoAttribute::kMaxTupleSize];
    const auto transformOne = [&](std::size_t i) {
        const T* element = written ? written + i * ts : reinterpret_cast<const T*>(source->element(i));
        for (std::size_t c = 0; c < ts; ++c) {
            tuple[c] = double(element[c]);
        }
        transformTuple(kind, ctx, tuple);
        for (std::size_t c = 0; c < ts; ++c) {
            result[c] = T(tuple[c]);
        }
        if (std::memcmp(result, element, ts * sizeof(T)) == 0) {
            return;
        }
        if (!written) {
            written = attribute.pageForWriting<T>(pageIndex);
        }
        std::copy(result, result + ts, written + i * ts);
    };
    if (selection.mask) {
        const GeoElementMask& mask = *selection.mask;
        const std::size_t end = std::min(count, mask.size() > first ? mask.size() - first : std::size_t(0));
        for (std::size_t i = 0; i < end; ++i) {
            if (mask[first + i]) {
                transformOne(i);
            }
        }
    } else if (selection.map) {
        selection.map->forEachLiveRunInPage(GeoOffset(pageIndex), [&](GeoIndex /*index*/, GeoOffset start, GeoOffset n) {
            const std::size_t begin = std::size_t(start) - first;
            const std::size_t end = std::min(count, begin + std::size_t(n));
            for (std::size_t i = begin; i < end; ++i) {
                transformOne(i);
            }
        });
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            transformOne(i);
        }
    }
}

/** @brief False when @p cancel reports an abort, possibly with only some pages transformed. */
bool
transformAttribute(GeoAttribute& attribute,
                   const ClassSelection& selection,
                   TransformKindEnum kind,
                   const TransformContext& ctx,
                   RenderCancellation& cancel)
{
    const bool isDouble = attribute.storage() == eGeoStorageFloat64;
    const std::function<void(std::size_t)> page = [&](std::size_t pageIndex) {
        if (isDouble) {
            transformPage<double>(attribute, pageIndex, selection, kind, ctx);
        } else {
            transformPage<float>(attribute, pageIndex, selection, kind, ctx);
        }
    };
    struct EndWriting {
        GeoAttribute& attribute;
        ~EndWriting()
        {
            attribute.endWriting();
        }
    } endWriting { attribute };

    const std::size_t pages = attribute.pageCount();
    int threads = AppTLS::currentThreadBudget();
    if (threads <= 0) {
        threads = QThreadPool::globalInstance()->maxThreadCount();
    }
    if (attribute.size() < kMinParallelElements || threads <= 1 || pages < 2) {
        for (std::size_t p = 0; p < pages; ++p) {
            if (cancel.check()) {
                return false;
            }
            page(p);
        }

        return !cancel.check();
    }
    attribute.makePageTableUnique();
    // geoParallelFor's caller wait cannot be interrupted; this one stops starting pages once the
    // render is aborted, and each page is a short unit of work.
    parallelForCancellable(int(pages), threads, cancel, [&page](int p) {
        page(std::size_t(p));
    });

    return !cancel.check();
}

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isspace((unsigned char)c);
    });
}

// The masks stay empty when everything is selected: on heavy geometry building them costs more
// than the transform.
struct Selection {
    GeoElementMask points;
    GeoElementMask vertices;
    GeoElementMask primitives;
    bool everything = false;
};

bool
selectForTransform(const GeoDetail& detail,
                   const std::string& group,
                   GeoGroupTypeEnum groupType,
                   Selection* sel,
                   std::string* error)
{
    sel->everything = isBlank(group);
    if (sel->everything) {
        return true;
    }
    sel->vertices.assign(std::size_t(detail.vertexMap().offsetSize()), 0);
    if (groupType == eGeoGroupTypeGuess) {
        const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePoints, eGeoGroupTypeEdges, eGeoGroupTypePrimitives };
        if (!geoGuessGroupType(detail, group, allowed, eGeoGroupTypePrimitives, &groupType, error)) {
            return false;
        }
    }
    if (groupType == eGeoGroupTypePoints || groupType == eGeoGroupTypeEdges) {
        if (groupType == eGeoGroupTypeEdges) {
            std::set<GeoEdge> edges;
            if (!geoSelectEdges(detail, group, &edges, error)) {
                return false;
            }
            const std::vector<GeoEdge> sorted(edges.begin(), edges.end());
            sel->points = geoPromoteEdgesToPoints(detail, sorted);
        } else if (!geoSelectElements(detail, eGeoAttribClassPoint, group, &sel->points, error)) {
            return false;
        }
        detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
            sel->vertices[std::size_t(v)] = sel->points[std::size_t(detail.vertexPoint(v))];
        });
        sel->primitives.assign(std::size_t(detail.primitiveMap().offsetSize()), 0);
        detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            bool all = range.count > 0;
            for (GeoOffset v = range.start; all && v < range.start + range.count; ++v) {
                all = sel->vertices[std::size_t(v)];
            }
            sel->primitives[std::size_t(prim)] = all;
        });

        return true;
    }
    if (!geoSelectElements(detail, eGeoAttribClassPrimitive, group, &sel->primitives, error)) {
        return false;
    }
    sel->points.assign(std::size_t(detail.pointMap().offsetSize()), 0);
    for (GeoOffset prim : geoMaskedOffsets(sel->primitives)) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            sel->vertices[std::size_t(v)] = 1;
            sel->points[std::size_t(detail.vertexPoint(v))] = 1;
        }
    }

    return true;
}

/** @brief Calls f(offset) for every live element of @p cls the selection holds, in offset order. */
template <typename F>
void
forEachSelected(const GeoDetail& detail,
                const Selection& sel,
                GeoAttribClassEnum cls,
                F&& f)
{
    if (sel.everything) {
        detail.indexMap(cls).forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            f(offset);
        });

        return;
    }
    const GeoElementMask& mask = cls == eGeoAttribClassPoint ? sel.points : cls == eGeoAttribClassVertex ? sel.vertices
                                                                                                         : sel.primitives;
    for (GeoOffset offset : geoMaskedOffsets(mask)) {
        f(offset);
    }
}

bool
isPackedIntrinsic(GeoAttribClassEnum cls,
                  const std::string& name)
{
    return cls == eGeoAttribClassPrimitive && name.rfind("packed", 0) == 0;
}

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

KnobDoublePtr
createVectorKnob(GeoTransform* holder,
                 const KnobPagePtr& page,
                 const QString& label,
                 const char* name,
                 const QString& toolTip,
                 int dimension,
                 double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label.toStdString(), dimension);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    for (int d = 0; d < dimension; ++d) {
        knob->setDefaultValue(defaultValue, d);
    }
    page->addKnob(knob);

    return knob;
}
} // anonymous namespace

std::optional<GeoMatrix4>
GeoTransform::matrix(const GeoTransformParams& params)
{
    const std::array<double, 3> scale = { params.scale[0] * params.uniformScale,
                                          params.scale[1] * params.uniformScale,
                                          params.scale[2] * params.uniformScale };
    const GeoMatrix4 m = geoComposeTransform(params.translate, params.rotate, scale, params.pivot, params.rotateOrder);
    if (!params.invert) {
        return m;
    }

    return geoMatrixInverse(m);
}

bool
GeoTransform::apply(GeoDetailBuilder& builder,
                    const GeoTransformParams& params,
                    std::string* error,
                    RenderCancellation* cancel)
{
    const std::optional<GeoMatrix4> m = matrix(params);
    if (!m) {
        if (error) {
            *error = "the transform has no inverse: a scale is zero";
        }

        return false;
    }
    GeoMatrix4 rotation = geoComposeTransform({ 0., 0., 0. }, params.rotate, { 1., 1., 1. }, { 0., 0., 0. }, params.rotateOrder);
    if (params.invert) {
        GeoMatrix4 transposed = rotation;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                transposed[r * 4 + c] = rotation[c * 4 + r];
            }
        }
        rotation = transposed;
    }

    return applyMatrix(builder, *m, rotation, params.group, params.groupType, params.attributes, params.keepVectorLengths, error, cancel);
}

bool
GeoTransform::applyMatrix(GeoDetailBuilder& builder,
                          const GeoMatrix4& transform,
                          const GeoMatrix4& rotation,
                          const std::string& group,
                          GeoGroupTypeEnum groupType,
                          const std::string& attributes,
                          bool keepVectorLengths,
                          std::string* error,
                          RenderCancellation* cancel)
{
    RenderCancellation neverCancelled { std::function<bool()>() };
    RenderCancellation& cancellation = cancel ? *cancel : neverCancelled;
    const auto abortedWith = [error]() {
        if (error) {
            *error = "aborted";
        }

        return false;
    };
    Selection sel;
    if (!selectForTransform(builder.detail(), group, groupType, &sel, error)) {
        return false;
    }
    if (cancellation.check()) {
        return abortedWith();
    }
    TransformContext ctx;
    ctx.m = transform;
    ctx.linear = linearPart(transform);
    ctx.normal = signedCofactor(ctx.linear);
    ctx.rotation = quaternionFromRotation(rotation);
    ctx.keepVectorLengths = keepVectorLengths;

    const std::pair<GeoAttribClassEnum, const GeoElementMask*> classes[] = {
        { eGeoAttribClassPoint, &sel.points },
        { eGeoAttribClassVertex, &sel.vertices },
        { eGeoAttribClassPrimitive, &sel.primitives },
        { eGeoAttribClassDetail, nullptr },
    };
    for (const auto& [cls, mask] : classes) {
        const GeoDetail& detail = builder.detail();
        ClassSelection selection;
        if (cls == eGeoAttribClassDetail) {
            if (!sel.everything) {
                continue;
            }
        } else if (sel.everything) {
            selection.map = &detail.indexMap(cls);
            if (selection.map->empty()) {
                continue;
            }
        } else {
            selection.mask = mask;
            if (std::find_if(mask->begin(), mask->end(), [](char c) { return c != 0; }) == mask->end()) {
                continue;
            }
        }
        std::vector<std::string> names;
        for (std::size_t i = 0; i < detail.attributeCount(cls); ++i) {
            const GeoAttribute& a = detail.attribute(cls, i);
            const bool isP = cls == eGeoAttribClassPoint && a.name() == GeoDetail::kPositionName;
            if (transformKind(a) == eTransformKindNone || isPackedIntrinsic(cls, a.name())) {
                continue;
            }
            if (isP || geoNameMatchesPattern(attributes, a.name())) {
                names.push_back(a.name());
            }
        }
        for (const std::string& name : names) {
            GeoAttribute* a = builder.attributeForWriting(cls, name);
            if (!a) {
                continue;
            }
            if (!transformAttribute(*a, selection, transformKind(*a), ctx, cancellation)) {
                return abortedWith();
            }
        }
    }

    const GeoDetail& detail = builder.detail();
    std::vector<std::pair<GeoOffset, GeoMatrix4>> packed;
    std::vector<GeoOffset> volumes;
    forEachSelected(detail, sel, eGeoAttribClassPrimitive, [&](GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if (geoPrimitiveIsPacked(type)) {
            packed.emplace_back(prim, geoMatrixMultiply(transform, geoPackedTransform(detail, prim)));
        } else if (type == eGeoPrimitiveVDB) {
            volumes.push_back(prim);
        }
    });
    for (const auto& [prim, m] : packed) {
        geoSetPackedTransform(builder, prim, m);
    }
    for (const GeoOffset prim : volumes) {
        if (cancellation.check()) {
            return abortedWith();
        }
        geoTransformVDB(builder, prim, transform);
    }

    return !cancellation.check() || abortedWith();
}

GeoTransform::GeoTransform(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoTransform::~GeoTransform()
{
}

const NodeSpec*
GeoTransform::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoTransform::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoTransformParamGroup);
    group->setHintToolTip(tr("The part of the geometry to transform, as a group pattern over the group type: numbers "
                             "and ranges (0-10, 0-20:2), group names, @attribute comparisons, ^ to remove from the "
                             "selection and ! to invert a term. Empty for everything.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;
    // The 3D view's top bar shows it as a tool option while the node's panel is open.
    group->setInViewerContextLabel(tr("Group"));
    addKnobToViewerUI(group);

    KnobChoicePtr groupType = createKnob<KnobChoice>(tr("Group Type").toStdString());
    groupType->setName(kGeoTransformParamGroupType);
    groupType->setHintToolTip(tr("Whether the group pattern selects points, edges or primitives.").toStdString());
    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                 tr("The selected points and the vertices and packed primitives on them.").toStdString()));
    types.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(),
                                 tr("The selected primitives and their vertices and points.").toStdString()));
    types.push_back(ChoiceOption("edges", tr("Edges").toStdString(),
                                 tr("The points at the ends of the selected edges, named by point paths such as p0-1-2 or edge groups.").toStdString()));
    types.push_back(ChoiceOption("guess", tr("Guess from Group").toStdString(),
                                 tr("The class the group pattern names: edge paths mean edges, a group name means the class that has it, "
                                    "and plain numbers mean primitives.")
                                     .toStdString()));
    groupType->populateChoices(types);
    groupType->setDefaultValue((int)eGeoGroupTypeGuess);
    groupType->setAnimationEnabled(false);
    page->addKnob(groupType);
    _groupType = groupType;

    _translate = createVectorKnob(this, page, tr("Translate"), kGeoTransformParamTranslate,
                                  tr("The move along the X, Y and Z axes, applied last."), 3, 0.);
    _rotate = createVectorKnob(this, page, tr("Rotate"), kGeoTransformParamRotate,
                               tr("Rotations about the X, Y and Z axes, in degrees, applied in the rotate order."), 3, 0.);
    _scale = createVectorKnob(this, page, tr("Scale"), kGeoTransformParamScale,
                              tr("Scale along the X, Y and Z axes, multiplied by the uniform scale."), 3, 1.);
    _uniformScale = createVectorKnob(this, page, tr("Uniform Scale"), kGeoTransformParamUniformScale,
                                     tr("Scale along every axis, multiplied into the scale."), 1, 1.);

    KnobChoicePtr rotateOrder = createKnob<KnobChoice>(tr("Rotate Order").toStdString());
    rotateOrder->setName(kGeoTransformParamRotateOrder);
    rotateOrder->setHintToolTip(tr("The order the three rotations are applied in: XYZ turns about X first, then Y, "
                                   "then Z.")
                                    .toStdString());
    std::vector<ChoiceOption> orders;
    for (const char* order : { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" }) {
        orders.push_back(ChoiceOption(order, order, ""));
    }
    rotateOrder->populateChoices(orders);
    rotateOrder->setDefaultValue((int)eGeoRotateOrderXYZ);
    rotateOrder->setAnimationEnabled(false);
    page->addKnob(rotateOrder);
    _rotateOrder = rotateOrder;

    _pivot = createVectorKnob(this, page, tr("Pivot"), kGeoTransformParamPivot,
                              tr("The point the rotation and scale are about."), 3, 0.);

    KnobButtonPtr centre = createKnob<KnobButton>(tr("Centre Pivot").toStdString());
    centre->setName(kGeoTransformParamCentrePivot);
    centre->setHintToolTip(tr("Sets the pivot to the centre of the bounds of the points the group selects, at the "
                              "current frame.")
                               .toStdString());
    page->addKnob(centre);
    _centrePivot = centre;
    centre->setInViewerContextLabel(tr("Centre Pivot"));
    addKnobToViewerUI(centre);

    KnobBoolPtr invert = createKnob<KnobBool>(tr("Invert Transform").toStdString());
    invert->setName(kGeoTransformParamInvertTransform);
    invert->setHintToolTip(tr("Applies the inverse of the transform, undoing what the same settings do.").toStdString());
    invert->setDefaultValue(false);
    invert->setAnimationEnabled(false);
    page->addKnob(invert);
    _invert = invert;

    KnobStringPtr attributes = createKnob<KnobString>(tr("Attributes").toStdString());
    attributes->setName(kGeoTransformParamAttributes);
    attributes->setHintToolTip(tr("The attributes besides P that follow the transform, as space-separated name "
                                  "patterns (* matches any run of characters, ^ excludes). Only attributes tagged as "
                                  "points, vectors, normals, quaternions or matrices can follow it.")
                                   .toStdString());
    attributes->setDefaultValue("*");
    attributes->setAnimationEnabled(false);
    page->addKnob(attributes);
    _attributes = attributes;

    KnobBoolPtr keep = createKnob<KnobBool>(tr("Keep Vector Lengths").toStdString());
    keep->setName(kGeoTransformParamKeepVectorLengths);
    keep->setHintToolTip(tr("Vector attributes keep their length and only turn; otherwise the scale stretches "
                            "them too. Normals always keep their length.")
                             .toStdString());
    keep->setDefaultValue(true);
    keep->setAnimationEnabled(false);
    page->addKnob(keep);
    _keepVectorLengths = keep;
}

bool
GeoTransform::getGeoNodeHandles(double time,
                                std::vector<GeoNodeHandle>* handles) const
{
    GeoTransformHandleKnobs knobs;
    knobs.translate = _translate.lock();
    knobs.rotate = _rotate.lock();
    knobs.scale = _scale.lock();
    knobs.uniformScale = _uniformScale.lock();
    knobs.pivot = _pivot.lock();
    KnobChoicePtr order = _rotateOrder.lock();
    KnobBoolPtr invert = _invert.lock();
    if (!knobs.translate || !knobs.rotate || !knobs.scale || !knobs.uniformScale || !knobs.pivot || !order || !invert) {
        return false;
    }
    handles->push_back(makeGeoTransformHandle(knobs, time, (GeoRotateOrderEnum)order->getValue(), invert->getValue()));

    return true;
}

bool
GeoTransform::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr button = _centrePivot.lock();
    if (!button || (k != button.get())) {
        return false;
    }
    std::string error;
    if (!centrePivot(&error)) {
        message(eMessageTypeWarning, error);
    }

    return true;
}

bool
GeoTransform::centrePivot(std::string* errorMessage)
{
    const double time = getCurrentTime();
    const ViewIdx view = getCurrentView();
    GeoDetailConstPtr input;
    if (const EffectInstancePtr source = getInput(0)) {
        std::string inputError;
        if (source->evaluateGeometry(EvaluateGeometryArgs(time, view), &input, &inputError) != eRenderRoIRetCodeOk) {
            *errorMessage = inputError.empty() ? tr("The input geometry could not be computed.").toStdString() : inputError;

            return false;
        }
    }
    const KnobDoublePtr pivot = _pivot.lock();
    const GeoTransformParams params = readParams(time, view);
    Selection sel;
    if (!pivot || !input) {
        *errorMessage = tr("There is no geometry to centre the pivot on.").toStdString();

        return false;
    }
    if (!selectForTransform(*input, params.group, params.groupType, &sel, errorMessage)) {
        return false;
    }
    std::array<double, 3> lo = { std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max() };
    std::array<double, 3> hi = { -lo[0], -lo[1], -lo[2] };
    bool any = false;
    forEachSelected(*input, sel, eGeoAttribClassPoint, [&](GeoOffset point) {
        const std::array<double, 3> p = input->pointPosition(point);
        for (int d = 0; d < 3; ++d) {
            lo[d] = std::min(lo[d], p[d]);
            hi[d] = std::max(hi[d], p[d]);
        }
        any = true;
    });
    if (!any) {
        *errorMessage = tr("The group selects no point to centre the pivot on.").toStdString();

        return false;
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    for (int d = 0; d < 3; ++d) {
        pivot->setValueFromPlugin((lo[d] + hi[d]) * 0.5, ViewSpec::all(), d);
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

GeoTransformParams
GeoTransform::readParams(double time,
                         ViewSpec view) const
{
    GeoTransformParams p;
    p.group = valueAt<std::string>(_group, p.group, time, view);
    const int groupType = valueAt<int>(_groupType, (int)p.groupType, time, view);
    if (groupType >= eGeoGroupTypePoints && groupType <= eGeoGroupTypeGuess) {
        p.groupType = (GeoGroupTypeEnum)groupType;
    }
    for (int d = 0; d < 3; ++d) {
        p.translate[d] = valueAt<double>(_translate, p.translate[d], time, view, d);
        p.rotate[d] = valueAt<double>(_rotate, p.rotate[d], time, view, d);
        p.scale[d] = valueAt<double>(_scale, p.scale[d], time, view, d);
        p.pivot[d] = valueAt<double>(_pivot, p.pivot[d], time, view, d);
    }
    p.uniformScale = valueAt<double>(_uniformScale, p.uniformScale, time, view);
    const int order = valueAt<int>(_rotateOrder, (int)p.rotateOrder, time, view);
    if (order >= eGeoRotateOrderXYZ && order <= eGeoRotateOrderZYX) {
        p.rotateOrder = (GeoRotateOrderEnum)order;
    }
    p.invert = valueAt<bool>(_invert, p.invert, time, view);
    p.attributes = valueAt<std::string>(_attributes, p.attributes, time, view);
    p.keepVectorLengths = valueAt<bool>(_keepVectorLengths, p.keepVectorLengths, time, view);

    return p;
}

StatusEnum
GeoTransform::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const GeoTransformParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [this, &params](GeoDetailBuilder& detail, std::string* error) {
        RenderCancellation cancel(this);
        try {
            return apply(detail, params, error, &cancel) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
