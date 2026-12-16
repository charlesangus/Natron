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

#include "Global/Macros.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(GeoScatter::kNodeSpec.outputKind == eDataKindGeometry, "GeoScatter produces geometry");

namespace {
// A unit grid of quads in the XY plane from (0, 0) to (1, 1), with vertex N = +Z and vertex uv.
GeoDetail
xyGrid(int cells)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            b.setPointPosition(first + j * (cells + 1) + i, (double)i / cells, (double)j / cells, 0.);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + 1, p + cells + 2, p + cells + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttributeDesc nDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false };
    GeoAttributeDesc uvDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false };
    GeoAttribute& n = b.addAttribute(eGeoAttribClassVertex, nDesc);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, uvDesc);
    for (std::size_t v = 0; v < corners.size(); ++v) {
        const std::array<double, 3> p = b.detail().pointPosition(corners[v]);
        const float up[3] = { 0.f, 0.f, 1.f };
        const float st[3] = { (float)p[0], (float)p[1], 0.f };
        n.setTuple<float>(v, std::span<const float>(up, 3));
        uv.setTuple<float>(v, std::span<const float>(st, 3));
    }

    return b.finish();
}

GeoDetail
scatter(const GeoDetail& input,
        const GeoScatterParams& params)
{
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(scatterGeometry(input, params, out, &error)) << error;

    return out.finish();
}

std::vector<std::array<double, 3>>
positions(const GeoDetail& d)
{
    std::vector<std::array<double, 3>> out;
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(d.pointPosition(offset));
    });

    return out;
}
} // anonymous namespace

TEST(GeoScatter, ExactCountOnTheGrid)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.count = 1000;
    const GeoDetail points = scatter(grid, params);

    EXPECT_EQ(1000, points.pointCount());
    EXPECT_EQ(0, points.primitiveCount());
    EXPECT_EQ(0, points.vertexCount());
    for (const std::array<double, 3>& p : positions(points)) {
        EXPECT_GE(p[0], -1e-6);
        EXPECT_LE(p[0], 1. + 1e-6);
        EXPECT_GE(p[1], -1e-6);
        EXPECT_LE(p[1], 1. + 1e-6);
        EXPECT_NEAR(0., p[2], 1e-6);
    }
}

TEST(GeoScatter, SameSeedSamePoints)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.count = 1000;
    params.seed = 7;
    const std::vector<std::array<double, 3>> a = positions(scatter(grid, params));
    const std::vector<std::array<double, 3>> b = positions(scatter(grid, params));
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i], b[i]);
    }

    params.seed = 8;
    const std::vector<std::array<double, 3>> c = positions(scatter(grid, params));
    ASSERT_EQ(a.size(), c.size());
    EXPECT_NE(a, c);
}

TEST(GeoScatter, DensityTimesArea)
{
    const GeoDetail grid = xyGrid(2);
    GeoScatterParams params;
    params.generateBy = eGeoScatterGenerateByDensity;
    params.density = 250.;

    EXPECT_EQ(250, scatter(grid, params).pointCount());
}

TEST(GeoScatter, InterpolatedNormalsAndSource)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.count = 1000;
    params.transferN = true;
    params.transferUV = true;
    params.outputSourcePrim = true;
    params.relaxPoints = true;
    params.relaxIterations = 5;
    const GeoDetail points = scatter(grid, params);

    const GeoAttribute* n = points.findAttribute(eGeoAttribClassPoint, "N");
    const GeoAttribute* uv = points.findAttribute(eGeoAttribClassPoint, "uv");
    const GeoAttribute* sourcePrim = points.findAttribute(eGeoAttribClassPoint, "sourceprim");
    ASSERT_NE(nullptr, n);
    ASSERT_NE(nullptr, uv);
    ASSERT_NE(nullptr, sourcePrim);
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_NEAR(0., n->get<float>((std::size_t)offset, 0), 1e-6);
        EXPECT_NEAR(0., n->get<float>((std::size_t)offset, 1), 1e-6);
        EXPECT_NEAR(1., n->get<float>((std::size_t)offset, 2), 1e-6);
        const std::array<double, 3> p = points.pointPosition(offset);
        EXPECT_NEAR(p[0], uv->get<float>((std::size_t)offset, 0), 1e-5);
        EXPECT_NEAR(p[1], uv->get<float>((std::size_t)offset, 1), 1e-5);
        EXPECT_NEAR(0., p[2], 1e-6);
        const std::int32_t prim = sourcePrim->get<std::int32_t>((std::size_t)offset);
        EXPECT_GE(prim, 0);
        EXPECT_LT(prim, 16);
        EXPECT_GE(p[0], (prim % 4) * 0.25 - 1e-6);
        EXPECT_LE(p[0], (prim % 4 + 1) * 0.25 + 1e-6);
    });
}

TEST(GeoScatter, GroupPatternSelectsPrimitives)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.count = 200;
    params.outputSourcePrim = true;

    params.group = "0-3";
    const GeoDetail first = scatter(grid, params);
    EXPECT_EQ(200, first.pointCount());
    const GeoAttribute* sourcePrim = first.findAttribute(eGeoAttribClassPoint, "sourceprim");
    ASSERT_NE(nullptr, sourcePrim);
    first.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_LT(sourcePrim->get<std::int32_t>((std::size_t)offset), 4);
    });

    params.group = "!0-3";
    const GeoDetail rest = scatter(grid, params);
    sourcePrim = rest.findAttribute(eGeoAttribClassPoint, "sourceprim");
    ASSERT_NE(nullptr, sourcePrim);
    rest.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_GE(sourcePrim->get<std::int32_t>((std::size_t)offset), 4);
    });

    params.group = "* ^0-11";
    const GeoDetail last = scatter(grid, params);
    sourcePrim = last.findAttribute(eGeoAttribClassPoint, "sourceprim");
    ASSERT_NE(nullptr, sourcePrim);
    last.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_GE(sourcePrim->get<std::int32_t>((std::size_t)offset), 12);
    });
}

TEST(GeoScatter, UnknownGroupSelectsNothing)
{
    const GeoDetail grid = xyGrid(2);
    GeoScatterParams params;
    params.group = "nothing";

    EXPECT_EQ(0, scatter(grid, params).pointCount());
}

TEST(GeoScatter, SourcePrimUVIsTheParametricUVOfTrianglesAndQuads)
{
    // A trapezoid, so the bilinear (u, v) is not an affine function of the position, and a triangle.
    const std::array<std::array<double, 3>, 7> corners = { {
        { 0., 0., 0. },
        { 2., 0., 0. },
        { 1.5, 1., 0. },
        { 0.5, 1., 0. },
        { 3., 0., 1. },
        { 4., 0., 1. },
        { 3., 2., 1. },
    } };
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)corners.size());
    for (std::size_t i = 0; i < corners.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, corners[i][0], corners[i][1], corners[i][2]);
    }
    const std::vector<std::int32_t> counts = { 4, 3 };
    const std::vector<GeoOffset> vertices = { first, first + 1, first + 2, first + 3, first + 4, first + 5, first + 6 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, vertices);
    const GeoDetail input = b.finish();

    GeoScatterParams params;
    params.count = 500;
    params.outputSourcePrim = true;
    params.outputSourcePrimUV = true;
    const GeoDetail points = scatter(input, params);

    const GeoAttribute* sourcePrim = points.findAttribute(eGeoAttribClassPoint, "sourceprim");
    const GeoAttribute* sourcePrimUV = points.findAttribute(eGeoAttribClassPoint, "sourceprimuv");
    ASSERT_NE(nullptr, sourcePrim);
    ASSERT_NE(nullptr, sourcePrimUV);
    int onQuad = 0;
    int onTriangle = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const double u = sourcePrimUV->get<float>((std::size_t)offset, 0);
        const double v = sourcePrimUV->get<float>((std::size_t)offset, 1);
        EXPECT_EQ(0.f, sourcePrimUV->get<float>((std::size_t)offset, 2));
        const std::array<double, 3> p = points.pointPosition(offset);
        std::array<double, 3> expected;
        if (sourcePrim->get<std::int32_t>((std::size_t)offset) == 0) {
            ++onQuad;
            EXPECT_GE(u, 0.);
            EXPECT_LE(u, 1.);
            EXPECT_GE(v, 0.);
            EXPECT_LE(v, 1.);
            for (int c = 0; c < 3; ++c) {
                expected[c] = (1. - u) * (1. - v) * corners[0][c] + u * (1. - v) * corners[1][c] + u * v * corners[2][c] + (1. - u) * v * corners[3][c];
            }
        } else {
            ++onTriangle;
            for (int c = 0; c < 3; ++c) {
                expected[c] = (1. - u - v) * corners[4][c] + u * corners[5][c] + v * corners[6][c];
            }
        }
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[c], p[c], 1e-5) << "point " << offset << " axis " << c;
        }
    });
    EXPECT_GT(onQuad, 0);
    EXPECT_GT(onTriangle, 0);
}

TEST(GeoScatter, WritesPscaleOnEveryPoint)
{
    const GeoDetail grid = xyGrid(2);
    GeoScatterParams params;
    params.count = 50;
    params.pscale = 0.25;
    const GeoDetail points = scatter(grid, params);

    const GeoAttribute* pscale = points.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_NE(nullptr, pscale);
    EXPECT_EQ(eGeoStorageFloat32, pscale->storage());
    int seen = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_FLOAT_EQ(0.25f, pscale->get<float>((std::size_t)offset));
        ++seen;
    });
    EXPECT_EQ(50, seen);
}

TEST(GeoScatter, CopiesNoStringAttributes)
{
    GeoDetailBuilder builder(xyGrid(2));
    GeoAttributeDesc desc;
    desc.storage = eGeoStorageString;
    desc.name = "path";
    GeoAttribute& path = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    desc.name = "name";
    GeoAttribute& name = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    desc.name = "usdmaterialpath";
    GeoAttribute& material = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    desc.name = "usdprimtype";
    GeoAttribute& type = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    builder.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset p) {
        path.setString(std::size_t(p), "/World/a");
        name.setString(std::size_t(p), "a");
        material.setString(std::size_t(p), "/World/Looks/m");
        type.setString(std::size_t(p), "Xform");
    });
    GeoScatterParams params;
    params.count = 20;
    const GeoDetail points = scatter(builder.finish(), params);

    EXPECT_EQ(20, points.pointCount());
    for (const char* other : { "path", "name", "usdmaterialpath", "usdprimtype" }) {
        EXPECT_EQ(nullptr, points.findAttribute(eGeoAttribClassPoint, other)) << other;
    }
}

TEST(GeoScatter, SamplesThenPscaleEqualsScatterGeometry)
{
    GeoDetailBuilder colored(xyGrid(4));
    GeoAttributeDesc cdDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false };
    GeoAttribute& cd = colored.addAttribute(eGeoAttribClassPoint, cdDesc);
    colored.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const std::array<double, 3> p = colored.detail().pointPosition(offset);
        const float rgb[3] = { (float)p[0], (float)p[1], 0.5f };
        cd.setTuple<float>((std::size_t)offset, std::span<const float>(rgb, 3));
    });
    const GeoDetail grid = colored.finish();

    GeoScatterParams params;
    params.count = 500;
    params.pscale = 0.125;
    params.transferN = true;
    params.transferUV = true;
    params.transferCd = true;
    params.outputSourcePrim = true;
    params.outputSourcePrimUV = true;
    const GeoDetail whole = scatter(grid, params);

    GeoDetailBuilder split;
    std::string error;
    ASSERT_TRUE(scatterSamples(grid, params, split, &error)) << error;
    EXPECT_EQ(nullptr, split.detail().findAttribute(eGeoAttribClassPoint, "pscale"));
    writeScatterPscale(split, params.pscale);
    const GeoDetail parts = split.finish();

    EXPECT_EQ(whole.pointCount(), parts.pointCount());
    EXPECT_NE(nullptr, parts.findAttribute(eGeoAttribClassPoint, "Cd"));
    EXPECT_EQ(whole.contentHash(), parts.contentHash());
}

TEST(GeoScatter, SampleCacheKeyIgnoresOnlyPscale)
{
    const U64 inputHash = 42;
    GeoScatterParams base;
    base.count = 100;

    const std::vector<std::pair<const char*, std::function<void(GeoScatterParams&)>>> changes = {
        { "group", [](GeoScatterParams& p) { p.group = "0-3"; } },
        { "generateBy", [](GeoScatterParams& p) { p.generateBy = eGeoScatterGenerateByDensity; } },
        { "count", [](GeoScatterParams& p) { p.count = 101; } },
        { "density", [](GeoScatterParams& p) { p.density = 11.; } },
        { "seed", [](GeoScatterParams& p) { p.seed = 1; } },
        { "relaxPoints", [](GeoScatterParams& p) { p.relaxPoints = true; } },
        { "relaxIterations", [](GeoScatterParams& p) { p.relaxIterations = 11; } },
        { "transferN", [](GeoScatterParams& p) { p.transferN = true; } },
        { "transferUV", [](GeoScatterParams& p) { p.transferUV = true; } },
        { "transferCd", [](GeoScatterParams& p) { p.transferCd = true; } },
        { "outputSourcePrim", [](GeoScatterParams& p) { p.outputSourcePrim = true; } },
        { "outputSourcePrimUV", [](GeoScatterParams& p) { p.outputSourcePrimUV = true; } },
    };

    GeoScatterSampleCache cache;
    EXPECT_TRUE(cache.find(inputHash, base) == NULL);
    EXPECT_EQ(0u, cache.hits());
    EXPECT_EQ(1u, cache.misses());

    const GeoDetailConstPtr samples = std::make_shared<const GeoDetail>(scatter(xyGrid(2), base));
    cache.store(inputHash, base, samples);

    GeoScatterParams pscaleOnly = base;
    pscaleOnly.pscale = 0.5;
    EXPECT_EQ(samples.get(), cache.find(inputHash, pscaleOnly).get());
    EXPECT_EQ(samples.get(), cache.find(inputHash, base).get());
    EXPECT_EQ(2u, cache.hits());
    EXPECT_EQ(1u, cache.misses());

    U64 misses = cache.misses();
    for (const auto& [name, change] : changes) {
        GeoScatterParams changed = base;
        change(changed);
        EXPECT_TRUE(cache.find(inputHash, changed) == NULL) << name;
        EXPECT_EQ(++misses, cache.misses()) << name;
    }
    EXPECT_TRUE(cache.find(inputHash + 1, base) == NULL);
    EXPECT_EQ(++misses, cache.misses());
    EXPECT_EQ(2u, cache.hits());

    GeoScatterParams seeded = base;
    seeded.seed = 3;
    cache.store(inputHash, seeded, samples);
    EXPECT_TRUE(cache.find(inputHash, base) == NULL);
    EXPECT_EQ(samples.get(), cache.find(inputHash, seeded).get());

    cache.clear();
    EXPECT_TRUE(cache.find(inputHash, seeded) == NULL);
}

class GeoScatterNodeTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _grid = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_grid != NULL);
        _nodes.push_back(_grid);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_grid->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeGrid);
    }

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        _grid.reset();
        BaseTest::TearDown();
    }

    // A GeoScatter on the grid: 20000 relaxed points carrying N and Cd.
    NodePtr createScatter(double pscale)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOSCATTER));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        connectNodes(_grid, node, 0, true);
        setInt(node, kGeoScatterParamCount, 20000);
        setBool(node, kGeoScatterParamRelaxPoints, true);
        setBool(node, kGeoScatterParamTransferN, true);
        setBool(node, kGeoScatterParamTransferCd, true);
        setDouble(node, kGeoScatterParamPscale, pscale);

        return node;
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static const GeoScatterSampleCache* cacheOf(const NodePtr& node)
    {
        const GeoScatter* effect = dynamic_cast<const GeoScatter*>(node->getEffectInstance().get());

        return effect ? &effect->sampleCache() : nullptr;
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error,
                                          bool byPassCache = false)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), byPassCache), detail, error);
    }

    NodePtr _grid;
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoScatterNodeTest, APscaleChangeDoesNotResample)
{
    NodePtr scatterNode = createScatter(0.01);
    ASSERT_TRUE(scatterNode != NULL);
    const GeoScatterSampleCache* cache = cacheOf(scatterNode);
    ASSERT_TRUE(cache != NULL);

    GeoDetailConstPtr first;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(scatterNode, 1., &first, &error)) << error;
    ASSERT_TRUE(first != NULL);
    ASSERT_EQ(20000, first->pointCount());
    EXPECT_EQ(1u, cache->misses());
    EXPECT_EQ(0u, cache->hits());

    setDouble(scatterNode, kGeoScatterParamPscale, 0.05);
    GeoDetailConstPtr second;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(scatterNode, 1., &second, &error)) << error;
    ASSERT_TRUE(second != NULL);
    EXPECT_EQ(1u, cache->misses());
    EXPECT_EQ(1u, cache->hits());

    const std::vector<std::array<double, 3>> firstPositions = positions(*first);
    EXPECT_EQ(firstPositions, positions(*second));
    const GeoAttribute* pscale = second->findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_NE(nullptr, pscale);
    int seen = 0;
    second->pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_FLOAT_EQ(0.05f, pscale->get<float>((std::size_t)offset));
        ++seen;
    });
    EXPECT_EQ(20000, seen);
    EXPECT_NE(nullptr, second->findAttribute(eGeoAttribClassPoint, "N"));

    NodePtr fresh = createScatter(0.05);
    ASSERT_TRUE(fresh != NULL);
    const GeoScatterSampleCache* freshCache = cacheOf(fresh);
    ASSERT_TRUE(freshCache != NULL);
    GeoDetailConstPtr freshDetail;
    // The geometry cache is keyed by node hash, not by node, so without the bypass the fresh
    // node would be served the first node's result and never reach its own sample cache.
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(fresh, 1., &freshDetail, &error, true /*byPassCache*/)) << error;
    ASSERT_TRUE(freshDetail != NULL);
    EXPECT_EQ(1u, freshCache->misses());
    EXPECT_EQ(0u, freshCache->hits());
    EXPECT_EQ(freshDetail->contentHash(), second->contentHash());

    setInt(scatterNode, kGeoScatterParamSeed, 5);
    GeoDetailConstPtr reseeded;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(scatterNode, 1., &reseeded, &error)) << error;
    ASSERT_TRUE(reseeded != NULL);
    EXPECT_EQ(2u, cache->misses());
    EXPECT_EQ(1u, cache->hits());
    EXPECT_NE(firstPositions, positions(*reseeded));

    KnobDoublePtr gridSize = std::dynamic_pointer_cast<KnobDouble>(_grid->getKnobByName(kGeoPrimitiveParamGridSize));
    ASSERT_TRUE(gridSize != NULL);
    gridSize->setValue(2., ViewSpec::all(), 0);
    gridSize->setValue(2., ViewSpec::all(), 1);
    GeoDetailConstPtr resized;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(scatterNode, 1., &resized, &error)) << error;
    ASSERT_TRUE(resized != NULL);
    EXPECT_EQ(3u, cache->misses());
    EXPECT_EQ(1u, cache->hits());
}
