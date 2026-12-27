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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <openvdb/openvdb.h>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>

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
#include "Engine/Geo/Pyro/PyroVortex.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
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
#include "Engine/Nodes/Pyro/PyroVortexConfine.h"
#include "Engine/Nodes/Pyro/PyroWind.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

#define kForceTestStaticVolumeID "test.natron.built-in.PyroForceStaticVolume"
#define kForceTestAnimatedVolumeID "test.natron.built-in.PyroForceAnimatedVolume"
#define kForceTestParamAcceleration "acceleration"
#define kForceTestParamOffset "offset"

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kVoxel = 0.2;
// The force volumes reach this many voxels from the origin, past the 2.4 wide simulation box.
constexpr int kForceReach = 10;
constexpr int kForcesInput = 2;

/**
 * @brief A Vec3f volume named force, holding (0, Acceleration, 0) over a cube around the origin
 * moved Offset voxels along x; the animated one scales it by 1 + frame / 100.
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
        _offset = geoAddDoubleKnob(this, page, "Offset", kForceTestParamOffset, "", 0., -100., 100.);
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
        const int offset = (int)geoKnobValueAt<double>(_offset, 0., args.time, args.view);

        return renderGeometryGenerator([value, offset](GeoDetailBuilder& detail, std::string* /*error*/) {
            geoInitializeOpenVDB();
            openvdb::Vec3fGrid::Ptr force = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f));
            force->setTransform(sparseTileFieldTransform(pyroMakeField(kVoxel, 1.)));
            for (int i = -kForceReach; i <= kForceReach; ++i) {
                for (int j = -kForceReach; j <= kForceReach; ++j) {
                    for (int k = -kForceReach; k <= kForceReach; ++k) {
                        force->tree().setValue(openvdb::Coord(i + offset, j, k), openvdb::Vec3f(0.f, value, 0.f));
                    }
                }
            }
            geoAppendVDB(detail, GeoVDBGridBaseConstPtr(force), "force");

            return eStatusOK; }, outputDetail, errorMessage);
    }

    KnobDoubleWPtr _acceleration;
    KnobDoubleWPtr _offset;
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

// The background of the velocity grid of @p detail: the wind outside the active tiles.
SparseTileVec3f
velocityBackgroundOf(const GeoDetail& detail)
{
    SparseTileVec3f background = { -1.f, -1.f, -1.f };
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if ((detail.primitiveType(prim) != eGeoPrimitiveVDB) || (geoVDBName(detail, prim) != kSparseTileVelocityGridName)) {
            return;
        }
        if (const openvdb::Vec3fGrid::ConstPtr vel = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(geoVDBGrid(detail, prim))) {
            const openvdb::Vec3f b = vel->background();
            background = { b[0], b[1], b[2] };
        }
    });

    return background;
}

void
expectSameSolve(const SparseTileField& a,
                const SparseTileField& b)
{
    ASSERT_TRUE(a.topology().coords() == b.topology().coords());
    ASSERT_TRUE(a.velocityTopology().coords() == b.velocityTopology().coords());
    ASSERT_EQ(a.scalarFieldCount(), b.scalarFieldCount());
    const std::size_t voxels = a.tileCount() * (std::size_t)kSparseTileVoxels;
    for (int f = 0; f < a.scalarFieldCount(); ++f) {
        ASSERT_EQ(a.scalarFieldName(f), b.scalarFieldName(f));
        EXPECT_EQ(0, std::memcmp(a.scalarData(f), b.scalarData(f), voxels * sizeof(float))) << a.scalarFieldName(f);
    }
    const std::size_t faces = a.velocityTileCount() * (std::size_t)kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_EQ(0, std::memcmp(a.velocityData(axis), b.velocityData(axis), faces * sizeof(float))) << "velocity " << axis;
    }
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

    // Chains `microsolvers` in order onto the Forces input of `solver`.
    void chain(const NodePtr& solver,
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

    GeoDetailConstPtr detailAt(const NodePtr& node,
                               double time)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error)) << error;
        EXPECT_TRUE(detail != NULL);

        return detail;
    }

    SparseTileField fieldAt(const NodePtr& node,
                            double time)
    {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        const GeoDetailConstPtr detail = detailAt(node, time);
        std::string error;
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    Moments solvedAt(const NodePtr& node,
                     double time)
    {
        return momentsOf(fieldAt(node, time));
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
    EXPECT_NE(std::string::npos, messageOf(force).find("No force volumes are connected")) << messageOf(force);
    EXPECT_EQ(0u, solver(unfed)->getSideInputConversionCount());
}

TEST_F(PyroForceNodesTest, AFieldForceSaysOnItselfWhatItLacksAndPushesOnceFed)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr volume = add(kForceTestStaticVolumeID);
    NodePtr misnamed = add(PLUGINID_NATRON_PYROFIELDFORCE);
    NodePtr fed = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && volume && misnamed && fed);
    connectNodes(volume, misnamed, kPyroFieldForceVolumesInput, true);
    connectNodes(volume, fed, kPyroFieldForceVolumesInput, true);
    setString(misnamed, kPyroFieldForceParamVolumes, "vel");
    NodePtr still = solverOn(source, ePyroSimulationDense);
    NodePtr wrong = solverOn(source, ePyroSimulationDense);
    NodePtr pushed = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(still && wrong && pushed);
    chain(wrong, { misnamed });
    chain(pushed, { fed });

    const Moments m0 = solvedAt(still, 6.);
    const Moments mw = solvedAt(wrong, 6.);
    const Moments mp = solvedAt(pushed, 6.);
    EXPECT_NEAR(mw.meanY, m0.meanY, 1e-6);
    EXPECT_NE(std::string::npos, messageOf(misnamed).find("Not among the force volumes: vel. Force Volumes holds force.")) << messageOf(misnamed);
    // The default empty Volumes takes the vector volume whatever its name.
    EXPECT_EQ(std::string(), messageOf(fed));
    EXPECT_GT(mp.meanY, m0.meanY + 0.005);

    disconnectNodes(volume, fed, true);
    EXPECT_NE(std::string::npos, messageOf(fed).find("No force volumes are connected")) << messageOf(fed);
    connectNodes(volume, fed, kPyroFieldForceVolumesInput, true);
    EXPECT_EQ(std::string(), messageOf(fed));
}

TEST_F(PyroForceNodesTest, AForceVolumeOutsideTheBoxDoesNothing)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr outside = add(kForceTestStaticVolumeID);
    NodePtr force = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(source && outside && force);
    // The cube then spans x in [4, 8], clear of the box's [-1.2, 1.2].
    setDouble(outside, kForceTestParamOffset, 30.);
    connectNodes(outside, force, kPyroFieldForceVolumesInput, true);
    NodePtr still = solverOn(source, ePyroSimulationDense);
    NodePtr pushed = solverOn(source, ePyroSimulationDense);
    ASSERT_TRUE(still && pushed);
    chain(pushed, { force });

    const Moments a = solvedAt(still, 4.);
    const Moments b = solvedAt(pushed, 4.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_NEAR(a.mass, b.mass, 1e-6 * a.mass);
    EXPECT_NEAR(a.meanX, b.meanX, 1e-6);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-6);
}

// The solver always holds a temperature field, so unsourced smoke reads it as 0 everywhere; the
// note for a missing one is the step's, checked in PyroForces_Test.
TEST_F(PyroForceNodesTest, BuoyancyLiftsNothingWhereNoTemperatureIsSourced)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    ASSERT_TRUE(source && buoyancy);
    NodePtr still = solverOn(source);
    NodePtr cold = solverOn(source);
    ASSERT_TRUE(still && cold);
    chain(cold, { buoyancy });

    const Moments a = solvedAt(still, 4.);
    const Moments b = solvedAt(cold, 4.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_NEAR(a.mass, b.mass, 1e-6 * a.mass);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-6);
}

// As for the lift: frame 2 solves the times in (1, 2], so with two substeps the wind is read at
// 1.5 and 2, and the background a frame ends with is the wind at its last substep.
TEST_F(PyroForceNodesTest, AWindKeyedWithinAFrameIsReadAtTheSubsteps)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr flatWind = add(PLUGINID_NATRON_PYROWIND);
    NodePtr gustWind = add(PLUGINID_NATRON_PYROWIND);
    NodePtr risingWind = add(PLUGINID_NATRON_PYROWIND);
    ASSERT_TRUE(source && flatWind && gustWind && risingWind);
    KnobDoublePtr gust = std::dynamic_pointer_cast<KnobDouble>(gustWind->getKnobByName(kPyroWindParamWindSpeed));
    KnobDoublePtr rising = std::dynamic_pointer_cast<KnobDouble>(risingWind->getKnobByName(kPyroWindParamWindSpeed));
    ASSERT_TRUE(gust != NULL);
    ASSERT_TRUE(rising != NULL);
    gust->setValueAtTime(1., 0., ViewSpec::all(), 0);
    gust->setValueAtTime(1.5, 20., ViewSpec::all(), 0);
    gust->setValueAtTime(2., 0., ViewSpec::all(), 0);
    rising->setValueAtTime(1., 0., ViewSpec::all(), 0);
    rising->setValueAtTime(2., 4., ViewSpec::all(), 0);

    NodePtr flat = solverOn(source);
    NodePtr gusty = solverOn(source);
    NodePtr windy = solverOn(source);
    ASSERT_TRUE(flat && gusty && windy);
    for (const NodePtr& node : { flat, gusty, windy }) {
        setInt(node, kPyroSolverParamGlobalSubsteps, 2);
    }
    chain(flat, { flatWind });
    chain(gusty, { gustWind });
    chain(windy, { risingWind });

    const GeoDetailConstPtr gustFrame = detailAt(gusty, 2.);
    const GeoDetailConstPtr risingFrame = detailAt(windy, 2.);
    ASSERT_TRUE(gustFrame && risingFrame);
    const SparseTileVec3f afterGust = velocityBackgroundOf(*gustFrame);
    const SparseTileVec3f risen = velocityBackgroundOf(*risingFrame);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(0.f, afterGust[c]) << "component " << c;
        EXPECT_FLOAT_EQ((c == 0) ? 4.f : 0.f, risen[c]) << "component " << c;
    }

    const Moments a = solvedAt(flat, 4.);
    const Moments b = solvedAt(gusty, 4.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_GT(b.meanX, a.meanX + 1e-3);
}

// The wind lives in the velocity background, which a resumed solve must take back from the frame
// it goes on from: tiles the smoke enters on the first substep start at it.
TEST_F(PyroForceNodesTest, AWindySimulationResumedFromACheckpointMatchesOneSolvedThrough)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    std::vector<NodePtr> solvers;
    for (int i = 0; i < 2; ++i) {
        NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
        NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
        ASSERT_TRUE(buoyancy && wind);
        setDouble(wind, kPyroWindParamWindSpeed, 6.);
        NodePtr node = hotSolverOn(source);
        ASSERT_TRUE(node != NULL);
        chain(node, { buoyancy, wind });
        solvers.push_back(node);
    }
    const NodePtr resumed = solvers[0];
    setBool(resumed, kPyroSolverParamSaveCheckpoints, true);
    KnobPathPtr folder = std::dynamic_pointer_cast<KnobPath>(resumed->getKnobByName(kPyroSolverParamCheckpointFolder));
    ASSERT_TRUE(folder != NULL);
    folder->setValue(dir.path().toStdString());
    setInt(resumed, kPyroSolverParamCheckpointInterval, 3);
    setInt(resumed, kPyroSolverParamCheckpointTrailLength, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(resumed);
    ASSERT_TRUE(pyro != NULL);

    (void)fieldAt(resumed, 4.);
    ASSERT_EQ(4u, pyro->getSolvedFrameCount());
    pyro->forgetSolvedFrames();
    ASSERT_FALSE(pyro->getResidentFrame(nullptr));
    const SparseTileField fromCheckpoint = fieldAt(resumed, 8.);
    ASSERT_EQ(9u, pyro->getSolvedFrameCount()) << "frames 4 to 8 should be solved from the checkpoint at frame 3";

    // The checkpoint controls are not hashed, so the two solvers share geometry cache entries: left
    // in place, the resumed output would be handed back as the reference without a solve.
    appPTR->removeAllCacheEntriesForHolder(resumed.get(), true);
    const SparseTileField through = fieldAt(solvers[1], 8.);
    EXPECT_EQ(8u, solver(solvers[1])->getSolvedFrameCount());
    EXPECT_GT(momentsOf(through).mass, 0.);
    expectSameSolve(through, fromCheckpoint);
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

namespace {

constexpr double kRingVoxel = 0.05;
constexpr double kRingRadius = 0.4;
constexpr double kRingCore = 0.1;
// Peaks near 0.9 world units per second, under one voxel per frame.
constexpr double kRingSwirl = 20.;
constexpr const char* kVorticityField = "vorticity";

std::vector<SparseTileCoord>
vortexTileBox(int lo,
              int hi)
{
    std::vector<SparseTileCoord> coords;
    for (int x = lo; x < hi; ++x) {
        for (int y = lo; y < hi; ++y) {
            for (int z = lo; z < hi; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

// Sets every velocity face of @p field to @p velocity at the face's world position.
template <typename Velocity>
void
setVelocity(SparseTileField& field,
            const Velocity& velocity)
{
    const SparseTileTopology& topology = field.velocityTopology();
    const double h = field.velocityVoxelSize();
    const SparseTileVec3d corner = { field.origin()[0] - 0.5 * field.voxelSize(), field.origin()[1] - 0.5 * field.voxelSize(),
                                     field.origin()[2] - 0.5 * field.voxelSize() };
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        field.forEachVelocityTile([&](std::int32_t slot) {
            const SparseTileCoord c = topology.coordOf(slot);
            for (int off = 0; off < kSparseTileVoxels; ++off) {
                const int v[3] = { c.x * kSparseTileDim + (off >> 6), c.y * kSparseTileDim + ((off >> 3) & 7), c.z * kSparseTileDim + (off & 7) };
                double p[3];
                for (int d = 0; d < 3; ++d) {
                    p[d] = corner[static_cast<std::size_t>(d)] + (v[d] + ((d == a) ? 0. : 0.5)) * h;
                }
                const SparseTileVec3d u = velocity(p[0], p[1], p[2]);
                data[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = static_cast<float>(u[static_cast<std::size_t>(a)]);
            }
        });
    }
}

// A smoke ring of radius kRingRadius in the xz plane around the y axis: a Gaussian swirl around its
// core, which the solve's advection smooths away frame by frame.
SparseTileVec3d
ringVelocity(double x,
             double y,
             double z)
{
    const double rho = std::sqrt(x * x + z * z);
    if (rho < 1e-9) {
        return { 0., 0., 0. };
    }
    const double dr = rho - kRingRadius;
    const double g = kRingSwirl * std::exp(-(dr * dr + y * y) / (kRingCore * kRingCore));
    const double radial = -y * g;

    return { radial * x / rho, dr * g, radial * z / rho };
}

SparseTileField
ringField(double velocityScale = 1.)
{
    SparseTileField field = pyroMakeField(kRingVoxel, velocityScale);
    field.setActiveTiles(vortexTileBox(-2, 2));
    setVelocity(field, ringVelocity);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const SparseTileTopology& topology = field.topology();
    float* d = field.scalarData(density);
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const double x = (c.x * kSparseTileDim + (off >> 6)) * kRingVoxel;
            const double y = (c.y * kSparseTileDim + ((off >> 3) & 7)) * kRingVoxel;
            const double z = (c.z * kSparseTileDim + (off & 7)) * kRingVoxel;
            d[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = static_cast<float>(0.5 + 0.5 * std::sin(3. * x + 2. * y - z));
        }
    });

    return field;
}

PyroStepSettings
ringSettings()
{
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { 1.6, 1.6, 1.6 };
    s.bounds.center = { 0., 0., 0. };
    s.maxSubsteps = 1;

    return s;
}

// The sum of |w|^2 over the velocity voxels.
double
enstrophyOf(const SparseTileField& field)
{
    SparseTileField measured = field;
    pyroApplyVortexConfinement(measured, 0., PyroVortexSettings(), kVorticityField);
    const int w = measured.scalarFieldIndex(kVorticityField);
    EXPECT_GE(w, 0);
    if (w < 0) {
        return 0.;
    }
    const float* data = measured.scalarData(w);
    double sum = 0.;
    for (std::size_t i = 0; i < measured.tileCount() * kSparseTileVoxels; ++i) {
        sum += (double)data[i] * (double)data[i];
    }

    return sum;
}

SparseTileField
solveRing(int frames,
          const std::vector<PyroMicrosolverStepConstPtr>& steps)
{
    PyroStepHooks hooks;
    if (!steps.empty()) {
        hooks.makeMicrosolvers = [steps](const SparseTileField&, const PyroSubstep&) {
            return steps;
        };
    }
    const PyroStepSettings settings = ringSettings();
    PyroStepper stepper(ringField());
    std::string error;
    for (int frame = 1; frame <= frames; ++frame) {
        EXPECT_EQ(PyroStepResult::eOk, stepper.step(frame, settings, hooks, NULL, &error)) << error;
    }
    EXPECT_TRUE(stepper.syncHost(&error)) << error;

    return stepper.field();
}

PyroMicrosolverStepConstPtr
confinement(double amount)
{
    PyroVortexSettings s;
    s.amount = amount;

    return std::make_shared<PyroVortexConfineStep>(s);
}

bool
sameVelocity(const SparseTileField& a,
             const SparseTileField& b)
{
    if (a.velocityTileCount() != b.velocityTileCount()) {
        return false;
    }
    const std::size_t bytes = a.velocityTileCount() * kSparseTileVoxels * sizeof(float);
    for (int axis = 0; axis < 3; ++axis) {
        if (std::memcmp(a.velocityData(axis), b.velocityData(axis), bytes) != 0) {
            return false;
        }
    }

    return true;
}

// Compares by value, so a face whose -0 a zero force turns into +0 still matches.
bool
equalVelocity(const SparseTileField& a,
              const SparseTileField& b)
{
    if (a.velocityTileCount() != b.velocityTileCount()) {
        return false;
    }
    const std::size_t faces = a.velocityTileCount() * kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        for (std::size_t at = 0; at < faces; ++at) {
            if (a.velocityData(axis)[at] != b.velocityData(axis)[at]) {
                return false;
            }
        }
    }

    return true;
}

PyroSubstep
vortexSubstep()
{
    PyroSubstep sub;
    sub.frame = 3;
    sub.fraction = 1.;
    sub.index = 0;
    sub.dt = 1. / 24.;

    return sub;
}

} // namespace

TEST(PyroVortexConfine, ConfinementKeepsMoreOfADecayingRingsEnstrophy)
{
    const double start = enstrophyOf(ringField());
    const SparseTileField plain = solveRing(24, {});
    const SparseTileField confined = solveRing(24, { confinement(0.5) });
    const double without = enstrophyOf(plain);
    const double with = enstrophyOf(confined);
    EXPECT_GT(start, 0.);
    EXPECT_LT(without, start);
    EXPECT_GT(with, without);
}

TEST(PyroVortexConfine, AZeroAmountIsBitIdenticalToNoStep)
{
    const SparseTileField plain = solveRing(3, {});
    const SparseTileField zero = solveRing(3, { confinement(0.) });
    EXPECT_TRUE(sameVelocity(plain, zero));
    ASSERT_EQ(plain.tileCount(), zero.tileCount());
    const int a = plain.scalarFieldIndex(kPyroDensityField);
    const int b = zero.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(a, 0);
    ASSERT_GE(b, 0);
    EXPECT_EQ(0, std::memcmp(plain.scalarData(a), zero.scalarData(b), plain.tileCount() * kSparseTileVoxels * sizeof(float)));
}

TEST(PyroVortexConfine, ASolidRotationExportsAFlatVorticity)
{
    const double omega = 1.5;
    SparseTileField field = pyroMakeField(kRingVoxel, 1.);
    field.setActiveTiles(vortexTileBox(-2, 2));
    setVelocity(field, [omega](double x, double /*y*/, double z) {
        return SparseTileVec3d { omega * z, 0., -omega * x };
    });
    pyroApplyVortexConfinement(field, 1. / 24., PyroVortexSettings(), kVorticityField);

    const int guide = field.scalarFieldIndex(kVorticityField);
    ASSERT_GE(guide, 0);
    for (int i = -12; i < 12; ++i) {
        for (int j = -12; j < 12; ++j) {
            for (int k = -12; k < 12; ++k) {
                ASSERT_NEAR(2. * omega, field.scalarValue(guide, i, j, k), 1e-4) << i << " " << j << " " << k;
            }
        }
    }
}

TEST(PyroVortexConfine, AGuideNamingTheControlFieldIsRefused)
{
    PyroVortexSettings s;
    s.amount = 1.;
    s.control.use = true;
    s.control.field = kPyroDensityField;
    EXPECT_THROW(PyroVortexConfineStep(s, kPyroDensityField), std::invalid_argument);
    s.control.use = false;
    EXPECT_NO_THROW(PyroVortexConfineStep(s, kPyroDensityField));
}

TEST(PyroVortexConfine, AMissingControlFieldIsNotedAndLeavesTheForceUnmasked)
{
    PyroVortexSettings masked;
    masked.amount = 0.5;
    masked.control.use = true;
    masked.control.field = "nothing";
    PyroVortexSettings unmasked;
    unmasked.amount = 0.5;
    const PyroVortexConfineStep step(masked);
    SparseTileField a = ringField();
    SparseTileField b = ringField();
    EXPECT_NE(std::string::npos, step.note(a).find("nothing")) << step.note(a);
    step.applyCpu(a, vortexSubstep());
    PyroVortexConfineStep(unmasked).applyCpu(b, vortexSubstep());
    EXPECT_TRUE(sameVelocity(a, b));
    EXPECT_TRUE(PyroVortexConfineStep(unmasked).note(a).empty());
}

TEST(PyroVortexConfine, AControlFieldAtZeroLeavesTheVelocityAlone)
{
    PyroVortexSettings s;
    s.amount = 0.5;
    s.control.use = true;
    s.control.field = "mask";
    SparseTileField field = ringField();
    const int mask = field.addScalarField("mask", 0.f);
    ASSERT_GE(mask, 0);
    const SparseTileField before = field;
    PyroVortexConfineStep(s).applyCpu(field, vortexSubstep());
    EXPECT_TRUE(equalVelocity(before, field));
}

class PyroVortexGpuTest
    : public ::testing::TestWithParam<int> {
};

TEST_P(PyroVortexGpuTest, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const int c = GetParam();
    const double scale = (c == 2) ? 2. : 1.;
    PyroVortexSettings s;
    s.amount = 0.75;
    if (c >= 1) {
        s.control.use = true;
        s.control.field = kPyroDensityField;
        s.control.remap.range = { 0.2, 0.9 };
        s.control.remap.remap = true;
        s.control.remap.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            const float t = (float)i / (float)(kPyroControlRampSamples - 1);
            s.control.remap.ramp[static_cast<std::size_t>(i)] = t * t;
        }
    }
    const std::shared_ptr<const PyroVortexConfineStep> step = std::make_shared<PyroVortexConfineStep>(s, kVorticityField);
    std::vector<PyroMicrosolverStepConstPtr> steps;
    steps.push_back(step);
    const PyroSubstep sub = vortexSubstep();

    SparseTileField cpu = ringField(scale);
    SparseTileField gpu = ringField(scale);
    pyroAddMicrosolverFields(cpu, steps);
    pyroAddMicrosolverFields(gpu, steps);
    const SparseTileField before = cpu;
    step->applyCpu(cpu, sub);

    std::string why;
    EXPECT_TRUE(step->gpuRuns(&why)) << why;
    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    {
        PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
        const gpu::GpuStatus recorded = step->recordGpu(recorder, gpu, device, sub);
        ASSERT_TRUE(bool(recorded)) << recorded.message;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;
    device.release();

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double ref = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / ref);
        }
        EXPECT_LT(worst, 1e-5) << "axis " << a;
        changed += std::memcmp(before.velocityData(a), x, faces * sizeof(float)) != 0 ? 1 : 0;
    }
    EXPECT_GT(changed, 0);

    const int cpuGuide = cpu.scalarFieldIndex(kVorticityField);
    const int gpuGuide = gpu.scalarFieldIndex(kVorticityField);
    ASSERT_GE(cpuGuide, 0);
    ASSERT_GE(gpuGuide, 0);
    ASSERT_EQ(cpu.tileCount(), gpu.tileCount());
    double worstGuide = 0.;
    int swirling = 0;
    for (std::size_t at = 0; at < cpu.tileCount() * kSparseTileVoxels; ++at) {
        const float x = cpu.scalarData(cpuGuide)[at];
        const double ref = std::max({ std::abs((double)x), 1e-3 });
        worstGuide = std::max(worstGuide, std::abs((double)x - (double)gpu.scalarData(gpuGuide)[at]) / ref);
        swirling += (x > 0.f) ? 1 : 0;
    }
    EXPECT_LT(worstGuide, 1e-5);
    EXPECT_GT(swirling, 0);
#endif
}

// Case 0 has no control field, case 1 a remapped one, case 2 the same on a velocity lattice twice as coarse.
INSTANTIATE_TEST_CASE_P(Cases, PyroVortexGpuTest, ::testing::Range(0, 3));

TEST_F(PyroForceNodesTest, VortexConfineKnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(vortex != NULL);
    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kPyroVortexConfineParamAmount, "Amount" },
        { kPyroVortexConfineParamUseControlField, "Use Control Field" },
        { kPyroVortexConfineParamControlField, "Control Field" },
        { kPyroVortexConfineParamControlRange, "Control Range" },
        { kPyroVortexConfineParamComputeControlRange, "Compute Control Range" },
        { kPyroVortexConfineParamRemapControlField, "Remap Control Field" },
        { kPyroVortexConfineParamControlRamp, "Control Ramp" },
        { kPyroVortexConfineParamExportGuideField, "Export Guide Field" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = vortex->getKnobByName(k.name);
        ASSERT_TRUE(knob != NULL) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
    EXPECT_EQ(0.5, doubleOf(vortex, kPyroVortexConfineParamAmount));
    EXPECT_EQ(0., doubleOf(vortex, kPyroVortexConfineParamControlRange, 0));
    EXPECT_EQ(1., doubleOf(vortex, kPyroVortexConfineParamControlRange, 1));

    EXPECT_FALSE(vortex->getKnobByName(kPyroVortexConfineParamControlRange)->isEnabled(0));
    setBool(vortex, kPyroVortexConfineParamUseControlField, true);
    EXPECT_TRUE(vortex->getKnobByName(kPyroVortexConfineParamControlRange)->isEnabled(0));
    EXPECT_FALSE(vortex->getKnobByName(kPyroVortexConfineParamControlRamp)->isEnabled(0));
    setBool(vortex, kPyroVortexConfineParamRemapControlField, true);
    EXPECT_TRUE(vortex->getKnobByName(kPyroVortexConfineParamControlRamp)->isEnabled(0));
}

TEST_F(PyroForceNodesTest, VortexConfineExportsItsGuideUnderItsScriptName)
{
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(vortex != NULL);
    const std::shared_ptr<PyroVortexConfine> effect = std::dynamic_pointer_cast<PyroVortexConfine>(vortex->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    const PyroMicrosolverStepConstPtr off = effect->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(off != NULL);
    EXPECT_TRUE(off->guideFields().empty());
    EXPECT_TRUE(off->residentFields().empty());

    setBool(vortex, kPyroVortexConfineParamExportGuideField, true);
    const PyroMicrosolverStepConstPtr on = effect->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(on != NULL);
    const std::string expected = vortex->getScriptName_mt_safe() + "_guide";
    ASSERT_EQ(1u, on->guideFields().size());
    EXPECT_EQ(expected, on->guideFields().front());
    ASSERT_EQ(1u, on->residentFields().size());
    EXPECT_EQ(expected, on->residentFields().front().name);
}

TEST_F(PyroForceNodesTest, AVortexConfineAtZeroAmountSolvesAsWithoutIt)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr plainBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr zeroBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(source && plainBuoyancy && zeroBuoyancy && vortex);
    setDouble(vortex, kPyroVortexConfineParamAmount, 0.);
    NodePtr plain = hotSolverOn(source);
    NodePtr zero = hotSolverOn(source);
    ASSERT_TRUE(plain && zero);
    chain(plain, { plainBuoyancy });
    chain(zero, { zeroBuoyancy, vortex });

    const Moments a = solvedAt(plain, 6.);
    const Moments b = solvedAt(zero, 6.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_EQ(a.mass, b.mass);
    EXPECT_EQ(a.meanX, b.meanX);
    EXPECT_EQ(a.meanY, b.meanY);
}

TEST_F(PyroForceNodesTest, AVortexConfineChangesTheSolve)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr plainBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr confinedBuoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(source && plainBuoyancy && confinedBuoyancy && vortex);
    setDouble(vortex, kPyroVortexConfineParamAmount, 2.);
    NodePtr plain = hotSolverOn(source);
    NodePtr confined = hotSolverOn(source);
    ASSERT_TRUE(plain && confined);
    chain(plain, { plainBuoyancy });
    chain(confined, { confinedBuoyancy, vortex });

    const Moments a = solvedAt(plain, 6.);
    const Moments b = solvedAt(confined, 6.);
    EXPECT_GT(a.mass, 0.);
    EXPECT_TRUE((a.meanX != b.meanX) || (a.meanY != b.meanY) || (a.mass != b.mass));
}

TEST_F(PyroForceNodesTest, VortexConfineAloneOnHotSmokeSaysNothingMovesIt)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr lifted = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(source && vortex && buoyancy && lifted);
    NodePtr alone = hotSolverOn(source);
    NodePtr rising = hotSolverOn(source);
    ASSERT_TRUE(alone && rising);
    chain(alone, { vortex });
    chain(rising, { buoyancy, lifted });

    (void)solvedAt(alone, 2.);
    (void)solvedAt(rising, 2.);
    EXPECT_NE(std::string::npos, messageOf(alone).find("Nothing in Forces moves the smoke")) << messageOf(alone);
    EXPECT_EQ(std::string::npos, messageOf(rising).find("Nothing in Forces moves the smoke")) << messageOf(rising);
}

TEST_F(PyroForceNodesTest, RenamingAVortexConfineSolvesAgain)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(source && buoyancy && vortex);
    setBool(vortex, kPyroVortexConfineParamExportGuideField, true);
    NodePtr node = hotSolverOn(source);
    ASSERT_TRUE(node != NULL);
    chain(node, { buoyancy, vortex });
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);

    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());

    vortex->setScriptName("RenamedConfine");
    (void)solvedAt(node, 3.);
    EXPECT_EQ(6u, pyro->getSolvedFrameCount()) << "the frames kept hold the guide under the old name";
}

TEST_F(PyroForceNodesTest, BoundControlKnobsKeepTheirLabelsAndDefaultsAndFollowTheirToggle)
{
    NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
    ASSERT_TRUE(wind != NULL);
    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kPyroBoundParamUseBoundControl, "Use Bound Control" },
        { kPyroBoundParamBoundDirection, "Bound Direction" },
        { kPyroBoundParamBoundRange, "Bound Range" },
        { kPyroBoundParamBoundControlRamp, "Bound Control Ramp" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = wind->getKnobByName(k.name);
        ASSERT_TRUE(knob != NULL) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }

    const PyroBoundSettings defaults;
    const KnobBoolPtr use = std::dynamic_pointer_cast<KnobBool>(wind->getKnobByName(kPyroBoundParamUseBoundControl));
    const KnobChoicePtr direction = std::dynamic_pointer_cast<KnobChoice>(wind->getKnobByName(kPyroBoundParamBoundDirection));
    ASSERT_TRUE(use != NULL);
    ASSERT_TRUE(direction != NULL);
    EXPECT_EQ(defaults.use, use->getValue());
    EXPECT_EQ(defaults.axis, direction->getValue());
    EXPECT_EQ(defaults.remap.range[0], doubleOf(wind, kPyroBoundParamBoundRange, 0));
    EXPECT_EQ(defaults.remap.range[1], doubleOf(wind, kPyroBoundParamBoundRange, 1));

    for (const char* name : { kPyroBoundParamBoundDirection, kPyroBoundParamBoundRange, kPyroBoundParamBoundControlRamp }) {
        EXPECT_FALSE(wind->getKnobByName(name)->isEnabled(0)) << name;
    }
    setBool(wind, kPyroBoundParamUseBoundControl, true);
    for (const char* name : { kPyroBoundParamBoundDirection, kPyroBoundParamBoundRange, kPyroBoundParamBoundControlRamp }) {
        EXPECT_TRUE(wind->getKnobByName(name)->isEnabled(0)) << name;
    }
}

TEST_F(PyroForceNodesTest, WindKnobsKeepTheirLabelsAndDefaults)
{
    NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
    ASSERT_TRUE(wind != NULL);
    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kPyroWindParamTurnSpeed, "Turn Speed" },
        { kPyroWindParamJoinSpeed, "Join Speed" },
        { kPyroMicrosolverParamUseControlField, "Use Control Field" },
        { kPyroMicrosolverParamControlField, "Control Field" },
        { kPyroMicrosolverParamControlRange, "Control Range" },
        { kPyroMicrosolverParamComputeControlRange, "Compute Control Range" },
        { kPyroMicrosolverParamRemapControlField, "Remap Control Field" },
        { kPyroMicrosolverParamControlRamp, "Control Ramp" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = wind->getKnobByName(k.name);
        ASSERT_TRUE(knob != NULL) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
    EXPECT_EQ(1., doubleOf(wind, kPyroWindParamTurnSpeed));
    EXPECT_EQ(1., doubleOf(wind, kPyroWindParamJoinSpeed));
    EXPECT_EQ(0., doubleOf(wind, kPyroMicrosolverParamControlRange, 0));
    EXPECT_EQ(1., doubleOf(wind, kPyroMicrosolverParamControlRange, 1));
    const KnobBoolPtr useControl = std::dynamic_pointer_cast<KnobBool>(wind->getKnobByName(kPyroMicrosolverParamUseControlField));
    const KnobStringPtr controlField = std::dynamic_pointer_cast<KnobString>(wind->getKnobByName(kPyroMicrosolverParamControlField));
    const KnobBoolPtr remapControl = std::dynamic_pointer_cast<KnobBool>(wind->getKnobByName(kPyroMicrosolverParamRemapControlField));
    ASSERT_TRUE(useControl != NULL);
    ASSERT_TRUE(controlField != NULL);
    ASSERT_TRUE(remapControl != NULL);
    EXPECT_FALSE(useControl->getValue());
    EXPECT_EQ(std::string(kPyroDensityField), controlField->getValue());
    EXPECT_FALSE(remapControl->getValue());

    const std::shared_ptr<PyroWind> effect = std::dynamic_pointer_cast<PyroWind>(wind->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    const std::vector<float> ramp = effect->readSettings(1., ViewIdx(0)).bound.remap.ramp;
    ASSERT_EQ(static_cast<std::size_t>(kPyroControlRampSamples), ramp.size());
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        EXPECT_NEAR(static_cast<double>(i) / static_cast<double>(ramp.size() - 1), ramp[i], 1e-5) << i;
    }

    EXPECT_FALSE(wind->getKnobByName(kPyroMicrosolverParamControlField)->isEnabled(0));
    setBool(wind, kPyroMicrosolverParamUseControlField, true);
    EXPECT_TRUE(wind->getKnobByName(kPyroMicrosolverParamControlField)->isEnabled(0));
}

TEST_F(PyroForceNodesTest, WindKnobsReachItsSettings)
{
    NodePtr wind = add(PLUGINID_NATRON_PYROWIND);
    ASSERT_TRUE(wind != NULL);
    setDouble(wind, kPyroWindParamWindSpeed, 2.5);
    setDouble(wind, kPyroWindParamTurnSpeed, 0.25);
    setDouble(wind, kPyroWindParamJoinSpeed, 4.);
    setBool(wind, kPyroMicrosolverParamUseControlField, true);
    setString(wind, kPyroMicrosolverParamControlField, "temperature");
    setDouble(wind, kPyroMicrosolverParamControlRange, 0.5, 0);
    setDouble(wind, kPyroMicrosolverParamControlRange, 2., 1);
    setBool(wind, kPyroBoundParamUseBoundControl, true);
    setChoice(wind, kPyroBoundParamBoundDirection, 2);
    setDouble(wind, kPyroBoundParamBoundRange, -1., 0);
    setDouble(wind, kPyroBoundParamBoundRange, 3., 1);

    const std::shared_ptr<PyroWind> effect = std::dynamic_pointer_cast<PyroWind>(wind->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    const PyroWindSettings s = effect->readSettings(1., ViewIdx(0));
    EXPECT_EQ(2.5, s.windSpeed);
    EXPECT_EQ(0.25, s.turnSpeed);
    EXPECT_EQ(4., s.joinSpeed);
    EXPECT_TRUE(s.control.use);
    EXPECT_EQ(std::string("temperature"), s.control.field);
    EXPECT_EQ(0.5, s.control.remap.range[0]);
    EXPECT_EQ(2., s.control.remap.range[1]);
    EXPECT_TRUE(s.bound.use);
    EXPECT_EQ(2, s.bound.axis);
    EXPECT_EQ(-1., s.bound.remap.range[0]);
    EXPECT_EQ(3., s.bound.remap.range[1]);
}

TEST_F(PyroForceNodesTest, FieldForceJoinSpeedShowsOnlyWithTreatAsWind)
{
    NodePtr field = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(field != NULL);
    const KnobIPtr treatAsWind = field->getKnobByName(kPyroFieldForceParamTreatAsWind);
    const KnobIPtr joinSpeed = field->getKnobByName(kPyroFieldForceParamJoinSpeed);
    ASSERT_TRUE(treatAsWind != NULL);
    ASSERT_TRUE(joinSpeed != NULL);
    EXPECT_EQ(std::string("Treat As Wind"), treatAsWind->getLabel());
    EXPECT_EQ(std::string("Join Speed"), joinSpeed->getLabel());
    const KnobBoolPtr toggle = std::dynamic_pointer_cast<KnobBool>(treatAsWind);
    ASSERT_TRUE(toggle != NULL);
    EXPECT_FALSE(toggle->getValue());
    EXPECT_EQ(1., doubleOf(field, kPyroFieldForceParamJoinSpeed));

    EXPECT_TRUE(joinSpeed->getIsSecret());
    setBool(field, kPyroFieldForceParamTreatAsWind, true);
    EXPECT_FALSE(joinSpeed->getIsSecret());
    setBool(field, kPyroFieldForceParamTreatAsWind, false);
    EXPECT_TRUE(joinSpeed->getIsSecret());
}

TEST_F(PyroForceNodesTest, FieldForceWindKnobsReachItsStep)
{
    NodePtr field = add(PLUGINID_NATRON_PYROFIELDFORCE);
    ASSERT_TRUE(field != NULL);
    setBool(field, kPyroFieldForceParamTreatAsWind, true);
    setDouble(field, kPyroFieldForceParamJoinSpeed, 3.);

    const std::shared_ptr<PyroFieldForce> effect = std::dynamic_pointer_cast<PyroFieldForce>(field->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    const PyroMicrosolverStepConstPtr step = effect->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    const std::shared_ptr<const PyroFieldForceStep> force = std::dynamic_pointer_cast<const PyroFieldForceStep>(step);
    ASSERT_TRUE(force != NULL);
    EXPECT_TRUE(force->settings().treatAsWind);
    EXPECT_EQ(3., force->settings().joinSpeed);
}
