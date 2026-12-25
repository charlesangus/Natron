// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativePluginIdentity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Gpu/GpuTestSelector.h"
#include "Tests/Native/NativeGpuParity.h"

#include "Engine/AppManager.h"
#include "Engine/GpuContext.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Fluid/Fluid2D.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

const int kFormatWidth = 64;
const int kFormatHeight = 32;
const int kLastFrame = 5;
const double kRelativeTolerance = 1e-3;

// Installs a forced GPU context for its lifetime: the application's own may refuse a CPU-type device.
class ForcedGpuContext {
public:
    ForcedGpuContext()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            return;
        }
        _previous = appPTR->swapGpuContextForTests(std::move(forced));
        _installed = true;
    }

    ~ForcedGpuContext()
    {
        if (_installed) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_previous));
            forced.reset();
        }
    }

    ForcedGpuContext(const ForcedGpuContext&) = delete;
    ForcedGpuContext& operator=(const ForcedGpuContext&) = delete;

    bool installed() const { return _installed; }

private:
    std::unique_ptr<GpuContext> _previous;
    bool _installed = false;
};

// Puts every Fluid2D on the GPU, however small its domain, for its lifetime.
class ForcedGpuPlacement {
public:
    ForcedGpuPlacement() { Fluid2D::forceGpuPlacementForTests(true); }
    ~ForcedGpuPlacement() { Fluid2D::forceGpuPlacementForTests(false); }
    ForcedGpuPlacement(const ForcedGpuPlacement&) = delete;
    ForcedGpuPlacement& operator=(const ForcedGpuPlacement&) = delete;
};

ImageLayerDesc
layerNamed(const std::string& name)
{
    if (name == kFluid2DLayerVelocity) {
        const char* channels[] = { "x", "y" };

        return ImageLayerDesc(name, std::vector<std::string>(channels, channels + 2));
    }

    return ImageLayerDesc(name, std::vector<std::string>(1, name));
}

double
maxAbs(const std::vector<float>& values)
{
    double m = 0.;
    for (float v : values) {
        m = std::max(m, (double)std::fabs(v));
    }

    return m;
}

} // namespace

class Fluid2DGpuTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    // A Fluid2D in a Closed box fed by a hot, dense disc near the bottom of the format.
    NodePtr addBuoyantFluid()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_FLUID2D));
        NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_RADIAL));
        EXPECT_TRUE(node != NULL);
        EXPECT_TRUE(source != NULL);
        if (!node || !source) {
            return NodePtr();
        }
        _nodes.push_back(node);
        _nodes.push_back(source);
        KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kNatronParamFormatSize));
        KnobDoublePtr par = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kNatronParamFormatPar));
        EXPECT_TRUE(size != NULL);
        EXPECT_TRUE(par != NULL);
        if (!size || !par) {
            return NodePtr();
        }
        size->setValue(kFormatWidth, ViewSpec::all(), 0);
        size->setValue(kFormatHeight, ViewSpec::all(), 1);
        par->setValue(1.);
        EXPECT_TRUE(setKnobValue(source, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamBottomLeft, { 26., 2. }));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamSize, { 12., 8. }));
        EXPECT_TRUE(setKnobValues(source, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValue(node, kFluid2DParamBoundary, std::string("closed")));
        connectNodes(source, node, Fluid2D::kInputSource, true);

        return node;
    }

    static Fluid2D* fluidOf(const NodePtr& node)
    {
        return node ? dynamic_cast<Fluid2D*>(node->getEffectInstance().get()) : 0;
    }

    // The buoyant fluid with the disc's alpha as fuel too, wind and every turbulence band.
    NodePtr addBurningFluid()
    {
        NodePtr node = addBuoyantFluid();
        if (!node) {
            return node;
        }
        EXPECT_TRUE(setKnobValue(node, kFluid2DParamFuelChannel, std::string("alpha")));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamWindDirection, { 30. }));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamWindSpeed, { 1.5 }));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamWindStrength, { 0.5 }));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamTurbulence, { 1. }));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamTurbulenceMedium, { 0.5 }));
        EXPECT_TRUE(setKnobValues(node, kFluid2DParamTurbulenceSmall, { 0.25 }));

        return node;
    }

    // Frames 1 to kLastFrame in order, then each layer of the last, as the viewer's playback does.
    static bool renderRun(const NodePtr& node,
                          std::vector<RenderedPlane>* layers,
                          bool withFire = false)
    {
        std::vector<const char*> names = { kFluid2DLayerDensity, kFluid2DLayerTemperature, kFluid2DLayerVelocity };
        if (withFire) {
            names.push_back(kFluid2DLayerFuel);
            names.push_back(kFluid2DLayerFlame);
        }
        std::list<ImageLayerDesc> wanted;
        for (const char* name : names) {
            wanted.push_back(layerNamed(name));
        }
        for (int frame = 1; frame <= kLastFrame; ++frame) {
            layers->clear();
            std::string error;
            if (!renderNodePlanesDirect(node, (double)frame, ViewIdx(0), 0, RectI(0, 0, kFormatWidth, kFormatHeight), wanted, layers, &error, true)) {
                ADD_FAILURE() << "frame " << frame << ": " << error;

                return false;
            }
        }

        return layers->size() == wanted.size();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(Fluid2DGpuTest, ForcedGpuPlacementMatchesTheCpuRun)
{
    ForcedGpuContext context;
    if (!context.installed()) {
        reportNoGpu("no Vulkan device");

        return;
    }

    std::vector<RenderedPlane> cpu;
    {
        NodePtr node = addBuoyantFluid();
        ASSERT_TRUE(node != NULL);
        Fluid2D* fluid = fluidOf(node);
        ASSERT_TRUE(fluid != NULL);
        ASSERT_TRUE(renderRun(node, &cpu));
        EXPECT_EQ(kLastFrame, fluid->stepCount());
        EXPECT_EQ(0, fluid->gpuStepCount()) << "a domain this small stays on the CPU unless forced";
    }

    std::vector<RenderedPlane> gpu;
    {
        ForcedGpuPlacement placement;
        NodePtr node = addBuoyantFluid();
        ASSERT_TRUE(node != NULL);
        Fluid2D* fluid = fluidOf(node);
        ASSERT_TRUE(fluid != NULL);
        ASSERT_TRUE(renderRun(node, &gpu));
        EXPECT_EQ(kLastFrame, fluid->stepCount());
        EXPECT_GT(fluid->gpuStepCount(), 0);
    }

    ASSERT_EQ(cpu.size(), gpu.size());
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        const std::string name = cpu[i].layer.getLayerID();
        ASSERT_EQ(cpu[i].pixels.size(), gpu[i].pixels.size()) << name;
        const double scale = maxAbs(cpu[i].pixels);
        EXPECT_GT(scale, 0.) << name << " is empty, the comparison proves nothing";
        double worst = 0.;
        for (std::size_t p = 0; p < cpu[i].pixels.size(); ++p) {
            worst = std::max(worst, (double)std::fabs(cpu[i].pixels[p] - gpu[i].pixels[p]));
        }
        EXPECT_LE(worst, kRelativeTolerance * scale) << name;
    }
}

TEST_F(Fluid2DGpuTest, ForcedGpuPlacementBurnsLikeTheCpuRun)
{
    ForcedGpuContext context;
    if (!context.installed()) {
        reportNoGpu("no Vulkan device");

        return;
    }

    std::vector<RenderedPlane> cpu;
    {
        NodePtr node = addBurningFluid();
        ASSERT_TRUE(node != NULL);
        Fluid2D* fluid = fluidOf(node);
        ASSERT_TRUE(fluid != NULL);
        ASSERT_TRUE(renderRun(node, &cpu, true));
        EXPECT_EQ(0, fluid->gpuStepCount());
    }

    std::vector<RenderedPlane> gpu;
    {
        ForcedGpuPlacement placement;
        NodePtr node = addBurningFluid();
        ASSERT_TRUE(node != NULL);
        Fluid2D* fluid = fluidOf(node);
        ASSERT_TRUE(fluid != NULL);
        ASSERT_TRUE(renderRun(node, &gpu, true));
        EXPECT_EQ(kLastFrame, fluid->stepCount());
        EXPECT_GT(fluid->gpuStepCount(), 0);
    }

    ASSERT_EQ(cpu.size(), gpu.size());
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        const std::string name = cpu[i].layer.getLayerID();
        ASSERT_EQ(cpu[i].pixels.size(), gpu[i].pixels.size()) << name;
        const double scale = maxAbs(cpu[i].pixels);
        EXPECT_GT(scale, 0.) << name << " is empty, the comparison proves nothing";
        double worst = 0.;
        for (std::size_t p = 0; p < cpu[i].pixels.size(); ++p) {
            worst = std::max(worst, (double)std::fabs(cpu[i].pixels[p] - gpu[i].pixels[p]));
        }
        EXPECT_LE(worst, kRelativeTolerance * scale) << name;
    }
}

TEST_F(Fluid2DGpuTest, ALostRuntimeFallsBackToTheCpu)
{
    ForcedGpuContext context;
    if (!context.installed()) {
        reportNoGpu("no Vulkan device");

        return;
    }

    std::vector<RenderedPlane> cpu;
    {
        NodePtr node = addBuoyantFluid();
        ASSERT_TRUE(node != NULL);
        ASSERT_TRUE(renderRun(node, &cpu));
    }

    ForcedGpuPlacement placement;
    gpu::GpuRuntime* const runtime = appPTR->getGpuContext()->runtime();
    ASSERT_TRUE(runtime != NULL);
    runtime->device().injectFault(gpu::GpuFaultPlan::Kind::DeviceLost, 1);

    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);
    std::vector<RenderedPlane> lost;
    ASSERT_TRUE(renderRun(node, &lost));
    EXPECT_EQ(kLastFrame, fluid->stepCount());
    EXPECT_EQ(0, fluid->gpuStepCount());
    EXPECT_TRUE(runtime->isLost());

    ASSERT_EQ(cpu.size(), lost.size());
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        ASSERT_EQ(cpu[i].pixels.size(), lost[i].pixels.size());
        const double scale = maxAbs(cpu[i].pixels);
        double worst = 0.;
        for (std::size_t p = 0; p < cpu[i].pixels.size(); ++p) {
            worst = std::max(worst, (double)std::fabs(cpu[i].pixels[p] - lost[i].pixels[p]));
        }
        EXPECT_LE(worst, 1e-6 * scale) << cpu[i].layer.getLayerID();
    }
}

#else

TEST(Fluid2DGpu, BuiltWithoutTheGpuBackend)
{
    reportNoGpu("built without the GPU backend");
}

#endif // NATRON_HAVE_GPU
