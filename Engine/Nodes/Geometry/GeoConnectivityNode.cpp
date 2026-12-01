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

#include "GeoConnectivityNode.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
class DisjointSets {
public:
    explicit DisjointSets(std::size_t size)
        : _parent(size)
    {
        for (std::size_t i = 0; i < size; ++i) {
            _parent[i] = (std::int64_t)i;
        }
    }

    std::int64_t find(std::int64_t x)
    {
        while (_parent[(std::size_t)x] != x) {
            _parent[(std::size_t)x] = _parent[(std::size_t)_parent[(std::size_t)x]];
            x = _parent[(std::size_t)x];
        }

        return x;
    }

    void unite(std::int64_t a,
               std::int64_t b)
    {
        a = find(a);
        b = find(b);
        if (a != b) {
            _parent[(std::size_t)std::max(a, b)] = std::min(a, b);
        }
    }

private:
    std::vector<std::int64_t> _parent;
};

// Numbers the roots in the order of the lowest live offset that reaches them, so equal topology
// gives equal numbers.
struct Labeler {
    explicit Labeler(std::size_t offsetSize)
        : labels(offsetSize, -1)
    {
    }

    void assign(std::size_t offset,
                std::int64_t root)
    {
        const auto it = rootLabel.emplace(root, count);
        if (it.second) {
            ++count;
        }
        labels[offset] = it.first->second;
    }

    std::vector<std::int32_t> labels;
    std::map<std::int64_t, std::int32_t> rootLabel;
    std::int32_t count = 0;
};

// The identity of every vertex for connectivity: its point, or with uv the point and uv together.
bool
vertexKeys(const GeoDetail& detail,
           const GeoConnectivityNodeParams& params,
           std::vector<std::int64_t>& keys,
           std::size_t& keyCount,
           std::string* error)
{
    keys.assign(detail.elementOffsetSize(eGeoAttribClassVertex), -1);
    if (!params.useUVConnectivity) {
        detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
            keys[(std::size_t)v] = detail.vertexPoint(v);
        });
        keyCount = detail.elementOffsetSize(eGeoAttribClassPoint);

        return true;
    }
    const GeoAttribute* uv = detail.findAttribute(eGeoAttribClassVertex, params.uvAttribute);
    if (!uv) {
        *error = "The vertex attribute \"" + params.uvAttribute + "\" does not exist.";

        return false;
    }
    if (!GeoAttribOps::requireNumeric(*uv, error)) {
        return false;
    }
    if (uv->tupleSize() < 2) {
        *error = "The vertex attribute \"" + params.uvAttribute + "\" needs at least two components.";

        return false;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*uv, values);
    const std::size_t tupleSize = (std::size_t)uv->tupleSize();
    std::map<std::tuple<std::int64_t, double, double>, std::int64_t> ids;
    detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const auto it = ids.emplace(std::make_tuple((std::int64_t)detail.vertexPoint(v), values[(std::size_t)v * tupleSize], values[(std::size_t)v * tupleSize + 1]), (std::int64_t)ids.size());
        keys[(std::size_t)v] = it.first->second;
    });
    keyCount = ids.size();

    return true;
}

std::vector<std::int32_t>
pointLabels(const GeoDetail& detail,
            const std::vector<std::int64_t>& keys,
            std::size_t keyCount,
            bool useUV)
{
    if (!useUV) {
        return geoPointConnectivity(detail).labels;
    }
    DisjointSets sets(keyCount);
    std::vector<std::int64_t> firstKeyOfPoint(detail.elementOffsetSize(eGeoAttribClassPoint), -1);
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            sets.unite(keys[(std::size_t)range.start], keys[(std::size_t)v]);
        }
    });
    detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        std::int64_t& first = firstKeyOfPoint[(std::size_t)detail.vertexPoint(v)];
        if (first < 0) {
            first = keys[(std::size_t)v];
        }
    });
    Labeler labeler(detail.elementOffsetSize(eGeoAttribClassPoint));
    std::int64_t unused = (std::int64_t)keyCount;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::int64_t key = firstKeyOfPoint[(std::size_t)p];
        labeler.assign((std::size_t)p, key >= 0 ? sets.find(key) : unused++);
    });

    return labeler.labels;
}

std::vector<std::int32_t>
primitiveLabels(const GeoDetail& detail,
                const GeoConnectivityNodeParams& params,
                const std::vector<std::int64_t>& keys,
                std::size_t keyCount)
{
    if (!params.useUVConnectivity && params.primitiveConnection == eGeoConnectivitySharedPoints) {
        return geoPrimitiveConnectivity(detail).labels;
    }
    DisjointSets sets(detail.elementOffsetSize(eGeoAttribClassPrimitive));
    if (params.primitiveConnection == eGeoConnectivitySharedPoints) {
        std::vector<std::int64_t> firstPrimOfKey(keyCount, -1);
        detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                std::int64_t& first = firstPrimOfKey[(std::size_t)keys[(std::size_t)v]];
                if (first < 0) {
                    first = prim;
                } else {
                    sets.unite(first, prim);
                }
            }
        });
    } else {
        std::vector<std::tuple<std::int64_t, std::int64_t, std::int64_t>> edges;
        detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
            if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
                return;
            }
            const GeoVertexRange range = detail.primitiveVertices(prim);
            const GeoOffset segments = (type == eGeoPrimitivePolygon && range.count > 2) ? range.count : range.count - 1;
            for (GeoOffset i = 0; i < segments; ++i) {
                const std::int64_t a = keys[(std::size_t)(range.start + i)];
                const std::int64_t b = keys[(std::size_t)(range.start + (i + 1) % range.count)];
                if (a != b) {
                    edges.emplace_back(std::min(a, b), std::max(a, b), prim);
                }
            }
        });
        std::sort(edges.begin(), edges.end());
        for (std::size_t i = 1; i < edges.size(); ++i) {
            if (std::get<0>(edges[i]) == std::get<0>(edges[i - 1]) && std::get<1>(edges[i]) == std::get<1>(edges[i - 1])) {
                sets.unite(std::get<2>(edges[i]), std::get<2>(edges[i - 1]));
            }
        }
    }
    Labeler labeler(detail.elementOffsetSize(eGeoAttribClassPrimitive));
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        labeler.assign((std::size_t)prim, sets.find(prim));
    });

    return labeler.labels;
}
} // anonymous namespace

bool
geoComputeConnectivity(GeoDetailBuilder& builder,
                       const GeoConnectivityNodeParams& params,
                       std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        const GeoDetail& detail = builder.detail();
        const bool onPoints = params.type == eGeoConnectivityTypePoint;
        const GeoAttribClassEnum cls = onPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
        if (params.attribute.empty()) {
            return fail("The attribute name is empty.");
        }
        if (onPoints && params.attribute == GeoDetail::kPositionName) {
            return fail("The output attribute cannot be P.");
        }

        std::string error;
        std::vector<std::int64_t> keys;
        std::size_t keyCount = 0;
        if (!vertexKeys(detail, params, keys, keyCount, &error)) {
            return fail(error);
        }
        const std::vector<std::int32_t> labels = onPoints ? pointLabels(detail, keys, keyCount, params.useUVConnectivity) : primitiveLabels(detail, params, keys, keyCount);

        GeoAttributeDesc desc;
        desc.name = params.attribute;
        desc.storage = params.attributeType == eGeoConnectivityAttributeString ? eGeoStorageString : eGeoStorageInt32;
        GeoAttribute& output = builder.addAttribute(cls, desc);
        if (desc.storage == eGeoStorageString) {
            for (std::size_t o = 0; o < labels.size(); ++o) {
                if (labels[o] >= 0) {
                    output.setString(o, params.prefix + std::to_string(labels[o]));
                }
            }
        } else {
            GeoElementMask live(labels.size(), 0);
            for (std::size_t o = 0; o < labels.size(); ++o) {
                live[o] = labels[o] >= 0 ? 1 : 0;
            }
            GeoAttribOps::editSelected(output, live, [&](std::size_t offset, double* tuple) {
                tuple[0] = (double)labels[offset];
            });
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoComputeConnectivity

GeoConnectivityNode::GeoConnectivityNode(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoConnectivityNode::~GeoConnectivityNode()
{
}

const NodeSpec*
GeoConnectivityNode::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoConnectivityNode::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("point", tr("Point").toStdString(), tr("Number the points; two points are in one piece when a primitive uses both.").toStdString()));
    types.push_back(ChoiceOption("primitive", tr("Primitive").toStdString(), tr("Number the primitives; two primitives are in one piece when they touch.").toStdString()));
    _connectivityType = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Connectivity Type"), kGeoConnectivityParamConnectivityType,
                                                          tr("Which elements get a piece number."), types, 1);

    _attribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Attribute"), kGeoConnectivityParamAttribute,
                                                   tr("The attribute that receives the piece number."), "class");

    std::vector<ChoiceOption> attributeTypes;
    attributeTypes.push_back(ChoiceOption("integer", tr("Integer").toStdString(), tr("The piece number.").toStdString()));
    attributeTypes.push_back(ChoiceOption("string", tr("String").toStdString(), tr("The Prefix followed by the piece number.").toStdString()));
    _attributeType = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Attribute Type"), kGeoConnectivityParamAttributeType,
                                                       tr("Whether the attribute holds the piece number or text built from it."), attributeTypes, 0);

    _prefix = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Prefix"), kGeoConnectivityParamPrefix,
                                                tr("The text put before the piece number when the attribute type is String."), "piece");

    _useUVConnectivity = GeoAttribOps::geoOpsAddBoolKnob(this, page, tr("Use UV Connectivity"), kGeoConnectivityParamUseUVConnectivity,
                                                         tr("Treat vertices as the same only when they share a point and have the same uv, so the pieces "
                                                            "are the islands of the texture map."),
                                                         false);

    _uvAttribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("UV Attribute"), kGeoConnectivityParamUVAttribute,
                                                     tr("The vertex attribute that holds the uv."), "uv");

    std::vector<ChoiceOption> connections;
    connections.push_back(ChoiceOption("sharedPoints", tr("Shared Points").toStdString(), tr("Primitives touching at a single point are one piece.").toStdString()));
    connections.push_back(ChoiceOption("sharedEdges", tr("Shared Edges").toStdString(), tr("Primitives are one piece only when they share a whole edge.").toStdString()));
    _primitiveConnection = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Primitive Connection"), kGeoConnectivityParamPrimitiveConnection,
                                                             tr("What makes two primitives touch."), connections, 0);

    updateEnabled();
} // GeoConnectivityNode::initializeKnobs

void
GeoConnectivityNode::updateEnabled()
{
    const KnobChoicePtr type = _connectivityType.lock();
    const KnobChoicePtr attributeType = _attributeType.lock();
    const KnobBoolPtr useUV = _useUVConnectivity.lock();
    if (const KnobStringPtr prefix = _prefix.lock()) {
        prefix->setAllDimensionsEnabled(attributeType && attributeType->getValue() == (int)eGeoConnectivityAttributeString);
    }
    if (const KnobStringPtr uv = _uvAttribute.lock()) {
        uv->setAllDimensionsEnabled(useUV && useUV->getValue());
    }
    if (const KnobChoicePtr connection = _primitiveConnection.lock()) {
        connection->setAllDimensionsEnabled(!type || type->getValue() == (int)eGeoConnectivityTypePrimitive);
    }
}

void
GeoConnectivityNode::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoConnectivityNode::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum /*reason*/,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr type = _connectivityType.lock();
    const KnobChoicePtr attributeType = _attributeType.lock();
    const KnobBoolPtr useUV = _useUVConnectivity.lock();
    if ((type && k == type.get()) || (attributeType && k == attributeType.get()) || (useUV && k == useUV.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoConnectivityNodeParams
GeoConnectivityNode::readParams(double time,
                                ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoConnectivityNodeParams p;
    p.type = (GeoConnectivityTypeEnum)std::clamp(valueAt<KnobChoice, int>(_connectivityType, (int)p.type, time, view), (int)eGeoConnectivityTypePoint, (int)eGeoConnectivityTypePrimitive);
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, time, view);
    p.attributeType = (GeoConnectivityAttributeTypeEnum)std::clamp(valueAt<KnobChoice, int>(_attributeType, (int)p.attributeType, time, view), (int)eGeoConnectivityAttributeInteger, (int)eGeoConnectivityAttributeString);
    p.prefix = valueAt<KnobString, std::string>(_prefix, p.prefix, time, view);
    p.useUVConnectivity = valueAt<KnobBool, bool>(_useUVConnectivity, p.useUVConnectivity, time, view);
    p.uvAttribute = valueAt<KnobString, std::string>(_uvAttribute, p.uvAttribute, time, view);
    p.primitiveConnection = (GeoConnectivityConnectionEnum)std::clamp(valueAt<KnobChoice, int>(_primitiveConnection, (int)p.primitiveConnection, time, view), (int)eGeoConnectivitySharedPoints, (int)eGeoConnectivitySharedEdges);

    return p;
}

StatusEnum
GeoConnectivityNode::renderGeometry(const GeoRenderActionArgs& args,
                                    GeoDetailConstPtr* outputDetail,
                                    std::string* errorMessage)
{
    const GeoConnectivityNodeParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoComputeConnectivity(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
