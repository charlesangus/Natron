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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>
#include <QThreadPool>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/Pyro/PyroProject.h"
#include "Engine/Geo/Pyro/PyroShape.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroGuides.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
// Colours are stored as float32; the ramp is piecewise linear, so this is its precision.
constexpr float kRampPrecision = 1e-5f;

const std::vector<SparseTileCoord> kTiles = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 0, 0, 1 }, { 3, 2, 1 } };

// A field whose density rises linearly along each axis over its active tiles.
SparseTileField
rampField()
{
    SparseTileField field(kVoxel, { 0., 0., 0. });
    field.setActiveTiles(kTiles);
    const int density = field.addScalarField(kPyroDensityField, 0.f);
    for (const SparseTileCoord& c : kTiles) {
        for (int k = 0; k < kSparseTileDim; ++k) {
            for (int j = 0; j < kSparseTileDim; ++j) {
                for (int i = 0; i < kSparseTileDim; ++i) {
                    const int x = c.x * kSparseTileDim + i;
                    const int y = c.y * kSparseTileDim + j;
                    const int z = c.z * kSparseTileDim + k;
                    (void)field.setScalarValue(density, x, y, z, 0.01f * x + 0.02f * y + 0.005f * z);
                }
            }
        }
    }

    return field;
}

GeoDetail
guideOf(const SparseTileField& field,
        const PyroGuideSettings& settings,
        bool* drawn,
        std::string* note)
{
    GeoDetailBuilder builder;
    *drawn = pyroAppendGuide(builder, field, settings, note);

    return builder.finish();
}

std::vector<GeoOffset>
pointsOf(const GeoDetail& detail,
         GeoOffset prim)
{
    const GeoVertexRange range = detail.primitiveVertices(prim);
    std::vector<GeoOffset> points;
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        points.push_back(detail.vertexPoint(v));
    }

    return points;
}

std::tuple<long, long, long>
key(const std::array<double, 3>& p)
{
    return { std::lround(p[0] * 1e6), std::lround(p[1] * 1e6), std::lround(p[2] * 1e6) };
}

} // namespace

TEST(PyroGuides, ActiveRegionDrawsOneBoxPerActiveTile)
{
    const SparseTileField field = rampField();
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eActiveRegion;
    bool drawn = false;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_EQ((GeoIndex)(8 * kTiles.size()), detail.pointCount());
    EXPECT_EQ((GeoIndex)(6 * kTiles.size()), detail.primitiveCount());

    std::set<std::tuple<long, long, long>> corners;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        corners.insert(key(detail.pointPosition(pt)));
    });
    for (const SparseTileCoord& c : kTiles) {
        for (int corner = 0; corner < 8; ++corner) {
            const double half = 0.5;
            const std::array<double, 3> index = {
                (c.x + ((corner & 1) ? 1 : 0)) * (double)kSparseTileDim - half,
                (c.y + ((corner & 2) ? 1 : 0)) * (double)kSparseTileDim - half,
                (c.z + ((corner & 4) ? 1 : 0)) * (double)kSparseTileDim - half,
            };
            EXPECT_EQ(1u, corners.count(key(field.indexToWorld(index)))) << "tile " << c.x << " " << c.y << " " << c.z << " corner " << corner;
        }
    }
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(eGeoPrimitivePolyline, detail.primitiveType(prim));
    });
}

TEST(PyroGuides, PlaneTexelsEqualTheFieldSampledAtThePlane)
{
    const SparseTileField field = rampField();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eDensity;
    s.visualizeAs = PyroGuideVisualization::ePlane;
    s.plane = PyroGuidePlane::eXY;
    s.planePosition = { 5., 5., 0.62 };
    // Below every value, so every cell is drawn.
    s.range = { -1., 0.5 };
    s.divisions = { 24, 18, 7 };
    bool drawn = false;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_EQ((GeoIndex)(24 * 18), detail.primitiveCount());
    EXPECT_EQ((GeoIndex)(4 * 24 * 18), detail.pointCount());

    const GeoAttribute* value = detail.findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib);
    const GeoAttribute* cd = detail.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_TRUE(value != nullptr);
    ASSERT_TRUE(cd != nullptr);
    int checked = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        ASSERT_EQ(eGeoPrimitivePolygon, detail.primitiveType(prim));
        const std::vector<GeoOffset> points = pointsOf(detail, prim);
        ASSERT_EQ(4u, points.size());
        std::array<double, 3> centre = { 0., 0., 0. };
        for (const GeoOffset pt : points) {
            const std::array<double, 3> p = detail.pointPosition(pt);
            // Point positions are stored as float.
            EXPECT_FLOAT_EQ((float)s.planePosition[2], (float)p[2]);
            for (int a = 0; a < 3; ++a) {
                centre[a] += 0.25 * p[a];
            }
        }
        const float expected = field.sampleScalar(density, centre);
        const std::array<float, 3> color = pyroGuideColor(pyroGuideRampPosition(expected, s.range));
        for (const GeoOffset pt : points) {
            EXPECT_NEAR(expected, value->get<float>((std::size_t)pt), 1e-6f);
            std::array<float, 3> c;
            cd->getTuple<float>((std::size_t)pt, std::span<float>(c.data(), 3));
            for (int k = 0; k < 3; ++k) {
                EXPECT_NEAR(color[k], c[k], kRampPrecision);
            }
        }
        ++checked;
    });
    EXPECT_EQ(24 * 18, checked);
}

TEST(PyroGuides, PlaneCullsValuesBelowTheRange)
{
    const SparseTileField field = rampField();
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eDensity;
    s.planePosition = { 0., 0., 0.3 };
    s.range = { 0.2, 0.5 };
    s.divisions = { 16, 16, 16 };
    bool drawn = false;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    ASSERT_TRUE(drawn) << note;
    const GeoAttribute* value = detail.findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib);
    ASSERT_TRUE(value != nullptr);
    EXPECT_GT(detail.primitiveCount(), 0);
    EXPECT_LT(detail.primitiveCount(), 16 * 16);
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        EXPECT_GE(value->get<float>((std::size_t)pt), 0.2f);
    });
}

TEST(PyroGuides, TurbulencePlaneIsZeroOutsideTheInfluenceRange)
{
    const SparseTileField field = rampField();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    PyroShapeSettings shape;
    shape.turbulence.amount = 3.;
    shape.turbulence.noise.scale = 0.5f;
    shape.turbulence.thresholdField = kPyroDensityField;
    shape.turbulence.influenceRange = { 0.1, 1. };
    shape.turbulence.useAsRange = false;
    PyroShapeGuideSettings s;
    s.guide = PyroShapeGuide::eTurbulence;
    s.visualizeAs = PyroGuideVisualization::ePlane;
    s.plane = PyroGuidePlane::eXY;
    s.planePosition = { 0., 0., 0.3 };
    // Below every strength, so every cell is drawn, zeros included.
    s.range = { -1., 1. };
    s.divisions = { 24, 24, 24 };
    GeoDetailBuilder builder;
    std::string note;
    const bool drawn = pyroAppendShapeGuide(builder, field, s, shape, PyroHourglassSettings(), 0.5, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_TRUE(note.empty()) << note;
    const GeoDetail detail = builder.finish();
    const GeoAttribute* value = detail.findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib);
    ASSERT_TRUE(value != nullptr);
    int outside = 0;
    int inside = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const std::vector<GeoOffset> points = pointsOf(detail, prim);
        ASSERT_EQ(4u, points.size());
        std::array<double, 3> centre = { 0., 0., 0. };
        for (const GeoOffset pt : points) {
            const std::array<double, 3> p = detail.pointPosition(pt);
            for (int a = 0; a < 3; ++a) {
                centre[a] += 0.25 * p[a];
            }
        }
        const float threshold = field.sampleScalar(density, centre);
        const float strength = value->get<float>((std::size_t)points[0]);
        // Cells straddling the range's edge could go either way.
        if (threshold < 0.099f) {
            EXPECT_EQ(0.f, strength) << threshold;
            ++outside;
        } else if (threshold > 0.101f) {
            EXPECT_GT(strength, 0.f) << threshold;
            ++inside;
        }
    });
    EXPECT_GT(outside, 0);
    EXPECT_GT(inside, 0);
}

TEST(PyroGuides, ShreddingGuideWithoutItsThresholdFieldDrawsZero)
{
    const SparseTileField field = rampField();
    ASSERT_LT(field.scalarFieldIndex(kPyroTemperatureField), 0);
    PyroShapeSettings shape;
    shape.shredding.amount = 3.;
    shape.shredding.noise.scale = 0.5f;
    shape.shredding.thresholdField = kPyroTemperatureField;
    PyroShapeGuideSettings s;
    s.guide = PyroShapeGuide::eShredding;
    s.visualizeAs = PyroGuideVisualization::ePlane;
    s.plane = PyroGuidePlane::eXY;
    s.planePosition = { 0., 0., 0.3 };
    s.range = { -1., 1. };
    s.divisions = { 8, 8, 8 };
    GeoDetailBuilder builder;
    std::string note;
    const bool drawn = pyroAppendShapeGuide(builder, field, s, shape, PyroHourglassSettings(), 0.5, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_NE(std::string::npos, note.find(kPyroTemperatureField)) << note;
    EXPECT_NE(std::string::npos, note.find("shredding is off")) << note;
    const GeoDetail detail = builder.finish();
    const GeoAttribute* value = detail.findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib);
    ASSERT_TRUE(value != nullptr);
    int points = 0;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        EXPECT_EQ(0.f, value->get<float>((std::size_t)pt));
        ++points;
    });
    EXPECT_GT(points, 0);
}

TEST(PyroGuides, ThreeDPointsLieInActiveTiles)
{
    const SparseTileField field = rampField();
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eDensity;
    s.visualizeAs = PyroGuideVisualization::e3D;
    s.range = { 0., 1. };
    s.divisions = { 12, 9, 6 };
    bool drawn = false;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_EQ(0, detail.primitiveCount());
    EXPECT_GT(detail.pointCount(), 0);
    ASSERT_TRUE(detail.findAttribute(eGeoAttribClassPoint, "pscale") != nullptr);
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        const std::array<double, 3> index = field.worldToIndex(detail.pointPosition(pt));
        const SparseTileCoord tile = {
            (int)std::floor((std::floor(index[0] + 0.5)) / kSparseTileDim),
            (int)std::floor((std::floor(index[1] + 0.5)) / kSparseTileDim),
            (int)std::floor((std::floor(index[2] + 0.5)) / kSparseTileDim),
        };
        EXPECT_TRUE(field.isTileActive(tile));
    });
}

TEST(PyroGuides, VelocityDrawsLinesAsFarAsOneFrameCarries)
{
    SparseTileField field = rampField();
    for (int k = 0; k < 2 * kSparseTileDim; ++k) {
        for (int j = 0; j < 2 * kSparseTileDim; ++j) {
            for (int i = 0; i < 2 * kSparseTileDim + 1; ++i) {
                (void)field.setVelocityValue(0, i, j, k, 2.f);
            }
        }
    }
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eVelocity;
    s.planePosition = { 0., 0., 0.4 };
    s.range = { 1., 3. };
    s.divisions = { 8, 8, 8 };
    s.lineSeconds = 0.25;
    bool drawn = false;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    ASSERT_TRUE(drawn) << note;
    EXPECT_GT(detail.primitiveCount(), 0);
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        ASSERT_EQ(eGeoPrimitivePolyline, detail.primitiveType(prim));
        const std::vector<GeoOffset> points = pointsOf(detail, prim);
        ASSERT_EQ(2u, points.size());
        const std::array<double, 3> from = detail.pointPosition(points[0]);
        const std::array<double, 3> to = detail.pointPosition(points[1]);
        const SparseTileVec3f v = field.sampleVelocity(from);
        for (int a = 0; a < 3; ++a) {
            EXPECT_NEAR(from[a] + v[a] * s.lineSeconds, to[a], 1e-6);
        }
    });
}

TEST(PyroGuides, AFieldNotSimulatedDrawsNothingAndSaysWhy)
{
    const SparseTileField field = rampField();
    PyroGuideSettings s;
    s.guide = PyroFieldGuide::eFlame;
    bool drawn = true;
    std::string note;
    const GeoDetail detail = guideOf(field, s, &drawn, &note);
    EXPECT_FALSE(drawn);
    EXPECT_EQ(0, detail.pointCount());
    EXPECT_NE(std::string::npos, note.find("Create Flame Field"));

    s.guide = PyroFieldGuide::eDivergence;
    (void)guideOf(field, s, &drawn, &note);
    EXPECT_FALSE(drawn);
    EXPECT_NE(std::string::npos, note.find("Add Expansion"));

    s.guide = PyroFieldGuide::eNone;
    const GeoDetail none = guideOf(field, s, &drawn, &note);
    EXPECT_FALSE(drawn);
    EXPECT_TRUE(note.empty());
    EXPECT_EQ(0, none.pointCount());
}

TEST(PyroGuides, ComputeRangeKeepsTheRangeOnAnEmptyField)
{
    SparseTileField empty(kVoxel, { 0., 0., 0. });
    (void)empty.addScalarField(kPyroDensityField, 0.f);
    std::array<double, 2> range = { 0.25, 0.75 };
    EXPECT_FALSE(pyroGuideComputeRange(empty, PyroFieldGuide::eDensity, range));
    EXPECT_EQ(0.25, range[0]);
    EXPECT_EQ(0.75, range[1]);

    const SparseTileField field = rampField();
    EXPECT_FALSE(pyroGuideComputeRange(field, PyroFieldGuide::eActiveRegion, range));
    EXPECT_FALSE(pyroGuideComputeRange(field, PyroFieldGuide::eFlame, range));
    EXPECT_EQ(0.25, range[0]);

    ASSERT_TRUE(pyroGuideComputeRange(field, PyroFieldGuide::eDensity, range));
    EXPECT_NEAR(0., range[0], 1e-6);
    // The voxel of tile (3, 2, 1) farthest from the origin: x = 31, y = 23, z = 15.
    EXPECT_NEAR(0.01 * 31 + 0.02 * 23 + 0.005 * 15, range[1], 1e-5);

    ASSERT_TRUE(pyroGuideComputeRange(field, PyroFieldGuide::eVelocity, range));
    EXPECT_NEAR(0., range[0], 1e-6);
    EXPECT_NEAR(0., range[1], 1e-6);
}

TEST(PyroGuides, ColorRampRunsBlueToRed)
{
    const std::array<float, 3> low = pyroGuideColor(0.f);
    const std::array<float, 3> high = pyroGuideColor(1.f);
    EXPECT_FLOAT_EQ(1.f, low[2]);
    EXPECT_FLOAT_EQ(0.f, low[0]);
    EXPECT_FLOAT_EQ(1.f, high[0]);
    EXPECT_FLOAT_EQ(0.f, high[2]);
    EXPECT_FLOAT_EQ(0.f, pyroGuideRampPosition(-5., { 0., 1. }));
    EXPECT_FLOAT_EQ(0.5f, pyroGuideRampPosition(0.5, { 0., 1. }));
    EXPECT_FLOAT_EQ(1.f, pyroGuideRampPosition(2., { 1., 1. }));
}

class PyroGuidesNodeTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A PyroSolver of 0.2 voxels sourcing a fog sphere of radius 0.5 around the origin.
    NodePtr solverOnSphere()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!sphere || !volume || !node) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, 0.2);
        connectNodes(volume, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, 0.2);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }

        return node;
    }

    static std::shared_ptr<PyroSolver> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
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
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value,
                       int dimension = 0)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroGuidesNodeTest, TheOutputHoldsNoGuideWhateverTheSetting)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const PyroFieldGuide guides[] = { PyroFieldGuide::eNone, PyroFieldGuide::eDensity, PyroFieldGuide::eVelocity, PyroFieldGuide::eActiveRegion };
    const PyroGuideVisualization visualizations[] = { PyroGuideVisualization::e3D, PyroGuideVisualization::ePlane };
    for (PyroGuideVisualization visualization : visualizations) {
        setChoice(node, kPyroSolverParamVisualizeAs, (int)visualization);
        for (PyroFieldGuide guide : guides) {
            setChoice(node, kPyroSolverParamFieldGuide, (int)guide);
            GeoDetailConstPtr detail;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
            ASSERT_TRUE(detail != NULL);
            EXPECT_FALSE(detail->primitiveMap().empty());
            detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                EXPECT_EQ(eGeoPrimitiveVDB, detail->primitiveType(prim)) << "guide " << (int)guide << ", visualized as " << (int)visualization;
            });
            EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib) == nullptr);
        }
    }
    // Guide edits are outside the hash: the frames solved first are the ones every pull reads.
    EXPECT_EQ(2u, solver(node)->getSolvedFrameCount());
}

TEST_F(PyroGuidesNodeTest, GuideKnobsLeaveTheHashAlone)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const U64 before = pyro->getHash();
    setChoice(node, kPyroSolverParamFieldGuide, (int)PyroFieldGuide::eDensity);
    setChoice(node, kPyroSolverParamVisualizeAs, (int)PyroGuideVisualization::e3D);
    setChoice(node, kPyroSolverParamPlaneOrientation, 1);
    setDouble(node, kPyroSolverParamPlanePosition, 0.1, 2);
    setDouble(node, kPyroSolverParamGuideRange, 0.5, 1);
    setInt(node, kPyroSolverParamGuideDivisions, 12, 0);
    EXPECT_EQ(before, pyro->getHash());
}

TEST_F(PyroGuidesNodeTest, ShapeGuideKnobsLeaveTheHashAlone)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const U64 before = pyro->getHash();
    setChoice(node, kPyroSolverParamShapeGuide, (int)PyroShapeGuide::eTurbulence);
    setChoice(node, kPyroSolverParamShapeGuideVisualizeAs, (int)PyroGuideVisualization::e3D);
    setChoice(node, kPyroSolverParamShapeGuidePlaneOrientation, 2);
    setDouble(node, kPyroSolverParamShapeGuidePlanePosition, 0.1, 1);
    setDouble(node, kPyroSolverParamShapeGuideRange, 2., 1);
    setInt(node, kPyroSolverParamShapeGuideDivisions, 12, 2);
    EXPECT_EQ(before, pyro->getHash());
}

TEST_F(PyroGuidesNodeTest, HourglassKnobsReachTheStepSettings)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const PyroHourglassSettings defaults = pyro->readStepSettings(1.).project.hourglass;
    EXPECT_EQ(0., defaults.amount);
    EXPECT_FALSE(defaults.scaleByDivergence);
    EXPECT_FALSE(defaults.relativeDivergence);
    EXPECT_EQ(1., defaults.divergenceScale);

    setDouble(node, kPyroSolverParamHourglassAmount, 0.75);
    setBool(node, kPyroSolverParamHourglassScaleByDivergence, true);
    setBool(node, kPyroSolverParamHourglassUseRelativeDivergence, true);
    setDouble(node, kPyroSolverParamHourglassDivergenceScale, 2.5);
    const PyroHourglassSettings set = pyro->readStepSettings(1.).project.hourglass;
    EXPECT_EQ(0.75, set.amount);
    EXPECT_TRUE(set.scaleByDivergence);
    EXPECT_TRUE(set.relativeDivergence);
    EXPECT_EQ(2.5, set.divergenceScale);
}

TEST_F(PyroGuidesNodeTest, TheGuideIsDrawnFromSolvedFramesOnly)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    setChoice(node, kPyroSolverParamFieldGuide, (int)PyroFieldGuide::eDensity);
    setChoice(node, kPyroSolverParamVisualizeAs, (int)PyroGuideVisualization::ePlane);

    GeoDetailConstPtr guide;
    std::string note;
    EXPECT_FALSE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note));
    EXPECT_TRUE(guide == NULL);
    EXPECT_FALSE(note.empty());
    EXPECT_EQ(0u, pyro->getSolvedFrameCount());

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    ASSERT_TRUE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note)) << note;
    ASSERT_TRUE(guide != NULL);
    EXPECT_GT(guide->pointCount(), (GeoIndex)0);
    EXPECT_TRUE(guide->findAttribute(eGeoAttribClassPoint, "Cd") != nullptr);
    EXPECT_TRUE(guide->findAttribute(eGeoAttribClassPoint, kPyroGuideValueAttrib) != nullptr);
    guide->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(eGeoPrimitivePolygon, guide->primitiveType(prim));
    });

    // Frame 1 is read back from the simulation cache rather than the resident state.
    EXPECT_TRUE(pyro->getGeoNodeGuides(1., nullptr, &guide, &note)) << note;
    EXPECT_TRUE(guide != NULL);

    // A superseded request gives up without drawing, the frame being held or not.
    const std::atomic<bool> cancelled(true);
    EXPECT_FALSE(pyro->getGeoNodeGuides(2., &cancelled, &guide, &note));
    EXPECT_TRUE(guide == NULL);

    setChoice(node, kPyroSolverParamFieldGuide, (int)PyroFieldGuide::eActiveRegion);
    ASSERT_TRUE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note)) << note;
    ASSERT_TRUE(guide != NULL);
    guide->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(eGeoPrimitivePolyline, guide->primitiveType(prim));
    });

    EXPECT_FALSE(pyro->getGeoNodeGuides(3., nullptr, &guide, &note));
    EXPECT_TRUE(guide == NULL);
    EXPECT_FALSE(note.empty());

    setChoice(node, kPyroSolverParamFieldGuide, (int)PyroFieldGuide::eNone);
    EXPECT_FALSE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note));
    EXPECT_TRUE(guide == NULL);

    EXPECT_EQ(2u, pyro->getSolvedFrameCount());
}

TEST_F(PyroGuidesNodeTest, ComputeControlRangeWithNoSolvedFrameKeepsTheRange)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    setDouble(node, kPyroSolverParamControlRange, 0.25, 0);
    setDouble(node, kPyroSolverParamControlRange, 0.75, 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kPyroSolverParamComputeControlRange));
    ASSERT_TRUE(compute != NULL);
    KnobDoublePtr range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamControlRange));
    ASSERT_TRUE(range != NULL);

    compute->trigger();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(0.25, range->getValue(0));
    EXPECT_DOUBLE_EQ(0.75, range->getValue(1));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeInfo, type);
}

TEST_F(PyroGuidesNodeTest, ComputeControlRangeIsSetOnceTheWorkerIsDone)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    setDouble(node, kPyroSolverParamControlRange, -5., 0);
    setDouble(node, kPyroSolverParamControlRange, -4., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kPyroSolverParamComputeControlRange));
    ASSERT_TRUE(compute != NULL);
    KnobDoublePtr range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamControlRange));
    ASSERT_TRUE(range != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    compute->trigger();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while ((range->getValue(1) == -4.) && (std::chrono::steady_clock::now() < deadline)) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_GE(range->getValue(0), 0.);
    EXPECT_GT(range->getValue(1), range->getValue(0));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(-1, message.indexOf(QString::fromUtf8("computing"))) << message.toStdString();
}

// A job superseded by the next press never sets the range, even once its worker has finished.
TEST_F(PyroGuidesNodeTest, ASupersededRangeJobDoesNotSetTheRange)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    setDouble(node, kPyroSolverParamControlRange, -5., 0);
    setDouble(node, kPyroSolverParamControlRange, -4., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kPyroSolverParamComputeControlRange));
    ASSERT_TRUE(compute != NULL);
    KnobDoublePtr range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamControlRange));
    ASSERT_TRUE(range != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    compute->trigger();
    compute->trigger();
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_GT(range->getValue(1), range->getValue(0));
    EXPECT_GE(range->getValue(0), 0.);

    // Both workers are done, so a delivery from the first job would land on the next drain.
    setDouble(node, kPyroSolverParamControlRange, -5., 0);
    setDouble(node, kPyroSolverParamControlRange, -4., 1);
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(-5., range->getValue(0));
    EXPECT_DOUBLE_EQ(-4., range->getValue(1));
}

// Deleting a node leaves it on the undo stack, so a job still running must not set its range.
TEST_F(PyroGuidesNodeTest, ARangeJobOfADeactivatedNodeDoesNotSetTheRange)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    setDouble(node, kPyroSolverParamControlRange, -5., 0);
    setDouble(node, kPyroSolverParamControlRange, -4., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kPyroSolverParamComputeControlRange));
    ASSERT_TRUE(compute != NULL);
    KnobDoublePtr range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamControlRange));
    ASSERT_TRUE(range != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    compute->trigger();
    node->deactivate(NodesList(), true, false, true, false, true);
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(-5., range->getValue(0));
    EXPECT_DOUBLE_EQ(-4., range->getValue(1));
}

// The view's guide worker may still hold the effect when the node goes: it then draws nothing.
TEST_F(PyroGuidesNodeTest, ADeletedNodeDrawsNoGuide)
{
    NodePtr node = solverOnSphere();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    setChoice(node, kPyroSolverParamFieldGuide, (int)PyroFieldGuide::eDensity);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    GeoDetailConstPtr guide;
    std::string note;
    ASSERT_TRUE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note)) << note;

    _nodes.pop_back();
    appPTR->removeAllCacheEntriesForHolder(node.get(), true);
    node->destroyNode(false, false);
    EXPECT_FALSE(pyro->getGeoNodeGuides(2., nullptr, &guide, &note));
    EXPECT_TRUE(guide == NULL);
}
