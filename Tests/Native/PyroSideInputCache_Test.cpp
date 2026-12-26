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

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <openvdb/openvdb.h>

#include <QString>
#include <QStringList>

#include "Tests/BaseTest.h"
#include "Tests/TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/RenderContext.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Native/NativeGpuParity.h"
#endif

#define kPyroSideTestMicrosolverID "test.natron.built-in.PyroSideInputMicrosolver"
#define kPyroSideTestStaticVolumeID "test.natron.built-in.PyroSideInputStaticVolume"
#define kPyroSideTestAnimatedVolumeID "test.natron.built-in.PyroSideInputAnimatedVolume"
#define kPyroSideTestSolverID "test.natron.built-in.PyroSideInputSolver"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kSideInput = 1;
constexpr double kVoxelSize = 0.5;
// Outside the simulation's tiles, so its value must be dropped.
constexpr int kOutsideVoxel = 20;

// While positive, the test volumes' renders count themselves in gRendersEntered and then take this
// long, so another caller can arrive while one converts.
std::atomic<int> gSlowRenderMs { 0 };
std::atomic<int> gRendersEntered { 0 };

RenderContextName
sideTestVariable()
{
    return RenderContextName::plain("v");
}

double
sideTestValue(const RenderContextPtr& context)
{
    const RenderContextValue* value = context ? context->find(sideTestVariable()) : nullptr;
    const double* asDouble = value ? std::get_if<double>(value) : nullptr;

    return asDouble ? *asDouble : 0.;
}

// The simulation's field the side inputs are converted onto: two tiles along x.
const SparseTileField&
simulationField()
{
    static const SparseTileField field = []() {
        SparseTileField f(kVoxelSize, { 0., 0., 0. });
        f.setActiveTiles({ SparseTileCoord { 0, 0, 0 }, SparseTileCoord { 1, 0, 0 } });

        return f;
    }();

    return field;
}

PyroSideInputCache&
solverCache()
{
    static PyroSideInputCache cache;

    return cache;
}

// A density and a force volume on the simulation's lattice, valued @p value.
StatusEnum
buildVolumes(GeoDetailBuilder& detail,
             float value)
{
    geoInitializeOpenVDB();
    const openvdb::math::Transform::Ptr transform = sparseTileFieldTransform(simulationField());
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    openvdb::Vec3fGrid::Ptr force = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f));
    density->setTransform(transform);
    force->setTransform(transform);
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            for (int k = 0; k < 8; ++k) {
                density->tree().setValue(openvdb::Coord(i, j, k), value);
                force->tree().setValue(openvdb::Coord(i, j, k), openvdb::Vec3f(0.f, value, 0.f));
            }
        }
    }
    density->tree().setValue(openvdb::Coord(kOutsideVoxel, 0, 0), value);
    geoAppendVDB(detail, GeoVDBGridBaseConstPtr(density), "density");
    geoAppendVDB(detail, GeoVDBGridBaseConstPtr(force), "force");

    return eStatusOK;
}

/**
 * @brief A VDB generator whose value is 1 plus the context variable v, the same at every frame,
 * or, animated, the frame plus v.
 **/
template <bool ANIMATED>
class SideTestVolume
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new SideTestVolume(n);
    }

    explicit SideTestVolume(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL
    {
        RenderContextReadSet reads;
        reads.add(sideTestVariable());

        return reads;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = ANIMATED ? kPyroSideTestAnimatedVolumeID : kPyroSideTestStaticVolumeID,
        .label = ANIMATED ? "Test Pyro Side Input Animated Volume" : "Test Pyro Side Input Static Volume",
        .outputKind = eDataKindGeometry,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual StatusEnum getPreferredMetadataAt(double /*time*/,
                                              ViewIdx /*view*/,
                                              NodeMetadata& metadata) OVERRIDE FINAL
    {
        metadata.setIsFrameVarying(ANIMATED);

        return eStatusOK;
    }

    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const int slowMs = gSlowRenderMs.load();
        if (slowMs > 0) {
            ++gRendersEntered;
            std::this_thread::sleep_for(std::chrono::milliseconds(slowMs));
        }
        const float value = (float)((ANIMATED ? args.time : 1.) + sideTestValue(getCurrentRenderContext()));

        return renderGeometryGenerator([value](GeoDetailBuilder& detail, std::string* /*error*/) { return buildVolumes(detail, value); }, outputDetail, errorMessage);
    }
};

constexpr InputSpec kSideTestMicrosolverInputs[] = {
    InputSpec { .label = "Input", .kind = eDataKindNetwork, .optional = true },
    InputSpec { .label = "Side", .kind = eDataKindGeometry, .optional = true },
};

constexpr NodeSpec
sideTestMicrosolverSpec()
{
    NodeSpec spec = PyroMicrosolverNode::makeSpec(kPyroSideTestMicrosolverID, "Test Pyro Side Input Microsolver", "");
    spec.inputs = kSideTestMicrosolverInputs;

    return spec;
}

class SideTestMicrosolver
    : public PyroMicrosolverNode {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new SideTestMicrosolver(n);
    }

    explicit SideTestMicrosolver(NodePtr n)
        : PyroMicrosolverNode(n)
    {
    }

    virtual PyroMicrosolverStepConstPtr makeStep(double /*substepTime*/,
                                                 ViewIdx /*view*/,
                                                 const PyroMicrosolverInputs& /*inputs*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PyroMicrosolverStepConstPtr();
    }

    virtual std::vector<int> sideInputs() const OVERRIDE FINAL
    {
        return { kSideInput };
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

private:
    static constexpr NodeSpec kNodeSpec = sideTestMicrosolverSpec();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

/**
 * @brief Stands in for PyroSolver reading a microsolver's side input: it outputs the detail the
 * microsolver on its input 0 sees on its side input, read through solverCache() under its own
 * render context.
 **/
class SideTestSolver
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new SideTestSolver(n);
    }

    explicit SideTestSolver(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Forces", .kind = eDataKindNetwork, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kPyroSideTestSolverID,
        .label = "Test Pyro Side Input Solver",
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const EffectInstancePtr head = getInput(0);
        const PyroMicrosolverNode* microsolver = dynamic_cast<const PyroMicrosolverNode*>(head.get());
        if (!microsolver || microsolver->sideInputs().empty()) {
            *errorMessage = "no microsolver with a side input on input 0";

            return eStatusFailed;
        }
        PyroSideInputTilesConstPtr tiles;
        const PyroSideInputStatus status = solverCache().get(microsolver->getInput(microsolver->sideInputs().front()), args.time, args.view, args.byPassCache, getCurrentRenderContext(), simulationField(), &tiles, errorMessage);
        if ((status != PyroSideInputStatus::eOk) || !tiles || !tiles->detail()) {
            return eStatusFailed;
        }
        *outputDetail = tiles->detail();

        return eStatusOK;
    }
};

template <class EFFECT>
void
registerSideTestPlugin()
{
    EffectInstancePtr node(EFFECT::BuildEffect(NodePtr()));
    std::map<std::string, void (*)()> functions;

    testRegisteredPluginIds().insert(node->getPluginID());
    functions.insert(std::make_pair("BuildEffect", (void (*)())&EFFECT::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);
    const QString label = QString::fromUtf8(node->getPluginLabel().c_str());
    Plugin* p = appPTR->registerPlugin(QString(), QStringList(QString::fromUtf8(PLUGIN_GROUP_OTHER)), QString::fromUtf8(node->getPluginID().c_str()), label,
                                       QString(), QStringList(), false, false, binary, false, node->getMajorVersion(), node->getMinorVersion(), false);
    // Registered after AppManager::load(), which assigns the label script names are made from.
    p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(label));
}

void
registerSideTestPluginsOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        registerSideTestPlugin<SideTestMicrosolver>();
        registerSideTestPlugin<SideTestVolume<false>>();
        registerSideTestPlugin<SideTestVolume<true>>();
        registerSideTestPlugin<SideTestSolver>();
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class PyroSideInputCacheTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerSideTestPluginsOnce();
        BaseTest::SetUp();
        solverCache().clear();
    }

    virtual void TearDown() OVERRIDE
    {
        resetSlowRenders();
        solverCache().clear();
        BaseTest::TearDown();
    }

    // A microsolver reading @p volume on its side input.
    NodePtr createMicrosolverReading(const NodePtr& volume)
    {
        NodePtr microsolver = createNode(QString::fromUtf8(kPyroSideTestMicrosolverID));

        if (microsolver && volume) {
            EXPECT_TRUE(microsolver->connectInput(volume, kSideInput));
        }

        return microsolver;
    }

    static EffectInstancePtr sideInputOf(const NodePtr& microsolver)
    {
        return microsolver->getEffectInstance()->getInput(kSideInput);
    }

    static void resetSlowRenders()
    {
        gSlowRenderMs = 0;
        gRendersEntered = 0;
    }

    // Waits until a test volume's render has started; false after 30 seconds.
    static bool waitForARender()
    {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        while (gRendersEntered.load() == 0) {
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(30)) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return true;
    }

    // Reads @p input through @p cache at every substep of frames 1 to 10, as a solve does.
    static void solveTenFrames(PyroSideInputCache& cache,
                               const EffectInstancePtr& input,
                               std::vector<PyroSideInputTilesConstPtr>* perFrame)
    {
        for (int frame = 1; frame <= 10; ++frame) {
            for (int substep = 0; substep < 4; ++substep) {
                PyroSideInputTilesConstPtr tiles;
                std::string error;
                ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, (double)frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
                ASSERT_TRUE(tiles != nullptr);
                if (substep == 0) {
                    perFrame->push_back(tiles);
                } else {
                    EXPECT_TRUE(tiles == perFrame->back()) << "frame " << frame << " substep " << substep;
                }
            }
            cache.trim();
        }
    }
};

TEST_F(PyroSideInputCacheTest, ASideInputTakesAGeometryNodeWhileTheNetworkInputRefusesIt)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    NodePtr microsolver = createNode(QString::fromUtf8(kPyroSideTestMicrosolverID));
    ASSERT_TRUE(volume != nullptr);
    ASSERT_TRUE(microsolver != nullptr);

    EXPECT_EQ(Node::eCanConnectInput_ok, microsolver->canConnectInput(volume, kSideInput));
    EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, microsolver->canConnectInput(volume, 0));
}

TEST_F(PyroSideInputCacheTest, AStaticSideInputConvertsOnceOverTenFramesOfFourSubsteps)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);
    NodePtr microsolver = createMicrosolverReading(volume);
    ASSERT_TRUE(microsolver != nullptr);

    PyroSideInputCache cache;
    std::vector<PyroSideInputTilesConstPtr> perFrame;
    solveTenFrames(cache, sideInputOf(microsolver), &perFrame);

    EXPECT_EQ(1u, cache.conversionCount());
    EXPECT_EQ(1u, cache.entryCount());
    ASSERT_EQ(10u, perFrame.size());
    for (const PyroSideInputTilesConstPtr& tiles : perFrame) {
        EXPECT_TRUE(tiles == perFrame.front());
    }
}

TEST_F(PyroSideInputCacheTest, AnAnimatedSideInputConvertsOncePerFrame)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestAnimatedVolumeID));
    ASSERT_TRUE(volume != nullptr);
    NodePtr microsolver = createMicrosolverReading(volume);
    ASSERT_TRUE(microsolver != nullptr);

    PyroSideInputCache cache;
    std::vector<PyroSideInputTilesConstPtr> perFrame;
    solveTenFrames(cache, sideInputOf(microsolver), &perFrame);

    EXPECT_EQ(10u, cache.conversionCount());
    // Each frame's trim drops the frame before.
    EXPECT_EQ(1u, cache.entryCount());
    ASSERT_EQ(10u, perFrame.size());
    for (int frame = 1; frame <= 10; ++frame) {
        const SparseTileField& field = perFrame[(std::size_t)frame - 1]->field();
        const int density = field.scalarFieldIndex("density");
        ASSERT_GE(density, 0);
        EXPECT_FLOAT_EQ((float)frame, field.scalarValue(density, 1, 1, 1));
    }
}

TEST_F(PyroSideInputCacheTest, TilesMatchTheSimulationsSlotsAndDropWhatLiesOutside)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);

    PyroSideInputCache cache;
    PyroSideInputTilesConstPtr tiles;
    std::string error;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(volume->getEffectInstance(), 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
    ASSERT_TRUE(tiles != nullptr);

    const SparseTileField& field = tiles->field();
    EXPECT_TRUE(field.topology().coords() == simulationField().topology().coords());
    const int density = field.scalarFieldIndex("density");
    const int force = field.vectorFieldIndex("force");
    ASSERT_GE(density, 0);
    ASSERT_GE(force, 0);
    EXPECT_FLOAT_EQ(1.f, field.scalarValue(density, 3, 4, 5));
    EXPECT_FLOAT_EQ(1.f, field.vectorValue(force, 3, 4, 5)[1]);
    EXPECT_FLOAT_EQ(0.f, field.scalarValue(density, 12, 0, 0));
    EXPECT_FLOAT_EQ(0.f, field.scalarValue(density, kOutsideVoxel, 0, 0));
}

TEST_F(PyroSideInputCacheTest, AChangedTopologyOrContentHashConvertsAgain)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);
    const EffectInstancePtr input = volume->getEffectInstance();

    PyroSideInputCache cache;
    PyroSideInputTilesConstPtr tiles;
    std::string error;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
    EXPECT_EQ(1u, cache.conversionCount());

    SparseTileField resized(kVoxelSize, { 0., 0., 0. });
    resized.setActiveTiles({ SparseTileCoord { 0, 0, 0 } });
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), false, RenderContextPtr(), resized, &tiles, &error)) << error;
    EXPECT_EQ(2u, cache.conversionCount());
    EXPECT_EQ(1u, tiles->field().tileCount());

    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), true, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
    EXPECT_EQ(3u, cache.conversionCount()) << "bypassing the cache converts again";

    cache.trim();
    cache.trim();
    EXPECT_EQ(0u, cache.entryCount());
}

TEST_F(PyroSideInputCacheTest, AGrandInputUnderTheSolversContextIsTheDirectDetail)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestAnimatedVolumeID));
    ASSERT_TRUE(volume != nullptr);
    NodePtr microsolver = createMicrosolverReading(volume);
    NodePtr solver = createNode(QString::fromUtf8(kPyroSideTestSolverID));
    ASSERT_TRUE(microsolver && solver);
    ASSERT_TRUE(solver->connectInput(microsolver, 0));

    const RenderContextName unread = RenderContextName::plain("unread");
    const RenderContextPtr context = RenderContext::Builder().set(sideTestVariable(), RenderContextValue(2.)).set(unread, RenderContextValue(7.)).build();
    // The solver renders under the context restricted to what it reads, which must take in what
    // its microsolvers' side inputs read although the solver never pulls them as inputs.
    RenderContextPtr restricted;
    ASSERT_NE(0u, restrictContextToNode(context, solver, &restricted));
    ASSERT_TRUE(restricted != nullptr);
    EXPECT_TRUE(restricted->find(sideTestVariable()) != nullptr);
    EXPECT_TRUE(restricted->find(unread) == nullptr);

    const double frame = 3.;
    GeoDetailConstPtr viaSolver;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, solver->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0), true, restricted), &viaSolver, &error)) << error;
    GeoDetailConstPtr direct;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, volume->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0), true, context), &direct, &error)) << error;
    ASSERT_TRUE(viaSolver && direct);
    EXPECT_EQ(direct->contentHash(), viaSolver->contentHash());

    PyroSideInputTilesConstPtr tiles;
    ASSERT_EQ(PyroSideInputStatus::eOk, solverCache().get(sideInputOf(microsolver), frame, ViewIdx(0), false, restricted, simulationField(), &tiles, &error)) << error;
    ASSERT_TRUE(tiles != nullptr);
    const int density = tiles->field().scalarFieldIndex("density");
    ASSERT_GE(density, 0);
    EXPECT_FLOAT_EQ((float)(frame + 2.), tiles->field().scalarValue(density, 1, 1, 1));

    GeoDetailConstPtr withoutContext;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, volume->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0), true), &withoutContext, &error)) << error;
    ASSERT_TRUE(withoutContext != nullptr);
    EXPECT_NE(withoutContext->contentHash(), viaSolver->contentHash()) << "the side input did not read the solver's context";
}

TEST_F(PyroSideInputCacheTest, AStaticSideInputUploadsOnce)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);
    {
        PyroSideInputCache cache;
        std::vector<PyroSideInputTilesConstPtr> perFrame;
        solveTenFrames(cache, volume->getEffectInstance(), &perFrame);
        ASSERT_EQ(10u, perFrame.size());

        const SparseTileFieldGpu* first = nullptr;
        for (const PyroSideInputTilesConstPtr& tiles : perFrame) {
            const SparseTileFieldGpu* device = nullptr;
            const gpu::GpuStatus status = tiles->device(rt->runtime(), &device);
            ASSERT_TRUE(bool(status)) << status.message;
            ASSERT_TRUE(device != nullptr);
            if (!first) {
                first = device;
            }
            EXPECT_TRUE(device == first);
        }
        EXPECT_EQ(1, perFrame.front()->uploadCount());

        SparseTileField downloaded = perFrame.front()->field();
        const gpu::GpuStatus read = first->download(rt->runtime(), downloaded);
        ASSERT_TRUE(bool(read)) << read.message;
        const int density = downloaded.scalarFieldIndex("density");
        ASSERT_GE(density, 0);
        EXPECT_FLOAT_EQ(1.f, downloaded.scalarValue(density, 2, 2, 2));
    }
#endif
}

TEST_F(PyroSideInputCacheTest, PastTheHostBudgetTheOldestEntryGoesButNeverTheNewest)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);
    const EffectInstancePtr input = volume->getEffectInstance();
    SparseTileField other(kVoxelSize, { 0., 0., 0. });
    other.setActiveTiles({ SparseTileCoord { 0, 0, 0 }, SparseTileCoord { 0, 1, 0 } });

    std::uint64_t entryBytes = 0;
    {
        PyroSideInputCache unbounded;
        PyroSideInputTilesConstPtr tiles;
        std::string error;
        ASSERT_EQ(PyroSideInputStatus::eOk, unbounded.get(input, 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
        ASSERT_TRUE(tiles != nullptr);
        entryBytes = tiles->hostBytes();
        ASSERT_TRUE(tiles->detail() != nullptr);
        EXPECT_GE(entryBytes, (std::uint64_t)tiles->detail()->getSizeInBytes()) << "the detail counts toward the entry";
        EXPECT_EQ(entryBytes, unbounded.hostBytes());
    }

    PyroSideInputCacheLimits limits;
    limits.maxHostBytes = entryBytes + entryBytes / 2;
    PyroSideInputCache cache(limits);
    PyroSideInputTilesConstPtr first;
    PyroSideInputTilesConstPtr second;
    std::string error;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &first, &error)) << error;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), false, RenderContextPtr(), other, &second, &error)) << error;
    EXPECT_EQ(2u, cache.conversionCount());
    EXPECT_EQ(1u, cache.entryCount());
    EXPECT_LE(cache.hostBytes(), limits.maxHostBytes);
    // A holder keeps an evicted entry alive.
    ASSERT_TRUE(first != nullptr);
    EXPECT_GE(first->field().scalarFieldIndex("density"), 0);

    PyroSideInputTilesConstPtr again;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, 1., ViewIdx(0), false, RenderContextPtr(), other, &again, &error)) << error;
    EXPECT_TRUE(again == second);
    EXPECT_EQ(2u, cache.conversionCount());

    // An input larger than the whole budget still converts and stays for the steps that read it.
    PyroSideInputCacheLimits tiny;
    tiny.maxHostBytes = 1;
    PyroSideInputCache small(tiny);
    PyroSideInputTilesConstPtr big;
    ASSERT_EQ(PyroSideInputStatus::eOk, small.get(input, 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &big, &error)) << error;
    ASSERT_TRUE(big != nullptr);
    EXPECT_GE(big->field().scalarFieldIndex("density"), 0);
    EXPECT_EQ(1u, small.entryCount());
    PyroSideInputTilesConstPtr bigAgain;
    ASSERT_EQ(PyroSideInputStatus::eOk, small.get(input, 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &bigAgain, &error)) << error;
    EXPECT_TRUE(bigAgain == big);
    EXPECT_EQ(1u, small.conversionCount());
}

TEST_F(PyroSideInputCacheTest, CallersAskingWhileAnotherConvertsShareItsConversion)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestAnimatedVolumeID));
    ASSERT_TRUE(volume != nullptr);
    const EffectInstancePtr input = volume->getEffectInstance();
    // A frame no other test renders, so the volume's render is not already cached.
    const double frame = 901.;

    PyroSideInputCache cache;
    gSlowRenderMs = 300;
    PyroSideInputTilesConstPtr a;
    PyroSideInputTilesConstPtr b;
    PyroSideInputStatus statusA = PyroSideInputStatus::eFailed;
    PyroSideInputStatus statusB = PyroSideInputStatus::eFailed;
    std::string errorA;
    std::string errorB;
    std::thread first([&]() {
        statusA = cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &a, &errorA);
    });
    const bool started = waitForARender();
    std::thread second([&]() {
        statusB = cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &b, &errorB);
    });
    first.join();
    second.join();
    ASSERT_TRUE(started);
    ASSERT_EQ(PyroSideInputStatus::eOk, statusA) << errorA;
    ASSERT_EQ(PyroSideInputStatus::eOk, statusB) << errorB;
    EXPECT_EQ(1u, cache.conversionCount());
    EXPECT_EQ(1, gRendersEntered.load());
    ASSERT_TRUE(a != nullptr);
    EXPECT_TRUE(a == b);
}

TEST_F(PyroSideInputCacheTest, AnAbortedCallerStopsWaitingForAnothersConversion)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestAnimatedVolumeID));
    ASSERT_TRUE(volume != nullptr);
    const EffectInstancePtr input = volume->getEffectInstance();
    const double frame = 902.;

    PyroSideInputCache cache;
    gSlowRenderMs = 2000;
    std::atomic<bool> firstDone(false);
    PyroSideInputTilesConstPtr a;
    PyroSideInputStatus statusA = PyroSideInputStatus::eFailed;
    std::string errorA;
    std::thread first([&]() {
        statusA = cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &a, &errorA);
        firstDone = true;
    });
    const bool started = waitForARender();

    PyroSideInputTilesConstPtr b;
    std::string errorB;
    const PyroSideInputStatus statusB = cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &b, &errorB, []() { return true; });
    const bool returnedFirst = !firstDone.load();
    first.join();
    ASSERT_TRUE(started);
    EXPECT_EQ(PyroSideInputStatus::eAborted, statusB);
    EXPECT_TRUE(b == nullptr);
    EXPECT_TRUE(returnedFirst) << "the aborted caller waited for the conversion";
    EXPECT_EQ(PyroSideInputStatus::eOk, statusA) << errorA;
    EXPECT_EQ(1u, cache.conversionCount());
}

TEST_F(PyroSideInputCacheTest, AnAbortDuringItsOwnConversionStopsItAndKeepsNothing)
{
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestAnimatedVolumeID));
    ASSERT_TRUE(volume != nullptr);
    const EffectInstancePtr input = volume->getEffectInstance();
    const double frame = 903.;

    PyroSideInputCache cache;
    gSlowRenderMs = 1;
    int polls = 0;
    PyroSideInputTilesConstPtr stopped;
    std::string error;
    const PyroSideInputStatus status = cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &stopped, &error, [&polls]() {
        ++polls;

        return gRendersEntered.load() > 0;
    });
    EXPECT_EQ(PyroSideInputStatus::eAborted, status);
    EXPECT_EQ(1, gRendersEntered.load());
    EXPECT_EQ(2, polls) << "polled once before the evaluation and once before the first grid";
    EXPECT_TRUE(stopped == nullptr);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_EQ(0u, cache.conversionCount());
    EXPECT_EQ(0u, cache.entryCount());

    PyroSideInputTilesConstPtr tiles;
    ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(input, frame, ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
    ASSERT_TRUE(tiles != nullptr);
    EXPECT_EQ(1u, cache.conversionCount());
    EXPECT_EQ(1u, cache.entryCount());
}

TEST_F(PyroSideInputCacheTest, ConvertingPollsTheAbortBeforeEachGrid)
{
    GeoDetailBuilder builder;
    ASSERT_EQ(eStatusOK, buildVolumes(builder, 1.f));
    const GeoDetail detail = builder.finish();

    SparseTileField all(kVoxelSize, { 0., 0., 0. });
    std::string error;
    ASSERT_EQ(PyroSideInputStatus::eOk, pyroSideInputToTiles(detail, simulationField(), &all, &error)) << error;
    EXPECT_EQ(1, all.scalarFieldCount());
    EXPECT_EQ(1, all.vectorFieldCount());

    int polls = 0;
    SparseTileField stopped(kVoxelSize, { 0., 0., 0. });
    const auto abortAfterOne = [&polls]() {
        return ++polls > 1;
    };
    EXPECT_EQ(PyroSideInputStatus::eAborted, pyroSideInputToTiles(detail, simulationField(), &stopped, &error, abortAfterOne));
    EXPECT_EQ(2, polls);
    EXPECT_EQ(0, stopped.scalarFieldCount());
    EXPECT_EQ(0, stopped.vectorFieldCount());
}

TEST_F(PyroSideInputCacheTest, EachRuntimeGetsItsOwnUpload)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> one;
    std::unique_ptr<GpuParityRuntime> two;
    if (!createRuntime(one) || !createRuntime(two)) {
        return;
    }
    NodePtr volume = createNode(QString::fromUtf8(kPyroSideTestStaticVolumeID));
    ASSERT_TRUE(volume != nullptr);
    {
        PyroSideInputCache cache;
        PyroSideInputTilesConstPtr tiles;
        std::string error;
        ASSERT_EQ(PyroSideInputStatus::eOk, cache.get(volume->getEffectInstance(), 1., ViewIdx(0), false, RenderContextPtr(), simulationField(), &tiles, &error)) << error;
        ASSERT_TRUE(tiles != nullptr);
        EXPECT_EQ(0u, tiles->deviceBytes());

        const SparseTileFieldGpu* onOne = nullptr;
        const SparseTileFieldGpu* onTwo = nullptr;
        const SparseTileFieldGpu* onOneAgain = nullptr;
        gpu::GpuStatus status = tiles->device(one->runtime(), &onOne);
        ASSERT_TRUE(bool(status)) << status.message;
        status = tiles->device(two->runtime(), &onTwo);
        ASSERT_TRUE(bool(status)) << status.message;
        status = tiles->device(one->runtime(), &onOneAgain);
        ASSERT_TRUE(bool(status)) << status.message;
        ASSERT_TRUE(onOne != nullptr);
        ASSERT_TRUE(onTwo != nullptr);
        EXPECT_TRUE(onOne != onTwo);
        EXPECT_TRUE(onOne == onOneAgain);
        EXPECT_EQ(2, tiles->uploadCount());
        EXPECT_EQ(2 * SparseTileFieldGpu::deviceBytes(tiles->field()), tiles->deviceBytes());
        EXPECT_EQ(tiles->deviceBytes(), cache.deviceBytes());

        SparseTileField downloaded = tiles->field();
        const gpu::GpuStatus read = onTwo->download(two->runtime(), downloaded);
        ASSERT_TRUE(bool(read)) << read.message;
        const int density = downloaded.scalarFieldIndex("density");
        ASSERT_GE(density, 0);
        EXPECT_FLOAT_EQ(1.f, downloaded.scalarValue(density, 2, 2, 2));
    }
#endif
}
