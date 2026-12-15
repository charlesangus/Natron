// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <ofxNatron.h>

#include <list>
#include <string>
#include <thread>
#include <vector>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "ContextTestEffects.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/VectorBlur.h"
#include "Engine/Nodes/Fluid/Fluid2D.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Loop/LoopFrameBake.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kFormatWidth = 64;
const int kFormatHeight = 32;

struct KnobExpectation {
    const char* name;
    const char* label;
};

const KnobExpectation kLabels[] = {
    { kNatronParamFormatChoice, "Format" },
    { kFluid2DParamResolutionScale, "Resolution Scale" },
    { kFluid2DParamBoundary, "Boundary" },
    { kFluid2DParamDensityChannel, "Density Channel" },
    { kFluid2DParamTemperatureChannel, "Temperature Channel" },
    { kFluid2DParamVelocityMode, "Velocity Mode" },
    { kFluid2DParamVelocityScale, "Velocity Scale" },
    { kFluid2DParamAdvection, "Advection" },
    { kFluid2DParamTolerance, "Tolerance" },
    { kFluid2DParamMaxVCycles, "Max V Cycles" },
    { kFluid2DParamBuoyancy, "Buoyancy" },
    { kFluid2DParamDensityWeight, "Density Weight" },
    { kFluid2DParamDissipation, "Dissipation" },
    { kFluid2DParamCooling, "Cooling" },
    { kFluid2DParamVorticity, "Vorticity" },
    { kFluid2DParamTurbulence, "Turbulence" },
    { kFluid2DParamTurbulenceScale, "Turbulence Scale" },
    { kFluid2DParamTurbulenceSeed, "Turbulence Seed" },
    { kFluid2DParamStartFrame, "Start Frame" },
    { kFluid2DParamSubsteps, "Substeps" },
    { kFluid2DParamReset, "Reset" },
    { kFluid2DParamInfo, "Info" },
    { kFluid2DParamCacheFile, "Cache File" },
    { kFluid2DParamBakeEnd, "Bake End" },
    { kFluid2DParamBake, "Bake" },
    { kFluid2DParamLoadFromCache, "Load From Cache" },
    { kFluid2DParamClearCache, "Clear Cache" },
};

ImageLayerDesc
densityLayer()
{
    return ImageLayerDesc(kFluid2DLayerDensity, std::vector<std::string>(1, "density"));
}

// The density plane of node at frame over the whole format.
bool
renderDensity(const NodePtr& node,
              int frame,
              bool byPassCache,
              RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!renderNodePlanesDirect(node, (double)frame, ViewIdx(0), 0, RectI(0, 0, kFormatWidth, kFormatHeight), std::list<ImageLayerDesc>(1, densityLayer()), &planes, &error, byPassCache)) {
        ADD_FAILURE() << "frame " << frame << ": " << error;

        return false;
    }
    if (planes.size() != 1) {
        ADD_FAILURE() << "frame " << frame << ": " << planes.size() << " planes rendered";

        return false;
    }
    *plane = planes.front();

    return true;
}

double
totalDensity(const RenderedPlane& plane)
{
    double total = 0.;

    for (float value : plane.pixels) {
        total += value;
    }

    return total;
}

// The density-weighted mean height of plane, in pixels.
double
densityCentroidY(const RenderedPlane& plane)
{
    const std::size_t width = (std::size_t)plane.window.width();
    double weighted = 0.;
    double total = 0.;

    for (std::size_t index = 0; index < plane.pixels.size(); ++index) {
        const double y = (double)plane.window.y1 + (double)(index / width) + 0.5;
        weighted += y * plane.pixels[index];
        total += plane.pixels[index];
    }

    return (total > 0.) ? weighted / total : -1.;
}

LoopFrameSeries
seriesOf(U64 hash)
{
    LoopFrameSeries series;
    series.hash = hash;

    return series;
}
} // namespace

class Fluid2DTest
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

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr addFluid()
    {
        NodePtr node = add(PLUGINID_NATRON_FLUID2D);

        if (node) {
            KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kNatronParamFormatSize));
            KnobDoublePtr par = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kNatronParamFormatPar));
            EXPECT_TRUE(size != NULL);
            EXPECT_TRUE(par != NULL);
            if (size && par) {
                size->setValue(kFormatWidth, ViewSpec::all(), 0);
                size->setValue(kFormatHeight, ViewSpec::all(), 1);
                par->setValue(1.);
            }
        }

        return node;
    }

    static void setScale(const NodePtr& node,
                         double scale)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kFluid2DParamResolutionScale));

        ASSERT_TRUE(knob != NULL);
        knob->setValue(scale);
    }

    static RectD rodAt(const NodePtr& node,
                       unsigned mipmapLevel)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        const StatusEnum stat = effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod, &isProjectFormat);

        EXPECT_EQ(eStatusOK, stat);

        return rod;
    }

    static std::map<std::string, int> producedPlanes(const NodePtr& node)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        EffectInstance::ComponentsNeededMap comps;
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime = 0.;
        int passThroughView = 0;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
        int passThroughInputNb = -1;
        std::map<std::string, int> planes;

        effect->getComponentsNeededAndProduced_public(effect->getRenderHash(), kTime, ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInputNb);
        const std::list<ImageLayerDesc>& outputs = comps[-1];
        for (std::list<ImageLayerDesc>::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            planes[it->getLayerID()] = it->getNumComponents();
        }

        return planes;
    }

    // A Fluid2D in a Closed box fed by a hot, dense disc near the bottom of the format.
    NodePtr addBuoyantFluid()
    {
        NodePtr node = addFluid();
        NodePtr source = add(PLUGINID_NATRON_RADIAL);

        if (!node || !source) {
            return NodePtr();
        }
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

    std::vector<NodePtr> _nodes;
};

TEST_F(Fluid2DTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_FLUID2D, 1, "Fluid2D");
}

TEST_F(Fluid2DTest, EveryControlIsAKnobLabelledWithItsReadableName)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    for (const KnobExpectation& expected : kLabels) {
        KnobIPtr knob = node->getKnobByName(expected.name);
        ASSERT_TRUE(knob != NULL) << expected.name;
        EXPECT_EQ(std::string(expected.label), knob->getLabel()) << expected.name;
    }
}

TEST_F(Fluid2DTest, EveryControlHasATooltip)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    for (const KnobExpectation& expected : kLabels) {
        KnobIPtr knob = node->getKnobByName(expected.name);
        ASSERT_TRUE(knob != NULL) << expected.name;
        EXPECT_FALSE(knob->getHintToolTip().empty()) << expected.name;
    }
}

TEST_F(Fluid2DTest, NodeDefaultsAreTheUsefulOnes)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = dynamic_cast<Fluid2D*>(node->getEffectInstance().get());
    ASSERT_TRUE(fluid != NULL);

    const Fluid2DParams read = fluid->readParams(kTime, ViewIdx(0));

    EXPECT_EQ(eFluid2DBoundaryOpen, read.boundary);
    EXPECT_EQ(eFluid2DAdvectionMacCormack, read.advection);
    EXPECT_EQ(eFluid2DVelocityInputAdd, read.velocityMode);
    EXPECT_EQ(1.f, read.velocityScale);
    EXPECT_EQ(1.f, read.buoyancy);
    EXPECT_EQ(0.f, read.densityWeight);
    EXPECT_EQ(0.f, read.dissipation);
    EXPECT_FLOAT_EQ(0.1f, read.cooling);
    EXPECT_FLOAT_EQ(0.2f, read.vorticity);
    EXPECT_EQ(0.f, read.turbulence);
    EXPECT_EQ(0u, read.turbulenceSeed);
    EXPECT_FLOAT_EQ(1e-4f, read.tolerance);
    EXPECT_EQ(1, read.substeps);
    EXPECT_EQ(48.f, read.turbulenceScale);
    EXPECT_EQ(30, read.maxVCycles);
}

TEST_F(Fluid2DTest, SourceAndDomainDefaults)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    KnobDoublePtr scale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kFluid2DParamResolutionScale));
    KnobChoicePtr density = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kFluid2DParamDensityChannel));
    KnobChoicePtr temperature = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kFluid2DParamTemperatureChannel));
    KnobIntPtr start = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kFluid2DParamStartFrame));
    ASSERT_TRUE(scale != NULL);
    ASSERT_TRUE(density != NULL);
    ASSERT_TRUE(temperature != NULL);
    ASSERT_TRUE(start != NULL);

    EXPECT_EQ(1., scale->getValue());
    EXPECT_EQ((int)eFluid2DChannelAlpha, density->getValue());
    EXPECT_EQ((int)eFluid2DChannelAlpha, temperature->getValue());
    EXPECT_EQ(1, start->getValue());
}

// The grid size and the first frame are read once per run of frames, so they cannot vary over time.
TEST_F(Fluid2DTest, ResolutionScaleAndStartFrameCannotBeAnimated)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    KnobIPtr scale = node->getKnobByName(kFluid2DParamResolutionScale);
    KnobIPtr start = node->getKnobByName(kFluid2DParamStartFrame);
    ASSERT_TRUE(scale != NULL);
    ASSERT_TRUE(start != NULL);

    EXPECT_FALSE(scale->isAnimationEnabled());
    EXPECT_FALSE(start->isAnimationEnabled());
}

TEST_F(Fluid2DTest, EachRenderContextAnInputReadsHasItsOwnFrameSeries)
{
    NodePtr node = addFluid();
    NodePtr reader = add(kTestPluginIDContextReader);
    NodePtr alone = addFluid();
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(reader != NULL);
    ASSERT_TRUE(alone != NULL);
    connectNodes(reader, node, Fluid2D::kInputSource, true);
    Fluid2D* fluid = fluidOf(node);
    Fluid2D* aloneFluid = fluidOf(alone);
    ASSERT_TRUE(fluid != NULL);
    ASSERT_TRUE(aloneFluid != NULL);
    const RenderContextPtr two = RenderContext::Builder().set(contextTestVariable(), RenderContextValue(2.)).build();
    const RenderContextPtr three = RenderContext::Builder().set(contextTestVariable(), RenderContextValue(3.)).build();

    EXPECT_EQ(0u, fluid->frameSeries(ViewIdx(0)).contextKey);
    LoopFrameSeries underTwo;
    LoopFrameSeries underThree;
    LoopFrameSeries aloneUnderTwo;
    {
        ActionContextScope scope(true, two);
        underTwo = fluid->frameSeries(ViewIdx(0));
        aloneUnderTwo = aloneFluid->frameSeries(ViewIdx(0));
    }
    {
        ActionContextScope scope(true, three);
        underThree = fluid->frameSeries(ViewIdx(0));
    }
    EXPECT_NE(0u, underTwo.contextKey);
    EXPECT_NE(0u, underThree.contextKey);
    EXPECT_NE(underTwo.contextKey, underThree.contextKey);
    EXPECT_FALSE(underTwo == underThree);
    // A simulation that reads no variable shares one series across contexts.
    EXPECT_EQ(0u, aloneUnderTwo.contextKey);
}

TEST_F(Fluid2DTest, TheNodeHasSourceVelocityAndCollisionInputs)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);

    ASSERT_EQ(3, node->getNInputs());
    EXPECT_EQ(std::string("Source"), node->getInputLabel(Fluid2D::kInputSource));
    EXPECT_EQ(std::string("Velocity"), node->getInputLabel(Fluid2D::kInputVelocity));
    EXPECT_EQ(std::string("Collision"), node->getInputLabel(Fluid2D::kInputCollision));
}

TEST_F(Fluid2DTest, RegionOfDefinitionIsTheFormatAtAnyRenderScaleAndResolutionScale)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);

    for (unsigned level = 0; level <= 1; ++level) {
        const RectD rod = rodAt(node, level);
        EXPECT_EQ(0., rod.x1) << "mipmap level " << level;
        EXPECT_EQ(0., rod.y1) << "mipmap level " << level;
        EXPECT_EQ((double)kFormatWidth, rod.x2) << "mipmap level " << level;
        EXPECT_EQ((double)kFormatHeight, rod.y2) << "mipmap level " << level;
    }

    setScale(node, 0.5);
    for (unsigned level = 0; level <= 1; ++level) {
        const RectD rod = rodAt(node, level);
        EXPECT_EQ(0., rod.x1) << "mipmap level " << level;
        EXPECT_EQ(0., rod.y1) << "mipmap level " << level;
        EXPECT_EQ((double)kFormatWidth, rod.x2) << "mipmap level " << level;
        EXPECT_EQ((double)kFormatHeight, rod.y2) << "mipmap level " << level;
    }

    Fluid2D* fluid = dynamic_cast<Fluid2D*>(node->getEffectInstance().get());
    ASSERT_TRUE(fluid != NULL);
    int width = 0;
    int height = 0;
    ASSERT_TRUE(fluid->getDomainSize(kTime, ViewIdx(0), &width, &height));
    EXPECT_EQ(kFormatWidth / 2, width);
    EXPECT_EQ(kFormatHeight / 2, height);
}

TEST_F(Fluid2DTest, DeclaresTheDensityTemperatureAndVelocityPlanes)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);

    const std::map<std::string, int> planes = producedPlanes(node);

    ASSERT_EQ(1u, planes.count(kFluid2DLayerDensity));
    ASSERT_EQ(1u, planes.count(kFluid2DLayerTemperature));
    ASSERT_EQ(1u, planes.count(kFluid2DLayerVelocity));
    EXPECT_EQ(1, planes.find(kFluid2DLayerDensity)->second);
    EXPECT_EQ(1, planes.find(kFluid2DLayerTemperature)->second);
    EXPECT_EQ(2, planes.find(kFluid2DLayerVelocity)->second);
}

TEST_F(Fluid2DTest, EveryInputIsAskedForTheWholeFormatWhateverTheWindowAndScales)
{
    NodePtr node = addFluid();
    NodePtr source = add(PLUGINID_NATRON_RADIAL);
    NodePtr velocity = add(PLUGINID_NATRON_RADIAL);
    NodePtr collision = add(PLUGINID_NATRON_RADIAL);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(velocity != NULL);
    ASSERT_TRUE(collision != NULL);
    connectNodes(source, node, Fluid2D::kInputSource, true);
    connectNodes(velocity, node, Fluid2D::kInputVelocity, true);
    connectNodes(collision, node, Fluid2D::kInputCollision, true);
    setScale(node, 0.5);

    EffectInstancePtr effect = node->getEffectInstance();
    const RectD domain(0., 0., (double)kFormatWidth, (double)kFormatHeight);
    const RectD window(3., 2., 9., 7.);
    const NodePtr inputs[] = { source, velocity, collision };

    for (unsigned level = 0; level <= 1; ++level) {
        RoIMap rois;
        effect->getRegionsOfInterest_public(kTime, RenderScale::fromMipmapLevel(level), domain, window, ViewIdx(0), &rois);
        for (const NodePtr& input : inputs) {
            const RoIMap::const_iterator found = rois.find(input->getEffectInstance());
            ASSERT_TRUE(found != rois.end()) << "mipmap level " << level;
            EXPECT_TRUE(found->second == domain) << "mipmap level " << level;
        }
    }
}

TEST_F(Fluid2DTest, InfoShowsTheDomainAndTheMemoryEstimate)
{
    NodePtr node = addFluid();
    ASSERT_TRUE(node != NULL);
    KnobStringPtr info = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kFluid2DParamInfo));
    ASSERT_TRUE(info != NULL);

    setScale(node, 2.);
    EXPECT_NE(std::string::npos, info->getValue().find("128 x 64 cells")) << info->getValue();
}

TEST_F(Fluid2DTest, ABuoyantSourceRisesFrameByFrame)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    RenderedPlane early;
    RenderedPlane late;
    ASSERT_TRUE(renderDensity(node, 4, true, &early));
    EXPECT_EQ(4, fluid->stepCount());
    ASSERT_TRUE(renderDensity(node, 24, true, &late));
    EXPECT_EQ(24, fluid->stepCount());

    ASSERT_GT(totalDensity(early), 0.);
    ASSERT_GT(totalDensity(late), 0.);
    const double earlyY = densityCentroidY(early);
    const double lateY = densityCentroidY(late);
    EXPECT_GT(lateY, earlyY + 2.) << "centroid at frame 4: " << earlyY << ", at frame 24: " << lateY;

    const std::vector<int> frames = fluid->frameCache()->frames(seriesOf(fluid->simulationHash()));
    ASSERT_EQ(24u, frames.size());
    EXPECT_EQ(1, frames.front());
    EXPECT_EQ(24, frames.back());
}

TEST_F(Fluid2DTest, ScrubbingBackReplaysStoredFramesWithoutStepping)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    RenderedPlane plane;
    ASSERT_TRUE(renderDensity(node, 24, true, &plane));
    ASSERT_EQ(24, fluid->stepCount());

    RenderedPlane scrubbed;
    ASSERT_TRUE(renderDensity(node, 10, true, &scrubbed));
    EXPECT_EQ(24, fluid->stepCount());
    EXPECT_GT(totalDensity(scrubbed), 0.);

    RenderedPlane before;
    ASSERT_TRUE(renderDensity(node, 0, true, &before));
    EXPECT_EQ(24, fluid->stepCount());
    EXPECT_EQ(0., totalDensity(before));
}

TEST_F(Fluid2DTest, AnEditRestartsFromTheStartFrame)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    RenderedPlane plane;
    ASSERT_TRUE(renderDensity(node, 12, true, &plane));
    ASSERT_EQ(12, fluid->stepCount());
    const U64 before = fluid->simulationHash();

    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBuoyancy, { 2. }));
    const U64 edited = fluid->simulationHash();
    EXPECT_NE(before, edited);
    ASSERT_TRUE(renderDensity(node, 6, true, &plane));
    EXPECT_EQ(12 + 6, fluid->stepCount());
    EXPECT_TRUE(fluid->frameCache()->frames(seriesOf(before)).empty());
    const std::vector<int> frames = fluid->frameCache()->frames(seriesOf(edited));
    ASSERT_EQ(6u, frames.size());
    EXPECT_EQ(1, frames.front());

    KnobButtonPtr reset = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kFluid2DParamReset));
    ASSERT_TRUE(reset != NULL);
    reset->trigger();
    EXPECT_NE(edited, fluid->simulationHash());
    EXPECT_TRUE(fluid->frameCache()->frames(seriesOf(edited)).empty());
    ASSERT_TRUE(renderDensity(node, 6, true, &plane));
    EXPECT_EQ(12 + 6 + 6, fluid->stepCount());
}

TEST_F(Fluid2DTest, ConcurrentRendersOfAFrameStepItOnce)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    RenderedPlane planes[2];
    bool rendered[2] = { false, false };
    std::thread first([&]() { rendered[0] = renderDensity(node, 20, false, &planes[0]); });
    std::thread second([&]() { rendered[1] = renderDensity(node, 20, false, &planes[1]); });
    first.join();
    second.join();

    ASSERT_TRUE(rendered[0]);
    ASSERT_TRUE(rendered[1]);
    EXPECT_EQ(20, fluid->stepCount());
    EXPECT_EQ(planes[0].pixels, planes[1].pixels);
}

namespace {
ImageLayerDesc
layerNamed(const std::string& name)
{
    if (name == kFluid2DLayerVelocity) {
        const char* channels[] = { "x", "y" };

        return ImageLayerDesc(name, std::vector<std::string>(channels, channels + 2));
    }

    return ImageLayerDesc(name, std::vector<std::string>(1, name));
}

bool
renderLayer(const NodePtr& node,
            const ImageLayerDesc& layer,
            unsigned mipmapLevel,
            const RectI& window,
            RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, layer), &planes, &error, false) || planes.size() != 1) {
        ADD_FAILURE() << layer.getLayerID() << ": " << error;

        return false;
    }
    *plane = planes.front();

    return true;
}

// The mean of each 2 x 2 block of full: the plane a half-scale request must equal.
std::vector<float>
boxDownscale(const RenderedPlane& full)
{
    const int width = full.window.width();
    const int height = full.window.height();
    const std::size_t nComps = full.pixels.size() / ((std::size_t)width * (std::size_t)height);
    std::vector<float> out((std::size_t)(width / 2) * (std::size_t)(height / 2) * nComps);

    for (int y = 0; y < height / 2; ++y) {
        for (int x = 0; x < width / 2; ++x) {
            for (std::size_t c = 0; c < nComps; ++c) {
                double sum = 0.;
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dx = 0; dx < 2; ++dx) {
                        sum += full.pixels[((std::size_t)(2 * y + dy) * width + (2 * x + dx)) * nComps + c];
                    }
                }
                out[((std::size_t)y * (width / 2) + x) * nComps + c] = (float)(sum / 4.);
            }
        }
    }

    return out;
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

TEST_F(Fluid2DTest, AHalfScaleRequestIsABoxDownscaleOfTheFullRender)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    setScale(node, 1.);

    for (const char* name : { kFluid2DLayerDensity, kFluid2DLayerTemperature, kFluid2DLayerVelocity }) {
        RenderedPlane full;
        RenderedPlane half;
        ASSERT_TRUE(renderLayer(node, layerNamed(name), 0, RectI(0, 0, kFormatWidth, kFormatHeight), &full)) << name;
        ASSERT_TRUE(renderLayer(node, layerNamed(name), 1, RectI(0, 0, kFormatWidth / 2, kFormatHeight / 2), &half)) << name;
        const std::vector<float> expected = boxDownscale(full);

        ASSERT_EQ(expected.size(), half.pixels.size()) << name;
        EXPECT_GT(maxAbs(expected), 0.) << name << " is empty, the comparison proves nothing";
        double worst = 0.;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            worst = std::max(worst, (double)std::fabs(expected[i] - half.pixels[i]));
        }
        EXPECT_LT(worst, 1e-5) << name;
    }
}

TEST_F(Fluid2DTest, ARegionOfInterestRenderIsTheCropOfTheFullRender)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);

    // Cell-per-pixel ratios on both sides of 1, at full and half scale.
    for (double resolution : { 1., 0.75, 2. }) {
        setScale(node, resolution);
        for (unsigned level = 0; level < 2; ++level) {
            const int width = kFormatWidth >> level;
            const int height = kFormatHeight >> level;
            const RectI crop(width / 5, height / 4, width - width / 6, height - height / 5);
            for (const char* name : { kFluid2DLayerDensity, kFluid2DLayerVelocity }) {
                RenderedPlane full;
                RenderedPlane part;
                ASSERT_TRUE(renderLayer(node, layerNamed(name), level, RectI(0, 0, width, height), &full));
                ASSERT_TRUE(renderLayer(node, layerNamed(name), level, crop, &part));
                const std::size_t nComps = full.pixels.size() / ((std::size_t)width * (std::size_t)height);
                ASSERT_EQ((std::size_t)crop.width() * crop.height() * nComps, part.pixels.size());
                bool same = true;
                for (int y = crop.y1; y < crop.y2 && same; ++y) {
                    for (int x = crop.x1; x < crop.x2 && same; ++x) {
                        for (std::size_t c = 0; c < nComps; ++c) {
                            const float a = full.pixels[((std::size_t)y * width + x) * nComps + c];
                            const float b = part.pixels[((std::size_t)(y - crop.y1) * crop.width() + (x - crop.x1)) * nComps + c];
                            if (a != b) {
                                same = false;
                                ADD_FAILURE() << name << " scale " << resolution << " level " << level << " differs at " << x << "," << y;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST_F(Fluid2DTest, TheColourPlaneIsAPreviewOfTheDensity)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    setScale(node, 1.);

    RenderedPlane density;
    RenderedPlane colour;
    ASSERT_TRUE(renderLayer(node, layerNamed(kFluid2DLayerDensity), 0, RectI(0, 0, kFormatWidth, kFormatHeight), &density));
    ASSERT_TRUE(renderLayer(node, ImageLayerDesc::getRGBAComponents(), 0, RectI(0, 0, kFormatWidth, kFormatHeight), &colour));
    ASSERT_EQ(density.pixels.size() * 4, colour.pixels.size());
    EXPECT_GT(maxAbs(density.pixels), 0.);
    for (std::size_t i = 0; i < density.pixels.size(); ++i) {
        for (std::size_t c = 0; c < 4; ++c) {
            ASSERT_EQ(density.pixels[i], colour.pixels[i * 4 + c]) << i;
        }
    }
}

TEST_F(Fluid2DTest, VectorBlurReadsTheVelocityLayerAsMotion)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    setScale(node, 1.);
    NodePtr blur = add(PLUGINID_NATRON_VECTORBLUR);
    ASSERT_TRUE(blur != NULL);
    connectNodes(node, blur, kVectorBlurInputSource, true);
    KnobLayerSelect* uv = dynamic_cast<KnobLayerSelect*>(blur->getKnobByName(kVectorBlurParamUV).get());
    ASSERT_TRUE(uv != NULL);
    uv->setLayer(kFluid2DLayerVelocity);
    uv->setChannels({ "x", "y" });
    ASSERT_TRUE(setKnobValues(blur, kVectorBlurParamScale, { 4. }));

    const RectI window(0, 0, kFormatWidth, kFormatHeight);
    RenderedPlane velocity;
    RenderedPlane before;
    RenderedPlane after;
    ASSERT_TRUE(renderLayer(node, layerNamed(kFluid2DLayerVelocity), 0, window, &velocity));
    EXPECT_GT(maxAbs(velocity.pixels), 0.) << "the fluid is not moving";
    ASSERT_TRUE(renderLayer(node, ImageLayerDesc::getRGBAComponents(), 0, window, &before));
    ASSERT_TRUE(renderLayer(blur, ImageLayerDesc::getRGBAComponents(), 0, window, &after));
    ASSERT_EQ(before.pixels.size(), after.pixels.size());
    double moved = 0.;
    for (std::size_t i = 0; i < before.pixels.size(); ++i) {
        moved = std::max(moved, (double)std::fabs(before.pixels[i] - after.pixels[i]));
    }
    EXPECT_GT(moved, 1e-4);
}

namespace {
bool
setCacheFile(const NodePtr& node,
             const QString& pattern)
{
    KnobOutputFilePtr cacheFile = node ? std::dynamic_pointer_cast<KnobOutputFile>(node->getKnobByName(kFluid2DParamCacheFile)) : KnobOutputFilePtr();

    if (!cacheFile) {
        return false;
    }
    cacheFile->setValue(pattern.toStdString());

    return true;
}

// The simulated frame stored for the node's current settings, unpacked.
bool
storedGrid(Fluid2D* fluid,
           int frame,
           Fluid2DGrid* grid)
{
    ImagePtr image = fluid->frameCache()->lookup(seriesOf(fluid->simulationHash()), frame);

    return image && fluid2DUnpack(*image, grid);
}

void
expectNear(const std::vector<float>& a,
           const std::vector<float>& b,
           const char* what)
{
    ASSERT_EQ(a.size(), b.size()) << what;
    float worst = 0.f;
    float magnitude = 0.f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        worst = std::max(worst, std::fabs(a[i] - b[i]));
        magnitude = std::max(magnitude, std::fabs(a[i]));
    }
    // The loaded run restarts the pressure solver's warm start, so the runs differ by about
    // the solver's tolerance, which float cannot push below 1e-6.
    EXPECT_LE(worst, 1e-4f * magnitude) << what;
}
} // namespace

// The tightest tolerance a float pressure solve reaches within the default cycle budget.
#define BAKE_TEST_PREPARE(node)                                         \
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamTolerance, { 1e-6 })); \
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamMaxVCycles, { 30. }))

TEST_F(Fluid2DTest, LoadingBakedFramesContinuesLikeAnUnbakedRun)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);
    BAKE_TEST_PREPARE(node);

    RenderedPlane unbaked;
    ASSERT_TRUE(renderDensity(node, 14, true, &unbaked));
    Fluid2DGrid reference;
    ASSERT_TRUE(storedGrid(fluid, 14, &reference));

    ASSERT_TRUE(setCacheFile(node, dir.path() + QString::fromUtf8("/smoke.####.exr")));
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBakeEnd, { 10. }));
    const U64 hash = fluid->simulationHash();
    std::string error;
    ASSERT_TRUE(fluid->bakeFrames(&error)) << error;
    for (int frame = 1; frame <= 10; ++frame) {
        const std::string path = fluid->bakedFramePath(frame);
        ASSERT_TRUE(QFileInfo(QString::fromUtf8(path.c_str())).isFile()) << path;
        LoopFrameBake::FrameInfo info;
        ASSERT_TRUE(LoopFrameBake::readFrameInfo(path, &info, &error)) << error;
        EXPECT_TRUE(info.hasHash) << "frame " << frame;
        EXPECT_EQ(hash, info.hash) << "frame " << frame;
    }
    EXPECT_FALSE(QFileInfo(QString::fromUtf8(fluid->bakedFramePath(11).c_str())).exists());
    EXPECT_EQ(hash, fluid->simulationHash());

    fluid->frameCache()->clear();
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamLoadFromCache, { 1. }));
    EXPECT_EQ(hash, fluid->simulationHash());
    const int stepsBefore = fluid->stepCount();
    RenderedPlane loaded;
    ASSERT_TRUE(renderDensity(node, 14, true, &loaded));
    EXPECT_EQ(4, fluid->stepCount() - stepsBefore);

    Fluid2DGrid continued;
    ASSERT_TRUE(storedGrid(fluid, 14, &continued));
    expectNear(reference.density, continued.density, "density");
    expectNear(reference.temperature, continued.temperature, "temperature");
    expectNear(reference.u, continued.u, "u");
    expectNear(reference.v, continued.v, "v");
    ASSERT_EQ(unbaked.pixels.size(), loaded.pixels.size());
    expectNear(unbaked.pixels, loaded.pixels, "density plane");
}

TEST_F(Fluid2DTest, ASettingEditedAfterBakingMakesTheFramesStaleAndNotLoaded)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    ASSERT_TRUE(setCacheFile(node, dir.path() + QString::fromUtf8("/smoke.####.exr")));
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBakeEnd, { 6. }));
    std::string error;
    ASSERT_TRUE(fluid->bakeFrames(&error)) << error;
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamLoadFromCache, { 1. }));

    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBuoyancy, { 2. }));
    fluid->frameCache()->clear();
    const int stepsBefore = fluid->stepCount();
    RenderedPlane plane;
    ASSERT_TRUE(renderDensity(node, 6, true, &plane));
    EXPECT_EQ(6, fluid->stepCount() - stepsBefore) << "the stale frames were used";

    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_NE(std::string::npos, message.toStdString().find("baked under other settings")) << message.toStdString();
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(Fluid2DTest, TheBakeKnobsAreNotPartOfTheSimulation)
{
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);
    const U64 before = fluid->simulationHash();

    ASSERT_TRUE(setCacheFile(node, QString::fromUtf8("/tmp/smoke.####.exr")));
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBakeEnd, { 37. }));
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamLoadFromCache, { 1. }));
    EXPECT_EQ(before, fluid->simulationHash());
}

TEST_F(Fluid2DTest, ClearCacheEmptiesTheStoreAndLeavesTheFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = addBuoyantFluid();
    ASSERT_TRUE(node != NULL);
    Fluid2D* fluid = fluidOf(node);
    ASSERT_TRUE(fluid != NULL);

    ASSERT_TRUE(setCacheFile(node, dir.path() + QString::fromUtf8("/smoke.####.exr")));
    ASSERT_TRUE(setKnobValues(node, kFluid2DParamBakeEnd, { 4. }));
    std::string error;
    ASSERT_TRUE(fluid->bakeFrames(&error)) << error;
    EXPECT_LT(0u, fluid->frameCache()->bytes());

    KnobButtonPtr clearCache = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kFluid2DParamClearCache));
    ASSERT_TRUE(clearCache != NULL);
    clearCache->trigger();
    EXPECT_EQ(0u, fluid->frameCache()->bytes());
    EXPECT_TRUE(fluid->frameCache()->frames(seriesOf(fluid->simulationHash())).empty());
    EXPECT_TRUE(QFileInfo(QString::fromUtf8(fluid->bakedFramePath(4).c_str())).isFile());
}

TEST_F(Fluid2DTest, AnAnamorphicVelocityInputCoversTheDomainInCanonicalPixels)
{
    // Half as many pixels at twice the width each, and half the value in those pixels: the
    // same motion over the same extent as the square-pixel input.
    struct VelocityInput {
        double width;
        double par;
        double velocityX;
    };
    const VelocityInput inputs[2] = { { (double)kFormatWidth, 1., 0.5 }, { (double)kFormatWidth / 2., 2., 0.25 } };
    Fluid2DGrid grids[2];

    for (int i = 0; i < 2; ++i) {
        NodePtr node = addFluid();
        NodePtr velocity = add(PLUGINID_NATRON_CONSTANT);
        ASSERT_TRUE(node != NULL);
        ASSERT_TRUE(velocity != NULL);
        ASSERT_TRUE(setKnobValue(velocity, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentFormat)));
        ASSERT_TRUE(setKnobValues(velocity, kNatronParamFormatSize, { inputs[i].width, (double)kFormatHeight }));
        ASSERT_TRUE(setKnobValues(velocity, kNatronParamFormatPar, { inputs[i].par }));
        ASSERT_TRUE(setKnobValues(velocity, kConstantParamColor, { inputs[i].velocityX, 0., 0., 1. }));
        connectNodes(velocity, node, Fluid2D::kInputVelocity, true);
        Fluid2D* fluid = fluidOf(node);
        ASSERT_TRUE(fluid != NULL);

        RenderedPlane density;
        ASSERT_TRUE(renderDensity(node, 1, true, &density));
        ASSERT_TRUE(storedGrid(fluid, 1, &grids[i])) << "input " << i;
    }

    ASSERT_EQ(grids[0].width, grids[1].width);
    ASSERT_EQ(grids[0].height, grids[1].height);
    const std::size_t columns = (std::size_t)grids[1].width + 1;
    std::vector<float> rightHalf;
    for (std::size_t index = 0; index < grids[1].u.size(); ++index) {
        if ((index % columns) >= columns / 2) {
            rightHalf.push_back(grids[1].u[index]);
        }
    }
    EXPECT_GT(maxAbs(grids[0].u), 0.) << "the square-pixel input moved nothing, the comparison proves nothing";
    EXPECT_GT(maxAbs(rightHalf), 0.) << "the anamorphic input does not reach the right of the domain";
    expectNear(grids[0].u, grids[1].u, "velocity x");
    expectNear(grids[0].v, grids[1].v, "velocity y");
}

TEST(Fluid2DMemory, GrowsWithTheDomainAndHasNoCap)
{
    EXPECT_EQ(0u, fluid2DEstimateMemoryBytes(0, 10));
    const std::size_t small = fluid2DEstimateMemoryBytes(256, 256);
    const std::size_t large = fluid2DEstimateMemoryBytes(8192, 4096);

    EXPECT_GT(small, (std::size_t)256 * 256 * 4 * 4);
    EXPECT_GT(large, small * 400);
}
