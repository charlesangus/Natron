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

#include "GeoRay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

constexpr const char* kHitDistanceName = "dist";
constexpr const char* kHitPrimitiveName = "hitprim";
constexpr const char* kHitUVName = "hitprimuv";
constexpr const char* kNormalName = "N";

struct RayResult {
    GeoOffset point = -1;
    bool hit = false;
    GeoIndex primitive = -1;
    double distance = -1.;
    std::array<double, 2> uv { 0., 0. };
    Vec3 position { 0., 0., 0. };
    Vec3 normal { 0., 0., 0. };
    std::array<GeoOffset, 3> vertices { -1, -1, -1 };
    std::array<double, 3> weights { 0., 0., 0. };
    bool haveWeights = false;
};

struct Import {
    GeoAttribClassEnum sourceClass;
    const GeoAttribute* source;
    GeoAttribute* destination = nullptr;
    std::string name;
    GeoAttributeDesc destinationDesc;
    bool create;
};

Vec3
subtract(const Vec3& a,
         const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

double
lengthOf(const Vec3& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

Vec3
normalized(const Vec3& v)
{
    const double l = lengthOf(v);

    return l > 0. ? Vec3 { v[0] / l, v[1] / l, v[2] / l } : v;
}

bool
isNumericVector(const GeoAttribute* attribute)
{
    return attribute && geoIsNumeric(*attribute) && attribute->tupleSize() >= 3;
}

GeoAttribute&
outputAttribute(GeoDetailBuilder& builder,
                const GeoAttributeDesc& desc,
                double fill)
{
    const bool existed = builder.detail().findAttribute(eGeoAttribClassPoint, desc.name) != nullptr;
    GeoAttribute& attribute = geoConformAttribute(builder, eGeoAttribClassPoint, desc);
    if (!existed) {
        const std::vector<std::size_t> live = geoLiveOffsets(builder.detail().pointMap());
        const double values[3] = { fill, fill, 0. };
        for (std::size_t offset : live) {
            geoWriteNumeric(attribute, offset, std::span<const double>(values, (std::size_t)attribute.tupleSize()));
        }
    }

    return attribute;
}
} // anonymous namespace

bool
geoRay(GeoDetailBuilder& builder,
       const GeoDetail& collision,
       const GeoRayParams& params,
       std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };

    GeoElementMask mask;
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &mask, errorMessage)) {
        return false;
    }
    const std::shared_ptr<const GeoBVH> bvh = collision.bvh();
    if (!bvh || bvh->triangleCount() == 0) {
        return fail("The collision geometry has no polygons to cast rays at.");
    }
    const bool projection = params.method == eGeoRayMethodProjection;
    const GeoAttribute* directionAttribute = nullptr;
    if (projection && params.directionFrom == eGeoRayDirectionFromNormal) {
        directionAttribute = builder.detail().findAttribute(eGeoAttribClassPoint, kNormalName);
        if (!isNumericVector(directionAttribute)) {
            return fail("The geometry has no point normal attribute \"N\" to cast the rays along.");
        }
    }

    const double maxDistance = params.useMaxDistance ? std::max(0., params.maxDistance) : std::numeric_limits<double>::infinity();
    const GeoAttribute* collisionNormals = collision.findAttribute(eGeoAttribClassPoint, kNormalName);
    if (!isNumericVector(collisionNormals)) {
        collisionNormals = nullptr;
    }
    const bool wantNormal = params.pointIntersectionNormal;
    const bool importing = !geoSplitPattern(params.importAttributes).empty();

    std::vector<Import> imports;
    if (importing) {
        std::vector<std::string> seen;
        for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive }) {
            for (std::size_t i = 0; i < collision.attributeCount(cls); ++i) {
                const GeoAttribute& attribute = collision.attribute(cls, i);
                const std::string& name = attribute.name();
                if (name == GeoDetail::kPositionName || !geoNameMatchesPattern(params.importAttributes, name)
                    || std::find(seen.begin(), seen.end(), name) != seen.end()) {
                    continue;
                }
                seen.push_back(name);
                const GeoAttribute* existing = builder.detail().findAttribute(eGeoAttribClassPoint, name);
                if (existing && !geoPromotedDesc(existing->desc(), attribute.desc())) {
                    return fail("Cannot import the attribute \"" + name + "\": the collision's is " + geoKindOf(attribute.desc())
                                + " but the point attribute is " + geoKindOf(existing->desc()) + ".");
                }
                imports.push_back({ cls, &attribute, nullptr, name, existing ? existing->desc() : attribute.desc(), existing == nullptr });
            }
        }
    }

    // Every ray reads the input as it was, so all results are gathered before anything is written.
    std::vector<RayResult> results;
    {
        const GeoDetail& d = builder.detail();
        d.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
            if (!mask[(std::size_t)point]) {
                return;
            }
            RayResult r;
            r.point = point;
            const Vec3 p = d.pointPosition(point);
            GeoBVH::Hit hit;
            Vec3 liftDirection { 0., 0., 0. };
            if (projection) {
                Vec3 direction = params.direction;
                if (directionAttribute) {
                    double v[GeoAttribute::kMaxTupleSize];
                    geoReadNumeric(*directionAttribute, (std::size_t)point, std::span<double>(v, (std::size_t)directionAttribute->tupleSize()));
                    direction = { v[0], v[1], v[2] };
                }
                if (params.reverseRays) {
                    direction = { -direction[0], -direction[1], -direction[2] };
                }
                const double length = lengthOf(direction);
                const double reach = maxDistance - params.bias;
                if (length > 0. && std::isfinite(length) && !(reach < 0.)) {
                    direction = { direction[0] / length, direction[1] / length, direction[2] / length };
                    const Vec3 origin { p[0] + direction[0] * params.bias, p[1] + direction[1] * params.bias, p[2] + direction[2] * params.bias };
                    if (params.intersectFarthestSurface) {
                        hit = bvh->intersectFarthest(origin, direction, reach);
                    } else {
                        hit = bvh->intersect(origin, direction, reach);
                    }
                    liftDirection = { -direction[0], -direction[1], -direction[2] };
                }
            } else {
                hit = bvh->closest(p, maxDistance);
            }
            if (hit.primitive < 0) {
                results.push_back(r);

                return;
            }
            r.hit = true;
            r.primitive = hit.primitive;
            r.uv = hit.uv;
            r.position = hit.position;
            r.distance = lengthOf(subtract(hit.position, p));
            r.haveWeights = (wantNormal || importing) && bvh->vertexWeights(hit.primitive, hit.uv, r.vertices, r.weights);
            if (r.haveWeights && wantNormal) {
                Vec3 n { 0., 0., 0. };
                if (collisionNormals) {
                    for (int c = 0; c < 3; ++c) {
                        double v[GeoAttribute::kMaxTupleSize];
                        geoReadNumeric(*collisionNormals, (std::size_t)collision.vertexPoint(r.vertices[(std::size_t)c]),
                                       std::span<double>(v, (std::size_t)collisionNormals->tupleSize()));
                        for (int k = 0; k < 3; ++k) {
                            n[(std::size_t)k] += r.weights[(std::size_t)c] * v[k];
                        }
                    }
                } else {
                    const Vec3 a = collision.pointPosition(collision.vertexPoint(r.vertices[0]));
                    const Vec3 b = collision.pointPosition(collision.vertexPoint(r.vertices[1]));
                    const Vec3 c = collision.pointPosition(collision.vertexPoint(r.vertices[2]));
                    n = cross(subtract(b, a), subtract(c, a));
                }
                r.normal = normalized(n);
            }
            if (!projection) {
                const Vec3 away = subtract(p, hit.position);
                if (r.distance > 0.) {
                    liftDirection = { away[0] / r.distance, away[1] / r.distance, away[2] / r.distance };
                } else if (r.haveWeights) {
                    liftDirection = r.normal;
                }
            }
            if (params.transformPoints) {
                for (int c = 0; c < 3; ++c) {
                    const std::size_t k = (std::size_t)c;
                    r.position[k] = p[k] + (hit.position[k] - p[k]) * params.scale + liftDirection[k] * params.lift;
                }
            }
            results.push_back(r);
        });
    }

    for (Import& entry : imports) {
        GeoAttribute& created = geoConformAttribute(builder, eGeoAttribClassPoint, entry.destinationDesc);
        if (entry.create) {
            geoFillWithDefaultOf(*entry.source, created, 0, created.size());
        }
    }
    for (Import& entry : imports) {
        entry.destination = builder.attributeForWriting(eGeoAttribClassPoint, entry.name);
    }
    GeoAttribute* distance = params.putHitDistance
        ? &outputAttribute(builder, GeoAttributeDesc { kHitDistanceName, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false }, -1.)
        : nullptr;
    GeoAttribute* primitive = params.putHitPrimitive
        ? &outputAttribute(builder, GeoAttributeDesc { kHitPrimitiveName, eGeoStorageInt32, 1, eGeoTypeInfoNone, false }, -1.)
        : nullptr;
    GeoAttribute* uv = params.putHitUVW
        ? &outputAttribute(builder, GeoAttributeDesc { kHitUVName, eGeoStorageFloat32, 3, eGeoTypeInfoNone, false }, 0.)
        : nullptr;
    GeoAttribute* normal = wantNormal
        ? &outputAttribute(builder, GeoAttributeDesc { kNormalName, eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false }, 0.)
        : nullptr;
    if (distance) {
        distance = builder.attributeForWriting(eGeoAttribClassPoint, kHitDistanceName);
    }
    if (primitive) {
        primitive = builder.attributeForWriting(eGeoAttribClassPoint, kHitPrimitiveName);
    }
    if (uv) {
        uv = builder.attributeForWriting(eGeoAttribClassPoint, kHitUVName);
    }
    if (normal) {
        normal = builder.attributeForWriting(eGeoAttribClassPoint, kNormalName);
    }

    for (const RayResult& r : results) {
        const std::size_t offset = (std::size_t)r.point;
        if (distance) {
            const double v = r.hit ? r.distance : -1.;
            geoWriteNumeric(*distance, offset, std::span<const double>(&v, 1));
        }
        if (primitive) {
            primitive->set<std::int32_t>(offset, (std::int32_t)(r.hit ? r.primitive : -1));
        }
        if (uv) {
            const double v[3] = { r.hit ? r.uv[0] : 0., r.hit ? r.uv[1] : 0., 0. };
            geoWriteNumeric(*uv, offset, std::span<const double>(v, 3));
        }
        if (!r.hit) {
            continue;
        }
        if (normal && r.haveWeights) {
            geoWriteNumeric(*normal, offset, std::span<const double>(r.normal.data(), 3));
        }
        if (params.transformPoints) {
            builder.setPointPosition(r.point, r.position[0], r.position[1], r.position[2]);
        }
        if (!r.haveWeights) {
            continue;
        }
        for (const Import& entry : imports) {
            if (!entry.destination) {
                continue;
            }
            if (entry.sourceClass == eGeoAttribClassPrimitive) {
                const GeoOffset from = collision.primitiveMap().offsetFromIndex(r.primitive);
                const double one = 1.;
                geoTransferBlended(*entry.destination, offset, *entry.source, std::span<const GeoOffset>(&from, 1), std::span<const double>(&one, 1), 1.);
            } else if (entry.sourceClass == eGeoAttribClassVertex) {
                geoTransferBlended(*entry.destination, offset, *entry.source, r.vertices, r.weights, 1.);
            } else {
                const std::array<GeoOffset, 3> points = { collision.vertexPoint(r.vertices[0]), collision.vertexPoint(r.vertices[1]),
                                                          collision.vertexPoint(r.vertices[2]) };
                geoTransferBlended(*entry.destination, offset, *entry.source, points, r.weights, 1.);
            }
        }
    }

    return true;
} // geoRay

GeoRay::GeoRay(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoRay::~GeoRay()
{
}

const NodeSpec*
GeoRay::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoRay::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    GeoAttribOps::GeoOpsKnobParent parent = page;

    auto createToggle = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
    auto createDouble = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        int dimension,
                                        const std::array<double, 3>& defaults,
                                        double displayMinimum,
                                        double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString(), dimension);
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        for (int i = 0; i < dimension; ++i) {
            knob->setDefaultValue(defaults[(std::size_t)i], i);
            knob->setDisplayMinimum(displayMinimum, i);
            knob->setDisplayMaximum(displayMaximum, i);
        }
        parent.addKnob(knob);

        return knob;
    };
    auto createChoice = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::vector<ChoiceOption>& options,
                                        int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoRayParamGroup);
    group->setHintToolTip(tr("The points to cast rays from: a group pattern (group names, globs, point numbers, @attr comparisons, ! and ^). Empty is every point.").toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    GeoAttribOps::geoOpsAddSeparator(this, page, "methodSeparator");
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("minimumDistance", tr("Minimum Distance").toStdString(),
                                       tr("Each point goes to the closest point of the Collision surface.").toStdString()));
        options.push_back(ChoiceOption("projection", tr("Projection").toStdString(),
                                       tr("Each point is cast along a direction and goes to where it meets the Collision surface.").toStdString()));
        _method = createChoice(tr("Method"), kGeoRayParamMethod, tr("How the Collision surface is found from each point."), options,
                               (int)eGeoRayMethodProjection);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("vector", tr("Vector").toStdString(), tr("Every ray goes along the Direction.").toStdString()));
        options.push_back(ChoiceOption("normal", tr("Normal Attribute").toStdString(),
                                       tr("Each ray goes along its point's N.").toStdString()));
        _directionFrom = createChoice(tr("Direction From"), kGeoRayParamDirectionFrom, tr("Where the ray directions come from."), options,
                                      (int)eGeoRayDirectionFromVector);
    }
    _direction = createDouble(tr("Direction"), kGeoRayParamDirection, tr("The direction of every ray."), 3, { 0., -1., 0. }, -1., 1.);
    _reverseRays = createToggle(tr("Reverse Rays"), kGeoRayParamReverseRays, tr("Casts the rays the opposite way."), false);
    _intersectFarthestSurface = createToggle(tr("Intersect Farthest Surface"), kGeoRayParamIntersectFarthestSurface,
                                             tr("Takes the farthest surface along each ray instead of the nearest."), false);

    const KnobGroupPtr hitPlacementGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Hit Placement"), "hitPlacement", true);
    parent = hitPlacementGroup;
    _transformPoints = createToggle(tr("Transform Points"), kGeoRayParamTransformPoints,
                                    tr("Moves the points to their hits. Off, the points stay put and only the hit attributes are written."), true);
    _scale = createDouble(tr("Scale"), kGeoRayParamScale, tr("The fraction of the way to the hit that points move: 1 lands on the surface."),
                          1, { 1., 0., 0. }, 0., 1.);
    _lift = createDouble(tr("Lift"), kGeoRayParamLift, tr("How far points are lifted off the hit, back towards where the ray came from."),
                         1, { 0., 0., 0. }, -1., 1.);
    _bias = createDouble(tr("Bias"), kGeoRayParamBias,
                         tr("How far along the ray its start is moved before it is cast, to step off a surface a point sits on."),
                         1, { 0., 0., 0. }, -1., 1.);
    _pointIntersectionNormal = createToggle(tr("Point Intersection Normal"), kGeoRayParamPointIntersectionNormal,
                                            tr("Writes the Collision's normal at each hit to the point's N: its point N interpolated when it "
                                               "has one, else the face normal."),
                                            false);

    const KnobGroupPtr distanceLimitGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Distance Limit"), "distanceLimit", false);
    parent = distanceLimitGroup;
    _useMaxDistance = createToggle(tr("Use Max Distance"), kGeoRayParamUseMaxDistance,
                                   tr("Ignores hits farther from the point than Max Distance."), false);
    _maxDistance = createDouble(tr("Max Distance"), kGeoRayParamMaxDistance, tr("The farthest a hit may be from its point."),
                                1, { 1., 0., 0. }, 0., 10.);

    const KnobGroupPtr outputAttributesGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Output Attributes"), "outputAttributes", false);
    parent = outputAttributesGroup;
    _putHitDistance = createToggle(tr("Put Hit Distance"), kGeoRayParamPutHitDistance,
                                   tr("Writes the distance from each point to its hit to the point attribute dist, -1 for a miss."), false);
    _putHitPrimitive = createToggle(tr("Put Hit Primitive"), kGeoRayParamPutHitPrimitive,
                                    tr("Writes the number of the Collision primitive hit to the point attribute hitprim, -1 for a miss."), false);
    _putHitUVW = createToggle(tr("Put Hit UVW"), kGeoRayParamPutHitUVW,
                              tr("Writes the parametric position of the hit on its primitive to the point attribute hitprimuv."), false);

    KnobStringPtr importAttributes = createKnob<KnobString>(tr("Import Attributes").toStdString());
    importAttributes->setName(kGeoRayParamImportAttributes);
    importAttributes->setHintToolTip(tr("Collision attributes to interpolate at each hit and write to the point, as names separated by spaces. "
                                        "* and ? are wildcards and a name starting with ^ is left out.")
                                         .toStdString());
    importAttributes->setAnimationEnabled(false);
    outputAttributesGroup->addKnob(importAttributes);
    _importAttributes = importAttributes;

    updateEnabled();
} // GeoRay::initializeKnobs

void
GeoRay::updateEnabled()
{
    const KnobChoicePtr method = _method.lock();
    const bool projection = method && method->getValue() == (int)eGeoRayMethodProjection;
    const KnobChoicePtr from = _directionFrom.lock();
    const bool vector = !from || from->getValue() == (int)eGeoRayDirectionFromVector;
    if (from) {
        from->setAllDimensionsEnabled(projection);
    }
    if (const KnobDoublePtr direction = _direction.lock()) {
        direction->setAllDimensionsEnabled(projection && vector);
    }
    for (const KnobBoolPtr& knob : { _reverseRays.lock(), _intersectFarthestSurface.lock() }) {
        if (knob) {
            knob->setAllDimensionsEnabled(projection);
        }
    }
    if (const KnobDoublePtr bias = _bias.lock()) {
        bias->setAllDimensionsEnabled(projection);
    }
    const KnobBoolPtr use = _useMaxDistance.lock();
    if (const KnobDoublePtr maxDistance = _maxDistance.lock()) {
        maxDistance->setAllDimensionsEnabled(use && use->getValue());
    }
    const KnobBoolPtr transform = _transformPoints.lock();
    const bool moving = !transform || transform->getValue();
    for (const KnobDoublePtr& knob : { _scale.lock(), _lift.lock() }) {
        if (knob) {
            knob->setAllDimensionsEnabled(moving);
        }
    }
}

void
GeoRay::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoRay::knobChanged(KnobI* k,
                    ValueChangedReasonEnum /*reason*/,
                    ViewSpec /*view*/,
                    double /*time*/,
                    bool /*originatedFromMainThread*/)
{
    for (KnobIPtr knob : std::initializer_list<KnobIPtr> { _method.lock(), _directionFrom.lock(), _useMaxDistance.lock(), _transformPoints.lock() }) {
        if (knob && k == knob.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoRayParams
GeoRay::readParams(double time,
                   ViewSpec view) const
{
    GeoRayParams p;
    auto toggle = [time, view](const KnobBoolWPtr& weak,
                               bool* out) {
        if (const KnobBoolPtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    auto number = [time, view](const KnobDoubleWPtr& weak,
                               double* out) {
        if (const KnobDoublePtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    if (const KnobStringPtr knob = _group.lock()) {
        p.group = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr knob = _importAttributes.lock()) {
        p.importAttributes = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobChoicePtr knob = _method.lock()) {
        p.method = knob->getValueAtTime(time, 0, view) == (int)eGeoRayMethodMinimumDistance ? eGeoRayMethodMinimumDistance : eGeoRayMethodProjection;
    }
    if (const KnobChoicePtr knob = _directionFrom.lock()) {
        p.directionFrom = knob->getValueAtTime(time, 0, view) == (int)eGeoRayDirectionFromNormal ? eGeoRayDirectionFromNormal : eGeoRayDirectionFromVector;
    }
    if (const KnobDoublePtr knob = _direction.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.direction[(std::size_t)i] = knob->getValueAtTime(time, i, view);
        }
    }
    toggle(_reverseRays, &p.reverseRays);
    toggle(_intersectFarthestSurface, &p.intersectFarthestSurface);
    toggle(_pointIntersectionNormal, &p.pointIntersectionNormal);
    toggle(_transformPoints, &p.transformPoints);
    toggle(_useMaxDistance, &p.useMaxDistance);
    toggle(_putHitDistance, &p.putHitDistance);
    toggle(_putHitPrimitive, &p.putHitPrimitive);
    toggle(_putHitUVW, &p.putHitUVW);
    number(_scale, &p.scale);
    number(_lift, &p.lift);
    number(_bias, &p.bias);
    number(_maxDistance, &p.maxDistance);

    return p;
}

StatusEnum
GeoRay::renderGeometry(const GeoRenderActionArgs& args,
                       GeoDetailConstPtr* outputDetail,
                       std::string* errorMessage)
{
    const GeoDetailConstPtr collision = args.getInputDetail(1);
    if (!collision || !args.getInputDetail(0)) {
        if (errorMessage) {
            *errorMessage = tr("GeoRay needs geometry on both its Geometry and Collision inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoRayParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&collision, &params](GeoDetailBuilder& detail, std::string* error) { return geoRay(detail, *collision, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
