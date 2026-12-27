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

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "OcioNodeTestSupport.h"
#include "RenderBothWays.h"

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelDownloader.h"
#include "Engine/Ai/ModelKnob.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/OCIO/ModelColourspace.h"
#include "Engine/Nodes/Transform/NeuralUpscale.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING
using namespace OcioNodeTest;

namespace {

// Written by tools/ai/make-test-dtmodel.py: the networks upscale2-nearest and upscale4-nearest,
// which repeat each pixel 2 or 4 times along each axis, as ncnn and as ONNX. On the CPU the nodes
// run the ONNX package, with OpenVINO.
const char* const kFixturePackage = "test-upscale";
const char* const kFixtureSha256 = "93eed359a144fbf0683bbf21244fb21f2df92671ddcf5f1d9bcb9647f7f22662";
const int kFixtureSize = 1150;
const char* const kOnnxPackage = "test-upscale-onnx";
const char* const kOnnxSha256 = "3d403a168813063c68c6a0a9f6769438aed38df78eac259c7cddcdfe319f234a";
const int kOnnxSize = 1139;
const char* const kModel2x = "test-upscale-x2";
const char* const kModel4x = "test-upscale-x4";

// The models the gated cases run, from the built-in manifest.
const char* const kRealModel2x = "upscale-realplksr-x2";

QJsonObject
fixtureEntry(const char* id,
             const char* name,
             const char* task,
             const char* stem)
{
    return QJsonObject {
        { QStringLiteral("id"), QString::fromLatin1(id) },
        { QStringLiteral("task"), QString::fromLatin1(task) },
        { QStringLiteral("name"), QString::fromLatin1(name) },
        { QStringLiteral("packages"),
          QJsonObject {
              { QStringLiteral("onnx"),
                QJsonObject {
                    { QStringLiteral("package"), QString::fromLatin1(kOnnxPackage) },
                    { QStringLiteral("files"), QJsonArray { QString::fromLatin1(stem) + QStringLiteral(".onnx") } },
                    { QStringLiteral("url"), QUrl::fromLocalFile(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/ai/upscale-onnx.dtmodel")).toString() },
                    { QStringLiteral("sha256"), QString::fromLatin1(kOnnxSha256) },
                    { QStringLiteral("size"), kOnnxSize },
                } },
              { QStringLiteral("ncnn"),
                QJsonObject {
                    { QStringLiteral("package"), QString::fromLatin1(kFixturePackage) },
                    { QStringLiteral("files"), QJsonArray { QString::fromLatin1(stem) + QStringLiteral(".ncnn.param"), QString::fromLatin1(stem) + QStringLiteral(".ncnn.bin") } },
                    { QStringLiteral("url"), QUrl::fromLocalFile(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/ai/upscale.dtmodel")).toString() },
                    { QStringLiteral("sha256"), QString::fromLatin1(kFixtureSha256) },
                    { QStringLiteral("size"), kFixtureSize },
                } },
          } },
        { QStringLiteral("weightsLicence"), QStringLiteral("MIT") },
        { QStringLiteral("trainingDataLicence"), QStringLiteral("none") },
        { QStringLiteral("osaid"), QStringLiteral("Open Source AI") },
        { QStringLiteral("cardUrl"), QStringLiteral("https://example.invalid/card") },
    };
}

// This gtest has no GTEST_SKIP: a skipped case prints why, records it in the XML report and passes.
void
reportSkip(const std::string& reason)
{
    std::cerr << "SKIPPED: " << ::testing::UnitTest::GetInstance()->current_test_info()->name() << ": " << reason << std::endl;
    ::testing::Test::RecordProperty("skipped", reason);
}

int
floorDiv(int a,
         int b)
{
    return (int)std::floor((double)a / b);
}

} // namespace

class NativeNeuralUpscaleTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setConfig(getApp(), kStudioURI);

        ASSERT_TRUE(_models.isValid());
        const QJsonArray models { fixtureEntry(kModel2x, "Nearest 2x", "upscale-2x", "model_x2"),
                                  fixtureEntry(kModel4x, "Nearest 4x", "upscale-4x", "model_x4") };
        const QJsonObject root { { QStringLiteral("schema"), 3 }, { QStringLiteral("models"), models } };
        _downloader.reset(new ModelDownloader(std::make_shared<const ModelRegistry>(QJsonDocument(root).toJson().toStdString(),
                                                                                    _models.path().toStdString())));
        NeuralUpscale::downloaderForTesting() = _downloader.get();

        SettingsPtr settings = appPTR->getCurrentSettings();
        settings->getKnobByNameAndType<KnobChoice>("AIDevice")->setValueFromID("cpu", 0);
        settings->getKnobByNameAndType<KnobBool>("AIEnabled")->setValue(true);
    }

    virtual void TearDown() OVERRIDE
    {
        // The nodes refer to the downloaders, so they go first.
        getApp()->getProject()->reset(false, true);
        NeuralUpscale::downloaderForTesting() = nullptr;
        _downloader.reset();
        _realDownloader.reset();
        SettingsPtr settings = appPTR->getCurrentSettings();
        settings->getKnobByNameAndType<KnobBool>("AIEnabled")->setValue(false);
        settings->getKnobByNameAndType<KnobChoice>("AIDevice")->setValueFromID("auto", 0);
        BaseTest::TearDown();
    }

    ParityPair makePair()
    {
        ParityPair pair = makeParityPair(getApp(), PLUGINID_NATRON_NEURALUPSCALE, PLUGIN_MAJOR_NATRON_NEURALUPSCALE);

        EXPECT_TRUE(bool(pair.native));
        EXPECT_TRUE(pair.native && effectOf(pair.native));
        // The expectations resample the source under Stretch, which the node reads under Input.
        setBlackOutside(pair.source, false);

        return pair;
    }

    // Installs the fixture package, which both models share. Returns why inference cannot run,
    // or an empty string.
    std::string install()
    {
        std::string error;
        if (!_downloader->download(kModel2x, &error)) {
            ADD_FAILURE() << error;

            return error;
        }

        return cpuUnavailable();
    }

    static std::string cpuUnavailable()
    {
        return unavailable(InferenceBackend::openvino());
    }

    static std::string unavailable(const std::shared_ptr<const InferenceBackend>& backend)
    {
        return backend->available() ? std::string() : "AI inference is unavailable: " + backend->unavailableReason();
    }

    /**
     * @brief Makes the next node use the built-in manifest over NATRON_TEST_AI_MODELS_DIR, or the
     * default models directory. Returns why the real 2x model cannot run, or an empty string.
     **/
    std::string useRealModels()
    {
        const char* env = std::getenv("NATRON_TEST_AI_MODELS_DIR");
        const std::string dir = (env && *env) ? std::string(env) : ModelRegistry::defaultModelsDirectory();
        std::shared_ptr<const ModelRegistry> registry = std::make_shared<const ModelRegistry>(ModelRegistry::builtinManifest(), dir);
        if (registry->resolve(kRealModel2x).status != AiModelStatus::eInstalled) {
            return std::string(kRealModel2x) + " is not installed in " + dir + " (set NATRON_TEST_AI_MODELS_DIR to the models directory)";
        }
        const std::string cpu = cpuUnavailable();
        if (!cpu.empty()) {
            return cpu;
        }
        _realDownloader.reset(new ModelDownloader(registry));
        NeuralUpscale::downloaderForTesting() = _realDownloader.get();

        return std::string();
    }

    static NeuralUpscale* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NeuralUpscale*>(node->getEffectInstance().get()) : nullptr;
    }

    static std::string errorOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return (type == eMessageTypeError) ? message.toStdString() : std::string();
    }

    static std::string choiceId(const NodePtr& node,
                                const char* name)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;

        return knob ? knob->getActiveEntry().id : std::string();
    }

    static void processChannels(const NodePtr& node,
                                const std::vector<std::string>& channels)
    {
        KnobChannelSetPtr knob = std::dynamic_pointer_cast<KnobChannelSet>(node->getKnobByName(kNodeParamChannelSet));
        ASSERT_TRUE(bool(knob));
        knob->setChannels(0, channels);
    }

    // The RGBA plane of node over window at mipmapLevel.
    static bool renderRGBA(const NodePtr& node,
                           unsigned mipmapLevel,
                           const RectI& window,
                           RenderedPlane* plane)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()),
                                               &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }

    static RectD regionOfDefinition(const NodePtr& node,
                                    unsigned mipmapLevel)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        EXPECT_NE(eStatusFailed, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod, &isProjectFormat));

        return rod;
    }

    static RectI scaled(const RectI& r,
                        int f)
    {
        return RectI(r.x1 * f, r.y1 * f, r.x2 * f, r.y2 * f);
    }

    /**
     * @brief Puts the RGB of every pixel of plane into the model's space and back as node does,
     * clamp included: what a model that returns its input gives.
     **/
    static void roundTrip(const NodePtr& node,
                          RenderedPlane* plane)
    {
        NeuralUpscale* effect = effectOf(node);
        ASSERT_TRUE(effect != nullptr);
        const ModelColourspaceKnobs::Conversion conversion = effect->colourspaceKnobs().conversion(kTime);
        ASSERT_EQ(std::string(), conversion.error);
        const std::size_t nComps = plane->channels.size();
        ASSERT_GE(nComps, 3u);
        for (std::size_t i = 0; i + nComps <= plane->pixels.size(); i += nComps) {
            float rgb[3] = { plane->pixels[i], plane->pixels[i + 1], plane->pixels[i + 2] };
            ModelColourspaceKnobs::toModel(conversion, rgb, 1);
            ModelColourspaceKnobs::apply(conversion.fromModel, rgb, 1);
            std::copy(rgb, rgb + 3, &plane->pixels[i]);
        }
    }

    /**
     * @brief A NeuralUpscale of a 16x16 Constant of rgb whose edges stretch, so every output
     * pixel is rgb through the model.
     **/
    NodePtr makeConstantUpscale(const float rgb[3])
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_NEURALUPSCALE), PLUGIN_MAJOR_NATRON_NEURALUPSCALE);
        if (!constant || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { 0., 0. }));
        EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { 16., 16. }));
        setBlackOutside(constant, false);
        EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, { rgb[0], rgb[1], rgb[2], 1. }));
        connectNodes(constant, node, kNeuralUpscaleInputSource, true);

        return node;
    }

    // The RGB at the middle of node's 2x enlargement of makeConstantUpscale()'s 16x16 Constant.
    static bool renderConstantUpscale(const NodePtr& node,
                                      float rgb[3])
    {
        const RectI window(12, 12, 20, 20);
        RenderedPlane out;
        if (!renderRGBA(node, 0, window, &out)) {
            return false;
        }
        for (int c = 0; c < 3; ++c) {
            rgb[c] = planeValue(out, 16, 16, c);
            for (int y = window.y1; y < window.y2; ++y) {
                for (int x = window.x1; x < window.x2; ++x) {
                    EXPECT_TRUE(matches(rgb[c], planeValue(out, x, y, c), 1e-5)) << x << "," << y << " c=" << c << ": " << planeValue(out, x, y, c) << " vs " << rgb[c];
                }
            }
        }

        return true;
    }

    /**
     * @brief Upscales a Constant of each colour with the nearest-neighbour model, whose output is
     * its input and whose cubic enlargement is the colour itself. Each must come back finite and
     * within its tolerance (relative above 1), and what reached the model must lie within 0 to 1.
     **/
    struct UpscaledColour {
        const char* what;
        float rgb[3];
        double tolerance;
    };

    void expectColoursComeBack(const std::vector<UpscaledColour>& colours)
    {
        for (const UpscaledColour& colour : colours) {
            NodePtr node = makeConstantUpscale(colour.rgb);
            ASSERT_TRUE(bool(node)) << colour.what;
            float out[3];
            ASSERT_TRUE(renderConstantUpscale(node, out)) << colour.what;
            EXPECT_EQ(std::string(), errorOf(node)) << colour.what;
            for (int c = 0; c < 3; ++c) {
                EXPECT_TRUE(std::isfinite(out[c]) && matches(colour.rgb[c], out[c], colour.tolerance))
                    << colour.what << " c=" << c << ": " << out[c] << " for " << colour.rgb[c];
            }

            // The tone map's forward transform undoes its inverse within display light, so it
            // takes the output back to what the model returned, which is what it was given.
            const ModelColourspaceKnobs::Conversion conversion = effectOf(node)->colourspaceKnobs().conversion(kTime);
            ASSERT_EQ(std::string(), conversion.error) << colour.what;
            EXPECT_TRUE(conversion.clamp) << colour.what;
            float model[3] = { out[0], out[1], out[2] };
            ModelColourspaceKnobs::apply(conversion.toModel, model, 1);
            for (int c = 0; c < 3; ++c) {
                EXPECT_TRUE((model[c] >= -1e-4f) && (model[c] <= 1.f + 1e-4f)) << colour.what << " c=" << c << ": the model was given " << model[c];
            }
            getApp()->getProject()->clearNodesBlocking();
        }
    }

    // Checks that every RGB pixel of node at mipmapLevel repeats the Source's pixel under it, as
    // it comes back from the model's space.
    void expectNearest(const ParityPair& pair,
                       int f,
                       unsigned mipmapLevel,
                       const std::string& what)
    {
        const RectI sourceWindow = paritySourceWindow(pair.source, kTime, mipmapLevel);
        RenderedPlane source;
        ASSERT_TRUE(renderRGBA(pair.source, mipmapLevel, sourceWindow, &source)) << what;
        ASSERT_NO_FATAL_FAILURE(roundTrip(pair.native, &source)) << what;
        const RectI window = scaled(sourceWindow, f);
        RenderedPlane out;
        ASSERT_TRUE(renderRGBA(pair.native, mipmapLevel, window, &out)) << what;
        EXPECT_EQ(window, out.window) << what;
        ASSERT_EQ(4u, out.channels.size()) << what;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const float expected = planeValue(source, floorDiv(x, f), floorDiv(y, f), c);
                    ASSERT_TRUE(matches(expected, planeValue(out, x, y, c), 1e-4))
                        << what << " " << x << "," << y << " c=" << c << ": expected " << expected << ", got " << planeValue(out, x, y, c);
                }
            }
        }
        EXPECT_EQ(std::string(), errorOf(pair.native)) << what;
    }

    // Upscales the whole Source with model id from the models folder of the user running the tests
    // (NATRON_TEST_AI_MODELS_DIR overrides it), under the AI Device choice device, once in a
    // single tile and once in tileSize-pixel tiles. Every value must be finite and within twice
    // the Source's largest magnitude, and each 8x8 block of Source pixels must keep, enlarged, the
    // mean of its cubic enlargement: a tile misplaced, cropped or blended at the wrong scale, or a
    // channel or level gone wrong, moves those means far more than a model's sharpening does.
    // Under Vulkan the model must run with ncnn on the first Vulkan device, without falling back.
    void expectRealUpscaleFollowsCubic(const char* id,
                                       const char* device,
                                       int tileSize)
    {
        const char* env = std::getenv("NATRON_TEST_AI_MODELS_DIR");
        const std::string dir = (env && *env) ? std::string(env) : ModelRegistry::defaultModelsDirectory();
        const std::shared_ptr<const ModelRegistry> registry = std::make_shared<const ModelRegistry>(ModelRegistry::builtinManifest(), dir);
        const AiModelEntry* entry = registry->find(id);
        ASSERT_TRUE(entry != nullptr) << id;
        if (registry->resolve(id).status != AiModelStatus::eInstalled) {
            reportSkip(std::string(id) + " is not installed in " + dir + " (set NATRON_TEST_AI_MODELS_DIR to the models directory)");

            return;
        }
        const std::string cpu = cpuUnavailable();
        if (!cpu.empty()) {
            reportSkip(cpu);

            return;
        }
        const bool vulkan = (std::string(device) == "vulkan");
        if (vulkan) {
            if (!AiTest::haveVulkan()) {
                reportSkip("no Vulkan device");

                return;
            }
            SettingsPtr settings = appPTR->getCurrentSettings();
            settings->getKnobByNameAndType<KnobChoice>("AIDevice")->setValueFromID("vulkan", 0);
            settings->getKnobByNameAndType<KnobInt>("AIGpuIndex")->setValue(0);
            ASSERT_EQ(AiModelFormat::eNcnn, InferenceSession::formatFor(*entry)) << id;
        }
        _realDownloader.reset(new ModelDownloader(registry));
        NeuralUpscale::downloaderForTesting() = _realDownloader.get();

        ParityPair pair = makePair();
        ASSERT_TRUE(bool(pair.native));
        const bool fourTimes = (entry->task == AiModelTask::eUpscale4x);
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, fourTimes ? kNeuralUpscaleParamScale4x : kNeuralUpscaleParamScale2x));
        ASSERT_TRUE(setKnobValue(pair.native, "model", id));
        const int f = effectOf(pair.native)->factor();
        ASSERT_EQ(fourTimes ? 4 : 2, f) << id;

        const RectI original = paritySourceWindow(pair.source, kTime, 0);
        RenderedPlane source;
        ASSERT_TRUE(renderRGBA(pair.source, 0, original, &source));
        float inMagnitude = 0.f;
        for (int y = original.y1; y < original.y2; ++y) {
            for (int x = original.x1; x < original.x2; ++x) {
                for (int c = 0; c < 3; ++c) {
                    inMagnitude = std::max(inMagnitude, std::fabs(planeValue(source, x, y, c)));
                }
            }
        }
        ASSERT_GT(inMagnitude, 0.f);
        // The Source's colours far outside Rec.709 come back from the tone map compressed, which
        // the reference must share to measure the model alone.
        ASSERT_NO_FATAL_FAILURE(roundTrip(pair.native, &source));
        const RectI window = scaled(original, f);
        const Resampler::SourceImage image(source.pixels.data(), source.window, 4);
        std::vector<float> cubic((std::size_t)window.width() * window.height() * 3);
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                float value[4];
                ASSERT_TRUE(Resampler::interpolate(Resampler::eFilterCubic, false, (x + 0.5) / f, (y + 0.5) / f, image, EdgeMode::Stretch, value));
                std::copy(value, value + 3, &cubic[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 3]);
            }
        }

        KnobIntPtr tileKnob = std::dynamic_pointer_cast<KnobInt>(pair.native->getKnobByName(kNeuralUpscaleParamTileSize));
        ASSERT_TRUE(bool(tileKnob));
        for (int tile : { 0, tileSize }) {
            const std::string what = std::string(id) + " on " + device + ((tile > 0) ? " in " + std::to_string(tile) + "-pixel tiles" : std::string(" in one tile"));
            tileKnob->setValue(tile);
            RenderedPlane upscaled;
            ASSERT_TRUE(renderRGBA(pair.native, 0, window, &upscaled)) << what;
            EXPECT_EQ(std::string(), errorOf(pair.native)) << what;
            ASSERT_EQ(window, upscaled.window) << what;

            const int block = 8;
            double errorSum = 0.;
            double worst = 0.;
            int blocks = 0;
            for (int by = original.y1; by < original.y2; by += block) {
                for (int bx = original.x1; bx < original.x2; bx += block) {
                    const RectI area(bx * f, by * f, std::min(bx + block, original.x2) * f, std::min(by + block, original.y2) * f);
                    for (int c = 0; c < 3; ++c) {
                        double model = 0.;
                        double reference = 0.;
                        for (int y = area.y1; y < area.y2; ++y) {
                            for (int x = area.x1; x < area.x2; ++x) {
                                const float v = planeValue(upscaled, x, y, c);
                                ASSERT_TRUE(std::isfinite(v) && (std::fabs(v) <= 2.f * inMagnitude))
                                    << what << ": " << v << " at " << x << "," << y << " c=" << c << ", Source within +/-" << inMagnitude;
                                model += v;
                                reference += cubic[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 3 + c];
                            }
                        }
                        const double pixels = (double)area.width() * area.height();
                        const double error = std::fabs(model - reference) / pixels;
                        errorSum += error;
                        worst = std::max(worst, error);
                        ++blocks;
                    }
                }
            }
            std::cerr << what << ": block mean error " << errorSum / blocks << ", worst " << worst << std::endl;
            EXPECT_LT(errorSum / blocks, 0.06) << what;
            EXPECT_LT(worst, 0.3) << what;
        }

        if (vulkan) {
            const AiModelResolution resolved = registry->resolve(id);
            ASSERT_EQ(AiModelFormat::eNcnn, resolved.format) << id;
            ASSERT_FALSE(resolved.files.empty()) << id;
            const std::string& path = resolved.files.front();
            const std::shared_ptr<InferenceSession> session = InferenceSession::open(path, AiSessionOptions::forModel(*entry, path));
            ASSERT_TRUE(bool(session)) << id;
            EXPECT_EQ(eAiDeviceVulkan, session->device()) << id;
            EXPECT_FALSE(bool(session->cpuFallback())) << id << " fell back to the CPU";
        }
    }

    QTemporaryDir _models;
    std::unique_ptr<ModelDownloader> _downloader;
    std::unique_ptr<ModelDownloader> _realDownloader;
};

TEST_F(NativeNeuralUpscaleTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_NEURALUPSCALE, PLUGIN_MAJOR_NATRON_NEURALUPSCALE, "NeuralUpscale");
}

TEST_F(NativeNeuralUpscaleTest, KnobsListBothFactorsAndLabelsMatchScriptNames)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    KnobChoicePtr scale = std::dynamic_pointer_cast<KnobChoice>(pair.native->getKnobByName(kNeuralUpscaleParamScale));
    ASSERT_TRUE(bool(scale));
    std::vector<std::string> ids;
    for (const ChoiceOption& option : scale->getEntries_mt_safe()) {
        ids.push_back(option.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string> { kNeuralUpscaleParamScale2x, kNeuralUpscaleParamScale4x }));
    EXPECT_EQ(std::string(kNeuralUpscaleParamScale2x), scale->getActiveEntry().id);

    KnobChoicePtr model = std::dynamic_pointer_cast<KnobChoice>(pair.native->getKnobByName("model"));
    ASSERT_TRUE(bool(model));
    ids.clear();
    for (const ChoiceOption& option : model->getEntries_mt_safe()) {
        ids.push_back(option.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string> { kModel2x, kModel4x }));
    EXPECT_EQ(std::string(kModel2x), model->getActiveEntry().id);

    KnobChoicePtr alphaFilter = std::dynamic_pointer_cast<KnobChoice>(pair.native->getKnobByName(kNeuralUpscaleParamAlphaFilter));
    ASSERT_TRUE(bool(alphaFilter));
    ids.clear();
    for (const ChoiceOption& option : alphaFilter->getEntries_mt_safe()) {
        ids.push_back(option.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string> { kNeuralUpscaleParamAlphaFilterCubic, kNeuralUpscaleParamAlphaFilterLanczos }));
    EXPECT_EQ(std::string(kNeuralUpscaleParamAlphaFilterCubic), alphaFilter->getActiveEntry().id);

    const std::pair<const char*, const char*> labels[] = {
        { kNeuralUpscaleParamScale, "Scale" },
        { "model", "Model" },
        { kModelColourspaceParam, "Model Colourspace" },
        { kModelColourspaceParamToneMap, "Tone Map" },
        { kNeuralUpscaleParamAlphaFilter, "Alpha Filter" },
        { kNeuralUpscaleParamTileSize, "Tile Size" },
        { kEdgeModeParam, "Edge Mode" },
    };
    for (const std::pair<const char*, const char*>& expected : labels) {
        KnobIPtr knob = pair.native->getKnobByName(expected.first);
        ASSERT_TRUE(bool(knob)) << expected.first;
        EXPECT_EQ(std::string(expected.second), knob->getLabel()) << expected.first;
    }
    // The upscale models were trained on sRGB.
    NeuralUpscale* effect = effectOf(pair.native);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(std::string(OcioSpaceKnobs::projectDefaultID()), choiceID(pair.native, kModelColourspaceParam));
    EXPECT_EQ(std::string(kSRGB), effect->colourspaceKnobs().space());
    KnobBoolPtr toneMap = std::dynamic_pointer_cast<KnobBool>(pair.native->getKnobByName(kModelColourspaceParamToneMap));
    ASSERT_TRUE(bool(toneMap));
    EXPECT_TRUE(toneMap->getValue());
    EXPECT_TRUE(effect->colourspaceKnobs().toneMapped(kTime));
}

TEST_F(NativeNeuralUpscaleTest, ScaleAndModelFollowEachOther)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, kNeuralUpscaleParamScale4x));
    EXPECT_EQ(std::string(kModel4x), choiceId(pair.native, "model"));
    EXPECT_EQ(4, effectOf(pair.native)->factor());

    ASSERT_TRUE(setKnobValue(pair.native, "model", kModel2x));
    EXPECT_EQ(std::string(kNeuralUpscaleParamScale2x), choiceId(pair.native, kNeuralUpscaleParamScale));
    EXPECT_EQ(2, effectOf(pair.native)->factor());
}

TEST_F(NativeNeuralUpscaleTest, FormatScalesAndKeepsThePixelAspect)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    NodeMetadataConstPtr source = pair.source->getEffectInstance()->getTimeInvariantMetadata();
    ASSERT_TRUE(bool(source));
    const RectI sourceFormat = source->getOutputFormat();
    ASSERT_FALSE(sourceFormat.isNull());
    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        NodeMetadataConstPtr metadata = pair.native->getEffectInstance()->getTimeInvariantMetadata();
        ASSERT_TRUE(bool(metadata));
        EXPECT_EQ(scaled(sourceFormat, f), metadata->getOutputFormat()) << f;
        EXPECT_EQ(source->getPixelAspectRatio(-1), metadata->getPixelAspectRatio(-1)) << f;
        EXPECT_EQ(std::optional<int>(f), effectOf(pair.native)->getOutputMetadata(kTime, ViewIdx(0)).getInt(kNeuralUpscaleMetadataFactor)) << f;
    }
}

TEST_F(NativeNeuralUpscaleTest, RegionOfDefinitionScalesAboutTheOrigin)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    setParitySourceOrigin(pair.source, 8, -4);

    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        // The canonical region is the same at every render scale.
        for (unsigned level = 0; level <= 1; ++level) {
            EXPECT_EQ(RectD(8. * f, -4. * f, (8. + kParitySourceWidth) * f, (-4. + kParitySourceHeight) * f), regionOfDefinition(pair.native, level))
                << f << "x, mipmap " << level;
        }
    }
}

TEST_F(NativeNeuralUpscaleTest, InfiniteEdgesOfTheSourceStayInfinite)
{
    const RectD inf(kOfxFlagInfiniteMin, -4., kOfxFlagInfiniteMax, 10.);
    const RectD scaledInf = NeuralUpscale::scaledRegionOfDefinition(inf, 4.);

    EXPECT_EQ((double)kOfxFlagInfiniteMin, scaledInf.x1);
    EXPECT_EQ((double)kOfxFlagInfiniteMax, scaledInf.x2);
    EXPECT_EQ(-16., scaledInf.y1);
    EXPECT_EQ(40., scaledInf.y2);
    EXPECT_TRUE(scaledInf.isInfinite());
    EXPECT_EQ(RectD(8., -12., 24., 20.), NeuralUpscale::scaledRegionOfDefinition(RectD(4., -6., 12., 10.), 2.));
}

TEST_F(NativeNeuralUpscaleTest, RegionOfInterestMapsBackThroughTheFactorPlusTheOverlap)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    NeuralUpscale* effect = effectOf(pair.native);
    ASSERT_TRUE(effect != nullptr);
    const EffectInstancePtr source = pair.source->getEffectInstance();

    const RectD window(20., 30., 100., 70.);
    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        for (unsigned level = 0; level <= 1; ++level) {
            const RenderScale scale = RenderScale::fromMipmapLevel(level);
            RoIMap rois;
            effect->getRegionsOfInterest_public(kTime, scale, window, window, ViewIdx(0), &rois);
            RoIMap::const_iterator found = rois.find(source);
            ASSERT_TRUE(found != rois.end()) << f << "x, mipmap " << level;
            // The overlap is 16 Source pixels at the render scale.
            const double overlap = NeuralUpscale::kOverlap * (1 << level);
            const RectD expected(window.x1 / f - overlap, window.y1 / f - overlap, window.x2 / f + overlap, window.y2 / f + overlap);
            EXPECT_EQ(expected, found->second) << f << "x, mipmap " << level;
        }
    }
}

TEST_F(NativeNeuralUpscaleTest, NeverConcatenatesWithTransforms)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    EXPECT_FALSE(pair.native->getEffectInstance()->getCanTransform());
}

TEST_F(NativeNeuralUpscaleTest, NearestModelRepeatsEachSourcePixel)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    expectNearest(pair, 2, 0, "2x");
    ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, kNeuralUpscaleParamScale4x));
    expectNearest(pair, 4, 0, "4x");
}

TEST_F(NativeNeuralUpscaleTest, ToneMapKeepsTheModelInputWithinZeroToOne)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    // In ACEScg, the working space. Converted straight to sRGB the green screen's red is -1.9 and
    // the highlight's 2.9, far outside what the models were trained on.
    const std::vector<UpscaledColour> colours = {
        { "mid grey", { 0.18f, 0.18f, 0.18f }, 1e-3 },
        { "skin", { 0.45f, 0.3f, 0.22f }, 1e-3 },
        { "green screen", { 0.1f, 0.5f, 0.05f }, 1e-3 },
        { "bright green", { 1.5f, 4.f, 1.f }, 1e-3 },
        { "highlight", { 12.f, 12.f, 12.f }, 1e-3 },
        // Beyond what a Rec.709 display shows, so it comes back gamut-compressed.
        { "green outside Rec.709", { 0.05f, 0.6f, 0.02f }, 0.03 },
    };
    ASSERT_NO_FATAL_FAILURE(expectColoursComeBack(colours));

    NodePtr node = makeConstantUpscale(colours[2].rgb);
    ASSERT_TRUE(bool(node));
    const ModelColourspaceKnobs::Conversion plain = effectOf(node)->colourspaceKnobs().conversionBetween(std::string(), kSRGB, kTime);
    ASSERT_EQ(std::string(), plain.error);
    float srgb[3] = { colours[2].rgb[0], colours[2].rgb[1], colours[2].rgb[2] };
    ModelColourspaceKnobs::apply(plain.toModel, srgb, 1);
    EXPECT_LT(srgb[0], -1.f);
}

TEST_F(NativeNeuralUpscaleTest, PlainColourspaceStillClampsTheModelInput)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    const float rgb[3] = { 0.1f, 3.f, 0.2f };
    NodePtr node = makeConstantUpscale(rgb);
    ASSERT_TRUE(bool(node));
    KnobBoolPtr toneMap = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kModelColourspaceParamToneMap));
    ASSERT_TRUE(bool(toneMap));
    toneMap->setValue(false);
    const ModelColourspaceKnobs::Conversion conversion = effectOf(node)->colourspaceKnobs().conversion(kTime);
    ASSERT_EQ(std::string(), conversion.error);
    EXPECT_FALSE(effectOf(node)->colourspaceKnobs().toneMapped(kTime));
    EXPECT_TRUE(conversion.clamp);

    // Straight into sRGB, then each value clamped to 0 to 1 and back.
    float model[3] = { rgb[0], rgb[1], rgb[2] };
    ModelColourspaceKnobs::apply(conversion.toModel, model, 1);
    EXPECT_GT(model[1], 1.f);
    EXPECT_LT(model[0], 0.f);
    float expected[3];
    for (int c = 0; c < 3; ++c) {
        expected[c] = std::min(std::max(model[c], 0.f), 1.f);
    }
    ModelColourspaceKnobs::apply(conversion.fromModel, expected, 1);

    float out[3];
    ASSERT_TRUE(renderConstantUpscale(node, out));
    EXPECT_EQ(std::string(), errorOf(node));
    for (int c = 0; c < 3; ++c) {
        EXPECT_TRUE(matches(expected[c], out[c], 1e-4)) << "c=" << c << ": " << out[c] << " vs " << expected[c];
    }
    EXPECT_LT(out[1], 1.f);
}

TEST_F(NativeNeuralUpscaleTest, ToneMapIdentifiesTheWorkingSpaceWithoutTheInterchangeRole)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QStringLiteral("no-interchange.ocio")).toStdString();
    {
        OCIO_NAMESPACE::ConfigRcPtr edited = config(getApp())->createEditableCopy();
        edited->setRole(OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE, nullptr);
        std::ofstream out(path.c_str());
        edited->serialize(out);
        ASSERT_TRUE(out.good());
    }
    KnobChoicePtr configChoice = getApp()->getProject()->getKnobByNameAndType<KnobChoice>("ocioConfig");
    KnobStringBasePtr configFile = getApp()->getProject()->getKnobByNameAndType<KnobStringBase>("ocioConfigFile");
    ASSERT_TRUE(bool(configChoice));
    ASSERT_TRUE(bool(configFile));
    configChoice->setValueFromID("Custom config", 0);
    configFile->setValue(path);
    ASSERT_EQ(path, getApp()->getProject()->getColorManagement()->getConfigSource());
    ASSERT_FALSE(config(getApp())->hasRole(OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE));

    const std::vector<UpscaledColour> colours = {
        { "mid grey", { 0.18f, 0.18f, 0.18f }, 1e-3 },
        { "green screen", { 0.1f, 0.5f, 0.05f }, 1e-3 },
        { "highlight", { 12.f, 12.f, 12.f }, 1e-3 },
    };
    ASSERT_NO_FATAL_FAILURE(expectColoursComeBack(colours));
}

TEST_F(NativeNeuralUpscaleTest, ProxyRendersAtTheRenderScaleTimesTheFactor)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    NodeMetadataConstPtr metadata = pair.native->getEffectInstance()->getTimeInvariantMetadata();
    ASSERT_TRUE(bool(metadata));
    const RectI format = metadata->getOutputFormat();

    // At mipmap 1 the output is the half-size Source enlarged, half the full-size output.
    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        const double par = pair.native->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1);
        EXPECT_EQ(scaled(paritySourceWindow(pair.source, kTime, 1), f), regionOfDefinition(pair.native, 1).toPixelEnclosing(1, par)) << f;
        expectNearest(pair, f, 1, std::to_string(f) + "x at mipmap 1");
    }
    ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, kNeuralUpscaleParamScale2x));
    // Rendering at a render scale leaves the canonical format alone.
    EXPECT_EQ(format, pair.native->getEffectInstance()->getTimeInvariantMetadata()->getOutputFormat());
}

TEST_F(NativeNeuralUpscaleTest, CroppedWindowMatchesTheFullFrame)
{
    const std::string unavailable = install();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobOnBoth(pair, kNeuralUpscaleParamAlphaFilter, kNeuralUpscaleParamAlphaFilterLanczos));

    const RectI full = scaled(paritySourceWindow(pair.source, kTime, 0), 2);
    RenderedPlane whole;
    ASSERT_TRUE(renderRGBA(pair.native, 0, full, &whole));
    // Odd edges, so the crop starts and ends inside a Source pixel.
    const RectI crop(full.x1 + 19, full.y1 + 11, full.x1 + 75, full.y1 + 61);
    RenderedPlane cropped;
    ASSERT_TRUE(renderRGBA(pair.native, 0, crop, &cropped));
    ASSERT_EQ(whole.channels.size(), cropped.channels.size());
    for (int y = crop.y1; y < crop.y2; ++y) {
        for (int x = crop.x1; x < crop.x2; ++x) {
            for (std::size_t c = 0; c < whole.channels.size(); ++c) {
                ASSERT_TRUE(matches(planeValue(whole, x, y, (int)c), planeValue(cropped, x, y, (int)c), 1e-6))
                    << x << "," << y << " c=" << c << ": " << planeValue(whole, x, y, (int)c) << " vs " << planeValue(cropped, x, y, (int)c);
            }
        }
    }
}

TEST_F(NativeNeuralUpscaleTest, AlphaFollowsTheChosenFilter)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    // With RGB unchecked no model runs, and every channel goes through the alpha filter.
    processChannels(pair.native, { "A" });

    const RectI sourceWindow = paritySourceWindow(pair.source, kTime, 0);
    RenderedPlane source;
    ASSERT_TRUE(renderRGBA(pair.source, 0, sourceWindow, &source));
    const Resampler::SourceImage image(source.pixels.data(), source.window, 4);

    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        const RectI window = scaled(sourceWindow, f);

        ASSERT_TRUE(setKnobOnBoth(pair, kNeuralUpscaleParamAlphaFilter, kNeuralUpscaleParamAlphaFilterCubic));
        RenderedPlane cubic;
        ASSERT_TRUE(renderRGBA(pair.native, 0, window, &cubic));
        float cubicMin = 1.f;
        float cubicMax = 0.f;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                float expected[4];
                ASSERT_TRUE(Resampler::interpolate(Resampler::eFilterCubic, false, (x + 0.5) / f, (y + 0.5) / f, image, EdgeMode::Stretch, expected));
                for (int c = 0; c < 4; ++c) {
                    ASSERT_NEAR(expected[c], planeValue(cubic, x, y, c), 1e-5) << f << "x " << x << "," << y << " c=" << c;
                }
                cubicMin = std::min(cubicMin, planeValue(cubic, x, y, 3));
                cubicMax = std::max(cubicMax, planeValue(cubic, x, y, 3));
            }
        }
        EXPECT_GE(cubicMin, 0.f) << f;
        EXPECT_LE(cubicMax, 1.f) << f;

        // Lanczos-3 rings at the edges of the Source's exact 0 and 1 alpha bands.
        ASSERT_TRUE(setKnobOnBoth(pair, kNeuralUpscaleParamAlphaFilter, kNeuralUpscaleParamAlphaFilterLanczos));
        RenderedPlane lanczos;
        ASSERT_TRUE(renderRGBA(pair.native, 0, window, &lanczos));
        float lanczosMin = 1.f;
        float lanczosMax = 0.f;
        double difference = 0.;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                lanczosMin = std::min(lanczosMin, planeValue(lanczos, x, y, 3));
                lanczosMax = std::max(lanczosMax, planeValue(lanczos, x, y, 3));
                difference = std::max(difference, (double)std::fabs(planeValue(lanczos, x, y, 3) - planeValue(cubic, x, y, 3)));
            }
        }
        EXPECT_LT(lanczosMin, -1e-3) << f;
        EXPECT_GT(lanczosMax, 1. + 1e-3) << f;
        EXPECT_GT(difference, 1e-2) << f;
    }
}

// A small Source upscaled: Stretch repeats its edge pixels into the filter's reach, Black reads
// zero there.
TEST_F(NativeNeuralUpscaleTest, EdgeModeDecidesWhatTheFilterReadsPastTheSource)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    processChannels(pair.native, { "A" });
    ASSERT_TRUE(setKnobOnBoth(pair, kNeuralUpscaleParamAlphaFilter, kNeuralUpscaleParamAlphaFilterCubic));

    const RectI sourceWindow = paritySourceWindow(pair.source, kTime, 0);
    RenderedPlane source;
    ASSERT_TRUE(renderRGBA(pair.source, 0, sourceWindow, &source));
    const Resampler::SourceImage image(source.pixels.data(), source.window, 4);

    for (int f : { 2, 4 }) {
        ASSERT_TRUE(setKnobValue(pair.native, kNeuralUpscaleParamScale, (f == 2) ? kNeuralUpscaleParamScale2x : kNeuralUpscaleParamScale4x));
        const RectI window = scaled(sourceWindow, f);
        RenderedPlane planes[2];
        const std::pair<const char*, EdgeMode> modes[] = { { "black", EdgeMode::Black }, { "stretch", EdgeMode::Stretch } };
        for (int m = 0; m < 2; ++m) {
            ASSERT_TRUE(setKnobValue(pair.native, kEdgeModeParam, std::string(modes[m].first)));
            ASSERT_TRUE(renderRGBA(pair.native, 0, window, &planes[m])) << modes[m].first;
            for (int y = window.y1; y < window.y2; ++y) {
                for (int x = window.x1; x < window.x2; ++x) {
                    float expected[4];
                    (void)Resampler::interpolate(Resampler::eFilterCubic, false, (x + 0.5) / f, (y + 0.5) / f, image, modes[m].second, expected);
                    for (int c = 0; c < 4; ++c) {
                        ASSERT_NEAR(expected[c], planeValue(planes[m], x, y, c), 1e-5) << modes[m].first << " " << f << "x " << x << "," << y << " c=" << c;
                    }
                }
            }
        }
        // The outermost output pixels reach past the Source, so the two modes part there.
        double edgeDifference = 0.;
        for (int x = window.x1; x < window.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                edgeDifference = std::max(edgeDifference, (double)std::fabs(planeValue(planes[0], x, window.y1, c) - planeValue(planes[1], x, window.y1, c)));
            }
        }
        EXPECT_GT(edgeDifference, 1e-3) << f;
    }
}

TEST_F(NativeNeuralUpscaleTest, LanczosKernel)
{
    EXPECT_DOUBLE_EQ(1., NeuralUpscale::lanczos3(0.));
    EXPECT_NEAR(0., NeuralUpscale::lanczos3(1.), 1e-12);
    EXPECT_NEAR(0., NeuralUpscale::lanczos3(-2.), 1e-12);
    EXPECT_EQ(0., NeuralUpscale::lanczos3(3.));
    EXPECT_EQ(0., NeuralUpscale::lanczos3(-4.5));
    // sinc(0.5) sinc(1/6).
    EXPECT_NEAR((2. / M_PI) * (std::sin(M_PI / 6.) * 6. / M_PI), NeuralUpscale::lanczos3(0.5), 1e-12);
    EXPECT_LT(NeuralUpscale::lanczos3(1.5), 0.);
}

TEST_F(NativeNeuralUpscaleTest, LargeOutputsWarn)
{
    // 60 megapixels, with no cache limit.
    EXPECT_TRUE(NeuralUpscale::largeOutputWarning(RectI(0, 0, 8000, 7499), 4, 0).empty());
    EXPECT_FALSE(NeuralUpscale::largeOutputWarning(RectI(0, 0, 8000, 7500), 4, 0).empty());
    EXPECT_TRUE(NeuralUpscale::largeOutputWarning(RectI(0, 0, 1000, 1000), 4, 0).empty());
    // A million RGBA float pixels is 16 MB.
    EXPECT_TRUE(NeuralUpscale::largeOutputWarning(RectI(0, 0, 1000, 1000), 4, 16000000).empty());
    const std::string overCache = NeuralUpscale::largeOutputWarning(RectI(0, 0, 1000, 1000), 4, 15999999);
    EXPECT_NE(std::string::npos, overCache.find("cache")) << overCache;
    EXPECT_TRUE(NeuralUpscale::largeOutputWarning(RectI(), 4, 1).empty());
}

TEST_F(NativeNeuralUpscaleTest, MissingModelFailsWithAnError)
{
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));

    std::vector<RenderedPlane> planes;
    std::string error;
    EXPECT_FALSE(renderNodePlanesDirect(pair.native, kTime, ViewIdx(0), 0, scaled(paritySourceWindow(pair.source, kTime, 0), 2),
                                        std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error));
    EXPECT_NE(errorOf(pair.native).find("not installed"), std::string::npos) << errorOf(pair.native);
}

TEST_F(NativeNeuralUpscaleTest, RealModelBeatsCubicInPsnr)
{
    const std::string unavailable = useRealModels();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, "model", kRealModel2x));
    ASSERT_EQ(2, effectOf(pair.native)->factor());

    // The half-size Source enlarged 2x lands on the full-size Source's pixels. Both go through the
    // tone map and back, so its compression of the colours far outside Rec.709 counts against
    // neither side.
    const RectI original = paritySourceWindow(pair.source, kTime, 0);
    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(pair.source, 0, original, &full));
    ASSERT_NO_FATAL_FAILURE(roundTrip(pair.native, &full));
    RenderedPlane half;
    ASSERT_TRUE(renderRGBA(pair.source, 1, paritySourceWindow(pair.source, kTime, 1), &half));
    ASSERT_NO_FATAL_FAILURE(roundTrip(pair.native, &half));
    RenderedPlane upscaled;
    ASSERT_TRUE(renderRGBA(pair.native, 1, original, &upscaled));
    EXPECT_EQ(std::string(), errorOf(pair.native));

    const Resampler::SourceImage image(half.pixels.data(), half.window, 4);
    double modelError = 0.;
    double cubicError = 0.;
    for (int y = original.y1; y < original.y2; ++y) {
        for (int x = original.x1; x < original.x2; ++x) {
            float cubic[4];
            ASSERT_TRUE(Resampler::interpolate(Resampler::eFilterCubic, false, (x + 0.5) / 2., (y + 0.5) / 2., image, EdgeMode::Stretch, cubic));
            for (int c = 0; c < 3; ++c) {
                const double truth = planeValue(full, x, y, c);
                modelError += std::pow(planeValue(upscaled, x, y, c) - truth, 2.);
                cubicError += std::pow(cubic[c] - truth, 2.);
            }
        }
    }
    const double count = 3. * original.width() * original.height();
    // Peak 2, the Source's range.
    const double modelPsnr = 10. * std::log10(4. / (modelError / count));
    const double cubicPsnr = 10. * std::log10(4. / (cubicError / count));
    std::cerr << "PSNR: model " << modelPsnr << " dB, cubic " << cubicPsnr << " dB" << std::endl;
    EXPECT_GT(modelPsnr, cubicPsnr);
}

TEST_F(NativeNeuralUpscaleTest, RealModelKeepsHighlightsThroughTheToneMap)
{
    const std::string unavailable = useRealModels();
    if (!unavailable.empty()) {
        reportSkip(unavailable);

        return;
    }
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobValue(pair.native, "model", kRealModel2x));

    const RectI original = paritySourceWindow(pair.source, kTime, 0);
    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(pair.source, 0, original, &full));
    ASSERT_NO_FATAL_FAILURE(roundTrip(pair.native, &full));
    RenderedPlane upscaled;
    ASSERT_TRUE(renderRGBA(pair.native, 1, original, &upscaled));
    EXPECT_EQ(std::string(), errorOf(pair.native));

    double sourceSum = 0.;
    double upscaledSum = 0.;
    int count = 0;
    for (int y = original.y1; y < original.y2; ++y) {
        for (int x = original.x1; x < original.x2; ++x) {
            for (int c = 0; c < 3; ++c) {
                if (planeValue(full, x, y, c) > 1.f) {
                    sourceSum += planeValue(full, x, y, c);
                    upscaledSum += planeValue(upscaled, x, y, c);
                    ++count;
                }
            }
        }
    }
    ASSERT_GT(count, 0);
    std::cerr << "Highlights: " << count << " samples, mean " << sourceSum / count << " in, " << upscaledSum / count << " out" << std::endl;
    EXPECT_NEAR(1., upscaledSum / sourceSum, 0.02);
    EXPECT_GT(upscaledSum / count, 1.);
}

TEST_F(NativeNeuralUpscaleTest, RealPlksr2xFollowsCubicOnTheCpu)
{
    expectRealUpscaleFollowsCubic("upscale-realplksr-x2", "cpu", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealPlksr4xFollowsCubicOnTheCpu)
{
    expectRealUpscaleFollowsCubic("upscale-realplksr-x4", "cpu", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealBsrgan2xFollowsCubicOnTheCpu)
{
    expectRealUpscaleFollowsCubic("upscale-bsrgan-x2", "cpu", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealBsrgan4xFollowsCubicOnTheCpu)
{
    expectRealUpscaleFollowsCubic("upscale-bsrgan-x4", "cpu", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealPlksr2xFollowsCubicOnVulkan)
{
    expectRealUpscaleFollowsCubic("upscale-realplksr-x2", "vulkan", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealPlksr4xFollowsCubicOnVulkan)
{
    expectRealUpscaleFollowsCubic("upscale-realplksr-x4", "vulkan", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealBsrgan2xFollowsCubicOnVulkan)
{
    expectRealUpscaleFollowsCubic("upscale-bsrgan-x2", "vulkan", 32);
}

TEST_F(NativeNeuralUpscaleTest, RealBsrgan4xFollowsCubicOnVulkan)
{
    expectRealUpscaleFollowsCubic("upscale-bsrgan-x4", "vulkan", 32);
}
