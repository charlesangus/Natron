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

#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/LayeredDocs/LayeredImageInput.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
std::string
fixture(const char* name)
{
    return std::string(NATRON_TESTS_FIXTURES_DIR "/layered/") + name;
}

std::vector<std::string>
idsOf(const std::vector<std::vector<std::string>>& paths)
{
    return LayeredDocs::sanitisedLayerIds(paths);
}

void
expectValidFileLayer(const std::string& id)
{
    std::string error;

    EXPECT_TRUE(LayerRegistry::validate(ImageLayerDesc(id, std::vector<std::string>({ "R", "G", "B", "A" })), true, &error)) << id << ": " << error;
}

const ImageLayerDesc*
findProduced(const std::list<ImageLayerDesc>& layers,
             const std::string& id)
{
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->getLayerID() == id) {
            return &*it;
        }
    }

    return NULL;
}

using Pixels = std::vector<std::vector<float>>;
using Kind = LayeredDocs::StackEntry::Kind;

const std::vector<float> kWhite = { 1.f, 1.f, 1.f, 1.f };
const std::vector<float> kRed = { 1.f, 0.f, 0.f, 1.f };
const std::vector<float> kGreen = { 0.f, 1.f, 0.f, 1.f };
const std::vector<float> kBlue = { 0.f, 0.f, 1.f, 1.f };
const std::vector<float> kClear = { 0.f, 0.f, 0.f, 0.f };

// A one-row document built in memory from float layers, flattened under `rule`.
class Stack {
public:
    Stack(LayeredDocs::FlattenRule rule,
          int width)
        : _document(std::make_shared<LayeredDocs::LayeredDocument>())
    {
        _document->width = width;
        _document->height = 1;
        _document->flattenRule = rule;
    }

    // A layer of `rgba`, premultiplied, over columns [x, x + width).
    LayeredDocs::StackEntry layer(int x,
                                  int width,
                                  const std::vector<float>& rgba,
                                  double opacity = 1.,
                                  bool clipping = false,
                                  bool visible = true)
    {
        LayeredDocs::Layer layer;
        layer.name = "L" + std::to_string(_document->layers.size());
        layer.blendMode = "normal";
        layer.opacity = opacity;
        layer.clipping = clipping;
        layer.visible = visible;
        layer.plane.x = x;
        layer.plane.width = width;
        layer.plane.height = 1;
        layer.plane.channels = { "R", "G", "B", "A" };
        layer.plane.type = OIIO::TypeDesc::FLOAT;
        layer.plane.load = [width, rgba](std::vector<unsigned char>* pixels, std::string*) {
            pixels->resize((std::size_t)width * 4 * sizeof(float));
            for (int i = 0; i < width; ++i) {
                std::memcpy(pixels->data() + (std::size_t)i * 4 * sizeof(float), rgba.data(), 4 * sizeof(float));
            }

            return true;
        };
        LayeredDocs::StackEntry entry;
        entry.kind = Kind::Layer;
        entry.index = (int)_document->layers.size();
        entry.clipping = clipping;
        _document->layers.push_back(layer);

        return entry;
    }

    LayeredDocs::StackEntry group(const std::vector<LayeredDocs::StackEntry>& children,
                                  bool passThrough,
                                  double opacity = 1.,
                                  bool clipping = false,
                                  bool visible = true)
    {
        LayeredDocs::LayerGroup group;
        group.name = "G" + std::to_string(_document->groups.size());
        group.blendMode = passThrough ? "pass" : "norm";
        group.passThrough = passThrough;
        group.opacity = opacity;
        group.clipping = clipping;
        group.visible = visible;
        group.children = children;
        LayeredDocs::StackEntry entry;
        entry.kind = Kind::Group;
        entry.index = (int)_document->groups.size();
        entry.clipping = clipping;
        _document->groups.push_back(group);

        return entry;
    }

    Pixels flatten(const std::vector<LayeredDocs::StackEntry>& root)
    {
        _document->root = root;
        std::string error;
        EXPECT_TRUE(_document->finalise(&error)) << error;
        EXPECT_TRUE(_document->flattened());
        EXPECT_EQ(OIIO::TypeDesc::FLOAT, _document->composite.type);
        const int width = _document->width;
        std::vector<float> values((std::size_t)width * 4);
        EXPECT_TRUE(_document->readRegion(0, 0, 0, width, 1, values.data(), &error)) << error;
        Pixels pixels;
        for (int x = 0; x < width; ++x) {
            pixels.push_back(std::vector<float>(values.begin() + x * 4, values.begin() + x * 4 + 4));
        }

        return pixels;
    }

private:
    std::shared_ptr<LayeredDocs::LayeredDocument> _document;
};

void
expectPixels(const Pixels& want,
             const Pixels& got)
{
    ASSERT_EQ(want.size(), got.size());
    for (std::size_t x = 0; x < want.size(); ++x) {
        for (std::size_t c = 0; c < 4; ++c) {
            EXPECT_NEAR(want[x][c], got[x][c], 1e-5f) << "pixel " << x << " channel " << c;
        }
    }
}

// The composite of `document` over its data window as premultiplied R, G, B, A floats.
std::vector<float>
compositeRgba(const LayeredDocs::LayeredDocument& document)
{
    const OIIO::ImageSpec spec = document.specOf(0);
    EXPECT_EQ(0, spec.x);
    EXPECT_EQ(0, spec.y);
    EXPECT_EQ(document.width, spec.width);
    EXPECT_EQ(document.height, spec.height);
    const std::size_t count = (std::size_t)spec.width * (std::size_t)spec.height;
    std::vector<unsigned char> stored(count * (std::size_t)spec.nchannels * spec.format.size());
    std::string error;
    EXPECT_TRUE(document.readRegion(0, 0, 0, spec.width, spec.height, stored.data(), &error)) << error;
    std::vector<float> values(count * (std::size_t)spec.nchannels);
    EXPECT_TRUE(LayeredDocs::convertValues(spec.format, stored.data(), OIIO::TypeDesc::FLOAT, values.data(), values.size()));
    std::vector<float> rgba(count * 4);
    LayeredDocs::toRgba(values.data(), count, spec.channelnames, rgba.data());

    return rgba;
}

std::shared_ptr<LayeredDocs::LayeredDocument>
readPsdFixture(const char* name)
{
    std::string error;
    std::shared_ptr<LayeredDocs::LayeredDocument> document = LayeredDocs::readPsd(fixture(name), &error);
    EXPECT_TRUE(bool(document)) << name << ": " << error;

    return document;
}
} // namespace

TEST(LayeredDocsLayerIds, NamesAreJoinedAcrossGroupsAndSanitised)
{
    const std::vector<std::string> ids = idsOf({ { "Fur", "Base Layer" }, { "a.b-c" }, { "Outer", "", "Inner" }, { "__x__" } });

    EXPECT_EQ(std::vector<std::string>({ "Fur_Base_Layer", "a_b_c", "Outer_Inner", "x" }), ids);
    for (const std::string& id : ids) {
        expectValidFileLayer(id);
    }
}

TEST(LayeredDocsLayerIds, CollisionsTakeTheFirstFreeSuffix)
{
    EXPECT_EQ(std::vector<std::string>({ "X", "X_2", "X_3" }), idsOf({ { "X" }, { "X" }, { "X" } }));
    EXPECT_EQ(std::vector<std::string>({ "a_b", "a_b_2" }), idsOf({ { "a b" }, { "a.b" } }));
    EXPECT_EQ(std::vector<std::string>({ "X_2", "X", "X_3" }), idsOf({ { "X_2" }, { "X" }, { "X" } }));
}

TEST(LayeredDocsLayerIds, ReservedAndEmptyNamesGetASuffixOrAName)
{
    const std::vector<std::string> ids = idsOf({ { "Color" }, { "rgba" }, { "Alpha" }, { "depth" }, { "" }, { "  " }, { "\xe5\xb1\x82" } });

    ASSERT_EQ(7u, ids.size());
    EXPECT_EQ("Color_2", ids[0]);
    EXPECT_EQ("rgba_2", ids[1]);
    EXPECT_EQ("Alpha_2", ids[2]);
    EXPECT_EQ("depth_2", ids[3]);
    EXPECT_EQ("layer", ids[4]);
    EXPECT_EQ("layer_2", ids[5]);
    EXPECT_EQ("layer_3", ids[6]);
    EXPECT_EQ(std::vector<std::string>({ "U" }), idsOf({ { "\xc3\x9c" } }));
    for (const std::string& id : ids) {
        expectValidFileLayer(id);
    }
}

class NativeReadLayeredDocsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        OiioReadSupport::clearHeaderCache();
        LayeredDocs::clearDocumentCache();
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createRead(const std::string& path)
    {
        CreateNodeArgs args(PLUGINID_NATRON_READ, getApp()->getProject());
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, PLUGIN_MAJOR_NATRON_READ, 0);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, 0, 1);
        args.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, path);
        NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(bool(node));
        EXPECT_TRUE(node && dynamic_cast<NativeRead*>(node->getEffectInstance().get()));
        if (node) {
            // The pixels are compared with the file's, so the Read does no colour conversion.
            fileInWorkingSpace(node);
        }

        return node;
    }

    std::list<ImageLayerDesc> producedLayers(const NodePtr& node)
    {
        EffectInstance::ComponentsNeededMap comps;
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime = 0.;
        int passThroughView = 0;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
        int passThroughInputNb = -1;

        node->getEffectInstance()->getComponentsNeededAndProduced_public(node->getHashValue(), 1., ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInputNb);

        return comps[-1];
    }

    // Renders `layer` over `window` and checks that every pixel inside `covered` is `inside` and
    // every other one is zero.
    void expectRendered(const NodePtr& node,
                        const ImageLayerDesc& layer,
                        const RectI& window,
                        const RectI& covered,
                        const std::vector<float>& inside)
    {
        SCOPED_TRACE(layer.getLayerID());
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, layer), &planes, &error)) << error;
        ASSERT_EQ(1u, planes.size());
        const std::size_t nComps = inside.size();
        ASSERT_EQ(nComps, planes[0].channels.size());
        ASSERT_EQ((std::size_t)window.width() * (std::size_t)window.height() * nComps, planes[0].pixels.size());

        std::size_t mismatches = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                const bool in = x >= covered.x1 && x < covered.x2 && y >= covered.y1 && y < covered.y2;
                for (std::size_t c = 0; c < nComps; ++c) {
                    const float got = planes[0].pixels[((std::size_t)(y - window.y1) * (std::size_t)window.width() + (std::size_t)(x - window.x1)) * nComps + c];
                    const float want = in ? inside[c] : 0.f;
                    if (std::abs(got - want) > 1e-6f && ++mismatches <= 5) {
                        ADD_FAILURE() << "pixel " << x << "," << y << " channel " << c << ": got " << got << ", want " << want;
                    }
                }
            }
        }
        EXPECT_EQ(0u, mismatches);
    }
};

TEST_F(NativeReadLayeredDocsTest, TheReadListsTheSanitisedLayersAndRendersEach)
{
    NodePtr node = createRead(fixture("nested.ora"));
    ASSERT_TRUE(bool(node));

    const std::list<ImageLayerDesc> produced = producedLayers(node);
    const std::vector<std::string> rgba = { "R", "G", "B", "A" };
    struct Expected {
        const char* id;
        RectI covered;
        std::vector<float> value;
    };
    // Natron's rows run upwards from the bottom of the 8x6 canvas.
    const Expected expected[] = {
        { "Background", RectI(0, 0, 8, 6), { 64.f / 255.f, 64.f / 255.f, 64.f / 255.f, 1.f } },
        { "Color_2", RectI(6, 0, 8, 2), { 1.f, 1.f, 0.f, 1.f } },
        { "Group_A_Deep_Leaf", RectI(1, 4, 2, 5), { 0.f, 0.f, 1.f, 1.f } },
        { "Group_A_Inner", RectI(2, 3, 4, 5), { 0.f, 1.f, 0.f, 1.f } },
        { "Top_Layer", RectI(2, 2, 6, 5), { 1.f, 0.f, 0.f, 1.f } },
    };
    for (const Expected& e : expected) {
        const ImageLayerDesc* layer = findProduced(produced, e.id);
        ASSERT_TRUE(layer != NULL) << e.id;
        EXPECT_EQ(rgba, layer->getChannels()) << e.id;
        expectRendered(node, *layer, RectI(0, 0, 8, 6), e.covered, e.value);
    }

    expectRendered(node, ImageLayerDesc::getRGBAComponents(), RectI(0, 0, 8, 6), RectI(0, 0, 8, 6), { 10.f / 255.f, 20.f / 255.f, 30.f / 255.f, 1.f });
}

TEST_F(NativeReadLayeredDocsTest, AGrayCompositeFillsRgb)
{
    NodePtr node = createRead(fixture("gray16.ora"));
    ASSERT_TRUE(bool(node));

    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 4, 2), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ(4u, planes[0].channels.size());
    ASSERT_EQ(4u * 2u * 4u, planes[0].pixels.size());
    const float value = (float)0x8000 / 65535.f;
    for (std::size_t p = 0; p < 4 * 2; ++p) {
        for (std::size_t c = 0; c < 3; ++c) {
            EXPECT_NEAR(value, planes[0].pixels[p * 4 + c], 1e-6f) << p << " channel " << c;
        }
    }

    const ImageLayerDesc* shade = findProduced(producedLayers(node), "Shade");
    ASSERT_TRUE(shade != NULL);
    const float shadeValue = (float)0x4000 / 65535.f;
    expectRendered(node, *shade, RectI(0, 0, 4, 2), RectI(0, 0, 4, 2), { shadeValue, shadeValue, shadeValue, 1.f });
}

TEST_F(NativeReadLayeredDocsTest, LayerMetadataReachesANodeBehindADot)
{
    NodePtr read = createRead(fixture("nested.ora"));
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(read && dot && grade);

    connectNodes(read, dot, 0, true);
    connectNodes(dot, grade, 0, true);

    NativeEffectBase* gradeEffect = dynamic_cast<NativeEffectBase*>(grade->getEffectInstance().get());
    ASSERT_TRUE(gradeEffect != NULL);
    const ImageMetadata metadata = gradeEffect->getOutputMetadata(1., ViewIdx(0));

    EXPECT_EQ(std::optional<std::string>("svg:multiply"), metadata.getString("layered/Top_Layer/blendMode"));
    EXPECT_EQ(std::optional<double>(0.5), metadata.getDouble("layered/Top_Layer/opacity"));
    EXPECT_EQ(std::optional<int>(1), metadata.getInt("layered/Top_Layer/visible"));
    EXPECT_EQ(std::optional<int>(0), metadata.getInt("layered/Top_Layer/clipping"));
    EXPECT_EQ(std::optional<std::string>("Group A/Deep"), metadata.getString("layered/Group_A_Deep_Leaf/group"));
    EXPECT_EQ(std::optional<std::string>("stored"), metadata.getString("layered/composite"));
}

TEST_F(NativeReadLayeredDocsTest, ALayerIsConvertedFromTheInputSpaceLikeTheComposite)
{
    const std::string input = "sRGB Encoded Rec.709 (sRGB)";
    NodePtr node = createRead(fixture("flatten.ora"));
    ASSERT_TRUE(bool(node));
    setFileColorspace(node, input);

    Project& project = *getApp()->getProject();
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking;
    std::string error;
    ASSERT_TRUE(IoColorSpace::toWorkingProcessor(project, input, project.getWorkingColorSpace(), std::vector<std::pair<std::string, std::string>>(), &toWorking, &error)) << error;
    ASSERT_TRUE(bool(toWorking));
    const auto converted = [&](std::vector<float> pixel) {
        std::string conversionError;
        EXPECT_TRUE(IoColorSpace::convertRow(*toWorking, pixel.data(), 1, (int)pixel.size(), &conversionError)) << conversionError;

        return pixel;
    };

    const std::vector<float> blue = converted({ 0.f, 0.f, 1.f, 1.f });
    ASSERT_NE(0.f, blue[0]);
    const std::vector<float> halfRed = converted({ 128.f / 255.f, 0.f, 0.f, 128.f / 255.f });
    EXPECT_EQ(128.f / 255.f, halfRed[3]);

    const std::list<ImageLayerDesc> produced = producedLayers(node);
    const ImageLayerDesc* background = findProduced(produced, "Background");
    const ImageLayerDesc* hidden = findProduced(produced, "Hidden");
    const ImageLayerDesc* top = findProduced(produced, "Top");
    ASSERT_TRUE(background != NULL);
    ASSERT_TRUE(hidden != NULL);
    ASSERT_TRUE(top != NULL);
    expectRendered(node, *background, RectI(0, 0, 4, 4), RectI(0, 0, 4, 4), blue);
    expectRendered(node, *hidden, RectI(0, 0, 4, 4), RectI(0, 0, 4, 4), converted({ 1.f, 1.f, 1.f, 1.f }));
    expectRendered(node, *top, RectI(0, 0, 4, 4), RectI(1, 1, 3, 3), halfRed);

    // The flattened composite is the Background alone outside the Top layer's 2x2.
    std::vector<RenderedPlane> composite;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 4, 4), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &composite, &error)) << error;
    ASSERT_EQ(1u, composite.size());
    ASSERT_EQ(4u * 4u * 4u, composite[0].pixels.size());
    const int corners[4][2] = { { 0, 0 }, { 3, 0 }, { 0, 3 }, { 3, 3 } };
    for (const auto& corner : corners) {
        const std::size_t pixel = (std::size_t)corner[1] * 4u + (std::size_t)corner[0];
        for (std::size_t c = 0; c < 4; ++c) {
            EXPECT_NEAR(blue[c], composite[0].pixels[pixel * 4u + c], 1e-6f) << corner[0] << "," << corner[1] << " channel " << c;
        }
    }
}

TEST(LayeredDocsPsdTree, AClippedLayerKeepsItsFlagInTheTree)
{
    const std::shared_ptr<LayeredDocs::LayeredDocument> document = readPsdFixture("app-saved/clip-run.psd");
    ASSERT_TRUE(bool(document));
    EXPECT_TRUE(document->flattenRule == LayeredDocs::FlattenRule::BaseClipping);
    EXPECT_TRUE(document->groups.empty());

    const char* const names[] = { "bg", "base", "clip" };
    ASSERT_EQ(3u, document->layers.size());
    ASSERT_EQ(3u, document->root.size());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(names[i], document->layers[i].name);
        EXPECT_EQ(i == 2, document->layers[i].clipping) << names[i];
        EXPECT_TRUE(document->root[i].kind == Kind::Layer) << names[i];
        EXPECT_EQ((int)i, document->root[i].index);
        EXPECT_EQ(i == 2, document->root[i].clipping) << names[i];
    }
}

TEST(LayeredDocsPsdTree, AGroupIsPassThroughByItsSectionBlendMode)
{
    const std::shared_ptr<LayeredDocs::LayeredDocument> document = readPsdFixture("app-saved/pass-through-group.psd");
    ASSERT_TRUE(bool(document));

    ASSERT_EQ(3u, document->layers.size());
    ASSERT_EQ(1u, document->groups.size());
    const LayeredDocs::LayerGroup& group = document->groups[0];
    EXPECT_EQ(0u, group.name.rfind("Group 1 PT", 0)) << group.name;
    EXPECT_EQ("pass", group.blendMode);
    EXPECT_TRUE(group.passThrough);
    EXPECT_TRUE(group.visible);
    EXPECT_EQ(1., group.opacity);

    ASSERT_EQ(2u, document->root.size());
    EXPECT_TRUE(document->root[0].kind == Kind::Layer && document->root[0].index == 0);
    EXPECT_TRUE(document->root[1].kind == Kind::Group && document->root[1].index == 0);
    ASSERT_EQ(2u, group.children.size());
    EXPECT_TRUE(group.children[0].kind == Kind::Layer && group.children[0].index == 1);
    EXPECT_TRUE(group.children[1].kind == Kind::Layer && group.children[1].index == 2);
}

TEST(LayeredDocsPsdTree, NestedGroupsWithANormalSectionBlendModeAreIsolated)
{
    const std::shared_ptr<LayeredDocs::LayeredDocument> document = readPsdFixture("app-saved/nested-groups.psd");
    ASSERT_TRUE(bool(document));

    ASSERT_EQ(2u, document->layers.size());
    ASSERT_EQ(10u, document->groups.size());
    ASSERT_EQ(2u, document->root.size());
    EXPECT_TRUE(document->root[0].kind == Kind::Layer && document->root[0].index == 0);
    EXPECT_TRUE(document->root[1].kind == Kind::Group && document->root[1].index == 0);
    for (std::size_t g = 0; g < 10; ++g) {
        const LayeredDocs::LayerGroup& group = document->groups[g];
        SCOPED_TRACE(group.name);
        EXPECT_EQ("Folder" + std::to_string(g + 1), group.name);
        EXPECT_EQ("norm", group.blendMode);
        EXPECT_FALSE(group.passThrough);
        ASSERT_EQ(1u, group.children.size());
        if (g < 9) {
            EXPECT_TRUE(group.children[0].kind == Kind::Group && group.children[0].index == (int)g + 1);
        } else {
            EXPECT_TRUE(group.children[0].kind == Kind::Layer && group.children[0].index == 1);
        }
    }
}

// Every document in app-saved/ is flattened from its copy in app-saved/stripped/ and compared with
// the composite its application stored, so a document added there is tested with no code change.
TEST(LayeredDocsFlatten, EveryAppSavedCompositeMatchesTheFlattenedLayers)
{
    const QString directory = QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/layered/app-saved");
    const QStringList names = QDir(directory).entryList(QStringList() << QString::fromUtf8("*.psd") << QString::fromUtf8("*.psb"), QDir::Files, QDir::Name);
    EXPECT_LE(3, names.size());

    for (const QString& name : names) {
        SCOPED_TRACE(name.toStdString());
        const std::string path = (directory + QString::fromUtf8("/") + name).toStdString();
        const std::string strippedPath = (directory + QString::fromUtf8("/stripped/") + name).toStdString();
        ASSERT_TRUE(QFileInfo(QString::fromStdString(strippedPath)).isFile()) << strippedPath << " is missing: run make-stripped-fixtures.py";

        std::string error;
        const std::shared_ptr<LayeredDocs::LayeredDocument> stored = LayeredDocs::readPsd(path, &error);
        ASSERT_TRUE(bool(stored)) << error;
        const std::shared_ptr<LayeredDocs::LayeredDocument> flattened = LayeredDocs::readPsd(strippedPath, &error);
        ASSERT_TRUE(bool(flattened)) << error;
        ASSERT_FALSE(stored->flattened());
        ASSERT_TRUE(flattened->flattened());
        EXPECT_LE(stored->width, 256);
        EXPECT_LE(stored->height, 256);

        const std::vector<float> want = compositeRgba(*stored);
        const std::vector<float> got = compositeRgba(*flattened);
        ASSERT_EQ(want.size(), got.size());
        std::size_t mismatches = 0;
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (std::abs(want[i] - got[i]) > 1.f / 255.f + 1e-5f && ++mismatches <= 5) {
                const std::size_t pixel = i / 4;
                ADD_FAILURE() << "pixel " << pixel % (std::size_t)stored->width << "," << pixel / (std::size_t)stored->width << " channel " << i % 4 << ": flattened " << got[i] << ", stored " << want[i];
            }
        }
        EXPECT_EQ(0u, mismatches);
    }
}

TEST(LayeredDocsFlatten, BaseClippingAppliesGroupOpacityOnceOverOverlappingChildren)
{
    for (const bool passThrough : { false, true }) {
        SCOPED_TRACE(passThrough ? "pass-through" : "isolated");
        Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
        const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
        const LayeredDocs::StackEntry halfRed = stack.layer(0, 2, { 0.5f, 0.f, 0.f, 0.5f });
        const LayeredDocs::StackEntry halfGreen = stack.layer(1, 1, { 0.f, 0.5f, 0.f, 0.5f });
        const LayeredDocs::StackEntry group = stack.group({ halfRed, halfGreen }, passThrough, 0.5);

        expectPixels({ { 1.f, 0.75f, 0.75f, 1.f }, { 0.75f, 0.875f, 0.625f, 1.f } }, stack.flatten({ white, group }));
    }
}

TEST(LayeredDocsFlatten, BaseClippingDrawsARunOntoItsBaseWhoseOpacityScalesThemTogether)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry base = stack.layer(0, 1, kRed, 0.7);
    const LayeredDocs::StackEntry green = stack.layer(0, 2, kGreen, 1., true);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 0.5, true);

    expectPixels({ { 0.3f, 0.65f, 0.65f, 1.f }, kWhite }, stack.flatten({ white, base, green, blue }));
}

TEST(LayeredDocsFlatten, BaseClippingHidesTheRunOfAHiddenBase)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry base = stack.layer(0, 2, kRed, 1., false, false);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 1., true);

    expectPixels({ kWhite, kWhite }, stack.flatten({ white, base, blue }));
}

TEST(LayeredDocsFlatten, BaseClippingHidesTheRunOfABaseWithNoPixels)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry empty = stack.layer(0, 0, kRed);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 1., true);
    LayeredDocs::StackEntry text;
    const LayeredDocs::StackEntry green = stack.layer(0, 2, kGreen, 1., true);

    expectPixels({ kWhite, kWhite }, stack.flatten({ white, empty, blue, text, green }));
}

TEST(LayeredDocsFlatten, BaseClippingInsideAnIsolatedGroupUsesTheGroupsOwnBase)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry base = stack.layer(0, 1, kRed);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 0.6, true);
    const LayeredDocs::StackEntry group = stack.group({ base, blue }, false);

    expectPixels({ { 0.4f, 0.f, 0.6f, 1.f }, kWhite }, stack.flatten({ white, group }));
}

TEST(LayeredDocsFlatten, BaseClippingOntoAGroupClipsToTheGroupsOwnResult)
{
    for (const bool passThrough : { false, true }) {
        SCOPED_TRACE(passThrough ? "pass-through" : "isolated");
        Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
        const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
        const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
        const LayeredDocs::StackEntry group = stack.group({ red }, passThrough);
        const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 1., true);

        expectPixels({ kBlue, kWhite }, stack.flatten({ white, group, blue }));
    }
}

TEST(LayeredDocsFlatten, BaseClippingNeverClipsAGroup)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue);
    const LayeredDocs::StackEntry group = stack.group({ blue }, false, 1., true);

    expectPixels({ kBlue, kBlue }, stack.flatten({ white, red, group }));
}

TEST(LayeredDocsFlatten, BaseClippingDrawsNothingForARunWithNoBaseBelowItInItsGroup)
{
    Stack stack(LayeredDocs::FlattenRule::BaseClipping, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 1., true);
    const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
    const LayeredDocs::StackEntry group = stack.group({ blue, red }, false);

    expectPixels({ kRed, kWhite }, stack.flatten({ white, group }));
    Stack bottom(LayeredDocs::FlattenRule::BaseClipping, 1);
    const LayeredDocs::StackEntry clipped = bottom.layer(0, 1, kGreen, 1., true);
    expectPixels({ kClear }, bottom.flatten({ clipped }));
}

TEST(LayeredDocsFlatten, InheritAlphaClipsToEverythingBelowAndIgnoresHiddenLayers)
{
    Stack stack(LayeredDocs::FlattenRule::InheritAlpha, 3);
    const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
    const LayeredDocs::StackEntry green = stack.layer(1, 1, kGreen);
    const LayeredDocs::StackEntry hidden = stack.layer(2, 1, kWhite, 1., false, false);
    const LayeredDocs::StackEntry blue = stack.layer(0, 3, kBlue, 153. / 255., true);

    expectPixels({ { 0.4f, 0.f, 0.6f, 1.f }, { 0.f, 0.4f, 0.6f, 1.f }, kClear }, stack.flatten({ red, green, hidden, blue }));
}

TEST(LayeredDocsFlatten, InheritAlphaPassThroughOpacityMultipliesIntoEachChildInEightBits)
{
    Stack stack(LayeredDocs::FlattenRule::InheritAlpha, 2);
    const LayeredDocs::StackEntry white = stack.layer(0, 2, kWhite);
    const LayeredDocs::StackEntry red = stack.layer(0, 2, kRed, 200. / 255.);
    const LayeredDocs::StackEntry green = stack.layer(1, 1, kGreen);
    const LayeredDocs::StackEntry group = stack.group({ red, green }, true, 128. / 255.);

    // Red at 200 * 128 / 255 = 100, truncated, then green at 128.
    expectPixels({ { 1.f, 0.60784314f, 0.60784314f, 1.f }, { 0.49803922f, 0.80469050f, 0.30272972f, 1.f } }, stack.flatten({ white, group }));
}

TEST(LayeredDocsFlatten, InheritAlphaInAPassThroughGroupSeesLayersBelowTheGroup)
{
    for (const bool passThrough : { false, true }) {
        SCOPED_TRACE(passThrough ? "pass-through" : "isolated");
        Stack stack(LayeredDocs::FlattenRule::InheritAlpha, 2);
        const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
        const LayeredDocs::StackEntry blue = stack.layer(0, 2, kBlue, 1., true);
        const LayeredDocs::StackEntry group = stack.group({ blue }, passThrough);

        expectPixels({ passThrough ? kBlue : kRed, kClear }, stack.flatten({ red, group }));
    }
}

TEST(LayeredDocsFlatten, InheritAlphaOnAGroupClipsItsResult)
{
    for (const bool passThrough : { false, true }) {
        SCOPED_TRACE(passThrough ? "pass-through" : "isolated");
        Stack stack(LayeredDocs::FlattenRule::InheritAlpha, 2);
        const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
        const LayeredDocs::StackEntry green = stack.layer(0, 2, kGreen);
        const LayeredDocs::StackEntry group = stack.group({ green }, passThrough, 1., true);

        expectPixels({ kGreen, kClear }, stack.flatten({ red, group }));
    }
}

TEST(LayeredDocsFlatten, InheritAlphaHidesTheChildrenOfAHiddenPassThroughGroup)
{
    Stack stack(LayeredDocs::FlattenRule::InheritAlpha, 1);
    const LayeredDocs::StackEntry red = stack.layer(0, 1, kRed);
    const LayeredDocs::StackEntry green = stack.layer(0, 1, kGreen);
    const LayeredDocs::StackEntry group = stack.group({ green }, true, 1., false, false);

    expectPixels({ kRed }, stack.flatten({ red, group }));
}
