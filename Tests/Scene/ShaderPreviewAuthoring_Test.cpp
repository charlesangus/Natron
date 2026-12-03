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

#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kPreviewSurface = "preview_UsdPreviewSurface";
const char* const kAutomaticSurface = "/Wood/preview/PreviewSurface";

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

class ShaderPreviewAuthoringTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        KnobStringBase* primPath = _builder ? dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get()) : nullptr;
        if (primPath) {
            primPath->setValue(std::string("/Wood"));
        }
    }

    virtual void TearDown() OVERRIDE
    {
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& id)
    {
        return createShaderNode(getApp(), id, _graph);
    }

    PXR_NS::UsdStageRefPtr compose()
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    // The prim the material's universal surface output reads.
    static PXR_NS::UsdPrim previewSource(const PXR_NS::UsdStageRefPtr& stage)
    {
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;

        return material ? material.ComputeSurfaceSource(PXR_NS::UsdShadeTokens->universalRenderContext, &sourceName, &sourceType).GetPrim() : PXR_NS::UsdPrim();
    }

    // Every attribute under the automatic preview's scope, with its value and connections.
    static std::string previewText(const PXR_NS::UsdStageRefPtr& stage)
    {
        std::ostringstream out;
        const PXR_NS::UsdPrim scope = stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/preview"));

        if (!scope) {
            return std::string();
        }
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(scope)) {
            out << prim.GetPath().GetString() << "\n";
            for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
                PXR_NS::VtValue value;
                PXR_NS::SdfPathVector sources;
                (void)attribute.Get(&value);
                (void)attribute.GetConnections(&sources);
                out << "  " << attribute.GetName().GetString() << " = " << value;
                for (const PXR_NS::SdfPath& source : sources) {
                    out << " <- " << source.GetString();
                }
                out << "\n";
            }
        }

        return out.str();
    }

    static PXR_NS::GfVec3f diffuseColor(const PXR_NS::UsdPrim& surface,
                                        double time = 1.)
    {
        PXR_NS::GfVec3f value(-1.f);

        (void)PXR_NS::UsdShadeShader(surface).GetInput(PXR_NS::TfToken("diffuseColor")).Get(&value, PXR_NS::UsdTimeCode(time));

        return value;
    }

    std::string warning() const
    {
        QString message;
        int type = 0;

        if (!_builder->hasPersistentMessage()) {
            return std::string();
        }
        _builder->getPersistentMessage(&message, &type, false);

        return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

} // namespace

TEST_F(ShaderPreviewAuthoringTest, AnEmptyPreviewTerminalAuthorsTheTranslation)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr baseColor = attributeKnob<KnobColor>(bsdf, "base_color");
    ASSERT_TRUE(baseColor != nullptr);
    baseColor->setValue(0.8, ViewSpec::all(), 0);
    baseColor->setValue(0.1, ViewSpec::all(), 1);
    baseColor->setValue(0.1, ViewSpec::all(), 2);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim surface = stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface));
    ASSERT_TRUE(surface.IsValid());
    EXPECT_EQ(surface, previewSource(stage));
    EXPECT_EQ(PXR_NS::GfVec3f(0.8f, 0.1f, 0.1f), diffuseColor(surface));
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(ShaderPreviewAuthoringTest, WiringThePreviewTerminalReplacesTheTranslation)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr preview = create(kPreviewSurface);
    ASSERT_TRUE(_output && bsdf && preview);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr previewColor = attributeKnob<KnobColor>(preview, "diffuseColor");
    ASSERT_TRUE(previewColor != nullptr);
    previewColor->setValue(0.1, ViewSpec::all(), 0);
    previewColor->setValue(0.2, ViewSpec::all(), 1);
    previewColor->setValue(0.9, ViewSpec::all(), 2);
    {
        const PXR_NS::UsdStageRefPtr stage = compose();
        ASSERT_TRUE(bool(stage));
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface)).IsValid());
    }

    ASSERT_TRUE(connectShaderPort(preview, _output, "preview_surface"));
    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface)).IsValid());
    const PXR_NS::UsdPrim wired = stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/preview/" + preview->getScriptName()));
    ASSERT_TRUE(wired.IsValid());
    EXPECT_EQ(wired, previewSource(stage));
    PXR_NS::TfToken id;
    ASSERT_TRUE(PXR_NS::UsdShadeShader(wired).GetShaderId(&id));
    EXPECT_EQ("UsdPreviewSurface", id.GetString());
    EXPECT_EQ(PXR_NS::GfVec3f(0.1f, 0.2f, 0.9f), diffuseColor(wired));
}

TEST_F(ShaderPreviewAuthoringTest, AMappedKnobEditChangesThePreview)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr baseColor = attributeKnob<KnobColor>(bsdf, "base_color");
    ASSERT_TRUE(baseColor != nullptr);
    const std::string before = previewText(compose());
    ASSERT_FALSE(before.empty());

    baseColor->setValue(0.05, ViewSpec::all(), 1);
    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_NE(before, previewText(stage));
    EXPECT_FLOAT_EQ(0.05f, diffuseColor(stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface)))[1]);
}

TEST_F(ShaderPreviewAuthoringTest, AnUnmappedKnobEditLeavesThePreviewIdentical)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobDoublePtr sheenWeight = attributeKnob<KnobDouble>(bsdf, "sheen_weight");
    ASSERT_TRUE(sheenWeight != nullptr);
    const std::string before = previewText(compose());
    ASSERT_FALSE(before.empty());

    sheenWeight->setValue(0.75);
    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    float authored = 0.f;
    ASSERT_TRUE(PXR_NS::UsdShadeShader(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/cycles/" + bsdf->getScriptName()))).GetInput(PXR_NS::TfToken("sheen_weight")).Get(&authored));
    EXPECT_FLOAT_EQ(0.75f, authored);
    EXPECT_EQ(before, previewText(stage));
}

TEST_F(ShaderPreviewAuthoringTest, AnAnimatedMappedKnobAnimatesThePreview)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr baseColor = attributeKnob<KnobColor>(bsdf, "base_color");
    ASSERT_TRUE(baseColor != nullptr);
    baseColor->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    baseColor->setValueAtTime(10., 0.6, ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim surface = stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface));
    ASSERT_TRUE(surface.IsValid());
    EXPECT_FLOAT_EQ(0.2f, diffuseColor(surface, 1.)[0]);
    EXPECT_FLOAT_EQ(0.6f, diffuseColor(surface, 10.)[0]);
}

TEST_F(ShaderPreviewAuthoringTest, AnUntranslatableSurfaceWarnsOnTheBuilder)
{
    NodePtr hair = create("cycles_hair_bsdf");
    ASSERT_TRUE(_output && hair);
    ASSERT_TRUE(connectShaderPort(hair, _output, "cycles_surface"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(kAutomaticSurface)).IsValid());
    EXPECT_NE(std::string::npos, warning().find("cycles_hair_bsdf")) << warning();
}
