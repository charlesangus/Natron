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

#include "GeoInstanceOverlap.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef InstanceOverlap::Vec3 Vec3;

bool
fail(std::string* errorMessage,
     const std::string& message)
{
    if (errorMessage) {
        *errorMessage = message;
    }

    return false;
}

bool
isIntegerAttribute(const GeoAttribute& a)
{
    return !a.isArray() && ((a.storage() == eGeoStorageInt32) || (a.storage() == eGeoStorageInt64)) && (a.tupleSize() >= 1);
}

std::int64_t
integerValue(const GeoAttribute& a,
             GeoOffset offset)
{
    return a.storage() == eGeoStorageInt64 ? a.get<std::int64_t>((std::size_t)offset) : (std::int64_t)a.get<std::int32_t>((std::size_t)offset);
}

template <typename T>
T
choiceAt(const KnobChoiceWPtr& weak,
         T fallback,
         int last,
         double time,
         ViewSpec view)
{
    const KnobChoicePtr knob = weak.lock();
    const int value = knob ? knob->getValueAtTime(time, 0, view) : (int)fallback;

    return ((value >= 0) && (value <= last)) ? (T)value : fallback;
}
} // anonymous namespace

InstanceOverlap::Prototype
geoInstanceOverlapPrototype(const GeoDetailConstPtr& detail)
{
    if (!detail || ((detail->pointCount() == 0) && (detail->primitiveCount() == 0))) {
        return InstanceOverlap::Prototype();
    }
    bool pointsDescribeShape = true;
    detail->primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoPrimitiveTypeEnum type = detail->primitiveType(primitive);
        if (geoPrimitiveIsPacked(type) || (type == eGeoPrimitiveVDB)) {
            pointsDescribeShape = false;
        }
    });
    if (pointsDescribeShape) {
        std::vector<Vec3> points;
        points.reserve((std::size_t)detail->pointCount());
        detail->pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
            points.push_back(detail->pointPosition(point));
        });

        return InstanceOverlap::Prototype::fromPoints(std::move(points));
    }
    const GeoBounds bounds = geoDetailBounds(*detail);
    InstanceOverlap::Prototype prototype;
    prototype.boundsMin = bounds.min;
    prototype.boundsMax = bounds.max;

    return prototype;
}

bool
removeGeoInstanceOverlaps(GeoDetailBuilder& points,
                          std::span<const GeoDetailConstPtr> prototypes,
                          const GeoDetail* surface,
                          const GeoInstanceOverlapParams& params,
                          GeoInstanceOverlapReport* report,
                          std::string* errorMessage)
{
    GeoInstanceOverlapReport local;
    GeoInstanceOverlapReport& out = report ? *report : local;
    out = GeoInstanceOverlapReport();

    const GeoDetail& detail = points.detail();
    if (!params.outputGroup.empty() && !geoIsValidAttribName(params.outputGroup)) {
        return fail(errorMessage, "The Output Group \"" + params.outputGroup + "\" is not a valid group name: use letters, digits "
                                                                               "and underscores, not starting with a digit.");
    }

    const GeoAttribute* variant = detail.findAttribute(eGeoAttribClassPoint, kGeoInstanceOverlapVariantAttribute);
    if (!variant) {
        variant = detail.findAttribute(eGeoAttribClassPoint, kGeoInstanceOverlapPieceAttribute);
    }
    if (variant && !isIntegerAttribute(*variant)) {
        return fail(errorMessage, "The point attribute \"" + variant->name() + "\" must be an integer to number the Prototype "
                                                                               "each point copies.");
    }

    const GeoAttribute* priority = nullptr;
    if (params.priority != InstanceOverlap::Priority::Random) {
        priority = detail.findAttribute(eGeoAttribClassPoint, params.priorityAttribute);
        if (!priority || !geoIsNumeric(*priority)) {
            return fail(errorMessage, "The Points have no numeric point attribute \"" + params.priorityAttribute + "\" to use as "
                                                                                                                   "the Priority Attribute.");
        }
    }

    std::vector<GeoOffset> offsets;
    offsets.reserve((std::size_t)detail.pointCount());
    detail.pointMap().forEachLive([&offsets](GeoIndex, GeoOffset point) {
        offsets.push_back(point);
    });
    if (offsets.empty()) {
        return true;
    }

    std::vector<InstanceOverlap::Prototype> shapes;
    shapes.reserve(prototypes.size());
    for (const GeoDetailConstPtr& prototype : prototypes) {
        shapes.push_back(geoInstanceOverlapPrototype(prototype));
    }

    const std::size_t n = offsets.size();
    std::vector<InstanceOverlap::Instance> instances(n);
    // P minus the copy's placement, so a pushed placement maps back to a pushed P.
    std::vector<Vec3> placementToP(n);
    std::vector<double> priorityValues;
    if (priority) {
        priorityValues.resize(n);
    }
    const std::vector<Vec3> implicitNormals = geoCopyImplicitPointNormals(detail);
    double buffer[GeoAttribute::kMaxTupleSize];
    for (std::size_t i = 0; i < n; ++i) {
        const GeoOffset point = offsets[i];
        const GeoMatrix4 m = geoCopyPointTransform(detail, point, true, implicitNormals.empty() ? nullptr : &implicitNormals[(std::size_t)point]);
        InstanceOverlap::Instance& instance = instances[i];
        instance.position = { m[3], m[7], m[11] };
        instance.linear = { m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10] };
        const std::int64_t number = variant ? integerValue(*variant, point) : 0;
        if ((number < 0) || (number >= (std::int64_t)shapes.size())) {
            instance.prototype = (std::uint32_t)shapes.size();
            ++out.unmatched;
        } else {
            instance.prototype = (std::uint32_t)number;
        }
        const Vec3 p = detail.pointPosition(point);
        placementToP[i] = { p[0] - m[3], p[1] - m[7], p[2] - m[11] };
        if (priority) {
            geoReadNumeric(*priority, (std::size_t)point, std::span<double>(buffer, (std::size_t)priority->tupleSize()));
            priorityValues[i] = buffer[0];
        }
    }

    InstanceOverlap::Options options;
    options.padding = params.padding;
    options.mode = params.mode;
    options.priority = params.priority;
    options.priorityValues = priorityValues;
    options.seed = (std::uint32_t)params.seed;
    options.iterations = params.iterations;
    options.leftoverAction = params.leftoverAction;
    options.abortRequested = params.aborted;
    std::shared_ptr<const GeoBVH> bvh;
    if ((params.mode == InstanceOverlap::Mode::Push) && surface) {
        bvh = GeoBVH::forDetail(*surface);
        if (bvh && (bvh->triangleCount() > 0)) {
            const GeoBVH* tree = bvh.get();
            options.reproject = [tree, surface, &placementToP](std::size_t i, const Vec3& placement) {
                const Vec3& d = placementToP[i];
                const GeoBVH::Hit hit = tree->closest({ placement[0] + d[0], placement[1] + d[1], placement[2] + d[2] });
                InstanceOverlap::SurfacePoint out;
                if (hit.primitive < 0) {
                    out.position = placement;

                    return out;
                }
                out.position = { hit.position[0] - d[0], hit.position[1] - d[1], hit.position[2] - d[2] };
                std::array<GeoOffset, 3> vertices;
                std::array<double, 3> weights;
                if (tree->vertexWeights(hit.primitive, hit.uv, vertices, weights)) {
                    const Vec3 a = surface->pointPosition(surface->vertexPoint(vertices[0]));
                    const Vec3 b = surface->pointPosition(surface->vertexPoint(vertices[1]));
                    const Vec3 c = surface->pointPosition(surface->vertexPoint(vertices[2]));
                    const Vec3 ab { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
                    const Vec3 ac { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                    out.normal = { ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0] };
                }

                return out;
            };
        }
    }

    InstanceOverlap::Result result;
    try {
        const InstanceOverlap overlap(shapes, params.shape, params.upAxis);
        result = overlap.run(instances, options);
    } catch (const std::exception& e) {
        return fail(errorMessage, e.what());
    }
    if (result.aborted) {
        return fail(errorMessage, "aborted");
    }

    out.leftovers = result.leftovers.size();
    std::vector<GeoOffset> losers;
    std::vector<GeoOffset> grouped;
    for (std::size_t i = 0; i < n; ++i) {
        const bool removed = result.removed[i] != 0;
        const bool moved = result.moved[i] != 0;
        if (moved) {
            ++out.moved;
            const Vec3& placement = result.positions[i];
            const Vec3& d = placementToP[i];
            points.setPointPosition(offsets[i], placement[0] + d[0], placement[1] + d[1], placement[2] + d[2]);
        }
        if (removed) {
            ++out.removed;
            losers.push_back(offsets[i]);
        }
        if (removed || moved) {
            grouped.push_back(offsets[i]);
        }
    }
    if (!params.outputGroup.empty()) {
        GeoElementGroup& group = points.addGroup(eGeoAttribClassPoint, params.outputGroup);
        group.add(std::span<const GeoOffset>(grouped));
    } else if (!losers.empty()) {
        points.deletePoints(losers, eGeoPointDeleteDegenerate);
    }

    return true;
} // removeGeoInstanceOverlaps

GeoInstanceOverlap::GeoInstanceOverlap(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoInstanceOverlap::~GeoInstanceOverlap()
{
}

const NodeSpec*
GeoInstanceOverlap::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoInstanceOverlap::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    auto createChoice = [this, &page](const QString& label,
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
        page->addKnob(knob);

        return knob;
    };
    auto option = [](const char* id,
                     const QString& label,
                     const QString& toolTip) {
        return ChoiceOption(id, label.toStdString(), toolTip.toStdString());
    };

    _shape = createChoice(tr("Shape"), kGeoInstanceOverlapParamShape,
                          tr("The shape each copy is tested with. Every Prototype uses the same one."),
                          { option("orientedBox", tr("Oriented Box"), tr("The Prototype's bounding box, turned and scaled with the copy.")),
                            option("sphere", tr("Sphere"), tr("The sphere around the Prototype's bounding box centre through its farthest point, "
                                                              "scaled by the copy's largest scale.")),
                            option("footprint", tr("Footprint"), tr("A circle across the Up Axis through the copy's farthest point, ignoring "
                                                                    "height, for spacing canopies.")),
                            option("convexHull", tr("Convex Hull"), tr("The convex hull of the Prototype's points, turned and scaled with the "
                                                                       "copy. Tighter than a box and slower.")) },
                          (int)InstanceOverlap::Shape::OrientedBox);

    KnobDoublePtr padding = createKnob<KnobDouble>(tr("Padding").toStdString());
    padding->setName(kGeoInstanceOverlapParamPadding);
    padding->setHintToolTip(tr("How far apart copies must stay, in world units. Copies closer than this overlap.").toStdString());
    padding->setDefaultValue(0.);
    padding->setMinimum(0.);
    padding->setDisplayMinimum(0.);
    padding->setDisplayMaximum(1.);
    page->addKnob(padding);
    _padding = padding;

    _upAxis = createChoice(tr("Up Axis"), kGeoInstanceOverlapParamUpAxis,
                           tr("With Footprint: the axis height is measured along, which footprints ignore."),
                           { option("x", tr("X"), tr("+X is up.")),
                             option("y", tr("Y"), tr("+Y is up.")),
                             option("z", tr("Z"), tr("+Z is up.")) },
                           (int)InstanceOverlap::UpAxis::Y);

    _mode = createChoice(tr("Mode"), kGeoInstanceOverlapParamMode,
                         tr("What happens to overlapping copies."),
                         { option("remove", tr("Remove"), tr("Keeps copies in Priority order and removes each one that overlaps a copy "
                                                             "already kept.")),
                           option("push", tr("Push"), tr("Moves overlapping copies apart, onto the Surface when one is connected. Copies "
                                                         "still overlapping after Iterations are handled by Leftover Action.")) },
                         (int)InstanceOverlap::Mode::Remove);

    _priority = createChoice(tr("Priority"), kGeoInstanceOverlapParamPriority,
                             tr("The order copies are kept in when two overlap: the first one wins."),
                             { option("random", tr("Random"), tr("An order drawn from the Seed.")),
                               option("ascending", tr("Attribute Ascending"), tr("Smallest Priority Attribute first.")),
                               option("descending", tr("Attribute Descending"), tr("Largest Priority Attribute first, so with pscale "
                                                                                   "the biggest copies win.")) },
                             (int)InstanceOverlap::Priority::Random);

    KnobStringPtr priorityAttribute = createKnob<KnobString>(tr("Priority Attribute").toStdString());
    priorityAttribute->setName(kGeoInstanceOverlapParamPriorityAttribute);
    priorityAttribute->setHintToolTip(tr("The numeric point attribute the Attribute priorities sort by; its first component is used.")
                                          .toStdString());
    priorityAttribute->setDefaultValue("pscale");
    priorityAttribute->setAnimationEnabled(false);
    page->addKnob(priorityAttribute);
    _priorityAttribute = priorityAttribute;

    KnobIntPtr seed = createKnob<KnobInt>(tr("Seed").toStdString());
    seed->setName(kGeoInstanceOverlapParamSeed);
    seed->setHintToolTip(tr("Changes the Random priority and the direction Push separates copies on the same spot.").toStdString());
    seed->setDefaultValue(0);
    seed->setAnimationEnabled(false);
    page->addKnob(seed);
    _seed = seed;

    KnobIntPtr iterations = createKnob<KnobInt>(tr("Iterations").toStdString());
    iterations->setName(kGeoInstanceOverlapParamIterations);
    iterations->setHintToolTip(tr("With Push: how many rounds of separation run at most. More separates denser layouts, and is "
                                  "slower.")
                                   .toStdString());
    iterations->setDefaultValue(10);
    iterations->setMinimum(0);
    iterations->setDisplayMinimum(0);
    iterations->setDisplayMaximum(100);
    iterations->setAnimationEnabled(false);
    page->addKnob(iterations);
    _iterations = iterations;

    _leftoverAction = createChoice(tr("Leftover Action"), kGeoInstanceOverlapParamLeftoverAction,
                                   tr("With Push: what happens to copies still overlapping after the last iteration."),
                                   { option("remove", tr("Remove"), tr("Removes them in Priority order, as Remove does.")),
                                     option("keep", tr("Keep"), tr("Keeps them all, overlapping.")) },
                                   (int)InstanceOverlap::LeftoverAction::Remove);

    KnobStringPtr outputGroup = createKnob<KnobString>(tr("Output Group").toStdString());
    outputGroup->setName(kGeoInstanceOverlapParamOutputGroup);
    outputGroup->setHintToolTip(tr("Blank deletes the removed points. A name keeps every point, puts the removed and pushed ones in "
                                   "a point group of that name, to inspect or delete downstream.")
                                    .toStdString());
    outputGroup->setDefaultValue(std::string());
    outputGroup->setAnimationEnabled(false);
    page->addKnob(outputGroup);
    _outputGroup = outputGroup;

    updateVisibility();
} // GeoInstanceOverlap::initializeKnobs

void
GeoInstanceOverlap::updateVisibility()
{
    const KnobChoicePtr shape = _shape.lock();
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr priority = _priority.lock();
    if (!shape || !mode || !priority) {
        return;
    }
    const bool push = mode->getValue() == (int)InstanceOverlap::Mode::Push;
    if (const KnobChoicePtr upAxis = _upAxis.lock()) {
        upAxis->setSecret(shape->getValue() != (int)InstanceOverlap::Shape::Footprint);
    }
    if (const KnobStringPtr attribute = _priorityAttribute.lock()) {
        attribute->setSecret(priority->getValue() == (int)InstanceOverlap::Priority::Random);
    }
    if (const KnobIntPtr iterations = _iterations.lock()) {
        iterations->setSecret(!push);
    }
    if (const KnobChoicePtr leftover = _leftoverAction.lock()) {
        leftover->setSecret(!push);
    }
}

void
GeoInstanceOverlap::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoInstanceOverlap::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr shape = _shape.lock();
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr priority = _priority.lock();
    if ((shape && (k == shape.get())) || (mode && (k == mode.get())) || (priority && (k == priority.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

GeoInstanceOverlapParams
GeoInstanceOverlap::readParams(double time,
                               ViewSpec view) const
{
    GeoInstanceOverlapParams p;
    p.shape = choiceAt(_shape, p.shape, (int)InstanceOverlap::Shape::ConvexHull, time, view);
    p.upAxis = choiceAt(_upAxis, p.upAxis, (int)InstanceOverlap::UpAxis::Z, time, view);
    p.mode = choiceAt(_mode, p.mode, (int)InstanceOverlap::Mode::Push, time, view);
    p.priority = choiceAt(_priority, p.priority, (int)InstanceOverlap::Priority::Descending, time, view);
    p.leftoverAction = choiceAt(_leftoverAction, p.leftoverAction, (int)InstanceOverlap::LeftoverAction::Keep, time, view);
    if (const KnobDoublePtr padding = _padding.lock()) {
        p.padding = padding->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr attribute = _priorityAttribute.lock()) {
        p.priorityAttribute = attribute->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr seed = _seed.lock()) {
        p.seed = seed->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr iterations = _iterations.lock()) {
        p.iterations = iterations->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr group = _outputGroup.lock()) {
        p.outputGroup = group->getValueAtTime(time, 0, view);
    }

    return p;
}

StatusEnum
GeoInstanceOverlap::renderGeometry(const GeoRenderActionArgs& args,
                                   GeoDetailConstPtr* outputDetail,
                                   std::string* errorMessage)
{
    std::vector<GeoDetailConstPtr> prototypes;
    for (int i = 0; i < kGeoInstanceOverlapPrototypeCount; ++i) {
        if (GeoDetailConstPtr prototype = args.getInputDetail(2 + i)) {
            prototypes.push_back(std::move(prototype));
        }
    }
    if (prototypes.empty()) {
        if (errorMessage) {
            *errorMessage = tr("GeoInstanceOverlap needs geometry on at least one Prototype input.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoDetailConstPtr surface = args.getInputDetail(1);
    GeoInstanceOverlapParams params = readParams(args.time, args.view);
    params.aborted = [this]() {
        return aborted();
    };
    GeoInstanceOverlapReport report;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) { return removeGeoInstanceOverlaps(detail, prototypes, surface.get(), params, &report, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status != eStatusOK) {
        return status;
    }
    if (report.unmatched > 0) {
        setPersistentMessage(eMessageTypeWarning, tr("%1 point(s) have a variant or piece value naming no connected Prototype, and "
                                                     "never overlap.")
                                                      .arg((qulonglong)report.unmatched)
                                                      .toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // GeoInstanceOverlap::renderGeometry

NATRON_NAMESPACE_EXIT
