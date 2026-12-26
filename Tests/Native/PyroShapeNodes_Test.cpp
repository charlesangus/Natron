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
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroNoise.h"
#include "Engine/Geo/Pyro/PyroShape.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroBuoyancy.h"
#include "Engine/Nodes/Pyro/PyroDisturb.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/Nodes/Pyro/PyroShapeForceNode.h"
#include "Engine/Nodes/Pyro/PyroShred.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroTurbulence.h"
#include "Engine/Nodes/Pyro/PyroVortexConfine.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"

#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kVoxel = 0.2;
constexpr int kForcesInput = 2;

// The step-level fields: 24 voxels of 0.1 a side, three tiles each way.
constexpr double kFieldVoxel = 0.1;
constexpr int kExtent = 24;
constexpr double kSecondsPerFrame = 1. / 24.;
const char* const kMaskField = "mask";

const char* const kShapeIDs[] = { PLUGINID_NATRON_PYRODISTURB, PLUGINID_NATRON_PYROTURBULENCE, PLUGINID_NATRON_PYROSHRED };

// Smoothly varying density, temperature in [0, 1] and velocity, so every force has something to act on.
SparseTileField
noisyField()
{
    SparseTileField field = pyroMakeField(kFieldVoxel, 1.);
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < 3; ++x) {
        for (int y = 0; y < 3; ++y) {
            for (int z = 0; z < 3; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(std::move(coords));
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(temperature, i, j, k, (float)(0.5 + 0.5 * std::sin(0.3 * i + 0.2 * j - 0.1 * k)));
                (void)field.setScalarValue(density, i, j, k, (float)(0.5 + 0.5 * std::cos(0.25 * i - 0.15 * j + 0.35 * k)));
                for (int a = 0; a < 3; ++a) {
                    (void)field.setVelocityValue(a, i, j, k, (float)(0.1 * std::sin(0.4 * (i + a) + 0.3 * j * k)));
                }
            }
        }
    }

    return field;
}

PyroSubstep
midFrameSubstep()
{
    PyroSubstep sub;
    sub.frame = 31;
    sub.fraction = 0.5;
    sub.index = 0;
    sub.dt = kSecondsPerFrame / 2.;

    return sub;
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

// The PyroShape pass the step of @p force wraps, run on @p field as the solver would at @p sub.
void
applyOracle(SparseTileField& field,
            PyroShapeForceKind force,
            const PyroShapeSettings& s,
            const PyroSubstep& sub)
{
    const double time = pyroShapeNoiseTime(sub, pyroUniformFrameClock(kSecondsPerFrame));
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        pyroApplyDisturbance(field, sub.dt, time, s.disturbance);
        break;
    case PyroShapeForceKind::eTurbulence:
        pyroApplyTurbulence(field, sub.dt, time, s.turbulence);
        break;
    case PyroShapeForceKind::eShredding:
        pyroApplyShredding(field, sub.dt, time, s.shredding);
        break;
    }
}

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

std::set<std::string>
volumeNamesOf(const GeoDetail& detail)
{
    std::set<std::string> names;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            (void)names.insert(std::string(geoVDBName(detail, prim)));
        }
    });

    return names;
}

// The names of the VDB primitives of @p detail, in primitive order.
std::vector<std::string>
volumeNamesInOrder(const GeoDetail& detail)
{
    std::vector<std::string> names;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            names.push_back(std::string(geoVDBName(detail, prim)));
        }
    });

    return names;
}

} // namespace

#ifdef NATRON_HAVE_GPU
namespace {

// sqrt(sum (a - b)^2 / sum a^2) over the voxels active in either field: of scalar fields @p aName
// of @p a and @p bName of @p b, or of the velocity's three axes when the names are empty. Infinite
// when a field lacks its scalar field.
double
relativeRms(const SparseTileField& a,
            const std::string& aName,
            const SparseTileField& b,
            const std::string& bName)
{
    const bool velocity = aName.empty();
    const int fa = velocity ? -1 : a.scalarFieldIndex(aName);
    const int fb = velocity ? -1 : b.scalarFieldIndex(bName);
    if (!velocity && ((fa < 0) || (fb < 0))) {
        return std::numeric_limits<double>::infinity();
    }
    std::unordered_set<SparseTileCoord, SparseTileCoordHash> tiles;
    for (const SparseTileField* f : { &a, &b }) {
        for (const SparseTileCoord& c : (velocity ? f->velocityTopology() : f->topology()).coords()) {
            (void)tiles.insert(c);
        }
    }
    double difference = 0.;
    double reference = 0.;
    for (const SparseTileCoord& c : tiles) {
        for (int z = 0; z < kSparseTileDim; ++z) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int x = 0; x < kSparseTileDim; ++x) {
                    const int i = c.x * kSparseTileDim + x;
                    const int j = c.y * kSparseTileDim + y;
                    const int k = c.z * kSparseTileDim + z;
                    for (int axis = 0; axis < (velocity ? 3 : 1); ++axis) {
                        const double va = velocity ? a.velocityValue(axis, i, j, k) : a.scalarValue(fa, i, j, k);
                        const double vb = velocity ? b.velocityValue(axis, i, j, k) : b.scalarValue(fb, i, j, k);
                        difference += (va - vb) * (va - vb);
                        reference += va * va;
                    }
                }
            }
        }
    }
    if (reference <= 0.) {
        return (difference > 0.) ? std::numeric_limits<double>::infinity() : 0.;
    }

    return std::sqrt(difference / reference);
}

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

class PyroShapeNodesTest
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

    static std::shared_ptr<PyroShapeForceNode> shapeOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroShapeForceNode>(node->getEffectInstance());
    }

    // A shaping node of @p pluginID with a strong amount and a threshold every voxel of noisyField()
    // passes, or for shredding a temperature threshold in the middle of its temperatures.
    NodePtr strongShape(const char* pluginID)
    {
        NodePtr node = add(pluginID);
        if (!node) {
            return node;
        }
        const std::shared_ptr<PyroShapeForceNode> shape = shapeOf(node);
        if (shape && (shape->force() == PyroShapeForceKind::eShredding)) {
            setDouble(node, kPyroShapeParamAmount, 10.);
            setDouble(node, kPyroShapeParamTemperatureThreshold, 0.5);
            setDouble(node, kPyroShapeParamThresholdWidth, 0.4);

            return node;
        }
        setDouble(node, kPyroShapeParamAmount, 4.);
        setDouble(node, kPyroShapeParamThresholdRange, 0., 0);
        setDouble(node, kPyroShapeParamThresholdRange, 1., 1);
        if (node->getKnobByName(kPyroShapeParamUseAsRange)) {
            setBool(node, kPyroShapeParamUseAsRange, true);
        }

        return node;
    }

    // The step @p node makes for @p sub, as the solver makes it.
    static PyroMicrosolverStepConstPtr stepOf(const NodePtr& node,
                                              const PyroSubstep& sub)
    {
        PyroMicrosolverInputs inputs;
        inputs.clock = pyroUniformFrameClock(kSecondsPerFrame);

        return shapeOf(node)->makeStep((double)(sub.frame - 1) + sub.fraction, ViewIdx(0), inputs);
    }

    // noisyField() after the step of @p node at midFrameSubstep().
    static SparseTileField shapedBy(const NodePtr& node,
                                    float mask = -1.f)
    {
        SparseTileField field = noisyField();
        if (mask >= 0.f) {
            (void)field.addScalarField(kMaskField, mask);
        }
        const PyroMicrosolverStepConstPtr step = stepOf(node, midFrameSubstep());
        EXPECT_TRUE(step != NULL);
        if (step) {
            step->applyCpu(field, midFrameSubstep());
        }

        return field;
    }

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

    // A PyroSolver sourcing density and temperature from `source`, its box 2.4 wide around the
    // origin, solving on the CPU.
    NodePtr hotSolverOn(const NodePtr& source)
    {
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!node) {
            return node;
        }
        connectNodes(source, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, kVoxel);
        setChoice(node, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
        setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }
        setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverSourceGroup, 2, kPyroSolverSourceVolume), kPyroDensityField);

        return node;
    }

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

    // A hot solver with buoyancy then a strong @p pluginID node on its Forces.
    NodePtr shapedSolver(const NodePtr& source,
                         const char* pluginID,
                         NodePtr* shape = nullptr)
    {
        NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
        NodePtr force = strongShape(pluginID);
        NodePtr node = hotSolverOn(source);
        if (!buoyancy || !force || !node) {
            return NodePtr();
        }
        chain(node, { buoyancy, force });
        if (shape) {
            *shape = force;
        }

        return node;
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

    static int intOf(const NodePtr& node,
                     const char* name)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : -1;
    }

    static bool boolOf(const NodePtr& node,
                       const char* name)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob && knob->getValue();
    }

    static int choiceOf(const NodePtr& node,
                        const char* name)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : -1;
    }

    static std::string stringOf(const NodePtr& node,
                                const char* name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : std::string();
    }

    static bool enabled(const NodePtr& node,
                        const char* name)
    {
        const KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(knob != NULL) << name;

        return knob && knob->isEnabled(0);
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

    // The solved fields of @p node at @p time, with the scalar field @p extra read too when named.
    SparseTileField fieldAt(const NodePtr& node,
                            double time,
                            const std::string& extra = std::string())
    {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        if (!extra.empty()) {
            (void)field.addScalarField(extra, 0.f);
        }
        const GeoDetailConstPtr detail = detailAt(node, time);
        std::string error;
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroShapeNodesTest, KnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr disturb = add(PLUGINID_NATRON_PYRODISTURB);
    NodePtr turbulence = add(PLUGINID_NATRON_PYROTURBULENCE);
    NodePtr shred = add(PLUGINID_NATRON_PYROSHRED);
    ASSERT_TRUE(disturb && turbulence && shred);

    const struct {
        const char* name;
        const char* label;
        bool disturb;
        bool turbulence;
        bool shred;
    } knobs[] = {
        { kPyroShapeParamAmount, "Amount", true, true, true },
        { kPyroShapeParamRotationalForce, "Rotational Force", true, false, false },
        { kPyroShapeParamMode, "Mode", true, false, false },
        { kPyroShapeParamScale, "Scale", true, true, false },
        { kPyroShapeParamBlockSize, "Block Size", true, false, false },
        { kPyroShapeParamRoughness, "Roughness", true, false, false },
        { kPyroShapeParamGrain, "Grain", false, true, false },
        { kPyroShapeParamAttenuation, "Attenuation", false, true, false },
        { kPyroShapeParamPulseLength, "Pulse Length", true, true, false },
        { kPyroShapeParamMaxOctaves, "Max Octaves", true, true, false },
        { kPyroShapeParamLacunarity, "Lacunarity", true, false, false },
        { kPyroShapeParamSeed, "Seed", true, true, false },
        { kPyroShapeParamThresholdField, "Threshold Field", true, true, false },
        { kPyroShapeParamThresholdRange, "Threshold Range", true, true, false },
        { kPyroShapeParamUseAsRange, "Use As Range", false, true, false },
        { kPyroShapeParamTemperatureField, "Temperature Field", false, false, true },
        { kPyroShapeParamTemperatureThreshold, "Temperature Threshold", false, false, true },
        { kPyroShapeParamThresholdWidth, "Threshold Width", false, false, true },
        { kPyroShapeParamSquash, "Squash", false, false, true },
        { kPyroShapeParamStretch, "Stretch", false, false, true },
        { kPyroShapeParamClipGradient, "Clip Gradient", false, false, true },
        { kPyroShapeParamModifyTemperature, "Modify Temperature", false, false, true },
        { kPyroShapeParamTempInfluenceRate, "Temp Influence Rate", false, false, true },
        { kPyroShapeParamUseControlField, "Use Control Field", true, true, true },
        { kPyroShapeParamControlField, "Control Field", true, true, true },
        { kPyroShapeParamControlRange, "Control Range", true, true, true },
        { kPyroShapeParamComputeControlRange, "Compute Control Range", true, true, true },
        { kPyroShapeParamRemapControlField, "Remap Control Field", true, true, true },
        { kPyroShapeParamControlRamp, "Control Ramp", true, true, true },
        { kPyroShapeParamExportGuideField, "Export Guide Field", true, true, true },
    };
    for (const auto& k : knobs) {
        const std::pair<NodePtr, bool> nodes[] = { { disturb, k.disturb }, { turbulence, k.turbulence }, { shred, k.shred } };
        for (const auto& n : nodes) {
            const KnobIPtr knob = n.first->getKnobByName(k.name);
            EXPECT_EQ(n.second, knob != NULL) << n.first->getPluginID() << " " << k.name;
            if (knob) {
                EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
            }
        }
    }

    for (const NodePtr& node : { disturb, turbulence, shred }) {
        EXPECT_EQ(0., doubleOf(node, kPyroShapeParamAmount)) << node->getPluginID();
        EXPECT_EQ(0., doubleOf(node, kPyroShapeParamControlRange, 0));
        EXPECT_EQ(1., doubleOf(node, kPyroShapeParamControlRange, 1));
        EXPECT_EQ(std::string(kPyroDensityField), stringOf(node, kPyroShapeParamControlField));
        EXPECT_FALSE(enabled(node, kPyroShapeParamControlField));
        EXPECT_FALSE(enabled(node, kPyroShapeParamControlRamp));
        setBool(node, kPyroShapeParamUseControlField, true);
        EXPECT_TRUE(enabled(node, kPyroShapeParamControlField));
        EXPECT_FALSE(enabled(node, kPyroShapeParamControlRamp));
        setBool(node, kPyroShapeParamRemapControlField, true);
        EXPECT_TRUE(enabled(node, kPyroShapeParamControlRamp));
    }
    for (const NodePtr& node : { disturb, turbulence }) {
        EXPECT_EQ(1., doubleOf(node, kPyroShapeParamPulseLength));
        EXPECT_EQ(3, intOf(node, kPyroShapeParamMaxOctaves));
    }
    EXPECT_EQ(0.5, doubleOf(disturb, kPyroShapeParamRoughness));
    EXPECT_EQ(0.5, doubleOf(turbulence, kPyroShapeParamGrain));
    EXPECT_EQ(1., doubleOf(turbulence, kPyroShapeParamAttenuation));
    EXPECT_FALSE(boolOf(disturb, kPyroShapeParamRotationalForce));
    EXPECT_EQ(0.25, doubleOf(disturb, kPyroShapeParamBlockSize));
    EXPECT_EQ(2., doubleOf(disturb, kPyroShapeParamLacunarity));
    EXPECT_FALSE(enabled(disturb, kPyroShapeParamBlockSize));
    setChoice(disturb, kPyroShapeParamMode, (int)kPyroNoiseBlockBased);
    EXPECT_TRUE(enabled(disturb, kPyroShapeParamBlockSize));
    EXPECT_EQ(1., doubleOf(disturb, kPyroShapeParamScale));
    EXPECT_FALSE(enabled(disturb, kPyroShapeParamScale));
    EXPECT_EQ(0.4, doubleOf(turbulence, kPyroShapeParamScale));

    EXPECT_EQ(0, intOf(disturb, kPyroShapeParamSeed));
    EXPECT_EQ(1, intOf(turbulence, kPyroShapeParamSeed));
    EXPECT_EQ(std::string(kPyroDensityField), stringOf(disturb, kPyroShapeParamThresholdField));
    EXPECT_EQ(std::string(kPyroDensityField), stringOf(turbulence, kPyroShapeParamThresholdField));
    EXPECT_EQ(0.05, doubleOf(disturb, kPyroShapeParamThresholdRange, 0));
    EXPECT_EQ(0., doubleOf(disturb, kPyroShapeParamThresholdRange, 1));
    EXPECT_EQ(0., doubleOf(turbulence, kPyroShapeParamThresholdRange, 0));
    EXPECT_EQ(1., doubleOf(turbulence, kPyroShapeParamThresholdRange, 1));

    EXPECT_EQ(std::string(kPyroTemperatureField), stringOf(shred, kPyroShapeParamTemperatureField));
    EXPECT_EQ(0.2, doubleOf(shred, kPyroShapeParamTemperatureThreshold));
    EXPECT_EQ(0.1, doubleOf(shred, kPyroShapeParamThresholdWidth));
    EXPECT_EQ(1., doubleOf(shred, kPyroShapeParamSquash));
    EXPECT_EQ(1., doubleOf(shred, kPyroShapeParamStretch));
    EXPECT_EQ(1., doubleOf(shred, kPyroShapeParamClipGradient));
    EXPECT_EQ(0, choiceOf(shred, kPyroShapeParamModifyTemperature));
    EXPECT_EQ(0.1, doubleOf(shred, kPyroShapeParamTempInfluenceRate));
    EXPECT_FALSE(enabled(shred, kPyroShapeParamTempInfluenceRate));
    setChoice(shred, kPyroShapeParamModifyTemperature, (int)PyroShredTemperatureShift::eShiftGradientOnly);
    EXPECT_TRUE(enabled(shred, kPyroShapeParamTempInfluenceRate));
    setChoice(shred, kPyroShapeParamModifyTemperature, (int)PyroShredTemperatureShift::eShiftTemperature);
    EXPECT_TRUE(enabled(shred, kPyroShapeParamTempInfluenceRate));
    setChoice(shred, kPyroShapeParamModifyTemperature, (int)PyroShredTemperatureShift::eOff);
    EXPECT_FALSE(enabled(shred, kPyroShapeParamTempInfluenceRate));
}

TEST_F(PyroShapeNodesTest, TheNodesReadTheirNewControls)
{
    NodePtr disturb = add(PLUGINID_NATRON_PYRODISTURB);
    NodePtr turbulence = add(PLUGINID_NATRON_PYROTURBULENCE);
    NodePtr shred = add(PLUGINID_NATRON_PYROSHRED);
    ASSERT_TRUE(disturb && turbulence && shred);
    setBool(disturb, kPyroShapeParamRotationalForce, true);
    setDouble(turbulence, kPyroShapeParamGrain, 0.8);
    setDouble(turbulence, kPyroShapeParamAttenuation, 2.);
    setString(shred, kPyroShapeParamTemperatureField, "heat");
    setDouble(shred, kPyroShapeParamTemperatureThreshold, 0.7);
    setDouble(shred, kPyroShapeParamThresholdWidth, 0.3);
    setDouble(shred, kPyroShapeParamSquash, 2.);
    setDouble(shred, kPyroShapeParamStretch, 3.);
    setDouble(shred, kPyroShapeParamClipGradient, 4.);
    setChoice(shred, kPyroShapeParamModifyTemperature, (int)PyroShredTemperatureShift::eShiftTemperature);
    setDouble(shred, kPyroShapeParamTempInfluenceRate, 0.6);

    const PyroShapeSettings d = shapeOf(disturb)->readSettings(1., ViewIdx(0));
    EXPECT_TRUE(d.disturbance.rotational);
    const PyroShapeSettings t = shapeOf(turbulence)->readSettings(1., ViewIdx(0));
    EXPECT_FLOAT_EQ(0.8f, t.turbulence.noise.roughness);
    EXPECT_FLOAT_EQ(2.f, t.turbulence.noise.attenuation);
    const PyroShapeSettings s = shapeOf(shred)->readSettings(1., ViewIdx(0));
    EXPECT_EQ(std::string("heat"), s.shredding.temperatureField);
    EXPECT_DOUBLE_EQ(0.7, s.shredding.temperatureThreshold);
    EXPECT_DOUBLE_EQ(0.3, s.shredding.thresholdWidth);
    EXPECT_DOUBLE_EQ(2., s.shredding.squash);
    EXPECT_DOUBLE_EQ(3., s.shredding.stretch);
    EXPECT_DOUBLE_EQ(4., s.shredding.clipGradient);
    EXPECT_TRUE(s.shredding.modifyTemperature == PyroShredTemperatureShift::eShiftTemperature);
    EXPECT_DOUBLE_EQ(0.6, s.shredding.tempInfluenceRate);
}

class PyroShapeNodesByForceTest
    : public PyroShapeNodesTest,
      public ::testing::WithParamInterface<int> {
protected:
    const char* pluginID() const { return kShapeIDs[GetParam()]; }
};

TEST_P(PyroShapeNodesByForceTest, TheStepEqualsItsPassAtTheAbsoluteNoiseTime)
{
    for (const int mode : { (int)kPyroNoiseContinuous, (int)kPyroNoiseBlockBased }) {
        NodePtr node = strongShape(pluginID());
        ASSERT_TRUE(node != NULL);
        if (node->getKnobByName(kPyroShapeParamMode)) {
            setChoice(node, kPyroShapeParamMode, mode);
        } else if (mode != (int)kPyroNoiseContinuous) {
            continue;
        }
        const bool seeded = (node->getKnobByName(kPyroShapeParamSeed) != NULL);
        if (seeded) {
            setInt(node, kPyroShapeParamSeed, 7);
        }
        const std::shared_ptr<PyroShapeForceNode> shape = shapeOf(node);
        ASSERT_TRUE(shape != NULL);
        const PyroSubstep sub = midFrameSubstep();

        const SparseTileField stepped = shapedBy(node);
        SparseTileField expected = noisyField();
        applyOracle(expected, shape->force(), shape->readSettings((double)(sub.frame - 1) + sub.fraction, ViewIdx(0)), sub);
        EXPECT_TRUE(sameVelocity(expected, stepped)) << pluginID() << " mode " << mode;
        EXPECT_FALSE(sameVelocity(noisyField(), stepped)) << pluginID() << " mode " << mode;
        EXPECT_TRUE(sameVelocity(stepped, shapedBy(node))) << "the same seed and time give the same result";

        if (!seeded) {
            continue;
        }
        setInt(node, kPyroShapeParamSeed, 8);
        EXPECT_FALSE(sameVelocity(stepped, shapedBy(node))) << "another seed gives another noise";
    }
}

TEST_P(PyroShapeNodesByForceTest, TwoNodesWithTheSameSeedDrawTheSameNoise)
{
    NodePtr first = strongShape(pluginID());
    NodePtr second = strongShape(pluginID());
    ASSERT_TRUE(first && second);
    EXPECT_TRUE(sameVelocity(shapedBy(first), shapedBy(second)));
    if (!second->getKnobByName(kPyroShapeParamSeed)) {
        return;
    }
    setInt(second, kPyroShapeParamSeed, intOf(first, kPyroShapeParamSeed) + 1);
    EXPECT_FALSE(sameVelocity(shapedBy(first), shapedBy(second)));
}

TEST_P(PyroShapeNodesByForceTest, AControlFieldAtZeroMasksTheForce)
{
    NodePtr node = strongShape(pluginID());
    ASSERT_TRUE(node != NULL);
    const SparseTileField unmasked = shapedBy(node);
    setBool(node, kPyroShapeParamUseControlField, true);
    setString(node, kPyroShapeParamControlField, kMaskField);
    EXPECT_TRUE(sameVelocity(noisyField(), shapedBy(node, 0.f)));
    EXPECT_TRUE(sameVelocity(unmasked, shapedBy(node, 1.f)));
}

TEST_P(PyroShapeNodesByForceTest, ExportGuideFieldNamesTheGuideAfterTheNode)
{
    NodePtr node = strongShape(pluginID());
    ASSERT_TRUE(node != NULL);
    const PyroMicrosolverStepConstPtr off = stepOf(node, midFrameSubstep());
    ASSERT_TRUE(off != NULL);
    EXPECT_TRUE(off->guideFields().empty());
    EXPECT_TRUE(off->residentFields().empty());

    setBool(node, kPyroShapeParamExportGuideField, true);
    const PyroMicrosolverStepConstPtr on = stepOf(node, midFrameSubstep());
    ASSERT_TRUE(on != NULL);
    const std::string expected = node->getScriptName_mt_safe() + "_guide";
    ASSERT_EQ(1u, on->guideFields().size());
    EXPECT_EQ(expected, on->guideFields().front());
    ASSERT_EQ(1u, on->residentFields().size());
    EXPECT_EQ(expected, on->residentFields().front().name);
}

TEST_P(PyroShapeNodesByForceTest, TheSolverOutputsTheGuideAfterTheExportFields)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr shape;
    NodePtr node = shapedSolver(source, pluginID(), &shape);
    ASSERT_TRUE(node && shape);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const std::string guide = shape->getScriptName_mt_safe() + "_guide";

    const GeoDetailConstPtr without = detailAt(node, 3.);
    ASSERT_TRUE(without != NULL);
    EXPECT_EQ(0u, volumeNamesOf(*without).count(guide));
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    const U64 hashWithout = node->getHashValue();

    setBool(shape, kPyroShapeParamExportGuideField, true);
    EXPECT_NE(hashWithout, node->getHashValue());
    const GeoDetailConstPtr with = detailAt(node, 3.);
    ASSERT_TRUE(with != NULL);
    EXPECT_EQ(6u, pyro->getSolvedFrameCount()) << "the guide toggle solves again";
    const std::vector<std::string> names = volumeNamesInOrder(*with);
    ASSERT_FALSE(names.empty()) << messageOf(node);
    EXPECT_EQ(guide, names.back()) << messageOf(node);
    const auto density = std::find(names.begin(), names.end(), std::string(kPyroDensityField));
    EXPECT_TRUE(density != names.end());
    EXPECT_EQ(1, std::count(names.begin(), names.end(), guide));
}

TEST_P(PyroShapeNodesByForceTest, TwoEqualSolvesGiveTheSameResult)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr first = shapedSolver(source, pluginID());
    NodePtr second = shapedSolver(source, pluginID());
    ASSERT_TRUE(first && second);

    const SparseTileField a = fieldAt(first, 4.);
    // The geometry cache key ignores the owner, so an entry the first solver left could stand in
    // for the second's solve.
    appPTR->removeAllCacheEntriesForHolder(first.get(), true);
    const SparseTileField b = fieldAt(second, 4.);
    EXPECT_EQ(4u, solver(second)->getSolvedFrameCount());
    EXPECT_GT(momentsOf(a).mass, 0.);
    expectSameSolve(a, b);
}

TEST_P(PyroShapeNodesByForceTest, TheForceChangesTheSolve)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr shape;
    NodePtr shaped = shapedSolver(source, pluginID(), &shape);
    ASSERT_TRUE(shaped && shape);
    NodePtr zero;
    NodePtr plain = shapedSolver(source, pluginID(), &zero);
    ASSERT_TRUE(plain && zero);
    setDouble(zero, kPyroShapeParamAmount, 0.);

    const Moments a = momentsOf(fieldAt(shaped, 6.));
    const Moments b = momentsOf(fieldAt(plain, 6.));
    EXPECT_GT(a.mass, 0.);
    EXPECT_TRUE((a.meanX != b.meanX) || (a.meanY != b.meanY) || (a.mass != b.mass)) << pluginID();
}

// The parity bounds scale with what they guard: the velocity must agree ten times closer than
// the force moves it, so a force skipped on the device fails, and the guide, a pointwise function
// of the fields it reads, may drift no more than ten times the density does, so a wrong guide
// kernel fails.
TEST_P(PyroShapeNodesByForceTest, TheForceMatchesOnTheGpuAndTheCpu)
{
#ifdef NATRON_HAVE_GPU
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr cpuShape;
    NodePtr gpuShape;
    NodePtr zeroShape;
    NodePtr onCpu = shapedSolver(source, pluginID(), &cpuShape);
    NodePtr onGpu = shapedSolver(source, pluginID(), &gpuShape);
    NodePtr unforced = shapedSolver(source, pluginID(), &zeroShape);
    ASSERT_TRUE(onCpu && onGpu && unforced && cpuShape && gpuShape && zeroShape);
    for (const NodePtr& shape : { cpuShape, gpuShape, zeroShape }) {
        setBool(shape, kPyroShapeParamExportGuideField, true);
    }
    setDouble(zeroShape, kPyroShapeParamAmount, 0.);
    setChoice(onGpu, kPyroSolverParamUseGpu, (int)ePyroUseGpuOn);

    const std::string cpuGuide = cpuShape->getScriptName_mt_safe() + "_guide";
    const std::string guide = gpuShape->getScriptName_mt_safe() + "_guide";
    const SparseTileField cpuField = fieldAt(onCpu, 6., cpuGuide);
    appPTR->removeAllCacheEntriesForHolder(onCpu.get(), true);
    const GeoDetailConstPtr gpuDetail = detailAt(onGpu, 6.);
    ASSERT_TRUE(gpuDetail != NULL);
    EXPECT_EQ(1u, volumeNamesOf(*gpuDetail).count(guide));
    SparseTileField gpuField = pyroMakeField(kVoxel, 1.);
    (void)gpuField.addScalarField(guide, 0.f);
    std::string error;
    ASSERT_TRUE(sparseTileImportFromDetail(gpuField, *gpuDetail, &error)) << error;
    appPTR->removeAllCacheEntriesForHolder(onGpu.get(), true);
    const SparseTileField unforcedField = fieldAt(unforced, 6.);

    const Moments cpu = momentsOf(cpuField);
    const Moments onDevice = momentsOf(gpuField);
    EXPECT_GT(solver(onGpu)->getGpuSolvedFrameCount(), 0u) << messageOf(onGpu);
    EXPECT_EQ(0u, solver(onCpu)->getGpuSolvedFrameCount());
    EXPECT_GT(cpu.mass, 0.);
    EXPECT_NEAR(cpu.mass, onDevice.mass, 1e-3 * cpu.mass);
    EXPECT_NEAR(cpu.meanX, onDevice.meanX, 1e-3);
    EXPECT_NEAR(cpu.meanY, onDevice.meanY, 1e-3);

    const double forceEffect = relativeRms(cpuField, std::string(), unforcedField, std::string());
    const double velocityParity = relativeRms(cpuField, std::string(), gpuField, std::string());
    EXPECT_GT(forceEffect, 0.) << pluginID();
    EXPECT_LT(velocityParity, 0.1 * forceEffect) << pluginID();

    SparseTileField noGuide = pyroMakeField(kVoxel, 1.);
    (void)noGuide.addScalarField(cpuGuide, 0.f);
    EXPECT_NEAR(1., relativeRms(cpuField, cpuGuide, noGuide, cpuGuide), 1e-9) << "the guide is not zero everywhere";
    const double densityParity = relativeRms(cpuField, kPyroDensityField, gpuField, kPyroDensityField);
    const double guideParity = relativeRms(cpuField, cpuGuide, gpuField, guide);
    EXPECT_LT(guideParity, std::max(1e-2, 10. * densityParity)) << pluginID() << ", density " << densityParity;

    // The resident state may hold device buffers, which must not outlive the context.
    for (const NodePtr& node : { onCpu, onGpu, unforced }) {
        solver(node)->resetSimulation();
    }
#endif
}

INSTANTIATE_TEST_CASE_P(Forces, PyroShapeNodesByForceTest, ::testing::Values(0, 1, 2));

TEST_F(PyroShapeNodesTest, ABlockSizeBelowOneVoxelIsNoted)
{
    for (const char* id : { PLUGINID_NATRON_PYRODISTURB }) {
        NodePtr node = strongShape(id);
        ASSERT_TRUE(node != NULL);
        setChoice(node, kPyroShapeParamMode, (int)kPyroNoiseBlockBased);
        const PyroMicrosolverStepConstPtr coarse = stepOf(node, midFrameSubstep());
        ASSERT_TRUE(coarse != NULL);
        EXPECT_EQ(std::string::npos, coarse->note(noisyField()).find("Block size below one voxel")) << id;

        setDouble(node, kPyroShapeParamBlockSize, kFieldVoxel / 4.);
        const PyroMicrosolverStepConstPtr fine = stepOf(node, midFrameSubstep());
        ASSERT_TRUE(fine != NULL);
        EXPECT_NE(std::string::npos, fine->note(noisyField()).find("Block size below one voxel")) << id;
    }
}

TEST_F(PyroShapeNodesTest, TheVortexConfineGuideReachesTheOutputToo)
{
    NodePtr source = sphereVolume(0.5);
    NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
    NodePtr vortex = add(PLUGINID_NATRON_PYROVORTEXCONFINE);
    ASSERT_TRUE(source && buoyancy && vortex);
    setBool(vortex, kPyroVortexConfineParamExportGuideField, true);
    NodePtr node = hotSolverOn(source);
    ASSERT_TRUE(node != NULL);
    chain(node, { buoyancy, vortex });

    const GeoDetailConstPtr detail = detailAt(node, 3.);
    ASSERT_TRUE(detail != NULL);
    EXPECT_EQ(1u, volumeNamesOf(*detail).count(vortex->getScriptName_mt_safe() + "_guide")) << messageOf(node);
}

TEST_F(PyroShapeNodesTest, AFrameReadFromACheckpointOutputsItsGuide)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr shape;
    NodePtr node = shapedSolver(source, PLUGINID_NATRON_PYRODISTURB, &shape);
    ASSERT_TRUE(node && shape);
    setBool(shape, kPyroShapeParamExportGuideField, true);
    setBool(node, kPyroSolverParamSaveCheckpoints, true);
    KnobPathPtr folder = std::dynamic_pointer_cast<KnobPath>(node->getKnobByName(kPyroSolverParamCheckpointFolder));
    ASSERT_TRUE(folder != NULL);
    folder->setValue(dir.path().toStdString());
    setInt(node, kPyroSolverParamCheckpointInterval, 3);
    setInt(node, kPyroSolverParamCheckpointTrailLength, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const std::string guide = shape->getScriptName_mt_safe() + "_guide";

    const GeoDetailConstPtr solved = detailAt(node, 3.);
    ASSERT_TRUE(solved != NULL);
    EXPECT_EQ(1u, volumeNamesOf(*solved).count(guide)) << messageOf(node);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());

    pyro->forgetSolvedFrames();
    ASSERT_FALSE(pyro->getResidentFrame(nullptr));
    appPTR->removeAllCacheEntriesForHolder(node.get(), true);
    const GeoDetailConstPtr loaded = detailAt(node, 3.);
    ASSERT_TRUE(loaded != NULL);
    EXPECT_EQ(3u, pyro->getSolvedFrameCount()) << "frame 3 should be read from its checkpoint";
    EXPECT_EQ(1u, volumeNamesOf(*loaded).count(guide)) << messageOf(node);

    // Shown again from the frames kept, the loaded frame still outputs its guide.
    appPTR->removeAllCacheEntriesForHolder(node.get(), true);
    const GeoDetailConstPtr again = detailAt(node, 3.);
    ASSERT_TRUE(again != NULL);
    EXPECT_EQ(3u, pyro->getSolvedFrameCount());
    EXPECT_EQ(1u, volumeNamesOf(*again).count(guide)) << messageOf(node);
}

TEST_F(PyroShapeNodesTest, AGuideTheExportFieldsAlsoNameIsOutputOnce)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr shape;
    NodePtr node = shapedSolver(source, PLUGINID_NATRON_PYRODISTURB, &shape);
    ASSERT_TRUE(node && shape);
    setBool(shape, kPyroShapeParamExportGuideField, true);
    const std::string guide = shape->getScriptName_mt_safe() + "_guide";
    setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, 3, kPyroSolverExportField), guide);

    const GeoDetailConstPtr detail = detailAt(node, 2.);
    ASSERT_TRUE(detail != NULL);
    std::size_t count = 0;
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if ((detail->primitiveType(prim) == eGeoPrimitiveVDB) && (std::string(geoVDBName(*detail, prim)) == guide)) {
            ++count;
        }
    });
    EXPECT_EQ(1u, count);
}
