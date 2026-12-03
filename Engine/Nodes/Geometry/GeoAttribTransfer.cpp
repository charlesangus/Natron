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

#include "GeoAttribTransfer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

struct Sample {
    GeoOffset offset;
    double distance;
};

struct Binding {
    const GeoAttribute* source = nullptr;
    GeoAttribute* destination = nullptr;
};

struct PlannedAttribute {
    GeoAttribClassEnum cls;
    const GeoAttribute* source;
    GeoAttributeDesc destinationDesc;
    bool create;
};

double
distanceBetween(const Vec3& a,
                const Vec3& b)
{
    const double x = a[0] - b[0];
    const double y = a[1] - b[1];
    const double z = a[2] - b[2];

    return std::sqrt(x * x + y * y + z * z);
}

bool
isBlank(const std::string& pattern)
{
    return geoSplitPattern(pattern).empty();
}

double
fadeAt(double distance,
       bool limited,
       double radius,
       double blendWidth)
{
    if (!limited || !(blendWidth > 0.)) {
        return 1.;
    }
    const double inner = radius * (1. - std::min(blendWidth, 1.));
    if (distance <= inner) {
        return 1.;
    }

    return std::clamp((radius - distance) / (radius - inner), 0., 1.);
}

void
sampleWeights(const std::vector<Sample>& samples,
              GeoAttribTransferKernelEnum kernel,
              double scale,
              std::vector<double>& weights)
{
    const std::size_t n = samples.size();
    weights.assign(n, 1.);
    if (n > 1 && kernel == eGeoAttribTransferKernelInverseDistance) {
        constexpr double kExact = 1e-12;
        if (samples[0].distance <= kExact) {
            std::fill(weights.begin(), weights.end(), 0.);
            weights[0] = 1.;

            return;
        }
        for (std::size_t i = 0; i < n; ++i) {
            weights[i] = 1. / samples[i].distance;
        }
    } else if (n > 1 && kernel == eGeoAttribTransferKernelLinear && scale > 0.) {
        double total = 0.;
        for (std::size_t i = 0; i < n; ++i) {
            weights[i] = std::max(0., 1. - samples[i].distance / scale);
            total += weights[i];
        }
        if (!(total > 0.)) {
            std::fill(weights.begin(), weights.end(), 1.);
        }
    }
    double total = 0.;
    for (double w : weights) {
        total += w;
    }
    for (double& w : weights) {
        w /= total;
    }
}

void
transferAll(const std::vector<Binding>& bindings,
            std::size_t destinationOffset,
            std::span<const GeoOffset> sourceOffsets,
            std::span<const double> weights,
            double fade)
{
    for (const Binding& b : bindings) {
        geoTransferBlended(*b.destination, destinationOffset, *b.source, sourceOffsets, weights, fade);
    }
}

struct SurfaceSample {
    double distance = 0.;
    GeoOffset primitive = -1;
    std::array<GeoOffset, 3> vertices { -1, -1, -1 };
    std::array<double, 3> weights { 0., 0., 0. };
    int vertexCount = 0;
};
} // anonymous namespace

bool
geoAttribTransfer(GeoDetailBuilder& builder,
                  const GeoDetail& source,
                  const GeoAttribTransferParams& params,
                  std::string* errorMessage,
                  std::string* infoMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };

    const std::array<std::pair<GeoAttribClassEnum, const std::string*>, 4> patterns = { {
        { eGeoAttribClassPoint, &params.pointAttributes },
        { eGeoAttribClassVertex, &params.vertexAttributes },
        { eGeoAttribClassPrimitive, &params.primitiveAttributes },
        { eGeoAttribClassDetail, &params.detailAttributes },
    } };
    std::vector<PlannedAttribute> planned;
    for (const auto& [cls, pattern] : patterns) {
        for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
            const GeoAttribute& attribute = source.attribute(cls, i);
            if (cls == eGeoAttribClassPoint && attribute.name() == GeoDetail::kPositionName) {
                continue;
            }
            if (!geoNameMatchesPattern(*pattern, attribute.name())) {
                continue;
            }
            const GeoAttribute* existing = builder.detail().findAttribute(cls, attribute.name());
            if (existing && !geoPromotedDesc(existing->desc(), attribute.desc())) {
                return fail("Cannot transfer the attribute \"" + attribute.name() + "\": the source's is "
                            + geoKindOf(attribute.desc()) + " but the destination's is " + geoKindOf(existing->desc()) + ".");
            }
            planned.push_back({ cls, &attribute, existing ? existing->desc() : attribute.desc(), existing == nullptr });
        }
    }
    for (const PlannedAttribute& p : planned) {
        if (p.create) {
            GeoAttribute& created = geoConformAttribute(builder, p.cls, p.destinationDesc);
            geoFillWithDefaultOf(*p.source, created, 0, created.size());
        }
    }

    std::vector<Binding> bindings[kGeoAttribClassCount];
    for (const PlannedAttribute& p : planned) {
        GeoAttribute* destination = builder.attributeForWriting(p.cls, p.destinationDesc.name);
        if (destination) {
            bindings[p.cls].push_back({ p.source, destination });
        }
    }
    if (params.matchP) {
        bindings[eGeoAttribClassPoint].push_back({ &source.position(), &builder.positionForWriting() });
    }

    for (const Binding& b : bindings[eGeoAttribClassDetail]) {
        const std::size_t zero = 0;
        geoCopyAttributeElements(*b.source, std::span<const std::size_t>(&zero, 1), *b.destination, std::span<const std::size_t>(&zero, 1));
    }

    const bool limited = params.useDistanceThreshold;
    const double radius = limited ? std::max(0., params.distanceThreshold) : std::numeric_limits<double>::infinity();
    const double blendWidth = std::clamp(params.blendWidth, 0., 1.);
    const std::size_t maxSamples = (std::size_t)std::max(1, params.maxSampleCount);
    const bool sourceGrouped = !isBlank(params.sourceGroup);
    const bool surfaceClasses = !bindings[eGeoAttribClassVertex].empty() || !bindings[eGeoAttribClassPrimitive].empty();

    GeoElementMask sourcePrimitiveMask;
    GeoElementGroup sourcePrimitives;
    std::shared_ptr<const GeoBVH> bvh;
    std::shared_ptr<const GeoPointTree> tree;
    std::shared_ptr<const GeoReverseTopology> reverse;
    bool surfaceFromPoints = false;
    if (surfaceClasses) {
        if (sourceGrouped) {
            if (!geoSelectElements(source, eGeoAttribClassPrimitive, params.sourceGroup, &sourcePrimitiveMask, errorMessage)) {
                return false;
            }
            for (GeoOffset o : geoMaskedOffsets(sourcePrimitiveMask)) {
                sourcePrimitives.add(o);
            }
        }
        bvh = source.bvh();
        if (!bvh || bvh->triangleCount() == 0) {
            surfaceFromPoints = true;
            tree = source.pointTree();
            reverse = source.reverseTopology();
            if (infoMessage) {
                *infoMessage = "The source has no polygons: primitive and vertex attributes come from the primitives and vertices of the nearest points.";
            }
        }
    }

    auto locateSurface = [&](const Vec3& q, bool needVertices, SurfaceSample& out) {
        if (!surfaceFromPoints) {
            const GeoBVH::Hit hit = bvh->closest(q, radius, sourceGrouped ? &sourcePrimitives : nullptr);
            if (hit.primitive < 0) {
                return false;
            }
            out.distance = hit.distance;
            out.primitive = source.primitiveMap().offsetFromIndex(hit.primitive);
            if (needVertices) {
                if (!bvh->vertexWeights(hit.primitive, hit.uv, out.vertices, out.weights)) {
                    return false;
                }
                out.vertexCount = 3;
            }

            return true;
        }
        std::vector<GeoIndex> candidates;
        tree->within(q, radius, 0, candidates);
        std::vector<GeoOffset> primitives;
        for (GeoIndex index : candidates) {
            const GeoOffset point = source.pointMap().offsetFromIndex(index);
            if (needVertices) {
                for (GeoOffset vertex : reverse->pointVertices(point)) {
                    if (sourceGrouped && !sourcePrimitiveMask[(std::size_t)source.vertexPrimitive(vertex)]) {
                        continue;
                    }
                    out.vertices[0] = vertex;
                    out.weights[0] = 1.;
                    out.vertexCount = 1;
                    out.distance = distanceBetween(q, source.pointPosition(point));

                    return true;
                }
            } else {
                primitives.clear();
                reverse->pointPrimitives(point, source.topology(), primitives);
                for (GeoOffset primitive : primitives) {
                    if (sourceGrouped && !sourcePrimitiveMask[(std::size_t)primitive]) {
                        continue;
                    }
                    out.primitive = primitive;
                    out.distance = distanceBetween(q, source.pointPosition(point));

                    return true;
                }
            }
        }

        return false;
    };

    if (!bindings[eGeoAttribClassPrimitive].empty()) {
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.destinationGroup, &mask, errorMessage)) {
            return false;
        }
        const GeoDetail& d = builder.detail();
        d.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
            if (!mask[(std::size_t)prim]) {
                return;
            }
            const GeoVertexRange range = d.primitiveVertices(prim);
            if (range.count <= 0) {
                return;
            }
            Vec3 centroid { 0., 0., 0. };
            for (GeoOffset i = 0; i < range.count; ++i) {
                const Vec3 p = d.pointPosition(d.vertexPoint(range.start + i));
                for (int c = 0; c < 3; ++c) {
                    centroid[(std::size_t)c] += p[(std::size_t)c];
                }
            }
            for (double& c : centroid) {
                c /= (double)range.count;
            }
            SurfaceSample hit;
            if (!locateSurface(centroid, false, hit)) {
                return;
            }
            const GeoOffset from = hit.primitive;
            const double one = 1.;
            transferAll(bindings[eGeoAttribClassPrimitive], (std::size_t)prim, std::span<const GeoOffset>(&from, 1), std::span<const double>(&one, 1),
                        fadeAt(hit.distance, limited, radius, blendWidth));
        });
    }

    if (!bindings[eGeoAttribClassVertex].empty()) {
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassVertex, params.destinationGroup, &mask, errorMessage)) {
            return false;
        }
        const GeoDetail& d = builder.detail();
        d.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
            if (!mask[(std::size_t)vertex]) {
                return;
            }
            SurfaceSample hit;
            if (!locateSurface(d.pointPosition(d.vertexPoint(vertex)), true, hit)) {
                return;
            }
            transferAll(bindings[eGeoAttribClassVertex], (std::size_t)vertex,
                        std::span<const GeoOffset>(hit.vertices.data(), (std::size_t)hit.vertexCount),
                        std::span<const double>(hit.weights.data(), (std::size_t)hit.vertexCount),
                        fadeAt(hit.distance, limited, radius, blendWidth));
        });
    }

    if (!bindings[eGeoAttribClassPoint].empty()) {
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.destinationGroup, &mask, errorMessage)) {
            return false;
        }
        GeoElementMask sourceMask;
        if (sourceGrouped && !geoSelectElements(source, eGeoAttribClassPoint, params.sourceGroup, &sourceMask, errorMessage)) {
            return false;
        }
        const std::shared_ptr<const GeoPointTree> pointTree = source.pointTree();
        const std::int64_t gather = sourceGrouped ? 0 : (std::int64_t)maxSamples;
        const GeoDetail& d = builder.detail();
        std::vector<GeoIndex> found;
        std::vector<Sample> samples;
        std::vector<GeoOffset> offsets;
        std::vector<double> weights;
        d.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
            if (!mask[(std::size_t)point]) {
                return;
            }
            const Vec3 q = d.pointPosition(point);
            pointTree->within(q, radius, gather, found);
            samples.clear();
            for (GeoIndex index : found) {
                const GeoOffset offset = source.pointMap().offsetFromIndex(index);
                if (sourceGrouped && !sourceMask[(std::size_t)offset]) {
                    continue;
                }
                samples.push_back({ offset, distanceBetween(q, source.pointPosition(offset)) });
                if (samples.size() == maxSamples) {
                    break;
                }
            }
            if (samples.empty()) {
                return;
            }
            const double scale = limited ? radius : samples.back().distance;
            sampleWeights(samples, params.kernel, scale, weights);
            offsets.clear();
            for (const Sample& s : samples) {
                offsets.push_back(s.offset);
            }
            transferAll(bindings[eGeoAttribClassPoint], (std::size_t)point, offsets, weights,
                        fadeAt(samples.front().distance, limited, radius, blendWidth));
        });
    }

    return true;
} // geoAttribTransfer

GeoAttribTransfer::GeoAttribTransfer(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribTransfer::~GeoAttribTransfer()
{
}

const NodeSpec*
GeoAttribTransfer::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribTransfer::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    GeoAttribOps::GeoOpsKnobParent parent = page;

    auto createString = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::string& defaultValue) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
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
    const QString patternHelp = tr("Attribute names separated by spaces. * and ? are wildcards and a name starting with ^ is left out.");

    _destinationGroup = createString(tr("Destination Group"), kGeoAttribTransferParamDestinationGroup,
                                     tr("The Destination elements that receive attributes: a group pattern read over each attribute's own "
                                        "kind of element (group names, globs, element numbers, @attr comparisons, ! and ^). Empty is every element."),
                                     std::string());
    _sourceGroup = createString(tr("Source Group"), kGeoAttribTransferParamSourceGroup,
                                tr("The Source elements that give attributes: a group pattern read over points for point attributes and over "
                                   "primitives for vertex and primitive attributes. Empty is every element."),
                                std::string());

    GeoAttribOps::geoOpsAddSeparator(this, page, "attributesSeparator");
    _pointAttributes = createString(tr("Point Attributes"), kGeoAttribTransferParamPointAttributes,
                                    tr("The point attributes to transfer. ") + patternHelp, "Cd");
    _vertexAttributes = createString(tr("Vertex Attributes"), kGeoAttribTransferParamVertexAttributes,
                                     tr("The vertex attributes to transfer, interpolated over the Source's closest polygon. ") + patternHelp,
                                     std::string());
    _primitiveAttributes = createString(tr("Primitive Attributes"), kGeoAttribTransferParamPrimitiveAttributes,
                                        tr("The primitive attributes to transfer, taken from the Source primitive closest to each primitive's centre. ") + patternHelp,
                                        std::string());
    _detailAttributes = createString(tr("Detail Attributes"), kGeoAttribTransferParamDetailAttributes,
                                     tr("The detail attributes to copy as they are. ") + patternHelp, std::string());

    GeoAttribOps::geoOpsAddSeparator(this, page, "sampleSeparator");
    {
        KnobChoicePtr kernel = createKnob<KnobChoice>(tr("Kernel").toStdString());
        kernel->setName(kGeoAttribTransferParamKernel);
        kernel->setHintToolTip(tr("How several Source points are weighted when blended (Max Sample Count above 1).").toStdString());
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("inverseDistance", tr("Inverse Distance").toStdString(),
                                       tr("Weights fall off with the distance; a point right on a Source point takes its value.").toStdString()));
        options.push_back(ChoiceOption("linear", tr("Linear").toStdString(),
                                       tr("Weights fall off linearly to zero at the Distance Threshold, or at the farthest sample without one.").toStdString()));
        options.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Every sample counts the same.").toStdString()));
        kernel->populateChoices(options);
        kernel->setDefaultValue((int)eGeoAttribTransferKernelInverseDistance);
        kernel->setAnimationEnabled(false);
        page->addKnob(kernel);
        _kernel = kernel;
    }
    {
        KnobIntPtr count = createKnob<KnobInt>(tr("Max Sample Count").toStdString());
        count->setName(kGeoAttribTransferParamMaxSampleCount);
        count->setHintToolTip(tr("How many of the nearest Source points are blended into each Destination point. Vertices and primitives always "
                                 "read one surface location.")
                                  .toStdString());
        count->setDefaultValue(1);
        count->setMinimum(1);
        count->setDisplayMinimum(1);
        count->setDisplayMaximum(16);
        count->setAnimationEnabled(false);
        page->addKnob(count);
        _maxSampleCount = count;
    }
    _matchP = createToggle(tr("Match P"), kGeoAttribTransferParamMatchP,
                           tr("Also move each Destination point that finds a Source to that Source's position, as the position is blended."),
                           false);

    const KnobGroupPtr distanceLimitGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Distance Limit"), "distanceLimit", false);
    parent = distanceLimitGroup;
    _useDistanceThreshold = createToggle(tr("Use Distance Threshold"), kGeoAttribTransferParamUseDistanceThreshold,
                                         tr("Only transfer from Source elements within the Distance Threshold. Off, the nearest ones are used however far."),
                                         false);
    {
        KnobDoublePtr threshold = createKnob<KnobDouble>(tr("Distance Threshold").toStdString());
        threshold->setName(kGeoAttribTransferParamDistanceThreshold);
        threshold->setHintToolTip(tr("How far a Source element may be from a Destination element and still give it attributes.").toStdString());
        threshold->setDefaultValue(1.);
        threshold->setMinimum(0.);
        threshold->setDisplayMinimum(0.);
        threshold->setDisplayMaximum(10.);
        distanceLimitGroup->addKnob(threshold);
        _distanceThreshold = threshold;

        KnobDoublePtr blend = createKnob<KnobDouble>(tr("Blend Width").toStdString());
        blend->setName(kGeoAttribTransferParamBlendWidth);
        blend->setHintToolTip(tr("The fraction of the Distance Threshold, counted in from its edge, over which the transfer fades out to the "
                                 "Destination's own values. 0 is a hard edge.")
                                  .toStdString());
        blend->setDefaultValue(0.);
        blend->setMinimum(0.);
        blend->setMaximum(1.);
        blend->setDisplayMinimum(0.);
        blend->setDisplayMaximum(1.);
        distanceLimitGroup->addKnob(blend);
        _blendWidth = blend;
    }

    updateEnabled();
} // GeoAttribTransfer::initializeKnobs

void
GeoAttribTransfer::updateEnabled()
{
    const KnobBoolPtr use = _useDistanceThreshold.lock();
    const bool limited = use && use->getValue();
    if (const KnobDoublePtr threshold = _distanceThreshold.lock()) {
        threshold->setAllDimensionsEnabled(limited);
    }
    if (const KnobDoublePtr blend = _blendWidth.lock()) {
        blend->setAllDimensionsEnabled(limited);
    }
    if (const KnobChoicePtr kernel = _kernel.lock()) {
        const KnobIntPtr count = _maxSampleCount.lock();
        kernel->setAllDimensionsEnabled(count && count->getValue() > 1);
    }
}

void
GeoAttribTransfer::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoAttribTransfer::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr use = _useDistanceThreshold.lock();
    const KnobIntPtr count = _maxSampleCount.lock();
    if ((use && k == use.get()) || (count && k == count.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoAttribTransferParams
GeoAttribTransfer::readParams(double time,
                              ViewSpec view) const
{
    GeoAttribTransferParams p;
    auto text = [time, view](const KnobStringWPtr& weak,
                             std::string* out) {
        if (const KnobStringPtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    text(_destinationGroup, &p.destinationGroup);
    text(_sourceGroup, &p.sourceGroup);
    text(_pointAttributes, &p.pointAttributes);
    text(_vertexAttributes, &p.vertexAttributes);
    text(_primitiveAttributes, &p.primitiveAttributes);
    text(_detailAttributes, &p.detailAttributes);
    if (const KnobBoolPtr knob = _useDistanceThreshold.lock()) {
        p.useDistanceThreshold = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr knob = _distanceThreshold.lock()) {
        p.distanceThreshold = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr knob = _blendWidth.lock()) {
        p.blendWidth = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobChoicePtr knob = _kernel.lock()) {
        const int value = knob->getValueAtTime(time, 0, view);
        if (value >= (int)eGeoAttribTransferKernelInverseDistance && value <= (int)eGeoAttribTransferKernelUniform) {
            p.kernel = (GeoAttribTransferKernelEnum)value;
        }
    }
    if (const KnobIntPtr knob = _maxSampleCount.lock()) {
        p.maxSampleCount = knob->getValueAtTime(time, 0, view);
    }
    if (const KnobBoolPtr knob = _matchP.lock()) {
        p.matchP = knob->getValueAtTime(time, 0, view);
    }

    return p;
}

StatusEnum
GeoAttribTransfer::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(1);
    if (!source || !args.getInputDetail(0)) {
        if (errorMessage) {
            *errorMessage = tr("GeoAttribTransfer needs geometry on both its Destination and Source inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoAttribTransferParams params = readParams(args.time, args.view);
    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&source, &params, &info](GeoDetailBuilder& detail, std::string* error) { return geoAttribTransfer(detail, *source, params, error, &info) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (info.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeInfo, info);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
