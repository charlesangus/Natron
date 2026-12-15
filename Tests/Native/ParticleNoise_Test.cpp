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

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"
#include "Engine/Nodes/Particles/ParticleNoise.h"
#include "Engine/Nodes/Particles/ParticleNoiseField.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<double, 3> Vec3;

const double kStartFrame = 1.;

void
cloud(GeoDetailBuilder& b,
      const std::vector<Vec3>& positions,
      const std::vector<Vec3>& velocities,
      const std::vector<double>& masses = std::vector<double>())
{
    const GeoOffset first = b.appendPoints((GeoIndex)positions.size());
    GeoAttributeDesc vDesc { kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector, false };
    GeoAttribute& v = b.addAttribute(eGeoAttribClassPoint, vDesc);

    for (std::size_t i = 0; i < positions.size(); ++i) {
        const GeoOffset p = first + (GeoOffset)i;
        b.setPointPosition(p, positions[i][0], positions[i][1], positions[i][2]);
        for (int c = 0; c < 3; ++c) {
            v.set<float>((std::size_t)p, (float)velocities[i][(std::size_t)c], c);
        }
    }
    if (!masses.empty()) {
        GeoAttributeDesc mDesc { kGeoParticleAttrMass, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
        GeoAttribute& m = b.addAttribute(eGeoAttribClassPoint, mDesc);
        for (std::size_t i = 0; i < masses.size(); ++i) {
            m.set<float>((std::size_t)(first + (GeoOffset)i), (float)masses[i]);
        }
    }
}

void
addScalar(GeoDetailBuilder& b,
          const char* name,
          const std::vector<double>& values)
{
    GeoAttributeDesc desc { name, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPoint, desc);

    for (std::size_t i = 0; i < values.size(); ++i) {
        a.set<float>(i, (float)values[i]);
    }
}

std::vector<Vec3>
vectors(const GeoDetail& detail,
        const char* name)
{
    std::vector<Vec3> out;
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        Vec3 value = { 0., 0., 0. };
        for (int c = 0; a && c < 3; ++c) {
            value[(std::size_t)c] = a->get<float>(std::size_t(offset), c);
        }
        out.push_back(value);
    });

    return out;
}

std::vector<Vec3>
positions(const GeoDetail& detail)
{
    std::vector<Vec3> out;
    const GeoAttribute& p = detail.position();

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        Vec3 value;
        for (int c = 0; c < 3; ++c) {
            value[(std::size_t)c] = p.get<float>(std::size_t(offset), c);
        }
        out.push_back(value);
    });

    return out;
}

double
length(const Vec3& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return length({ a[0] - b[0], a[1] - b[1], a[2] - b[2] });
}

void
expectVec(const Vec3& expected,
          const Vec3& actual,
          double tolerance,
          const std::string& what)
{
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(expected[c], actual[c], tolerance) << what << " component " << c;
    }
}

Vec3
toVec(const std::array<float, 3>& v)
{
    return { (double)v[0], (double)v[1], (double)v[2] };
}

bool
finite(const std::array<float, 3>& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// count positions spread over [-extent, extent]^3 by a fixed sequence.
std::vector<Vec3>
scattered(int count,
          double extent)
{
    std::vector<Vec3> out;
    std::uint32_t state = 12345u;

    for (int i = 0; i < count; ++i) {
        Vec3 p;
        for (std::size_t c = 0; c < 3; ++c) {
            state = state * 1664525u + 1013904223u;
            p[c] = extent * (2. * (double)(state >> 8) / (double)(1u << 24) - 1.);
        }
        out.push_back(p);
    }

    return out;
}

Vec3
field(const ParticleNoiseFieldParams& params,
      const Vec3& p)
{
    return toVec(particleNoiseField(params, p));
}

// Noise channel c at world position p: the potential the field differentiates.
double
potential(const ParticleNoiseFieldParams& params,
          int channel,
          const Vec3& p)
{
    NoiseCore::NoiseParams n = params.noise;
    n.seed += (std::uint32_t)channel * kGeoAttribNoiseStreamStride;
    float q[3];
    for (std::size_t i = 0; i < 3; ++i) {
        q[i] = (float)(p[i] * params.frequency[i] + params.offset[i]);
    }

    return NoiseCore::noise4(n, params.ranks, noise4d::coordFromFloats(q[0], q[1], q[2], params.w));
}

// d potential(channel) / d p[axis] in world units, by central differences of step h.
double
worldDerivative(const ParticleNoiseFieldParams& params,
                int channel,
                int axis,
                const Vec3& p,
                double h)
{
    Vec3 hi = p;
    Vec3 lo = p;
    hi[(std::size_t)axis] += h;
    lo[(std::size_t)axis] -= h;

    return (potential(params, channel, hi) - potential(params, channel, lo)) / (2. * h);
}

double
maxFrequency(const ParticleNoiseFieldParams& params)
{
    const double inPlane = std::max(std::fabs(params.frequency[0]), std::fabs(params.frequency[1]));

    return params.planar ? inPlane : std::max(inPlane, std::fabs(params.frequency[2]));
}

// A single smooth octave, so a finer world-space difference agrees with the field's own.
ParticleNoiseFieldParams
smoothParams(ParticleNoiseFieldEnum which)
{
    ParticleNoiseFieldParams params;
    params.field = which;
    params.noise.fractal = NoiseCore::kNoiseFractalNone;
    params.frequency = { 2., 1., 0.5 };
    params.offset = { 0.3, -1.2, 4.5 };
    params.w = 0.8f;

    return params;
}

// ParticleNoise's force on particles of mass 1 at rest: amplitude times the field.
std::vector<Vec3>
nodeForce(const std::vector<Vec3>& at,
          const ParticleNoiseParams& params)
{
    GeoDetailBuilder b;
    cloud(b, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }));
    ParticleNoiseParams p = params;
    p.mode = eParticleNoiseModeForce;
    std::string error;

    EXPECT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;

    return vectors(b.detail(), kGeoParticleAttrForce);
}
} // namespace

class ParticleNoiseTest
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

    // The first point of a cube, alone.
    NodePtr onePoint()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr wrangle = add(PLUGINID_NATRON_GEOWRANGLE);

        if (!cube || !wrangle) {
            return NodePtr();
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        connectNodes(cube, wrangle, 0, true);
        setString(wrangle, kGeoWrangleParamSnippet, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
        setChoice(wrangle, kGeoWrangleParamRunOver, 0);

        return wrangle;
    }

    // source -> ParticleSolverBegin -> body -> ParticleSolverEnd, the body a node of pluginID.
    NodePtr particleSolver(const NodePtr& source,
                           const char* pluginID,
                           NodePtr* body)
    {
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        NodePtr force = add(pluginID);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);

        if (!begin || !force || !end) {
            return NodePtr();
        }
        connectNodes(source, begin, 0, true);
        connectNodes(begin, force, 0, true);
        connectNodes(force, end, 0, true);
        if (body) {
            *body = force;
        }

        return end;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    std::vector<Vec3> pullPositions(const NodePtr& node,
                                    double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result ? positions(*result) : std::vector<Vec3>();
    }

    double fps()
    {
        return getApp()->getProjectFrameRate();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleNoiseTest, CurlIsDivergenceFree)
{
    // The outer difference uses the field's own step at frequency 1, so the mixed differences
    // read the same samples and cancel up to the float rounding of the field.
    const double h = kGeoAttribNoiseCurlStep;
    const std::vector<Vec3> centers = scattered(24, 1.5);

    for (int type : { NoiseCore::kNoiseTypePerlin, NoiseCore::kNoiseTypeSimplex }) {
        for (bool planar : { false, true }) {
            ParticleNoiseFieldParams params;
            params.noise.type = type;
            params.noise.octaves = 3;
            params.planar = planar;
            params.w = 0.37f;
            const std::string what = std::string(type == NoiseCore::kNoiseTypePerlin ? "Perlin" : "Simplex") + (planar ? " 2D" : " 3D");
            const std::size_t axes = planar ? 2 : 3;

            double size = 0.;
            std::vector<double> divergences;
            for (const Vec3& c : centers) {
                double divergence = 0.;
                for (std::size_t axis = 0; axis < axes; ++axis) {
                    Vec3 plus = c;
                    Vec3 minus = c;
                    plus[axis] += h;
                    minus[axis] -= h;
                    divergence += (field(params, plus)[axis] - field(params, minus)[axis]) / (2. * h);
                }
                divergences.push_back(divergence);
                size += length(field(params, c));
            }
            size /= (double)centers.size();
            // A field without variation would pass trivially.
            EXPECT_GT(size, 0.1) << what;
            for (std::size_t i = 0; i < centers.size(); ++i) {
                EXPECT_LE(std::fabs(divergences[i]), 1e-3 * size) << what << " center " << i;
            }
        }
    }
}

TEST_F(ParticleNoiseTest, CurlMatchesTheWorldCurlOverMaxFrequency)
{
    const double h = 1e-3;

    for (bool planar : { false, true }) {
        ParticleNoiseFieldParams params = smoothParams(eParticleNoiseFieldCurl);
        params.planar = planar;
        if (planar) {
            // The largest frequency, so normalising by it rather than by the in-plane ones fails.
            params.frequency[2] = 8.;
        }
        const double m = maxFrequency(params);
        for (const Vec3& p : scattered(16, 2.)) {
            Vec3 expected;
            if (planar) {
                expected = { worldDerivative(params, 0, 1, p, h) / m, -worldDerivative(params, 0, 0, p, h) / m, 0. };
            } else {
                double d[3][3];
                for (int c = 0; c < 3; ++c) {
                    for (int a = 0; a < 3; ++a) {
                        d[c][a] = worldDerivative(params, c, a, p, h);
                    }
                }
                expected = { (d[2][1] - d[1][2]) / m, (d[0][2] - d[2][0]) / m, (d[1][0] - d[0][1]) / m };
            }
            expectVec(expected, field(params, p), 0.02 * (1. + length(expected)), planar ? "2D" : "3D");
        }
    }
}

TEST_F(ParticleNoiseTest, GradientMatchesFiniteDifferences)
{
    const double h = 1e-3;

    for (bool planar : { false, true }) {
        ParticleNoiseFieldParams params = smoothParams(eParticleNoiseFieldGradient);
        params.planar = planar;
        if (planar) {
            // The largest frequency, so normalising by it rather than by the in-plane ones fails.
            params.frequency[2] = 8.;
        }
        const double m = maxFrequency(params);
        double size = 0.;
        for (const Vec3& p : scattered(16, 2.)) {
            const Vec3 expected = { worldDerivative(params, 0, 0, p, h) / m,
                                    worldDerivative(params, 0, 1, p, h) / m,
                                    planar ? 0. : worldDerivative(params, 0, 2, p, h) / m };
            const Vec3 actual = field(params, p);
            expectVec(expected, actual, 0.02 * (1. + length(expected)), planar ? "2D" : "3D");
            if (planar) {
                EXPECT_EQ(0., actual[2]);
            }
            size += length(actual);
        }
        EXPECT_GT(size, 0.);
    }
}

TEST_F(ParticleNoiseTest, VectorChannelsAreDecorrelated)
{
    ParticleNoiseFieldParams params;
    params.field = eParticleNoiseFieldVector;
    params.noise.seed = 7u;
    params.frequency = { 1.5, 0.75, 2. };
    params.offset = { 0.25, 0., -3. };
    params.w = 1.25f;

    int differing = 0;
    for (const Vec3& p : scattered(32, 3.)) {
        const std::array<float, 3> v = particleNoiseField(params, p);
        for (int k = 0; k < 3; ++k) {
            EXPECT_EQ((float)potential(params, k, p), v[(std::size_t)k]) << "channel " << k;
        }
        if ((v[0] != v[1]) && (v[1] != v[2]) && (v[0] != v[2])) {
            ++differing;
        }
    }
    EXPECT_EQ(32, differing);

    params.planar = true;
    for (const Vec3& p : scattered(8, 3.)) {
        EXPECT_EQ(0.f, particleNoiseField(params, p)[2]);
    }
}

TEST_F(ParticleNoiseTest, ZeroFrequencyGivesNoNaN)
{
    const std::array<double, 3> frequencies[] = { { 0., 0., 0. }, { 1., 0., 0. }, { 0., 0., 2. } };

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        for (const std::array<double, 3>& frequency : frequencies) {
            for (bool planar : { false, true }) {
                ParticleNoiseFieldParams params;
                params.field = which;
                params.frequency = frequency;
                params.planar = planar;
                for (const Vec3& p : scattered(8, 2.)) {
                    const std::array<float, 3> v = particleNoiseField(params, p);
                    EXPECT_TRUE(finite(v)) << "field " << (int)which;
                    const bool allZero = !(frequency[0] != 0.) && !(frequency[1] != 0.) && (planar || !(frequency[2] != 0.));
                    if (allZero && (which != eParticleNoiseFieldVector)) {
                        expectVec({ 0., 0., 0. }, toVec(v), 0., "zero frequency");
                    }
                    if ((which == eParticleNoiseFieldVector) && !(frequency[0] != 0.) && !(frequency[1] != 0.) && !(frequency[2] != 0.)) {
                        expectVec(toVec(particleNoiseField(params, Vec3 { 0., 0., 0. })), toVec(v), 0., "uniform vector at zero frequency");
                    }
                }
            }
        }
    }
}

TEST_F(ParticleNoiseTest, FieldParamsAreBoundedLikeTheNoiseNode)
{
    ParticleNoiseParams params;
    params.weightedStrength = 5.;
    params.smoothness = -3.;
    params.jitter = 2.;
    params.lacunarity = 1e300;
    params.gain = std::numeric_limits<double>::quiet_NaN();
    const NoiseCore::NoiseParams n = ParticleNoise::fieldParams(params).noise;
    EXPECT_EQ(1.f, n.weightedStrength);
    EXPECT_EQ(0.f, n.smoothness);
    EXPECT_EQ(1.f, n.jitter);
    EXPECT_EQ(NoiseCore::kNoiseMaxFrequency, n.lacunarity);
    EXPECT_EQ(0.5f, n.gain);
}

TEST_F(ParticleNoiseTest, NonFiniteGivesZero)
{
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    // 1e300 is finite as a double but not once rounded to float.
    const Vec3 positionsOut[] = { { nan, 0., 0. }, { 0., inf, 0. }, { 0., 0., -inf }, { 1e300, 0., 0. } };

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        for (bool planar : { false, true }) {
            ParticleNoiseFieldParams params;
            params.field = which;
            params.planar = planar;
            for (const Vec3& p : positionsOut) {
                expectVec({ 0., 0., 0. }, field(params, p), 0., "non-finite position");
            }
            params.frequency = { 1e308, 1., 1. };
            expectVec({ 0., 0., 0. }, field(params, { 10., 0., 0. }), 0., "overflowing frequency");
            params.frequency = { 1., 1., 1. };
            params.offset = { 0., nan, 0. };
            expectVec({ 0., 0., 0. }, field(params, { 0.5, 0.5, 0.5 }), 0., "non-finite offset");
        }
    }
}

TEST_F(ParticleNoiseTest, EveryTypeAndOutputIsFinite)
{
    const std::vector<Vec3> at = scattered(12, 4.);

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        for (int type = NoiseCore::kNoiseTypePerlin; type <= NoiseCore::kNoiseTypeCubic; ++type) {
            for (int output = NoiseCore::kNoiseCellularF1; output <= NoiseCore::kNoiseCellularRankedDiv; ++output) {
                if ((type != NoiseCore::kNoiseTypeCellular) && (output != NoiseCore::kNoiseCellularF1)) {
                    continue;
                }
                for (int metric = NoiseCore::kNoiseMetricEuclidean; metric <= NoiseCore::kNoiseMetricNatural; ++metric) {
                    if ((type != NoiseCore::kNoiseTypeCellular) && (metric != NoiseCore::kNoiseMetricEuclidean)) {
                        continue;
                    }
                    ParticleNoiseFieldParams params;
                    params.field = which;
                    params.noise.type = type;
                    params.noise.cellularOutput = output;
                    params.noise.cellularMetric = metric;
                    params.ranks.index0 = 1;
                    params.ranks.index1 = 3;
                    params.noise.warpType = NoiseCore::kNoiseWarpSimplex;
                    params.noise.warpAmount = 0.5f;
                    for (const Vec3& p : at) {
                        EXPECT_TRUE(finite(particleNoiseField(params, p)))
                            << "field " << (int)which << " type " << type << " output " << output << " metric " << metric;
                    }
                }
            }
        }
    }
}

TEST_F(ParticleNoiseTest, GpuSupportFlagsTheCpuOnlyOptions)
{
    std::string reason = "untouched";
    NoiseCore::NoiseParams noise = NoiseCore::defaultNoiseParams();

    EXPECT_TRUE(particleNoiseGpuSupported(noise, &reason));
    EXPECT_EQ("untouched", reason);
    // Cellular options do not matter to other types.
    noise.cellularMetric = NoiseCore::kNoiseMetricNatural;
    noise.cellularOutput = NoiseCore::kNoiseCellularRankedDiv;
    EXPECT_TRUE(particleNoiseGpuSupported(noise, &reason));

    noise = NoiseCore::defaultNoiseParams();
    noise.type = NoiseCore::kNoiseTypeCubic;
    EXPECT_FALSE(particleNoiseGpuSupported(noise, &reason));
    EXPECT_NE(std::string::npos, reason.find("Cubic")) << reason;

    noise = NoiseCore::defaultNoiseParams();
    noise.type = NoiseCore::kNoiseTypeCellular;
    for (int output = NoiseCore::kNoiseCellularF1; output < NoiseCore::kNoiseCellularRanked; ++output) {
        noise.cellularOutput = output;
        EXPECT_TRUE(particleNoiseGpuSupported(noise, &reason)) << output;
    }
    noise.cellularOutput = NoiseCore::kNoiseCellularF1;
    noise.cellularMetric = NoiseCore::kNoiseMetricNatural;
    EXPECT_FALSE(particleNoiseGpuSupported(noise, &reason));
    EXPECT_NE(std::string::npos, reason.find("Natural")) << reason;

    noise.cellularMetric = NoiseCore::kNoiseMetricEuclidean;
    const char* const labels[] = { "F[Rank 1]", "F[Rank 0] + F[Rank 1]", "F[Rank 1] - F[Rank 0]", "F[Rank 0] * F[Rank 1]", "F[Rank 0] / F[Rank 1]" };
    for (int i = 0; i < 5; ++i) {
        noise.cellularOutput = NoiseCore::kNoiseCellularRanked + i;
        reason.clear();
        EXPECT_FALSE(particleNoiseGpuSupported(noise, &reason)) << labels[i];
        EXPECT_NE(std::string::npos, reason.find(labels[i])) << reason;
    }
    EXPECT_FALSE(particleNoiseGpuSupported(noise, NULL));
}

TEST_F(ParticleNoiseTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLENOISE, 1, "ParticleNoise");
}

TEST_F(ParticleNoiseTest, KnobDefaultsLabelsAndVisibility)
{
    NodePtr node = add(PLUGINID_NATRON_PARTICLENOISE);
    ASSERT_TRUE(node != NULL);

    struct Expected {
        const char* name;
        const char* label;
        int dimension;
        double value;
        bool visible;
    };
    const Expected expected[] = {
        { kParticleNoiseParamMode, "Mode", 0, (double)eParticleNoiseModeForce, true },
        { kParticleNoiseParamBlend, "Blend", 0, 1., false },
        { kParticleNoiseParamField, "Field", 0, (double)eParticleNoiseFieldCurl, true },
        { kParticleNoiseParamAmplitude, "Amplitude", 0, 1., true },
        { kParticleNoiseParamPixelAmplitude, "Pixel Amplitude", 0, 100., true },
        { kParticleNoiseParamFrequency, "Frequency", 2, 1., true },
        { kParticleNoiseParamPixelFrequency, "Pixel Frequency", 1, 0.01, true },
        { kParticleNoiseParamOffset, "Offset", 0, 0., true },
        { kParticleNoiseParamAnimationSpeed, "Animation Speed", 0, 1., true },
        { kParticleNoiseParamType, "Type", 0, (double)NoiseCore::kNoiseTypePerlin, true },
        { kParticleNoiseParamFractal, "Fractal", 0, (double)NoiseCore::kNoiseFractalFBm, true },
        { kParticleNoiseParamOctaves, "Octaves", 0, 3., true },
        { kParticleNoiseParamLacunarity, "Lacunarity", 0, 2., true },
        { kParticleNoiseParamGain, "Gain", 0, 0.5, true },
        { kParticleNoiseParamWeightedStrength, "Weighted Strength", 0, 0., true },
        { kParticleNoiseParamMetric, "Metric", 0, (double)NoiseCore::defaultNoiseParams().cellularMetric, false },
        { kParticleNoiseParamOutput, "Output", 0, (double)NoiseCore::defaultNoiseParams().cellularOutput, false },
        { kParticleNoiseParamRank0, "Rank 0", 0, 0., false },
        { kParticleNoiseParamRank1, "Rank 1", 0, 1., false },
        { kParticleNoiseParamJitter, "Jitter", 0, (double)NoiseCore::defaultNoiseParams().jitter, false },
        { kParticleNoiseParamSmoothness, "Smoothness", 0, (double)NoiseCore::defaultNoiseParams().smoothness, false },
        { kParticleNoiseParamWarpType, "Warp Type", 0, (double)NoiseCore::kNoiseWarpNone, true },
        { kParticleNoiseParamWarpAmount, "Warp Amount", 0, 0.5, false },
        { kParticleNoiseParamWarpFrequency, "Warp Frequency", 0, (double)NoiseCore::defaultNoiseParams().warpFrequency, false },
        { kParticleNoiseParamSeed, "Seed", 0, 0., true },
    };
    for (const Expected& e : expected) {
        KnobIPtr knob = node->getKnobByName(e.name);
        ASSERT_TRUE(knob != NULL) << e.name;
        EXPECT_EQ(std::string(e.label), knob->getLabel()) << e.name;
        EXPECT_EQ(!e.visible, knob->getIsSecret()) << e.name;
        double value = 0.;
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(knob)) {
            value = d->getValue(e.dimension);
        } else if (KnobIntPtr i = std::dynamic_pointer_cast<KnobInt>(knob)) {
            value = (double)i->getValue();
        } else if (KnobChoicePtr c = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            value = (double)c->getValue();
        } else {
            ADD_FAILURE() << e.name << " has an unexpected type";
        }
        EXPECT_NEAR(e.value, value, 1e-6) << e.name;
    }
}

TEST_F(ParticleNoiseTest, ForceAddsScaledField)
{
    const std::vector<Vec3> at = { { 0.1, 0.2, 0.3 }, { -0.4, 0.5, 0.25 }, { 1.5, -0.75, 2. } };
    ParticleNoiseParams params;
    params.time = 0.5;
    const ParticleNoiseFieldParams fieldParams = ParticleNoise::fieldParams(params);

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        ParticleNoiseParams p = params;
        p.field = which;
        p.amplitude = 3.;
        ParticleNoiseFieldParams f = fieldParams;
        f.field = which;
        GeoDetailBuilder b;
        // Mass does not change the force a field gives.
        cloud(b, at, { { 1., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } }, { 2., 1., 0.5 });
        std::string error;
        ASSERT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        ASSERT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
        ASSERT_EQ(at.size(), force.size());
        // The node samples the stored float positions; the derivatives' central differences turn the
        // rounding of 0.1 to float into more than the tolerance once scaled by 6.
        const std::vector<Vec3> stored = positions(b.detail());
        double size = 0.;
        for (std::size_t i = 0; i < at.size(); ++i) {
            const Vec3 value = field(f, stored[i]);
            expectVec({ 6. * value[0], 6. * value[1], 6. * value[2] }, force[i], 1e-5, "force " + std::to_string(i));
            size += length(value);
        }
        EXPECT_GT(size, 0.) << (int)which;
        // The velocity is left alone.
        expectVec({ 1., 0., 0. }, vectors(b.detail(), kGeoParticleAttrVelocity)[0], 0., "velocity");
    }
}

TEST_F(ParticleNoiseTest, VelocityBlendsTowardField)
{
    const std::vector<Vec3> at = { { 0.1, 0.2, 0.3 }, { -0.4, 0.5, 0.25 }, { 1.5, -0.75, 2. } };
    const std::vector<Vec3> v0 = { { 1., 0., 0. }, { 0., -2., 1. }, { 3., 3., -3. } };
    ParticleNoiseParams params;
    params.mode = eParticleNoiseModeVelocity;
    params.amplitude = 2.;
    params.blend = 0.25;
    params.time = 0.75;
    const ParticleNoiseFieldParams f = ParticleNoise::fieldParams(params);
    // Scale 8 clamps the blend at 1; a negative scale clamps it at 0.
    const std::vector<double> scales = { 1., 8., -1. };
    const double weights[] = { 0.25, 1., 0. };

    GeoDetailBuilder b;
    cloud(b, at, v0);
    addScalar(b, "steer", scales);
    ParticleForceCommonParams common;
    common.scaleAttribute = "steer";
    std::string error;
    ASSERT_TRUE(ParticleNoise::apply(b, common, params, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    ASSERT_EQ(at.size(), v.size());
    for (std::size_t i = 0; i < at.size(); ++i) {
        const Vec3 value = field(f, at[i]);
        Vec3 expected;
        for (std::size_t c = 0; c < 3; ++c) {
            expected[c] = v0[i][c] + (2. * value[c] - v0[i][c]) * weights[i];
        }
        expectVec(expected, v[i], 1e-5, "velocity " + std::to_string(i));
    }
}

TEST_F(ParticleNoiseTest, GroupAndScaleAttributeRestrict)
{
    const std::vector<Vec3> at = { { 0.1, 0.2, 0.3 }, { -0.4, 0.5, 0.25 }, { 1.5, -0.75, 2. }, { 0.6, 0.6, -0.6 } };
    ParticleNoiseParams params;
    params.time = 0.25;
    const ParticleNoiseFieldParams f = ParticleNoise::fieldParams(params);

    GeoDetailBuilder b;
    cloud(b, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }));
    addScalar(b, "falloff", { 0.5, 2., 4., 1. });
    ParticleForceCommonParams common;
    common.group = "0 2";
    common.scaleAttribute = "falloff";
    std::string error;
    ASSERT_TRUE(ParticleNoise::apply(b, common, params, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(at.size(), force.size());
    const double scales[] = { 0.5, 0., 4., 0. };
    for (std::size_t i = 0; i < at.size(); ++i) {
        const Vec3 value = field(f, at[i]);
        expectVec({ scales[i] * value[0], scales[i] * value[1], scales[i] * value[2] }, force[i], 1e-5, "point " + std::to_string(i));
    }

    common.enable = false;
    GeoDetailBuilder off;
    cloud(off, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }));
    ASSERT_TRUE(ParticleNoise::apply(off, common, params, NULL, &error)) << error;
    for (const Vec3& value : vectors(off.detail(), kGeoParticleAttrForce)) {
        expectVec({ 0., 0., 0. }, value, 0., "disabled");
    }
}

TEST_F(ParticleNoiseTest, MasslessSkippedInForceMode)
{
    const std::vector<Vec3> at = { { 0.1, 0.2, 0.3 }, { -0.4, 0.5, 0.25 }, { 1.5, -0.75, 2. } };
    const std::vector<double> masses = { 1., 0., -1. };
    ParticleNoiseParams params;
    params.time = 0.5;
    const ParticleNoiseFieldParams f = ParticleNoise::fieldParams(params);
    std::string error;

    {
        GeoDetailBuilder b;
        cloud(b, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }), masses);
        ParticleForceResult result;
        ASSERT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), params, &result, &error)) << error;
        const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
        expectVec(field(f, at[0]), force[0], 1e-5, "mass 1");
        expectVec({ 0., 0., 0. }, force[1], 0., "mass 0");
        expectVec({ 0., 0., 0. }, force[2], 0., "mass -1");
        EXPECT_EQ(2, result.massless);
    }
    {
        GeoDetailBuilder b;
        cloud(b, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }), masses);
        ParticleNoiseParams p = params;
        p.mode = eParticleNoiseModeVelocity;
        ASSERT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
        for (std::size_t i = 0; i < at.size(); ++i) {
            expectVec(field(f, at[i]), v[i], 1e-5, "velocity, mass " + std::to_string(masses[i]));
        }
    }
}

TEST_F(ParticleNoiseTest, AnimatesContinuouslyInTime)
{
    const std::vector<Vec3> at = scattered(32, 2.);

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        ParticleNoiseParams params;
        params.field = which;
        params.time = 1.;
        const std::vector<Vec3> now = nodeForce(at, params);
        params.time = 1. + 1e-4;
        const std::vector<Vec3> soon = nodeForce(at, params);
        params.time = 1.5;
        const std::vector<Vec3> later = nodeForce(at, params);
        params.animationSpeed = 0.;
        const std::vector<Vec3> frozen = nodeForce(at, params);
        params.time = 1.;
        const std::vector<Vec3> frozenNow = nodeForce(at, params);
        ASSERT_EQ(at.size(), now.size());

        double size = 0.;
        double step = 0.;
        double change = 0.;
        for (std::size_t i = 0; i < at.size(); ++i) {
            size += length(now[i]);
            step += distance(now[i], soon[i]);
            change += distance(now[i], later[i]);
            expectVec(frozenNow[i], frozen[i], 0., "Animation Speed 0");
        }
        EXPECT_GT(size, 0.) << (int)which;
        EXPECT_LT(step, 0.01 * size) << (int)which;
        EXPECT_GT(change, 0.1 * size) << (int)which;
    }
}

// A particle from start under ParticleNoise in velocity mode, sampling the field at each of times
// (seconds) and integrating each substep over dt, as a solver body does.
static Vec3
replayNoise(const Vec3& start,
            const ParticleNoiseParams& params,
            const std::vector<double>& times,
            float dt)
{
    GeoDetailBuilder b;
    cloud(b, { start }, { { 0., 0., 0. } });
    std::string error;

    for (double t : times) {
        ParticleNoiseParams p = params;
        p.time = t;
        EXPECT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, dt);
    }

    return positions(b.detail())[0];
}

TEST_F(ParticleNoiseTest, SamplesAtEachSubstepsTime)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const std::vector<Vec3> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(1u, start.size());

    // v is set to the field every substep, so the path depends only on where and when the field
    // is read; a fast animation makes half a frame matter.
    ParticleNoiseParams params;
    params.mode = eParticleNoiseModeVelocity;
    params.amplitude = 4.;
    params.blend = 1.;
    params.animationSpeed = 30.;

    NodePtr noise;
    NodePtr sim = particleSolver(point, PLUGINID_NATRON_PARTICLENOISE, &noise);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 2);
    setChoice(noise, kParticleNoiseParamMode, (int)eParticleNoiseModeVelocity);
    setDouble(noise, kParticleNoiseParamAmplitude, params.amplitude);
    setDouble(noise, kParticleNoiseParamBlend, params.blend);
    setDouble(noise, kParticleNoiseParamAnimationSpeed, params.animationSpeed);

    const std::vector<Vec3> p = pullPositions(sim, kStartFrame + 2.);
    ASSERT_EQ(1u, p.size());
    ASSERT_GT(fps(), 0.);
    const float dt = (float)(0.5 / fps());
    // Frames 2 and 3, two substeps each, end at frame - 1 + (k + 1) / 2.
    const std::vector<double> substepTimes = { 1.5 / fps(), 2. / fps(), 2.5 / fps(), 3. / fps() };
    const std::vector<double> frameTimes = { 2. / fps(), 2. / fps(), 3. / fps(), 3. / fps() };
    const Vec3 fractional = replayNoise(start[0], params, substepTimes, dt);
    const Vec3 whole = replayNoise(start[0], params, frameTimes, dt);

    // Sampling at whole frames would land somewhere else.
    const double apart = distance(fractional, whole);
    ASSERT_GT(apart, 1e-3);
    EXPECT_GT(distance(start[0], p[0]), 1e-3);
    expectVec(fractional, p[0], 1e-5, "substep times");
    EXPECT_GT(distance(whole, p[0]), 0.5 * apart);
}

TEST_F(ParticleNoiseTest, PixelTwinsUsedIn2DOnly)
{
    // Positions tens of pixels apart, so a frequency per pixel and one per unit tell them apart.
    const std::vector<Vec3> at = { { 5., 0., 0. }, { 20., 10., 0. }, { 0., 25., 0. }, { -40., 5., 0. } };
    const std::vector<Vec3> v0 = { { 5., 0., 0. }, { 0., -60., 0. }, { 150., 150., 0. }, { -400., 0., 0. } };

    for (ParticleNoiseModeEnum mode : { eParticleNoiseModeForce, eParticleNoiseModeVelocity }) {
        ParticleNoiseParams spatial;
        spatial.mode = mode;
        spatial.blend = 0.5;
        spatial.amplitude = 1.;
        spatial.frequency = { 1., 1., 1. };
        spatial.pixelAmplitude = 250.;
        spatial.pixelFrequency = { 0.02, 0.03, 0.05 };
        spatial.time = 0.4;
        ParticleNoiseParams planar = spatial;
        planar.planar = true;
        // What the plane must read: the pixel controls in the 3D controls' place.
        ParticleNoiseFieldParams reference = ParticleNoise::fieldParams(spatial);
        reference.planar = true;
        reference.frequency = spatial.pixelFrequency;
        const double amplitude = spatial.pixelAmplitude;

        const auto run = [&](const ParticleNoiseParams& p) {
            GeoDetailBuilder b;
            cloud(b, at, v0);
            std::string error;
            EXPECT_TRUE(ParticleNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;

            return vectors(b.detail(), mode == eParticleNoiseModeForce ? kGeoParticleAttrForce : kGeoParticleAttrVelocity);
        };
        const std::vector<Vec3> inSpace = run(spatial);
        const std::vector<Vec3> inPlane = run(planar);
        ASSERT_EQ(at.size(), inSpace.size());
        ASSERT_EQ(at.size(), inPlane.size());

        bool different = false;
        for (std::size_t i = 0; i < at.size(); ++i) {
            const Vec3 value = field(reference, at[i]);
            Vec3 expected;
            for (std::size_t c = 0; c < 3; ++c) {
                expected[c] = mode == eParticleNoiseModeForce ? amplitude * value[c] : v0[i][c] + (amplitude * value[c] - v0[i][c]) * spatial.blend;
            }
            expectVec(expected, inPlane[i], 1e-3 * (1. + length(expected)), "2D " + std::to_string(i));
            different = different || (distance(inSpace[i], inPlane[i]) > 1e-3);
        }
        EXPECT_TRUE(different) << "the pixel controls change nothing, mode " << (int)mode;
    }

    NodePtr node = add(PLUGINID_NATRON_PARTICLENOISE);
    ASSERT_TRUE(node != NULL);
    KnobDoublePtr pixelAmplitude = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kParticleNoiseParamPixelAmplitude));
    ASSERT_TRUE(pixelAmplitude != NULL);
    EXPECT_EQ(std::string("Pixel Amplitude"), pixelAmplitude->getLabel());
    EXPECT_DOUBLE_EQ(100., pixelAmplitude->getValue(0));
    KnobDoublePtr pixelFrequency = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kParticleNoiseParamPixelFrequency));
    ASSERT_TRUE(pixelFrequency != NULL);
    EXPECT_EQ(std::string("Pixel Frequency"), pixelFrequency->getLabel());
    for (int d = 0; d < 3; ++d) {
        EXPECT_DOUBLE_EQ(0.01, pixelFrequency->getValue(d)) << d;
    }
}

TEST_F(ParticleNoiseTest, PlanarCurlHasNoZ)
{
    const std::vector<Vec3> at = { { 10., 20., 0. }, { -35., 5., 0. }, { 60., -15., 0. }, { 0., 0., 0. } };

    for (ParticleNoiseFieldEnum which : { eParticleNoiseFieldCurl, eParticleNoiseFieldVector, eParticleNoiseFieldGradient }) {
        ParticleNoiseParams params;
        params.field = which;
        params.planar = true;
        params.time = 0.6;
        const std::vector<Vec3> force = nodeForce(at, params);
        ASSERT_EQ(at.size(), force.size());
        double inPlane = 0.;
        for (const Vec3& f : force) {
            EXPECT_EQ(0., f[2]) << (int)which;
            inPlane += std::fabs(f[0]) + std::fabs(f[1]);
        }
        EXPECT_GT(inPlane, 0.) << (int)which;
    }
}
