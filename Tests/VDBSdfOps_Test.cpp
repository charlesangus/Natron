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

#include <cmath>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/Geo/GeoOpenVDBLevelSetTools.h"

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/VDBAnalysis.h"
#include "Engine/Nodes/Geometry/VDBCombine.h"
#include "Engine/Nodes/Geometry/VDBReshapeSDF.h"
#include "Engine/Nodes/Geometry/VDBSmoothSDF.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.05;

openvdb::FloatGrid::Ptr
sphere(double radius,
       double centreX,
       double voxel = kVoxel)
{
    geoInitializeOpenVDB();

    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(float(radius), openvdb::Vec3f(float(centreX), 0.f, 0.f), float(voxel));
}

GeoDetail
detailWith(const std::vector<std::pair<std::string, GeoVDBGridBaseConstPtr>>& grids)
{
    GeoDetailBuilder b;
    for (const auto& g : grids) {
        geoAppendVDB(b, g.second, g.first);
    }

    return b.finish();
}

GeoIndex
countVDBs(const GeoDetail& d)
{
    GeoIndex n = 0;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        n += (d.primitiveType(prim) == eGeoPrimitiveVDB) ? 1 : 0;
    });

    return n;
}

GeoVDBGridBaseConstPtr
findVDB(const GeoDetail& d,
        const std::string& name)
{
    GeoVDBGridBaseConstPtr found;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!found && (d.primitiveType(prim) == eGeoPrimitiveVDB) && (geoVDBName(d, prim) == name)) {
            found = geoVDBGrid(d, prim);
        }
    });

    return found;
}

openvdb::FloatGrid::ConstPtr
floatVDB(const GeoDetail& d,
         const std::string& name)
{
    const GeoVDBGridBaseConstPtr grid = findVDB(d, name);

    return grid ? openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid) : openvdb::FloatGrid::ConstPtr();
}

double
sampleAt(const openvdb::FloatGrid& grid,
         double x,
         double y = 0.,
         double z = 0.)
{
    openvdb::tools::GridSampler<openvdb::FloatGrid, openvdb::tools::BoxSampler> sampler(grid);

    return sampler.wsSample(openvdb::Vec3d(x, y, z));
}

const openvdb::Vec3d kDirections[] = {
    { 1., 0., 0. },
    { -1., 0., 0. },
    { 0., 1., 0. },
    { 0., 0., -1. },
    { 0.57735, 0.57735, 0.57735 },
    { -0.6, 0.8, 0. },
};

/** The variance of phi - (|x| - 1) over the active voxels of @p grid near the unit sphere's surface. */
double
residualVariance(const openvdb::FloatGrid& grid)
{
    double sum = 0.;
    double sumSq = 0.;
    double n = 0.;
    for (auto it = grid.cbeginValueOn(); it; ++it) {
        if (std::abs(*it) > 2. * kVoxel) {
            continue;
        }
        const openvdb::Vec3d p = grid.indexToWorld(it.getCoord());
        const double r = double(*it) - (p.length() - 1.);
        sum += r;
        sumSq += r * r;
        n += 1.;
    }
    if (n == 0.) {
        return 0.;
    }
    const double mean = sum / n;

    return sumSq / n - mean * mean;
}

/** A fog grid, background 0, with @p values at index coordinates. */
openvdb::FloatGrid::Ptr
fog(const std::vector<std::pair<openvdb::Coord, float>>& values)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    for (const auto& v : values) {
        grid->tree().setValue(v.first, v.second);
    }

    return grid;
}

/** A fog mask of value 1 over x in [0.2, 2], |y| and |z| up to 2, on kVoxel voxels. */
openvdb::FloatGrid::Ptr
positiveXMask()
{
    openvdb::FloatGrid::Ptr mask = fog({});
    mask->setTransform(openvdb::math::Transform::createLinearTransform(kVoxel));
    mask->fill(openvdb::CoordBBox(openvdb::Coord(4, -40, -40), openvdb::Coord(40, 40, 40)), 1.f, true);

    return mask;
}

} // anonymous namespace

TEST(VDBSdfOpsTest, DilateByAWorldOffsetGrowsTheRadiusByIt)
{
    const GeoDetail input = detailWith({ { "surface", sphere(1., 0.) } });
    VDBReshapeSDFParams params;
    params.operation = eVDBReshapeSDFOperationDilate;
    params.useWorldSpaceForOffset = true;
    params.worldOffset = 0.1;
    GeoDetailBuilder b(input);
    std::string error;
    ASSERT_TRUE(VDBReshapeSDF::apply(b, params, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    for (const openvdb::Vec3d& d : kDirections) {
        EXPECT_NEAR(sampleAt(*out, 1.1 * d[0], 1.1 * d[1], 1.1 * d[2]), 0., kVoxel);
    }

    const openvdb::FloatGrid::ConstPtr in = floatVDB(input, "surface");
    ASSERT_NE(in, nullptr);
    EXPECT_NEAR(sampleAt(*in, 1.1), 0.1, 0.25 * kVoxel);
}

TEST(VDBSdfOpsTest, ErodeByVoxelsShrinksTheRadius)
{
    VDBReshapeSDFParams params;
    params.operation = eVDBReshapeSDFOperationErode;
    params.voxelOffset = 2.;
    GeoDetailBuilder b(detailWith({ { "surface", sphere(1., 0.) } }));
    std::string error;
    ASSERT_TRUE(VDBReshapeSDF::apply(b, params, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    for (const openvdb::Vec3d& d : kDirections) {
        EXPECT_NEAR(sampleAt(*out, 0.9 * d[0], 0.9 * d[1], 0.9 * d[2]), 0., kVoxel);
    }
}

TEST(VDBSdfOpsTest, TheAlphaMaskLimitsWhereTheSurfaceMoves)
{
    const GeoDetail mask = detailWith({ { "mask", positiveXMask() } });
    VDBReshapeSDFParams params;
    params.useWorldSpaceForOffset = true;
    params.worldOffset = 0.1;
    params.filter.useAlphaMask = true;
    params.filter.alphaMask = "mask";
    GeoDetailBuilder b(detailWith({ { "surface", sphere(1., 0.) } }));
    std::string error;
    ASSERT_TRUE(VDBReshapeSDF::apply(b, params, &mask, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    EXPECT_NEAR(sampleAt(*out, 1.1), 0., kVoxel);
    EXPECT_NEAR(sampleAt(*out, -1.), 0., kVoxel);

    params.filter.minMaskCutoff = 1.;
    GeoDetailBuilder c(detailWith({ { "surface", sphere(1., 0.) } }));
    EXPECT_FALSE(VDBReshapeSDF::apply(c, params, &mask, nullptr, &error));
}

TEST(VDBSdfOpsTest, MeanCurvatureFlowReducesSurfaceNoise)
{
    openvdb::FloatGrid::Ptr noisy = sphere(1., 0.);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(float(-0.3 * kVoxel), float(0.3 * kVoxel));
    for (auto it = noisy->beginValueOn(); it; ++it) {
        it.setValue(*it + noise(rng));
    }
    const double before = residualVariance(*noisy);
    ASSERT_GT(before, 0.);

    VDBSmoothSDFParams params;
    params.operation = eVDBSmoothSDFOperationMeanCurvature;
    params.iterations = 3;
    GeoDetailBuilder b(detailWith({ { "surface", noisy } }));
    std::string error;
    ASSERT_TRUE(VDBSmoothSDF::apply(b, params, nullptr, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    EXPECT_LT(residualVariance(*out), 0.5 * before);
    EXPECT_DOUBLE_EQ(residualVariance(*noisy), before);
}

TEST(VDBSdfOpsTest, GridsThatAreNotSdfsAreLeftWithANote)
{
    const openvdb::FloatGrid::Ptr density = fog({ { openvdb::Coord(0, 0, 0), 0.5f } });
    const GeoDetail input = detailWith({ { "density", density } });
    std::string error;

    VDBSmoothSDFParams params;
    GeoDetailBuilder b(input);
    VDBNotes notes;
    ASSERT_TRUE(VDBSmoothSDF::apply(b, params, nullptr, &notes, &error)) << error;
    EXPECT_EQ(findVDB(b.finish(), "density"), GeoVDBGridBaseConstPtr(density));
    EXPECT_TRUE(notes.warnings.empty());
    EXPECT_FALSE(notes.info.empty());

    params.filter.group = "density";
    GeoDetailBuilder c(input);
    VDBNotes named;
    ASSERT_TRUE(VDBSmoothSDF::apply(c, params, nullptr, &named, &error)) << error;
    EXPECT_FALSE(named.warnings.empty());

    params.filterVoxelRadius = 0;
    GeoDetailBuilder d(input);
    EXPECT_FALSE(VDBSmoothSDF::apply(d, params, nullptr, nullptr, &error));
}

TEST(VDBSdfOpsTest, SdfUnionIsBelowBothSdfs)
{
    const openvdb::FloatGrid::Ptr a = sphere(1., -0.4);
    const openvdb::FloatGrid::Ptr bGrid = sphere(1., 0.4);
    const GeoDetail bDetail = detailWith({ { "surface", bGrid } });
    VDBCombineParams params;
    params.operation = eVDBCombineOperationSdfUnion;
    GeoDetailBuilder b(detailWith({ { "surface", a } }));
    std::string error;
    ASSERT_TRUE(VDBCombine::apply(b, params, &bDetail, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);

    const openvdb::FloatGrid::ConstAccessor aValues = a->getConstAccessor();
    const openvdb::FloatGrid::ConstAccessor bValues = bGrid->getConstAccessor();
    int checked = 0;
    for (auto it = out->cbeginValueOn(); it; ++it) {
        const float bound = std::min(aValues.getValue(it.getCoord()), bValues.getValue(it.getCoord()));
        EXPECT_LE(*it, bound + 1e-5f);
        ++checked;
    }
    EXPECT_GT(checked, 0);
    EXPECT_NEAR(sampleAt(*out, 1.4), 0., kVoxel);
    EXPECT_NEAR(sampleAt(*out, -1.4), 0., kVoxel);
    EXPECT_LT(sampleAt(*out, 0.), 0.);
}

TEST(VDBSdfOpsTest, SdfDifferenceRemovesTheOverlap)
{
    const GeoDetail bDetail = detailWith({ { "surface", sphere(1., 0.4) } });
    VDBCombineParams params;
    params.operation = eVDBCombineOperationSdfDifference;
    GeoDetailBuilder b(detailWith({ { "surface", sphere(1., -0.4) } }));
    std::string error;
    ASSERT_TRUE(VDBCombine::apply(b, params, &bDetail, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    EXPECT_GT(sampleAt(*out, 0.), 0.);
    EXPECT_GT(sampleAt(*out, 0.4, 0.5), 0.);
    EXPECT_LT(sampleAt(*out, -1.2), 0.);
    EXPECT_GT(sampleAt(*out, 1.), 0.);
    EXPECT_NEAR(sampleAt(*out, -0.6), 0., kVoxel);
}

TEST(VDBSdfOpsTest, BIsResampledOntoAWhenTheTransformsDiffer)
{
    const openvdb::FloatGrid::Ptr a = sphere(1., -0.4);
    const GeoDetail bDetail = detailWith({ { "surface", sphere(1., 0.4, 0.07) } });
    VDBCombineParams params;
    GeoDetailBuilder b(detailWith({ { "surface", a } }));
    std::string error;
    ASSERT_TRUE(VDBCombine::apply(b, params, &bDetail, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->transform(), a->transform());
    EXPECT_NEAR(sampleAt(*out, 1.4), 0., 0.07);
    EXPECT_NEAR(sampleAt(*out, -1.4), 0., kVoxel);
}

TEST(VDBSdfOpsTest, ValueOperationsCombineVoxelByVoxel)
{
    const openvdb::Coord both(0, 0, 0);
    const openvdb::Coord onlyA(1, 0, 0);
    const openvdb::Coord onlyB(2, 0, 0);
    const GeoDetail aDetail = detailWith({ { "density", fog({ { both, 0.5f }, { onlyA, 0.5f } }) } });
    const GeoDetail bDetail = detailWith({ { "density", fog({ { both, 0.25f }, { onlyB, 0.25f } }) } });
    const auto combined = [&](const VDBCombineParams& params) {
        GeoDetailBuilder b(aDetail);
        std::string error;
        EXPECT_TRUE(VDBCombine::apply(b, params, &bDetail, nullptr, &error)) << error;

        return floatVDB(b.finish(), "density");
    };

    VDBCombineParams params;
    params.operation = eVDBCombineOperationAdd;
    openvdb::FloatGrid::ConstPtr out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_FLOAT_EQ(out->tree().getValue(both), 0.75f);
    EXPECT_FLOAT_EQ(out->tree().getValue(onlyA), 0.5f);
    EXPECT_FLOAT_EQ(out->tree().getValue(onlyB), 0.25f);

    params.aMultiplier = 2.;
    out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_FLOAT_EQ(out->tree().getValue(both), 1.25f);
    params.aMultiplier = 1.;

    params.operation = eVDBCombineOperationSubtract;
    out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_FLOAT_EQ(out->tree().getValue(both), 0.25f);
    EXPECT_FLOAT_EQ(out->tree().getValue(onlyB), -0.25f);

    params.operation = eVDBCombineOperationBlendAPlusOneMinusAB;
    out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_FLOAT_EQ(out->tree().getValue(both), 0.625f);

    params.operation = eVDBCombineOperationMaximum;
    out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_FLOAT_EQ(out->tree().getValue(both), 0.5f);

    params.operation = eVDBCombineOperationActivityIntersection;
    out = combined(params);
    ASSERT_NE(out, nullptr);
    EXPECT_TRUE(out->tree().isValueOn(both));
    EXPECT_FALSE(out->tree().isValueOn(onlyA));
}

TEST(VDBSdfOpsTest, WithoutBTheBGridsComeFromAAndFlattenIntoTheFirst)
{
    VDBCombineParams params;
    params.operation = eVDBCombineOperationAdd;
    params.groupA = "density";
    params.groupB = "extra*";
    params.flattenBIntoA = true;
    GeoDetailBuilder b(detailWith({ { "density", fog({ { openvdb::Coord(0, 0, 0), 0.5f } }) },
                                    { "extra1", fog({ { openvdb::Coord(1, 0, 0), 0.25f } }) },
                                    { "extra2", fog({ { openvdb::Coord(0, 0, 0), 0.125f } }) },
                                    { "kept", fog({ { openvdb::Coord(3, 0, 0), 1.f } }) } }));
    std::string error;
    ASSERT_TRUE(VDBCombine::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoDetail out = b.finish();
    EXPECT_EQ(countVDBs(out), GeoIndex(2));
    EXPECT_NE(findVDB(out, "kept"), nullptr);
    const openvdb::FloatGrid::ConstPtr density = floatVDB(out, "density");
    ASSERT_NE(density, nullptr);
    EXPECT_FLOAT_EQ(density->tree().getValue(openvdb::Coord(0, 0, 0)), 0.625f);
    EXPECT_FLOAT_EQ(density->tree().getValue(openvdb::Coord(1, 0, 0)), 0.25f);
}

TEST(VDBSdfOpsTest, TheGradientOfASphereSdfIsUnitLengthNearTheSurface)
{
    const openvdb::FloatGrid::Ptr source = sphere(1., 0.);
    VDBAnalysisParams params;
    params.op = eVDBAnalysisOperatorGradient;
    GeoDetailBuilder b(detailWith({ { "surface", source } }));
    std::string error;
    ASSERT_TRUE(VDBAnalysis::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoDetail out = b.finish();
    EXPECT_EQ(countVDBs(out), GeoIndex(1));
    const GeoVDBGridBaseConstPtr result = findVDB(out, "surface");
    ASSERT_NE(result, nullptr);
    const openvdb::Vec3SGrid::ConstPtr gradient = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(result);
    ASSERT_NE(gradient, nullptr);

    const openvdb::FloatGrid::ConstAccessor phi = source->getConstAccessor();
    int checked = 0;
    for (auto it = gradient->cbeginValueOn(); it; ++it) {
        if (std::abs(phi.getValue(it.getCoord())) < kVoxel) {
            EXPECT_NEAR((*it).length(), 1., 0.05);
            ++checked;
        }
    }
    EXPECT_GT(checked, 100);
}

TEST(VDBSdfOpsTest, AnalysisNamesAndMasksItsResults)
{
    const GeoDetail input = detailWith({ { "surface", sphere(1., 0.) } });
    std::string error;

    VDBAnalysisParams params;
    params.outputName = eVDBAnalysisOutputNameAppend;
    GeoDetailBuilder b(input);
    ASSERT_TRUE(VDBAnalysis::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoDetail appended = b.finish();
    EXPECT_EQ(countVDBs(appended), GeoIndex(2));
    EXPECT_NE(floatVDB(appended, "surface"), nullptr);
    EXPECT_NE(findVDB(appended, "surface_gradient"), nullptr);

    params.outputName = eVDBAnalysisOutputNameCustom;
    params.customName = "normals";
    GeoDetailBuilder c(input);
    ASSERT_TRUE(VDBAnalysis::apply(c, params, nullptr, nullptr, &error)) << error;
    EXPECT_NE(findVDB(c.finish(), "normals"), nullptr);

    params.op = eVDBAnalysisOperatorMagnitude;
    params.outputName = eVDBAnalysisOutputNameKeep;
    GeoDetailBuilder d(input);
    VDBNotes notes;
    ASSERT_TRUE(VDBAnalysis::apply(d, params, nullptr, &notes, &error)) << error;
    EXPECT_NE(floatVDB(d.finish(), "surface"), nullptr);
    EXPECT_FALSE(notes.info.empty());

    const GeoDetail mask = detailWith({ { "mask", positiveXMask() } });
    params.op = eVDBAnalysisOperatorLaplacian;
    GeoDetailBuilder e(input);
    ASSERT_TRUE(VDBAnalysis::apply(e, params, &mask, nullptr, &error)) << error;
    const openvdb::FloatGrid::ConstPtr masked = floatVDB(e.finish(), "surface");
    ASSERT_NE(masked, nullptr);
    EXPECT_GT(masked->activeVoxelCount(), openvdb::Index64(0));
    for (auto it = masked->cbeginValueOn(); it; ++it) {
        EXPECT_GE(it.getCoord().x(), 4);
    }
}

TEST(VDBSdfOpsTest, AnalysisMasksByActiveTopologyOnAnotherTransform)
{
    const GeoDetail input = detailWith({ { "surface", sphere(1., 0.) } });
    const openvdb::CoordBBox region(openvdb::Coord(2, -20, -20), openvdb::Coord(20, 20, 20));

    openvdb::FloatGrid::Ptr zeros = fog({});
    zeros->setTransform(openvdb::math::Transform::createLinearTransform(2. * kVoxel));
    zeros->fill(region, 0.f, true);
    openvdb::Vec3SGrid::Ptr vectors = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    vectors->setTransform(openvdb::math::Transform::createLinearTransform(2. * kVoxel));
    vectors->fill(region, openvdb::Vec3s(0.f), true);

    for (const GeoVDBGridBaseConstPtr& maskGrid : { GeoVDBGridBaseConstPtr(zeros), GeoVDBGridBaseConstPtr(vectors) }) {
        const GeoDetail mask = detailWith({ { "mask", maskGrid } });
        VDBAnalysisParams params;
        params.op = eVDBAnalysisOperatorLaplacian;
        params.outputName = eVDBAnalysisOutputNameKeep;
        GeoDetailBuilder b(input);
        VDBNotes notes;
        std::string error;
        ASSERT_TRUE(VDBAnalysis::apply(b, params, &mask, &notes, &error)) << error;
        EXPECT_TRUE(notes.warnings.empty()) << maskGrid->valueType();
        const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
        ASSERT_NE(out, nullptr);
        EXPECT_GT(out->activeVoxelCount(), openvdb::Index64(100)) << maskGrid->valueType();
        bool sawPositiveX = false;
        for (auto it = out->cbeginValueOn(); it; ++it) {
            EXPECT_GE(it.getCoord().x(), 2);
            sawPositiveX = sawPositiveX || it.getCoord().x() > 15;
        }
        EXPECT_TRUE(sawPositiveX) << maskGrid->valueType();
    }
}

TEST(VDBSdfOpsTest, SdfOperationsRefuseGridsThatAreNotLevelSets)
{
    const GeoVDBGridBaseConstPtr plain = fog({ { openvdb::Coord(0, 0, 0), 1.f } });
    VDBCombineParams params;
    params.operation = eVDBCombineOperationSdfUnion;
    params.resample = eVDBCombineResampleOff;

    {
        const GeoDetail bDetail = detailWith({ { "surface", sphere(1., 0.4) } });
        GeoDetailBuilder b(detailWith({ { "surface", plain } }));
        std::string error;
        EXPECT_FALSE(VDBCombine::apply(b, params, &bDetail, nullptr, &error));
        EXPECT_NE(error.find("level set"), std::string::npos) << error;
    }
    {
        const GeoDetail bDetail = detailWith({ { "surface", plain } });
        GeoDetailBuilder b(detailWith({ { "surface", sphere(1., -0.4) } }));
        std::string error;
        EXPECT_FALSE(VDBCombine::apply(b, params, &bDetail, nullptr, &error));
        EXPECT_NE(error.find("level set"), std::string::npos) << error;
    }
    {
        openvdb::Int32Grid::Ptr ints = openvdb::Int32Grid::create(0);
        ints->tree().setValueOn(openvdb::Coord(0, 0, 0), 1);
        const GeoDetail bDetail = detailWith({ { "surface", ints } });
        const openvdb::FloatGrid::Ptr a = sphere(1., -0.4);
        GeoDetailBuilder b(detailWith({ { "surface", a } }));
        VDBNotes notes;
        std::string error;
        EXPECT_TRUE(VDBCombine::apply(b, params, &bDetail, &notes, &error)) << error;
        ASSERT_EQ(notes.info.size(), std::size_t(1));
        EXPECT_NE(notes.info.front().find("not an SDF"), std::string::npos) << notes.info.front();
        const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(out->activeVoxelCount(), a->activeVoxelCount());
    }
}

TEST(VDBSdfOpsTest, SdfOperationsPruneOnlyWithPruneOn)
{
    const openvdb::Coord far(400, 0, 0);
    const openvdb::FloatGrid::Ptr a = sphere(1., -0.4);
    a->tree().touchLeaf(far);
    ASSERT_TRUE(a->tree().probeConstLeaf(far) != NULL);
    const GeoDetail bDetail = detailWith({ { "surface", sphere(1., 0.4) } });

    for (const bool prune : { false, true }) {
        VDBCombineParams params;
        params.operation = eVDBCombineOperationSdfUnion;
        params.prune = prune;
        GeoDetailBuilder b(detailWith({ { "surface", a } }));
        std::string error;
        ASSERT_TRUE(VDBCombine::apply(b, params, &bDetail, nullptr, &error)) << error;
        const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
        ASSERT_NE(out, nullptr);
        EXPECT_EQ(out->tree().probeConstLeaf(far) != NULL, !prune);
        EXPECT_NEAR(sampleAt(*out, 1.4), 0., kVoxel);
    }
}

TEST(VDBSdfOpsTest, AVectorAlphaMaskIsRefusedWithAWarning)
{
    openvdb::Vec3SGrid::Ptr vectors = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    vectors->setTransform(openvdb::math::Transform::createLinearTransform(kVoxel));
    vectors->fill(openvdb::CoordBBox(openvdb::Coord(4, -40, -40), openvdb::Coord(40, 40, 40)), openvdb::Vec3s(1.f), true);
    const GeoDetail mask = detailWith({ { "mask", vectors } });
    VDBReshapeSDFParams params;
    params.useWorldSpaceForOffset = true;
    params.worldOffset = 0.1;
    params.filter.useAlphaMask = true;
    params.filter.alphaMask = "mask";
    GeoDetailBuilder b(detailWith({ { "surface", sphere(1., 0.) } }));
    VDBNotes notes;
    std::string error;
    ASSERT_TRUE(VDBReshapeSDF::apply(b, params, &mask, &notes, &error)) << error;
    ASSERT_EQ(notes.warnings.size(), std::size_t(1));
    EXPECT_NE(notes.warnings.front().find("vec3s"), std::string::npos) << notes.warnings.front();
    const openvdb::FloatGrid::ConstPtr out = floatVDB(b.finish(), "surface");
    ASSERT_NE(out, nullptr);
    EXPECT_NEAR(sampleAt(*out, 1.1), 0., kVoxel);
    EXPECT_NEAR(sampleAt(*out, -1.1), 0., kVoxel);
}

class VDBSdfOpsNodeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        if (_node) {
            appPTR->removeAllCacheEntriesForHolder(_node.get(), true);
            _node->destroyNode(false, false);
            _node.reset();
        }
        BaseTest::TearDown();
    }

    void expectHelpPageCarries(const char* pluginID,
                               const char* phrase)
    {
        _node = createNode(QString::fromUtf8(pluginID));
        ASSERT_TRUE(_node != NULL) << pluginID;
        const QString page = _node->makeDocumentation(false);
        EXPECT_TRUE(page.contains(QString::fromUtf8(phrase))) << pluginID << ": " << page.toStdString();
        EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:"))) << pluginID;
        appPTR->removeAllCacheEntriesForHolder(_node.get(), true);
        _node->destroyNode(false, false);
        _node.reset();
    }

    NodePtr _node;
};

TEST_F(VDBSdfOpsNodeTest, TheHelpPagesCarryTheNodeDocs)
{
    expectHelpPageCarries(PLUGINID_NATRON_VDBSMOOTHSDF, "removing bumps, noise and sharp edges");
    expectHelpPageCarries(PLUGINID_NATRON_VDBRESHAPESDF, "grows or shrinks the surfaces");
    expectHelpPageCarries(PLUGINID_NATRON_VDBCOMBINE, "combines the VDB primitives of its A input");
    expectHelpPageCarries(PLUGINID_NATRON_VDBANALYSIS, "computes a differential property");
}
