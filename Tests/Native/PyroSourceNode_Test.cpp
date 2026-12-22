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
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
// A square of quads in the XY plane from (0, 0) to (size, size).
GeoDetail
plane(int cells,
      double size)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            b.setPointPosition(first + j * (cells + 1) + i, size * i / cells, size * j / cells, 0.);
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

    return b.finish();
}

// A closed cube of six quads from (offset, 0, 0) to (offset + 1, 1, 1).
GeoDetail
cube(double offset)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(8);
    for (int i = 0; i < 8; ++i) {
        b.setPointPosition(first + i, offset + (i & 1), (i >> 1) & 1, (i >> 2) & 1);
    }
    const std::int32_t counts[6] = { 4, 4, 4, 4, 4, 4 };
    const GeoOffset faces[24] = { 0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, faces);

    return b.finish();
}

GeoDetail
points(const std::vector<std::array<double, 3>>& positions)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, positions[i][0], positions[i][1], positions[i][2]);
    }

    return b.finish();
}

GeoDetail
run(const GeoDetail& source,
    const GeoDetail* rest,
    const PyroSourceParams& params,
    PyroSourceReport* report = nullptr)
{
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(pyroSourceGeometry(source, rest, params, out, report, &error)) << error;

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

// The cube of cube(0.) with its first corner pulled 10 units along X.
GeoDetail
cubeWithCornerPulled()
{
    GeoDetail original = cube(0.);
    const GeoOffset corner = original.pointMap().offsetFromIndex(0);
    GeoDetailBuilder b(std::move(original));
    b.setPointPosition(corner, 10., 0., 0.);

    return b.finish();
}

// How far along X each volume point moves when the rest cube is deformed into cubeWithCornerPulled.
std::vector<double>
pullDisplacements(const PyroSourceParams& params)
{
    const GeoDetail rest = cube(0.);
    const GeoDetail still = run(cube(0.), &rest, params);
    const GeoDetail pulled = run(cubeWithCornerPulled(), &rest, params);
    const std::vector<std::array<double, 3>> before = positions(still);
    const std::vector<std::array<double, 3>> after = positions(pulled);
    EXPECT_EQ(before.size(), after.size());
    std::vector<double> out;
    for (std::size_t i = 0; i < before.size() && i < after.size(); ++i) {
        out.push_back(after[i][0] - before[i][0]);
    }

    return out;
}

bool
isWhole(double displacement)
{
    return std::fabs(displacement) < 1e-6 || std::fabs(displacement - 10.) < 1e-6;
}

float
valueOf(const GeoDetail& d,
        const char* name,
        GeoIndex point,
        int component = 0)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);
    EXPECT_TRUE(a != nullptr) << name;
    if (!a) {
        return 0.f;
    }

    return a->get<float>((std::size_t)d.pointMap().offsetFromIndex(point), component);
}
} // anonymous namespace

TEST(PyroSourceNode, SurfaceScatterCountFollowsAreaOverSeparationSquared)
{
    PyroSourceParams params;
    params.particleSeparation = 0.05;
    const GeoDetail result = run(plane(4, 1.), nullptr, params);
    const double expected = 1. / (0.05 * 0.05);

    EXPECT_NEAR(expected, (double)result.pointCount(), 0.1 * expected);
    EXPECT_EQ(0, result.primitiveCount());
    for (const std::array<double, 3>& p : positions(result)) {
        EXPECT_GE(p[0], -1e-6);
        EXPECT_LE(p[0], 1. + 1e-6);
        EXPECT_NEAR(0., p[2], 1e-6);
    }

    PyroSourceParams larger = params;
    larger.particleSeparation = 0.1;
    const GeoDetail big = run(plane(4, 2.), nullptr, larger);
    EXPECT_NEAR(4. / (0.1 * 0.1), (double)big.pointCount(), 0.1 * 4. / (0.1 * 0.1));
}

TEST(PyroSourceNode, DefaultParamsExportDensityAndTemperature)
{
    const GeoDetail result = run(plane(2, 1.), nullptr, PyroSourceParams());
    ASSERT_GT(result.pointCount(), 0);
    EXPECT_FLOAT_EQ(1.f, valueOf(result, "density", 0));
    EXPECT_FLOAT_EQ(1.f, valueOf(result, "temperature", result.pointCount() - 1));
    EXPECT_TRUE(result.findAttribute(eGeoAttribClassPoint, "flame") == nullptr);
    EXPECT_TRUE(result.findAttribute(eGeoAttribClassPoint, "pscale") != nullptr);
}

TEST(PyroSourceNode, VolumeScatterFillsTheInsideOfAClosedMesh)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.1;
    const GeoDetail result = run(cube(0.), nullptr, params);

    EXPECT_NEAR(1000., (double)result.pointCount(), 100.);
    for (const std::array<double, 3>& p : positions(result)) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_GE(p[c], 0.);
            EXPECT_LE(p[c], 1.);
        }
    }
}

TEST(PyroSourceNode, PscaleIsSeparationTimesScaleUnlessTheInputHasOne)
{
    PyroSourceParams params;
    params.particleSeparation = 0.25;
    params.particleScale = 2.;
    const GeoDetail scattered = run(plane(2, 1.), nullptr, params);
    ASSERT_GT(scattered.pointCount(), 0);
    EXPECT_FLOAT_EQ(0.5f, valueOf(scattered, "pscale", 0));

    params.mode = ePyroSourceModeKeepInput;
    GeoDetailBuilder b(points({ { 0., 0., 0. }, { 1., 0., 0. } }));
    GeoAttributeDesc desc;
    desc.name = "pscale";
    GeoAttribute& existing = b.addAttribute(eGeoAttribClassPoint, desc);
    existing.set<float>(0, 0.125f);
    existing.set<float>(1, 0.125f);
    const GeoDetail kept = run(b.finish(), nullptr, params);
    ASSERT_EQ(2, kept.pointCount());
    EXPECT_FLOAT_EQ(0.125f, valueOf(kept, "pscale", 1));
}

TEST(PyroSourceNode, KeepInputScalesAttributesThePointsAlreadyHave)
{
    GeoDetailBuilder b(points({ { 0., 0., 0. }, { 1., 2., 3. } }));
    GeoAttributeDesc desc;
    desc.name = "density";
    GeoAttribute& density = b.addAttribute(eGeoAttribClassPoint, desc);
    density.set<float>(0, 2.f);
    density.set<float>(1, 4.f);

    PyroSourceParams params;
    params.mode = ePyroSourceModeKeepInput;
    params.attributes = { PyroSourceAttribute { "density", false, { 9., 9., 9. }, 0.5 },
                          PyroSourceAttribute { "temperature", false, { 3., 3., 3. }, 2. } };
    const GeoDetail result = run(b.finish(), nullptr, params);
    ASSERT_EQ(2, result.pointCount());
    EXPECT_FLOAT_EQ(1.f, valueOf(result, "density", 0));
    EXPECT_FLOAT_EQ(2.f, valueOf(result, "density", 1));
    EXPECT_FLOAT_EQ(6.f, valueOf(result, "temperature", 0));
    EXPECT_EQ((std::array<double, 3> { 1., 2., 3. }), result.pointPosition(result.pointMap().offsetFromIndex(1)));
}

TEST(PyroSourceNode, VectorAttributesGetAllThreeComponents)
{
    PyroSourceParams params;
    params.attributes = { PyroSourceAttribute { "Cd", true, { 1., 0.5, 0.25 }, 2. } };
    const GeoDetail result = run(plane(2, 1.), nullptr, params);
    ASSERT_GT(result.pointCount(), 0);
    EXPECT_FLOAT_EQ(2.f, valueOf(result, "Cd", 0, 0));
    EXPECT_FLOAT_EQ(1.f, valueOf(result, "Cd", 0, 1));
    EXPECT_FLOAT_EQ(0.5f, valueOf(result, "Cd", 0, 2));
}

TEST(PyroSourceNode, DensityAttributeSteersTheScattering)
{
    GeoDetailBuilder b(plane(4, 1.));
    GeoAttributeDesc desc;
    desc.name = "density";
    GeoAttribute& density = b.addAttribute(eGeoAttribClassPoint, desc);
    const GeoDetail& d = b.detail();
    for (GeoIndex i = 0; i < d.pointCount(); ++i) {
        const GeoOffset offset = d.pointMap().offsetFromIndex(i);
        density.set<float>((std::size_t)offset, d.pointPosition(offset)[0] < 0.4 ? 0.f : 1.f);
    }
    PyroSourceParams params;
    params.particleSeparation = 0.05;
    params.useDensityAttribute = true;
    const GeoDetail result = run(b.finish(), nullptr, params);

    EXPECT_GT(result.pointCount(), 0);
    for (const std::array<double, 3>& p : positions(result)) {
        EXPECT_GE(p[0], 0.25 - 1e-6);
    }
}

TEST(PyroSourceNode, SurfaceScatterCarriesPointAttributesOver)
{
    GeoDetailBuilder b(plane(2, 1.));
    GeoAttributeDesc desc;
    desc.name = "heat";
    GeoAttribute& heat = b.addAttribute(eGeoAttribClassPoint, desc);
    const GeoDetail& d = b.detail();
    for (GeoIndex i = 0; i < d.pointCount(); ++i) {
        const GeoOffset offset = d.pointMap().offsetFromIndex(i);
        heat.set<float>((std::size_t)offset, (float)d.pointPosition(offset)[0]);
    }
    PyroSourceParams params;
    params.particleSeparation = 0.1;
    const GeoDetail result = run(b.finish(), nullptr, params);
    ASSERT_GT(result.pointCount(), 0);
    for (GeoIndex i = 0; i < result.pointCount(); ++i) {
        EXPECT_NEAR(result.pointPosition(result.pointMap().offsetFromIndex(i))[0], valueOf(result, "heat", i), 1e-5);
    }
}

TEST(PyroSourceNode, SameSeedGivesTheSamePoints)
{
    PyroSourceParams params;
    params.particleSeparation = 0.1;
    params.seed = 3;
    EXPECT_EQ(positions(run(plane(2, 1.), nullptr, params)), positions(run(plane(2, 1.), nullptr, params)));
    PyroSourceParams other = params;
    other.seed = 4;
    EXPECT_NE(positions(run(plane(2, 1.), nullptr, params)), positions(run(plane(2, 1.), nullptr, other)));
}

TEST(PyroSourceNode, RestGeometryCarriesVolumePointsWithTheDeformedSource)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.2;
    const GeoDetail rest = cube(0.);
    const GeoDetail moved = cube(5.);
    const GeoDetail result = run(moved, &rest, params);

    ASSERT_GT(result.pointCount(), 0);
    for (const std::array<double, 3>& p : positions(result)) {
        EXPECT_GE(p[0], 5. - 1e-6);
        EXPECT_LE(p[0], 6. + 1e-6);
    }
    EXPECT_NEAR(0.2, valueOf(result, "pscale", 0), 1e-4);
}

TEST(PyroSourceNode, MaximumPointsLimitsTheDeformNeighbourhood)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.2;
    params.deformRadius = 10.;
    params.minimumPoints = 1;

    params.maximumPoints = 1;
    const std::vector<double> nearest = pullDisplacements(params);
    ASSERT_FALSE(nearest.empty());
    for (double d : nearest) {
        EXPECT_TRUE(isWhole(d)) << d;
    }

    params.maximumPoints = 8;
    const std::vector<double> blended = pullDisplacements(params);
    ASSERT_EQ(nearest.size(), blended.size());
    bool anyBlended = false;
    for (double d : blended) {
        anyBlended = anyBlended || !isWhole(d);
    }
    EXPECT_TRUE(anyBlended);
}

TEST(PyroSourceNode, MaximumPointsDoesNotLimitScattering)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.1;
    params.maximumPoints = 1;
    const GeoDetail result = run(cube(0.), nullptr, params);
    EXPECT_NEAR(1000., (double)result.pointCount(), 100.);
}

TEST(PyroSourceNode, MinimumPointsGrowsTheSearchRadiusToReachEnoughNeighbours)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.2;
    params.deformRadius = 0.01;
    params.maximumPoints = 50;

    params.minimumPoints = 1;
    const std::vector<double> few = pullDisplacements(params);
    ASSERT_FALSE(few.empty());
    for (double d : few) {
        EXPECT_TRUE(isWhole(d)) << d;
    }

    params.minimumPoints = 8;
    const std::vector<double> grown = pullDisplacements(params);
    ASSERT_EQ(few.size(), grown.size());
    bool anyBlended = false;
    for (double d : grown) {
        anyBlended = anyBlended || !isWhole(d);
    }
    EXPECT_TRUE(anyBlended);
}

TEST(PyroSourceNode, MismatchedRestGeometryIsAnError)
{
    PyroSourceParams params;
    GeoDetailBuilder out;
    std::string error;
    const GeoDetail rest = plane(3, 1.);
    EXPECT_FALSE(pyroSourceGeometry(plane(2, 1.), &rest, params, out, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

namespace {
struct AbortRun {
    bool succeeded = false;
    std::string error;
    int calls = 0;
};

// Says "keep going" until it has been asked @p abortAfter times, then says "abort"; 0 never aborts.
AbortRun
runCountingAbort(const GeoDetail& source,
                 const GeoDetail* rest,
                 const PyroSourceParams& params,
                 int abortAfter)
{
    AbortRun result;
    GeoDetailBuilder out;
    result.succeeded = pyroSourceGeometry(source, rest, params, out, nullptr, &result.error, [&result, abortAfter]() {
        ++result.calls;

        return abortAfter > 0 && result.calls > abortAfter;
    });

    return result;
}

// Several batches of work: more than 16384 surface samples, more than 256 volume rows, more than 16384 deformed points.
void
expectAbortIsCheckedBetweenBatches(const GeoDetail& source,
                                   const GeoDetail* rest,
                                   const PyroSourceParams& params,
                                   int abortAfter)
{
    const AbortRun full = runCountingAbort(source, rest, params, 0);
    ASSERT_TRUE(full.succeeded) << full.error;
    ASSERT_GT(full.calls, abortAfter + 1);

    const AbortRun cut = runCountingAbort(source, rest, params, abortAfter);
    EXPECT_FALSE(cut.succeeded);
    EXPECT_EQ("aborted", cut.error);
    EXPECT_LT(cut.calls, full.calls);
}
} // anonymous namespace

TEST(PyroSourceNode, AbortStopsTheSurfaceScatterBetweenBatches)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeSurfaceScatter;
    params.particleSeparation = 0.005;
    expectAbortIsCheckedBetweenBatches(plane(2, 1.), nullptr, params, 2);
}

TEST(PyroSourceNode, AbortStopsTheVolumeScatterBetweenBatches)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.025;
    expectAbortIsCheckedBetweenBatches(cube(0.), nullptr, params, 2);
}

TEST(PyroSourceNode, AbortStopsTheDeformBetweenBatches)
{
    PyroSourceParams params;
    params.mode = ePyroSourceModeVolumeScatter;
    params.particleSeparation = 0.025;
    const GeoDetail source = cube(0.);
    const AbortRun scatterOnly = runCountingAbort(source, nullptr, params, 0);
    ASSERT_TRUE(scatterOnly.succeeded) << scatterOnly.error;
    expectAbortIsCheckedBetweenBatches(source, &source, params, scatterOnly.calls + 1);
}

TEST(PyroSourceNode, GroupLimitsTheSourcedPrimitives)
{
    PyroSourceParams params;
    params.particleSeparation = 0.05;
    params.group = "0-1";
    params.groupType = eGeoSelectionClassPrimitives;
    const GeoDetail result = run(plane(2, 1.), nullptr, params);
    ASSERT_GT(result.pointCount(), 0);
    for (const std::array<double, 3>& p : positions(result)) {
        EXPECT_LE(p[1], 0.5 + 1e-6);
    }
}

TEST(PyroSourceNode, GuessReadsPlainNumbersAsPointsOnlyWhenKeepingTheInput)
{
    PyroSourceParams params;
    params.particleSeparation = 0.05;
    params.group = "0-1";
    const GeoDetail source = plane(2, 1.);

    params.mode = ePyroSourceModeKeepInput;
    EXPECT_EQ(2, run(source, nullptr, params).pointCount());

    params.mode = ePyroSourceModeSurfaceScatter;
    const GeoDetail scattered = run(source, nullptr, params);
    ASSERT_GT(scattered.pointCount(), 0);
    bool reachesTheSecondQuad = false;
    for (const std::array<double, 3>& p : positions(scattered)) {
        EXPECT_LE(p[1], 0.5 + 1e-6);
        reachesTheSecondQuad = reachesTheSecondQuad || p[0] > 0.5;
    }
    EXPECT_TRUE(reachesTheSecondQuad);
}

namespace {
class PyroSourceAttributesTest
    : public BaseTest {
protected:
    template <typename KNOB_TYPE>
    static std::shared_ptr<KNOB_TYPE> knob(const NodePtr& node,
                                           const std::string& name)
    {
        return std::dynamic_pointer_cast<KNOB_TYPE>(node->getKnobByName(name));
    }

    template <typename KNOB_TYPE>
    static std::shared_ptr<KNOB_TYPE> entryKnob(const NodePtr& node,
                                                const std::string& stem,
                                                int block)
    {
        return knob<KNOB_TYPE>(node, NativeKnobRepeat::groupKnobName(kPyroSourceEntryGroup, block, stem));
    }

    // The common attribute an entry's Attribute menu is set to; empty for Custom.
    static std::string commonAttributeName(const NodePtr& node,
                                           int block)
    {
        const KnobChoicePtr attribute = entryKnob<KnobChoice>(node, kPyroSourceEntryAttribute, block);
        const std::vector<PyroSourceCommonAttribute>& common = pyroSourceCommonAttributes();
        const int index = attribute ? attribute->getValue() : 0;
        if (index <= 0 || (std::size_t)index > common.size()) {
            return std::string();
        }

        return common[(std::size_t)index - 1].id;
    }

    static std::string entryName(const NodePtr& node,
                                 int block)
    {
        const KnobStringPtr name = entryKnob<KnobString>(node, kPyroSourceEntryName, block);

        return name ? name->getValue() : std::string();
    }
};
} // anonymous namespace

TEST_F(PyroSourceAttributesTest, FreshNodeListsDensityAndTemperature)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROSOURCE));
    ASSERT_TRUE(node != nullptr);
    const KnobIntPtr count = knob<KnobInt>(node, kPyroSourceParamAttributes);
    ASSERT_TRUE(count != nullptr);
    ASSERT_EQ(2, count->getValue());
    EXPECT_EQ("density", commonAttributeName(node, 1));
    EXPECT_EQ("temperature", commonAttributeName(node, 2));
    for (int block = 1; block <= 2; ++block) {
        const KnobDoublePtr value = entryKnob<KnobDouble>(node, kPyroSourceEntryDefaultValue, block);
        const KnobDoublePtr scale = entryKnob<KnobDouble>(node, kPyroSourceEntryScale, block);
        ASSERT_TRUE(value != nullptr);
        ASSERT_TRUE(scale != nullptr);
        EXPECT_DOUBLE_EQ(1., value->getValue());
        EXPECT_DOUBLE_EQ(1., scale->getValue());
    }
}

TEST_F(PyroSourceAttributesTest, TheGroupKnobGuessesAsTheModeDoes)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROSOURCE));
    ASSERT_TRUE(node != nullptr);
    const KnobStringPtr group = knob<KnobString>(node, kPyroSourceParamGroup);
    const KnobChoicePtr mode = knob<KnobChoice>(node, kPyroSourceParamMode);
    ASSERT_TRUE(group != nullptr);
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ((int)eGeoSelectionClassPrimitives, group->getGeoGroupRuleFallback());
    mode->setValue((int)ePyroSourceModeKeepInput);
    EXPECT_EQ((int)eGeoSelectionClassPoints, group->getGeoGroupRuleFallback());
    mode->setValue((int)ePyroSourceModeVolumeScatter);
    EXPECT_EQ((int)eGeoSelectionClassPrimitives, group->getGeoGroupRuleFallback());
}

TEST_F(PyroSourceAttributesTest, EditedListSurvivesSaveAndLoad)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROSOURCE));
    ASSERT_TRUE(node != nullptr);
    const KnobIntPtr count = knob<KnobInt>(node, kPyroSourceParamAttributes);
    ASSERT_TRUE(count != nullptr);

    count->setValue(3);
    const KnobStringPtr thirdName = entryKnob<KnobString>(node, kPyroSourceEntryName, 3);
    ASSERT_TRUE(thirdName != nullptr);
    thirdName->setValue(std::string("heat"));
    const KnobDoublePtr secondScale = entryKnob<KnobDouble>(node, kPyroSourceEntryScale, 2);
    ASSERT_TRUE(secondScale != nullptr);
    secondScale->setValue(2.5);
    const std::string scriptName = node->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    QString saved;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(dirPath, QString::fromUtf8("pyrosource.ntp"), &saved));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, QString::fromUtf8("pyrosource.ntp")));

    const NodePtr loaded = project->getNodeByName(scriptName);
    ASSERT_TRUE(loaded != nullptr);
    const KnobIntPtr loadedCount = knob<KnobInt>(loaded, kPyroSourceParamAttributes);
    ASSERT_TRUE(loadedCount != nullptr);
    ASSERT_EQ(3, loadedCount->getValue());
    EXPECT_EQ("density", commonAttributeName(loaded, 1));
    EXPECT_EQ("temperature", commonAttributeName(loaded, 2));
    EXPECT_EQ("heat", entryName(loaded, 3));
    const KnobDoublePtr loadedScale = entryKnob<KnobDouble>(loaded, kPyroSourceEntryScale, 2);
    ASSERT_TRUE(loadedScale != nullptr);
    EXPECT_DOUBLE_EQ(2.5, loadedScale->getValue());
}
