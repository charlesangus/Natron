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
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QString>
#include <QTemporaryDir>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/NativeParity.h"
#include "Tests/RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/ImageKernelGpu.h"
#include "Engine/Nodes/Filter/ImageWrangle.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderScheduler.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// The 5x5 mean of the Source, read a pixel at a time.
const char* const kBoxBlur = "vector4 total = 0;\n"
                             "for (int j = -2; j <= 2; ++j) {\n"
                             "    for (int i = -2; i <= 2; ++i) {\n"
                             "        total += sample(0, @P + set(i, j, 0), \"impulse\");\n"
                             "    }\n"
                             "}\n"
                             "@rgba = total / 25.0;\n";

// A snippet with no GPU form.
const char* const kChramp = "@rgba *= chramp(\"falloff\", @P.x / 64.0);\n";

// A shader the driver's compiler refuses.
const char* const kBrokenShader = "#version 450\nvoid main() { this is not glsl; }\n";

#ifdef NATRON_HAVE_GPU
// Below it the pool's smallest size class, 64 kB, is too large for any strip; the output of the
// strips test is several times it.
const std::uint64_t kStripBufferBytes = 131072;

class StripOverride {
public:
    explicit StripOverride(std::uint64_t maxBufferBytes)
    {
        setGpuStripOverridesForTests(maxBufferBytes, 0);
    }

    ~StripOverride()
    {
        setGpuStripOverridesForTests(0, 0);
    }
};

class BatchWorkOverride {
public:
    explicit BatchWorkOverride(std::uint64_t work)
    {
        gpu::GpuRecordContext::setBatchWorkForTests(work);
    }

    ~BatchWorkOverride()
    {
        gpu::GpuRecordContext::setBatchWorkForTests(0);
    }
};

// The "strips" of every region record in the profile at path.
std::vector<int>
profiledRegionStrips(const std::string& path)
{
    std::vector<int> strips;
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return strips;
    }
    const std::string key = "{\"kind\":\"region\",";
    const std::string field = "\"strips\":";
    for (const QByteArray& bytes : file.readAll().split('\n')) {
        const std::string line = bytes.toStdString();
        const std::size_t at = line.find(field);
        if ((line.compare(0, key.size(), key) == 0) && (at != std::string::npos)) {
            strips.push_back(std::atoi(line.c_str() + at + field.size()));
        }
    }

    return strips;
}
#endif // NATRON_HAVE_GPU

} // namespace

class NativeImageWrangleGpuTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeImageWrangleGpu64x48", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeSource(int x = 0,
                       int y = 0)
    {
        NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceComponents(source, "rgba");
            setParitySourceOrigin(source, x, y);
        }

        return source;
    }

    NodePtr makeWrangle(const NodePtr& source,
                        const std::string& snippet,
                        double sampleRadius = 0.)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_IMAGEWRANGLE), PLUGIN_MAJOR_NATRON_IMAGEWRANGLE);
        EXPECT_TRUE(bool(node));
        if (!node || !source) {
            return NodePtr();
        }
        connectNodes(source, node, kImageWrangleInputSource, true);
        const bool ok = setKnobValue(node, kImageWrangleParamSnippet, snippet) && setKnobValues(node, kImageWrangleParamSampleRadius, { sampleRadius });
        EXPECT_TRUE(ok);

        return ok ? node : NodePtr();
    }

    // A node showing one of up to four images at each pixel, in turn over 2x2 blocks of cells of
    // `cell` pixels, so that one frame compares them all across the whole window.
    NodePtr interleave(const std::vector<NodePtr>& images,
                       int cell)
    {
        const std::string size = std::to_string(cell);
        std::string snippet = "int shown = (@ix / " + size + ") % 2 + 2 * ((@iy / " + size + ") % 2);\n";
        for (std::size_t i = 1; i < images.size(); ++i) {
            snippet += "if (shown == " + std::to_string(i) + ") {\n    @rgba = @opinput" + std::to_string(i) + "_rgba;\n}\n";
        }
        NodePtr node = makeWrangle(images.front(), snippet);
        for (std::size_t i = 1; node && (i < images.size()); ++i) {
            connectNodes(images[i], node, (int)i, true);
        }

        return node;
    }

    // The message the node shows, "" when it shows none; type is its MessageTypeEnum.
    static std::string messageOf(const NodePtr& node,
                                 int* type)
    {
        QString message;
        *type = -1;
        node->getPersistentMessage(&message, type, false);

        return message.toStdString();
    }

    NodePtr makeChrampWrangle(const NodePtr& source)
    {
        NodePtr node = makeWrangle(source, kChramp);
        ImageWrangle* wrangle = node ? dynamic_cast<ImageWrangle*>(node->getEffectInstance().get()) : NULL;
        EXPECT_TRUE(wrangle != NULL);
        if (!wrangle || wrangle->createParameters().empty()) {
            return NodePtr();
        }

        return node;
    }

#ifdef NATRON_HAVE_GPU
    // Renders node on the GPU and on the CPU, with the message the node shows once the GPU frame
    // is done in *message and *type.
    static EndToEndResult renderNoted(const NodePtr& node,
                                      std::string* message,
                                      int* type)
    {
        return renderEndToEnd({ node }, node, RectI(0, 0, kParitySourceWidth, kParitySourceHeight), kTime, GpuContextReady(), [&]() { *message = messageOf(node, type); });
    }

    // Renders node with graph on the GPU and compares it with the CPU. False when there is no
    // device or the render failed, after which the test must return.
    static bool renderMatches(const std::vector<NodePtr>& graph,
                              const NodePtr& node,
                              const ParityTolerance& tolerance,
                              const std::string& what,
                              EndToEndResult* result,
                              unsigned mipmapLevel = 0)
    {
        const RectI window(0, 0, kParitySourceWidth >> mipmapLevel, kParitySourceHeight >> mipmapLevel);

        *result = renderEndToEnd(graph, node, window, kTime, GpuContextReady(), GpuFrameDone(), mipmapLevel);
        if (result->skipped) {
            return false;
        }
        EXPECT_TRUE(result->ok) << what << ": " << result->error;
        if (!result->ok) {
            return false;
        }
        for (const NodePtr& member : graph) {
            EXPECT_TRUE(result->ranInRegion(member)) << what << ": " << member->getScriptName_mt_safe();
        }
        EXPECT_TRUE(result->cpuFallbackReasons.empty()) << what << ": the region fell back to the CPU";
        EXPECT_EQ(result->cpu.size(), result->gpu.size()) << what;
        if (result->cpu.size() != result->gpu.size()) {
            return false;
        }
        EXPECT_EQ(0u, compareImages(result->cpu, result->gpu, tolerance).mismatches) << what << "\n"
                                                                                     << describeGpuMismatch(*result, std::vector<float>(), tolerance);

        return true;
    }

    // How many floats of a and b are further apart than a rounding error, so that a case that does
    // nothing does not pass for one that works.
    static std::size_t countDifferent(const std::vector<float>& a,
                                      const std::vector<float>& b)
    {
        return compareImages(a, b, ParityTolerance::make(1e-3, 0.)).mismatches;
    }
#endif
};

#ifdef NATRON_HAVE_GPU

// A gain read from a parameter gives what Grade gives, on the GPU as on the CPU.
TEST_F(NativeImageWrangleGpuTest, GainMatchesGradeAndTheCpu)
{
    GpuPoolPoisonScope poison;
    NodePtr source = makeSource();
    NodePtr node = makeWrangle(source, "@rgba *= ch(\"gain\");");
    ASSERT_TRUE(bool(node));
    ImageWrangle* wrangle = dynamic_cast<ImageWrangle*>(node->getEffectInstance().get());
    ASSERT_TRUE(wrangle != NULL);
    ASSERT_EQ(1u, wrangle->createParameters().size());
    ASSERT_TRUE(setKnobValues(node, "gain", { 1.7 }));

    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(bool(grade));
    connectNodes(source, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, kGradeParamGain, { 1.7, 1.7, 1.7, 1.7 }));
    ASSERT_TRUE(setKnobValues(grade, "clampBlack", { 0. }));
    KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(grade->getLayerKnob().get());
    ASSERT_TRUE(channels != NULL);
    channels->setAll();

    EndToEndResult gain;
    EndToEndResult graded;
    if (!renderMatches({ node }, node, ParityTolerance::arithmetic(), "gain", &gain) || !renderMatches({ grade }, grade, ParityTolerance::arithmetic(), "Grade", &graded)) {
        return;
    }
    ASSERT_EQ(graded.cpu.size(), gain.gpu.size());
    EXPECT_EQ(0u, compareImages(graded.cpu, gain.gpu, ParityTolerance::arithmetic()).mismatches);

    ASSERT_TRUE(setKnobValues(node, "gain", { 0.5 }));
    EndToEndResult halved;
    if (!renderMatches({ node }, node, ParityTolerance::arithmetic(), "another gain", &halved)) {
        return;
    }
    EXPECT_GT(countDifferent(gain.gpu, halved.gpu), 0u);
}

// A loop of sample() calls, whose iterations the GPU counts, ends within the budget and gives the
// CPU's pixels.
TEST_F(NativeImageWrangleGpuTest, SampleLoopMatchesTheCpu)
{
    GpuPoolPoisonScope poison;
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    for (bool black : { true, false }) {
        setBlackOutside(source, black);
        NodePtr node = makeWrangle(source, kBoxBlur, 2.);
        ASSERT_TRUE(bool(node));
        EndToEndResult result;
        if (!renderMatches({ node }, node, ParityTolerance::resampling(), black ? "black" : "stretch", &result)) {
            return;
        }
    }
}

// Every filter reads the same between pixels, past the image and past the radius, under both edge
// modes. The shader does not depend on the filter, so the nodes of a frame share the one a
// software device takes seconds to compile.
TEST_F(NativeImageWrangleGpuTest, EveryFilterMatchesTheCpu)
{
    GpuPoolPoisonScope poison;
    const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
    for (std::size_t first = 0; first < filters.size(); first += 4) {
        std::vector<NodePtr> graph;
        std::vector<NodePtr> edges;
        std::string what;
        for (bool black : { true, false }) {
            NodePtr source = makeSource();
            ASSERT_TRUE(bool(source));
            setBlackOutside(source, black);
            std::vector<NodePtr> filtered;
            for (std::size_t f = first; f < std::min(first + 4, filters.size()); ++f) {
                // The second read asks for 9 pixels where 6 are allowed.
                NodePtr node = makeWrangle(source, "@rgba = 0.6 * sample(0, @P + set(4.3, -2.6, 0)) + 0.4 * sample(0, @P + set(9.4, 1.7, 0));", 6.);
                ASSERT_TRUE(bool(node));
                ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filters[f].id)));
                filtered.push_back(node);
                what += (black ? std::string(filters[f].id) + " " : std::string());
            }
            graph.insert(graph.end(), filtered.begin(), filtered.end());
            edges.push_back(interleave(filtered, 1));
            ASSERT_TRUE(bool(edges.back()));
            graph.push_back(edges.back());
        }
        NodePtr both = interleave(edges, 2);
        ASSERT_TRUE(bool(both));
        graph.push_back(both);
        EndToEndResult result;
        if (!renderMatches(graph, both, ParityTolerance::resampling(), what, &result)) {
            return;
        }
    }

    NodePtr source = makeSource();
    NodePtr unfiltered = makeWrangle(source, "@rgba = @rgba + 0.5 * sample(0, @P + set(3 * (@ix % 2), 0, 0));");
    ASSERT_TRUE(bool(unfiltered));
    EndToEndResult result;
    (void)renderMatches({ unfiltered }, unfiltered, ParityTolerance::arithmetic(), "no radius", &result);
}

// Layers read by name from two inputs, a layer changed and a layer created, each computed by its
// own member. The second node brings the layers back to colour, the only plane compared.
TEST_F(NativeImageWrangleGpuTest, NamedLayersAndSecondInputsMatch)
{
    GpuPoolPoisonScope poison;
    NodePtr source = makeSource();
    NodePtr other = makeSource(9, -6);
    ASSERT_TRUE(source && other);
    setParitySourceExtraLayer(source, true);
    setParitySourceExtraLayer(other, true);
    setBlackOutside(other, true);
    NodePtr node = makeWrangle(source,
                               "@rgba = @rgba + @opinput1_rgba * 0.5 + sample(1, \"spec\", @P + set(2.5, -1.25, 0), \"mitchell\");\n"
                               "@heat = @spec.x * 2 + @opinput1_spec.y;\n"
                               "@spec *= 3;\n",
                               3.);
    ASSERT_TRUE(bool(node));
    connectNodes(other, node, 1, true);
    EndToEndResult colour;
    if (!renderMatches({ node }, node, ParityTolerance::resampling(), "colour", &colour)) {
        return;
    }

    NodePtr spec = makeWrangle(node, "@rgb = @spec;\n@alpha = @heat;\n");
    ASSERT_TRUE(bool(spec));
    EndToEndResult layers;
    if (!renderMatches({ node, spec }, spec, ParityTolerance::resampling(), "layers", &layers)) {
        return;
    }
    EXPECT_GT(countDifferent(layers.gpu, colour.gpu), 0u);

    // With the wrangle on the CPU alone, the layers the second node is handed are the reference.
    EndToEndResult handed;
    if (!renderMatches({ spec }, spec, ParityTolerance::resampling(), "layers from the CPU", &handed)) {
        return;
    }
    EXPECT_EQ(0u, compareImages(handed.cpu, layers.gpu, ParityTolerance::resampling()).mismatches);
}

// The mask and the mix blend the snippet's result with the Source.
TEST_F(NativeImageWrangleGpuTest, MaskAndMixMatch)
{
    GpuPoolPoisonScope poison;
    NodePtr source = makeSource();
    NodePtr mask = makeSource(8, 4);
    NodePtr node = makeWrangle(source, "@rgba = 3 - @rgba;");
    ASSERT_TRUE(source && mask && node);
    EndToEndResult full;
    if (!renderMatches({ node }, node, ParityTolerance::arithmetic(), "no blend", &full)) {
        return;
    }
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.25 }));
    EndToEndResult mixed;
    if (!renderMatches({ node }, node, ParityTolerance::arithmetic(), "mix", &mixed)) {
        return;
    }
    EXPECT_GT(countDifferent(full.gpu, mixed.gpu), 0u);

    setBlackOutside(mask, true);
    connectNodes(mask, node, kImageWrangleInputMask, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    KnobChannelSelect* channel = dynamic_cast<KnobChannelSelect*>(node->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(channel != NULL);
    channel->set("rgba.A");
    EndToEndResult masked;
    if (!renderMatches({ node }, node, ParityTolerance::arithmetic(), "mask and mix", &masked)) {
        return;
    }
    EXPECT_GT(countDifferent(mixed.gpu, masked.gpu), 0u);
}

// Rendered as strips, each from the rows its reads need, the snippet gives the pixels of the whole
// frame, reads past the radius included.
TEST_F(NativeImageWrangleGpuTest, StripsMatchTheWholeFrame)
{
    GpuPoolPoisonScope poison;
    // Four times the source, for an output several times the cap.
    NodePtr enlarged = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    NodePtr source = makeSource();
    ASSERT_TRUE(source && enlarged);
    connectNodes(source, enlarged, 0, true);
    ASSERT_TRUE(setKnobValues(enlarged, kTransformNodeParamCenter, { 0., 0. }));
    ASSERT_TRUE(setKnobValues(enlarged, kTransformNodeParamScale, { 4., 4. }));
    NodePtr node = makeWrangle(enlarged,
                               "@rgba = @rgba * 0.25 + 0.5 * sample(0, @P + set(4.3, -5.6, 0)) + 0.25 * sample(0, @P + set(-2, 11.5, 0), \"mitchell\");\n"
                               "@rgba += set(0.001 * @iy, 0, 0, 0);\n",
                               6.);
    ASSERT_TRUE(bool(node));
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    ASSERT_NE(eStatusFailed, effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod));
    const RectI window = rod.toPixelEnclosing(0u, 1.);
    ASSERT_FALSE(window.isNull());
    ASSERT_GT((std::uint64_t)window.width() * (std::uint64_t)window.height() * 4u * sizeof(float), 2 * kStripBufferBytes) << "the output is too small to need strips";

    const std::vector<NodePtr> graph({ enlarged, node });
    const EndToEndResult whole = renderEndToEnd(graph, node, window, kTime);
    if (whole.skipped) {
        return;
    }
    ASSERT_TRUE(whole.ok) << whole.error;
    EXPECT_TRUE(whole.ranInRegion(node));
    EXPECT_TRUE(whole.cpuFallbackReasons.empty());

    QTemporaryDir profileDir;
    ASSERT_TRUE(profileDir.isValid());
    EndToEndResult stripped;
    std::string profileFile;
    {
        StripOverride strips(kStripBufferBytes);
        RenderScheduler::setProfilePath(profileDir.path().toStdString() + "/profile.jsonl");
        profileFile = RenderScheduler::getProfileFilePath();
        stripped = renderEndToEnd(graph, node, window, kTime);
        RenderScheduler::setProfilePath(std::string());
    }
    ASSERT_TRUE(stripped.ok) << stripped.error;
    EXPECT_TRUE(stripped.ranInRegion(node));
    EXPECT_TRUE(stripped.cpuFallbackReasons.empty()) << "the stripped region fell back to the CPU";
    const std::vector<int> regionStrips = profiledRegionStrips(profileFile);
    ASSERT_EQ(1u, regionStrips.size()) << "one GPU region expected in the profile";
    EXPECT_GT(regionStrips[0], 1) << "the region did not run as strips";

    ASSERT_EQ(whole.gpu.size(), stripped.gpu.size());
    ASSERT_EQ(whole.cpu.size(), whole.gpu.size());
    EXPECT_EQ(0u, compareImages(whole.gpu, stripped.gpu, ParityTolerance::exact()).mismatches);
    EXPECT_EQ(0u, compareImages(whole.cpu, whole.gpu, ParityTolerance::resampling()).mismatches) << describeGpuMismatch(whole, std::vector<float>(), ParityTolerance::resampling());
}

// Positions and the radius stay in full-resolution pixels at a reduced scale.
TEST_F(NativeImageWrangleGpuTest, HalfScaleMatches)
{
    GpuPoolPoisonScope poison;
    NodePtr source = makeSource();
    NodePtr node = makeWrangle(source,
                               "@rgba = 0.5 * sample(0, @P + set(4.3, -2.6, 0)) + 0.5 * sample(0, @P + set(-9.5, 3, 0), \"mitchell\");\n"
                               "@rgba += set(0.01 * @P.x, 0.01 * @ix - 0.02 * @iy, 0, 0);\n",
                               6.);
    ASSERT_TRUE(bool(node));
    EndToEndResult result;
    (void)renderMatches({ node }, node, ParityTolerance::resampling(), "half scale", &result, 1);
}

// A loop longer than the GPU allows costs its region the GPU, never a wrong pixel.
TEST_F(NativeImageWrangleGpuTest, ARunawayLoopIsRejected)
{
    GpuPoolPoisonScope poison;
    // The smallest budget, 4096 iterations.
    BatchWorkOverride smallBatches(1024);
    NodePtr source = makeSource();
    NodePtr node = makeWrangle(source,
                               "float total = 0;\n"
                               "for (int i = 0; i < 5000; ++i) {\n"
                               "    total += 0.001;\n"
                               "}\n"
                               "@rgba += total;\n");
    ASSERT_TRUE(bool(node));
    const EndToEndResult result = renderEndToEnd({ node }, node, RectI(0, 0, kParitySourceWidth, kParitySourceHeight), kTime);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    bool rejected = false;
    for (const auto& reason : result.cpuFallbackReasons) {
        rejected = rejected || (reason.first.find("iteration budget") != std::string::npos);
    }
    EXPECT_TRUE(rejected) << "the GPU result was kept";
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    EXPECT_EQ(0u, compareImages(result.cpu, result.gpu, ParityTolerance::exact()).mismatches);
}

// A loop past the GPU's budget shows why the frame ran on the CPU, and the same frame rendered again as it was goes
// straight to the CPU; fixing the snippet returns it to the GPU with no message.
TEST_F(NativeImageWrangleGpuTest, ARunawayLoopSaysWhyAndFixingItReturnsToTheGpu)
{
    GpuPoolPoisonScope poison;
    // The smallest budget, 4096 iterations.
    BatchWorkOverride smallBatches(1024);
    NodePtr node = makeWrangle(makeSource(),
                               "float total = 0;\n"
                               "for (int i = 0; i < 5000; ++i) {\n"
                               "    total += 0.001;\n"
                               "}\n"
                               "@rgba += total;\n");
    ASSERT_TRUE(bool(node));
    std::string message;
    int type = -1;
    const EndToEndResult first = renderNoted(node, &message, &type);
    if (first.skipped) {
        return;
    }
    ASSERT_TRUE(first.ok) << first.error;
    ASSERT_EQ(first.cpu.size(), first.gpu.size());
    EXPECT_EQ(0u, compareImages(first.cpu, first.gpu, ParityTolerance::exact()).mismatches);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_EQ(0u, message.find("Ran on the CPU: ")) << message;
    EXPECT_NE(std::string::npos, message.find("too many times per pixel")) << message;
    const std::string shown = message;

    // The frame is not tried on the GPU again, and the message does not change.
    const EndToEndResult again = renderNoted(node, &message, &type);
    ASSERT_TRUE(again.ok) << again.error;
    EXPECT_FALSE(again.ranInRegion(node));
    for (const auto& reason : again.cpuFallbackReasons) {
        EXPECT_EQ(std::string::npos, reason.first.find("iteration budget")) << "the frame went to the GPU and back again";
    }
    EXPECT_EQ(shown, message);
    ASSERT_EQ(again.cpu.size(), again.gpu.size());
    EXPECT_EQ(0u, compareImages(again.cpu, again.gpu, ParityTolerance::exact()).mismatches);

    ASSERT_TRUE(setKnobValue(node, kImageWrangleParamSnippet, std::string("float total = 0;\n"
                                                                          "for (int i = 0; i < 10; ++i) {\n"
                                                                          "    total += 0.001;\n"
                                                                          "}\n"
                                                                          "@rgba += total;\n")));
    const EndToEndResult fixed = renderNoted(node, &message, &type);
    ASSERT_TRUE(fixed.ok) << fixed.error;
    EXPECT_TRUE(fixed.ranInRegion(node));
    EXPECT_TRUE(fixed.cpuFallbackReasons.empty());
    EXPECT_EQ(std::string(), message);
    ASSERT_EQ(fixed.cpu.size(), fixed.gpu.size());
    EXPECT_EQ(0u, compareImages(fixed.cpu, fixed.gpu, ParityTolerance::resampling()).mismatches);
}

// A snippet with no GPU form runs on the CPU with the CPU's pixels, and the node says which part
// kept it there.
TEST_F(NativeImageWrangleGpuTest, ChrampRunsOnTheCpuAndSaysWhy)
{
    GpuPoolPoisonScope poison;
    NodePtr node = makeChrampWrangle(makeSource());
    ASSERT_TRUE(bool(node));
    std::string message;
    int type = -1;
    const EndToEndResult result = renderNoted(node, &message, &type);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.ranInRegion(node));
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    EXPECT_EQ(0u, compareImages(result.cpu, result.gpu, ParityTolerance::exact()).mismatches);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_EQ(0u, message.find("Ran on the CPU: ")) << message;
    EXPECT_NE(std::string::npos, message.find("chramp")) << message;
}

// The driver's refusal of the shader is met once: the frame that meets it, and every later one,
// run on the CPU and show it, and the compiler is not asked again.
TEST_F(NativeImageWrangleGpuTest, ACompilerRejectionIsReportedOnce)
{
    GpuPoolPoisonScope poison;
    NodePtr node = makeWrangle(makeSource(), "@rgba *= 2.0;\n");
    ASSERT_TRUE(bool(node));
    std::atomic<int> asked(0);
    setImageKernelGpuSourceForTests([&asked](const std::string&) {
        ++asked;

        return std::string(kBrokenShader);
    });
    std::string first;
    std::string second;
    int type = -1;
    const EndToEndResult one = renderNoted(node, &first, &type);
    const int firstType = type;
    const EndToEndResult two = renderNoted(node, &second, &type);
    setImageKernelGpuSourceForTests(nullptr);
    if (one.skipped || two.skipped) {
        return;
    }
    ASSERT_TRUE(one.ok) << one.error;
    ASSERT_TRUE(two.ok) << two.error;
    EXPECT_EQ(1, asked.load());
    // The first frame is placed on the GPU before the compiler is asked, and falls back from there.
    EXPECT_FALSE(one.cpuFallbackReasons.empty());
    ASSERT_EQ(one.cpu.size(), one.gpu.size());
    EXPECT_EQ(0u, compareImages(one.cpu, one.gpu, ParityTolerance::exact()).mismatches);
    EXPECT_FALSE(two.ranInRegion(node));
    EXPECT_EQ((int)eMessageTypeInfo, firstType);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_EQ(0u, first.find("Ran on the CPU: ")) << first;
    EXPECT_NE(std::string::npos, first.find("compiler")) << first;
    EXPECT_EQ(first, second);
    ASSERT_EQ(two.cpu.size(), two.gpu.size());
    EXPECT_EQ(0u, compareImages(two.cpu, two.gpu, ParityTolerance::exact()).mismatches);
}

// Changing the snippet gives the GPU another try, and a snippet that runs there shows nothing.
TEST_F(NativeImageWrangleGpuTest, FixingTheSnippetClearsTheMessage)
{
    GpuPoolPoisonScope poison;
    NodePtr node = makeWrangle(makeSource(), "@rgba *= 2.0;\n");
    ASSERT_TRUE(bool(node));
    setImageKernelGpuSourceForTests([](const std::string&) { return std::string(kBrokenShader); });
    std::string message;
    int type = -1;
    const EndToEndResult rejected = renderNoted(node, &message, &type);
    setImageKernelGpuSourceForTests(nullptr);
    if (rejected.skipped) {
        return;
    }
    ASSERT_TRUE(rejected.ok) << rejected.error;
    ASSERT_FALSE(message.empty());

    ASSERT_TRUE(setKnobValue(node, kImageWrangleParamSnippet, std::string("@rgba *= 3.0;\n")));
    const EndToEndResult fixed = renderNoted(node, &message, &type);
    ASSERT_TRUE(fixed.ok) << fixed.error;
    EXPECT_TRUE(fixed.ranInRegion(node));
    EXPECT_EQ(std::string(), message);

    ASSERT_TRUE(setKnobValue(node, kImageWrangleParamSnippet, std::string(kChramp)));
    ImageWrangle* wrangle = dynamic_cast<ImageWrangle*>(node->getEffectInstance().get());
    ASSERT_TRUE(wrangle != NULL);
    ASSERT_FALSE(wrangle->createParameters().empty());
    const EndToEndResult chramp = renderNoted(node, &message, &type);
    ASSERT_TRUE(chramp.ok) << chramp.error;
    EXPECT_NE(std::string::npos, message.find("chramp")) << message;
}

#endif // NATRON_HAVE_GPU

// With no GPU in use the snippet runs on the CPU for want of one, which is nothing to warn of.
TEST_F(NativeImageWrangleGpuTest, NoMessageWithoutAGpu)
{
    NodePtr node = makeChrampWrangle(makeSource());
    ASSERT_TRUE(bool(node));
    GpuPlacementOffGuard off;
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, RectI(0, 0, kParitySourceWidth, kParitySourceHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    int type = -1;
    EXPECT_EQ(std::string(), messageOf(node, &type));
}
