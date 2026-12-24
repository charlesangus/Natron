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

#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignPrototypes.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
template <typename KnobType>
std::shared_ptr<KnobType>
knobOf(const NodePtr& node,
       const char* name)
{
    std::shared_ptr<KnobType> knob = std::dynamic_pointer_cast<KnobType>(node->getKnobByName(name));
    EXPECT_TRUE(knob != nullptr) << name;

    return knob;
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    if (KnobStringBasePtr knob = knobOf<KnobStringBase>(node, name)) {
        knob->setValue(value);
    }
}

void
setInt(const NodePtr& node,
       const char* name,
       int value)
{
    if (std::shared_ptr<KnobInt> knob = knobOf<KnobInt>(node, name)) {
        knob->setValue(value);
    }
}

void
setDouble(const NodePtr& node,
          const char* name,
          double value)
{
    if (std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, name)) {
        knob->setValue(value);
    }
}

void
setChoice(const NodePtr& node,
          const char* name,
          const char* id)
{
    if (std::shared_ptr<KnobChoice> knob = knobOf<KnobChoice>(node, name)) {
        knob->setValueFromID(id, 0);
    }
}

bool
isEnabled(const NodePtr& node,
          const char* name)
{
    const KnobIPtr knob = node->getKnobByName(name);
    EXPECT_TRUE(knob != nullptr) << name;

    return knob && knob->isEnabled(0);
}

// One instancer of five instances of a ball, a second of four alternating between a ball and a box,
// and a cone that is not a prototype.
const char* const kScene = "def Xform \"World\"\n{\n"
                           "    def PointInstancer \"inst\"\n    {\n"
                           "        rel prototypes = </World/inst/Prototypes/Ball>\n"
                           "        int[] protoIndices = [0, 0, 0, 0, 0]\n"
                           "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0)]\n"
                           "        def Scope \"Prototypes\"\n        {\n"
                           "            def Sphere \"Ball\"\n            {\n            }\n"
                           "        }\n"
                           "    }\n"
                           "    def PointInstancer \"pair\"\n    {\n"
                           "        rel prototypes = [</World/Ball>, </World/Box>]\n"
                           "        int[] protoIndices = [0, 1, 0, 1]\n"
                           "        point3f[] positions = [(0, 5, 0), (1, 5, 0), (2, 5, 0), (3, 5, 0)]\n"
                           "    }\n"
                           "    def Sphere \"Ball\"\n    {\n    }\n"
                           "    def Cube \"Box\"\n    {\n    }\n"
                           "    def Cone \"Cone\"\n    {\n        double height = 2\n    }\n"
                           "}\n";

// Two instanceable prims referencing different prototypes.
const char* const kNativeScene = "def Xform \"World\"\n{\n"
                                 "    def Xform \"Protos\"\n    {\n"
                                 "        def Sphere \"A\"\n        {\n        }\n"
                                 "        def Cube \"B\"\n        {\n        }\n"
                                 "        def Cone \"C\"\n        {\n        }\n"
                                 "    }\n"
                                 "    def \"i0\" (\n        instanceable = true\n        references = </World/Protos/A>\n    )\n    {\n    }\n"
                                 "    def \"i1\" (\n        instanceable = true\n        references = </World/Protos/B>\n    )\n    {\n    }\n"
                                 "    def Sphere \"plain\"\n    {\n    }\n"
                                 "}\n";

std::pair<int, std::string>
messageOf(const NodePtr& node)
{
    if (!node->hasPersistentMessage()) {
        return std::make_pair(-1, std::string());
    }
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return std::make_pair(type, message.toStdString());
}

bool
contains(const std::string& text,
         const char* part)
{
    return text.find(part) != std::string::npos;
}

std::vector<int>
protoIndicesOf(const PXR_NS::UsdStageRefPtr& stage,
               const char* path,
               double time = 1.)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(instancer)) << path;
    PXR_NS::VtIntArray indices;
    if (instancer) {
        instancer.GetProtoIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(time));
    }

    return std::vector<int>(indices.cbegin(), indices.cend());
}

PXR_NS::SdfPathVector
prototypesOf(const PXR_NS::UsdStageRefPtr& stage,
             const char* path)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(instancer)) << path;
    PXR_NS::SdfPathVector targets;
    if (instancer) {
        instancer.GetPrototypesRel().GetTargets(&targets);
    }

    return targets;
}

std::string
typeOf(const PXR_NS::UsdStageRefPtr& stage,
       const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim ? prim.GetTypeName().GetString() : std::string();
}

// The references the strongest spec of the prim authors, prepended or explicit.
std::vector<PXR_NS::SdfReference>
authoredReferencesOf(const PXR_NS::UsdStageRefPtr& stage,
                     const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::vector<PXR_NS::SdfReference>();
    }
    for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        if (!spec || (spec->GetPath() != prim.GetPath())) {
            continue;
        }
        const PXR_NS::VtValue value = spec->GetInfo(PXR_NS::SdfFieldKeys->References);
        if (!value.IsHolding<PXR_NS::SdfReferenceListOp>()) {
            continue;
        }
        const PXR_NS::SdfReferenceListOp& op = value.UncheckedGet<PXR_NS::SdfReferenceListOp>();

        return op.IsExplicit() ? op.GetExplicitItems() : op.GetPrependedItems();
    }

    return std::vector<PXR_NS::SdfReference>();
}

// The times the strongest opinion on the instancer's protoIndices samples it at.
std::vector<double>
protoIndicesSampleTimesOf(const PXR_NS::UsdStageRefPtr& stage,
                          const char* path)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(instancer)) << path;
    std::vector<double> times;
    if (instancer) {
        instancer.GetProtoIndicesAttr().GetTimeSamples(&times);
    }

    return times;
}

PXR_NS::TfToken
visibilityOf(const PXR_NS::UsdStageRefPtr& stage,
             const char* path,
             double time = 1.)
{
    const PXR_NS::UsdGeomImageable imageable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(imageable)) << path;

    return imageable ? imageable.ComputeVisibility(PXR_NS::UsdTimeCode(time)) : PXR_NS::TfToken();
}
} // anonymous namespace

class USDAssignPrototypesTest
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

    // A file holding body, with defaultPrim as its default prim.
    std::string writeUsda(const std::string& body,
                          const std::string& defaultPrim = "World")
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_assign_prototypes_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"" << defaultPrim << "\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);

        return path.string();
    }

    NodePtr readUsda(const std::string& body,
                     const std::string& defaultPrim = "World")
    {
        const std::string path = writeUsda(body, defaultPrim);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(node != nullptr);
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(file != nullptr);
            if (file) {
                file->setValue(path);
            }
        }

        return node;
    }

    NodePtr assign(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNPROTOTYPES));

        EXPECT_TRUE(node != nullptr);
        if (node) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    void setProjectRange(int first,
                         int last)
    {
        const std::shared_ptr<KnobInt> range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        EXPECT_TRUE(range != nullptr);
        if (range) {
            range->setValues(first, last, ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
        }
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

    // The error evaluating node gives, which its message has to repeat.
    static std::string errorOf(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
        EXPECT_EQ((int)eMessageTypeError, messageOf(node).first);

        return messageOf(node).second;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDAssignPrototypesTest, KnobsHaveTheirDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNPROTOTYPES));
    ASSERT_TRUE(node != nullptr);

    const struct {
        const char* name;
        const char* label;
        const char* defaultId;
    } choices[] = {
        { kUSDAssignPrototypesParamType, "Type", "pointInstancerByPrototype" },
        { kUSDAssignPrototypesParamReplaceWith, "Replace With", "existingPrototype" },
        { kUSDAssignPrototypesParamSource, "Source", "firstInput" },
        { kUSDAssignPrototypesParamModifySourcePrimitive, "Modify Source Primitive", "doNotModify" },
    };
    for (const auto& choice : choices) {
        const std::shared_ptr<KnobChoice> knob = knobOf<KnobChoice>(node, choice.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(choice.label, knob->getLabel());
        EXPECT_EQ(choice.defaultId, knob->getActiveEntry().id);
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
    } strings[] = {
        { kUSDAssignPrototypesParamInstancerPath, "Instancer Path" },
        { kUSDAssignPrototypesParamInstances, "Instances" },
        { kUSDAssignPrototypesParamPrimitivePath, "Primitive Path" },
        { kUSDAssignPrototypesParamPrototypeName, "Prototype Name" },
    };
    for (const auto& string : strings) {
        const std::shared_ptr<KnobString> knob = knobOf<KnobString>(node, string.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(string.label, knob->getLabel());
        EXPECT_EQ(std::string(), knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
    } ints[] = {
        { kUSDAssignPrototypesParamPrototypeIndex, "Prototype Index" },
        { kUSDAssignPrototypesParamNewPrototypeIndex, "New Prototype Index" },
    };
    for (const auto& integer : ints) {
        const std::shared_ptr<KnobInt> knob = knobOf<KnobInt>(node, integer.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(integer.label, knob->getLabel());
        EXPECT_EQ(0, knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
        double defaultValue;
    } doubles[] = {
        { kUSDAssignPrototypesParamFrameOffset, "Frame Offset", 0. },
        { kUSDAssignPrototypesParamTimeScale, "Time Scale", 1. },
    };
    for (const auto& real : doubles) {
        const std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, real.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(real.label, knob->getLabel());
        EXPECT_EQ(real.defaultValue, knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const std::shared_ptr<KnobFile> file = knobOf<KnobFile>(node, kUSDAssignPrototypesParamReferenceFile);
    ASSERT_TRUE(file != nullptr);
    EXPECT_EQ("Reference File", file->getLabel());
    EXPECT_EQ(std::string(), file->getValue());
}

TEST_F(USDAssignPrototypesTest, EnabledKnobsFollowTypeReplaceWithAndSource)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNPROTOTYPES));
    ASSERT_TRUE(node != nullptr);

    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamInstancerPath));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamPrototypeIndex));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamInstances));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamNewPrototypeIndex));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamSource));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamFrameOffset));

    setChoice(node, kUSDAssignPrototypesParamType, "pointInstancerByInstance");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamInstancerPath));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamInstances));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamNewPrototypeIndex));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamSource));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamPrimitivePath));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamModifySourcePrimitive));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamReferenceFile));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamFrameOffset));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamTimeScale));

    setChoice(node, kUSDAssignPrototypesParamSource, "secondInput");
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamPrimitivePath));
    EXPECT_FALSE(isEnabled(node, kUSDAssignPrototypesParamModifySourcePrimitive));

    setChoice(node, kUSDAssignPrototypesParamSource, "referenceFile");
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamReferenceFile));
    EXPECT_TRUE(isEnabled(node, kUSDAssignPrototypesParamPrimitivePath));
}

TEST_F(USDAssignPrototypesTest, ByInstanceSwitchesTheNamedInstancesToAReferencedFile)
{
    const std::string rock = writeUsda("def Cube \"Rock\"\n{\n}\n", "Rock");
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDAssignPrototypesParamType, "pointInstancerByInstance");
    setString(node, kUSDAssignPrototypesParamInstances, "/World/inst<2 4>");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setChoice(node, kUSDAssignPrototypesParamSource, "referenceFile");
    setString(node, kUSDAssignPrototypesParamReferenceFile, rock);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(-1, messageOf(node).first) << messageOf(node).second;
    EXPECT_EQ(std::vector<int>({ 0, 0, 1, 0, 1 }), protoIndicesOf(stage, "/World/inst"));
    const PXR_NS::SdfPathVector prototypes = prototypesOf(stage, "/World/inst");
    ASSERT_EQ(2u, prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst/Prototypes/Ball"), prototypes[0]);
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst/Prototypes/Rock"), prototypes[1]);
    EXPECT_EQ("Cube", typeOf(stage, "/World/inst/Prototypes/Rock"));
    const std::vector<PXR_NS::SdfReference> references = authoredReferencesOf(stage, "/World/inst/Prototypes/Rock");
    ASSERT_EQ(1u, references.size());
    EXPECT_EQ(rock, references.front().GetAssetPath());
    // The other instancer is not named, and stays as it was.
    EXPECT_EQ(std::vector<int>({ 0, 1, 0, 1 }), protoIndicesOf(stage, "/World/pair"));
}

TEST_F(USDAssignPrototypesTest, ByPrototypeSwitchesEveryInstanceOfThePrototype)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/pair");
    setInt(node, kUSDAssignPrototypesParamPrototypeIndex, 0);
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 1);

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 1, 1, 1, 1 }), protoIndicesOf(stage, "/World/pair"));
    EXPECT_EQ(2u, prototypesOf(stage, "/World/pair").size());

    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 2, 1, 2, 1 }), protoIndicesOf(stage, "/World/pair"));
    const PXR_NS::SdfPathVector prototypes = prototypesOf(stage, "/World/pair");
    ASSERT_EQ(3u, prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/pair/Prototypes/Cone"), prototypes[2]);
    EXPECT_EQ("Cone", typeOf(stage, "/World/pair/Prototypes/Cone"));
    EXPECT_EQ("Scope", typeOf(stage, "/World/pair/Prototypes"));
}

TEST_F(USDAssignPrototypesTest, FrameOffsetAndTimeScaleBecomeTheReferenceLayerOffset)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setString(node, kUSDAssignPrototypesParamPrototypeName, "LateCone");
    setDouble(node, kUSDAssignPrototypesParamFrameOffset, 10.);
    setDouble(node, kUSDAssignPrototypesParamTimeScale, 2.);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::vector<PXR_NS::SdfReference> references = authoredReferencesOf(stage, "/World/inst/Prototypes/LateCone");
    ASSERT_EQ(1u, references.size());
    EXPECT_EQ(std::string(), references.front().GetAssetPath());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Cone"), references.front().GetPrimPath());
    EXPECT_EQ(10., references.front().GetLayerOffset().GetOffset());
    EXPECT_EQ(2., references.front().GetLayerOffset().GetScale());
    EXPECT_EQ(std::vector<int>({ 1, 1, 1, 1, 1 }), protoIndicesOf(stage, "/World/inst"));
}

TEST_F(USDAssignPrototypesTest, NativeInstancesRetarget)
{
    NodePtr node = assign(readUsda(kNativeScene));
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDAssignPrototypesParamType, "nativeInstances");
    setString(node, kUSDAssignPrototypesParamInstances, "/World/i0 /World/i1");

    // Existing Prototype: both take what the second references.
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 1);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("Cube", typeOf(stage, "/World/i0"));
    EXPECT_EQ("Cube", typeOf(stage, "/World/i1"));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/i0")).IsInstance());

    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Protos/C");
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    for (const char* path : { "/World/i0", "/World/i1" }) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(bool(prim)) << path;
        EXPECT_EQ("Cone", prim.GetTypeName().GetString()) << path;
        EXPECT_TRUE(prim.IsInstanceable()) << path;
        EXPECT_TRUE(prim.IsInstance()) << path;
        const std::vector<PXR_NS::SdfReference> references = authoredReferencesOf(stage, path);
        ASSERT_EQ(1u, references.size()) << path;
        EXPECT_EQ(PXR_NS::SdfPath("/World/Protos/C"), references.front().GetPrimPath());
    }
}

TEST_F(USDAssignPrototypesTest, NativeInstancesSkipPrimsThatAreNotInstanceable)
{
    NodePtr node = assign(readUsda(kNativeScene));
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDAssignPrototypesParamType, "nativeInstances");
    setString(node, kUSDAssignPrototypesParamInstances, "/World/i0 /World/plain");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Protos/C");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first);
    EXPECT_TRUE(contains(messageOf(node).second, "/World/plain")) << messageOf(node).second;
    EXPECT_EQ("Cone", typeOf(stage, "/World/i0"));
    EXPECT_EQ("Sphere", typeOf(stage, "/World/plain"));
}

TEST_F(USDAssignPrototypesTest, SecondInputBecomesThePrototypeWhenItHasOneRoot)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    NodePtr single = readUsda("def Cube \"Rock\"\n{\n}\n", "Rock");
    ASSERT_TRUE(single != nullptr);
    EXPECT_TRUE(node->connectInput(single, 1));
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setChoice(node, kUSDAssignPrototypesParamSource, "secondInput");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 1, 1, 1, 1, 1 }), protoIndicesOf(stage, "/World/inst"));
    EXPECT_EQ("Cube", typeOf(stage, "/World/inst/Prototypes/Rock"));
}

TEST_F(USDAssignPrototypesTest, SecondInputWithSeveralRootsIsAnError)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    NodePtr several = readUsda("def Cube \"Rock\"\n{\n}\ndef Sphere \"Pebble\"\n{\n}\n", "Rock");
    ASSERT_TRUE(several != nullptr);
    EXPECT_TRUE(node->connectInput(several, 1));
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setChoice(node, kUSDAssignPrototypesParamSource, "secondInput");

    const std::string error = errorOf(node);
    EXPECT_TRUE(contains(error, "single root prim")) << error;
}

TEST_F(USDAssignPrototypesTest, AnIndexOutOfRangeIsAnError)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/pair");
    setInt(node, kUSDAssignPrototypesParamPrototypeIndex, 2);

    std::string error = errorOf(node);
    EXPECT_TRUE(contains(error, "Prototype Index 2 is out of range")) << error;

    setInt(node, kUSDAssignPrototypesParamPrototypeIndex, 0);
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 5);
    error = errorOf(node);
    EXPECT_TRUE(contains(error, "New Prototype Index 5 is out of range")) << error;
}

TEST_F(USDAssignPrototypesTest, AnIdenticalPrototypeIsReused)
{
    NodePtr first = assign(readUsda(kScene));
    ASSERT_TRUE(first != nullptr);
    setChoice(first, kUSDAssignPrototypesParamType, "pointInstancerByInstance");
    setString(first, kUSDAssignPrototypesParamInstances, "/World/inst<1>");
    setChoice(first, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(first, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setDouble(first, kUSDAssignPrototypesParamFrameOffset, 5.);
    NodePtr second = assign(first);
    ASSERT_TRUE(second != nullptr);
    setChoice(second, kUSDAssignPrototypesParamType, "pointInstancerByInstance");
    setString(second, kUSDAssignPrototypesParamInstances, "/World/inst<3>");
    setChoice(second, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(second, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setDouble(second, kUSDAssignPrototypesParamFrameOffset, 5.);

    PXR_NS::UsdStageRefPtr stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 0, 1, 0, 1, 0 }), protoIndicesOf(stage, "/World/inst"));
    EXPECT_EQ(2u, prototypesOf(stage, "/World/inst").size());

    // Another offset is another prototype, whose name is then taken.
    setDouble(second, kUSDAssignPrototypesParamFrameOffset, 6.);
    stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 0, 1, 0, 2, 0 }), protoIndicesOf(stage, "/World/inst"));
    const PXR_NS::SdfPathVector prototypes = prototypesOf(stage, "/World/inst");
    ASSERT_EQ(3u, prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst/Prototypes/Cone_1"), prototypes[2]);
}

TEST_F(USDAssignPrototypesTest, VaryingProtoIndicesAreWrittenAtTheInputSampleTimes)
{
    setProjectRange(1, 10);
    NodePtr node = assign(readUsda("def Xform \"World\"\n{\n"
                                   "    def PointInstancer \"inst\"\n    {\n"
                                   "        rel prototypes = [</World/Ball>, </World/Box>, </World/Cone>]\n"
                                   "        int[] protoIndices.timeSamples = {\n"
                                   "            1: [0, 1, 2],\n"
                                   "            3: [2, 1, 0],\n"
                                   "        }\n"
                                   "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n"
                                   "    }\n"
                                   "    def Sphere \"Ball\"\n    {\n    }\n"
                                   "    def Cube \"Box\"\n    {\n    }\n"
                                   "    def Cone \"Cone\"\n    {\n    }\n"
                                   "}\n"));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setInt(node, kUSDAssignPrototypesParamPrototypeIndex, 1);
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 0);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 0, 0, 2 }), protoIndicesOf(stage, "/World/inst", 1.));
    EXPECT_EQ(std::vector<int>({ 0, 0, 2 }), protoIndicesOf(stage, "/World/inst", 2.));
    EXPECT_EQ(std::vector<int>({ 2, 0, 0 }), protoIndicesOf(stage, "/World/inst", 3.));
    EXPECT_EQ(std::vector<int>({ 2, 0, 0 }), protoIndicesOf(stage, "/World/inst", 10.));
    // Only where the input has samples, not at every frame of the range.
    EXPECT_EQ(std::vector<double>({ 1., 3. }), protoIndicesSampleTimesOf(stage, "/World/inst"));
}

TEST_F(USDAssignPrototypesTest, ASampleEqualToTheOneBeforeIsLeftOut)
{
    setProjectRange(1, 10);
    NodePtr node = assign(readUsda("def Xform \"World\"\n{\n"
                                   "    def PointInstancer \"inst\"\n    {\n"
                                   "        rel prototypes = [</World/Ball>, </World/Box>, </World/Cone>]\n"
                                   "        int[] protoIndices.timeSamples = {\n"
                                   "            1: [0, 1, 2],\n"
                                   "            3: [0, 0, 2],\n"
                                   "            5: [2, 1, 0],\n"
                                   "        }\n"
                                   "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n"
                                   "    }\n"
                                   "    def PointInstancer \"still\"\n    {\n"
                                   "        rel prototypes = [</World/Ball>, </World/Box>, </World/Cone>]\n"
                                   "        int[] protoIndices.timeSamples = {\n"
                                   "            1: [0, 1],\n"
                                   "            4: [1, 0],\n"
                                   "        }\n"
                                   "        point3f[] positions = [(0, 5, 0), (1, 5, 0)]\n"
                                   "    }\n"
                                   "    def Sphere \"Ball\"\n    {\n    }\n"
                                   "    def Cube \"Box\"\n    {\n    }\n"
                                   "    def Cone \"Cone\"\n    {\n    }\n"
                                   "}\n"));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst /World/still");
    setInt(node, kUSDAssignPrototypesParamPrototypeIndex, 1);
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 0);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 0, 0, 2 }), protoIndicesOf(stage, "/World/inst", 1.));
    EXPECT_EQ(std::vector<int>({ 0, 0, 2 }), protoIndicesOf(stage, "/World/inst", 4.));
    EXPECT_EQ(std::vector<int>({ 2, 0, 0 }), protoIndicesOf(stage, "/World/inst", 5.));
    EXPECT_EQ(std::vector<double>({ 1., 5. }), protoIndicesSampleTimesOf(stage, "/World/inst"));
    // Every sample switches to the same array, which becomes a single value.
    EXPECT_EQ(std::vector<int>({ 0, 0 }), protoIndicesOf(stage, "/World/still", 1.));
    EXPECT_EQ(std::vector<int>({ 0, 0 }), protoIndicesOf(stage, "/World/still", 4.));
    EXPECT_TRUE(protoIndicesSampleTimesOf(stage, "/World/still").empty());
}

TEST_F(USDAssignPrototypesTest, ByInstanceFollowsTheIdsOfAnInstanceOverTime)
{
    setProjectRange(1, 10);
    NodePtr node = assign(readUsda("def Xform \"World\"\n{\n"
                                   "    def PointInstancer \"inst\"\n    {\n"
                                   "        rel prototypes = [</World/Ball>, </World/Box>]\n"
                                   "        int[] protoIndices = [0, 0, 0]\n"
                                   "        int64[] ids.timeSamples = {\n"
                                   "            1: [10, 11, 12],\n"
                                   "            3: [12, 10, 11],\n"
                                   "        }\n"
                                   "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n"
                                   "    }\n"
                                   "    def Sphere \"Ball\"\n    {\n    }\n"
                                   "    def Cube \"Box\"\n    {\n    }\n"
                                   "}\n"));
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDAssignPrototypesParamType, "pointInstancerByInstance");
    setString(node, kUSDAssignPrototypesParamInstances, "/World/inst<0>");
    setInt(node, kUSDAssignPrototypesParamNewPrototypeIndex, 1);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<int>({ 1, 0, 0 }), protoIndicesOf(stage, "/World/inst", 1.));
    EXPECT_EQ(std::vector<int>({ 1, 0, 0 }), protoIndicesOf(stage, "/World/inst", 2.));
    EXPECT_EQ(std::vector<int>({ 0, 1, 0 }), protoIndicesOf(stage, "/World/inst", 3.));
    EXPECT_EQ(std::vector<int>({ 0, 1, 0 }), protoIndicesOf(stage, "/World/inst", 10.));
    EXPECT_EQ(std::vector<double>({ 1., 3. }), protoIndicesSampleTimesOf(stage, "/World/inst"));
}

TEST_F(USDAssignPrototypesTest, HideSourcePrimitiveHidesOnlyTheSource)
{
    NodePtr instancers = assign(readUsda(kScene));
    ASSERT_TRUE(instancers != nullptr);
    setString(instancers, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(instancers, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(instancers, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setChoice(instancers, kUSDAssignPrototypesParamModifySourcePrimitive, "hideSourcePrimitive");

    PXR_NS::UsdStageRefPtr stage = composed(instancers);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/Cone"));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/inst/Prototypes/Cone"));
    EXPECT_EQ(std::vector<int>({ 1, 1, 1, 1, 1 }), protoIndicesOf(stage, "/World/inst"));

    NodePtr natives = assign(readUsda(kNativeScene));
    ASSERT_TRUE(natives != nullptr);
    setChoice(natives, kUSDAssignPrototypesParamType, "nativeInstances");
    setString(natives, kUSDAssignPrototypesParamInstances, "/World/i0 /World/i1");
    setChoice(natives, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(natives, kUSDAssignPrototypesParamPrimitivePath, "/World/Protos/C");
    setChoice(natives, kUSDAssignPrototypesParamModifySourcePrimitive, "hideSourcePrimitive");

    stage = composed(natives);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/Protos/C"));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/Protos/A"));
    for (const char* path : { "/World/i0", "/World/i1" }) {
        EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, path)) << path;
        EXPECT_EQ("Cone", typeOf(stage, path)) << path;
    }
}

TEST_F(USDAssignPrototypesTest, HideSourcePrimitiveKeepsTheSourceVisibilityOnTheFrameOffset)
{
    setProjectRange(1, 10);
    NodePtr node = assign(readUsda("def Xform \"World\"\n{\n"
                                   "    def PointInstancer \"inst\"\n    {\n"
                                   "        rel prototypes = </World/Ball>\n"
                                   "        int[] protoIndices = [0, 0]\n"
                                   "        point3f[] positions = [(0, 0, 0), (1, 0, 0)]\n"
                                   "    }\n"
                                   "    def Sphere \"Ball\"\n    {\n    }\n"
                                   "    def Cone \"Cone\"\n    {\n"
                                   "        token visibility.timeSamples = {\n"
                                   "            1: \"inherited\",\n"
                                   "            5: \"invisible\",\n"
                                   "        }\n"
                                   "    }\n"
                                   "}\n"));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setDouble(node, kUSDAssignPrototypesParamFrameOffset, 2.);
    setChoice(node, kUSDAssignPrototypesParamModifySourcePrimitive, "hideSourcePrimitive");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/Cone", 1.));
    // Two frames later than the source, as its animation is.
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/inst/Prototypes/Cone", 6.));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/inst/Prototypes/Cone", 7.));
}

TEST_F(USDAssignPrototypesTest, AChangedPrototypeSourceInputIsReadAgain)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    NodePtr single = readUsda("def Cube \"Rock\"\n{\n}\n", "Rock");
    ASSERT_TRUE(single != nullptr);
    EXPECT_TRUE(node->connectInput(single, 1));
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setChoice(node, kUSDAssignPrototypesParamSource, "secondInput");
    const std::shared_ptr<USDAssignPrototypes> effect = std::dynamic_pointer_cast<USDAssignPrototypes>(node->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("Cube", typeOf(stage, "/World/inst/Prototypes/Rock"));
    const U64 reads = effect->getReadCount();
    EXPECT_LT(0u, reads);

    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(reads, effect->getReadCount());

    const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(single->getKnobByName(kUSDReadParamFile));
    ASSERT_TRUE(file != nullptr);
    file->setValue(writeUsda("def Sphere \"Rock\"\n{\n}\n", "Rock"));
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("Sphere", typeOf(stage, "/World/inst/Prototypes/Rock"));
    EXPECT_LT(reads, effect->getReadCount());
}

TEST_F(USDAssignPrototypesTest, ATimeScaleNotAboveZeroIsAnError)
{
    NodePtr node = assign(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDAssignPrototypesParamInstancerPath, "/World/inst");
    setChoice(node, kUSDAssignPrototypesParamReplaceWith, "primitives");
    setString(node, kUSDAssignPrototypesParamPrimitivePath, "/World/Cone");
    setDouble(node, kUSDAssignPrototypesParamTimeScale, 0.);

    const std::string error = errorOf(node);
    EXPECT_TRUE(contains(error, "Time Scale 0 is not above 0")) << error;
}
