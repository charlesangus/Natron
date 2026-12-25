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
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/MaskTrace.h"
#include "Engine/Ai/ModelPackage.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/Ai/Segmentation.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

struct Disc {
    double cx, cy, radius;
};

bool
inDisc(const Disc& d,
       int x,
       int y)
{
    const double dx = x + 0.5 - d.cx;
    const double dy = y + 0.5 - d.cy;

    return dx * dx + dy * dy <= d.radius * d.radius;
}

// White discs on black, packed RGB, top row first.
std::vector<uint8_t>
discImage(int width,
          int height,
          const std::vector<Disc>& discs)
{
    std::vector<uint8_t> rgb((size_t)width * height * 3, 0);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            for (const Disc& d : discs) {
                if (inDisc(d, x, y)) {
                    uint8_t* p = &rgb[((size_t)y * width + x) * 3];
                    p[0] = p[1] = p[2] = 255;
                }
            }
        }
    }

    return rgb;
}

double
iouWithDisc(const std::vector<float>& mask,
            int width,
            int height,
            const Disc& disc,
            float threshold = 0.5f)
{
    std::size_t intersection = 0, unionCount = 0;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const bool a = mask[(size_t)y * width + x] > threshold;
            const bool b = inDisc(disc, x, y);
            intersection += (a && b) ? 1 : 0;
            unionCount += (a || b) ? 1 : 0;
        }
    }

    return unionCount ? (double)intersection / (double)unionCount : 0.;
}

// The prompt-encoder weights beside the fake SAM decoder in Tests/fixtures/ai.
const char* const kSamWeights = "seg-sam-prompt-encoder.bin";

// The fake SAM decoder's object logit per unit of mean live prompt embedding (make-test-models.py).
const double kSamPromptGain = 0.25;

const std::string kSamAttributes = std::string(",\"prompt_points\":32,\"prompt_encoder\":\"") + kSamWeights + "\"";

ModelConfig
fakeConfig(const char* arch,
           const std::string& attributes = std::string())
{
    ModelConfig config;

    config.id = std::string("test-") + arch;
    config.task = "mask";
    config.arch = arch;
    config.attributesJson = "{\"input_size\":64" + attributes + "}";

    return config;
}

std::unique_ptr<Segmenter>
fakeSegNext()
{
    return std::unique_ptr<Segmenter>(new Segmenter(AiTest::modelPath("seg-segnext-encoder.onnx"),
                                                    AiTest::modelPath("seg-segnext-decoder.onnx"),
                                                    fakeConfig("segnext", ",\"click_radius\":5"), AiTest::cpuOptions(), AiTest::openVinoBackend()));
}

std::unique_ptr<Segmenter>
fakeSam(const std::string& attributes = kSamAttributes,
        const char* decoder = "seg-sam-decoder.onnx")
{
    return std::unique_ptr<Segmenter>(new Segmenter(AiTest::modelPath("seg-sam-encoder.onnx"),
                                                    AiTest::modelPath(decoder),
                                                    fakeConfig("sam2", attributes), AiTest::cpuOptions(), AiTest::openVinoBackend()));
}

// What the call throws as AiError, or an empty string when it does not.
std::string
aiErrorOf(const std::function<void()>& call)
{
    try {
        call();
    } catch (const AiError& e) {
        return e.what();
    }

    return std::string();
}

QJsonValue
jsonField(const QJsonObject& object,
          const char* name)
{
    return object.value(QLatin1String(name));
}

// tools/ai/make-test-models.py's encodings of a few prompt sets by tools/ai/bench-inference.py.
QJsonObject
promptsGolden()
{
    QFile file(QString::fromStdString(AiTest::modelPath("seg-prompts-golden.json")));

    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject();
    }

    return QJsonDocument::fromJson(file.readAll()).object();
}

SegmentationKey
key(uint64_t hash,
    double frame = 1.)
{
    SegmentationKey k;

    k.imageHash = hash;
    k.frame = frame;
    k.modelId = "test";

    return k;
}

SegmentationPoint
point(float x,
      float y,
      int label = SegmentationPoint::eLabelPositive)
{
    SegmentationPoint p;

    p.x = x;
    p.y = y;
    p.label = label;

    return p;
}

// [x, y, label] triples.
std::vector<SegmentationPoint>
goldenPoints(const QJsonArray& array)
{
    std::vector<SegmentationPoint> points;

    for (const QJsonValue& value : array) {
        const QJsonArray triple = value.toArray();
        points.push_back(point((float)triple.at(0).toDouble(), (float)triple.at(1).toDouble(), triple.at(2).toInt()));
    }

    return points;
}

// The fake SAM decoder's inputs for the prompt tensors, on an all-zero image with no mask feedback.
std::map<std::string, Tensor>
samDecoderInputs(const Tensor& embeddings,
                 const Tensor& bias)
{
    std::map<std::string, Tensor> inputs;

    inputs["image_embed"] = Tensor(std::vector<int64_t> { 1, 1, 64, 64 });
    inputs["high_res_feats_0"] = Tensor(std::vector<int64_t> { 1, 3, 64, 64 });
    inputs["sparse_embeddings"] = embeddings;
    inputs["sparse_bias"] = bias;
    inputs["mask_input"] = Tensor(std::vector<int64_t> { 1, 1, 16, 16 });
    inputs["has_mask_input"] = Tensor(std::vector<int64_t> { 1 });

    return inputs;
}

// The largest distance of the object mask (channel 1 of masks) from value.
double
objectMaskError(const Tensor& masks,
                double value)
{
    const std::size_t plane = (std::size_t)masks.dim(2) * masks.dim(3);
    const float* object = masks.data() + plane;
    double error = 0.;

    for (std::size_t i = 0; i < plane; ++i) {
        error = std::max(error, std::fabs((double)object[i] - value));
    }

    return error;
}

// The traced outlines' matte (holes cut out), sampled at pixel centres of a width x height grid.
std::vector<bool>
rasterizeContours(const std::vector<MaskTrace::Contour>& contours,
                  int width,
                  int height)
{
    const int samples = 16;
    std::vector<std::vector<MaskTrace::Point>> polygons;

    for (const MaskTrace::Contour& contour : contours) {
        std::vector<MaskTrace::Point> poly;
        const std::size_t n = contour.points.size();
        for (std::size_t k = 0; k < n; ++k) {
            const MaskTrace::CurvePoint& a = contour.points[k];
            const MaskTrace::CurvePoint& b = contour.points[(k + 1) % n];
            for (int s = 0; s < samples; ++s) {
                const double t = (double)s / samples;
                const double m = 1. - t;
                MaskTrace::Point p;
                p.x = m * m * m * a.position.x + 3. * m * m * t * a.right.x + 3. * m * t * t * b.left.x + t * t * t * b.position.x;
                p.y = m * m * m * a.position.y + 3. * m * m * t * a.right.y + 3. * m * t * t * b.left.y + t * t * t * b.position.y;
                poly.push_back(p);
            }
        }
        polygons.push_back(poly);
    }

    std::vector<bool> inside((size_t)width * height, false);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            bool inOutline = false, inHole = false;
            for (std::size_t c = 0; c < contours.size(); ++c) {
                const std::vector<MaskTrace::Point>& poly = polygons[c];
                bool hit = false;
                for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
                    if (((poly[i].y > y) != (poly[j].y > y))
                        && (x < (poly[j].x - poly[i].x) * (y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)) {
                        hit = !hit;
                    }
                }
                if (hit) {
                    (contours[c].isHole ? inHole : inOutline) = true;
                }
            }
            inside[(size_t)y * width + x] = inOutline && !inHole;
        }
    }

    return inside;
}

double
iou(const std::vector<bool>& a,
    const std::vector<bool>& b)
{
    std::size_t both = 0, either = 0;

    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        both += (a[i] && b[i]) ? 1 : 0;
        either += (a[i] || b[i]) ? 1 : 0;
    }

    return either ? (double)both / (double)either : 0.;
}

class AiSegmentation
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(AiTest::openVinoBackend()->available()) << AiTest::openVinoBackend()->unavailableReason();
    }
};

} // namespace

TEST(AiSegmentationConfig, ArchitectureComesFromConfig)
{
    EXPECT_EQ(Segmenter::Arch::eSegNext, Segmenter::archFromConfig(fakeConfig("segnext")));
    EXPECT_EQ(Segmenter::Arch::eSam, Segmenter::archFromConfig(fakeConfig("sam2")));
    EXPECT_EQ(Segmenter::Arch::eSam, Segmenter::archFromConfig(fakeConfig("sam")));
    EXPECT_THROW(Segmenter::archFromConfig(fakeConfig("nafnet")), AiError);
}

TEST_F(AiSegmentation, SegNextMaskMatchesTheObject)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();
    ASSERT_TRUE(bool(seg));
    EXPECT_FALSE(seg->supportsBoxes());
    EXPECT_EQ(64, seg->inputSize());

    const Disc disc = { 30., 26., 14. };
    const std::vector<uint8_t> image = discImage(64, 64, { disc });
    EXPECT_FALSE(seg->encode(image.data(), 64, 64, key(1)));
    ASSERT_EQ(64, seg->encodedWidth());
    ASSERT_EQ(64, seg->encodedHeight());

    const std::vector<float> mask = seg->segment({ point(30.f, 26.f) }, {}, 0.5f);
    ASSERT_EQ((size_t)64 * 64, mask.size());
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
}

namespace {

// The SegNext fixtures installed as one model in both formats, under the package names its entry
// gives them, so AiSessionOptions::forModel() finds each ncnn graph's ONNX counterpart.
class TwoFormatSegNext {
public:
    TwoFormatSegNext()
        : root(std::filesystem::temp_directory_path() / ("natron-ai-seg-formats-" + std::to_string((long long)::getpid())))
    {
        std::filesystem::create_directories(root / "seg-onnx");
        std::filesystem::create_directories(root / "seg-ncnn");
        for (const char* half : { "encoder", "decoder" }) {
            const std::string fixture = std::string("seg-segnext-") + half;
            install(fixture + ".onnx", root / "seg-onnx" / (std::string(half) + ".onnx"));
            install(fixture + ".ncnn.param", root / "seg-ncnn" / (std::string(half) + ".ncnn.param"));
            install(fixture + ".ncnn.bin", root / "seg-ncnn" / (std::string(half) + ".ncnn.bin"));
        }
        entry.id = "test-segnext";
        AiModelPackageRef onnx;
        onnx.package = "seg-onnx";
        onnx.files = { "encoder.onnx", "decoder.onnx" };
        entry.packages[AiModelFormat::eOnnx] = onnx;
        AiModelPackageRef ncnn;
        ncnn.package = "seg-ncnn";
        ncnn.files = { "encoder.ncnn.param", "encoder.ncnn.bin", "decoder.ncnn.param", "decoder.ncnn.bin" };
        entry.packages[AiModelFormat::eNcnn] = ncnn;
    }

    ~TwoFormatSegNext()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    TwoFormatSegNext(const TwoFormatSegNext&) = delete;
    TwoFormatSegNext& operator=(const TwoFormatSegNext&) = delete;

    std::string file(const char* package,
                     const char* name) const
    {
        return (root / package / name).string();
    }

    std::vector<std::string> onnxFiles() const
    {
        return { file("seg-onnx", "encoder.onnx"), file("seg-onnx", "decoder.onnx") };
    }

    // A resolution lists only the .ncnn.param of each ncnn graph.
    std::vector<std::string> ncnnFiles() const
    {
        return { file("seg-ncnn", "encoder.ncnn.param"), file("seg-ncnn", "decoder.ncnn.param") };
    }

    // pnnx writes Input layers without their sizes, so ncnn reports such inputs fully dynamic.
    void stripNcnnDecoderInputSizes() const
    {
        setNcnnDecoderInputSizes(std::string(), std::string());
    }

    // Replaces the sizes the decoder's Input layer named input declares (every Input layer's for
    // an empty name) with sizes, in ncnn's "0=w 1=h 2=c" form.
    void setNcnnDecoderInputSizes(const std::string& input,
                                  const std::string& sizes) const
    {
        const std::string path = file("seg-ncnn", "decoder.ncnn.param");
        std::ifstream in(path);
        std::string out;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream fields(line);
            std::string type;
            if ((fields >> type) && (type == "Input")) {
                std::string name, bottoms, tops, top;
                fields >> name >> bottoms >> tops >> top;
                if (input.empty() || (name == input)) {
                    line = type + " " + name + " " + bottoms + " " + tops + " " + top + (sizes.empty() ? "" : " " + sizes);
                }
            }
            out += line + "\n";
        }
        in.close();
        std::ofstream(path, std::ios::trunc) << out;
    }

    const std::filesystem::path root;
    AiModelEntry entry;

private:
    static void install(const std::string& fixture,
                        const std::filesystem::path& to)
    {
        std::filesystem::copy_file(AiTest::modelPath(fixture.c_str()), to, std::filesystem::copy_options::overwrite_existing);
    }
};

void
expectSegNextMask(Segmenter& seg)
{
    const Disc disc = { 30., 26., 14. };
    const std::vector<uint8_t> image = discImage(64, 64, { disc });
    seg.encode(image.data(), 64, 64, key(1));
    const std::vector<float> mask = seg.segment({ point(30.f, 26.f) }, {}, 0.5f);
    ASSERT_EQ((size_t)64 * 64, mask.size());
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
}

} // namespace

TEST_F(AiSegmentation, TheDecoderRunsInItsEncodersFormatOnTheCpu)
{
    const AiTest::EnabledAi enabled;
    ASSERT_TRUE(InferenceBackend::openvino()->available()) << InferenceBackend::openvino()->unavailableReason();
    const TwoFormatSegNext model;
    const ModelConfig config = fakeConfig("segnext", ",\"click_radius\":5");

    const Segmenter::Graphs ncnn = Segmenter::route(model.entry, model.ncnnFiles());
    EXPECT_EQ(model.file("seg-ncnn", "encoder.ncnn.param"), ncnn.encoderPath);
    EXPECT_EQ(model.file("seg-ncnn", "decoder.ncnn.param"), ncnn.decoderPath);
    EXPECT_EQ(model.file("seg-onnx", "encoder.onnx"), ncnn.encoderOptions.cpuModelPath);
    EXPECT_EQ(model.file("seg-onnx", "decoder.onnx"), ncnn.decoderOnnxPath);
    EXPECT_EQ(eAiDeviceCpu, ncnn.decoderOptions.device);
    EXPECT_EQ(std::string(), ncnn.decoderOptions.cpuModelPath);

    // Without a GPU the ncnn encoder runs its ONNX counterpart, and the decoder follows it.
    Segmenter::Graphs onnxRoute = ncnn;
    onnxRoute.encoderOptions.device = eAiDeviceCpu;
    {
        Segmenter seg(onnxRoute, config);
        EXPECT_EQ(model.file("seg-onnx", "encoder.onnx"), seg.encoderSession()->modelPath());
        EXPECT_EQ(model.file("seg-onnx", "decoder.onnx"), seg.decoderSession()->modelPath());
        EXPECT_EQ(InferenceBackend::openvino().get(), seg.decoderSession()->backend().get());
        EXPECT_EQ(eAiDeviceCpu, seg.decoderSession()->device());
        expectSegNextMask(seg);
    }
    onnxRoute.decoderOnnxPath.clear();
    EXPECT_THROW(Segmenter thrown(onnxRoute, config), AiError) << "an ONNX encoder cannot feed an ncnn decoder";

    Segmenter::Graphs ncnnRoute = ncnn;
    ncnnRoute.encoderOptions.device = eAiDeviceCpu;
    ncnnRoute.encoderOptions.cpuModelPath.clear();
    {
        Segmenter seg(ncnnRoute, config);
        EXPECT_EQ(ncnn.encoderPath, seg.encoderSession()->modelPath());
        EXPECT_EQ(ncnn.decoderPath, seg.decoderSession()->modelPath());
        EXPECT_EQ(InferenceBackend::ncnn().get(), seg.decoderSession()->backend().get());
        EXPECT_EQ(eAiDeviceCpu, seg.decoderSession()->device());
        expectSegNextMask(seg);
    }

    if (AiTest::haveVulkan()) {
        Segmenter::Graphs vulkan = ncnn;
        vulkan.encoderOptions.device = eAiDeviceVulkan;
        vulkan.encoderOptions.gpuIndex = 0;
        Segmenter seg(vulkan, config);
        EXPECT_EQ(ncnn.encoderPath, seg.encoderSession()->modelPath());
        EXPECT_EQ(ncnn.decoderPath, seg.decoderSession()->modelPath());
        EXPECT_EQ(eAiDeviceCpu, seg.decoderSession()->device()) << "the decoder stays on the CPU";
        expectSegNextMask(seg);
    }

    Segmenter::Graphs onnx = Segmenter::route(model.entry, model.onnxFiles());
    EXPECT_EQ(std::string(), onnx.decoderOnnxPath);
    onnx.encoderOptions.device = eAiDeviceCpu;
    Segmenter seg(onnx, config);
    EXPECT_EQ(onnx.encoderPath, seg.encoderSession()->modelPath());
    EXPECT_EQ(onnx.decoderPath, seg.decoderSession()->modelPath());
    EXPECT_EQ(seg.encoderSession()->backend().get(), seg.decoderSession()->backend().get());
    expectSegNextMask(seg);
}

TEST_F(AiSegmentation, TheGraphsOfAModelFollowTheGpuIndexInPreferences)
{
    const AiTest::EnabledAi enabled;
    const TwoFormatSegNext model;
    const KnobIntPtr gpuIndex = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobInt>("AIGpuIndex");
    ASSERT_TRUE(bool(gpuIndex));
    const int was = gpuIndex->getValue();

    gpuIndex->setValue(0);
    const Segmenter::Graphs first = Segmenter::route(model.entry, model.ncnnFiles());
    EXPECT_TRUE(first == Segmenter::route(model.entry, model.ncnnFiles()));
    gpuIndex->setValue(1);
    const Segmenter::Graphs second = Segmenter::route(model.entry, model.ncnnFiles());
    EXPECT_TRUE(first != second) << "a segmenter made from the first graphs must not be reused";
    EXPECT_TRUE(first != Segmenter::route(model.entry, model.onnxFiles()));
    gpuIndex->setValue(was);
}

TEST_F(AiSegmentation, AGpuEncoderOutOfMemoryHandsOverToItsOnnxCounterpartOnTheCpu)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    const AiTest::EnabledAi enabled;
    InferenceSession::clearCache();
    const TwoFormatSegNext model;
    const ModelConfig config = fakeConfig("segnext", ",\"click_radius\":5");
    Segmenter::Graphs vulkan = Segmenter::route(model.entry, model.ncnnFiles());
    vulkan.encoderOptions.device = eAiDeviceVulkan;
    vulkan.encoderOptions.gpuIndex = 0;

    int gpuRuns = 0;
    AiTest::InjectorGuard guard([&gpuRuns](const InferenceSession& session, const std::vector<std::vector<int64_t>>&) {
        if (!session.isGpu()) {
            return std::string();
        }
        ++gpuRuns;

        return std::string("ncnn ran out of memory");
    });
    {
        Segmenter seg(vulkan, config);
        const std::shared_ptr<InferenceSession> gpu = seg.encoderSession();
        ASSERT_TRUE(gpu->isGpu());
        expectSegNextMask(seg);
        EXPECT_EQ(1, gpuRuns);
        EXPECT_EQ(model.file("seg-onnx", "encoder.onnx"), seg.encoderSession()->modelPath());
        EXPECT_EQ(model.file("seg-onnx", "decoder.onnx"), seg.decoderSession()->modelPath());
        EXPECT_EQ(InferenceBackend::openvino().get(), seg.encoderSession()->backend().get());
        EXPECT_EQ(eAiDeviceCpu, seg.encoderSession()->device());
        EXPECT_EQ(seg.encoderSession().get(), gpu->cpuFallback().get());
    }

    Segmenter reopened(vulkan, config);
    EXPECT_EQ(model.file("seg-onnx", "encoder.onnx"), reopened.encoderSession()->modelPath()) << "the GPU is not tried again";
    expectSegNextMask(reopened);
    EXPECT_EQ(1, gpuRuns);
    InferenceSession::clearCache();
}

TEST_F(AiSegmentation, AnNcnnDecoderWithoutDeclaredInputSizesOpens)
{
    const AiTest::EnabledAi enabled;
    const TwoFormatSegNext model;
    model.stripNcnnDecoderInputSizes();
    InferenceSession::clearCache();
    const ModelConfig config = fakeConfig("segnext", ",\"click_radius\":5");

    Segmenter::Graphs ncnn = Segmenter::route(model.entry, model.ncnnFiles());
    ncnn.encoderOptions.device = eAiDeviceCpu;
    ncnn.encoderOptions.cpuModelPath.clear();
    for (const AiTensorInfo& input : InferenceSession::open(ncnn.decoderPath, ncnn.decoderOptions, InferenceBackend::ncnn())->inputs()) {
        EXPECT_EQ((std::vector<int64_t> { -1, -1, -1, -1 }), input.shape) << input.name;
    }
    Segmenter seg(ncnn, config);
    EXPECT_EQ(ncnn.decoderPath, seg.decoderSession()->modelPath());
    expectSegNextMask(seg);
}

TEST_F(AiSegmentation, AnNcnnDecoderDeclaringTheWrongInputSizeIsRefused)
{
    const AiTest::EnabledAi enabled;
    const TwoFormatSegNext model;
    model.setNcnnDecoderInputSizes("click_maps", "0=32 1=32 2=2");
    InferenceSession::clearCache();
    const ModelConfig config = fakeConfig("segnext", ",\"click_radius\":5");

    Segmenter::Graphs ncnn = Segmenter::route(model.entry, model.ncnnFiles());
    ncnn.encoderOptions.device = eAiDeviceCpu;
    ncnn.encoderOptions.cpuModelPath.clear();
    const std::string error = aiErrorOf([&ncnn, &config] { Segmenter seg(ncnn, config); });
    EXPECT_NE(std::string::npos, error.find("click_maps shaped [-1x2x32x32]")) << error;
    EXPECT_NE(std::string::npos, error.find("[1, 2, 64, 64] was expected")) << error;
    InferenceSession::clearCache();
}

TEST_F(AiSegmentation, NonSquareImagesAreCroppedBackFromThePadding)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();

    // Wider than tall: the encoder sees it top-left in a padded square, at scale 1.
    const Disc disc = { 40., 18., 12. };
    const std::vector<uint8_t> image = discImage(64, 40, { disc });
    seg->encode(image.data(), 64, 40, key(1));
    const std::vector<float> mask = seg->segment({ point(40.f, 18.f) }, {}, 0.5f);
    ASSERT_EQ((size_t)64 * 40, mask.size());
    EXPECT_GT(iouWithDisc(mask, 64, 40, disc), 0.95);

    // Larger than the input size: downscaled to it, and the mask upscaled back.
    const Disc big = { 60., 40., 24. };
    const std::vector<uint8_t> large = discImage(96, 72, { big });
    seg->encode(large.data(), 96, 72, key(2));
    const std::vector<float> largeMask = seg->segment({ point(60.f, 40.f) }, {}, 0.5f);
    ASSERT_EQ((size_t)96 * 72, largeMask.size());
    EXPECT_GT(iouWithDisc(largeMask, 96, 72, big), 0.9);
}

TEST_F(AiSegmentation, EncodingsAreCachedByKey)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();
    const std::vector<uint8_t> image = discImage(64, 64, { { 30., 26., 14. } });

    EXPECT_FALSE(seg->encode(image.data(), 64, 64, key(1)));
    EXPECT_EQ(1u, seg->encoderRuns());
    EXPECT_EQ(0u, seg->cacheHits());

    // Moving the prompts or returning to an image leaves the encoder alone.
    EXPECT_TRUE(seg->encode(image.data(), 64, 64, key(1)));
    seg->segment({ point(30.f, 26.f) }, {}, 0.5f);
    seg->segment({ point(25.f, 20.f), point(2.f, 2.f, SegmentationPoint::eLabelNegative) }, {}, 0.5f);
    EXPECT_EQ(1u, seg->encoderRuns());
    EXPECT_EQ(1u, seg->cacheHits());

    // Another frame is another encoding.
    EXPECT_FALSE(seg->encode(image.data(), 64, 64, key(1, 2.)));
    EXPECT_EQ(2u, seg->encoderRuns());
    EXPECT_TRUE(seg->select(key(1)));
    EXPECT_EQ(2u, seg->cacheHits());
    EXPECT_TRUE(seg->currentKey() == key(1));

    // Past the capacity the least recently used goes: key(1, 2.) here.
    for (uint64_t h = 10; h < 10 + Segmenter::kCacheCapacity - 1; ++h) {
        seg->encode(image.data(), 64, 64, key(h));
    }
    EXPECT_TRUE(seg->isCached(key(1)));
    EXPECT_FALSE(seg->isCached(key(1, 2.)));
    EXPECT_FALSE(seg->select(key(1, 2.)));
}

TEST(AiSegmentationScaling, InferenceSizesNeverUpscale)
{
    int w = 0, h = 0;

    SegmentationScaling::inferenceSize(3840, 2160, SegmentationResolution::eFull, &w, &h);
    EXPECT_EQ(3840, w);
    EXPECT_EQ(2160, h);
    SegmentationScaling::inferenceSize(3840, 2160, SegmentationResolution::eHalf, &w, &h);
    EXPECT_EQ(1920, w);
    EXPECT_EQ(1080, h);
    SegmentationScaling::inferenceSize(3840, 2160, SegmentationResolution::eQuarter, &w, &h);
    EXPECT_EQ(960, w);
    EXPECT_EQ(540, h);
    SegmentationScaling::inferenceSize(3840, 2160, SegmentationResolution::e1K, &w, &h);
    EXPECT_EQ(1024, w);
    EXPECT_EQ(576, h);
    SegmentationScaling::inferenceSize(3840, 2160, SegmentationResolution::e2K, &w, &h);
    EXPECT_EQ(2048, w);
    EXPECT_EQ(1152, h);
    // The long edge is the one capped, tall images included.
    SegmentationScaling::inferenceSize(4320, 8192, SegmentationResolution::e4K, &w, &h);
    EXPECT_EQ(2160, w);
    EXPECT_EQ(4096, h);

    // An image already within the cap keeps its size.
    SegmentationScaling::inferenceSize(1920, 1080, SegmentationResolution::e2K, &w, &h);
    EXPECT_EQ(1920, w);
    EXPECT_EQ(1080, h);
    SegmentationScaling::inferenceSize(2048, 858, SegmentationResolution::e4K, &w, &h);
    EXPECT_EQ(2048, w);
    EXPECT_EQ(858, h);

    // Tiny images keep a pixel.
    SegmentationScaling::inferenceSize(3, 1, SegmentationResolution::eQuarter, &w, &h);
    EXPECT_EQ(1, w);
    EXPECT_EQ(1, h);
}

TEST(AiSegmentationScaling, CoordinatesMapPixelCentres)
{
    // Pixel edges line up: the left edge of a 400-pixel row is the left edge of its 100-pixel copy.
    EXPECT_FLOAT_EQ(-0.5f, SegmentationScaling::mapCoordinate(-0.5f, 400, 100));
    EXPECT_FLOAT_EQ(99.5f, SegmentationScaling::mapCoordinate(399.5f, 400, 100));
    EXPECT_FLOAT_EQ(1.5f, SegmentationScaling::mapCoordinate(7.5f, 400, 100));
    EXPECT_FLOAT_EQ(7.5f, SegmentationScaling::mapCoordinate(SegmentationScaling::mapCoordinate(7.5f, 400, 100), 100, 400));
    EXPECT_FLOAT_EQ(12.25f, SegmentationScaling::mapCoordinate(12.25f, 64, 64));
}

TEST(AiSegmentationScaling, ResamplingAveragesAreasAndUpsamplesSmoothly)
{
    // A 4x2 two-channel image down to 2x1: each output pixel is the mean of its 2x2 block.
    // Channel 0 holds 0, 2, 4, 6 on the top row and 8, 10, 12, 14 below; channel 1 is 1 throughout.
    std::vector<float> src;
    for (int i = 0; i < 8; ++i) {
        src.push_back(2.f * i);
        src.push_back(1.f);
    }
    const std::vector<float> down = SegmentationScaling::resample(src.data(), 4, 2, 2, 2, 1);
    ASSERT_EQ(4u, down.size());
    EXPECT_FLOAT_EQ(5.f, down[0]);
    EXPECT_FLOAT_EQ(1.f, down[1]);
    EXPECT_FLOAT_EQ(9.f, down[2]);
    EXPECT_FLOAT_EQ(1.f, down[3]);

    // A non-integer ratio keeps a flat image flat.
    const std::vector<float> flat((size_t)7 * 5, 0.25f);
    for (float v : SegmentationScaling::resample(flat.data(), 7, 5, 1, 3, 2)) {
        EXPECT_NEAR(0.25, v, 1e-6);
    }
    // Wider and shorter at once, as an anamorphic plate gives.
    const std::vector<float> both = SegmentationScaling::resample(flat.data(), 7, 5, 1, 14, 2);
    ASSERT_EQ((size_t)14 * 2, both.size());
    for (float v : both) {
        EXPECT_NEAR(0.25, v, 1e-6);
    }

    // The mask upsampling is bilinear: a step becomes a ramp, its 0.5 crossing where the step was.
    const std::vector<float> step = { 0.f, 0.f, 1.f, 1.f };
    const std::vector<float> up = SegmentationScaling::upsampleMask(step, 4, 1, 16, 1);
    ASSERT_EQ(16u, up.size());
    EXPECT_FLOAT_EQ(0.f, up[0]);
    EXPECT_FLOAT_EQ(1.f, up[15]);
    EXPECT_GT(up[8], 0.5f);
    EXPECT_LT(up[7], 0.5f);
    for (int i = 1; i < 16; ++i) {
        EXPECT_GE(up[i], up[i - 1]);
    }
    EXPECT_GT(up[7], 0.f);
    EXPECT_LT(up[8], 1.f);
}

TEST(AiSegmentationScaling, ResolutionIsPartOfTheKey)
{
    SegmentationKey full = key(1);
    SegmentationKey quarter = key(1);

    quarter.resolution = SegmentationResolution::eQuarter;
    EXPECT_FALSE(full == quarter);
    quarter.resolution = SegmentationResolution::eFull;
    EXPECT_TRUE(full == quarter);
}

/*
 * The same object segmented on the full image and on a quarter-size copy, the latter's prompt
 * mapped down and its mask upsampled back, traces to outlines that cover the same full-resolution
 * pixels.
 */
TEST_F(AiSegmentation, QuarterResolutionTracesTheSameOutlineAtFullResolution)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();
    const int w = 256, h = 160;
    // Off centre, in a wide image, so that a mapping error shows as a shift.
    const Disc disc = { 150., 70., 50. };
    const std::vector<uint8_t> image = discImage(w, h, { disc });
    const SegmentationPoint click = point(150.f, 70.f);

    SegmentationKey fullKey = key(1);
    EXPECT_FALSE(seg->encode(image.data(), w, h, fullKey));
    const std::vector<float> fullMask = seg->segment({ click }, {}, 0.5f);
    ASSERT_EQ((size_t)w * h, fullMask.size());

    int qw = 0, qh = 0;
    SegmentationScaling::inferenceSize(w, h, SegmentationResolution::eQuarter, &qw, &qh);
    ASSERT_EQ(64, qw);
    ASSERT_EQ(40, qh);
    std::vector<float> rgbFloat(image.begin(), image.end());
    const std::vector<float> small = SegmentationScaling::resample(rgbFloat.data(), w, h, 3, qw, qh);
    std::vector<uint8_t> smallRgb(small.size());
    for (std::size_t i = 0; i < small.size(); ++i) {
        smallRgb[i] = (uint8_t)std::lround(std::min(255.f, std::max(0.f, small[i])));
    }
    SegmentationKey quarterKey = key(1);
    quarterKey.resolution = SegmentationResolution::eQuarter;
    EXPECT_FALSE(seg->encode(smallRgb.data(), qw, qh, quarterKey));
    EXPECT_EQ(2u, seg->encoderRuns());
    EXPECT_EQ(qw, seg->encodedWidth());

    const SegmentationPoint smallClick = point(SegmentationScaling::mapCoordinate(click.x, w, qw),
                                               SegmentationScaling::mapCoordinate(click.y, h, qh));
    const std::vector<float> quarterMask = SegmentationScaling::upsampleMask(seg->segment({ smallClick }, {}, 0.5f), qw, qh, w, h);
    ASSERT_EQ((size_t)w * h, quarterMask.size());
    EXPECT_GT(iouWithDisc(quarterMask, w, h, disc), 0.9);

    MaskTrace::Options options;
    const std::vector<MaskTrace::Contour> fullOutline = MaskTrace::trace(fullMask, w, h, options);
    const std::vector<MaskTrace::Contour> quarterOutline = MaskTrace::trace(quarterMask, w, h, options);
    ASSERT_EQ(1u, fullOutline.size());
    ASSERT_EQ(1u, quarterOutline.size());
    EXPECT_GT(iou(rasterizeContours(fullOutline, w, h), rasterizeContours(quarterOutline, w, h)), 0.9);

    // Going back to the full resolution is a cache hit.
    EXPECT_TRUE(seg->encode(image.data(), w, h, fullKey));
    EXPECT_EQ(2u, seg->encoderRuns());
}

TEST_F(AiSegmentation, SegNextRefusesBoxes)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();
    const std::vector<uint8_t> image = discImage(64, 64, { { 30., 26., 14. } });

    seg->encode(image.data(), 64, 64, key(1));
    SegmentationBox box;
    box.x1 = 10.f;
    box.y1 = 10.f;
    box.x2 = 50.f;
    box.y2 = 45.f;
    EXPECT_THROW(seg->decode({}, { box }), AiError);
    EXPECT_THROW(seg->segment({}, { box }, 0.5f), AiError);
}

TEST_F(AiSegmentation, DecodingWithoutAnEncodingFails)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();

    EXPECT_FALSE(seg->hasEncoding());
    EXPECT_THROW(seg->decode({ point(1.f, 1.f) }), AiError);
}

TEST_F(AiSegmentation, SamRoutesEncoderOutputsAndPicksTheBestMask)
{
    // The fake SAM encoder lists its outputs in another order, and one under a longer name, than
    // its decoder takes them; a wrong routing feeds a 3-channel tensor to a 1-channel input.
    std::unique_ptr<Segmenter> seg = fakeSam();
    ASSERT_TRUE(bool(seg));
    EXPECT_TRUE(seg->supportsBoxes());

    const Disc disc = { 30., 26., 14. };
    const std::vector<uint8_t> image = discImage(64, 64, { disc });
    seg->encode(image.data(), 64, 64, key(1));

    // Of the inverse, the object and the empty mask, the predicted IoU picks the object.
    std::vector<float> mask = seg->decode({ point(30.f, 26.f) });
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
    // A second decode feeds back the low-resolution mask.
    mask = seg->decode({ point(30.f, 26.f) });
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);

    SegmentationBox box;
    box.x1 = 14.f;
    box.y1 = 10.f;
    box.x2 = 46.f;
    box.y2 = 42.f;
    mask = seg->segment({}, { box }, 0.5f);
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
}

TEST_F(AiSegmentation, ASamDecoderWithoutDeclaredSizesUsesTheInputGrid)
{
    const std::shared_ptr<InferenceSession> decoder = InferenceSession::open(AiTest::modelPath("seg-sam-decoder-dynamic.onnx"), AiTest::cpuOptions(), AiTest::openVinoBackend());
    ASSERT_TRUE(decoder != nullptr);
    bool sawMaskInput = false;
    for (const AiTensorInfo& input : decoder->inputs()) {
        if (input.name == "mask_input") {
            sawMaskInput = true;
            EXPECT_EQ(-1, input.shape.at(2));
            EXPECT_EQ(-1, input.shape.at(3));
        }
    }
    EXPECT_TRUE(sawMaskInput);
    ASSERT_EQ(3u, decoder->outputs().size());

    std::unique_ptr<Segmenter> seg = fakeSam(kSamAttributes, "seg-sam-decoder-dynamic.onnx");
    ASSERT_TRUE(bool(seg));
    EXPECT_EQ(64 / 4, seg->prevMaskSize());

    const Disc disc = { 30., 26., 14. };
    const std::vector<uint8_t> image = discImage(64, 64, { disc });
    seg->encode(image.data(), 64, 64, key(1));
    std::vector<float> mask = seg->decode({ point(30.f, 26.f) });
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
    mask = seg->decode({ point(30.f, 26.f) });
    EXPECT_GT(iouWithDisc(mask, 64, 64, disc), 0.95);
}

TEST(AiSegmentationPrompts, SamWeightsFileIsReadAndCheckedForSize)
{
    const std::vector<uint8_t> bytes = AiTest::fixtureBytes(kSamWeights);
    ASSERT_EQ(212u, bytes.size());

    const SamPromptWeights weights = SegmentationPrompts::parseSamWeights(bytes, kSamWeights);
    EXPECT_EQ(8, weights.embedDim);
    EXPECT_EQ(4, weights.numFrequencies);
    EXPECT_EQ(4, weights.numLabels);
    ASSERT_EQ(8u, weights.gaussian.size());
    EXPECT_FLOAT_EQ(0.25f, weights.gaussian[0]);
    EXPECT_FLOAT_EQ(0.5f, weights.gaussian[4]);
    ASSERT_EQ(32u, weights.pointEmbeddings.size());
    EXPECT_FLOAT_EQ(0.5f, weights.pointEmbeddings[8]);
    ASSERT_EQ(8u, weights.notAPoint.size());
    EXPECT_FLOAT_EQ(1.f, weights.notAPoint[0]);
    EXPECT_FLOAT_EQ(0.5625f, weights.notAPoint[7]);

    std::vector<uint8_t> broken(bytes.begin(), bytes.end() - 4);
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(broken, "short"), AiError);
    broken = bytes;
    broken.push_back(0);
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(broken, "long"), AiError);
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 12), "header"), AiError);
    broken = bytes;
    broken[0] = 'X';
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(broken, "magic"), AiError);
    broken = bytes;
    broken[4] = 2;
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(broken, "version"), AiError);
    broken = bytes;
    broken[16] = 3;
    EXPECT_THROW(SegmentationPrompts::parseSamWeights(broken, "labels"), AiError);

    EXPECT_NE(std::string::npos,
              aiErrorOf([] { SegmentationPrompts::readSamWeights(AiTest::modelPath("no-such-prompt-encoder.bin")); }).find("missing"));
}

TEST(AiSegmentationPrompts, SamEmbeddingsMatchTheReferenceEncoder)
{
    const QJsonObject golden = promptsGolden();
    ASSERT_FALSE(golden.isEmpty());
    const std::string weightsName = jsonField(golden, "weights").toString().toStdString();
    const SamPromptWeights weights = SegmentationPrompts::readSamWeights(AiTest::modelPath(weightsName.c_str()));
    const QJsonArray cases = jsonField(golden, "sam").toArray();
    ASSERT_EQ(2, cases.size());

    for (const QJsonValue& value : cases) {
        const QJsonObject c = value.toObject();
        const int slotCount = jsonField(c, "slots").toInt();
        const std::vector<SegmentationPoint> points = goldenPoints(jsonField(c, "points").toArray());
        Tensor embeddings, bias;
        SegmentationPrompts::encodeSam(points, weights, slotCount, jsonField(c, "inputSize").toInt(),
                                       (float)jsonField(c, "scale").toDouble(), &embeddings, &bias);
        ASSERT_EQ(3u, embeddings.rank());
        EXPECT_EQ(slotCount, embeddings.dim(1));
        EXPECT_EQ(weights.embedDim, embeddings.dim(2));
        ASSERT_EQ(2u, bias.rank());
        EXPECT_EQ(slotCount, bias.dim(1));

        // sinf and numpy's float32 sin may differ in the last bit.
        const QJsonArray wantEmbeddings = jsonField(c, "embeddings").toArray();
        ASSERT_EQ((std::size_t)wantEmbeddings.size(), embeddings.size());
        for (std::size_t i = 0; i < embeddings.size(); ++i) {
            EXPECT_NEAR(wantEmbeddings.at((int)i).toDouble(), embeddings.data()[i], 1e-6) << points.size() << " points, value " << i;
        }
        const QJsonArray wantBias = jsonField(c, "bias").toArray();
        ASSERT_EQ((std::size_t)wantBias.size(), bias.size());
        for (std::size_t i = 0; i < bias.size(); ++i) {
            EXPECT_EQ((float)wantBias.at((int)i).toDouble(), bias.data()[i]) << points.size() << " points, slot " << i;
        }
    }

    // The points and the two not-a-point slots after them must fit.
    Tensor embeddings, bias;
    EXPECT_NO_THROW(SegmentationPrompts::encodeSam(std::vector<SegmentationPoint>(30, point(1.f, 1.f)), weights, 32, 64, 1.f, &embeddings, &bias));
    EXPECT_THROW(SegmentationPrompts::encodeSam(std::vector<SegmentationPoint>(31, point(1.f, 1.f)), weights, 32, 64, 1.f, &embeddings, &bias), AiError);
    EXPECT_THROW(SegmentationPrompts::encodeSam({ point(1.f, 1.f, 4) }, weights, 32, 64, 1.f, &embeddings, &bias), AiError);
}

TEST(AiSegmentationPrompts, SegNextClickMapsMatchTheReference)
{
    const QJsonObject golden = promptsGolden();
    ASSERT_FALSE(golden.isEmpty());
    const QJsonArray cases = jsonField(golden, "clickMaps").toArray();
    ASSERT_EQ(2, cases.size());

    for (const QJsonValue& value : cases) {
        const QJsonObject c = value.toObject();
        const int size = jsonField(c, "size").toInt();
        const Tensor maps = SegmentationPrompts::segNextClickMaps(goldenPoints(jsonField(c, "points").toArray()), size,
                                                                  jsonField(c, "radius").toInt(), (float)jsonField(c, "scale").toDouble());
        ASSERT_EQ(4u, maps.rank());
        ASSERT_EQ(2, maps.dim(1));
        ASSERT_EQ(size, maps.dim(2));
        ASSERT_EQ(size, maps.dim(3));

        const std::size_t plane = (std::size_t)size * size;
        std::vector<float> want(2 * plane, 0.f);
        for (const QJsonValue& index : jsonField(c, "positive").toArray()) {
            want[(std::size_t)index.toInt()] = 1.f;
        }
        for (const QJsonValue& index : jsonField(c, "negative").toArray()) {
            want[plane + (std::size_t)index.toInt()] = 1.f;
        }
        for (std::size_t i = 0; i < want.size(); ++i) {
            EXPECT_EQ(want[i], maps.data()[i]) << "size " << size << ", value " << i;
        }
    }
}

/*
 * The fake SAM decoder's object logit on an all-zero image is 0.25 times the mean of the embeddings
 * of the live slots, weighted through softmax(sparse_bias). Padded to the fixed slot count, k points
 * must give what the k live slots alone give; the same tensors with every slot live must not.
 */
TEST_F(AiSegmentation, SamPaddingSlotsLeaveTheMaskAsTheLiveSlotsMakeIt)
{
    const std::shared_ptr<InferenceSession> decoder = InferenceSession::open(AiTest::modelPath("seg-sam-decoder.onnx"), AiTest::cpuOptions(), AiTest::openVinoBackend());
    ASSERT_TRUE(decoder != nullptr);
    const SamPromptWeights weights = SegmentationPrompts::readSamWeights(AiTest::modelPath(kSamWeights));
    const int slotCount = SegmentationPrompts::kSamDefaultSlots;
    const int dim = weights.embedDim;

    for (int k : { 1, 3, Segmenter::userPromptLimit(fakeConfig("sam2", kSamAttributes)) }) {
        std::vector<SegmentationPoint> points;
        for (int i = 0; i < k; ++i) {
            points.push_back(point(3.f + 2.f * i, 60.f - 1.5f * i, i % SegmentationPrompts::kSamLabels));
        }
        Tensor embeddings, bias;
        SegmentationPrompts::encodeSam(points, weights, slotCount, 64, 1.f, &embeddings, &bias);

        const int live = k + SegmentationPrompts::kSamNotAPointSlots;
        double sum = 0.;
        for (int i = 0; i < live * dim; ++i) {
            sum += embeddings.data()[i];
        }
        const double expected = kSamPromptGain * sum / (double)(live * dim);

        const Tensor masks = decoder->run(samDecoderInputs(embeddings, bias)).at("masks");
        ASSERT_EQ(4u, masks.rank());
        ASSERT_EQ(3, masks.dim(1));
        EXPECT_LT(objectMaskError(masks, expected), 1e-5) << k << " points";

        const Tensor unmasked = decoder->run(samDecoderInputs(embeddings, Tensor(std::vector<int64_t> { 1, slotCount }))).at("masks");
        EXPECT_GT(objectMaskError(unmasked, expected), 1e-3) << k << " points: the padding slots must reach the mask when live";
    }
}

TEST_F(AiSegmentation, ModelFilesAreChosenByStemNotPosition)
{
    std::string encoder, decoder;

    Segmenter::selectModelFiles({ "/p/decoder.onnx", "/p/encoder.onnx", "/p/prompt_encoder.bin" }, &encoder, &decoder);
    EXPECT_EQ("/p/encoder.onnx", encoder);
    EXPECT_EQ("/p/decoder.onnx", decoder);
    Segmenter::selectModelFiles({ "/p/decoder.ncnn.param", "/p/encoder.ncnn.param", "/p/prompt_encoder.bin" }, &encoder, &decoder);
    EXPECT_EQ("/p/encoder.ncnn.param", encoder);
    EXPECT_EQ("/p/decoder.ncnn.param", decoder);
    EXPECT_THROW(Segmenter::selectModelFiles({ "/p/decoder.onnx", "/p/prompt_encoder.bin" }, &encoder, &decoder), AiError);
    EXPECT_THROW(Segmenter::selectModelFiles({ "/p/encoder.onnx" }, &encoder, &decoder), AiError);
}

TEST_F(AiSegmentation, SamRefusesMorePromptsThanItsLimit)
{
    const std::string message = "This model takes at most 26 prompt points, a box counting as two: remove a prompt or clear.";
    EXPECT_EQ(message, SegmentationPrompts::tooManyPromptsMessage(26));
    EXPECT_EQ(26, Segmenter::userPromptLimit(fakeConfig("sam2", kSamAttributes)));
    EXPECT_EQ(0, Segmenter::userPromptLimit(fakeConfig("segnext")));

    std::unique_ptr<Segmenter> seg = fakeSam();
    const std::vector<uint8_t> image = discImage(64, 64, { { 30., 26., 14. } });
    seg->encode(image.data(), 64, 64, key(1));

    std::vector<SegmentationPoint> points;
    for (int i = 0; i < 26; ++i) {
        points.push_back(point(20.f + (float)(i % 6) * 3.f, 18.f + (float)(i / 6) * 3.f));
    }
    EXPECT_EQ((std::size_t)64 * 64, seg->decode(points).size());
    // The refinement passes add up to four slots on top of the user's limit.
    EXPECT_EQ((std::size_t)64 * 64, seg->segment(points, {}, 0.5f, 3).size());

    std::vector<SegmentationPoint> tooMany = points;
    tooMany.push_back(point(30.f, 26.f));
    EXPECT_EQ(message, aiErrorOf([&] { seg->decode(tooMany); }));
    EXPECT_EQ(message, aiErrorOf([&] { seg->segment(tooMany, {}, 0.5f); }));

    // A box takes two slots.
    SegmentationBox box;
    box.x1 = 14.f;
    box.y1 = 10.f;
    box.x2 = 46.f;
    box.y2 = 42.f;
    const std::vector<SegmentationPoint> fits(points.begin(), points.end() - 2);
    EXPECT_EQ((std::size_t)64 * 64, seg->decode(fits, { box }).size());
    const std::vector<SegmentationPoint> overByOne(points.begin(), points.end() - 1);
    EXPECT_EQ(message, aiErrorOf([&] { seg->decode(overByOne, { box }); }));
    EXPECT_EQ(message, aiErrorOf([&] { seg->segment(overByOne, { box }, 0.5f); }));
}

TEST_F(AiSegmentation, SegNextHasNoPromptLimitAndSeesTheClickMaps)
{
    std::unique_ptr<Segmenter> seg = fakeSegNext();
    const std::vector<uint8_t> image = discImage(64, 64, { { 30., 26., 14. } });
    seg->encode(image.data(), 64, 64, key(1));

    std::vector<SegmentationPoint> many;
    for (int i = 0; i < 40; ++i) {
        many.push_back(point(25.f + (float)(i % 8), 20.f + (float)(i / 8)));
    }
    EXPECT_EQ((std::size_t)64 * 64, seg->decode(many).size());

    // A negative click on the object lowers the mask exactly within click_radius (5) of it, and a
    // decode with no feedback is the same as one without the click everywhere else. The two clicks'
    // disks are apart, and both inside the object.
    const std::vector<uint8_t> big = discImage(64, 64, { { 32., 32., 20. } });
    seg->encode(big.data(), 64, 64, key(2));
    const SegmentationPoint positiveClick = point(40.f, 32.f);
    seg->resetRefinement();
    const std::vector<float> positive = seg->decode({ positiveClick });
    seg->resetRefinement();
    const std::vector<float> both = seg->decode({ positiveClick, point(26.f, 32.f, SegmentationPoint::eLabelNegative) });
    ASSERT_EQ(positive.size(), both.size());
    int lowered = 0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const std::size_t i = (std::size_t)y * 64 + x;
            if ((x - 26) * (x - 26) + (y - 32) * (y - 32) <= 25) {
                EXPECT_LT(both[i], positive[i]) << x << "," << y;
                EXPECT_GT(both[i], 0.5f) << x << "," << y;
                ++lowered;
            } else {
                EXPECT_EQ(positive[i], both[i]) << x << "," << y;
            }
        }
    }
    EXPECT_EQ(81, lowered);
}

TEST_F(AiSegmentation, MaskFeedbackCarriesBetweenDecodes)
{
    // SAM: the fake decoder adds a quarter of the mean fed-back logit while has_mask_input is set.
    std::unique_ptr<Segmenter> sam = fakeSam();
    const std::vector<uint8_t> disc = discImage(64, 64, { { 30., 26., 14. } });
    sam->encode(disc.data(), 64, 64, key(1));
    const std::vector<float> first = sam->decode({ point(30.f, 26.f) });
    const std::vector<float> second = sam->decode({ point(30.f, 26.f) });
    EXPECT_GT(std::fabs(second[0] - first[0]), 1e-4f) << "the second decode is fed the first's mask";
    sam->resetRefinement();
    EXPECT_TRUE(first == sam->decode({ point(30.f, 26.f) })) << "a reset starts without feedback";

    // SegNext: the fake decoder adds 4 times the fed-back probability; on mid grey that shows.
    std::unique_ptr<Segmenter> segNext = fakeSegNext();
    const std::vector<uint8_t> grey((std::size_t)64 * 64 * 3, 128);
    segNext->encode(grey.data(), 64, 64, key(2));
    const std::vector<float> before = segNext->decode({ point(32.f, 32.f) });
    const std::vector<float> after = segNext->decode({ point(32.f, 32.f) });
    EXPECT_GT(after[0] - before[0], 0.1f);
    segNext->resetRefinement();
    EXPECT_TRUE(before == segNext->decode({ point(32.f, 32.f) }));
}

TEST_F(AiSegmentation, DecodersAndWeightsOutsideTheContractAreRefused)
{
    EXPECT_NE(std::string::npos, aiErrorOf([] { fakeSam(kSamAttributes, "seg-sam-decoder-points.onnx"); }).find("point coordinates"));
    EXPECT_NE(std::string::npos,
              aiErrorOf([] { fakeSam(",\"prompt_points\":32,\"prompt_encoder\":\"no-such-prompt-encoder.bin\""); }).find("missing"));
    // The decoder takes 32 slots.
    EXPECT_FALSE(aiErrorOf([] { fakeSam(std::string(",\"prompt_points\":16,\"prompt_encoder\":\"") + kSamWeights + "\""); }).empty());
    EXPECT_NE(std::string::npos,
              aiErrorOf([] { fakeSam(std::string(",\"prompt_points\":32,\"prompt_encoder\":\"../") + kSamWeights + "\""); }).find("not a file name"));
    EXPECT_THROW(Segmenter::userPromptLimit(fakeConfig("sam2", ",\"prompt_points\":3")), AiError);
    // Without the attributes, prompt_encoder.bin is looked for and is not there.
    EXPECT_FALSE(aiErrorOf([] { fakeSam(std::string()); }).empty());
    EXPECT_TRUE(aiErrorOf([] { fakeSam(); }).empty());
}

TEST(AiSegmentationSeeds, OnlyPromptedAreasAreKept)
{
    const int w = 64, h = 64;
    const Disc left = { 16., 32., 10. };
    const Disc right = { 48., 32., 12. };
    std::vector<float> base((size_t)w * h, 0.f);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (inDisc(left, x, y) || inDisc(right, x, y)) {
                base[(size_t)y * w + x] = 1.f;
            }
        }
    }
    // A soft edge that belongs to the left disc.
    base[(size_t)32 * w + 5] = 0.2f;

    std::vector<float> mask = base;
    Segmenter::keepSeedAreas(mask, w, h, 0.5f, { point(16.f, 32.f) });
    EXPECT_GT(iouWithDisc(mask, w, h, left), 0.99);
    EXPECT_FLOAT_EQ(0.2f, mask[(size_t)32 * w + 5]);
    EXPECT_FLOAT_EQ(0.f, mask[(size_t)32 * w + 48]);

    // Negative points select nothing: the largest area stays.
    mask = base;
    Segmenter::keepSeedAreas(mask, w, h, 0.5f, { point(16.f, 32.f, SegmentationPoint::eLabelNegative) });
    EXPECT_GT(iouWithDisc(mask, w, h, right), 0.99);

    // Both prompted, both kept.
    mask = base;
    Segmenter::keepSeedAreas(mask, w, h, 0.5f, { point(16.f, 32.f), point(48.f, 32.f) });
    EXPECT_FLOAT_EQ(1.f, mask[(size_t)32 * w + 16]);
    EXPECT_FLOAT_EQ(1.f, mask[(size_t)32 * w + 48]);
}

/*
 * The real SegNext model, when NATRON_TEST_MASK_MODEL_DIR names an installed
 * mask-object-segnext-b2hq package folder (config.json, encoder.onnx, decoder.onnx). Tests never
 * download it.
 */
TEST_F(AiSegmentation, RealSegNextSegmentsABrightSquare)
{
    const char* dir = std::getenv("NATRON_TEST_MASK_MODEL_DIR");

    if (!dir || !*dir || !std::filesystem::exists(std::filesystem::path(dir) / "config.json")) {
        std::cerr << "[  SKIPPED ] NATRON_TEST_MASK_MODEL_DIR does not name an installed SegNext package" << std::endl;

        return;
    }
    const std::string encoder = (std::filesystem::path(dir) / "encoder.onnx").string();
    const ModelConfig config = readModelConfig(dir, "encoder.onnx");
    if (config.arch != "segnext") {
        std::cerr << "[  SKIPPED ] " << dir << " holds a " << config.arch << " model, not SegNext" << std::endl;

        return;
    }
    Segmenter seg(encoder, (std::filesystem::path(dir) / "decoder.onnx").string(), config, AiTest::cpuOptions(), AiTest::openVinoBackend());

    // A positive click in the middle of a bright square on a dark ground.
    const int w = 320, h = 240;
    const int x0 = 110, y0 = 60, x1 = 230, y1 = 180;
    std::vector<uint8_t> image((size_t)w * h * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const bool inside = (x >= x0) && (x < x1) && (y >= y0) && (y < y1);
            uint8_t* p = &image[((size_t)y * w + x) * 3];
            p[0] = p[1] = p[2] = inside ? 235 : 20;
        }
    }
    seg.encode(image.data(), w, h, key(1));
    const std::vector<float> mask = seg.segment({ point((x0 + x1) * 0.5f, (y0 + y1) * 0.5f) }, {}, 0.5f);
    ASSERT_EQ((size_t)w * h, mask.size());
    std::size_t both = 0, either = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const bool inside = (x >= x0) && (x < x1) && (y >= y0) && (y < y1);
            const bool selected = mask[(size_t)y * w + x] > 0.5f;
            both += (inside && selected) ? 1 : 0;
            either += (inside || selected) ? 1 : 0;
        }
    }
    EXPECT_GT((double)both / (double)either, 0.95);
}
