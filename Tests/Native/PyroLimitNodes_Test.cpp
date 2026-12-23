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
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroLimit.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSharpen.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Pyro/PyroSharpen.h"
#include "Engine/Nodes/Pyro/PyroSpeedLimit.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kLimitVoxel = 0.05;
constexpr double kLimitRingRadius = 0.4;
constexpr double kLimitRingCore = 0.1;
// Peaks near 0.9 world units per second, under one voxel per frame.
constexpr double kLimitRingSwirl = 20.;
// The tiles span voxels [-kHalf, kHalf) on each axis.
constexpr int kHalf = 16;

std::vector<SparseTileCoord>
tileBox(int lo,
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
fillVelocity(SparseTileField& field,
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

SparseTileVec3d
limitRingVelocity(double x,
                  double y,
                  double z)
{
    const double rho = std::sqrt(x * x + z * z);
    if (rho < 1e-9) {
        return { 0., 0., 0. };
    }
    const double dr = rho - kLimitRingRadius;
    const double g = kLimitRingSwirl * std::exp(-(dr * dr + y * y) / (kLimitRingCore * kLimitRingCore));
    const double radial = -y * g;

    return { radial * x / rho, dr * g, radial * z / rho };
}

// A swirling ring with a wavy density and, when @p color, a wavy Cd.
SparseTileField
limitRingField(double velocityScale = 1.,
               bool color = false)
{
    SparseTileField field = pyroMakeField(kLimitVoxel, velocityScale);
    field.setActiveTiles(tileBox(-2, 2));
    fillVelocity(field, limitRingVelocity);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int cd = color ? field.addVectorField("Cd", SparseTileVec3f { 0.f, 0.f, 0.f }) : -1;
    for (int i = -kHalf; i < kHalf; ++i) {
        for (int j = -kHalf; j < kHalf; ++j) {
            for (int k = -kHalf; k < kHalf; ++k) {
                const double x = i * kLimitVoxel;
                const double y = j * kLimitVoxel;
                const double z = k * kLimitVoxel;
                (void)field.setScalarValue(density, i, j, k, static_cast<float>(0.5 + 0.5 * std::sin(3. * x + 2. * y - z)));
                if (cd >= 0) {
                    const SparseTileVec3f c = { static_cast<float>(0.5 + 0.5 * std::cos(4. * x - y)), static_cast<float>(0.5 + 0.4 * std::sin(5. * z)),
                                                static_cast<float>(0.2 + 0.1 * std::sin(2. * x + 3. * y + 4. * z)) };
                    (void)field.setVectorValue(cd, i, j, k, c);
                }
            }
        }
    }

    return field;
}

// The ring carried by a fast flow that leaves the active tiles into a background wind slower than
// any limit the tests set.
SparseTileField
limitWindField(double velocityScale = 1.)
{
    SparseTileField field = limitRingField(velocityScale);
    field.setVelocityBackground(SparseTileVec3f { 0.25f, -0.15f, 0.2f });
    fillVelocity(field, [](double x, double y, double z) {
        const SparseTileVec3d ring = limitRingVelocity(x, y, z);
        return SparseTileVec3d { ring[0] + 0.8, ring[1] - 0.5, ring[2] + 0.6 };
    });

    return field;
}

PyroStepSettings
limitRingSettings()
{
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { 1.6, 1.6, 1.6 };
    s.bounds.center = { 0., 0., 0. };
    s.maxSubsteps = 1;

    return s;
}

SparseTileField
solveLimitRing(int frames,
               const std::vector<PyroMicrosolverStepConstPtr>& steps)
{
    PyroStepHooks hooks;
    if (!steps.empty()) {
        hooks.makeMicrosolvers = [steps](const SparseTileField&, const PyroSubstep&) {
            return steps;
        };
    }
    const PyroStepSettings settings = limitRingSettings();
    PyroStepper stepper(limitRingField());
    std::string error;
    for (int frame = 1; frame <= frames; ++frame) {
        EXPECT_EQ(PyroStepResult::eOk, stepper.step(frame, settings, hooks, NULL, &error)) << error;
    }
    EXPECT_TRUE(stepper.syncHost(&error)) << error;

    return stepper.field();
}

// The sum of the squared differences of neighbouring density voxels along x.
double
edgeContrast(const SparseTileField& field)
{
    const int density = field.scalarFieldIndex(kPyroDensityField);
    EXPECT_GE(density, 0);
    if (density < 0) {
        return 0.;
    }
    double sum = 0.;
    for (int i = -kHalf; i < kHalf - 1; ++i) {
        for (int j = -kHalf; j < kHalf; ++j) {
            for (int k = -kHalf; k < kHalf; ++k) {
                const double d = (double)field.scalarValue(density, i + 1, j, k) - (double)field.scalarValue(density, i, j, k);
                sum += d * d;
            }
        }
    }

    return sum;
}

PyroSubstep
limitSubstep()
{
    PyroSubstep sub;
    sub.frame = 3;
    sub.fraction = 1.;
    sub.index = 0;
    sub.dt = 1. / 24.;

    return sub;
}

bool
sameFloats(const float* a,
           const float* b,
           std::size_t count)
{
    return std::memcmp(a, b, count * sizeof(float)) == 0;
}

bool
sameVelocities(const SparseTileField& a,
               const SparseTileField& b)
{
    if (a.velocityTileCount() != b.velocityTileCount()) {
        return false;
    }
    const std::size_t faces = a.velocityTileCount() * kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        if (!sameFloats(a.velocityData(axis), b.velocityData(axis), faces)) {
            return false;
        }
    }

    return true;
}

// Empty when @p a and @p b hold equal values, else the first differing count and the largest
// difference. Compares values, not bits: a zero weight turns -0 into +0, which is no change.
std::string
valueDifference(const char* what,
                const float* a,
                const float* b,
                std::size_t count)
{
    std::size_t differing = 0;
    double worst = 0.;
    for (std::size_t i = 0; i < count; ++i) {
        if (!(a[i] == b[i])) {
            ++differing;
            const double d = std::fabs((double)a[i] - (double)b[i]);
            worst = std::isnan(d) ? d : std::max(worst, d);
        }
    }
    if (differing == 0) {
        return std::string();
    }

    return std::string(what) + ": " + std::to_string(differing) + " of " + std::to_string(count) + " values differ, max difference " + std::to_string(worst);
}

std::string
velocityValueDifference(const SparseTileField& a,
                        const SparseTileField& b)
{
    if (a.velocityTileCount() != b.velocityTileCount()) {
        return "velocity tile count " + std::to_string(a.velocityTileCount()) + " became " + std::to_string(b.velocityTileCount());
    }
    const std::size_t faces = a.velocityTileCount() * kSparseTileVoxels;
    const char* names[3] = { "velocity x", "velocity y", "velocity z" };
    std::string out;
    for (int axis = 0; axis < 3; ++axis) {
        const std::string d = valueDifference(names[axis], a.velocityData(axis), b.velocityData(axis), faces);
        out += (out.empty() || d.empty()) ? d : "; " + d;
    }

    return out;
}

// The largest speed at a velocity voxel centre, averaging the two faces of each axis.
double
maxCentreSpeed(const SparseTileField& field)
{
    double worst = 0.;
    for (int i = -kHalf; i < kHalf; ++i) {
        for (int j = -kHalf; j < kHalf; ++j) {
            for (int k = -kHalf; k < kHalf; ++k) {
                const double cx = 0.5 * ((double)field.velocityValue(0, i, j, k) + (double)field.velocityValue(0, i + 1, j, k));
                const double cy = 0.5 * ((double)field.velocityValue(1, i, j, k) + (double)field.velocityValue(1, i, j + 1, k));
                const double cz = 0.5 * ((double)field.velocityValue(2, i, j, k) + (double)field.velocityValue(2, i, j, k + 1));
                worst = std::max(worst, std::sqrt(cx * cx + cy * cy + cz * cz));
            }
        }
    }

    return worst;
}

double
worstRelativeDifference(const float* a,
                        const float* b,
                        std::size_t count)
{
    double worst = 0.;
    for (std::size_t at = 0; at < count; ++at) {
        const double ref = std::max({ std::abs((double)a[at]), std::abs((double)b[at]), 1e-3 });
        worst = std::max(worst, std::abs((double)a[at] - (double)b[at]) / ref);
    }

    return worst;
}

std::vector<float>
squaredRamp()
{
    std::vector<float> ramp(kPyroControlRampSamples);
    for (int i = 0; i < kPyroControlRampSamples; ++i) {
        const float t = (float)i / (float)(kPyroControlRampSamples - 1);
        ramp[static_cast<std::size_t>(i)] = t * t;
    }

    return ramp;
}

// Explicit six-neighbour diffusion of Cd to variance radius^2, a voxel outside the block reading
// as itself, then the unsharp step.
std::vector<float>
explicitColorSharpen(const std::vector<float>& rgb,
                     int n,
                     double voxelSize,
                     double amount,
                     double radius,
                     double dt)
{
    const double variance = radius * radius;
    const double h2 = voxelSize * voxelSize;
    const int passes = static_cast<int>(std::max(1., std::ceil(3. * variance / h2)));
    const float beta = static_cast<float>(variance / (2. * passes * h2));
    const auto index = [n](int x,
                           int y,
                           int z) {
        return ((static_cast<std::size_t>(x) * n + static_cast<std::size_t>(y)) * n + static_cast<std::size_t>(z)) * 3;
    };
    std::vector<float> src = rgb;
    std::vector<float> dst(rgb.size());
    for (int pass = 0; pass < passes; ++pass) {
        for (int x = 0; x < n; ++x) {
            for (int y = 0; y < n; ++y) {
                for (int z = 0; z < n; ++z) {
                    const std::size_t self = index(x, y, z);
                    for (std::size_t c = 0; c < 3; ++c) {
                        const float v = src[self + c];
                        float sum = 0.f;
                        for (int a = 0; a < 3; ++a) {
                            for (int side = -1; side <= 1; side += 2) {
                                int q[3] = { x, y, z };
                                q[a] += side;
                                const bool inside = (q[a] >= 0) && (q[a] < n);
                                sum += (inside ? src[index(q[0], q[1], q[2]) + c] : v) - v;
                            }
                        }
                        dst[self + c] = v + beta * sum;
                    }
                }
            }
        }
        std::swap(src, dst);
    }
    const float rate = static_cast<float>(amount * dt);
    std::vector<float> out = rgb;
    for (std::size_t at = 0; at < out.size(); ++at) {
        out[at] = out[at] + rate * (rgb[at] - src[at]);
    }

    return out;
}

class PyroLimitNodesTest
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

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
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

    static void expectLabels(const NodePtr& node,
                             const std::vector<std::pair<const char*, const char*>>& knobs)
    {
        for (const auto& k : knobs) {
            const KnobIPtr knob = node->getKnobByName(k.first);
            ASSERT_TRUE(knob != NULL) << k.first;
            EXPECT_EQ(std::string(k.second), knob->getLabel()) << k.first;
        }
    }

    std::vector<NodePtr> _nodes;
};

} // namespace

TEST_F(PyroLimitNodesTest, SharpenKnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSHARPEN);
    ASSERT_TRUE(node != NULL);
    expectLabels(node, {
                           { kPyroSharpenParamFields, "Fields" },
                           { kPyroSharpenParamAmount, "Amount" },
                           { kPyroSharpenParamRadius, "Radius" },
                           { kPyroSharpenParamThreshold, "Threshold" },
                           { kPyroSharpenParamColorThreshold, "Color Threshold" },
                           { kPyroSharpenParamUseControlField, "Use Control Field" },
                           { kPyroSharpenParamControlField, "Control Field" },
                           { kPyroSharpenParamControlRange, "Control Range" },
                           { kPyroSharpenParamComputeControlRange, "Compute Control Range" },
                           { kPyroSharpenParamRemapControlField, "Remap Control Field" },
                           { kPyroSharpenParamControlRamp, "Control Ramp" },
                       });
    KnobStringPtr fields = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSharpenParamFields));
    ASSERT_TRUE(fields != NULL);
    EXPECT_EQ(std::string("density vel"), fields->getValue());
    EXPECT_EQ(1., doubleOf(node, kPyroSharpenParamAmount));
    EXPECT_EQ(0.1, doubleOf(node, kPyroSharpenParamRadius));
    EXPECT_EQ(0., doubleOf(node, kPyroSharpenParamThreshold));
    EXPECT_EQ(0., doubleOf(node, kPyroSharpenParamColorThreshold));
    EXPECT_EQ(0., doubleOf(node, kPyroSharpenParamControlRange, 0));
    EXPECT_EQ(1., doubleOf(node, kPyroSharpenParamControlRange, 1));

    EXPECT_FALSE(node->getKnobByName(kPyroSharpenParamControlRange)->isEnabled(0));
    setBool(node, kPyroSharpenParamUseControlField, true);
    EXPECT_TRUE(node->getKnobByName(kPyroSharpenParamControlRange)->isEnabled(0));
    EXPECT_FALSE(node->getKnobByName(kPyroSharpenParamControlRamp)->isEnabled(0));
    setBool(node, kPyroSharpenParamRemapControlField, true);
    EXPECT_TRUE(node->getKnobByName(kPyroSharpenParamControlRamp)->isEnabled(0));
}

TEST_F(PyroLimitNodesTest, SpeedLimitKnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSPEEDLIMIT);
    ASSERT_TRUE(node != NULL);
    expectLabels(node, {
                           { kPyroSpeedLimitParamMaxSpeed, "Max Speed" },
                           { kPyroSpeedLimitParamMode, "Mode" },
                           { kPyroSpeedLimitParamUseControlField, "Use Control Field" },
                           { kPyroSpeedLimitParamControlField, "Control Field" },
                           { kPyroSpeedLimitParamControlRange, "Control Range" },
                           { kPyroSpeedLimitParamComputeControlRange, "Compute Control Range" },
                           { kPyroSpeedLimitParamRemapControlField, "Remap Control Field" },
                           { kPyroSpeedLimitParamControlRamp, "Control Ramp" },
                       });
    EXPECT_EQ(5., doubleOf(node, kPyroSpeedLimitParamMaxSpeed));
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kPyroSpeedLimitParamMode));
    ASSERT_TRUE(mode != NULL);
    EXPECT_EQ((int)PyroSpeedLimitMode::eClamp, mode->getValue());

    EXPECT_FALSE(node->getKnobByName(kPyroSpeedLimitParamControlField)->isEnabled(0));
    setBool(node, kPyroSpeedLimitParamUseControlField, true);
    EXPECT_TRUE(node->getKnobByName(kPyroSpeedLimitParamControlField)->isEnabled(0));
}

TEST(PyroSharpen, NeitherStepStartsMotion)
{
    EXPECT_FALSE(PyroSharpenStep(PyroSharpenSettings()).startsMotion());
    EXPECT_FALSE(PyroSpeedLimitStep(PyroSpeedLimitSettings()).startsMotion());
    EXPECT_TRUE(PyroSharpenStep(PyroSharpenSettings()).writesVelocity());
    PyroSharpenSettings density;
    density.fields = { kPyroDensityField };
    EXPECT_FALSE(PyroSharpenStep(density).writesVelocity());
}

TEST(PyroSharpen, SharpeningKeepsMoreDensityContrastOverTwelveFrames)
{
    PyroSharpenSettings s;
    s.fields = { kPyroDensityField };
    s.amount = 2.;
    s.radius = 0.1;
    const double start = edgeContrast(limitRingField());
    const SparseTileField plain = solveLimitRing(12, {});
    const SparseTileField sharpened = solveLimitRing(12, { std::make_shared<PyroSharpenStep>(s) });
    const double without = edgeContrast(plain);
    const double with = edgeContrast(sharpened);
    EXPECT_GT(start, 0.);
    EXPECT_GT(with, without * 1.01);
}

TEST(PyroSharpen, AZeroAmountIsBitIdenticalToNoStep)
{
    PyroSharpenSettings s;
    s.amount = 0.;
    SparseTileField field = limitRingField();
    const SparseTileField before = field;
    PyroSharpenStep(s).applyCpu(field, limitSubstep());
    EXPECT_TRUE(sameVelocities(before, field));
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    EXPECT_TRUE(sameFloats(before.scalarData(density), field.scalarData(density), field.tileCount() * kSparseTileVoxels));
}

// A velocity whose x component is a wave along x: away from the edges of the active tiles, a
// gaussian on the velocity lattice scales it by its response R at that wave, so every face gains
// 1 + amount * dt * (1 - R). A blur measured in scalar voxels at scale 2 would gain three times as much.
TEST(PyroSharpen, VelocityIsSharpenedOnItsFaces)
{
    const double wave = 2. * M_PI / 0.4;
    for (const double scale : { 1., 2. }) {
        SparseTileField field = pyroMakeField(kLimitVoxel, scale);
        field.setActiveTiles(tileBox(-2, 2));
        fillVelocity(field, [wave](double x, double /*y*/, double /*z*/) {
            return SparseTileVec3d { std::cos(wave * x), 0., 0. };
        });
        const SparseTileField before = field;
        PyroSharpenSettings s;
        s.fields = { kPyroSharpenVelocityField };
        s.amount = 4.;
        s.radius = 0.05;
        PyroSharpenStep(s).applyCpu(field, limitSubstep());

        const double h = field.velocityVoxelSize();
        ASSERT_DOUBLE_EQ(kLimitVoxel * scale, h);
        const std::vector<float> weights = sparseTileFilterWeights(SparseTileFilterKernel::eGaussian, 3. * s.radius / h);
        const int taps = static_cast<int>(weights.size() / 2);
        double response = 0.;
        for (int t = -taps; t <= taps; ++t) {
            response += (double)weights[static_cast<std::size_t>(t + taps)] * std::cos(wave * t * h);
        }
        const double gain = 1. + (double)static_cast<float>(s.amount * limitSubstep().dt) * (1. - response);
        EXPECT_GT(gain, 1.02) << scale;

        const int reach = static_cast<int>(std::lround(kHalf / scale)) - 6;
        int checked = 0;
        for (int i = -reach; i < reach; ++i) {
            const double was = before.velocityValue(0, i, 0, 0);
            if (std::abs(was) < 0.2) {
                continue;
            }
            ++checked;
            EXPECT_NEAR(gain, (double)field.velocityValue(0, i, 0, 0) / was, 1e-5) << scale << " face " << i;
            EXPECT_EQ(0.f, field.velocityValue(1, i, 0, 0));
            EXPECT_EQ(0.f, field.velocityValue(2, i, 0, 0));
        }
        EXPECT_GT(checked, 0) << scale;
    }
}

TEST(PyroSharpen, AZeroThresholdSharpensEverywhereAndAHigherOneLess)
{
    const auto changed = [](double threshold) {
        PyroSharpenSettings s;
        s.fields = { kPyroDensityField };
        s.amount = 3.;
        s.threshold = threshold;
        SparseTileField field = limitRingField();
        const SparseTileField before = field;
        PyroSharpenStep(s).applyCpu(field, limitSubstep());
        const int density = field.scalarFieldIndex(kPyroDensityField);
        std::size_t count = 0;
        for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
            count += (before.scalarData(density)[at] != field.scalarData(density)[at]) ? 1 : 0;
        }

        return std::make_pair(count, field.tileCount() * kSparseTileVoxels);
    };
    const std::pair<std::size_t, std::size_t> all = changed(0.);
    const std::pair<std::size_t, std::size_t> some = changed(0.005);
    EXPECT_GT(all.first, all.second * 9 / 10);
    EXPECT_LT(some.first, all.first);
    EXPECT_GT(some.first, 0u);
}

TEST(PyroSharpen, ColorSharpeningMatchesTheSolversExplicitDiffusion)
{
    const double voxel = 0.02;
    const int tiles = 3;
    const int n = 2 * tiles * kSparseTileDim;
    SparseTileField field = pyroMakeField(voxel, 1.);
    field.setActiveTiles(tileBox(-tiles, tiles));
    const int cd = field.addVectorField("Cd", SparseTileVec3f { 0.f, 0.f, 0.f });
    std::vector<float> rgb(static_cast<std::size_t>(n) * n * n * 3);
    const double sigma = 0.06;
    for (int x = 0; x < n; ++x) {
        for (int y = 0; y < n; ++y) {
            for (int z = 0; z < n; ++z) {
                const double px = (x - n / 2) * voxel;
                const double py = (y - n / 2) * voxel;
                const double pz = (z - n / 2) * voxel;
                const float g = static_cast<float>(std::exp(-(px * px + py * py + pz * pz) / (2. * sigma * sigma)));
                const SparseTileVec3f c = { g, 0.5f * g, 0.25f * g };
                const std::size_t at = ((static_cast<std::size_t>(x) * n + static_cast<std::size_t>(y)) * n + static_cast<std::size_t>(z)) * 3;
                rgb[at] = c[0];
                rgb[at + 1] = c[1];
                rgb[at + 2] = c[2];
                (void)field.setVectorValue(cd, x - n / 2, y - n / 2, z - n / 2, c);
            }
        }
    }
    const double amount = 3.;
    const double radius = 0.1;
    const double dt = 1. / 24.;
    const std::vector<float> expected = explicitColorSharpen(rgb, n, voxel, amount, radius, dt);

    PyroSharpenSettings s;
    s.fields = { "Cd" };
    s.amount = amount;
    s.radius = radius;
    pyroApplySharpen(field, dt, s);

    double error2 = 0.;
    double change2 = 0.;
    for (int x = 0; x < n; ++x) {
        for (int y = 0; y < n; ++y) {
            for (int z = 0; z < n; ++z) {
                const std::size_t at = ((static_cast<std::size_t>(x) * n + static_cast<std::size_t>(y)) * n + static_cast<std::size_t>(z)) * 3;
                const SparseTileVec3f got = field.vectorValue(cd, x - n / 2, y - n / 2, z - n / 2);
                for (std::size_t c = 0; c < 3; ++c) {
                    const double want = (double)expected[at + c] - (double)rgb[at + c];
                    const double have = (double)got[c] - (double)rgb[at + c];
                    error2 += (have - want) * (have - want);
                    change2 += want * want;
                }
            }
        }
    }
    ASSERT_GT(change2, 0.);
    EXPECT_LT(std::sqrt(error2 / change2), 0.05);
}

TEST(PyroSharpen, MissingFieldsAndControlFieldsAreNoted)
{
    PyroSharpenSettings s;
    s.fields = { kPyroDensityField, "nothing" };
    s.control.use = true;
    s.control.field = "absent";
    const SparseTileField field = limitRingField();
    const std::string note = PyroSharpenStep(s).note(field);
    EXPECT_NE(std::string::npos, note.find("nothing")) << note;
    EXPECT_NE(std::string::npos, note.find("absent")) << note;
    EXPECT_TRUE(PyroSharpenStep(PyroSharpenSettings()).note(field).empty());
}

TEST(PyroSharpen, AControlFieldAtZeroLeavesTheFieldsAlone)
{
    PyroSharpenSettings s;
    s.amount = 3.;
    s.control.use = true;
    s.control.field = "mask";
    SparseTileField field = limitRingField();
    ASSERT_GE(field.addScalarField("mask", 0.f), 0);
    const SparseTileField before = field;
    PyroSharpenStep(s).applyCpu(field, limitSubstep());
    EXPECT_EQ(std::string(), velocityValueDifference(before, field));
    ASSERT_EQ(before.tileCount(), field.tileCount());
    const int density = field.scalarFieldIndex(kPyroDensityField);
    EXPECT_EQ(std::string(),
              valueDifference(kPyroDensityField, before.scalarData(density), field.scalarData(density), field.tileCount() * kSparseTileVoxels));
}

TEST(PyroSpeedLimit, NoCentreIsFasterThanTheLimitAfterTheStep)
{
    for (const PyroSpeedLimitMode mode : { PyroSpeedLimitMode::eClamp, PyroSpeedLimitMode::eSoft }) {
        SparseTileField field = limitRingField();
        const double start = maxCentreSpeed(field);
        PyroSpeedLimitSettings s;
        s.maxSpeed = 0.4;
        s.mode = mode;
        ASSERT_GT(start, s.maxSpeed);
        PyroSpeedLimitStep(s).applyCpu(field, limitSubstep());
        const double after = maxCentreSpeed(field);
        EXPECT_LE(after, s.maxSpeed * (1. + 1e-5)) << (int)mode;
        EXPECT_GT(after, 0.5 * s.maxSpeed) << (int)mode;
    }
}

// Fast flow crossing the edge of the active tiles into a background wind: the centres there read
// the wind on their upper faces, which the step cannot scale.
TEST(PyroSpeedLimit, NoCentreIsFasterThanTheLimitWhereTheFlowMeetsTheBackground)
{
    for (const PyroSpeedLimitMode mode : { PyroSpeedLimitMode::eClamp, PyroSpeedLimitMode::eSoft }) {
        SparseTileField field = limitWindField();
        PyroSpeedLimitSettings s;
        s.maxSpeed = 0.4;
        s.mode = mode;
        ASSERT_GT(maxCentreSpeed(field), s.maxSpeed);
        PyroSpeedLimitStep(s).applyCpu(field, limitSubstep());
        EXPECT_LE(maxCentreSpeed(field), s.maxSpeed * (1. + 1e-5)) << (int)mode;
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT_NE(0.f, field.velocityValue(axis, kHalf - 1, kHalf - 1, kHalf - 1)) << (int)mode << " axis " << axis;
        }
    }
}

// A uniform velocity of 0.4 L is under the soft knee, and one of 0.75 L eases to
// L / 2 + r * x / (r + x) with r = L / 2 and x = L / 4, which is 2 L / 3. Clamp leaves both alone.
TEST(PyroSpeedLimit, SoftModeEasesFromHalfTheLimit)
{
    const double limit = 0.4;
    const auto limited = [limit](PyroSpeedLimitMode mode, double speed) {
        SparseTileField field = limitRingField();
        fillVelocity(field, [speed](double, double, double) {
            return SparseTileVec3d { speed, 0., 0. };
        });
        const SparseTileField before = field;
        PyroSpeedLimitSettings s;
        s.maxSpeed = limit;
        s.mode = mode;
        PyroSpeedLimitStep(s).applyCpu(field, limitSubstep());

        return std::make_pair(before, field);
    };
    for (const double speed : { 0.4 * limit, 0.75 * limit }) {
        const std::pair<SparseTileField, SparseTileField> clamp = limited(PyroSpeedLimitMode::eClamp, speed);
        EXPECT_TRUE(sameVelocities(clamp.first, clamp.second)) << speed;
    }
    const std::pair<SparseTileField, SparseTileField> under = limited(PyroSpeedLimitMode::eSoft, 0.4 * limit);
    EXPECT_TRUE(sameVelocities(under.first, under.second));

    const std::pair<SparseTileField, SparseTileField> over = limited(PyroSpeedLimitMode::eSoft, 0.75 * limit);
    const double eased = 2. * limit / 3.;
    // The upper centres read a still background, so they are under the knee, and the faces they
    // share take the factor of the centre below.
    for (int i = -kHalf; i < kHalf; ++i) {
        for (int j = -kHalf; j < kHalf; j += 5) {
            for (int k = -kHalf; k < kHalf; k += 5) {
                EXPECT_NEAR(eased, over.second.velocityValue(0, i, j, k), 1e-5 * eased) << i << " " << j << " " << k;
            }
        }
    }
    EXPECT_NEAR(eased, maxCentreSpeed(over.second), 1e-5 * eased);
}

TEST(PyroSpeedLimit, ALimitAboveTheMaximumIsBitIdentical)
{
    for (const PyroSpeedLimitMode mode : { PyroSpeedLimitMode::eClamp, PyroSpeedLimitMode::eSoft }) {
        SparseTileField field = limitRingField();
        const SparseTileField before = field;
        PyroSpeedLimitSettings s;
        s.maxSpeed = 100.;
        s.mode = mode;
        PyroSpeedLimitStep(s).applyCpu(field, limitSubstep());
        EXPECT_TRUE(sameVelocities(before, field)) << (int)mode;
    }
}

TEST(PyroSpeedLimit, AMissingControlFieldIsNotedAndAZeroOneLeavesTheVelocityAlone)
{
    PyroSpeedLimitSettings s;
    s.maxSpeed = 0.2;
    s.control.use = true;
    s.control.field = "absent";
    SparseTileField field = limitRingField();
    const std::string note = PyroSpeedLimitStep(s).note(field);
    EXPECT_NE(std::string::npos, note.find("absent")) << note;
    EXPECT_TRUE(PyroSpeedLimitStep(PyroSpeedLimitSettings()).note(field).empty());

    s.control.field = "mask";
    ASSERT_GE(field.addScalarField("mask", 0.f), 0);
    const SparseTileField before = field;
    PyroSpeedLimitStep(s).applyCpu(field, limitSubstep());
    EXPECT_TRUE(sameVelocities(before, field));
}

TEST(PyroSpeedLimit, ANegativeLimitIsRefused)
{
    PyroSpeedLimitSettings s;
    s.maxSpeed = -1.;
    EXPECT_THROW(PyroSpeedLimitStep step(s), std::invalid_argument);
}

class PyroLimitGpuTest
    : public ::testing::TestWithParam<int> {
};

#ifdef NATRON_HAVE_GPU
namespace {

// Runs @p step on the CPU and the GPU from the same field and compares every field it may write.
void
expectGpuMatchesCpu(GpuParityRuntime& rt,
                    const PyroMicrosolverStepConstPtr& step,
                    SparseTileField cpu)
{
    std::vector<PyroMicrosolverStepConstPtr> steps;
    steps.push_back(step);
    pyroAddMicrosolverFields(cpu, steps);
    SparseTileField gpu = cpu;
    const SparseTileField before = cpu;
    const PyroSubstep sub = limitSubstep();
    step->applyCpu(cpu, sub);

    std::string why;
    EXPECT_TRUE(step->gpuRuns(&why)) << why;
    gpu::GpuRuntime& vk = rt.runtime();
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
    ASSERT_EQ(cpu.tileCount(), gpu.tileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        EXPECT_LT(worstRelativeDifference(cpu.velocityData(a), gpu.velocityData(a), faces), 1e-5) << "axis " << a;
        changed += sameFloats(before.velocityData(a), cpu.velocityData(a), faces) ? 0 : 1;
    }
    for (int f = 0; f < cpu.scalarFieldCount(); ++f) {
        EXPECT_LT(worstRelativeDifference(cpu.scalarData(f), gpu.scalarData(f), voxels), 1e-5) << cpu.scalarFieldName(f);
        changed += sameFloats(before.scalarData(f), cpu.scalarData(f), voxels) ? 0 : 1;
    }
    for (int f = 0; f < cpu.vectorFieldCount(); ++f) {
        EXPECT_LT(worstRelativeDifference(cpu.vectorData(f), gpu.vectorData(f), voxels * 3), 1e-5) << cpu.vectorFieldName(f);
        changed += sameFloats(before.vectorData(f), cpu.vectorData(f), voxels * 3) ? 0 : 1;
    }
    EXPECT_GT(changed, 0);
}

} // namespace
#endif

TEST_P(PyroLimitGpuTest, SharpenGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const int c = GetParam();
    PyroSharpenSettings s;
    s.amount = 3.;
    s.threshold = 0.002;
    if (c >= 1) {
        s.fields = { kPyroDensityField, "Cd", kPyroSharpenVelocityField };
        s.colorThreshold = 0.004;
        s.control.use = true;
        s.control.field = kPyroDensityField;
        s.control.remap.range = { 0.2, 0.9 };
        s.control.remap.remap = true;
        s.control.remap.ramp = squaredRamp();
    }
    expectGpuMatchesCpu(*rt, std::make_shared<PyroSharpenStep>(s), limitRingField((c == 2) ? 2. : 1., c >= 1));
#endif
}

TEST_P(PyroLimitGpuTest, SpeedLimitGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const int c = GetParam();
    PyroSpeedLimitSettings s;
    s.maxSpeed = 0.4;
    s.mode = (c == 0) ? PyroSpeedLimitMode::eClamp : PyroSpeedLimitMode::eSoft;
    if (c >= 1) {
        s.control.use = true;
        s.control.field = kPyroDensityField;
        s.control.remap.range = { 0.2, 0.9 };
        s.control.remap.remap = true;
        s.control.remap.ramp = squaredRamp();
    }
    const double scale = (c == 2) ? 2. : 1.;
    expectGpuMatchesCpu(*rt, std::make_shared<PyroSpeedLimitStep>(s), (c == 0) ? limitRingField(scale) : limitWindField(scale));
#endif
}

// Case 0 has no control field, case 1 a remapped one and, for sharpening, Cd, case 2 the same on a
// velocity lattice twice as coarse. The speed limit's cases 1 and 2 run in a background wind.
INSTANTIATE_TEST_CASE_P(Cases, PyroLimitGpuTest, ::testing::Range(0, 3));

NATRON_NAMESPACE_EXIT
