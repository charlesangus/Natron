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

#include "Engine/Nodes/Scene/SceneRaster.h"

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <OpenImageIO/imageio.h>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "GpuPaintContext.h"

#include "Engine/AppInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Scene/GpuTextureBudget.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Nodes/Scene/USDTexturePaintInteract.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::chrono::steady_clock Clock;

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

USDTexturePaint*
getUSDTexturePaint(const NodePtr& node)
{
    return node ? dynamic_cast<USDTexturePaint*>(node->getEffectInstance().get()) : nullptr;
}

// Two quads filling the height of viewCamera(), red on the left and blue on the right, each with a tile of its own.
const char* const kTwoQuads = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Red" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (0, -2, 0), (0, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Red>
    }

    def Mesh "Blue" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -2, 0), (2, -2, 0), (2, 2, 0), (0, 2, 0)]
        texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Blue>
    }

    def Scope "Looks"
    {
        def Material "Red"
        {
            token outputs:surface.connect = </World/Looks/Red/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (1, 0, 0)
                token outputs:surface
            }
        }

        def Material "Blue"
        {
            token outputs:surface.connect = </World/Looks/Blue/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 1)
                token outputs:surface
            }
        }
    }
}
)usda";

// A quad filling the height of viewCamera(), on tile 1001, whose diffuseColor is the file tex.exr beside the scene.
const char* const kTexturedQuad = R"usda(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Quad" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Looks/Textured>
    }

    def Scope "Looks"
    {
        def Material "Textured"
        {
            token outputs:surface.connect = </World/Looks/Textured/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor.connect = </World/Looks/Textured/Texture.outputs:rgb>
                token outputs:surface
            }

            def Shader "Texture"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @tex.exr@
                float2 inputs:st.connect = </World/Looks/Textured/Reader.outputs:result>
                float3 outputs:rgb
            }

            def Shader "Reader"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }
        }
    }
}
)usda";

const int kTileSize = 1024;

// Writes into path an image no two texels of which a tile shows alike, in floats no half holds.
void
writeRampTexture(const std::string& path)
{
    const int size = 64;
    OIIO::ImageSpec spec(size, size, 3, OIIO::TypeDesc::FLOAT);
    std::vector<float> pixels;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            pixels.insert(pixels.end(), { (x + 0.37f) / size, (y + 0.61f) / size, (float)((x * 7 + y * 3) % 11) / 11.f });
        }
    }
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    ASSERT_TRUE(bool(out));
    ASSERT_TRUE(out->open(path, spec)) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();
}

// The texels of tile 1001 as paint renders them, RGBA. Empty after a gtest failure.
std::vector<float>
renderTexels(const NodePtr& paint)
{
    RectI rendered;
    const ImagePtr image = renderNodeImage(paint, paint->getRotoContext()->getTimelineCurrentTime(), ViewIdx(0), 0, RectI(0, 0, kTileSize, kTileSize), ImageLayerDesc::getRGBAComponents(), &rendered);

    if (!image || (image->getComponentsCount() != 4) || (image->getBitDepth() != eImageBitDepthFloat) || !image->getBounds().contains(RectI(0, 0, kTileSize, kTileSize))) {
        ADD_FAILURE() << "the tile did not render whole";

        return std::vector<float>();
    }
    std::vector<float> texels;
    Image::ReadAccess access(image.get());
    for (int y = 0; y < kTileSize; ++y) {
        const float* row = reinterpret_cast<const float*>(access.pixelAt(0, y));
        texels.insert(texels.end(), row, row + (std::size_t)kTileSize * 4);
    }

    return texels;
}

// How many texels of a and b differ in any bit.
std::size_t
texelsOff(const std::vector<float>& a,
          const std::vector<float>& b)
{
    if (a.size() != b.size()) {
        return std::max(a.size(), b.size()) / 4;
    }
    std::size_t off = 0;
    for (std::size_t i = 0; i < a.size(); i += 4) {
        off += std::memcmp(&a[i], &b[i], 4 * sizeof(float)) != 0;
    }

    return off;
}

// Orthographic, at z = 5 looking down -Z, 4 units high and 6 wide: red at u = 1/3 on the centre line.
SceneRaster::ExplicitCamera
viewCamera()
{
    SceneRaster::ExplicitCamera camera;

    camera.cameraToWorld[14] = 5.;
    camera.viewHeight = 4.;
    camera.aspect = 1.5;
    camera.orthographic = true;
    camera.nearClip = 0.1;
    camera.farClip = 100.;

    return camera;
}

const double kRedU = 1. / 3.;

// Each wait fails well inside the ctest timeout, which the whole suite shares.
const int kWaitMs = 10000;

bool
pumpUntil(const std::function<bool()>& done,
          int timeoutMs)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);

    while (!done()) {
        if (Clock::now() > deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }

    return true;
}

void
pumpFor(int ms)
{
    (void)pumpUntil([]() { return false; }, ms);
}

long
millisSince(const Clock::time_point& start)
{
    return (long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// Tells a slow prepare (active, or waited the whole bound) from one that was cancelled and never re-requested (idle).
std::string
paintPrepareState(const USDTexturePaint* effect,
                  const Clock::time_point& start)
{
    return std::string(" [prepareActive=") + (effect->isPaintPrepareActive() ? "1" : "0") + " generation=" + std::to_string((unsigned long long)effect->getPaintPrepareGeneration()) + " waitedMs=" + std::to_string(millisSince(start)) + "]";
}

/*
 * Building a host base (baking the base tiles from the input, then the resident upload) takes
 * 6-9 s in a debug build under normal load and over 12 s under a parallel repeat run.
 */
const int kHostBaseWaitMs = 30000;

::testing::AssertionResult
waitPrepared(const USDTexturePaint* effect)
{
    const Clock::time_point start = Clock::now();
    if (pumpUntil([effect]() { return effect->isPaintPrepared(); }, kHostBaseWaitMs)) {
        return ::testing::AssertionSuccess();
    }

    return ::testing::AssertionFailure() << "not prepared" << paintPrepareState(effect, start);
}

std::uint64_t
budgetUsed()
{
    return StormTextureBudget::budget().getUsedBytes();
}

// Picks the paint brush, as the viewer's toolbar does.
void
pickBrush(USDTexturePaint* effect)
{
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    const KnobButtonPtr brush = interact->brushAction.lock();

    interact->setCurrentTool(brush);
    interact->onRoleChangedInternal(interact->paintBrushToolGroup.lock());
    interact->onToolChangedInternal(brush);
}

/*
 * Picks tool, of the paint brush role, with the knob changes the viewer's toolbar makes
 * (NodeViewerContextPrivate::onToolActionTriggeredInternal()): those reach the node's knobChanged(),
 * where the preparation follows the tool. A button's trigger() leaves a checkable tool unpicked.
 */
void
pickPaintTool(USDTexturePaint* effect,
              const KnobButtonPtr& tool)
{
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    const KnobGroupPtr role = interact->paintBrushToolGroup.lock();
    const KnobButtonPtr current = interact->selectedToolAction.lock();
    const auto edit = [effect](const KnobBoolBasePtr& knob,
                               bool value) {
        if (knob->getValue() != value) {
            (void)knob->onValueChanged(value, ViewSpec::all(), 0, eValueChangedReasonUserEdited, nullptr);
        } else {
            (void)effect->onKnobValueChanged_public(knob.get(), eValueChangedReasonUserEdited, effect->getCurrentTime(), ViewSpec(0), true);
        }
    };

    edit(role, false);
    edit(role, true);
    if (current) {
        edit(current, false);
    }
    edit(tool, true);
}

// Holds the preparation's resident uploads and its grace for the scope of a test.
struct PrepareTimingForTest {
    PrepareTimingForTest(int sliceDelayMs,
                         int graceMs)
    {
        TexturePaintBase::setResidentSliceDelayForTesting(sliceDelayMs);
        TexturePaintBase::setResidentGraceForTesting(graceMs);
    }

    ~PrepareTimingForTest()
    {
        TexturePaintBase::setResidentSliceDelayForTesting(0);
        TexturePaintBase::setResidentGraceForTesting(5000);
    }
};
} // anonymous namespace

class USDTexturePaintPrepareTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _gpu.reset(new GpuPaintContext());
        _budgetBefore = budgetUsed();
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        _gpu.reset();
        BaseTest::TearDown();
    }

    bool gpuActive() const
    {
        return _gpu && _gpu->active();
    }

    // Prints that the test's GPU assertions do not run, when there is no GPU.
    void noteGpuGated() const
    {
        if (!gpuActive()) {
            const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
            std::printf("[  SKIPPED ] %s: GPU assertions skipped: no GPU\n", info ? info->name() : "");
        }
    }

    /**
     * A Direct USDTexturePaint with its brush picked over a USDRead of scene written into dir,
     * with 1K tiles and no session. Null after a gtest failure.
     **/
    NodePtr createPaint(const QTemporaryDir& dir,
                        NodePtr* reader,
                        const char* scene = kTwoQuads)
    {
        const QString path = dir.path() + QString::fromUtf8("/quads.usda");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || (file.write(scene) < 0)) {
            ADD_FAILURE() << "could not write " << path.toStdString();

            return NodePtr();
        }
        file.close();

        *reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
        KnobFilePtr fileKnob = *reader ? getKnob<KnobFile>(*reader, kUSDReadParamFile) : KnobFilePtr();
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        if (!fileKnob || !effect) {
            ADD_FAILURE() << "USDRead or USDTexturePaint is not registered";

            return NodePtr();
        }
        fileKnob->setValue(path.toStdString());
        connectNodes(*reader, paint, 0, true);
        getKnob<KnobChoice>(paint, kUSDTexturePaintParamTileResolution)->setValueFromID("1K", 0);
        getKnob<KnobChoice>(paint, kUSDTexturePaintParamBufferResolution)->setValueFromID("1K", 0);
        getKnob<KnobChoice>(paint, kUSDTexturePaintParamPaintModel)->setValueFromID("direct", 0);
        pickBrush(effect);

        return paint;
    }

    static double timeOf(const NodePtr& paint)
    {
        return paint->getRotoContext()->getTimelineCurrentTime();
    }

    // Asks paint to ready a pen-down through viewCamera(), as hovering a viewport with a brush does.
    static void requestPrepare(const NodePtr& paint)
    {
        getUSDTexturePaint(paint)->requestPaintPrepare(viewCamera(), timeOf(paint), ViewIdx(0));
    }

    // A pen stroke across the red quad, waited for.
    static void paintStroke(const NodePtr& paint)
    {
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        USDTexturePaintInteract* view = effect->getViewInteract();
        ASSERT_TRUE(view != nullptr);
        // A stroke with no finished preparation builds the host base itself.
        const int waitMs = effect->isPaintPrepared() ? kWaitMs : kHostBaseWaitMs;
        const Clock::time_point start = Clock::now();
        ASSERT_TRUE(view->penDown(viewCamera(), 1500, 1000, kRedU, 0.5, 1., 1., timeOf(paint)));
        EXPECT_TRUE(view->penMotion(kRedU + 0.02, 0.5, 1., 2.));
        EXPECT_TRUE(view->penMotion(kRedU + 0.04, 0.5, 1., 3.));
        EXPECT_TRUE(view->penUp());
        EXPECT_TRUE(pumpUntil([&]() { return !effect->isBaking() && !effect->getPaintInteract()->isPaintStrokePending(); }, waitMs))
            << "stroke not settled" << paintPrepareState(effect, start);
    }

    // What painting from the base gave.
    struct FromBase {
        std::vector<float> unpainted;
        std::vector<float> texels;
        TexturePaintBase::PaintPhaseStats before;
        TexturePaintBase::PaintPhaseStats after;
        std::size_t sessions = 0;
    };

    /**
     * Paints a stroke of the Clone tool, or of Reveal unless clone, whose Source is the background,
     * copying from away from where it paints, over a new scene; after a preparation if prepare,
     * and over a session already painted if below. Leaves the project empty.
     **/
    void paintFromBase(bool clone,
                       bool prepare,
                       bool below,
                       const char* scene,
                       FromBase* painted)
    {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        ASSERT_NO_FATAL_FAILURE(writeRampTexture((dir.path() + QString::fromUtf8("/tex.exr")).toStdString()));
        NodePtr reader;
        NodePtr paint = createPaint(dir, &reader, scene);
        ASSERT_TRUE(bool(paint));
        USDTexturePaint* effect = getUSDTexturePaint(paint);
        if (below) {
            ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
        }
        {
            const RotoPaintInteractPtr interact = effect->getPaintInteract();
            pickPaintTool(effect, clone ? interact->cloneAction.lock() : interact->revealAction.lock());
            ASSERT_EQ(clone ? eRotoToolClone : eRotoToolReveal, interact->selectedTool);
            interact->sourceTypeChoice.lock()->setValue(1);
        }
        painted->unpainted = renderTexels(paint);
        ASSERT_TRUE(effect->getViewInteract()->setCloneSource(kRedU + 0.11, 0.57));
        if (prepare) {
            requestPrepare(paint);
            ASSERT_TRUE(waitPrepared(effect));
        }

        painted->before = TexturePaintBase::getPaintPhaseStats();
        ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
        painted->after = TexturePaintBase::getPaintPhaseStats();
        painted->sessions = effect->getSessions().size();
        painted->texels = renderTexels(paint);
        paint.reset();
        reader.reset();
        getApp()->getProject()->reset(false, true);
    }

    // Waits until the budget holds no more than it did before the test.
    bool budgetBack(int timeoutMs) const
    {
        return pumpUntil([this]() { return budgetUsed() == _budgetBefore; }, timeoutMs);
    }

    // Waits until a preparation's resident upload has claimed its first tile, where a device paints.
    ::testing::AssertionResult uploadStarted(const USDTexturePaint* effect) const
    {
        const Clock::time_point start = Clock::now();
        if (pumpUntil([this]() { return budgetUsed() > _budgetBefore; }, kHostBaseWaitMs)) {
            return ::testing::AssertionSuccess();
        }

        return ::testing::AssertionFailure() << "upload not started" << paintPrepareState(effect, start);
    }

    std::uint64_t _budgetBefore = 0;

private:
    std::unique_ptr<GpuPaintContext> _gpu;
};

class USDTexturePaintPrepareRace : public USDTexturePaintPrepareTest { };

TEST_F(USDTexturePaintPrepareTest, PrepareThenPenDownReadsNoBasePagesFromHost)
{
    noteGpuGated();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    EXPECT_FALSE(getKnob<KnobBool>(paint, kTexturePaintParamPaintPrepared)->getValue());

    requestPrepare(paint);
    ASSERT_TRUE(waitPrepared(effect));
    EXPECT_TRUE(pumpUntil([&]() { return getKnob<KnobBool>(paint, kTexturePaintParamPaintPrepared)->getValue(); }, 5000));
    if (gpuActive()) {
        EXPECT_GT(effect->getResidentBaseBytes(), 0u);
        EXPECT_EQ(_budgetBefore + effect->getResidentBaseBytes(), budgetUsed()) << "the resident tiles are claimed against the budget";
    }

    const TexturePaintBase::PaintPhaseStats before = TexturePaintBase::getPaintPhaseStats();
    ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
    const TexturePaintBase::PaintPhaseStats after = TexturePaintBase::getPaintPhaseStats();
    ASSERT_FALSE(effect->getSessions().empty());
    if (gpuActive()) {
        EXPECT_GT(after.gpuDabStrokes, before.gpuDabStrokes);
        EXPECT_GT(after.pagesFromResident, before.pagesFromResident);
        EXPECT_EQ(before.pagesRead, after.pagesRead) << "the base pages under the stroke came from the resident tiles";
        EXPECT_EQ(before.composeAroundPagesRead, after.composeAroundPagesRead);
    } else {
        EXPECT_EQ(before.pagesFromResident, after.pagesFromResident);
    }
}

// A Reveal stroke names a Bg input as its Source; its new session lays nothing under it, so its
// pen-down adopts the paint the hover readied as any other brush's does.
TEST_F(USDTexturePaintPrepareTest, RevealAfterPrepareAdoptsIt)
{
    noteGpuGated();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);
    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    pickPaintTool(effect, interact->revealAction.lock());
    ASSERT_EQ(eRotoToolReveal, interact->selectedTool);

    requestPrepare(paint);
    ASSERT_TRUE(waitPrepared(effect));

    const TexturePaintBase::PaintPhaseStats before = TexturePaintBase::getPaintPhaseStats();
    ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
    const TexturePaintBase::PaintPhaseStats after = TexturePaintBase::getPaintPhaseStats();
    const auto count = [](const TexturePaintBase::PaintPhaseStats& stats,
                          const char* reason) {
        const std::map<std::string, quint64>::const_iterator it = stats.prepareAdoptions.find(reason);
        return (it != stats.prepareAdoptions.end()) ? it->second : quint64(0);
    };
    EXPECT_EQ(count(before, "adopted") + 1, count(after, "adopted"));
    EXPECT_EQ(count(before, "key differs"), count(after, "key differs"));
    if (gpuActive()) {
        EXPECT_GT(after.pagesFromResident, before.pagesFromResident) << "the paint under the stroke came from the resident tiles";
    }
}

TEST_F(USDTexturePaintPrepareTest, BaseReadFromResidentTilesMatchesTheFile)
{
    noteGpuGated();
    for (const bool clone : { true, false }) {
        SCOPED_TRACE(clone ? "Clone" : "Reveal");
        FromBase host;
        ASSERT_NO_FATAL_FAILURE(paintFromBase(clone, false, false, kTexturedQuad, &host));
        FromBase resident;
        ASSERT_NO_FATAL_FAILURE(paintFromBase(clone, true, false, kTexturedQuad, &resident));
        ASSERT_FALSE(host.texels.empty());
        EXPECT_EQ(0u, texelsOff(host.texels, resident.texels));

        // Reveal from the background has no offset: it lays the base where the base already shows.
        if (clone) {
            EXPECT_GT(texelsOff(host.unpainted, host.texels), 0u) << "the stroke copied other texels than it covers";
        }
        if (gpuActive()) {
            EXPECT_GT(host.after.gpuDabStrokes, host.before.gpuDabStrokes);
            EXPECT_GT(host.after.pagesRead, host.before.pagesRead);
            EXPECT_EQ(host.before.pagesFromResident, host.after.pagesFromResident);
            EXPECT_GT(resident.after.gpuDabStrokes, resident.before.gpuDabStrokes);
            EXPECT_GT(resident.after.pagesFromResident, resident.before.pagesFromResident);
            EXPECT_EQ(resident.before.pagesRead, resident.after.pagesRead) << "the base came from the resident tiles";
        }
    }
}

// Under a painted session the resident tiles hold its paint, which the base does not.
TEST_F(USDTexturePaintPrepareTest, BaseUnderAPaintedSessionIsReadFromHost)
{
    noteGpuGated();
    for (const bool clone : { true, false }) {
        SCOPED_TRACE(clone ? "Clone" : "Reveal");
        FromBase host;
        ASSERT_NO_FATAL_FAILURE(paintFromBase(clone, false, true, kTexturedQuad, &host));
        FromBase resident;
        ASSERT_NO_FATAL_FAILURE(paintFromBase(clone, true, true, kTexturedQuad, &resident));
        ASSERT_EQ(2u, resident.sessions);
        ASSERT_FALSE(host.texels.empty());
        EXPECT_EQ(0u, texelsOff(host.texels, resident.texels));
        if (gpuActive()) {
            EXPECT_GT(resident.after.pagesFromResident, resident.before.pagesFromResident) << "the paint under the stroke is still resident";
            EXPECT_GT(resident.after.pagesRead, resident.before.pagesRead) << "the base is read from its file";
        }
    }
}

// The meshes' own colours are full floats, which the tiles the resident ones are read from round.
TEST_F(USDTexturePaintPrepareTest, MeshColourBaseIsReadFromHost)
{
    noteGpuGated();
    FromBase host;
    ASSERT_NO_FATAL_FAILURE(paintFromBase(true, false, false, kTwoQuads, &host));
    FromBase resident;
    ASSERT_NO_FATAL_FAILURE(paintFromBase(true, true, false, kTwoQuads, &resident));
    ASSERT_FALSE(host.texels.empty());
    EXPECT_EQ(0u, texelsOff(host.texels, resident.texels));
    if (gpuActive()) {
        EXPECT_GT(resident.after.pagesRead, resident.before.pagesRead);
    }
}

TEST_F(USDTexturePaintPrepareTest, PenDownDuringPrepareDoesNotWait)
{
    noteGpuGated();
    const PrepareTimingForTest timing(120000, 0);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    if (gpuActive()) {
        ASSERT_TRUE(uploadStarted(effect));
    }
    const Clock::time_point start = Clock::now();
    ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
    EXPECT_LT(millisSince(start), kHostBaseWaitMs) << "the stroke waited for the resident upload";
    ASSERT_FALSE(effect->getSessions().empty());
    if (gpuActive()) {
        EXPECT_FALSE(effect->isPaintPrepared()) << "the resident upload is still held back";
    }

    effect->cancelPaintPrepare();
    EXPECT_TRUE(budgetBack(kWaitMs));
    EXPECT_EQ(0u, effect->getResidentBaseBytes());
}

TEST_F(USDTexturePaintPrepareTest, ResidentTilesFollowTheInput)
{
    noteGpuGated();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    ASSERT_TRUE(waitPrepared(effect));
    if (gpuActive()) {
        EXPECT_GT(effect->getResidentBaseBytes(), 0u);
    }

    disconnectNodes(reader, paint, true);
    EXPECT_FALSE(effect->isPaintPrepared());
    EXPECT_EQ(0u, effect->getResidentBaseBytes()) << "the resident tiles held the input as it was";
    EXPECT_TRUE(budgetBack(kWaitMs));

    connectNodes(reader, paint, 0, true);
    EXPECT_FALSE(effect->isPaintPrepared()) << "a changed input readies nothing until asked";
    requestPrepare(paint);
    ASSERT_TRUE(waitPrepared(effect));
    if (gpuActive()) {
        EXPECT_GT(effect->getResidentBaseBytes(), 0u);
    }
}

TEST_F(USDTexturePaintPrepareTest, DeleteDuringPrepareEndsClean)
{
    noteGpuGated();
    const PrepareTimingForTest timing(120000, 5000);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    if (gpuActive()) {
        ASSERT_TRUE(uploadStarted(effect));
    } else {
        pumpFor(200);
    }
    const Clock::time_point start = Clock::now();
    paint->destroyNode(false, false);
    paint.reset();
    EXPECT_TRUE(budgetBack(kWaitMs));
    EXPECT_LT(millisSince(start), 10000);
    EXPECT_EQ(_budgetBefore, budgetUsed());
}

TEST_F(USDTexturePaintPrepareTest, ResetDuringPrepareEndsClean)
{
    noteGpuGated();
    const PrepareTimingForTest timing(120000, 5000);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    if (gpuActive()) {
        ASSERT_TRUE(uploadStarted(effect));
    } else {
        pumpFor(200);
    }
    const Clock::time_point start = Clock::now();
    paint.reset();
    reader.reset();
    getApp()->getProject()->reset(false, true);
    EXPECT_TRUE(budgetBack(kWaitMs));
    EXPECT_LT(millisSince(start), 10000);
    EXPECT_EQ(_budgetBefore, budgetUsed());
}

TEST_F(USDTexturePaintPrepareTest, ToolSwitchDuringPrepareEndsClean)
{
    noteGpuGated();
    const PrepareTimingForTest timing(120000, 200);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    if (gpuActive()) {
        ASSERT_TRUE(uploadStarted(effect));
    } else {
        pumpFor(200);
    }
    const KnobButtonPtr pencil = effect->getPaintInteract()->pencilAction.lock();
    ASSERT_TRUE(bool(pencil));
    pickPaintTool(effect, pencil);
    EXPECT_FALSE(USDTexturePaintInteract::isPaintBrushTool((int)effect->getPaintInteract()->selectedTool));
    EXPECT_FALSE(effect->isPaintPrepared());
    EXPECT_TRUE(budgetBack(kWaitMs)) << "a tool that is no brush lets the resident tiles go after the grace";
    EXPECT_EQ(0u, effect->getResidentBaseBytes());
}

TEST_F(USDTexturePaintPrepareTest, ToolSwitchKeepsResidentTilesThroughTheGrace)
{
    noteGpuGated();
    const PrepareTimingForTest timing(0, 600000);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    requestPrepare(paint);
    ASSERT_TRUE(waitPrepared(effect));
    const std::uint64_t resident = effect->getResidentBaseBytes();
    if (gpuActive()) {
        EXPECT_GT(resident, 0u);
    }

    const RotoPaintInteractPtr interact = effect->getPaintInteract();
    pickPaintTool(effect, interact->pencilAction.lock());
    EXPECT_FALSE(USDTexturePaintInteract::isPaintBrushTool((int)interact->selectedTool));
    pumpFor(200);
    EXPECT_EQ(resident, effect->getResidentBaseBytes()) << "a quick switch back finds the tiles still resident";
    pickPaintTool(effect, interact->brushAction.lock());
    EXPECT_TRUE(USDTexturePaintInteract::isPaintBrushTool((int)interact->selectedTool));
    EXPECT_TRUE(waitPrepared(effect)) << "picking a brush readies the last camera again";
    EXPECT_EQ(resident, effect->getResidentBaseBytes());
}

TEST_F(USDTexturePaintPrepareRace, RequestRacingAStopEndsPrepared)
{
    const int kRounds = 12;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    for (int round = 0; round < kRounds; ++round) {
        requestPrepare(paint);
        std::atomic<bool> go(false);
        std::thread stopper([&go, effect]() {
            while (!go.load()) {
                std::this_thread::yield();
            }
            effect->stopPaintPrepareForTesting();
        });
        go = true;
        // The stop lands before, during or after this request, depending on the round.
        for (int i = 0; i < round * 2; ++i) {
            std::this_thread::yield();
        }
        requestPrepare(paint);
        stopper.join();
        requestPrepare(paint);
        ASSERT_TRUE(waitPrepared(effect)) << "round " << round;
    }
}

TEST_F(USDTexturePaintPrepareTest, NoPrepareAfterQuitUntilActivated)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    USDTexturePaint* effect = getUSDTexturePaint(paint);

    effect->quitBackgroundWork(true);
    requestPrepare(paint);
    pumpFor(500);
    EXPECT_FALSE(effect->isPaintPrepared()) << "a quit node takes no request";

    paint->deactivate(NodesList(), true, false, true, false);
    paint->activate(NodesList(), true, false);
    ASSERT_TRUE(paint->isActivated());
    requestPrepare(paint);
    EXPECT_TRUE(waitPrepared(effect)) << "an activated node takes requests again";
}

TEST_F(USDTexturePaintPrepareTest, NoPrepareOnProjectLoad)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader;
    NodePtr paint = createPaint(dir, &reader);
    ASSERT_TRUE(bool(paint));
    ASSERT_NO_FATAL_FAILURE(paintStroke(paint));
    const std::string name = paint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("texture-paint-prepare.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    paint.reset();
    reader.reset();
    project->reset(false, true);
    ASSERT_TRUE(budgetBack(kWaitMs));
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    USDTexturePaint* effect = getUSDTexturePaint(loaded);
    ASSERT_TRUE(effect != nullptr);
    pumpFor(1000);
    EXPECT_FALSE(effect->isPaintPrepared());
    EXPECT_FALSE(getKnob<KnobBool>(loaded, kTexturePaintParamPaintPrepared)->getValue());
    EXPECT_EQ(0u, effect->getResidentBaseBytes());
    EXPECT_EQ(_budgetBefore, budgetUsed());
}
