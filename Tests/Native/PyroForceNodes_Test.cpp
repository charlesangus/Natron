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

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <openvdb/openvdb.h>

#include <QCoreApplication>
#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"
#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroBuoyancy.h"
#include "Engine/Nodes/Pyro/PyroFieldForce.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroWind.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"

#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

#define kForceTestStaticVolumeID "test.natron.built-in.PyroForceStaticVolume"
#define kForceTestAnimatedVolumeID "test.natron.built-in.PyroForceAnimatedVolume"
#define kForceTestParamAcceleration "acceleration"

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kVoxel = 0.2;
// The force volumes reach this many voxels from the origin, past the 2.4 wide simulation box.
constexpr int kForceReach = 10;
constexpr int kForcesInput = 2;

/**
 * @brief A Vec3f volume named force, holding (0, Acceleration, 0) over a cube around the origin;
 * the animated one scales it by 1 + frame / 100.
 **/
template <bool ANIMATED>
class ForceTestVolume
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new ForceTestVolume(n);
    }

    explicit ForceTestVolume(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = ANIMATED ? kForceTestAnimatedVolumeID : kForceTestStaticVolumeID,
        .label = ANIMATED ? "Test Pyro Force Animated Volume" : "Test Pyro Force Static Volume",
        .outputKind = eDataKindGeometry,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        const KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));

        _acceleration = geoAddDoubleKnob(this, page, "Acceleration", kForceTestParamAcceleration, "", 2., -100., 100.);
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
        double acceleration = geoKnobValueAt<double>(_acceleration, 2., args.time, args.view);
        if (ANIMATED) {
            acceleration *= 1. + args.time / 100.;
        }
        const float value = (float)acceleration;

        return renderGeometryGenerator([value](GeoDetailBuilder& detail, std::string* /*error*/) {
            geoInitializeOpenVDB();
            openvdb::Vec3fGrid::Ptr force = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f));
            force->setTransform(sparseTileFieldTransform(pyroMakeField(kVoxel, 1.)));
            for (int i = -kForceReach; i <= kForceReach; ++i) {
                for (int j = -kForceReach; j <= kForceReach; ++j) {
                    for (int k = -kForceReach; k <= kForceReach; ++k) {
                        force->tree().setValue(openvdb::Coord(i, j, k), openvdb::Vec3f(0.f, value, 0.f));
                    }
                }
            }
            geoAppendVDB(detail, GeoVDBGridBaseConstPtr(force), "force");

            return eStatusOK; }, outputDetail, errorMessage);
    }

    KnobDoubleWPtr _acceleration;
};

struct Moments {
    double mass = 0.;
    double meanX = 0.;
    double meanY = 0.;
};

Moments
momentsOf(const SparseTileField& field)
{
    Moments m;
    const int density = field.scalarFieldIndex(kPyroDensityField);
    if (density < 0) {
        return m;
    }
    const float* data = field.scalarData(density);
    double weightedX = 0.;
    double weightedY = 0.;
    for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
        const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
        for (int z = 0; z < kSparseTileDim; ++z) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int x = 0; x < kSparseTileDim; ++x) {
                    const float d = data[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)];
                    if (d <= 0.f) {
                        continue;
                    }
                    const SparseTileVec3d world = field.indexToWorld({ (double)(c.x * kSparseTileDim + x), (double)(c.y * kSparseTileDim + y),
                                                                       (double)(c.z * kSparseTileDim + z) });
                    m.mass += d;
                    weightedX += d * world[0];
                    weightedY += d * world[1];
                }
            }
        }
    }
    if (m.mass > 0.) {
        m.meanX = weightedX / m.mass;
        m.meanY = weightedY / m.mass;
    }

    return m;
}

} // namespace

#ifdef NATRON_HAVE_GPU
namespace {

// Installs a forced GPU context for its lifetime: the application's own may refuse the device, as
// Auto ignores CPU-type ones.
class ForcedGpuContext {
public:
    ForcedGpuContext()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _reason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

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
    const std::string& reason() const { return _reason; }

private:
    std::unique_ptr<GpuContext> _previous;
    bool _installed = false;
    std::string _reason;
};

} // namespace
#endif

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class PyroForceNodesTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        pyrotest::registerMicrosolverOnce<ForceTestVolume<false>>();
        pyrotest::registerMicrosolverOnce<ForceTestVolume<true>>();
        BaseTest::SetUp();
    }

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

    // A sphere of `radius` around the origin, as a fog volume named density.
    NodePtr sphereVolume(double radius)
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        if (!sphere || !volume) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, radius);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, kVoxel);

        return volume;
    }

    // A PyroSolver sourcing `source`, its box 2.4 wide around the origin, solving on the CPU.
    NodePtr solverOn(const NodePtr& source,
                     PyroSimulationTypeEnum type = ePyroSimulationSparse)
    {
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!node) {
            return node;
        }
        connectNodes(source, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, kVoxel);
        setChoice(node, kPyroSolverParamSimulationType, (int)type);
        setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }

        return node;
    }

    // solverOn() also sourcing temperature from the density volume, so the smoke is hot.
    NodePtr hotSolverOn(const NodePtr& source,
                        PyroSimulationTypeEnum type = ePyroSimulationSparse)
    {
        NodePtr node = solverOn(source, type);
        if (node) {
            setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverSourceGroup, 2, kPyroSolverSourceVolume), kPyroDensityField);
        }

        return node;
    }

    // `micro` and then `rest`, in that order, on the Forces input of `solver`.
    static void chain(const NodePtr& solver,
                      const std::vector<NodePtr>& microsolvers)
    {
        for (std::size_t i = 1; i < microsolvers.size(); ++i) {
            connectNodes(microsolvers[i - 1], microsolvers[i], 0, true);
        }
        if (!microsolvers.empty()) {
            connectNodes(microsolvers.back(), solver, kForcesInput, true);
        }
    }

    static std::shared_ptr<PyroSolver> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setString(const NodePtr& node,
                          const std::string& name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static double doubleOf(const NodePtr& node,
                           const char* name,
                           int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue(dimension) : 0.;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    // Not bypassing the caches: a bypass converts the side inputs again each frame.
    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false), detail, error);
    }

    Moments solvedAt(const NodePtr& node,
                     double time)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error)) << error;
        EXPECT_TRUE(detail != NULL);
        if (!detail) {
            return Moments();
        }
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;

        return momentsOf(field);
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroForceNodesTest, KnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
    NodePtr field = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(buoyancy && wind && field);

    const struct {
        NodePtr node;
        const char* name;
        const char* label;
    } knobs[] = {
        { buoyancy, kPyroBuoyancyParamBuoyancyScale, "Buoyancy Scale" },
        { buoyancy, kPyroBuoyancyParamAmbientTemp, "Ambient Temp" },
        { buoyancy, kPyroBuoyancyParamReferenceTemp, "Reference Temp" },
        { buoyancy, kPyroBuoyancyParamGravityAcceleration, "Gravity Acceleration" },
        { buoyancy, kPyroBuoyancyParamGravityDirection, "Gravity Direction" },
        { buoyancy, kPyroBuoyancyParamEnableDensityInfluencesGravity, "Enable Density Influences Gravity" },
        { buoyancy, kPyroBuoyancyParamGravityScale, "Gravity Scale" },
        { buoyancy, kPyroBuoyancyParamDensityField, "Density Field" },
        { buoyancy, kPyroBuoyancyParamDensityRange, "Density Range" },
        { buoyancy, kPyroBuoyancyParamComputeRange, "Compute Range" },
        { buoyancy, kPyroBuoyancyParamDensityRamp, "Density Ramp" },
        { buoyancy, kPyroBuoyancyParamTerminalVelocity, "Terminal Velocity" },
        { wind, kPyroWindParamWindSpeed, "Wind Speed" },
        { wind, kPyroWindParamWindDirection, "Wind Direction" },
        { field, kPyroFieldForceParamMode, "Mode" },
        { field, kPyroFieldForceParamScale, "Scale" },
        { field, kPyroFieldForceParamDensityField, "Density Field" },
        { field, kPyroFieldForceParamVolumes, "Volumes" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = k.node->getKnobByName(k.name);
        ASSERT_TRUE(knob != NULL) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }

    const PyroBuoyancySettings b;
    EXPECT_EQ(b.buoyancyScale, doubleOf(buoyancy, kPyroBuoyancyParamBuoyancyScale));
    EXPECT_EQ(295., doubleOf(buoyancy, kPyroBuoyancyParamAmbientTemp));
    EXPECT_EQ(590., doubleOf(buoyancy, kPyroBuoyancyParamReferenceTemp));
    EXPECT_EQ(9.81, doubleOf(buoyancy, kPyroBuoyancyParamGravityAcceleration));
    EXPECT_EQ(0., doubleOf(buoyancy, kPyroBuoyancyParamGravityDirection, 0));
    EXPECT_EQ(-1., doubleOf(buoyancy, kPyroBuoyancyParamGravityDirection, 1));
    EXPECT_EQ(0., doubleOf(buoyancy, kPyroBuoyancyParamGravityDirection, 2));
    EXPECT_EQ(1., doubleOf(buoyancy, kPyroBuoyancyParamGravityScale));
    EXPECT_EQ(0., doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 0));
    EXPECT_EQ(1., doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 1));
    EXPECT_EQ(0., doubleOf(buoyancy, kPyroBuoyancyParamTerminalVelocity));
    EXPECT_EQ(0., doubleOf(wind, kPyroWindParamWindSpeed));
    EXPECT_EQ(1., doubleOf(wind, kPyroWindParamWindDirection, 0));
    EXPECT_EQ(0., doubleOf(wind, kPyroWindParamWindDirection, 1));
    EXPECT_EQ(1., doubleOf(field, kPyroFieldForceParamScale));

    // The density controls follow the switch that makes them matter.
    EXPECT_FALSE(buoyancy->getKnobByName(kPyroBuoyancyParamDensityRange)->isEnabled(0));
    setBool(buoyancy, kPyroBuoyancyParamEnableDensityInfluencesGravity, true);
    EXPECT_TRUE(buoyancy->getKnobByName(kPyroBuoyancyParamDensityRange)->isEnabled(0));
    EXPECT_TRUE(buoyancy->getKnobByName(kPyroBuoyancyParamTerminalVelocity)->isEnabled(0));
    EXPECT_FALSE(field->getKnobByName(kPyroFieldForceParamDensityField)->isEnabled(0));
    setChoice(field, kPyroFieldForceParamMode, (int)PyroFieldForceMode::eScaled);
    EXPECT_TRUE(field->getKnobByName(kPyroFieldForceParamDensityField)->isEnabled(0));
}

TEST_F(PyroForceNodesTest, BuoyancyLiftsHotSmoke)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    ASSERT_TRUE(source && buoyancy);
    NodePtr still = hotSolverOn(source);
    NodePtr lifted = hotSolverOn(source);
    ASSERT_TRUE(still && lifted);
    chain(lifted, { buoyancy });

    const Moments a = solvedAt(still, 6.);
    const Moments b = solvedAt(lifted, 6.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_GT(b.meanY, a.meanY + 0.02);
}

TEST_F(PyroForceNodesTest, WindDriftsTheSmokeAlongItsDirection)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr calmBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr windyBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
    ASSERT_TRUE(source && calmBuoyancy && windyBuoyancy && wind);
    setDouble(wind, kPyroWindParamWindSpeed, 10.);
    NodePtr calm = hotSolverOn(source);
    NodePtr windy = hotSolverOn(source);
    ASSERT_TRUE(calm && windy);
    chain(calm, { calmBuoyancy });
    chain(windy, { windyBuoyancy, wind });

    const Moments a = solvedAt(calm, 6.);
    const Moments b = solvedAt(windy, 6.);
    EXPECT_GT(b.meanX, a.meanX + 0.02);
    EXPECT_GT(b.meanY, 0.);
}

// Frame 2 solves the times in (1, 2]. Keyed 0 at both ends of it, the scale reads 0 at every
// whole frame, so only the substeps reading it in between can tell it from a constant 0.
TEST_F(PyroForceNodesTest, ALiftKeyedWithinAFrameIsReadAtTheSubsteps)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr flatBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr keyedBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    ASSERT_TRUE(source && flatBuoyancy && keyedBuoyancy);
    setDouble(flatBuoyancy, kPyroBuoyancyParamBuoyancyScale, 0.);
    KnobDoublePtr lift = std::dynamic_pointer_cast<KnobDouble>(keyedBuoyancy->getKnobByName(kPyroBuoyancyParamBuoyancyScale));
    ASSERT_TRUE(lift != NULL);
    lift->setValueAtTime(1., 0., ViewSpec::all(), 0);
    lift->setValueAtTime(1.5, 2., ViewSpec::all(), 0);
    lift->setValueAtTime(2., 0., ViewSpec::all(), 0);

    NodePtr flat = hotSolverOn(source);
    NodePtr keyed = hotSolverOn(source);
    ASSERT_TRUE(flat && keyed);
    setInt(flat, kPyroSolverParamGlobalSubsteps, 2);
    setInt(keyed, kPyroSolverParamGlobalSubsteps, 2);
    chain(flat, { flatBuoyancy });
    chain(keyed, { keyedBuoyancy });

    const Moments a = solvedAt(flat, 4.);
    const Moments b = solvedAt(keyed, 4.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_GT(b.meanY, a.meanY + 1e-3);
}

TEST_F(PyroForceNodesTest, ComputeRangeReadsTheSolverTheChainFeeds)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    ASSERT_TRUE(source && buoyancy);
    setBool(buoyancy, kPyroBuoyancyParamEnableDensityInfluencesGravity, true);
    setDouble(buoyancy, kPyroBuoyancyParamDensityRange, 5., 0);
    setDouble(buoyancy, kPyroBuoyancyParamDensityRange, 6., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(buoyancy->getKnobByName(kPyroBuoyancyParamComputeRange));
    ASSERT_TRUE(compute != NULL);

    (void)compute->trigger();
    EXPECT_NE(std::string::npos, messageOf(buoyancy).find("needs a PyroSolver")) << messageOf(buoyancy);
    EXPECT_EQ(5., doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 0));

    NodePtr node = solverOn(source);
    ASSERT_TRUE(node != NULL);
    chain(node, { buoyancy });
    (void)solvedAt(node, 2.);
    (void)compute->trigger();
    EXPECT_EQ(std::string(), messageOf(buoyancy));
    // The range is computed on a worker and set from the event loop.
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    while ((doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 1) == 6.) && (std::chrono::steady_clock::now() - start < std::chrono::seconds(60))) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_NE(6., doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 1));
    EXPECT_GT(doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 1), doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 0));
    EXPECT_GE(doubleOf(buoyancy, kPyroBuoyancyParamDensityRange, 0), 0.);
}

TEST_F(PyroForceNodesTest, AStaticForceVolumeConvertsOncePerSeries)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr still = add(kForceTestStaticVolumeID);
    NodePtr animated = add(kForceTestAnimatedVolumeID);
    NodePtr stillForce = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr animatedForce = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && still && animated && stillForce && animatedForce);
    connectNodes(still, stillForce, kPyroFieldForceVolumesInput, true);
    connectNodes(animated, animatedForce, kPyroFieldForceVolumesInput, true);
    // A Dense box keeps the simulation's tiles, which the conversions are made onto, from frame to frame.
    NodePtr a = solverOn(source, ePyroSimulationDense);
    NodePtr b = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(a && b);
    chain(a, { stillForce });
    chain(b, { animatedForce });

    const Moments ma = solvedAt(a, 6.);
    const Moments mb = solvedAt(b, 6.);
    EXPECT_GT(ma.mass, 0.);
    EXPECT_GT(mb.mass, 0.);
    EXPECT_EQ(1u, solver(a)->getSideInputConversionCount());
    EXPECT_GE(solver(b)->getSideInputConversionCount(), 4u);
}

TEST_F(PyroForceNodesTest, AnAbsoluteForceMovesTheSmokeInProportion)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr weak = add(kForceTestStaticVolumeID);
    NodePtr strong = add(kForceTestStaticVolumeID);
    NodePtr weakForce = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr scaledUp = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr strongForce = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && weak && strong && weakForce && scaledUp && strongForce);
    setDouble(weak, kForceTestParamAcceleration, 2.);
    setDouble(strong, kForceTestParamAcceleration, 4.);
    connectNodes(weak, weakForce, kPyroFieldForceVolumesInput, true);
    connectNodes(weak, scaledUp, kPyroFieldForceVolumesInput, true);
    connectNodes(strong, strongForce, kPyroFieldForceVolumesInput, true);
    setDouble(scaledUp, kPyroFieldForceParamScale, 2.);
    NodePtr still = solverOn(source, ePyroSimulationDense);
    NodePtr a = solverOn(source, ePyroSimulationDense);
    NodePtr b = solverOn(source, ePyroSimulationDense);
    NodePtr c = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(still && a && b && c);
    chain(a, { weakForce });
    chain(b, { scaledUp });
    chain(c, { strongForce });

    const Moments m0 = solvedAt(still, 6.);
    const Moments ma = solvedAt(a, 6.);
    const Moments mb = solvedAt(b, 6.);
    const Moments mc = solvedAt(c, 6.);
    EXPECT_GT(ma.meanY, m0.meanY + 0.005);
    EXPECT_GT(mb.meanY, ma.meanY + 0.005);
    EXPECT_NEAR(mb.meanY, mc.meanY, 1e-5);
    EXPECT_NEAR(mb.mass, mc.mass, 1e-5 * mc.mass);
    // A uniform force translates the smoke without spreading it sideways.
    EXPECT_NEAR(ma.meanX, m0.meanX, 1e-3);
}

TEST_F(PyroForceNodesTest, ScaledForcesActThroughTheDensity)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr volume = add(kForceTestStaticVolumeID);
    NodePtr absolute = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr scaled = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr missing = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && volume && absolute && scaled && missing);
    for (const NodePtr& force : { absolute, scaled, missing }) {
        connectNodes(volume, force, kPyroFieldForceVolumesInput, true);
    }
    setChoice(scaled, kPyroFieldForceParamMode, (int)PyroFieldForceMode::eScaled);
    setChoice(missing, kPyroFieldForceParamMode, (int)PyroFieldForceMode::eScaled);
    setString(missing, kPyroFieldForceParamDensityField, "smoke");
    NodePtr still = solverOn(source, ePyroSimulationDense);
    NodePtr a = solverOn(source, ePyroSimulationDense);
    NodePtr b = solverOn(source, ePyroSimulationDense);
    NodePtr c = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(still && a && b && c);
    chain(a, { absolute });
    chain(b, { scaled });
    chain(c, { missing });

    const Moments m0 = solvedAt(still, 6.);
    const Moments ma = solvedAt(a, 6.);
    const Moments mb = solvedAt(b, 6.);
    const Moments mc = solvedAt(c, 6.);
    EXPECT_GT(mb.meanY, m0.meanY + 1e-3);
    EXPECT_LT(mb.meanY, ma.meanY);
    EXPECT_NEAR(mc.meanY, m0.meanY, 1e-6);
    EXPECT_NE(std::string::npos, messageOf(c).find(missing->getScriptName_mt_safe() + ": There is no smoke field")) << messageOf(c);
}

TEST_F(PyroForceNodesTest, AFieldForceWithoutVolumesDoesNothingAndSaysSo)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr force = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && force);
    NodePtr still = solverOn(source, ePyroSimulationDense);
    NodePtr unfed = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(still && unfed);
    chain(unfed, { force });

    const Moments a = solvedAt(still, 4.);
    const Moments b = solvedAt(unfed, 4.);
    EXPECT_NEAR(a.mass, b.mass, 1e-6 * a.mass);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-6);
    EXPECT_NE(std::string::npos, messageOf(unfed).find(force->getScriptName_mt_safe() + ": No force volumes are connected")) << messageOf(unfed);
    EXPECT_EQ(0u, solver(unfed)->getSideInputConversionCount());
}

TEST_F(PyroForceNodesTest, ForceNodesMatchOnTheGpuAndTheCpu)
{
#ifdef NATRON_HAVE_GPU
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    NodePtr source = sphereVolume(0.5);
    NodePtr volume = add(kForceTestStaticVolumeID);
    ASSERT_TRUE(source && volume);
    std::vector<NodePtr> solvers;
    for (int i = 0; i < 2; ++i) {
        NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
        NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
        NodePtr force = add(PLUGINID_NATRON_PYROFIELDFORCE);
        ASSERT_TRUE(buoyancy && wind && force);
        setDouble(wind, kPyroWindParamWindSpeed, 2.);
        setDouble(wind, kPyroWindParamWindDirection, 1., 2);
        setChoice(force, kPyroFieldForceParamMode, (int)PyroFieldForceMode::eScaled);
        connectNodes(volume, force, kPyroFieldForceVolumesInput, true);
        NodePtr node = hotSolverOn(source);
        ASSERT_TRUE(node != NULL);
        chain(node, { buoyancy, wind, force });
        solvers.push_back(node);
    }
    setChoice(solvers[1], kPyroSolverParamUseGpu, (int)ePyroUseGpuOn);

    const Moments cpu = solvedAt(solvers[0], 6.);
    const Moments onGpu = solvedAt(solvers[1], 6.);
    EXPECT_GT(solver(solvers[1])->getGpuSolvedFrameCount(), 0u) << messageOf(solvers[1]);
    EXPECT_EQ(0u, solver(solvers[0])->getGpuSolvedFrameCount());
    EXPECT_GT(cpu.mass, 0.);
    EXPECT_NEAR(cpu.mass, onGpu.mass, 1e-3 * cpu.mass);
    EXPECT_NEAR(cpu.meanX, onGpu.meanX, 1e-3);
    EXPECT_NEAR(cpu.meanY, onGpu.meanY, 1e-3);

    // The resident state may hold device buffers, which must not outlive the context.
    for (const NodePtr& node : solvers) {
        solver(node)->resetSimulation();
    }
#endif
}
