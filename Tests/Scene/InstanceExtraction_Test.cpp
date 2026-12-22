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

    bool readNative(const std::vector<std::string>& paths)
    {
        std::vector<PXR_NS::SdfPath> prims;
        for (const std::string& path : paths) {
            prims.push_back(PXR_NS::SdfPath(path));
        }

        return InstanceExtraction::readNativeInstances(input, prims, settings, frames, [](double frame) { return frame; }, nullptr, &extraction, &error);
    }

    std::string nativeErrorOf(const std::vector<std::string>& paths)
    {
        EXPECT_FALSE(readNative(paths));

        return error;
    }

    void extract(const std::vector<InstanceSelector::Entry>& entries)
    {
        EXPECT_TRUE(read(entries)) << error;
        compose();
    }

    void extractNative(const std::vector<std::string>& paths)
    {
        EXPECT_TRUE(readNative(paths)) << error;
        compose();
    }

    // Composes the extracting layer over the input.
    void compose()
    {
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
    EXPECT_TRUE(contains(error, "/a<0> and /b<0> would both be extracted to /extracted/instance_0")) << error;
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

TEST(InstanceExtraction, AnInstancerThatIsOrIsInsideItsOwnPrototypeIsAnError)
{
    for (const char* target : { "/World/inst", "/World" }) {
        Fixture f("def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n        rel prototypes = <" + std::string(target)
                  + ">\n        int[] protoIndices = [0, 0]\n        point3f[] positions = [(0, 0, 0), (5, 0, 0)]\n    }\n}\n");
        const std::string reason = " as a prototype, which is or holds the instancer itself, so each of its instances would hold it again without end.";
        EXPECT_EQ("The point instancer /World/inst has " + std::string(target) + reason, f.errorOf({ entryOf("/World/inst") }));
        EXPECT_TRUE(f.extraction.prims.empty()) << target;
        f.settings.prototypePrim = PXR_NS::SdfPath("/World");
        f.settings.primPath = PXR_NS::SdfPath("/elsewhere");
        EXPECT_TRUE(contains(f.errorOf({ entryOf("/World/inst") }), "which is or holds the instancer itself")) << target;
    }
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
    EXPECT_TRUE(contains(warnings, "Already hidden or inactive, so not extracted: /inst<0-1>.")) << warnings;
    EXPECT_TRUE(contains(warnings, "prototype being inactive: /inst<3>.")) << warnings;
    EXPECT_TRUE(contains(warnings, "prototype's path: /inst<4>.")) << warnings;
    EXPECT_TRUE(contains(warnings, "out of range: /inst<5>.")) << warnings;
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
    EXPECT_EQ("Already hidden or inactive, so not extracted: /World/inst<1>.", f.extraction.warnings.front());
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
    EXPECT_EQ("Drawn with another prototype at some frames, but extracted with the one they have first: /World/inst<0>.", f.extraction.warnings.front());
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
                               "        float[] primvars:displayOpacity = [0, 0.25, 0.5] (\n            interpolation = \"vertex\"\n        )\n"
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
        PXR_NS::VtVec3fArray color;
        EXPECT_TRUE(PXR_NS::UsdGeomGprim(prim).GetDisplayColorAttr().Get(&color));
        EXPECT_EQ(PXR_NS::VtVec3fArray({ expected[i] }), color);
        PXR_NS::VtFloatArray opacity;
        EXPECT_TRUE(PXR_NS::UsdGeomGprim(prim).GetDisplayOpacityAttr().Get(&opacity));
        EXPECT_EQ(PXR_NS::VtFloatArray({ 0.25f * i }), opacity);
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
    PXR_NS::VtStringArray array;
    EXPECT_TRUE(f.prim("/extracted/inst/instance_1").GetAttribute(PXR_NS::TfToken("primvars:label")).Get(&array));
    EXPECT_EQ(PXR_NS::VtStringArray({ "a" }), array);
    PXR_NS::VtVec3fArray color;
    EXPECT_TRUE(displayColorOf(f, "/extracted/inst/instance_1").Get(&color));
    EXPECT_EQ(PXR_NS::VtVec3fArray({ expected[1] }), color);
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

namespace {
const char* const kHero = "def Sphere \"Hero\"\n{\n    double radius = 3\n    double3 xformOp:translate = (50, 0, 0)\n"
                          "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n";

// Two native instances of one asset under a moved parent with whatever world gives, the second
// with whatever properties give it.
std::string
nativeOf(const std::string& world = std::string(),
         const std::string& properties = std::string())
{
    return "def Xform \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n        double3 xformOp:translate = (0, 1, 0)\n"
           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n"
           "def Xform \"World\"\n{\n    double3 xformOp:translate = (10, 0, 0)\n    float3 xformOp:scale = (1, 2, 1)\n"
           "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
        + world
        + "    def Xform \"a\" (\n        instanceable = true\n        references = </Asset>\n    )\n    {\n    }\n"
          "    def Xform \"b\" (\n        instanceable = true\n        references = </Asset>\n    )\n    {\n"
          "        double3 xformOp:translate = (0, 0, 7)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        + properties + "    }\n    def Sphere \"plain\"\n    {\n    }\n}\n";
}

PXR_NS::GfRange3d
inputBound(const Fixture& f,
           const std::string& path)
{
    PXR_NS::UsdGeomBBoxCache cache(PXR_NS::UsdTimeCode(1.), { PXR_NS::UsdGeomTokens->default_ });

    return cache.ComputeWorldBound(f.input->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeAlignedRange();
}

std::string
warningsOf(const Fixture& f)
{
    std::string all;
    for (const std::string& warning : f.extraction.warnings) {
        all += warning + "\n";
    }

    return all;
}
} // anonymous namespace

TEST(InstanceExtraction, AnExistingPrimitiveReplacesTheInstance)
{
    Fixture f(sceneOf(std::string(), kHero));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.extract({ entryOf("/World/inst", kOneToThree) });

    EXPECT_EQ("", warningsOf(f));
    EXPECT_EQ(1u, f.extraction.prototypes.size());
    for (int i = 1; i <= 3; ++i) {
        const PXR_NS::UsdPrim copy = f.prim("/extracted/inst/instance_" + std::to_string(i));
        EXPECT_EQ("Sphere", copy.GetTypeName().GetString());
        double radius = 0.;
        EXPECT_TRUE(copy.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
        EXPECT_EQ(3., radius);
        EXPECT_TRUE(PXR_NS::GfIsClose(instanceWorld(f, i, 1.), worldOf(copy, 1.), 1e-9)) << i;
    }
    EXPECT_EQ(Mask({ true, false, false, false, true }), f.mask());
    EXPECT_TRUE(isDrawn(f, "/Hero", 1.));

    const U64 digest = f.extraction.digest;
    f.settings.hidesPrototypePrim = true;
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_NE(digest, f.extraction.digest);
    EXPECT_FALSE(isDrawn(f, "/Hero", 1.));
    EXPECT_TRUE(isDrawn(f, "/extracted/inst/instance_1", 1.));
    EXPECT_TRUE(isDrawn(f, "/extracted/inst/instance_2", 1.));
}

TEST(InstanceExtraction, CopiesOfAHiddenExistingPrimitiveKeepItsOwnVisibility)
{
    const std::string blinking = "def Sphere \"Hero\"\n{\n    token visibility.timeSamples = {\n        1: \"inherited\",\n        3: \"invisible\"\n    }\n}\n";
    Fixture f(sceneOf(std::string(), blinking));
    f.frames = kFourFrames;
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.settings.hidesPrototypePrim = true;
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_EQ(kFourFrames, f.extraction.frames);
    EXPECT_EQ(Mask({ true, true, false, false }), drawnAt(f, "/extracted/inst/instance_1"));
    EXPECT_EQ(Mask({ false, false, false, false }), drawnAt(f, "/Hero"));

    Fixture g(sceneOf(std::string(), "def Sphere \"Hero\"\n{\n    token visibility = \"invisible\"\n}\n"));
    g.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    g.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_FALSE(isDrawn(g, "/extracted/inst/instance_1", 1.));
    EXPECT_EQ("The Prototype Prim /Hero is invisible, and so are its copies.\n", warningsOf(g));
}

TEST(InstanceExtraction, CopiesOfAnExistingPrimitiveKeepWhatItsAncestorsHide)
{
    const std::string hero = "    def Sphere \"Hero\"\n    {\n    }\n}\n";
    Fixture f(sceneOf(std::string(), "def Xform \"Hidden\"\n{\n    token visibility = \"invisible\"\n" + hero));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hidden/Hero");
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_FALSE(isDrawn(f, "/extracted/inst/instance_1", 1.));
    EXPECT_EQ("The Prototype Prim /Hidden/Hero is invisible, and so are its copies.\n", warningsOf(f));

    Fixture g(sceneOf(std::string(), "def Xform \"Hidden\"\n{\n    token visibility.timeSamples = {\n        1: \"inherited\",\n        3: \"invisible\"\n    }\n" + hero));
    g.frames = kFourFrames;
    g.settings.prototypePrim = PXR_NS::SdfPath("/Hidden/Hero");
    g.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_EQ(kFourFrames, g.extraction.frames);
    EXPECT_EQ(Mask({ true, true, false, false }), drawnAt(g, "/extracted/inst/instance_1"));
    g.settings.hidesPrototypePrim = true;
    g.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_EQ(Mask({ true, true, false, false }), drawnAt(g, "/extracted/inst/instance_1"));
    EXPECT_EQ(Mask({ false, false, false, false }), drawnAt(g, "/Hidden/Hero"));

    Fixture native(nativeOf() + "def Xform \"Hidden\"\n{\n    token visibility = \"invisible\"\n" + hero);
    native.settings.prototypePrim = PXR_NS::SdfPath("/Hidden/Hero");
    native.extractNative({ "/World/a" });
    EXPECT_FALSE(isDrawn(native, "/extracted/a", 1.));
}

TEST(InstanceExtraction, PrototypesUnderAHiddenAncestorStillGiveDrawnCopies)
{
    std::string scene = sceneOf();
    const std::string protos = "    def Scope \"Protos\"\n    {\n";
    scene.replace(scene.find(protos), protos.size(), protos + "        token visibility = \"invisible\"\n");
    Fixture f(scene);
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_TRUE(isDrawn(f, "/extracted/inst/instance_1", 1.));
    EXPECT_TRUE(isDrawn(f, "/extracted/inst/instance_2", 1.));
    EXPECT_FALSE(isDrawn(f, "/World/Protos/Ball", 1.));
}

TEST(InstanceExtraction, ExistingPrimitivesThatCannotBeUsedAreAnError)
{
    Fixture f(sceneOf(std::string(), std::string(kHero) + "def Sphere \"Off\" (\n    active = false\n)\n{\n}\n"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Missing");
    EXPECT_EQ("The scene has no loaded prim at the Prototype Prim /Missing.", f.errorOf({ entryOf("/World/inst") }));
    EXPECT_NE(f.extraction.readPaths.end(), std::find(f.extraction.readPaths.begin(), f.extraction.readPaths.end(), "/Missing"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Off");
    EXPECT_EQ("The Prototype Prim /Off is inactive.", f.errorOf({ entryOf("/World/inst") }));

    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    for (const char* path : { "/Hero", "/Hero/copies" }) {
        f.settings.primPath = PXR_NS::SdfPath(path);
        EXPECT_TRUE(contains(f.errorOf({ entryOf("/World/inst") }), "at or inside the Prototype Prim /Hero, which would then hold itself")) << path;
    }

    Fixture g(sceneOf(std::string(), "def Xform \"extracted\"\n{\n    def Sphere \"inst\"\n    {\n    }\n}\n"));
    g.settings.prototypePrim = PXR_NS::SdfPath("/extracted/inst");
    EXPECT_TRUE(contains(g.errorOf({ entryOf("/World/inst") }), "which would then hold itself"));
}

TEST(InstanceExtraction, AnUnloadedExistingPrimitiveIsAnError)
{
    const PXR_NS::SdfLayerRefPtr model = layerOf("def Xform \"Model\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n");
    Fixture f(sceneOf(std::string(), "def \"Hero\" (\n    payload = @" + model->GetIdentifier() + "@</Model>\n)\n{\n}\n"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_TRUE(bool(f.prim("/extracted/inst/instance_1/Geo")));

    f.input->Unload();
    EXPECT_EQ("The payload of the Prototype Prim /Hero is not loaded.", f.errorOf({ entryOf("/World/inst") }));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero/Geo");
    EXPECT_EQ("The scene has no loaded prim at the Prototype Prim /Hero/Geo.", f.errorOf({ entryOf("/World/inst") }));
}

TEST(InstanceExtraction, AnExistingPrimitiveInsideAnInstanceCanBeCopiedButNotHidden)
{
    Fixture f(sceneOf(std::string(), "class Xform \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n        double radius = 3\n    }\n}\n"
                                     "def \"Set\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Set/Geo");
    f.extract({ entryOf("/World/inst", kOneToThree) });
    double radius = 0.;
    EXPECT_TRUE(f.prim("/extracted/inst/instance_2").GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(3., radius);

    f.settings.hidesPrototypePrim = true;
    EXPECT_TRUE(contains(f.errorOf({ entryOf("/World/inst") }), "is inside an instance, where nothing can be hidden"));
}

TEST(InstanceExtraction, AnExistingPrimitiveWithoutATypeIsNotHidden)
{
    Fixture f(sceneOf(std::string(), "def \"Hero\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.settings.hidesPrototypePrim = true;
    f.extract({ entryOf("/World/inst", kOneToThree) });
    EXPECT_TRUE(contains(warningsOf(f), "/Hero is not hidden, since visibility has no effect"));
    EXPECT_FALSE(bool(f.layer->GetPrimAtPath(PXR_NS::SdfPath("/Hero"))));
    EXPECT_EQ("Xform", f.prim("/extracted/inst/instance_1").GetTypeName().GetString());
}

TEST(InstanceExtraction, AnExistingPrimitiveFollowsInstancesThroughTheirPrototypes)
{
    Fixture f(sceneOf(std::string(), kHero));
    f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).GetAttribute(PXR_NS::TfToken("protoIndices")).Set(PXR_NS::VtIntArray({ 1, 0, 0, 1, 0 }), PXR_NS::UsdTimeCode(3.));
    f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).GetAttribute(PXR_NS::TfToken("protoIndices")).Set(PXR_NS::VtIntArray({ 0, 1, 0, 1, 0 }), PXR_NS::UsdTimeCode(1.));
    f.frames = kFourFrames;
    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.extract({ entryOf("/World/inst") });

    EXPECT_EQ("", warningsOf(f));
    for (std::size_t i = 0; i < 5; ++i) {
        expectFollows(f, "/extracted/inst/instance_" + std::to_string(i), i, { 1., 2., 3., 4. });
    }
}

TEST(InstanceExtraction, AnInstancerReplacingItsOwnInstancesStaysActiveInTheCopies)
{
    Fixture f(instancerOf("inst"));
    f.settings.prototypePrim = PXR_NS::SdfPath("/inst");
    f.settings.deactivateExtracted = true;
    f.extract({ entryOf("/inst") });

    EXPECT_FALSE(f.prim("/inst").IsActive());
    EXPECT_TRUE(f.prim("/extracted/inst/instance_1").IsActive());
}

TEST(InstanceExtraction, NativeInstancesBecomeEditableCopiesInPlace)
{
    for (const InstanceAuthoring::RemovalModeEnum removal : { InstanceAuthoring::eRemovalHide, InstanceAuthoring::eRemovalDeactivate }) {
        Fixture f(nativeOf());
        f.settings.removal = removal;
        f.extractNative({ "/World/a", "/World/b", "/World/plain" });

        EXPECT_EQ("Not extracted, not being native instances: /World/plain.\n", warningsOf(f));
        EXPECT_EQ(2u, f.extraction.prims.size());
        for (const std::string& name : { std::string("a"), std::string("b") }) {
            const std::string path = "/extracted/" + name;
            const PXR_NS::UsdPrim geo = f.prim(path + "/Geo");
            ASSERT_TRUE(bool(geo)) << path;
            EXPECT_FALSE(geo.IsInstanceProxy());
            EXPECT_TRUE(f.prim(path).IsActive());
            EXPECT_TRUE(isDrawn(f, path + "/Geo", 1.));
            expectNear(inputBound(f, "/World/" + name), f.worldBound(path));
            EXPECT_TRUE(geo.GetAttribute(PXR_NS::TfToken("radius")).Set(3.));
            if (removal == InstanceAuthoring::eRemovalHide) {
                EXPECT_FALSE(isDrawn(f, "/World/" + name, 1.));
                EXPECT_TRUE(f.prim("/World/" + name).IsActive());
            } else {
                EXPECT_FALSE(f.prim("/World/" + name).IsActive());
            }
        }
        EXPECT_TRUE(isDrawn(f, "/World/plain", 1.));
        EXPECT_TRUE(f.extraction.frames.empty());
    }
}

TEST(InstanceExtraction, NativeInstancesFollowTheirAnimatedAncestors)
{
    const std::string animated = "    double3 xformOp:translate.timeSamples = {\n        1: (0, 0, 0),\n        4: (9, 0, 3)\n    }\n"
                                 "    token visibility.timeSamples = {\n        1: \"inherited\",\n        4: \"invisible\"\n    }\n";
    std::string scene = nativeOf(animated);
    const std::string still = "    double3 xformOp:translate = (10, 0, 0)\n";
    scene.replace(scene.find(still), still.size(), std::string());
    Fixture f(scene + "def Xform \"Set\"\n{\n    double xformOp:rotateY.timeSamples = {\n        1: 0,\n        4: 90\n    }\n"
                      "    uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n}\n");
    f.frames = kFourFrames;
    for (const char* parent : { "/extracted", "/Set" }) {
        f.settings.primPath = PXR_NS::SdfPath(parent);
        f.extractNative({ "/World/b" });
        const std::string path = std::string(parent) + "/b";
        EXPECT_EQ(kFourFrames, f.extraction.frames);
        for (double frame : kFourFrames) {
            EXPECT_TRUE(PXR_NS::GfIsClose(worldOf(f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/b")), frame), worldOf(f.prim(path), frame), 1e-9)) << path << " at " << frame;
        }
        EXPECT_EQ(Mask({ true, true, true, false }), drawnAt(f, path));
        EXPECT_EQ(Mask({ false, false, false, false }), drawnAt(f, "/World/b"));
    }

    f.settings.primPath = PXR_NS::SdfPath("/extracted");
    f.frames = std::vector<double>(1, 3.);
    f.extractNative({ "/World/b" });
    EXPECT_TRUE(f.extraction.frames.empty());
    EXPECT_TRUE(PXR_NS::GfIsClose(worldOf(f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/b")), 3.), worldOf(f.prim("/extracted/b"), 1.), 1e-9));
    EXPECT_EQ(Mask({ true, true, true, true }), drawnAt(f, "/extracted/b"));
}

TEST(InstanceExtraction, NativeInstancesKeepWhatTheyInheritedFromTheirParents)
{
    const std::string world = "    uniform token purpose = \"proxy\"\n    float primvars:heat = 4 (\n        interpolation = \"constant\"\n    )\n"
                              "    float primvars:glow = 5 (\n        interpolation = \"constant\"\n    )\n"
                              "    rel material:binding = </Red>\n    rel material:binding:preview = </Blue>\n";
    const std::string properties = "        float primvars:glow = 6 (\n            interpolation = \"constant\"\n        )\n        rel material:binding = </Blue>\n";
    const std::string materials = "def Material \"Red\"\n{\n}\ndef Material \"Blue\"\n{\n}\n";
    Fixture f(nativeOf(world, properties) + materials + kHero);
    f.extractNative({ "/World/a", "/World/b" });

    const auto valueOf = [&f](const std::string& path, const char* name) {
        float value = 0.f;
        f.prim(path).GetAttribute(PXR_NS::TfToken(name)).Get(&value);

        return value;
    };
    EXPECT_EQ(PXR_NS::UsdGeomTokens->proxy, PXR_NS::UsdGeomImageable(f.prim("/extracted/a/Geo")).ComputePurpose());
    EXPECT_EQ(4.f, valueOf("/extracted/a", "primvars:heat"));
    EXPECT_EQ(5.f, valueOf("/extracted/a", "primvars:glow"));
    EXPECT_EQ(4.f, valueOf("/extracted/b", "primvars:heat"));
    EXPECT_EQ(6.f, valueOf("/extracted/b", "primvars:glow"));
    EXPECT_EQ("", materialOf(f, "/extracted/a/Geo"));
    EXPECT_EQ("/Blue", materialOf(f, "/extracted/b/Geo"));

    f.settings.bindMaterials = true;
    f.extractNative({ "/World/a", "/World/b" });
    EXPECT_EQ("/Red", materialOf(f, "/extracted/a/Geo"));
    EXPECT_EQ("/Blue", materialOf(f, "/extracted/a/Geo", PXR_NS::UsdShadeTokens->preview));
    EXPECT_EQ("/Blue", materialOf(f, "/extracted/b/Geo"));

    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.extractNative({ "/World/a", "/World/b" });
    EXPECT_EQ(4.f, valueOf("/extracted/b", "primvars:heat"));
    EXPECT_EQ(5.f, valueOf("/extracted/a", "primvars:glow"));
    EXPECT_EQ(6.f, valueOf("/extracted/b", "primvars:glow"));
    EXPECT_EQ("/Red", materialOf(f, "/extracted/a"));
    EXPECT_EQ("/Blue", materialOf(f, "/extracted/b"));

    f.settings.prototypePrim = PXR_NS::SdfPath();
    f.settings.primPath = PXR_NS::SdfPath("/World/extracted");
    f.extractNative({ "/World/a" });
    EXPECT_FALSE(bool(f.layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/extracted/a.primvars:heat"))));
}

TEST(InstanceExtraction, MaterialsInsideANativeInstanceStayWithIt)
{
    const std::string asset = "def Xform \"Asset\"\n{\n    rel material:binding = </Asset/Red>\n    def Material \"Red\"\n    {\n    }\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
                              "def \"a\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n";
    Fixture f(asset + kHero);
    f.settings.bindMaterials = true;
    f.extractNative({ "/a" });
    EXPECT_EQ("/extracted/a/Red", materialOf(f, "/extracted/a/Geo"));

    f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
    f.extractNative({ "/a" });
    EXPECT_EQ("", materialOf(f, "/extracted/a"));
    EXPECT_EQ("Material not bound, being inside the instance that is replaced: /a.\n", warningsOf(f));
}

TEST(InstanceExtraction, AnExistingPrimitiveReplacesNativeInstances)
{
    for (const InstanceAuthoring::RemovalModeEnum removal : { InstanceAuthoring::eRemovalHide, InstanceAuthoring::eRemovalDeactivate }) {
        Fixture f(nativeOf() + kHero);
        f.settings.removal = removal;
        f.settings.prototypePrim = PXR_NS::SdfPath("/Hero");
        f.settings.hidesPrototypePrim = true;
        f.extractNative({ "/World/b" });
        EXPECT_EQ("Sphere", f.prim("/extracted/b").GetTypeName().GetString());
        EXPECT_TRUE(PXR_NS::GfIsClose(worldOf(f.input->GetPrimAtPath(PXR_NS::SdfPath("/World/b")), 1.), worldOf(f.prim("/extracted/b"), 1.), 1e-9));
        EXPECT_TRUE(isDrawn(f, "/extracted/b", 1.));
        EXPECT_FALSE(isDrawn(f, "/Hero", 1.));

        // A source that is what replaces them all.
        f.settings.prototypePrim = PXR_NS::SdfPath("/World/a");
        f.extractNative({ "/World/a", "/World/b" });
        for (const char* path : { "/extracted/a", "/extracted/b" }) {
            EXPECT_TRUE(f.prim(path).IsActive());
            EXPECT_TRUE(isDrawn(f, std::string(path) + "/Geo", 1.));
            EXPECT_FALSE(f.prim(std::string(path) + "/Geo").IsInstanceProxy());
        }
    }
}

TEST(InstanceExtraction, NativeInstancesInsideOthersAreExtractedFromTheCopy)
{
    const std::string scene = "def Xform \"Leaf\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
                              "def Xform \"Tree\"\n{\n    def \"leaf\" (\n        instanceable = true\n        references = </Leaf>\n    )\n    {\n    }\n}\n"
                              "def \"tree\" (\n    instanceable = true\n    references = </Tree>\n)\n{\n}\n";
    Fixture f(scene);
    EXPECT_EQ("/tree/leaf is inside the instance /tree, where nothing can be hidden or deactivated. Extract /tree first, then the instance inside its copy.",
              f.nativeErrorOf({ "/tree/leaf" }));
    f.extractNative({ "/tree", "/tree/leaf" });
    EXPECT_EQ(1u, f.extraction.prims.size());
    EXPECT_EQ("Inside an instance that is extracted, and left as they are in its copy: /tree/leaf.\n", warningsOf(f));
    EXPECT_TRUE(f.prim("/extracted/tree/leaf").IsInstance());
    EXPECT_FALSE(f.prim("/extracted/tree/leaf").IsInstanceProxy());
}

TEST(InstanceExtraction, OrdinaryPrimsInsideNativeInstancesNameTheInstanceToExtract)
{
    const std::string scene = "def Xform \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
                              "def \"a\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n"
                              "def Xform \"plain\"\n{\n}\n";
    Fixture f(scene);
    const std::string error = "/a/Geo is inside the instance /a, where nothing can be hidden or deactivated. Extract /a, then edit the prim in its copy.";
    EXPECT_EQ(error, f.nativeErrorOf({ "/a/Geo" }));
    EXPECT_EQ(error, f.nativeErrorOf({ "/plain", "/a/Geo" }));
    f.extractNative({ "/a", "/a/Geo" });
    EXPECT_EQ(1u, f.extraction.prims.size());
    EXPECT_EQ("Inside an instance that is extracted, and left as they are in its copy: /a/Geo.\n", warningsOf(f));
}

TEST(InstanceExtraction, NativeInstancesThatAreNotDrawnAreSkippedWithAWarning)
{
    const PXR_NS::SdfLayerRefPtr model = layerOf("def Xform \"Model\"\n{\n}\n");
    const std::string instance = " (\n    instanceable = true\n    references = </Asset>\n)\n{\n";
    Fixture f(nativeOf() + "def Xform \"Hidden\"" + instance + "    token visibility = \"invisible\"\n}\ndef \"Bare\"" + instance + "}\n"
              + "def \"Off\" (\n    active = false\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n"
              + "def \"Lazy\" (\n    instanceable = true\n    payload = @" + model->GetIdentifier() + "@</Model>\n)\n{\n}\n"
              + "def PointInstancer \"inst\"\n{\n    rel prototypes = [</World/a>]\n    int[] protoIndices = [0]\n    point3f[] positions = [(0, 0, 0)]\n}\n");
    f.input->Unload();
    f.extractNative({ "/Bare", "/Hidden", "/Lazy", "/Missing", "/Off", "/World/a" });

    EXPECT_EQ("Not extracted, no loaded prim being there: /Missing.\n"
              "Not extracted, their payload not being loaded: /Lazy.\n"
              "Not extracted, belonging to a point instancer that draws them: /World/a.\n"
              "Already hidden or inactive, so not extracted: /Off, /Hidden.\n",
              warningsOf(f));
    ASSERT_EQ(1u, f.extraction.prims.size());
    EXPECT_EQ("/extracted/Bare", f.extraction.prims.front().path.GetString());
}

TEST(InstanceExtraction, NativeInstancesWithoutATypeCannotBeHidden)
{
    Fixture f("def \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\ndef \"a\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n");
    f.extractNative({ "/a" });
    EXPECT_TRUE(f.extraction.prims.empty());
    EXPECT_TRUE(contains(warningsOf(f), "Set Source Mode to Deactivate for them: /a."));

    f.settings.removal = InstanceAuthoring::eRemovalDeactivate;
    f.extractNative({ "/a" });
    EXPECT_EQ("Xform", f.prim("/extracted/a").GetTypeName().GetString());
    EXPECT_FALSE(f.prim("/a").IsActive());
}

TEST(InstanceExtraction, NativeInstancesCompetingForAPathAreAnErrorUnlessNumbered)
{
    const std::string scene = nativeOf() + "def Xform \"a\" (\n    instanceable = true\n    references = </Asset>\n)\n{\n}\n";
    Fixture f(scene);
    EXPECT_TRUE(contains(f.nativeErrorOf({ "/World/a", "/a" }), "/World/a and /a would both be extracted to /extracted/a. Set Prim Name"));
    f.settings.primName = "rock";
    f.extractNative({ "/World/a", "/World/plain", "/a" });
    EXPECT_TRUE(bool(f.prim("/extracted/rock_0")));
    EXPECT_TRUE(bool(f.prim("/extracted/rock_1")));
    EXPECT_FALSE(bool(f.prim("/extracted/a")));

    f.settings.primName.clear();
    f.settings.primPath = PXR_NS::SdfPath("/World");
    EXPECT_TRUE(contains(f.nativeErrorOf({ "/a" }), "The input already has a prim at /World/a, where /a would be extracted."));
    f.settings.primPath = PXR_NS::SdfPath("/World/a/copies");
    EXPECT_TRUE(contains(f.nativeErrorOf({ "/a" }), "nothing inside the instance /World/a can be edited"));
}

TEST(InstanceExtraction, NativeCopiesAreInstancesOnlyOnRequest)
{
    Fixture f(nativeOf());
    f.settings.makeInstanceable = true;
    f.extractNative({ "/World/a", "/World/b" });
    EXPECT_TRUE(f.prim("/extracted/a").IsInstance());
    EXPECT_TRUE(isDrawn(f, "/extracted/a/Geo", 1.));

    f.settings.prototypePrim = PXR_NS::SdfPath("/Asset");
    f.extractNative({ "/World/a", "/World/b" });
    EXPECT_TRUE(f.prim("/extracted/a").IsInstance());
    EXPECT_EQ(f.prim("/extracted/a").GetPrototype().GetPath(), f.prim("/extracted/b").GetPrototype().GetPath());
}

TEST(InstanceExtraction, LongListsOfSkippedPrimsAreCutShort)
{
    std::string scene;
    std::vector<std::string> paths;
    for (int i = 10; i < 20; ++i) {
        scene += "def Sphere \"s" + std::to_string(i) + "\"\n{\n}\n";
        paths.push_back("/s" + std::to_string(i));
    }
    Fixture f(scene);
    EXPECT_TRUE(f.readNative(paths)) << f.error;
    EXPECT_EQ("Not extracted, not being native instances: /s10, /s11, /s12, /s13, /s14, /s15, /s16, /s17 and 2 more.\n", warningsOf(f));
}
