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
        return InstanceExtraction::readPointInstances(input, entries, settings, 1., [](double frame) { return frame; }, nullptr, &extraction, &error);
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
        edit.lastFrame = 1.;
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

    EXPECT_FALSE(InstanceExtraction::readPointInstances(f.input, { entryOf("/inst") }, f.settings, 1., [](double frame) { return frame; }, aborted, &f.extraction, &f.error));
    EXPECT_TRUE(f.error.empty()) << f.error;
    EXPECT_TRUE(f.read({ entryOf("/inst") })) << f.error;
    SceneLayerEdit edit;
    edit.layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    EXPECT_FALSE(InstanceExtraction::authorExtraction(edit, f.extraction, aborted, &f.error));
    EXPECT_TRUE(f.error.empty()) << f.error;
}
