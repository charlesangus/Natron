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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/ImageKernel.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

#define kTestPluginIDKernel4K "net.natron.test.ImageKernel4K"

const int k4KWidth = 4096;
const int k4KHeight = 2160;

/** @brief A 4096x2160 RGBA image of ramps, with values below 0 and above 1. */
class Kernel4KTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new Kernel4KTestEffect(n);
    }

    explicit Kernel4KTestEffect(NodePtr n)
        : NativeEffectBase(n)
    {
        setSupportsRenderScaleMaybe(eSupportsYes);
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *rod = RectD(0., 0., k4KWidth, k4KHeight);

        return eStatusOK;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDKernel4K,
        .label = "Test ImageKernel 4K",
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual StatusEnum getPreferredMetadataAt(double /*time*/,
                                              ViewIdx /*view*/,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        metadata.setNComps(-1, 4);
        metadata.setBitDepth(-1, eImageBitDepthFloat);

        return eStatusOK;
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        for (const std::pair<ImageLayerDesc, ImagePtr>& plane : args.outputLayers) {
            const ImagePtr& image = plane.second;
            if (!image) {
                continue;
            }
            if (image->getBitDepth() != eImageBitDepthFloat) {
                return eStatusFailed;
            }
            const int nComps = (int)image->getComponentsCount();
            Image::WriteAccess access(image.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                float* row = reinterpret_cast<float*>(access.pixelAt(args.roi.x1, y));
                if (!row) {
                    return eStatusFailed;
                }
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    const float u = (float)x / k4KWidth;
                    const float v = (float)y / k4KHeight;
                    const float values[4] = { 2.f * u - 0.25f, 1.5f * v, u * v, 1.f - u };
                    for (int c = 0; c < nComps; ++c) {
                        *row++ = values[c];
                    }
                }
            }
        }

        return eStatusOK;
    }
};

void
registerTestNodes()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(Kernel4KTestEffect::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;
        functions.insert(std::make_pair("BuildEffect", (void (*)())&Kernel4KTestEffect::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);
        Plugin* p = appPTR->registerPlugin(QString(), QStringList(), QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                           QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
        // Registered after AppManager::load(), so the label-without-suffix the script name is made
        // from was never assigned.
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
        p->setOpenGLRenderSupport(node->supportsOpenGLRender());
    });
}

bool
renderPlane(const NodePtr& node,
            unsigned mipmapLevel,
            const RectI& window,
            const ImageLayerDesc& layer,
            RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, layer), &planes, &error);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1)) {
        return false;
    }
    *plane = planes.front();

    return true;
}

bool
renderRGBA(const NodePtr& node,
           unsigned mipmapLevel,
           const RectI& window,
           RenderedPlane* plane)
{
    return renderPlane(node, mipmapLevel, window, ImageLayerDesc::getRGBAComponents(), plane);
}

const float*
pixelAt(const RenderedPlane& plane,
        int x,
        int y)
{
    return &plane.pixels[((std::size_t)(y - plane.window.y1) * plane.window.width() + (x - plane.window.x1)) * plane.channels.size()];
}

// Counts the pixels of `actual` over its window that differ from what `expected(x, y, want)` fills
// in, reporting the first.
std::size_t
countMismatches(const RenderedPlane& actual,
                const std::function<void(int, int, float*)>& expected,
                const ParityTolerance& tolerance)
{
    std::size_t wrong = 0;
    for (int y = actual.window.y1; y < actual.window.y2; ++y) {
        for (int x = actual.window.x1; x < actual.window.x2; ++x) {
            float want[4] = { 0.f, 0.f, 0.f, 0.f };
            expected(x, y, want);
            const float* got = pixelAt(actual, x, y);
            for (std::size_t c = 0; c < actual.channels.size(); ++c) {
                if (tolerance.accepts(want[c], got[c])) {
                    continue;
                }
                if (wrong == 0) {
                    ADD_FAILURE() << "first mismatch at (" << x << ", " << y << ") channel " << c << ": " << got[c] << " expected " << want[c];
                }
                ++wrong;
                break;
            }
        }
    }

    return wrong;
}

void
copyPixel(const RenderedPlane& plane,
          int x,
          int y,
          float* want)
{
    const float* p = pixelAt(plane, x, y);
    std::copy(p, p + plane.channels.size(), want);
}

ImageKernel*
kernelOf(const NodePtr& node)
{
    return node ? dynamic_cast<ImageKernel*>(node->getEffectInstance().get()) : NULL;
}

// The error `node` shows, or "" when it shows none.
std::string
errorOf(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeError) ? message.toStdString() : std::string();
}

bool
startsWith(const std::string& text,
           const std::string& start)
{
    return text.compare(0, start.size(), start) == 0;
}

// Always records, and keeps the commands of every edit made during its lifetime.
class CommandRecorder
    : public UndoRecorderI {
public:
    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL { }

    virtual void closeStep() OVERRIDE FINAL { }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return true;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
    }

    // Each edit is its own step, or a second edit of one knob would join the first.
    std::uint64_t serial = 0;
    std::vector<UndoCommandPtr> commands;
};

// Installs a CommandRecorder on app for its lifetime, so that a failed assertion still removes it.
class RecordedEdits {
public:
    explicit RecordedEdits(const AppInstancePtr& app)
        : _app(app)
        , _recorder(std::make_shared<CommandRecorder>())
    {
        _app->setUndoRecorder(_recorder);
    }

    ~RecordedEdits()
    {
        _app->setUndoRecorder(UndoRecorderPtr());
    }

    std::size_t count() const
    {
        return _recorder->commands.size();
    }

    void setSnippet(const NodePtr& node,
                    const std::string& snippet)
    {
        ++_recorder->serial;
        recordKnobEdit(node->getKnobByName(kImageKernelParamSnippet));
        EXPECT_TRUE(setKnobValue(node, kImageKernelParamSnippet, snippet));
    }

    void createParameters(const NodePtr& node)
    {
        ++_recorder->serial;
        PythonUserKnobsUndoGuard guard(node->getEffectInstance().get());
        kernelOf(node)->createParameters();
    }

    void undo(std::size_t step)
    {
        UndoReplayGuard replaying(_app);
        _recorder->commands[step]->undo();
    }

    void redo(std::size_t step)
    {
        UndoReplayGuard replaying(_app);
        _recorder->commands[step]->redo();
    }

private:
    AppInstancePtr _app;
    std::shared_ptr<CommandRecorder> _recorder;
};

ImageLayerDesc
heatLayer()
{
    return ImageLayerDesc("heat", ImageLayerDesc::mapNCompsToColorLayer(1).getChannels());
}

// The region `node` asks of `input` to render `window`, in canonical coordinates.
RectD
regionAsked(const NodePtr& node,
            const NodePtr& input,
            unsigned mipmapLevel,
            const RectD& window)
{
    RoIMap rois;
    const RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);
    node->getEffectInstance()->getRegionsOfInterest_public(kTime, scale, RectD(0., 0., kParitySourceWidth, kParitySourceHeight), window, ViewIdx(0), &rois);
    const RoIMap::const_iterator found = rois.find(input->getEffectInstance());
    EXPECT_TRUE(found != rois.end());

    return found != rois.end() ? found->second : RectD();
}

void
expectRect(const RectD& want,
           const RectD& got)
{
    EXPECT_NEAR(want.x1, got.x1, 1e-9);
    EXPECT_NEAR(want.y1, got.y1, 1e-9);
    EXPECT_NEAR(want.x2, got.x2, 1e-9);
    EXPECT_NEAR(want.y2, got.y2, 1e-9);
}

} // namespace

class NativeImageKernelTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerTestNodes();
        resetProject(kParitySourceWidth, kParitySourceHeight);
    }

    void resetProject(int width,
                      int height)
    {
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, width, height, "nativeImageKernel" + std::to_string(width), 1.));
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        EXPECT_TRUE(bool(source));

        return source;
    }

    NodePtr makeKernel(const NodePtr& source,
                       const std::string& snippet,
                       double sampleRadius = 0.)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_IMAGEKERNEL), PLUGIN_MAJOR_NATRON_IMAGEKERNEL);
        EXPECT_TRUE(kernelOf(node) != NULL);
        if (!node) {
            return node;
        }
        if (source) {
            connectNodes(source, node, kImageKernelInputSource, true);
        }
        EXPECT_TRUE(setKnobValue(node, kImageKernelParamSnippet, snippet));
        EXPECT_TRUE(setKnobValues(node, kImageKernelParamSampleRadius, { sampleRadius }));

        return node;
    }

    const RectI _window { 0, 0, kParitySourceWidth, kParitySourceHeight };
};

TEST_F(NativeImageKernelTest, Identity)
{
    expectNativeIdentity(PLUGINID_NATRON_IMAGEKERNEL, PLUGIN_MAJOR_NATRON_IMAGEKERNEL, "ImageKernel");

    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, " \n\t");
    ASSERT_TRUE(source && node);
    EXPECT_EQ(5, node->getNInputs());
    double inputTime = 0.;
    ViewIdx inputView;
    int inputNb = -1;
    EXPECT_TRUE(node->getEffectInstance()->isIdentity_public(false, 0, kTime, RenderScale::identity, _window, ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_EQ(kImageKernelInputSource, inputNb) << "a blank snippet passes the Source through";
}

TEST_F(NativeImageKernelTest, GainMatchesGradeOn4K)
{
    resetProject(k4KWidth, k4KHeight);
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDKernel4K, -1);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeKernel(source, "@rgba *= ch(\"gain\");");
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(1u, kernelOf(node)->createParameters().size());
    ASSERT_TRUE(setKnobValues(node, "gain", { 1.7 }));

    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(bool(grade));
    connectNodes(source, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, kGradeParamGain, { 1.7, 1.7, 1.7, 1.7 }));
    ASSERT_TRUE(setKnobValues(grade, "clampBlack", { 0. }));
    KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(grade->getLayerKnob().get());
    ASSERT_TRUE(channels != NULL);
    channels->setAll();

    const RectI window(0, 0, k4KWidth, k4KHeight);
    RenderedPlane want;
    RenderedPlane got;
    ASSERT_TRUE(renderRGBA(grade, 0, window, &want));
    ASSERT_TRUE(renderRGBA(node, 0, window, &got));
    EXPECT_EQ(0u, countMismatches(got, [&](int x, int y, float* pixel) { copyPixel(want, x, y, pixel); }, ParityTolerance::arithmetic()));
    // Two unchanged images would agree as well.
    EXPECT_NEAR(1.7 * (2. * 4000 / k4KWidth - 0.25), pixelAt(got, 4000, 1000)[0], 1e-5);
    EXPECT_NEAR(1.7 * (1. - 4000. / k4KWidth), pixelAt(got, 4000, 1000)[3], 1e-5);
}

TEST_F(NativeImageKernelTest, SampleLoopIsABoxBlur)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    setBlackOutside(source, true);
    NodePtr node = makeKernel(source,
                              "vector4 total = 0;\n"
                              "for (int j = -2; j <= 2; ++j) {\n"
                              "    for (int i = -2; i <= 2; ++i) {\n"
                              "        total += sample(0, @P + set(i, j, 0), \"impulse\");\n"
                              "    }\n"
                              "}\n"
                              "@rgba = total / 25.0;\n",
                              2.);
    ASSERT_TRUE(bool(node));
    RenderedPlane before;
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(source, 0, _window, &before));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &after));
    const auto box = [&](int x, int y, float* want) {
        double sum[4] = { 0., 0., 0., 0. };
        for (int j = std::max(y - 2, _window.y1); j <= std::min(y + 2, _window.y2 - 1); ++j) {
            for (int i = std::max(x - 2, _window.x1); i <= std::min(x + 2, _window.x2 - 1); ++i) {
                for (int c = 0; c < 4; ++c) {
                    sum[c] += pixelAt(before, i, j)[c];
                }
            }
        }
        for (int c = 0; c < 4; ++c) {
            want[c] = (float)(sum[c] / 25.);
        }
    };
    EXPECT_EQ(0u, countMismatches(after, box, ParityTolerance::make(1e-6, 1e-6)));
}

TEST_F(NativeImageKernelTest, RoIGrowsByTheRadius)
{
    NodePtr source = makeSource();
    NodePtr second = makeSource();
    NodePtr node = makeKernel(source, "@rgba = sample(0, @P + set(5, 0, 0)) + @opinput1_rgba;", 8.);
    ASSERT_TRUE(source && second && node);
    connectNodes(second, node, 1, true);
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("cubic")));

    const RectD window(24., 20., 32., 28.);
    const double support = Resampler::filterRoIExpansion(Resampler::FilterSpec(Resampler::eFilterCubic));
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        SCOPED_TRACE(mipmapLevel);
        // The filter's support is in pixels of the render scale, the radius in full-resolution ones.
        const double growth = 8. + support * (1 << mipmapLevel);
        expectRect(RectD(window.x1 - growth, window.y1 - growth, window.x2 + growth, window.y2 + growth), regionAsked(node, source, mipmapLevel, window));
        expectRect(window, regionAsked(node, second, mipmapLevel, window));
    }
}

TEST_F(NativeImageKernelTest, ZeroRadiusKeepsTheRoIAndUsesTheEdgeMode)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba = sample(0, @P + set(3, 0, 0));");
    ASSERT_TRUE(source && node);
    const RectD window(24., 20., 32., 28.);
    expectRect(window, regionAsked(node, source, 0, window));

    RenderedPlane before;
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(source, 0, _window, &before));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &after));
    EXPECT_EQ(0u, countMismatches(after, [&](int x, int y, float* want) { copyPixel(before, x, y, want); }, ParityTolerance::exact())) << "a stretched read stops at the pixel itself";

    setBlackOutside(source, true);
    ASSERT_TRUE(renderRGBA(node, 0, _window, &after));
    EXPECT_EQ(0u, countMismatches(after, [](int, int, float*) { }, ParityTolerance::exact())) << "a read past the radius is black";
}

TEST_F(NativeImageKernelTest, TilesMatchTheWholeFrame)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba = 0.5 * sample(0, @P + set(4.3, -2.6, 0)) + 0.5 * sample(0, @P - set(1.2, 5.9, 0), \"mitchell\") * @ix;", 6.);
    ASSERT_TRUE(source && node);
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        SCOPED_TRACE(mipmapLevel);
        const RectI frame = paritySourceWindow(source, kTime, mipmapLevel);
        RenderedPlane whole;
        ASSERT_TRUE(renderRGBA(node, mipmapLevel, frame, &whole));
        const int midX = frame.x1 + 13;
        const int midY = frame.y1 + 9;
        const RectI tiles[] = {
            RectI(frame.x1, frame.y1, midX, midY),
            RectI(midX, frame.y1, frame.x2, midY),
            RectI(frame.x1, midY, midX, frame.y2),
            RectI(midX, midY, frame.x2, frame.y2),
        };
        for (const RectI& tile : tiles) {
            RenderedPlane part;
            ASSERT_TRUE(renderRGBA(node, mipmapLevel, tile, &part));
            EXPECT_EQ(0u, countMismatches(part, [&](int x, int y, float* want) { copyPixel(whole, x, y, want); }, ParityTolerance::exact()));
        }
    }
}

TEST_F(NativeImageKernelTest, WritesANamedLayer)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    setParitySourceExtraLayer(source, true);
    NodePtr node = makeKernel(source, "@heat = @rgba.x * 2;\n@spec *= 3;");
    ASSERT_TRUE(bool(node));

    RenderedPlane before;
    RenderedPlane specBefore;
    ASSERT_TRUE(renderRGBA(source, 0, _window, &before));
    ASSERT_TRUE(renderPlane(source, 0, _window, paritySourceExtraLayer(), &specBefore));

    RenderedPlane heat;
    ASSERT_TRUE(renderPlane(node, 0, _window, heatLayer(), &heat));
    ASSERT_EQ(1u, heat.channels.size());
    EXPECT_EQ(0u, countMismatches(heat, [&](int x, int y, float* want) { want[0] = 2.f * pixelAt(before, x, y)[0]; }, ParityTolerance::exact()));

    RenderedPlane spec;
    ASSERT_TRUE(renderPlane(node, 0, _window, paritySourceExtraLayer(), &spec));
    ASSERT_EQ(3u, spec.channels.size());
    EXPECT_EQ(0u, countMismatches(spec, [&](int x, int y, float* want) {
        for (int c = 0; c < 3; ++c) {
            want[c] = 3.f * pixelAt(specBefore, x, y)[c];
        } }, ParityTolerance::exact()));

    RenderedPlane color;
    ASSERT_TRUE(renderRGBA(node, 0, _window, &color));
    EXPECT_EQ(0u, countMismatches(color, [&](int x, int y, float* want) { copyPixel(before, x, y, want); }, ParityTolerance::exact())) << "the colour is not written";
}

TEST_F(NativeImageKernelTest, OutputColourFollowsTheSnippet)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    setParitySourceComponents(source, "rgb");
    NodePtr node = makeKernel(source, "@rgb *= 2;");
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(3, node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0))->getNComps(-1));

    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@alpha = @Frame;")));
    EXPECT_EQ(4, node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0))->getNComps(-1));

    RenderedPlane before;
    RenderedPlane after;
    ASSERT_TRUE(renderPlane(source, 0, _window, ImageLayerDesc::getRGBComponents(), &before));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &after));
    EXPECT_EQ(0u, countMismatches(after, [&](int x, int y, float* want) {
        copyPixel(before, x, y, want);
        want[3] = (float)kTime; }, ParityTolerance::exact()));
}

TEST_F(NativeImageKernelTest, ReadingTheTimeVariesEveryFrame)
{
    // The parity source varies with the frame itself, which the kernel would inherit.
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDKernel4K, -1);
    NodePtr node = makeKernel(source, "@rgba *= 2;");
    ASSERT_TRUE(source && node);
    EXPECT_FALSE(node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0))->getIsFrameVarying());
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@rgba *= @Frame;")));
    EXPECT_TRUE(node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0))->getIsFrameVarying());
}

TEST_F(NativeImageKernelTest, ReadsASecondInput)
{
    NodePtr source = makeSource();
    NodePtr second = makeSource();
    NodePtr node = makeKernel(source, "@rgba = @rgba + @opinput1_rgba * 0.5 + sample(1, @P + set(2, 0, 0), \"impulse\");", 2.);
    ASSERT_TRUE(source && second && node);
    setParitySourceOrigin(second, 8, 4);
    setBlackOutside(second, true);
    connectNodes(second, node, 1, true);

    RenderedPlane a;
    RenderedPlane b;
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(source, 0, _window, &a));
    ASSERT_TRUE(renderRGBA(second, 0, RectI(_window.x1, _window.y1, _window.x2 + 2, _window.y2), &b));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &out));
    EXPECT_EQ(0u, countMismatches(out, [&](int x, int y, float* want) {
        for (int c = 0; c < 4; ++c) {
            want[c] = pixelAt(a, x, y)[c] + pixelAt(b, x, y)[c] * 0.5f + pixelAt(b, x + 2, y)[c];
        } }, ParityTolerance::arithmetic()));
}

TEST_F(NativeImageKernelTest, MaskAndMixBlend)
{
    NodePtr source = makeSource();
    NodePtr mask = makeSource();
    NodePtr node = makeKernel(source, "@rgba = 3 - @rgba;");
    ASSERT_TRUE(source && mask && node);
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.25 }));
    RenderedPlane before;
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(source, 0, _window, &before));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &out));
    const auto blend = [&before](int x, int y, float amount, float* want) {
        for (int c = 0; c < 4; ++c) {
            const float here = pixelAt(before, x, y)[c];
            want[c] = here + ((3.f - here) - here) * amount;
        }
    };
    EXPECT_EQ(0u, countMismatches(out, [&](int x, int y, float* want) { blend(x, y, 0.25f, want); }, ParityTolerance::arithmetic()));

    setParitySourceOrigin(mask, 8, 4);
    setBlackOutside(mask, true);
    connectNodes(mask, node, kImageKernelInputMask, true);
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 1. }));
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    KnobChannelSelect* channel = dynamic_cast<KnobChannelSelect*>(node->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(channel != NULL);
    channel->set("rgba.A");
    RenderedPlane maskPlane;
    ASSERT_TRUE(renderRGBA(mask, 0, _window, &maskPlane));
    ASSERT_TRUE(renderRGBA(node, 0, _window, &out));
    EXPECT_EQ(0u, countMismatches(out, [&](int x, int y, float* want) { blend(x, y, std::min(1.f, std::max(0.f, pixelAt(maskPlane, x, y)[3])), want); }, ParityTolerance::arithmetic()));
}

TEST_F(NativeImageKernelTest, CompileErrorNamesLineAndColumn)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba *= 2;\n@rgba = missing;");
    ASSERT_TRUE(source && node);
    std::vector<RenderedPlane> planes;
    std::string error;
    const std::list<ImageLayerDesc> rgba(1, ImageLayerDesc::getRGBAComponents());
    EXPECT_FALSE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, _window, rgba, &planes, &error));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_TRUE(message.startsWith(QString::fromUtf8("line 2, column 9: "))) << message.toStdString();

    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@rgba *= 2;")));
    EXPECT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, _window, rgba, &planes, &error)) << error;
    EXPECT_FALSE(node->hasPersistentMessage()) << "a snippet that compiles clears the error";
}

// A repaired snippet's picture can come from the cache, which renders nothing.
TEST_F(NativeImageKernelTest, RepairingToACachedStateClearsTheErrorWithoutARender)
{
    const std::string good("@rgba *= 2;");
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, good);
    ASSERT_TRUE(source && node);
    RenderedPlane before;
    ASSERT_TRUE(renderRGBA(node, 0, _window, &before));
    EXPECT_EQ("", errorOf(node));

    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@rgba *= 2;\n@rgba = missing;")));
    EXPECT_TRUE(startsWith(errorOf(node), "line 2, column 9: ")) << "before any render: " << errorOf(node);
    std::vector<RenderedPlane> planes;
    std::string error;
    const std::list<ImageLayerDesc> rgba(1, ImageLayerDesc::getRGBAComponents());
    EXPECT_FALSE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, _window, rgba, &planes, &error));
    EXPECT_TRUE(startsWith(errorOf(node), "line 2, column 9: ")) << "after the failed render: " << errorOf(node);

    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, good));
    EXPECT_FALSE(node->hasPersistentMessage()) << "before any render: " << errorOf(node);
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(node, 0, _window, &after));
    EXPECT_FALSE(node->hasPersistentMessage()) << errorOf(node);
    EXPECT_EQ(before.pixels, after.pixels);
}

TEST_F(NativeImageKernelTest, UndoToABrokenSnippetShowsItsErrorAgain)
{
    const std::string good("@rgba *= 2;");
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, good);
    ASSERT_TRUE(source && node);
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(node, 0, _window, &plane));

    RecordedEdits edits(getApp());
    edits.setSnippet(node, "@rgba *= 2;\n@rgba = missing;");
    edits.setSnippet(node, good);
    ASSERT_EQ(2u, edits.count());
    EXPECT_EQ("", errorOf(node));

    edits.undo(1);
    EXPECT_TRUE(startsWith(errorOf(node), "line 2, column 9: ")) << errorOf(node);
    edits.undo(0);
    EXPECT_FALSE(node->hasPersistentMessage()) << errorOf(node);
    edits.redo(0);
    EXPECT_TRUE(startsWith(errorOf(node), "line 2, column 9: ")) << errorOf(node);
    edits.redo(1);
    EXPECT_FALSE(node->hasPersistentMessage()) << errorOf(node);
}

TEST_F(NativeImageKernelTest, AnEditThatLeavesTheSnippetBrokenKeepsItsError)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba *= missing;");
    ASSERT_TRUE(source && node);
    const std::string shown = errorOf(node);
    EXPECT_NE("", shown);

    const U64 before = node->getHashValue();
    ASSERT_TRUE(setKnobValues(node, kImageKernelParamSampleRadius, { 3. }));
    ASSERT_NE(before, node->getHashValue());
    EXPECT_EQ(shown, errorOf(node));
    QCoreApplication::processEvents();
    EXPECT_EQ(shown, errorOf(node));
}

TEST_F(NativeImageKernelTest, CreateParametersClearsTheMissingParameterErrorAndUndoBringsItBack)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba *= ch(\"gain\");");
    ASSERT_TRUE(source && node);
    const std::string missing = errorOf(node);
    EXPECT_NE("", missing);

    RecordedEdits edits(getApp());
    edits.createParameters(node);
    ASSERT_EQ(1u, edits.count());
    ASSERT_TRUE(bool(node->getKnobByName("gain")));
    EXPECT_FALSE(node->hasPersistentMessage()) << errorOf(node);

    edits.undo(0);
    ASSERT_FALSE(bool(node->getKnobByName("gain")));
    EXPECT_EQ(missing, errorOf(node));
}

// Only the node's own messages follow its state.
TEST_F(NativeImageKernelTest, AMessageOfAnotherOriginStays)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba *= missing;");
    ASSERT_TRUE(source && node);
    node->setPersistentMessage(eMessageTypeWarning, "from elsewhere");
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@rgba *= 2;")));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ("from elsewhere", message.toStdString());
}

TEST_F(NativeImageKernelTest, AnIdenticalMessageOfAnotherOriginStays)
{
    const std::string good("@rgba *= 2;");
    const std::string broken("@rgba *= missing;");
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, broken);
    ASSERT_TRUE(source && node);
    const std::string text = errorOf(node);
    ASSERT_NE("", text);
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, good));
    ASSERT_EQ("", errorOf(node));

    node->setPersistentMessage(eMessageTypeError, text);
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, broken));
    ASSERT_TRUE(setKnobValues(node, kImageKernelParamSampleRadius, { 3. }));
    QCoreApplication::processEvents();
    EXPECT_EQ(text, errorOf(node));
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, good));
    EXPECT_EQ(text, errorOf(node)) << "the message was there before the snippet broke";
}

TEST_F(NativeImageKernelTest, AMessageOfAnotherTypeWithTheSameTextStays)
{
    NodePtr source = makeSource();
    NodePtr node = makeKernel(source, "@rgba *= missing;");
    ASSERT_TRUE(source && node);
    const std::string text = errorOf(node);
    ASSERT_NE("", text);
    node->setPersistentMessage(eMessageTypeWarning, text);
    ASSERT_TRUE(setKnobValue(node, kImageKernelParamSnippet, std::string("@rgba *= 2;")));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_EQ(text, message.toStdString());
}

TEST_F(NativeImageKernelTest, CreateParametersAddsGain)
{
    NodePtr node = makeKernel(NodePtr(), "@rgba *= ch(\"gain\");");
    ASSERT_TRUE(bool(node));
    EXPECT_FALSE(bool(node->getKnobByName("gain")));
    const std::vector<std::string> added = kernelOf(node)->createParameters();
    ASSERT_EQ(1u, added.size());
    EXPECT_EQ("gain", added.front());
    KnobDouble* gain = dynamic_cast<KnobDouble*>(node->getKnobByName("gain").get());
    ASSERT_TRUE(gain != NULL);
    EXPECT_EQ(1, gain->getDimension());
    EXPECT_TRUE(kernelOf(node)->createParameters().empty()) << "the parameter is there already";
}

TEST_F(NativeImageKernelTest, TheHelpPageCarriesTheBundledReference)
{
    NodePtr node = makeKernel(NodePtr(), "");
    ASSERT_TRUE(bool(node));

    const QString page = node->makeDocumentation(false);
    EXPECT_TRUE(page.contains(QString::fromUtf8("## The language"))) << page.toStdString();
    EXPECT_TRUE(page.contains(QString::fromUtf8("## Reading other pixels")));
    EXPECT_TRUE(page.contains(QString::fromUtf8("valuenoise(p)")));
    EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:")));
}

// Every fenced block of the help page is a snippet that compiles and renders, with the parameters
// Create Parameters adds for it.
TEST_F(NativeImageKernelTest, DocumentedExamplesCompile)
{
    NodePtr probe = makeKernel(NodePtr(), "");
    ASSERT_TRUE(bool(probe));
    const QString page = probe->makeDocumentation(false);
    const QStringList parts = page.split(QString::fromUtf8("```"));
    ASSERT_GE(parts.size(), 3);

    int examples = 0;
    for (int i = 1; i < parts.size(); i += 2) {
        QString block = parts[i];
        // The opening fence may name a language.
        block.remove(QRegularExpression(QString::fromUtf8("^[^\\n]*\\n")));
        const std::string snippet = block.toStdString();
        SCOPED_TRACE(snippet);

        NodePtr source = makeSource();
        NodePtr second = makeSource();
        NodePtr node = makeKernel(source, snippet, 2.);
        ASSERT_TRUE(source && second && node);
        connectNodes(second, node, 1, true);
        kernelOf(node)->createParameters();

        RenderedPlane plane;
        ASSERT_TRUE(renderRGBA(node, 0, _window, &plane));
        EXPECT_EQ(std::string(), errorOf(node));
        ++examples;
    }
    EXPECT_GE(examples, 8);
}

TEST_F(NativeImageKernelTest, NoUnplannedPulls)
{
    NodePtr source = makeSource();
    NodePtr second = makeSource();
    NodePtr unread = makeSource();
    ASSERT_TRUE(source && second && unread);
    setParitySourceExtraLayer(second, true);
    NodePtr node = makeKernel(source, "@rgba += sample(0, @P + set(3, 2, 0)) + sample(1, \"spec\", @P - set(2, 1, 0), \"gaussian\");\n@heat = @rgba.x;", 5.);
    ASSERT_TRUE(bool(node));
    connectNodes(second, node, 1, true);
    connectNodes(unread, node, 2, true);

    const std::vector<int> poolSizes { 1, 4 };
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        SCOPED_TRACE(mipmapLevel);
        const RectI window = paritySourceWindow(source, kTime, mipmapLevel);
        std::vector<int> unplannedPulls;
        const RenderMismatch m = renderBothWaysDirect(node, kTime, ViewIdx(0), mipmapLevel, window, poolSizes, std::function<void()>(), 0.f, &unplannedPulls);
        EXPECT_FALSE(m.any) << describe(m);
        ASSERT_EQ(poolSizes.size(), unplannedPulls.size());
        for (std::size_t p = 0; p < unplannedPulls.size(); ++p) {
            EXPECT_EQ(0, unplannedPulls[p]) << "pool " << poolSizes[p];
        }
    }
}
