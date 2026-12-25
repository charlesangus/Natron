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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/InstanceOverlap.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDInstanceOverlap.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const std::size_t kInstanceCount = 500;

// A fixed generator, so that the scene is the same on every run.
struct Lcg {
    std::uint64_t state;

    double next()
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;

        return (double)(state >> 11) / (double)(1ULL << 53);
    }
};

/**
 * 500 instances of a unit cube in a 10 x 10 x 10 volume, turned about random axes and scaled
 * 0.5 to 1.5, so that many of them overlap. Each carries a vertex primvar tint whose red is its
 * index, to check per-instance arrays stay in step. Animated positions are sampled at frames 1
 * and 2, the second 100 along x; authored ids are 1000 plus the index. extra is added to the
 * instancer as it is.
 **/
std::string
cubesScene(const std::string& extra = std::string(),
           bool animated = false,
           bool authorIds = false)
{
    Lcg random = { 7 };
    std::ostringstream positions;
    std::ostringstream orientations;
    std::ostringstream scales;
    std::ostringstream tints;
    std::ostringstream protoIndices;
    std::ostringstream moved;
    std::ostringstream ids;
    positions.precision(9);
    moved.precision(9);
    orientations.precision(9);
    scales.precision(9);
    for (std::size_t i = 0; i < kInstanceCount; ++i) {
        const char* separator = (i == 0) ? "" : ", ";
        const double x = random.next() * 10.;
        const double y = random.next() * 10.;
        const double z = random.next() * 10.;
        positions << separator << "(" << x << ", " << y << ", " << z << ")";
        moved << separator << "(" << x + 100. << ", " << y << ", " << z << ")";
        ids << separator << 1000 + i;
        double q[4] = { random.next() - 0.5, random.next() - 0.5, random.next() - 0.5, random.next() - 0.5 };
        const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) + 1e-9;
        orientations << separator << "(" << q[0] / length << ", " << q[1] / length << ", " << q[2] / length << ", " << q[3] / length << ")";
        const double s = 0.5 + random.next();
        scales << separator << "(" << s << ", " << s << ", " << s << ")";
        tints << separator << "(" << i << ", 0, 0)";
        protoIndices << separator << "0";
    }

    return "def Xform \"World\"\n{\n"
           "    def PointInstancer \"inst\"\n    {\n"
           "        rel prototypes = </World/Protos/Box>\n"
           "        int[] protoIndices = ["
        + protoIndices.str() + "]\n"
        + (animated ? "        point3f[] positions.timeSamples = {\n            1: [" + positions.str() + "],\n            2: [" + moved.str() + "],\n        }\n"
                    : "        point3f[] positions = [" + positions.str() + "]\n")
        + (authorIds ? "        int64[] ids = [" + ids.str() + "]\n" : std::string())
        + extra
        + "        quath[] orientations = ["
        + orientations.str() + "]\n"
                               "        float3[] scales = ["
        + scales.str() + "]\n"
                         "        color3f[] primvars:tint = ["
        + tints.str() + "] (\n            interpolation = \"vertex\"\n        )\n"
                        "    }\n"
                        "    def Scope \"Protos\"\n    {\n"
                        "        def Cube \"Box\"\n        {\n"
                        "            double size = 1\n"
                        "            float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n"
                        "        }\n    }\n}\n";
}

typedef std::array<PXR_NS::GfVec3d, 4> Box;

// The centre and three half-axes of the unit cube under each visible instance's transform.
std::vector<Box>
worldBoxes(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<Box> boxes;
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    EXPECT_TRUE(bool(instancer));
    PXR_NS::VtMatrix4dArray transforms;
    if (!instancer || !instancer.ComputeInstanceTransformsAtTime(&transforms, PXR_NS::UsdTimeCode(1.), PXR_NS::UsdTimeCode(1.))) {
        ADD_FAILURE() << "no instance transforms";

        return boxes;
    }
    for (const PXR_NS::GfMatrix4d& m : transforms) {
        Box box;
        box[0] = m.ExtractTranslation();
        for (int a = 0; a < 3; ++a) {
            box[a + 1] = PXR_NS::GfVec3d(m[a][0], m[a][1], m[a][2]) * 0.5;
        }
        boxes.push_back(box);
    }

    return boxes;
}

// Separating axis test of two oriented boxes; touching or overlapping by less than tolerance is apart.
bool
overlap(const Box& a,
        const Box& b,
        double tolerance)
{
    std::vector<PXR_NS::GfVec3d> axes;
    for (int i = 1; i <= 3; ++i) {
        axes.push_back(a[i]);
        axes.push_back(b[i]);
    }
    for (int i = 1; i <= 3; ++i) {
        for (int j = 1; j <= 3; ++j) {
            axes.push_back(PXR_NS::GfCross(a[i], b[j]));
        }
    }
    const PXR_NS::GfVec3d between = b[0] - a[0];
    for (PXR_NS::GfVec3d axis : axes) {
        const double length = axis.GetLength();
        if (length < 1e-9) {
            continue;
        }
        axis /= length;
        double reach = 0.;
        for (int i = 1; i <= 3; ++i) {
            reach += std::fabs(PXR_NS::GfDot(a[i], axis)) + std::fabs(PXR_NS::GfDot(b[i], axis));
        }
        if (std::fabs(PXR_NS::GfDot(between, axis)) >= reach - tolerance) {
            return false;
        }
    }

    return true;
}

std::size_t
overlappingPairs(const std::vector<Box>& boxes)
{
    std::size_t pairs = 0;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        for (std::size_t j = i + 1; j < boxes.size(); ++j) {
            pairs += overlap(boxes[i], boxes[j], 1e-4) ? 1 : 0;
        }
    }

    return pairs;
}

template <typename T>
T
valueOf(const PXR_NS::UsdAttribute& attribute,
        double time = 1.)
{
    T value;
    EXPECT_TRUE(attribute.Get(&value, PXR_NS::UsdTimeCode(time))) << attribute.GetPath().GetString();

    return value;
}

std::set<std::int64_t>
idsOf(const PXR_NS::VtInt64Array& ids)
{
    return std::set<std::int64_t>(ids.cbegin(), ids.cend());
}
} // anonymous namespace

class USDInstanceOverlapTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        std::error_code ignored;
        for (const std::filesystem::path& file : _files) {
            std::filesystem::remove(file, ignored);
        }

        BaseTest::TearDown();
    }

    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_instance_overlap_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    NodePtr overlapNode(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINSTANCEOVERLAP));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        KnobStringPtr instancer = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDInstanceOverlapParamInstancer));
        EXPECT_TRUE(bool(instancer));
        if (instancer) {
            instancer->setValue(std::string("/World/inst"));
        }
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        ASSERT_TRUE(bool(range));
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        EXPECT_TRUE(bool(stage));

        return stage;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDInstanceOverlapTest, KnobsAreNamedAfterTheirLabels)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINSTANCEOVERLAP));
    ASSERT_TRUE(bool(node));
    const char* const names[] = {
        kUSDInstanceOverlapParamInstancer,
        kUSDInstanceOverlapParamShape,
        kUSDInstanceOverlapParamPadding,
        kUSDInstanceOverlapParamUpAxis,
        kUSDInstanceOverlapParamMode,
        kUSDInstanceOverlapParamPriority,
        kUSDInstanceOverlapParamPriorityAttribute,
        kUSDInstanceOverlapParamSeed,
        kUSDInstanceOverlapParamIterations,
        kUSDInstanceOverlapParamLeftoverAction,
        kUSDInstanceOverlapParamHideInstead,
        kUSDInstanceOverlapParamOutputGroup,
        kUSDInstanceOverlapParamCollisionPattern,
        kUSDInstanceOverlapParamCollisionPurpose,
    };
    for (const char* name : names) {
        EXPECT_TRUE(bool(node->getKnobByName(name))) << name;
    }
    EXPECT_EQ(std::string("Collision Purpose"), node->getKnobByName(kUSDInstanceOverlapParamCollisionPurpose)->getLabel());
    EXPECT_EQ(std::string("Hide Instead"), node->getKnobByName(kUSDInstanceOverlapParamHideInstead)->getLabel());
}

TEST_F(USDInstanceOverlapTest, RemoveLeavesNoOverlappingPair)
{
    setProjectRange(1, 1);
    const NodePtr input = readUsda(cubesScene());
    const PXR_NS::UsdStageRefPtr before = composed(input);
    ASSERT_TRUE(bool(before));
    EXPECT_GT(overlappingPairs(worldBoxes(before)), (std::size_t)100);

    const PXR_NS::UsdStageRefPtr stage = composed(overlapNode(input));
    ASSERT_TRUE(bool(stage));
    const std::vector<Box> boxes = worldBoxes(stage);
    EXPECT_LT(boxes.size(), kInstanceCount);
    EXPECT_GT(boxes.size(), (std::size_t)20);
    EXPECT_EQ((std::size_t)0, overlappingPairs(boxes));

    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    const PXR_NS::VtInt64Array ids = valueOf<PXR_NS::VtInt64Array>(instancer.GetIdsAttr());
    ASSERT_EQ(boxes.size(), ids.size());
    EXPECT_EQ(ids.size(), valueOf<PXR_NS::VtIntArray>(instancer.GetProtoIndicesAttr()).size());
    EXPECT_EQ(ids.size(), valueOf<PXR_NS::VtVec3fArray>(instancer.GetPositionsAttr()).size());
    EXPECT_EQ(ids.size(), valueOf<PXR_NS::VtQuathArray>(instancer.GetOrientationsAttr()).size());
    EXPECT_EQ(ids.size(), valueOf<PXR_NS::VtVec3fArray>(instancer.GetScalesAttr()).size());
    const PXR_NS::VtVec3fArray tints = valueOf<PXR_NS::VtVec3fArray>(instancer.GetPrim().GetAttribute(PXR_NS::TfToken("primvars:tint")));
    ASSERT_EQ(ids.size(), tints.size());
    const PXR_NS::VtVec3fArray inputPositions = valueOf<PXR_NS::VtVec3fArray>(PXR_NS::UsdGeomPointInstancer(before->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetPositionsAttr());
    const PXR_NS::VtVec3fArray positions = valueOf<PXR_NS::VtVec3fArray>(instancer.GetPositionsAttr());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        ASSERT_GE(ids[i], 0);
        ASSERT_LT(ids[i], (std::int64_t)kInstanceCount);
        EXPECT_EQ((float)ids[i], tints[i][0]) << i;
        EXPECT_EQ(inputPositions[(std::size_t)ids[i]], positions[i]) << i;
    }
    EXPECT_EQ(ids.size(), idsOf(ids).size());
}

TEST_F(USDInstanceOverlapTest, HideInsteadHidesTheLosers)
{
    setProjectRange(1, 1);
    const NodePtr input = readUsda(cubesScene());
    const PXR_NS::UsdStageRefPtr removed = composed(overlapNode(input));
    ASSERT_TRUE(bool(removed));
    const std::set<std::int64_t> kept = idsOf(valueOf<PXR_NS::VtInt64Array>(PXR_NS::UsdGeomPointInstancer(removed->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetIdsAttr()));
    std::set<std::int64_t> losers;
    for (std::int64_t id = 0; id < (std::int64_t)kInstanceCount; ++id) {
        if (kept.find(id) == kept.end()) {
            losers.insert(id);
        }
    }
    ASSERT_FALSE(losers.empty());

    const NodePtr node = overlapNode(input);
    KnobBoolPtr hide = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kUSDInstanceOverlapParamHideInstead));
    ASSERT_TRUE(bool(hide));
    hide->setValue(true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    EXPECT_EQ(losers, idsOf(valueOf<PXR_NS::VtInt64Array>(instancer.GetInvisibleIdsAttr())));
    EXPECT_EQ(kInstanceCount, valueOf<PXR_NS::VtIntArray>(instancer.GetProtoIndicesAttr()).size());
    EXPECT_FALSE(instancer.GetIdsAttr().HasAuthoredValue());
    const std::vector<Box> boxes = worldBoxes(stage);
    EXPECT_EQ(kept.size(), boxes.size());
    EXPECT_EQ((std::size_t)0, overlappingPairs(boxes));
}

TEST_F(USDInstanceOverlapTest, OutputGroupKeepsEveryInstance)
{
    setProjectRange(1, 1);
    const NodePtr input = readUsda(cubesScene());
    const NodePtr node = overlapNode(input);
    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDInstanceOverlapParamOutputGroup));
    ASSERT_TRUE(bool(group));
    group->setValue(std::string("overlapping"));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    EXPECT_EQ(kInstanceCount, valueOf<PXR_NS::VtIntArray>(instancer.GetProtoIndicesAttr()).size());
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(instancer).GetPrimvar(PXR_NS::TfToken("overlapping"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->vertex, primvar.GetInterpolation());
    const PXR_NS::VtIntArray members = valueOf<PXR_NS::VtIntArray>(primvar.GetAttr());
    ASSERT_EQ(kInstanceCount, members.size());
    std::vector<Box> kept;
    const std::vector<Box> boxes = worldBoxes(stage);
    ASSERT_EQ(kInstanceCount, boxes.size());
    std::size_t flagged = 0;
    for (std::size_t i = 0; i < kInstanceCount; ++i) {
        if (members[i]) {
            ++flagged;
        } else {
            kept.push_back(boxes[i]);
        }
    }
    EXPECT_GT(flagged, (std::size_t)0);
    EXPECT_EQ((std::size_t)0, overlappingPairs(kept));
}

TEST_F(USDInstanceOverlapTest, CustomPerInstanceArraysStayInStep)
{
    setProjectRange(1, 1);
    std::ostringstream weights;
    for (std::size_t i = 0; i < kInstanceCount; ++i) {
        weights << ((i == 0) ? "" : ", ") << i;
    }
    const NodePtr input = readUsda(cubesScene("        float[] weight = [" + weights.str() + "]\n        float[] lookup = [1, 2, 3]\n"));
    const NodePtr node = overlapNode(input);
    KnobChoicePtr priority = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kUSDInstanceOverlapParamPriority));
    KnobStringPtr attribute = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDInstanceOverlapParamPriorityAttribute));
    ASSERT_TRUE(bool(priority));
    ASSERT_TRUE(bool(attribute));
    priority->setValue((int)InstanceOverlap::Priority::Descending);
    attribute->setValue(std::string("weight"));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    const PXR_NS::VtInt64Array ids = valueOf<PXR_NS::VtInt64Array>(instancer.GetIdsAttr());
    ASSERT_LT(ids.size(), kInstanceCount);
    const PXR_NS::VtFloatArray weight = valueOf<PXR_NS::VtFloatArray>(instancer.GetPrim().GetAttribute(PXR_NS::TfToken("weight")));
    ASSERT_EQ(ids.size(), weight.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        EXPECT_EQ((float)ids[i], weight[i]) << i;
    }
    EXPECT_EQ((std::int64_t)kInstanceCount - 1, *std::max_element(ids.cbegin(), ids.cend()));
    EXPECT_EQ((std::size_t)3, valueOf<PXR_NS::VtFloatArray>(instancer.GetPrim().GetAttribute(PXR_NS::TfToken("lookup"))).size());
}

TEST_F(USDInstanceOverlapTest, AnimatedArraysAreFilteredAtEverySample)
{
    setProjectRange(1, 1);
    const NodePtr input = readUsda(cubesScene(std::string(), true, true));
    const PXR_NS::UsdStageRefPtr before = composed(input);
    ASSERT_TRUE(bool(before));
    const PXR_NS::UsdGeomPointInstancer source(before->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(source));
    const PXR_NS::VtVec3fArray first = valueOf<PXR_NS::VtVec3fArray>(source.GetPositionsAttr(), 1.);
    const PXR_NS::VtVec3fArray second = valueOf<PXR_NS::VtVec3fArray>(source.GetPositionsAttr(), 2.);
    ASSERT_EQ(kInstanceCount, first.size());
    ASSERT_EQ(kInstanceCount, second.size());

    const PXR_NS::UsdStageRefPtr stage = composed(overlapNode(input));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    const PXR_NS::VtInt64Array ids = valueOf<PXR_NS::VtInt64Array>(instancer.GetIdsAttr());
    ASSERT_LT(ids.size(), kInstanceCount);
    ASSERT_GT(ids.size(), (std::size_t)20);
    EXPECT_EQ((std::size_t)0, overlappingPairs(worldBoxes(stage)));
    const PXR_NS::VtVec3fArray keptFirst = valueOf<PXR_NS::VtVec3fArray>(instancer.GetPositionsAttr(), 1.);
    const PXR_NS::VtVec3fArray keptSecond = valueOf<PXR_NS::VtVec3fArray>(instancer.GetPositionsAttr(), 2.);
    ASSERT_EQ(ids.size(), keptFirst.size());
    ASSERT_EQ(ids.size(), keptSecond.size());
    ASSERT_EQ(ids.size(), valueOf<PXR_NS::VtVec3fArray>(instancer.GetScalesAttr()).size());
    const PXR_NS::VtVec3fArray tints = valueOf<PXR_NS::VtVec3fArray>(instancer.GetPrim().GetAttribute(PXR_NS::TfToken("primvars:tint")));
    ASSERT_EQ(ids.size(), tints.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const std::int64_t index = ids[i] - 1000;
        ASSERT_GE(index, 0);
        ASSERT_LT(index, (std::int64_t)kInstanceCount);
        EXPECT_EQ(first[(std::size_t)index], keptFirst[i]) << i;
        EXPECT_EQ(second[(std::size_t)index], keptSecond[i]) << i;
        EXPECT_EQ((float)index, tints[i][0]) << i;
    }
}

TEST_F(USDInstanceOverlapTest, HideInsteadNamesAuthoredIds)
{
    setProjectRange(1, 1);
    const NodePtr input = readUsda(cubesScene(std::string(), false, true));
    const PXR_NS::UsdStageRefPtr removed = composed(overlapNode(input));
    ASSERT_TRUE(bool(removed));
    const std::set<std::int64_t> kept = idsOf(valueOf<PXR_NS::VtInt64Array>(PXR_NS::UsdGeomPointInstancer(removed->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetIdsAttr()));
    std::set<std::int64_t> losers;
    for (std::int64_t id = 1000; id < 1000 + (std::int64_t)kInstanceCount; ++id) {
        if (kept.find(id) == kept.end()) {
            losers.insert(id);
        }
    }
    ASSERT_FALSE(losers.empty());
    ASSERT_FALSE(kept.empty());

    const NodePtr node = overlapNode(input);
    KnobBoolPtr hide = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kUSDInstanceOverlapParamHideInstead));
    ASSERT_TRUE(bool(hide));
    hide->setValue(true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    EXPECT_EQ(losers, idsOf(valueOf<PXR_NS::VtInt64Array>(instancer.GetInvisibleIdsAttr())));
    EXPECT_EQ(kInstanceCount, valueOf<PXR_NS::VtInt64Array>(instancer.GetIdsAttr()).size());
    EXPECT_EQ(kept.size(), worldBoxes(stage).size());
}

TEST_F(USDInstanceOverlapTest, IdsOfAnotherLengthAreAnError)
{
    setProjectRange(1, 1);
    const NodePtr node = overlapNode(readUsda(cubesScene("        int64[] ids = [0, 1, 2]\n")));
    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("ids")) << error;
}
