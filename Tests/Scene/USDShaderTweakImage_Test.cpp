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

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "Scene/CyclesShaderTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// A UsdUVTexture reading a file in the sRGB colour space, feeding a UsdPreviewSurface.
const char* const kAsset = R"(#usda 1.0
def Scope "Looks"
{
    def Material "A"
    {
        token outputs:surface.connect = </Looks/A/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </Looks/A/Tex.outputs:rgb>
            token outputs:surface
        }
        def Shader "Tex"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @wood.png@
            token inputs:sourceColorSpace = "sRGB"
            float3 outputs:rgb
        }
    }
}
)";

const int kStormWidth = 200;
const int kStormHeight = 100;

// The image Cycles' texture reads before the swap: clear on its left half, opaque on its right.
const char* const kAlphaHalves = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-alpha-halves.png";

// The Cycles plane fixture, its plane bound to an emission whose colour reads an image_texture.
const char* const kHandAuthored = R"(#usda 1.0
(
    subLayers = [@FIXTURE@]
)
over "World"
{
    over "Plane" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </Looks/Hand>
    }
}
def Scope "Looks"
{
    def Material "Hand"
    {
        token outputs:cycles:surface.connect = </Looks/Hand/Glow.outputs:emission>
        def Shader "Glow"
        {
            uniform token info:id = "cycles_emission"
            color3f inputs:color.connect = </Looks/Hand/Tex.outputs:color>
            float inputs:strength = 1
            token outputs:emission
        }
        def Shader "Tex"
        {
            uniform token info:id = "cycles_image_texture"
            asset inputs:filename = @HALVES@
            color3f outputs:color
        }
    }
}
)";

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    std::shared_ptr<KNOB> knob = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
    EXPECT_TRUE(knob != nullptr) << node->getPluginID() << " has no knob " << name;

    return knob;
}

// The value of an asset, string or token input, empty for none.
std::string
text(const PXR_NS::UsdStageRefPtr& stage,
     const char* shader,
     const char* input)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(shader));
    const PXR_NS::UsdAttribute attribute = prim ? prim.GetAttribute(PXR_NS::TfToken(std::string("inputs:") + input)) : PXR_NS::UsdAttribute();
    PXR_NS::VtValue value;
    if (!attribute || !attribute.Get(&value)) {
        return std::string();
    }
    if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
        return value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
    }
    if (value.IsHolding<PXR_NS::TfToken>()) {
        return value.UncheckedGet<PXR_NS::TfToken>().GetString();
    }
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }

    return std::string();
}

std::string
liveTexturePrefix(const NodePtr& source)
{
    return std::string(kLiveTextureScheme) + "://" + source->getFullyQualifiedName() + "/rgba?v=";
}

bool
setColour(const NodePtr& constant,
          double r,
          double g,
          double b)
{
    KnobColorPtr colour = getKnob<KnobColor>(constant, kConstantParamColor);
    if (!colour) {
        return false;
    }
    colour->setValue(r, ViewSpec::all(), 0);
    colour->setValue(g, ViewSpec::all(), 1);
    colour->setValue(b, ViewSpec::all(), 2);
    colour->setValue(1., ViewSpec::all(), 3);

    return true;
}

QString
getWarning(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return (type == eMessageTypeWarning) ? message : QString();
}

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    // The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa.
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] USDShaderTweakImage: " << error << std::endl;

    return true;
}
} // anonymous namespace

class USDShaderTweakImageTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(ok) << error;

        return ok;
    }

    // A USDShaderTweak over the asset, on its material.
    NodePtr createTweak()
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("asset.usda"));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(kAsset);
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
        EXPECT_TRUE(reader && node);
        if (!reader || !node) {
            return NodePtr();
        }
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(path.toStdString());
        EXPECT_TRUE(node->connectInput(reader, kUSDShaderTweakInputScene));
        getKnob<KnobString>(node, kUSDShaderTweakParamMaterialPattern)->setValue(std::string("/Looks/A"));

        return node;
    }

    static std::shared_ptr<USDShaderTweak> effectOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<USDShaderTweak>(node->getEffectInstance());
    }

    QTemporaryDir _dir;
};

// The swapped texture file reads the live texture of the Image input, raw, and the URI moves with
// the image: an edit upstream of the Image input gives another URI.
TEST_F(USDShaderTweakImageTest, ASwapPointsTheFileAtTheImageAndFollowsItsHash)
{
    NodePtr node = createTweak();
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    ASSERT_TRUE(setColour(constant, 0.2, 0.4, 0.6));
    ASSERT_TRUE(node->connectInput(constant, kUSDShaderTweakInputScene + 1));

    const int id = effect->addImageSwap("Tex", "file", 1);
    KnobChoicePtr mode = getKnob<KnobChoice>(node, USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowMode));
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ((int)USDShaderTweak::eModeSwapImage, mode->getValue());
    EXPECT_EQ(std::string("asset"), effect->getTweakType(id));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const std::string uri = text(stage, "/Looks/A/Tex", "file");
    EXPECT_EQ(0u, uri.find(liveTexturePrefix(constant))) << uri;
    EXPECT_EQ("raw", text(stage, "/Looks/A/Tex", "sourceColorSpace"));

    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    ASSERT_EQ((std::size_t)1, sources.size());
    EXPECT_EQ(constant->getFullyQualifiedName(), sources[0].nodeName);
    EXPECT_EQ(uri, sources[0].getUri(1.));

    ASSERT_TRUE(setColour(constant, 0.9, 0.1, 0.1));
    ScenePayload edited;
    ASSERT_TRUE(evaluate(node, &edited));
    PXR_NS::UsdStageRefPtr editedStage = SceneOps::compose(edited);
    ASSERT_TRUE(editedStage != nullptr);
    const std::string editedUri = text(editedStage, "/Looks/A/Tex", "file");
    EXPECT_EQ(0u, editedUri.find(liveTexturePrefix(constant))) << editedUri;
    EXPECT_NE(uri, editedUri);
}

// A swap row whose Image input has nothing connected is skipped with a warning naming the input,
// and the file is left as it was.
TEST_F(USDShaderTweakImageTest, ASwapFromAnUnconnectedImageInputIsSkippedWithAWarning)
{
    NodePtr node = createTweak();
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    (void)effect->addImageSwap("Tex", "file", 2);
    ScenePayload payload;
    ASSERT_TRUE(evaluate(node, &payload));
    const std::string warning = getWarning(node).toStdString();
    EXPECT_NE(std::string::npos, warning.find("Image 2")) << warning;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ("wood.png", text(stage, "/Looks/A/Tex", "file"));
    EXPECT_EQ("sRGB", text(stage, "/Looks/A/Tex", "sourceColorSpace"));
    EXPECT_TRUE(SceneOps::getLiveTextures(payload).empty());
}

// Storm draws the swapped image: a card whose diffuse texture shows a red Constant shows the green
// one on the tweak's Image input instead.
TEST_F(USDShaderTweakImageTest, StormShowsTheSwappedImage)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr red = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr green = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr tweak = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(red && green && material && card && camera && light && merge && tweak && settings && render);
    ASSERT_TRUE(setColour(red, 1., 0., 0.));
    ASSERT_TRUE(setColour(green, 0., 1., 0.));
    getKnob<KnobString>(material, kSceneParamPrimPath)->setValue(std::string("/Live"));
    getKnob<KnobString>(card, kSceneParamPrimPath)->setValue(std::string("/Card"));
    getKnob<KnobString>(camera, kSceneParamPrimPath)->setValue(std::string("/Cam"));
    KnobDoublePtr translate = getKnob<KnobDouble>(camera, kSceneParamTranslate);
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(10., ViewSpec::all(), 2);
    getKnob<KnobString>(light, kSceneParamPrimPath)->setValue(std::string("/Key"));
    std::shared_ptr<USDShaderTweak> effect = effectOf(tweak);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addImageSwap("diffuseColorTexture", "file", 1);

    connectNodes(red, material, kUSDPreviewSurfaceInputDiffuseColor, true);
    connectNodes(material, card, 0, true);
    connectNodes(card, merge, 0, true);
    connectNodes(camera, merge, 1, true);
    connectNodes(light, merge, 2, true);
    connectNodes(merge, tweak, kUSDShaderTweakInputScene, true);
    // The card grafts its material input, so the material is found where the card binds it.
    {
        ScenePayload merged;
        ASSERT_TRUE(evaluate(merge, &merged));
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(merged);
        ASSERT_TRUE(stage != nullptr);
        const PXR_NS::UsdPrim cardPrim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Card"));
        ASSERT_TRUE(cardPrim.IsValid());
        const PXR_NS::SdfPath bound = PXR_NS::UsdShadeMaterialBindingAPI(cardPrim).ComputeBoundMaterial().GetPath();
        ASSERT_FALSE(bound.IsEmpty());
        getKnob<KnobString>(tweak, kUSDShaderTweakParamMaterialPattern)->setValue(bound.GetString());
    }
    connectNodes(green, tweak, kUSDShaderTweakInputScene + 1, true);
    connectNodes(tweak, settings, 0, true);
    connectNodes(settings, render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/Cam", kStormWidth, kStormHeight));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    bool rendered = false;
    appPTR->clearAllCaches();
    std::thread worker([&]() {
        rendered = renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kStormWidth, kStormHeight), layers, &planes, &error, false /*byPassCache*/);
    });
    worker.join();
    appPTR->clearAllCaches();
    ASSERT_TRUE(rendered) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ((std::size_t)kStormWidth * (std::size_t)kStormHeight * 4u, planes[0].pixels.size());
    EXPECT_FALSE(tweak->hasPersistentMessage()) << getWarning(tweak).toStdString();

    // The card's mean colour, over the pixels it more than half covers.
    int count = 0;
    double rgb[3] = { 0., 0., 0. };
    for (std::size_t i = 0; i < (std::size_t)kStormWidth * (std::size_t)kStormHeight; ++i) {
        const float* pixel = &planes[0].pixels[i * 4];
        if (pixel[3] <= 0.5f) {
            continue;
        }
        ++count;
        for (int k = 0; k < 3; ++k) {
            rgb[k] += pixel[k];
        }
    }
    ASSERT_GT(count, 500);
    for (int k = 0; k < 3; ++k) {
        rgb[k] /= count;
    }
    EXPECT_GT(rgb[1], 0.1) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
    EXPECT_GT(rgb[1], 5. * rgb[0]) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
    EXPECT_GT(rgb[1], 5. * rgb[2]) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
}

// A file texture goes through the automatic GPU texture budget, which a software renderer would
// otherwise refuse everything: a card whose diffuse texture is a green PNG draws green, not the
// material's diffuse colour.
TEST_F(USDShaderTweakImageTest, StormDrawsAFileTextureUnderTheAutomaticBudget)
{
    if (skipWithoutGL()) {
        return;
    }
    static const unsigned char kGreenPng[] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x08, 0x02, 0x00, 0x00, 0x00, 0x26, 0x93, 0x09, 0x29, 0x00, 0x00, 0x00, 0x0f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0xf8, 0xcf, 0x80, 0x40, 0xc4, 0x71, 0x00, 0x9e, 0xa3, 0x0f, 0xf1, 0x65, 0xb7, 0x64, 0x08, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };
    const QString texturePath = _dir.filePath(QString::fromUtf8("green.png"));
    ASSERT_TRUE(_dir.isValid());
    {
        QFile file(texturePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ((qint64)sizeof(kGreenPng), file.write(reinterpret_cast<const char*>(kGreenPng), (qint64)sizeof(kGreenPng)));
    }
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(material && card && camera && light && merge && settings && render);
    getKnob<KnobFile>(material, kUSDPreviewSurfaceParamDiffuseTexture)->setValue(texturePath.toStdString());
    getKnob<KnobString>(card, kSceneParamPrimPath)->setValue(std::string("/Card"));
    getKnob<KnobString>(camera, kSceneParamPrimPath)->setValue(std::string("/Cam"));
    KnobDoublePtr translate = getKnob<KnobDouble>(camera, kSceneParamTranslate);
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(10., ViewSpec::all(), 2);
    getKnob<KnobString>(light, kSceneParamPrimPath)->setValue(std::string("/Key"));

    connectNodes(material, card, 0, true);
    connectNodes(card, merge, 0, true);
    connectNodes(camera, merge, 1, true);
    connectNodes(light, merge, 2, true);
    connectNodes(merge, settings, 0, true);
    connectNodes(settings, render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/Cam", kStormWidth, kStormHeight));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    bool rendered = false;
    appPTR->clearAllCaches();
    std::thread worker([&]() {
        rendered = renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kStormWidth, kStormHeight), layers, &planes, &error, false /*byPassCache*/);
    });
    worker.join();
    appPTR->clearAllCaches();
    ASSERT_TRUE(rendered) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ((std::size_t)kStormWidth * (std::size_t)kStormHeight * 4u, planes[0].pixels.size());

    int count = 0;
    double rgb[3] = { 0., 0., 0. };
    for (std::size_t i = 0; i < (std::size_t)kStormWidth * (std::size_t)kStormHeight; ++i) {
        const float* pixel = &planes[0].pixels[i * 4];
        if (pixel[3] <= 0.5f) {
            continue;
        }
        ++count;
        for (int k = 0; k < 3; ++k) {
            rgb[k] += pixel[k];
        }
    }
    ASSERT_GT(count, 500);
    for (int k = 0; k < 3; ++k) {
        rgb[k] /= count;
    }
    EXPECT_GT(rgb[1], 0.1) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
    EXPECT_GT(rgb[1], 5. * rgb[0]) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
    EXPECT_GT(rgb[1], 5. * rgb[2]) << "card colour " << rgb[0] << ", " << rgb[1] << ", " << rgb[2];
}

class USDShaderTweakImageCyclesTest
    : public CyclesShaderTestUtils::CyclesShaderTest {
protected:
    // The hand-authored scene, read through a USDShaderTweak on /Looks/Hand into a Cycles render.
    bool buildHandAuthoredGraph(NodePtr* tweak)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("hand.usda"));
        QString usda = QString::fromUtf8(kHandAuthored);
        usda.replace(QString::fromUtf8("FIXTURE"), QString::fromUtf8(CyclesShaderTestUtils::kPlaneFixture));
        usda.replace(QString::fromUtf8("HALVES"), QString::fromUtf8(kAlphaHalves));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(usda.toUtf8());
        file.close();

        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        *tweak = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        EXPECT_TRUE(read && *tweak && settings && _render);
        if (!read || !*tweak || !settings || !_render) {
            return false;
        }
        KnobChoicePtr renderer = getKnob<KnobChoice>(_render, kUSDRenderParamRenderer);
        if (!renderer || !selectEntry(renderer.get(), kRenderDelegateCyclesId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return false;
        }
        getKnob<KnobFile>(read, kUSDReadParamFile)->setValue(path.toStdString());
        getKnob<KnobString>(*tweak, kUSDShaderTweakParamMaterialPattern)->setValue(std::string("/Looks/Hand"));
        connectNodes(read, *tweak, kUSDShaderTweakInputScene, true);
        connectNodes(*tweak, settings, 0, true);
        connectNodes(settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(settings, CyclesShaderTestUtils::kCamera, _size, _size);
    }

    QTemporaryDir _dir;
};

// A hand-authored Cycles image_texture takes the Image input's URI, read raw, and Cycles renders
// the Constant's colour across the plane, where the file it replaced was clear on the left.
TEST_F(USDShaderTweakImageCyclesTest, AHandAuthoredCyclesImageTextureRendersTheSwappedImage)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    NodePtr tweak;
    ASSERT_TRUE(buildHandAuthoredGraph(&tweak));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    ASSERT_TRUE(setColour(constant, 0.25, 0.5, 0.75));
    connectNodes(constant, tweak, kUSDShaderTweakInputScene + 1, true);
    std::shared_ptr<USDShaderTweak> effect = std::dynamic_pointer_cast<USDShaderTweak>(tweak->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addImageSwap("Tex", "filename", 1);

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, tweak->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    EXPECT_FALSE(tweak->hasPersistentMessage()) << getWarning(tweak).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const std::string uri = text(stage, "/Looks/Hand/Tex", "filename");
    EXPECT_EQ(0u, uri.find(liveTexturePrefix(constant))) << uri;
    EXPECT_EQ("raw", text(stage, "/Looks/Hand/Tex", "colorspace"));
    EXPECT_EQ("channel_packed", text(stage, "/Looks/Hand/Tex", "alpha_type"));

    CyclesShaderTestUtils::CyclesRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    const float expected[3] = { 0.25f, 0.5f, 0.75f };
    for (int x : { 14, 34 }) {
        const float* pixel = CyclesShaderTestUtils::pixelAt(rendered, x, CyclesShaderTestUtils::kSize / 2);
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(expected[k], pixel[k], 0.05f) << "x " << x << " channel " << k;
        }
    }
}

// The builder authors a Cycles image_texture's filename as the string its manifest types it as. A
// swap onto it authors the Image input's URI as a string, with the manifest's settings, and records
// the live texture; colorspace, a string the manifest does not mark as an image file, is refused.
TEST_F(USDShaderTweakImageCyclesTest, ABuilderCyclesImageTextureTakesTheURIAsAString)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(CyclesShaderTestUtils::kPlaneFixture, CyclesShaderTestUtils::kPlane));
    NodePtr texture = shader("cycles_image_texture");
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(texture && emission);
    ASSERT_TRUE(setText(texture, "filename", std::string(kAlphaHalves)));
    ASSERT_TRUE(setText(texture, "colorspace", std::string("sRGB")));
    ASSERT_TRUE(connect(texture, "color", emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    NodePtr settings = _render->getInput(0);
    NodePtr assign = settings ? settings->getInput(0) : NodePtr();
    ASSERT_TRUE(assign != nullptr);
    ScenePayload assigned;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, assign->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &assigned, &error)) << error;
    const PXR_NS::UsdStageRefPtr assignedStage = SceneOps::compose(assigned);
    ASSERT_TRUE(assignedStage != nullptr);
    const PXR_NS::UsdPrim plane = assignedStage->GetPrimAtPath(PXR_NS::SdfPath(CyclesShaderTestUtils::kPlane));
    ASSERT_TRUE(plane.IsValid());
    const std::string material = PXR_NS::UsdShadeMaterialBindingAPI(plane).ComputeBoundMaterial().GetPath().GetString();
    ASSERT_FALSE(material.empty());
    const std::string shaderName = "cycles/" + texture->getScriptName();
    const std::string shaderPath = material + "/" + shaderName;
    const PXR_NS::UsdAttribute authored = assignedStage->GetPrimAtPath(PXR_NS::SdfPath(shaderPath)).GetAttribute(PXR_NS::TfToken("inputs:filename"));
    ASSERT_TRUE(authored.IsValid());
    ASSERT_EQ(PXR_NS::SdfValueTypeNames->String, authored.GetTypeName());
    EXPECT_TRUE(USDShaderTweak::acceptsImageSwap("cycles_image_texture", "string", "filename"));
    EXPECT_FALSE(USDShaderTweak::acceptsImageSwap("cycles_image_texture", "string", "colorspace"));

    NodePtr tweak = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(tweak && constant);
    ASSERT_TRUE(setColour(constant, 0.25, 0.5, 0.75));
    getKnob<KnobString>(tweak, kUSDShaderTweakParamMaterialPattern)->setValue(material);
    ASSERT_TRUE(tweak->connectInput(assign, kUSDShaderTweakInputScene));
    ASSERT_TRUE(tweak->connectInput(constant, kUSDShaderTweakInputScene + 1));
    std::shared_ptr<USDShaderTweak> effect = std::dynamic_pointer_cast<USDShaderTweak>(tweak->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addImageSwap(shaderName, "filename", 1);
    (void)effect->addImageSwap(shaderName, "colorspace", 1);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, tweak->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    const std::string warning = getWarning(tweak).toStdString();
    EXPECT_NE(std::string::npos, warning.find("inputs:colorspace is a string input, not a texture file")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("inputs:filename")) << warning;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdAttribute filename = stage->GetPrimAtPath(PXR_NS::SdfPath(shaderPath)).GetAttribute(PXR_NS::TfToken("inputs:filename"));
    ASSERT_TRUE(filename.IsValid());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->String, filename.GetTypeName());
    PXR_NS::VtValue value;
    ASSERT_TRUE(filename.Get(&value));
    ASSERT_TRUE(value.IsHolding<std::string>());
    const std::string uri = value.UncheckedGet<std::string>();
    EXPECT_EQ(0u, uri.find(liveTexturePrefix(constant))) << uri;
    EXPECT_EQ("raw", text(stage, shaderPath.c_str(), "colorspace"));
    EXPECT_EQ("channel_packed", text(stage, shaderPath.c_str(), "alpha_type"));

    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    ASSERT_EQ((std::size_t)1, sources.size());
    EXPECT_EQ(constant->getFullyQualifiedName(), sources[0].nodeName);
    EXPECT_EQ(uri, sources[0].getUri(1.));
}
