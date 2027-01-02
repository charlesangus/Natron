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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentGeometryVariants.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kChairA = "#usda 1.0\n"
                            "def Xform \"a\"\n{\n"
                            "    def Mesh \"cushionA\"\n    {\n    }\n"
                            "}\n";
const char* const kChairB = "#usda 1.0\n"
                            "def Xform \"b\"\n{\n"
                            "    def Mesh \"cushionB\"\n    {\n    }\n"
                            "}\n";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}
} // anonymous namespace

class USDComponentGeometryVariantsTest
    : public BaseTest {
protected:
    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload,
                                                     std::string* error)
    {
        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, error);
    }

    static QString message(const NodePtr& node)
    {
        QString text;
        int type = 0;

        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, &type, false);
        }

        return text;
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));

        return node;
    }

    NodePtr reading(const char* name,
                    const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();

        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // A geometry node holding text, named variantName as a variant.
    NodePtr geometry(const char* file,
                     const char* text,
                     const char* variantName)
    {
        NodePtr reader = reading(file, text);
        NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);

        EXPECT_TRUE(reader && component);
        if (!(reader && component)) {
            return NodePtr();
        }
        EXPECT_TRUE(component->connectInput(reader, kUSDComponentGeometryInputRender));
        setString(component, kUSDComponentGeometryParamVariantName, variantName);

        return component;
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentGeometryVariantsTest, EachInputBecomesAVariant)
{
    NodePtr chairA = geometry("a.usda", kChairA, "chairA");
    NodePtr chairB = geometry("b.usda", kChairB, "chairB");
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(chairA && chairB && variants);
    EXPECT_TRUE(variants->connectInput(chairA, 0));
    EXPECT_TRUE(variants->connectInput(chairB, 1));
    setString(variants, kUSDComponentGeometryVariantsParamPrefix, "v_");

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(variants, &payload, &error)) << error;
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ((std::size_t)2, layers.size());

    EXPECT_FALSE(layers[0].context);
    EXPECT_EQ(SceneComponentPart::eComponentPartGeometry, layers[0].componentPart.part);
    EXPECT_EQ("geo", layers[0].componentPart.variantSet);
    const PXR_NS::SdfLayerRefPtr geo = layers[0].layer;
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(bool(geo->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{geo=v_chairA}geo/a/cushionA"))));
    EXPECT_TRUE(bool(geo->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{geo=v_chairB}geo/b/cushionB"))));
    EXPECT_FALSE(bool(geo->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{geo=v_chairA}geo/b"))));
    EXPECT_TRUE(geo->GetFieldAs<PXR_NS::SdfVariantSelectionMap>(PXR_NS::SdfPath("/ASSET"), PXR_NS::SdfFieldKeys->VariantSelection).empty());

    // The selection the viewer shows is in a context layer, which publishing leaves out.
    EXPECT_TRUE(layers[1].context);
    const PXR_NS::SdfLayerRefPtr selection = layers[1].layer;
    ASSERT_TRUE(bool(selection));
    const PXR_NS::SdfVariantSelectionMap selected = selection->GetFieldAs<PXR_NS::SdfVariantSelectionMap>(PXR_NS::SdfPath("/ASSET"), PXR_NS::SdfFieldKeys->VariantSelection);
    ASSERT_EQ((std::size_t)1, selected.size());
    EXPECT_EQ("v_chairA", selected.begin()->second);
    EXPECT_EQ((std::size_t)1, SceneOps::getLayers(SceneOps::stripContext(payload)).size());
}

TEST_F(USDComponentGeometryVariantsTest, DuplicateNamesError)
{
    NodePtr chairA = geometry("a.usda", kChairA, "chair");
    NodePtr chairB = geometry("b.usda", kChairB, "chair");
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(chairA && chairB && variants);
    EXPECT_TRUE(variants->connectInput(chairA, 0));
    EXPECT_TRUE(variants->connectInput(chairB, 1));

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(variants, &payload, &error));
    const QString text = QString::fromStdString(error);
    EXPECT_TRUE(text.contains(QString::fromStdString(chairA->getScriptName_mt_safe()))) << error;
    EXPECT_TRUE(text.contains(QString::fromStdString(chairB->getScriptName_mt_safe()))) << error;
    EXPECT_TRUE(text.contains(QString::fromUtf8("chair"))) << error;
    EXPECT_FALSE(message(variants).isEmpty());
}

// What a node stacks over a geometry node's layer stays in that input's variant.
TEST_F(USDComponentGeometryVariantsTest, MaterialBetweenGeometryAndVariantsStaysInVariant)
{
    NodePtr chairA = geometry("a.usda", kChairA, "chairA");
    NodePtr chairB = geometry("b.usda", kChairB, "chairB");
    NodePtr stacked = make(PLUGINID_NATRON_USDSETATTRIBUTE);
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(chairA && chairB && stacked && variants);
    EXPECT_TRUE(stacked->connectInput(chairA, 0));
    setString(stacked, kUSDSetAttributeParamPrimPattern, "/ASSET/geo");
    setString(stacked, kUSDSetAttributeParamAttributeName, "userProperties:weight");
    KnobDouble* weight = dynamic_cast<KnobDouble*>(stacked->getKnobByName(kUSDSetAttributeParamValue).get());
    ASSERT_TRUE(weight != NULL);
    weight->setValue(2.5);
    EXPECT_TRUE(variants->connectInput(stacked, 0));
    EXPECT_TRUE(variants->connectInput(chairB, 1));

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(variants, &payload, &error)) << error;
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_FALSE(layers.empty());
    const PXR_NS::SdfLayerRefPtr geo = layers[0].layer;
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(bool(geo->GetAttributeAtPath(PXR_NS::SdfPath("/ASSET{geo=chairA}geo.userProperties:weight"))));
    EXPECT_TRUE(bool(geo->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{geo=chairA}geo/a/cushionA"))));
    EXPECT_FALSE(bool(geo->GetAttributeAtPath(PXR_NS::SdfPath("/ASSET{geo=chairB}geo.userProperties:weight"))));
    EXPECT_FALSE(bool(geo->GetAttributeAtPath(PXR_NS::SdfPath("/ASSET/geo.userProperties:weight"))));
}

// Inputs that arrive after the node exists fill the Working Variant menu, which picks its first
// entry: that is a change of what the node outputs, so the node is evaluated with no further edit.
TEST_F(USDComponentGeometryVariantsTest, MenuPickedVariantReevaluatesTheNode)
{
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(bool(variants));
    setString(variants, kUSDComponentGeometryVariantsParamPrefix, "v_");
    NodePtr chairA = geometry("a.usda", kChairA, "chairA");
    NodePtr chairB = geometry("b.usda", kChairB, "chairB");
    ASSERT_TRUE(chairA && chairB);
    ASSERT_TRUE(variants->connectInput(chairA, 0));
    ASSERT_TRUE(variants->connectInput(chairB, 1));

    USDComponentGeometryVariants* effect = dynamic_cast<USDComponentGeometryVariants*>(variants->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const std::shared_ptr<SceneMenuJob> job = effect->refreshVariantMenu();
    job->wait();
    int evaluations = 0;
    const QMetaObject::Connection counter = QObject::connect(getApp().get(), &AppInstance::nodeEvaluated, [&evaluations]() {
        ++evaluations;
    });
    const bool applied = effect->applyVariantMenu(job);
    QObject::disconnect(counter);
    ASSERT_TRUE(applied);

    KnobChoice* working = dynamic_cast<KnobChoice*>(variants->getKnobByName(kUSDComponentGeometryVariantsParamWorkingVariant).get());
    ASSERT_TRUE(working != NULL);
    EXPECT_EQ("v_chairA", working->getActiveEntry().id);
    EXPECT_GT(evaluations, 0) << "the menu's pick evaluated nothing";

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(variants, &payload, &error)) << error;
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ((std::size_t)2, layers.size());
    const PXR_NS::SdfVariantSelectionMap selected = layers[1].layer->GetFieldAs<PXR_NS::SdfVariantSelectionMap>(PXR_NS::SdfPath("/ASSET"), PXR_NS::SdfFieldKeys->VariantSelection);
    ASSERT_EQ((std::size_t)1, selected.size());
    EXPECT_EQ("v_chairA", selected.begin()->second);
}
