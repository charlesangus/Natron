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

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/InstanceExtraction.h"
#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<bool> Mask;

PXR_NS::SdfLayerRefPtr
layerOf(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return layer;
}

// Five instances, of a sphere and a box with transforms of their own, under a turned, scaled and
// translated parent.
std::string
sceneOf(const std::string& properties = std::string(),
        const std::string& extra = std::string())
{
    return "def Xform \"World\"\n{\n"
           "    double3 xformOp:translate = (10, 0, 5)\n    double xformOp:rotateY = 30\n    float3 xformOp:scale = (2, 1, 1)\n"
           "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateY\", \"xformOp:scale\"]\n"
           "    def PointInstancer \"inst\"\n    {\n"
           "        rel prototypes = [</World/Protos/Ball>, </World/Protos/Box>]\n"
           "        int[] protoIndices = [0, 1, 0, 1, 0]\n"
           "        point3f[] positions = [(0, 0, 0), (3, 0, 0), (6, 1, 0), (9, 0, 2), (12, 0, 0)]\n"
           "        quath[] orientations = [(1, 0, 0, 0), (0.7071, 0, 0.7071, 0), (1, 0, 0, 0), (0.7071, 0.7071, 0, 0), (1, 0, 0, 0)]\n"
           "        float3[] scales = [(1, 1, 1), (1, 2, 1), (1, 1, 1), (0.5, 1, 1), (3, 3, 3)]\n"
        + properties
        + "    }\n"
          "    def Scope \"Protos\"\n    {\n"
          "        def Sphere \"Ball\"\n        {\n            double3 xformOp:translate = (0, 2, 0)\n"
          "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n        }\n"
          "        def Cube \"Box\"\n        {\n            float3 xformOp:scale = (1, 1, 4)\n            uniform token[] xformOpOrder = [\"xformOp:scale\"]\n        }\n"
          "    }\n}\n"
        + extra;
}

InstanceSelector::Entry
entryOf(const std::string& path,
        const std::vector<InstanceSelector::IndexRange>& ranges = std::vector<InstanceSelector::IndexRange>())
{
    InstanceSelector::Entry entry;
    entry.path = path;
    entry.all = ranges.empty();
    entry.ranges = ranges;

    return entry;
}

const std::vector<InstanceSelector::IndexRange> kOneToThree(1, InstanceSelector::IndexRange { 1, 3 });

struct Fixture {
    PXR_NS::SdfLayerRefPtr inputLayer;
    PXR_NS::UsdStageRefPtr input;
    InstanceExtraction::Settings settings;
    std::vector<double> frames = std::vector<double>(1, 1.);
    InstanceExtraction::Extraction extraction;
    std::string error;
    PXR_NS::SdfLayerRefPtr layer;
    PXR_NS::SdfLayerRefPtr root;
    PXR_NS::UsdStageRefPtr output;

    explicit Fixture(const std::string& body)
        : inputLayer(layerOf(body))
        , input(PXR_NS::UsdStage::Open(inputLayer))
    {
        settings.primPath = PXR_NS::SdfPath("/extracted");
    }

    bool read(const std::vector<InstanceSelector::Entry>& entries)
    {
        return InstanceExtraction::readPointInstances(input, entries, settings, frames, [](double frame) { return frame; }, nullptr, &extraction, &error);
    }

    std::string errorOf(const std::vector<InstanceSelector::Entry>& entries)
    {
        EXPECT_FALSE(read(entries));

        return error;
    }

    // Composes the extracting layer over the input.
    void extract(const std::vector<InstanceSelector::Entry>& entries)
    {
        EXPECT_TRUE(read(entries)) << error;
        SceneLayerEdit edit;
        edit.layer = layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        edit.firstFrame = 1.;
        edit.lastFrame = 4.;
        EXPECT_TRUE(InstanceExtraction::authorExtraction(edit, extraction, nullptr, &error)) << error;
        root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        root->SetSubLayerPaths({ layer->GetIdentifier(), inputLayer->GetIdentifier() });
        output = PXR_NS::UsdStage::Open(root);
    }

    PXR_NS::UsdPrim prim(const std::string& path) const
    {
        return output->GetPrimAtPath(PXR_NS::SdfPath(path));
    }

    Mask mask() const
    {
        return PXR_NS::UsdGeomPointInstancer(prim("/World/inst")).ComputeMaskAtTime(PXR_NS::UsdTimeCode(1.));
    }

    PXR_NS::GfRange3d worldBound(const std::string& path) const
    {
        PXR_NS::UsdGeomBBoxCache cache(PXR_NS::UsdTimeCode(1.), { PXR_NS::UsdGeomTokens->default_ });

        return cache.ComputeWorldBound(prim(path)).ComputeAlignedRange();
    }

    // The world bound of one instance of the input, all others being hidden.
    PXR_NS::GfRange3d instanceBound(std::int64_t index) const
    {
        const PXR_NS::SdfPath path("/World/inst");
        PXR_NS::SdfLayerRefPtr single = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        single->SetSubLayerPaths({ inputLayer->GetIdentifier() });
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(single);
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(path));
        PXR_NS::VtInt64Array others;
        for (std::int64_t i = 0; i < 5; ++i) {
            if (i != index) {
                others.push_back(i);
            }
        }
        instancer.GetInvisibleIdsAttr().Set(others);
        PXR_NS::VtVec3fArray extent;
        EXPECT_TRUE(instancer.ComputeExtentAtTime(&extent, PXR_NS::UsdTimeCode(1.), PXR_NS::UsdTimeCode(1.),
                                                  PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(1.)).GetLocalToWorldTransform(instancer.GetPrim())));

        return (extent.size() == 2) ? PXR_NS::GfRange3d(PXR_NS::GfVec3d(extent[0]), PXR_NS::GfVec3d(extent[1])) : PXR_NS::GfRange3d();
    }
};

void
expectNear(const PXR_NS::GfRange3d& expected,
           const PXR_NS::GfRange3d& actual)
{
    EXPECT_FALSE(expected.IsEmpty());
    EXPECT_FALSE(actual.IsEmpty());
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected.GetMin()[i], actual.GetMin()[i], 1e-3);
        EXPECT_NEAR(expected.GetMax()[i], actual.GetMax()[i], 1e-3);
    }
}

bool
contains(const std::string& text,
         const char* part)
{
    return text.find(part) != std::string::npos;
}

// An instancer drawing one sphere of its own, count times.
std::string
instancerOf(const std::string& name,
            const std::string& properties = std::string())
{
    return "def PointInstancer \"" + name + "\"\n{\n"
        + "    rel prototypes = </" + name + "/Ball>\n    int[] protoIndices = [0, 0]\n    point3f[] positions = [(0, 0, 0), (5, 0, 0)]\n"
        + properties + "    def Sphere \"Ball\"\n    {\n    }\n}\n";
}
} // anonymous namespace

TEST(InstanceExtraction, ExtractedPrimsAreWhereTheirInstancesWere)
{
    Fixture f(sceneOf());
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_TRUE(f.extraction.warnings.empty());
    EXPECT_EQ(3u, f.extraction.prims.size());
    for (int i = 1; i <= 3; ++i) {
        const std::string path = "/extracted/inst/instance_" + std::to_string(i);
        ASSERT_TRUE(bool(f.prim(path))) << path;
        EXPECT_FALSE(f.prim(path).IsInstanceProxy());
        EXPECT_FALSE(f.prim(path).IsInstance());
        expectNear(f.instanceBound(i), f.worldBound(path));
    }
    EXPECT_FALSE(bool(f.prim("/extracted/inst/instance_0")));
    EXPECT_EQ("Xform", f.prim("/extracted/inst").GetTypeName().GetString());
    EXPECT_EQ("Sphere", f.prim("/extracted/inst/instance_2").GetTypeName().GetString());
    EXPECT_EQ("Cube", f.prim("/extracted/inst/instance_1").GetTypeName().GetString());
}

TEST(InstanceExtraction, HidingTheSourceLeavesItsInactiveIds)
{
    Fixture f(sceneOf("        int64[] invisibleIds = [0]\n"));
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ(Mask({ false, false, false, false, true }), f.mask());
    EXPECT_FALSE(f.prim("/World/inst").HasAuthoredMetadata(PXR_NS::UsdGeomTokens->inactiveIds));
}

TEST(InstanceExtraction, DeactivatingTheSourceLeavesItsInvisibleIds)
{
    Fixture f(sceneOf("        int64[] invisibleIds = [0]\n"));
    f.settings.removal = InstanceAuthoring::eRemovalDeactivate;
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ(Mask({ false, false, false, false, true }), f.mask());
    PXR_NS::VtInt64Array invisible;
    PXR_NS::UsdGeomPointInstancer(f.prim("/World/inst")).GetInvisibleIdsAttr().Get(&invisible);
    EXPECT_EQ(PXR_NS::VtInt64Array({ 0 }), invisible);
    EXPECT_FALSE(bool(f.layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/inst.invisibleIds"))));
}

TEST(InstanceExtraction, AuthoredIdsNameTheSourceAndIndicesTheCopies)
{
    Fixture f(sceneOf("        int64[] ids = [10, 11, 12, 13, 14]\n"));
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ(Mask({ true, false, false, false, true }), f.mask());
    EXPECT_TRUE(bool(f.prim("/extracted/inst/instance_1")));
    PXR_NS::VtInt64Array invisible;
    PXR_NS::UsdGeomPointInstancer(f.prim("/World/inst")).GetInvisibleIdsAttr().Get(&invisible);
    EXPECT_EQ(PXR_NS::VtInt64Array({ 11, 12, 13 }), invisible);
}

TEST(InstanceExtraction, ExtractedPrimsCanBeEdited)
{
    Fixture f("def PointInstancer \"inst\"\n{\n    rel prototypes = </Asset>\n    int[] protoIndices = [0]\n    point3f[] positions = [(1, 2, 3)]\n}\n"
              "def Xform \"Source\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
              "def Xform \"Asset\" (\n    instanceable = true\n    references = </Source>\n)\n{\n}\n");
    EXPECT_TRUE(f.input->GetPrimAtPath(PXR_NS::SdfPath("/Asset")).IsInstance());
    f.extract({ entryOf("/inst") });

    const PXR_NS::UsdPrim geo = f.prim("/extracted/inst/instance_0/Geo");
    ASSERT_TRUE(bool(geo));
    EXPECT_FALSE(geo.IsInstanceProxy());
    EXPECT_TRUE(geo.GetAttribute(PXR_NS::TfToken("radius")).Set(3.));
}

TEST(InstanceExtraction, NameAndHierarchyFollowTheSettings)
{
    Fixture f(sceneOf());
    f.settings.primName = "rock";
    f.settings.flatten = true;
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_TRUE(bool(f.prim("/extracted/rock_2")));
    EXPECT_FALSE(bool(f.prim("/extracted/inst")));
    expectNear(f.instanceBound(2), f.worldBound("/extracted/rock_2"));

    f.settings.primName = "2 rocks";
    EXPECT_TRUE(contains(f.errorOf({ entryOf("/World/inst") }), "cannot start a prim name"));
}

TEST(InstanceExtraction, AnExistingPrimitivePathKeepsItsTransformAndType)
{
    Fixture f(sceneOf(std::string(), "def Scope \"Set\"\n{\n    def Xform \"Rocks\"\n    {\n        double3 xformOp:translate = (0, 100, 0)\n"
                                     "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n"));
    f.settings.primPath = PXR_NS::SdfPath("/Set/Rocks");
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ("Scope", f.prim("/Set").GetTypeName().GetString());
    PXR_NS::GfMatrix4d parent;
    bool resets = false;
    PXR_NS::UsdGeomXformable(f.prim("/Set/Rocks")).GetLocalTransformation(&parent, &resets);
    EXPECT_EQ(PXR_NS::GfVec3d(0., 100., 0.), parent.ExtractTranslation());
    for (int i = 1; i <= 3; ++i) {
        expectNear(f.instanceBound(i), f.worldBound("/Set/Rocks/inst/instance_" + std::to_string(i)));
    }
}

TEST(InstanceExtraction, AParentWithoutAnInverseTransformStillPlacesThePrims)
{
    Fixture f(sceneOf(std::string(), "def Xform \"Rocks\"\n{\n    float3 xformOp:scale = (0, 1, 1)\n    uniform token[] xformOpOrder = [\"xformOp:scale\"]\n}\n"));
    f.settings.primPath = PXR_NS::SdfPath("/Rocks");
    f.extract({ entryOf("/World/inst", kOneToThree) });

    expectNear(f.instanceBound(3), f.worldBound("/Rocks/inst/instance_3"));
}

TEST(InstanceExtraction, OnlyPrototypesWithoutATransformBecomeXforms)
{
    Fixture f("def PointInstancer \"inst\"\n{\n    rel prototypes = [</inst/A>, </inst/B>, </inst/C>]\n    int[] protoIndices = [0, 1, 2]\n"
              "    point3f[] positions = [(1, 0, 0), (2, 0, 0), (3, 0, 0)]\n"
              "    def \"A\"\n    {\n        def Sphere \"Geo\"\n        {\n        }\n    }\n    def Scope \"B\"\n    {\n    }\n    def Sphere \"C\"\n    {\n    }\n}\n");
    f.extract({ entryOf("/inst") });

    EXPECT_EQ("Xform", f.prim("/extracted/inst/instance_0").GetTypeName().GetString());
    EXPECT_EQ("Xform", f.prim("/extracted/inst/instance_1").GetTypeName().GetString());
    EXPECT_EQ("Sphere", f.prim("/extracted/inst/instance_2").GetTypeName().GetString());
    EXPECT_NEAR(1., f.worldBound("/extracted/inst/instance_0").GetMidpoint()[0], 1e-6);
}

TEST(InstanceExtraction, InstancersCompetingForAPathAreAnError)
{
    Fixture f(instancerOf("a") + instancerOf("b"));
    f.extract({ entryOf("/a"), entryOf("/b") });
    EXPECT_EQ(4u, f.extraction.prims.size());

    f.settings.flatten = true;
    const std::string error = f.errorOf({ entryOf("/a"), entryOf("/b") });
    EXPECT_TRUE(contains(error, "/a[0] and /b[0] would both be extracted to /extracted/instance_0")) << error;
    EXPECT_TRUE(contains(error, "Flatten Hierarchy")) << error;
}

TEST(InstanceExtraction, APrimAlreadyAtTheExtractedPathIsAnError)
{
    Fixture f(instancerOf("a") + "def \"extracted\"\n{\n    def \"a\"\n    {\n        def \"instance_1\"\n        {\n        }\n    }\n}\n");

    EXPECT_TRUE(contains(f.errorOf({ entryOf("/a") }), "The input already has a prim at /extracted/a/instance_1"));
}

TEST(InstanceExtraction, OnlyInstancersThatCanBeEditedAreExtracted)
{
    Fixture f(sceneOf(std::string(), "def Xform \"Asset\"\n{\n    def PointInstancer \"inner\"\n    {\n        int[] protoIndices = [0]\n        point3f[] positions = [(0, 0, 0)]\n    }\n}\n"
                                     "def \"Copy\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n"));

    EXPECT_TRUE(contains(f.errorOf({ entryOf("/World") }), "/World is not a point instancer"));
    EXPECT_TRUE(contains(f.errorOf({ entryOf("/Copy/inner") }), "/Copy"));
}

TEST(InstanceExtraction, AnInstancerUsedAsAPrototypeIsAnError)
{
    Fixture f(instancerOf("a") + "def PointInstancer \"outer\"\n{\n    rel prototypes = </a>\n    int[] protoIndices = [0]\n    point3f[] positions = [(0, 0, 0)]\n}\n");

    EXPECT_TRUE(contains(f.errorOf({ entryOf("/a") }), "/a is drawn as a prototype of the point instancer /outer"));
    f.extract({ entryOf("/outer") });
    EXPECT_TRUE(f.prim("/extracted/outer/instance_0").IsA<PXR_NS::UsdGeomPointInstancer>());
}

TEST(InstanceExtraction, PrimitivePathCannotBeInsideAnInstancerInstanceOrPrototype)
{
    Fixture f(sceneOf(std::string(), "def Xform \"Asset\"\n{\n    def Xform \"In\"\n    {\n    }\n}\ndef \"Copy\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n"
                                     "def Xform \"Off\" (\n    active = false\n)\n{\n}\n"));
    const std::vector<InstanceSelector::Entry> entries(1, entryOf("/World/inst"));

    f.settings.primPath = PXR_NS::SdfPath("/World/inst/new");
    EXPECT_TRUE(contains(f.errorOf(entries), "inside the point instancer /World/inst"));
    f.settings.primPath = PXR_NS::SdfPath("/Copy/In");
    EXPECT_TRUE(contains(f.errorOf(entries), "inside the instance /Copy"));
    f.settings.primPath = PXR_NS::SdfPath("/Off/new");
    EXPECT_TRUE(contains(f.errorOf(entries), "/Off is inactive"));
    f.settings.primPath = PXR_NS::SdfPath("/World/Protos/Box/new");
    EXPECT_TRUE(contains(f.errorOf(entries), "inside the prototype /World/Protos/Box"));
}

TEST(InstanceExtraction, InstancesThatAreNotDrawnAreSkippedWithAWarning)
{
    Fixture f("def PointInstancer \"inst\" (\n    inactiveIds = [1]\n)\n{\n    rel prototypes = [</Ball>, </Off>, </Gone>]\n"
              "    int[] protoIndices = [0, 0, 0, 1, 2, 7]\n    int64[] invisibleIds = [0]\n"
              "    point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0), (5, 0, 0)]\n}\n"
              "def Sphere \"Ball\"\n{\n}\ndef Sphere \"Off\" (\n    active = false\n)\n{\n}\n");
    f.extract({ entryOf("/inst") });

    ASSERT_EQ(1u, f.extraction.prims.size());
    EXPECT_EQ("/extracted/inst/instance_2", f.extraction.prims[0].path.GetString());
    std::string warnings;
    for (const std::string& warning : f.extraction.warnings) {
        warnings += warning + "\n";
    }
    EXPECT_TRUE(contains(warnings, "Already hidden or inactive, so not extracted: /inst[0-1].")) << warnings;
    EXPECT_TRUE(contains(warnings, "prototype being inactive: /inst[3].")) << warnings;
    EXPECT_TRUE(contains(warnings, "prototype's path: /inst[4].")) << warnings;
    EXPECT_TRUE(contains(warnings, "out of range: /inst[5].")) << warnings;
}

TEST(InstanceExtraction, NothingIsExtractedFromAHiddenInstancerOrMissingIndices)
{
    Fixture f(instancerOf("a", "    token visibility = \"invisible\"\n") + instancerOf("b"));

    EXPECT_TRUE(f.read({ entryOf("/a") })) << f.error;
    EXPECT_TRUE(f.extraction.prims.empty());
    ASSERT_EQ(1u, f.extraction.warnings.size());
    EXPECT_TRUE(contains(f.extraction.warnings[0], "/a is hidden"));
    EXPECT_TRUE(f.read({ entryOf("/b", { { 7, 9 } }), entryOf("/nowhere") })) << f.error;
    EXPECT_TRUE(f.extraction.prims.empty());
    EXPECT_EQ(2u, f.extraction.warnings.size());
}

TEST(InstanceExtraction, InstancesWithoutPositionsAreAnError)
{
    Fixture f("def PointInstancer \"inst\"\n{\n    rel prototypes = </Ball>\n    int[] protoIndices = [0, 0]\n    point3f[] positions = [(0, 0, 0)]\n}\ndef Sphere \"Ball\"\n{\n}\n");

    EXPECT_TRUE(contains(f.errorOf({ entryOf("/inst") }), "no usable transforms"));
}

TEST(InstanceExtraction, TheDigestFollowsWhatIsAuthored)
{
    Fixture f(sceneOf());
    const std::vector<InstanceSelector::Entry> entries(1, entryOf("/World/inst", kOneToThree));
    EXPECT_TRUE(f.read(entries));
    const U64 digest = f.extraction.digest;
    EXPECT_TRUE(f.read(entries));
    EXPECT_EQ(digest, f.extraction.digest);

    f.settings.removal = InstanceAuthoring::eRemovalDeactivate;
    EXPECT_TRUE(f.read(entries));
    EXPECT_NE(digest, f.extraction.digest);
    f.settings.removal = InstanceAuthoring::eRemovalHide;

    EXPECT_TRUE(f.input->GetAttributeAtPath(PXR_NS::SdfPath("/World/Protos/Ball.xformOp:translate")).Set(PXR_NS::GfVec3d(0., 3., 0.)));
    EXPECT_TRUE(f.read(entries));
    EXPECT_NE(digest, f.extraction.digest);
}

TEST(InstanceExtraction, AbortingFailsWithoutAMessage)
{
    Fixture f("def PointInstancer \"inst\"\n{\n    rel prototypes = </Ball>\n}\ndef Sphere \"Ball\"\n{\n}\n");
    const PXR_NS::UsdGeomPointInstancer instancer(f.input->GetPrimAtPath(PXR_NS::SdfPath("/inst")));
    instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(5000, 0));
    instancer.CreatePositionsAttr().Set(PXR_NS::VtVec3fArray(5000, PXR_NS::GfVec3f(1.f)));
    const std::function<bool()> aborted = []() { return true; };

    EXPECT_FALSE(InstanceExtraction::readPointInstances(f.input, { entryOf("/inst") }, f.settings, f.frames, [](double frame) { return frame; }, aborted, &f.extraction, &f.error));
    EXPECT_TRUE(f.error.empty()) << f.error;
    EXPECT_TRUE(f.read({ entryOf("/inst") })) << f.error;
    SceneLayerEdit edit;
    edit.layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    EXPECT_FALSE(InstanceExtraction::authorExtraction(edit, f.extraction, aborted, &f.error));
    EXPECT_TRUE(f.error.empty()) << f.error;
}

namespace {
const std::vector<double> kFourFrames = { 1., 2., 3., 4. };
const char* const kMovingPositions = "        point3f[] positions.timeSamples = {\n"
                                     "            1: [(0, 0, 0), (3, 0, 0), (6, 1, 0), (9, 0, 2), (12, 0, 0)],\n"
                                     "            4: [(0, 0, 0), (3, 9, 0), (6, 1, 6), (9, 0, 2), (12, 3, 0)]\n        }\n";

// An instancer of spheres with whatever properties give it, below prims with whatever world gives.
std::string
instancerAt(const std::string& properties,
            const std::string& world = std::string(),
            const std::string& ball = std::string())
{
    return "def Xform \"World\"\n{\n" + world + "    def PointInstancer \"inst\"\n    {\n        rel prototypes = [</World/inst/Ball>, </World/inst/Box>]\n"
        + properties + "        def Sphere \"Ball\"\n        {\n" + ball + "        }\n        def Cube \"Box\"\n        {\n        }\n    }\n}\n";
}

const char* const kThreeInstances = "        int[] protoIndices = [0, 0, 0]\n        point3f[] positions = [(0, 0, 0), (3, 0, 0), (6, 0, 0)]\n";

// Three instances, of which the first dies and a fourth is born at frame 3.
const char* const kBirthAndDeath = "        int[] protoIndices = [0, 0, 0]\n"
                                   "        int64[] ids.timeSamples = {\n            1: [10, 11, 12],\n            3: [11, 12, 13]\n        }\n"
                                   "        point3f[] positions.timeSamples = {\n            1: [(0, 0, 0), (3, 0, 0), (6, 0, 0)],\n"
                                   "            2: [(0, 1, 0), (3, 1, 0), (6, 1, 0)],\n            3: [(3, 2, 0), (6, 2, 0), (9, 2, 0)],\n"
                                   "            4: [(3, 3, 0), (6, 3, 0), (9, 3, 0)]\n        }\n";

PXR_NS::GfMatrix4d
worldOf(const PXR_NS::UsdPrim& prim,
        double frame)
{
    return PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(frame)).GetLocalToWorldTransform(prim);
}

// Where the input draws the instance at index of /World/inst.
PXR_NS::GfMatrix4d
instanceWorld(const Fixture& f,
              std::size_t index,
              double frame)
{
    const PXR_NS::UsdTimeCode time(frame);
    const PXR_NS::UsdGeomPointInstancer instancer(f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    PXR_NS::VtArray<PXR_NS::GfMatrix4d> transforms;
    EXPECT_TRUE(instancer.ComputeInstanceTransformsAtTime(&transforms, time, time, PXR_NS::UsdGeomPointInstancer::IncludeProtoXform, PXR_NS::UsdGeomPointInstancer::IgnoreMask));

    return (index < transforms.size()) ? transforms[index] * worldOf(instancer.GetPrim(), frame) : PXR_NS::GfMatrix4d(0.);
}

bool
isDrawn(const Fixture& f,
        const std::string& path,
        double frame)
{
    return PXR_NS::UsdGeomImageable(f.prim(path)).ComputeVisibility(PXR_NS::UsdTimeCode(frame)) != PXR_NS::UsdGeomTokens->invisible;
}

std::vector<bool>
drawnAt(const Fixture& f,
        const std::string& path)
{
    std::vector<bool> drawn;
    for (double frame : kFourFrames) {
        drawn.push_back(isDrawn(f, path, frame));
    }

    return drawn;
}

void
expectFollows(const Fixture& f,
              const std::string& path,
              std::size_t index,
              const std::vector<double>& frames = kFourFrames)
{
    for (double frame : frames) {
        EXPECT_TRUE(PXR_NS::GfIsClose(instanceWorld(f, index, frame), worldOf(f.prim(path), frame), 1e-9)) << path << " at " << frame;
    }
}

PXR_NS::UsdAttribute
displayColorOf(const Fixture& f,
               const std::string& path)
{
    return f.prim(path).GetAttribute(PXR_NS::TfToken("primvars:displayColor"));
}

std::string
materialOf(const Fixture& f,
           const std::string& path,
           const PXR_NS::TfToken& purpose = PXR_NS::UsdShadeTokens->allPurpose)
{
    return PXR_NS::UsdShadeMaterialBindingAPI(f.prim(path)).ComputeBoundMaterial(purpose).GetPath().GetString();
}
} // anonymous namespace

TEST(InstanceExtraction, ExtractedPrimsFollowTheirMovingInstances)
{
    Fixture f(sceneOf(kMovingPositions));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ(kFourFrames, f.extraction.frames);
    for (std::size_t i = 1; i <= 3; ++i) {
        expectFollows(f, "/extracted/inst/instance_" + std::to_string(i), i);
    }
    const PXR_NS::SdfPath moving("/extracted/inst/instance_1.xformOp:transform");
    EXPECT_EQ(4u, f.layer->GetNumTimeSamplesForPath(moving));
    // Its position is the same at both samples.
    EXPECT_EQ(0u, f.layer->GetNumTimeSamplesForPath(PXR_NS::SdfPath("/extracted/inst/instance_3.xformOp:transform")));
    EXPECT_FALSE(bool(f.layer->GetAttributeAtPath(PXR_NS::SdfPath("/extracted/inst/instance_1.visibility"))));
}

TEST(InstanceExtraction, VelocitiesMoveExtractedPrimsToo)
{
    Fixture f(instancerAt(std::string("        int[] protoIndices = [0, 0]\n        point3f[] positions.timeSamples = {\n            1: [(0, 0, 0), (3, 0, 0)]\n        }\n")
                          + "        vector3f[] velocities.timeSamples = {\n            1: [(0, 24, 0), (0, 0, 48)]\n        }\n"));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    expectFollows(f, "/extracted/inst/instance_0", 0);
    expectFollows(f, "/extracted/inst/instance_1", 1);
    EXPECT_NE(worldOf(f.prim("/extracted/inst/instance_1"), 1.), worldOf(f.prim("/extracted/inst/instance_1"), 3.));
}

TEST(InstanceExtraction, StillInstancesTakeNoTimeSamples)
{
    Fixture f(sceneOf("        color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0), (0, 1, 1)] (\n            interpolation = \"vertex\"\n        )\n"));
    f.extract({ entryOf("/World/inst") });
    std::string single;
    EXPECT_TRUE(f.layer->ExportToString(&single));
    const U64 digest = f.extraction.digest;
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });
    std::string several;
    EXPECT_TRUE(f.layer->ExportToString(&several));

    EXPECT_TRUE(f.extraction.frames.empty());
    EXPECT_EQ(digest, f.extraction.digest);
    EXPECT_EQ(single, several);
}

TEST(InstanceExtraction, InstancesAreFollowedByIdThroughBirthsAndDeaths)
{
    Fixture f(instancerAt(kBirthAndDeath));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    EXPECT_TRUE(f.extraction.warnings.empty());
    EXPECT_EQ(4u, f.extraction.prims.size());
    EXPECT_EQ(std::vector<bool>({ true, true, false, false }), drawnAt(f, "/extracted/inst/instance_0"));
    EXPECT_EQ(std::vector<bool>({ true, true, true, true }), drawnAt(f, "/extracted/inst/instance_1"));
    EXPECT_EQ(std::vector<bool>({ false, false, true, true }), drawnAt(f, "/extracted/inst/instance_3"));
    expectFollows(f, "/extracted/inst/instance_0", 0, { 1., 2. });
    expectFollows(f, "/extracted/inst/instance_1", 1, { 1., 2. });
    expectFollows(f, "/extracted/inst/instance_1", 0, { 3., 4. });
    expectFollows(f, "/extracted/inst/instance_3", 2, { 3., 4. });
    for (double frame : kFourFrames) {
        const Mask mask = PXR_NS::UsdGeomPointInstancer(f.prim("/World/inst")).ComputeMaskAtTime(PXR_NS::UsdTimeCode(frame));
        EXPECT_EQ(Mask({ false, false, false }), mask) << frame;
    }
}

TEST(InstanceExtraction, NamedIndicesAreLookedUpOnceAtTheFirstFrame)
{
    Fixture f(instancerAt(kBirthAndDeath));
    f.frames = kFourFrames;
    f.settings.deactivateExtracted = true;
    f.extract({ entryOf("/World/inst", { InstanceSelector::IndexRange { 0, 1 } }) });

    EXPECT_EQ(2u, f.extraction.prims.size());
    EXPECT_FALSE(isDrawn(f, "/extracted/inst/instance_0", 3.));
    expectFollows(f, "/extracted/inst/instance_1", 0, { 3., 4. });
    EXPECT_EQ(Mask({ false, true, true }), PXR_NS::UsdGeomPointInstancer(f.prim("/World/inst")).ComputeMaskAtTime(PXR_NS::UsdTimeCode(3.)));
    EXPECT_TRUE(f.prim("/World/inst").IsActive());
}

TEST(InstanceExtraction, FreezingAuthorsTheStateOfOneFrame)
{
    Fixture f(instancerAt(kBirthAndDeath, std::string(), "            token visibility.timeSamples = {\n                1: \"invisible\",\n                2: \"inherited\",\n                3: \"invisible\"\n            }\n"));
    f.frames = std::vector<double>(1, 2.);
    f.extract({ entryOf("/World/inst") });

    EXPECT_TRUE(f.extraction.frames.empty());
    EXPECT_TRUE(f.layer->ListAllTimeSamples().empty());
    EXPECT_EQ(3u, f.extraction.prims.size());
    for (std::size_t i = 0; i < 3; ++i) {
        const std::string path = "/extracted/inst/instance_" + std::to_string(i);
        EXPECT_EQ(std::vector<bool>({ true, true, true, true }), drawnAt(f, path));
        for (double frame : kFourFrames) {
            EXPECT_TRUE(PXR_NS::GfIsClose(instanceWorld(f, i, 2.), worldOf(f.prim(path), frame), 1e-9));
        }
    }
}

TEST(InstanceExtraction, AnimatedInvisibleIdsHideTheExtractedPrims)
{
    Fixture f(instancerAt(std::string(kThreeInstances) + "        int64[] invisibleIds.timeSamples = {\n            1: [0, 1],\n            2: [1],\n            4: [1, 2]\n        }\n"));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    EXPECT_EQ(std::vector<bool>({ false, true, true, true }), drawnAt(f, "/extracted/inst/instance_0"));
    EXPECT_FALSE(bool(f.prim("/extracted/inst/instance_1")));
    EXPECT_EQ(std::vector<bool>({ true, true, true, false }), drawnAt(f, "/extracted/inst/instance_2"));
    ASSERT_EQ(1u, f.extraction.warnings.size());
    EXPECT_EQ("Already hidden or inactive, so not extracted: /World/inst[1].", f.extraction.warnings.front());
    for (double frame : kFourFrames) {
        EXPECT_EQ(Mask({ false, false, false }), PXR_NS::UsdGeomPointInstancer(f.prim("/World/inst")).ComputeMaskAtTime(PXR_NS::UsdTimeCode(frame)));
    }
}

TEST(InstanceExtraction, VisibilityOfTheInstancerAndThePrototypeIsKept)
{
    Fixture f(instancerAt(std::string(kThreeInstances) + "        token visibility.timeSamples = {\n            1: \"inherited\",\n            2: \"invisible\",\n            3: \"inherited\"\n        }\n",
                          std::string(), "            token visibility.timeSamples = {\n                1: \"inherited\",\n                4: \"invisible\"\n            }\n"));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    EXPECT_EQ(std::vector<bool>({ true, false, true, false }), drawnAt(f, "/extracted/inst/instance_0"));
}

TEST(InstanceExtraction, SwitchingPrototypesKeepsTheFirstWithAWarning)
{
    Fixture f(instancerAt("        int[] protoIndices.timeSamples = {\n            1: [0, 1],\n            3: [1, 1]\n        }\n        point3f[] positions = [(0, 0, 0), (3, 0, 0)]\n"));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    EXPECT_EQ("Sphere", f.prim("/extracted/inst/instance_0").GetTypeName().GetString());
    ASSERT_EQ(1u, f.extraction.warnings.size());
    EXPECT_EQ("Drawn with another prototype at some frames, but extracted with the one they have first: /World/inst[0].", f.extraction.warnings.front());
}

TEST(InstanceExtraction, MovingAncestorsAndPrototypesAreFollowed)
{
    const std::string moves = "    double3 xformOp:translate.timeSamples = {\n        1: (0, 0, 0),\n        4: (3, 6, 9)\n    }\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
    Fixture f(instancerAt(kThreeInstances, moves, moves) + "def Xform \"extracted\"\n{\n    double xformOp:rotateY.timeSamples = {\n        1: 0,\n        4: 90\n    }\n    uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n}\n");
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    for (std::size_t i = 0; i < 3; ++i) {
        expectFollows(f, "/extracted/inst/instance_" + std::to_string(i), i);
    }
}

TEST(InstanceExtraction, LaterFramesThatCannotBeReadAreNamed)
{
    Fixture f(instancerAt("        int[] protoIndices = [0, 0]\n        point3f[] positions.timeSamples = {\n            1: [(0, 0, 0), (3, 0, 0)],\n            3: [(0, 0, 0)]\n        }\n"));
    f.frames = kFourFrames;
    EXPECT_EQ("The instances of /World/inst have no usable transforms at frame 3. Give it one position per instance.", f.errorOf({ entryOf("/World/inst") }));

    Fixture g(instancerAt(std::string(kThreeInstances) + "        int64[] ids.timeSamples = {\n            1: [1, 2, 3],\n            2: [1, 2]\n        }\n"));
    g.frames = kFourFrames;
    EXPECT_TRUE(contains(g.errorOf({ entryOf("/World/inst", { InstanceSelector::IndexRange { 0, 0 } }) }), "3 instances but 2 ids"));
}

TEST(InstanceExtraction, EachPrimTakesItsElementOfTheInstancersPrimvars)
{
    const std::string colors = "        color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1)] (\n            interpolation = \"varying\"\n        )\n"
                               "        float[] primvars:pair = [1, 2, 3, 4, 5, 6] (\n            elementSize = 2\n            interpolation = \"vertex\"\n        )\n"
                               "        string[] primvars:label = [\"a\", \"b\"] (\n            interpolation = \"vertex\"\n        )\n        int[] primvars:label:indices = [1, 0, 1]\n"
                               "        float[] primvars:weights = [7, 8] (\n            interpolation = \"constant\"\n        )\n";
    Fixture f(instancerAt(kThreeInstances + colors));
    f.extract({ entryOf("/World/inst") });

    EXPECT_TRUE(f.extraction.warnings.empty());
    const PXR_NS::GfVec3f expected[] = { PXR_NS::GfVec3f(1.f, 0.f, 0.f), PXR_NS::GfVec3f(0.f, 1.f, 0.f), PXR_NS::GfVec3f(0.f, 0.f, 1.f) };
    const std::string labels[] = { "b", "a", "b" };
    for (int i = 0; i < 3; ++i) {
        const PXR_NS::UsdPrim prim = f.prim("/extracted/inst/instance_" + std::to_string(i));
        const PXR_NS::UsdGeomPrimvarsAPI primvars(prim);
        PXR_NS::VtValue color;
        EXPECT_TRUE(primvars.GetPrimvar(PXR_NS::TfToken("displayColor")).Get(&color));
        ASSERT_TRUE(color.IsHolding<PXR_NS::GfVec3f>());
        EXPECT_EQ(expected[i], color.UncheckedGet<PXR_NS::GfVec3f>());
        EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, primvars.GetPrimvar(PXR_NS::TfToken("displayColor")).GetInterpolation());
        PXR_NS::VtFloatArray pair;
        EXPECT_TRUE(primvars.GetPrimvar(PXR_NS::TfToken("pair")).Get(&pair));
        EXPECT_EQ(PXR_NS::VtFloatArray({ 2.f * i + 1.f, 2.f * i + 2.f }), pair);
        EXPECT_EQ(2, primvars.GetPrimvar(PXR_NS::TfToken("pair")).GetElementSize());
        std::string label;
        EXPECT_TRUE(primvars.GetPrimvar(PXR_NS::TfToken("label")).Get(&label));
        EXPECT_EQ(labels[i], label);
        PXR_NS::VtFloatArray weights;
        EXPECT_TRUE(primvars.GetPrimvar(PXR_NS::TfToken("weights")).Get(&weights));
        EXPECT_EQ(PXR_NS::VtFloatArray({ 7.f, 8.f }), weights);
    }

    const U64 digest = f.extraction.digest;
    f.settings.scalarPrimvars = false;
    f.extract({ entryOf("/World/inst") });
    EXPECT_NE(digest, f.extraction.digest);
    PXR_NS::VtVec3fArray array;
    EXPECT_TRUE(displayColorOf(f, "/extracted/inst/instance_1").Get(&array));
    EXPECT_EQ(PXR_NS::VtVec3fArray({ expected[1] }), array);
}

TEST(InstanceExtraction, PrimvarsFollowTheInstanceAndItsTime)
{
    Fixture f(instancerAt(std::string(kBirthAndDeath) + "        float[] primvars:heat.timeSamples = {\n            1: [1, 2, 3],\n            2: [1, 5, 3],\n            3: [5, 3, 4]\n        }\n"
                                                        "        float[] primvars:heat (\n            interpolation = \"vertex\"\n        )\n"));
    f.frames = kFourFrames;
    f.extract({ entryOf("/World/inst") });

    const float expected[4][4] = { { 1.f, 1.f, 1.f, 1.f }, { 2.f, 5.f, 5.f, 5.f }, { 3.f, 3.f, 3.f, 3.f }, { 4.f, 4.f, 4.f, 4.f } };
    for (int i = 0; i < 4; ++i) {
        const std::string path = "/extracted/inst/instance_" + std::to_string(i);
        const PXR_NS::UsdAttribute heat = f.prim(path).GetAttribute(PXR_NS::TfToken("primvars:heat"));
        for (int frame = 1; frame <= 4; ++frame) {
            float value = 0.f;
            EXPECT_TRUE(heat.Get(&value, PXR_NS::UsdTimeCode(frame)));
            EXPECT_EQ(expected[i][frame - 1], value) << path << " at " << frame;
        }
        EXPECT_EQ((i == 1) ? 2u : 0u, heat.GetNumTimeSamples()) << path;
    }
}

TEST(InstanceExtraction, PrimvarsOfTheWrongSizeAreLeftOutWithAWarning)
{
    Fixture f(instancerAt(std::string(kThreeInstances) + "        float[] primvars:heat = [1, 2] (\n            interpolation = \"vertex\"\n        )\n"));
    f.extract({ entryOf("/World/inst") });

    EXPECT_FALSE(bool(f.prim("/extracted/inst/instance_0").GetAttribute(PXR_NS::TfToken("primvars:heat"))));
    ASSERT_EQ(1u, f.extraction.warnings.size());
    EXPECT_EQ("The primvar heat of /World/inst is not carried to the extracted prims, since it does not have a value for each instance.", f.extraction.warnings.front());
}

TEST(InstanceExtraction, InheritedPrimvarsStayUnlessThePrototypeHasItsOwn)
{
    const std::string world = "    float primvars:heat = 4 (\n        interpolation = \"constant\"\n    )\n    float primvars:glow = 5 (\n        interpolation = \"constant\"\n    )\n";
    Fixture f(instancerAt(kThreeInstances, world, "            float primvars:glow = 6\n"));
    f.extract({ entryOf("/World/inst") });
    float value = 0.f;
    const PXR_NS::UsdPrim prim = f.prim("/extracted/inst/instance_0");
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("primvars:heat")).Get(&value));
    EXPECT_EQ(4.f, value);
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("primvars:glow")).Get(&value));
    EXPECT_EQ(6.f, value);

    f.settings.primPath = PXR_NS::SdfPath("/World/extracted");
    f.extract({ entryOf("/World/inst") });
    EXPECT_FALSE(bool(f.layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/extracted/inst/instance_0.primvars:heat"))));
    EXPECT_TRUE(PXR_NS::UsdGeomPrimvarsAPI(f.prim("/World/extracted/inst/instance_0")).FindPrimvarWithInheritance(PXR_NS::TfToken("heat")).Get(&value));
    EXPECT_EQ(4.f, value);
}

TEST(InstanceExtraction, ReplacedPrimvarsLoseThePrototypesIndices)
{
    Fixture f(instancerAt(std::string(kThreeInstances) + "        float[] primvars:heat = [1, 2, 3] (\n            interpolation = \"vertex\"\n        )\n", std::string(),
                          "            float[] primvars:heat = [8, 9]\n            int[] primvars:heat:indices = [1]\n"));
    f.settings.scalarPrimvars = false;
    f.extract({ entryOf("/World/inst") });

    const PXR_NS::UsdGeomPrimvar heat = PXR_NS::UsdGeomPrimvarsAPI(f.prim("/extracted/inst/instance_2")).GetPrimvar(PXR_NS::TfToken("heat"));
    PXR_NS::VtFloatArray value;
    EXPECT_TRUE(heat.ComputeFlattened(&value));
    EXPECT_EQ(PXR_NS::VtFloatArray({ 3.f }), value);
}

TEST(InstanceExtraction, PurposeOfTheInstancerIsKept)
{
    Fixture f(instancerAt(kThreeInstances, "    uniform token purpose = \"proxy\"\n"));
    f.extract({ entryOf("/World/inst") });
    EXPECT_EQ(PXR_NS::UsdGeomTokens->proxy, PXR_NS::UsdGeomImageable(f.prim("/extracted/inst/instance_0")).ComputePurpose());

    Fixture g(instancerAt(kThreeInstances, "    uniform token purpose = \"proxy\"\n", "            uniform token purpose = \"render\"\n"));
    g.extract({ entryOf("/World/inst") });
    EXPECT_EQ(PXR_NS::UsdGeomTokens->render, PXR_NS::UsdGeomImageable(g.prim("/extracted/inst/instance_0")).ComputePurpose());
}

TEST(InstanceExtraction, MaterialOfTheInstancerIsBoundOnRequest)
{
    const std::string materials = "def Material \"Red\"\n{\n}\ndef Material \"Blue\"\n{\n}\n";
    const std::string bound = "    rel material:binding = </Red>\n    rel material:binding:preview = </Blue>\n";
    Fixture f(instancerAt(kThreeInstances, bound) + materials);
    f.extract({ entryOf("/World/inst") });
    EXPECT_EQ("", materialOf(f, "/extracted/inst/instance_0"));

    const U64 digest = f.extraction.digest;
    f.settings.bindMaterials = true;
    f.extract({ entryOf("/World/inst") });
    EXPECT_NE(digest, f.extraction.digest);
    EXPECT_EQ("/Red", materialOf(f, "/extracted/inst/instance_0"));
    EXPECT_EQ("/Red", materialOf(f, "/extracted/inst/instance_0", PXR_NS::UsdShadeTokens->full));
    EXPECT_EQ("/Blue", materialOf(f, "/extracted/inst/instance_0", PXR_NS::UsdShadeTokens->preview));
    EXPECT_TRUE(f.prim("/extracted/inst/instance_0").HasAPI<PXR_NS::UsdShadeMaterialBindingAPI>());
    const std::vector<std::string>& readPaths = f.extraction.readPaths;
    EXPECT_NE(readPaths.end(), std::find(readPaths.begin(), readPaths.end(), "/Blue"));

    const std::string ownMaterial = "            rel material:binding = </Blue>\n";
    Fixture weak(instancerAt(kThreeInstances, "    rel material:binding = </Red>\n", ownMaterial) + materials);
    weak.settings.bindMaterials = true;
    weak.extract({ entryOf("/World/inst") });
    EXPECT_EQ("/Blue", materialOf(weak, "/extracted/inst/instance_0"));

    Fixture strong(instancerAt(kThreeInstances, "    rel material:binding = </Red> (\n        bindMaterialAs = \"strongerThanDescendants\"\n    )\n", ownMaterial) + materials);
    strong.settings.bindMaterials = true;
    strong.extract({ entryOf("/World/inst") });
    EXPECT_EQ("/Red", materialOf(strong, "/extracted/inst/instance_0"));
}

TEST(InstanceExtraction, ExtractedPrimsAreMadeInstanceableOnRequest)
{
    Fixture f(instancerAt(kThreeInstances));
    f.extract({ entryOf("/World/inst") });
    EXPECT_FALSE(f.prim("/extracted/inst/instance_0").IsInstanceable());

    const U64 digest = f.extraction.digest;
    f.settings.makeInstanceable = true;
    f.extract({ entryOf("/World/inst") });
    EXPECT_NE(digest, f.extraction.digest);
    EXPECT_TRUE(f.prim("/extracted/inst/instance_0").IsInstanceable());
}

TEST(InstanceExtraction, EntirelyExtractedInstancersAreDeactivatedOnRequest)
{
    Fixture f(instancerAt(kThreeInstances));
    f.extract({ entryOf("/World/inst") });
    EXPECT_TRUE(f.prim("/World/inst").IsActive());

    f.settings.deactivateExtracted = true;
    f.extract({ entryOf("/World/inst") });
    EXPECT_FALSE(f.prim("/World/inst").IsActive());
    EXPECT_TRUE(f.extraction.warnings.empty());
    // Its prototype is inside the inactive instancer.
    EXPECT_EQ("Sphere", f.prim("/extracted/inst/instance_2").GetTypeName().GetString());
    expectFollows(f, "/extracted/inst/instance_2", 2);

    f.extract({ entryOf("/World/inst", { InstanceSelector::IndexRange { 0, 2 } }) });
    EXPECT_FALSE(f.prim("/World/inst").IsActive());
    f.extract({ entryOf("/World/inst", { InstanceSelector::IndexRange { 0, 1 } }) });
    EXPECT_TRUE(f.prim("/World/inst").IsActive());

    Fixture masked(instancerAt(std::string(kThreeInstances) + "        int64[] invisibleIds = [1]\n"));
    masked.settings.deactivateExtracted = true;
    masked.extract({ entryOf("/World/inst") });
    EXPECT_TRUE(masked.prim("/World/inst").IsActive());
}

TEST(InstanceExtraction, InstancersStillInUseStayActive)
{
    const std::string other = "    def PointInstancer \"other\"\n    {\n        rel prototypes = </World/inst/Box>\n        int[] protoIndices = [0]\n        point3f[] positions = [(0, 0, 0)]\n    }\n";
    Fixture shared(instancerAt(kThreeInstances, other));
    shared.settings.deactivateExtracted = true;
    shared.extract({ entryOf("/World/inst") });
    EXPECT_TRUE(shared.prim("/World/inst").IsActive());
    ASSERT_EQ(1u, shared.extraction.warnings.size());
    EXPECT_EQ("/World/inst has no instances left but stays active, since /World/inst/Box inside it is still used.", shared.extraction.warnings.front());

    Fixture bound(instancerAt(std::string(kThreeInstances) + "        def Material \"Red\"\n        {\n        }\n", std::string(), "            rel material:binding = </World/inst/Red>\n"));
    bound.settings.deactivateExtracted = true;
    bound.extract({ entryOf("/World/inst") });
    EXPECT_TRUE(bound.prim("/World/inst").IsActive());
    EXPECT_EQ("/World/inst/Red", materialOf(bound, "/extracted/inst/instance_0"));
}
