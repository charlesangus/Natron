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
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroAdvect.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_USING

namespace {

const PyroAdvectionScheme kSchemes[] = { PyroAdvectionScheme::eSemiLagrangian, PyroAdvectionScheme::eModifiedMacCormack,
                                         PyroAdvectionScheme::eBFECC };

const PyroTraceMethod kTraceMethods[] = { PyroTraceMethod::eTraceForwardEuler, PyroTraceMethod::eTraceAverageOfTwo, PyroTraceMethod::eTraceExplicitMidpoint,
                                          PyroTraceMethod::eTraceRungeKutta3, PyroTraceMethod::eTraceRungeKutta4 };

std::string
schemeName(PyroAdvectionScheme scheme)
{
    switch (scheme) {
    case PyroAdvectionScheme::eSemiLagrangian:
        return "semi-Lagrangian";
    case PyroAdvectionScheme::eModifiedMacCormack:
        return "modified MacCormack";
    case PyroAdvectionScheme::eBFECC:
        return "BFECC";
    }

    return "?";
}

std::string
traceName(PyroTraceMethod method)
{
    return "trace method " + std::to_string(static_cast<int>(method));
}

std::vector<SparseTileCoord>
tileBox(int x0,
        int x1,
        int y0,
        int y1,
        int z0,
        int z1)
{
    std::vector<SparseTileCoord> coords;
    for (int x = x0; x < x1; ++x) {
        for (int y = y0; y < y1; ++y) {
            for (int z = z0; z < z1; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

// Calls fn(at, i, j, k) for every voxel of a lattice, at being the voxel's array index.
void
forEachLatticeVoxel(const SparseTileTopology& topology,
                    const std::function<void(std::size_t at, int i, int j, int k)>& fn)
{
    for (std::size_t slot = 0; slot < topology.tileCount(); ++slot) {
        const SparseTileCoord& c = topology.coords()[slot];
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            fn(slot * kSparseTileVoxels + static_cast<std::size_t>(off), c.x * kSparseTileDim + (off >> 6), c.y * kSparseTileDim + ((off >> 3) & 7),
               c.z * kSparseTileDim + (off & 7));
        }
    }
}

void
fillScalar(SparseTileField& field,
           int f,
           const std::function<double(const SparseTileVec3d&)>& fn)
{
    float* data = field.scalarData(f);
    forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
        data[at] = static_cast<float>(fn(field.indexToWorld({ double(i), double(j), double(k) })));
    });
}

void
fillVector(SparseTileField& field,
           int f,
           const std::function<double(const SparseTileVec3d&, int)>& fn)
{
    float* data = field.vectorData(f);
    forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
        const SparseTileVec3d p = field.indexToWorld({ double(i), double(j), double(k) });
        for (int c = 0; c < 3; ++c) {
            data[at * 3 + static_cast<std::size_t>(c)] = static_cast<float>(fn(p, c));
        }
    });
}

void
fillVelocity(SparseTileField& field,
             const std::function<double(int, const SparseTileVec3d&)>& fn)
{
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        forEachLatticeVoxel(field.velocityTopology(), [&](std::size_t at, int i, int j, int k) {
            data[at] = static_cast<float>(fn(a, field.velocityFaceToWorld(a, i, j, k)));
        });
    }
}

struct Moments {
    double mass = 0.;
    SparseTileVec3d centroid { 0., 0., 0. };
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -std::numeric_limits<double>::infinity();
};

// The mass, centroid and extremes of values at world positions.
Moments
moments(const std::function<void(const std::function<void(double, const SparseTileVec3d&)>&)>& visit)
{
    Moments m;
    SparseTileVec3d weighted { 0., 0., 0. };
    visit([&](double v, const SparseTileVec3d& p) {
        m.mass += v;
        for (int a = 0; a < 3; ++a) {
            weighted[a] += v * p[a];
        }
        m.minimum = std::min(m.minimum, v);
        m.maximum = std::max(m.maximum, v);
    });
    for (int a = 0; a < 3; ++a) {
        m.centroid[a] = weighted[a] / m.mass;
    }

    return m;
}

Moments
scalarMoments(const SparseTileField& field,
              int f)
{
    return moments([&](const std::function<void(double, const SparseTileVec3d&)>& add) {
        forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
            add(field.scalarData(f)[at], field.indexToWorld({ double(i), double(j), double(k) }));
        });
    });
}

Moments
vectorMoments(const SparseTileField& field,
              int f,
              int c)
{
    return moments([&](const std::function<void(double, const SparseTileVec3d&)>& add) {
        forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
            add(field.vectorData(f)[at * 3 + static_cast<std::size_t>(c)], field.indexToWorld({ double(i), double(j), double(k) }));
        });
    });
}

Moments
velocityMoments(const SparseTileField& field,
                int axis)
{
    return moments([&](const std::function<void(double, const SparseTileVec3d&)>& add) {
        forEachLatticeVoxel(field.velocityTopology(), [&](std::size_t at, int i, int j, int k) {
            add(field.velocityData(axis)[at], field.velocityFaceToWorld(axis, i, j, k));
        });
    });
}

double
gaussian(const SparseTileVec3d& p,
         const SparseTileVec3d& centre,
         double sigma)
{
    double r2 = 0.;
    for (int a = 0; a < 3; ++a) {
        r2 += (p[a] - centre[a]) * (p[a] - centre[a]);
    }

    return std::exp(-r2 / (2. * sigma * sigma));
}

void
expectShift(const Moments& before,
            const Moments& after,
            const SparseTileVec3d& shift,
            double tolerance,
            const std::string& what)
{
    for (int a = 0; a < 3; ++a) {
        EXPECT_NEAR(after.centroid[a] - before.centroid[a], shift[a], tolerance) << what << ", axis " << a;
    }
}

PyroAdvectSettings
settingsFor(PyroAdvectionScheme scheme,
            PyroTraceMethod method = PyroTraceMethod::eTraceExplicitMidpoint)
{
    PyroAdvectSettings s;
    s.fields.scheme = scheme;
    s.fields.clampValues = PyroAdvectClamp::eRevert;
    s.fields.blend = 0.05;
    s.fields.traceMethod = method;
    s.fields.useCfl = true;
    s.fields.cflCondition = 1.;

    return s;
}

constexpr double kVoxelSize = 0.5;
const SparseTileVec3d kOrigin { 0.25, -0.5, 1. };
const SparseTileVec3d kBlobCentre { 5.25, 3.25, 4.75 };
constexpr double kBlobSigma = 1.25;
const SparseTileVec3d kVelocity { 1.3, 0.35, -0.2 };
constexpr double kStep = 2.;

// A Gaussian blob as density and as the three components of a vector field, in a constant
// velocity that also is the velocity background, over 32 x 16 x 16 voxels.
void
makeBlobField(SparseTileField& field)
{
    const int density = field.addScalarField("density", 0.f);
    const int colour = field.addVectorField("colour", SparseTileVec3f { 0.f, 0.f, 0.f });
    field.setVelocityBackground(SparseTileVec3f { float(kVelocity[0]), float(kVelocity[1]), float(kVelocity[2]) });
    field.setActiveTiles(tileBox(0, 4, 0, 2, 0, 2));
    fillScalar(field, density, [](const SparseTileVec3d& p) { return gaussian(p, kBlobCentre, kBlobSigma); });
    const double weights[3] = { 1., 0.5, 2. };
    fillVector(field, colour, [&](const SparseTileVec3d& p, int c) { return weights[c] * gaussian(p, kBlobCentre, kBlobSigma); });
    fillVelocity(field, [](int a, const SparseTileVec3d&) { return kVelocity[a]; });
}

} // namespace

// Every scheme, on both velocity voxel sizes, moves a blob in a constant velocity by v dt within
// half a voxel, for a scalar and each component of a vector field.
TEST(PyroAdvect, BlobMovesWithConstantVelocity)
{
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", velocity scale " + std::to_string(velocityScale);
            SparseTileField field(kVoxelSize, kOrigin, velocityScale);
            makeBlobField(field);
            const Moments density = scalarMoments(field, 0);
            const Moments colour[3] = { vectorMoments(field, 0, 0), vectorMoments(field, 0, 1), vectorMoments(field, 0, 2) };

            PyroAdvectSettings settings = settingsFor(scheme);
            settings.extraFields = { "colour" };
            pyroAdvectFields(field, kStep, settings, pyroAdvectFieldNames(settings));

            const SparseTileVec3d shift { kVelocity[0] * kStep, kVelocity[1] * kStep, kVelocity[2] * kStep };
            expectShift(density, scalarMoments(field, 0), shift, 0.5 * kVoxelSize, what + ", density");
            for (int c = 0; c < 3; ++c) {
                expectShift(colour[c], vectorMoments(field, 0, c), shift, 0.5 * kVoxelSize, what + ", colour " + std::to_string(c));
            }
            for (int a = 0; a < 3; ++a) {
                const Moments v = velocityMoments(field, a);
                EXPECT_EQ(v.minimum, v.maximum) << what << ": the velocity changed";
            }
        }
    }
}

// In a constant velocity every trace method follows the same straight path.
TEST(PyroAdvect, EveryTraceMethodMovesTheBlob)
{
    for (PyroTraceMethod method : kTraceMethods) {
        for (bool useCfl : { false, true }) {
            const std::string what = traceName(method) + (useCfl ? ", CFL" : ", no CFL");
            SparseTileField field(kVoxelSize, kOrigin, 1.);
            makeBlobField(field);
            const Moments before = scalarMoments(field, 0);
            PyroAdvectSettings settings = settingsFor(PyroAdvectionScheme::eSemiLagrangian, method);
            settings.fields.useCfl = useCfl;
            settings.fields.cflCondition = 0.7;
            pyroAdvectFields(field, kStep, settings, { "density" });
            expectShift(before, scalarMoments(field, 0), { kVelocity[0] * kStep, kVelocity[1] * kStep, kVelocity[2] * kStep },
                        0.5 * kVoxelSize, what);
        }
    }
}

// A blob in a solid rotation, traced in four big steps without the CFL condition: every
// higher-order method lands closer to the analytic position than a single Euler step.
TEST(PyroAdvect, HigherOrderTracesFollowARotation)
{
    const double omega = 0.4;
    const SparseTileVec3d axis { 16., 16., 0. };
    const SparseTileVec3d start { 24., 16., 4. };
    const int steps = 4;
    const double angle = omega * steps;
    const SparseTileVec3d expected { axis[0] + (start[0] - axis[0]) * std::cos(angle), axis[1] + (start[0] - axis[0]) * std::sin(angle), start[2] };

    std::vector<double> errors;
    for (PyroTraceMethod method : kTraceMethods) {
        SparseTileField field(1., { 0., 0., 0. }, 1.);
        const int density = field.addScalarField("density", 0.f);
        field.setActiveTiles(tileBox(0, 4, 0, 4, 0, 1));
        fillScalar(field, density, [&](const SparseTileVec3d& p) { return gaussian(p, start, 1.5); });
        fillVelocity(field, [&](int a, const SparseTileVec3d& p) {
            return (a == 0) ? -omega * (p[1] - axis[1]) : (a == 1) ? omega * (p[0] - axis[0])
                                                                   : 0.;
        });
        PyroAdvectSettings settings = settingsFor(PyroAdvectionScheme::eSemiLagrangian, method);
        settings.fields.useCfl = false;
        for (int n = 0; n < steps; ++n) {
            pyroAdvectFields(field, 1., settings, { "density" });
        }
        const Moments m = scalarMoments(field, density);
        errors.push_back(std::hypot(m.centroid[0] - expected[0], m.centroid[1] - expected[1]));
    }
    for (std::size_t i = 1; i < errors.size(); ++i) {
        EXPECT_LT(errors[i], errors[0]) << traceName(kTraceMethods[i]) << " against a single step";
    }
    EXPECT_LT(errors.back(), 0.5) << "Runge-Kutta 4";
}

// Advecting a sharp blob for 50 steps, the error-correcting schemes keep more of its peak than
// semi-Lagrangian advection.
TEST(PyroAdvect, CorrectedSchemesLoseLessPeak)
{
    double peaks[3];
    for (int s = 0; s < 3; ++s) {
        SparseTileField field(1., { 0., 0., 0. }, 1.);
        const int density = field.addScalarField("density", 0.f);
        const SparseTileVec3d v { 0.37, 0.21, 0.13 };
        field.setVelocityBackground(SparseTileVec3f { float(v[0]), float(v[1]), float(v[2]) });
        field.setActiveTiles(tileBox(0, 4, 0, 3, 0, 3));
        fillScalar(field, density, [](const SparseTileVec3d& p) { return gaussian(p, { 6., 6., 6. }, 1.2); });
        fillVelocity(field, [&](int a, const SparseTileVec3d&) { return v[a]; });
        PyroAdvectSettings settings = settingsFor(kSchemes[s]);
        settings.fields.clampValues = PyroAdvectClamp::eClamp;
        settings.fields.blend = 0.;
        for (int n = 0; n < 50; ++n) {
            pyroAdvectFields(field, 1., settings, { "density" });
        }
        peaks[s] = scalarMoments(field, density).maximum;
    }
    EXPECT_GT(peaks[2], peaks[0]) << "BFECC " << peaks[2] << " against semi-Lagrangian " << peaks[0];
    EXPECT_GT(peaks[1], peaks[0]) << "MacCormack " << peaks[1] << " against semi-Lagrangian " << peaks[0];
}

// A box of ones: unlimited correction overshoots its range, and Clamp and Revert, with and
// without a blend, keep every value inside it.
TEST(PyroAdvect, ClampingKeepsValuesInTheSourceRange)
{
    const auto run = [](PyroAdvectionScheme scheme, PyroAdvectClamp clamp, double blend) {
        SparseTileField field(1., { 0., 0., 0. }, 1.);
        const int density = field.addScalarField("density", 0.f);
        const SparseTileVec3d v { 0.43, 0.27, 0.11 };
        field.setVelocityBackground(SparseTileVec3f { float(v[0]), float(v[1]), float(v[2]) });
        field.setActiveTiles(tileBox(0, 3, 0, 3, 0, 3));
        fillScalar(field, density, [](const SparseTileVec3d& p) {
            return (p[0] >= 6 && p[0] <= 13 && p[1] >= 6 && p[1] <= 13 && p[2] >= 6 && p[2] <= 13) ? 1. : 0.;
        });
        fillVelocity(field, [&](int a, const SparseTileVec3d&) { return v[a]; });
        PyroAdvectSettings settings = settingsFor(scheme);
        settings.fields.clampValues = clamp;
        settings.fields.blend = blend;
        for (int n = 0; n < 5; ++n) {
            pyroAdvectFields(field, 1., settings, { "density" });
        }

        return scalarMoments(field, density);
    };

    for (PyroAdvectionScheme scheme : { PyroAdvectionScheme::eModifiedMacCormack, PyroAdvectionScheme::eBFECC }) {
        const Moments free = run(scheme, PyroAdvectClamp::eNone, 0.);
        EXPECT_TRUE(free.minimum < -1e-4 || free.maximum > 1. + 1e-4) << schemeName(scheme) << " never overshot, so the test shows nothing";
        for (PyroAdvectClamp clamp : { PyroAdvectClamp::eClamp, PyroAdvectClamp::eRevert }) {
            for (double blend : { 0., 0.1 }) {
                const Moments m = run(scheme, clamp, blend);
                const std::string what = schemeName(scheme) + (clamp == PyroAdvectClamp::eClamp ? ", Clamp" : ", Revert") + ", blend "
                    + std::to_string(blend);
                // One float rounding of the interpolation is allowed past the range.
                EXPECT_GE(m.minimum, -1e-6) << what;
                EXPECT_LE(m.maximum, 1. + 1e-6) << what;
                EXPECT_GT(m.maximum, 0.5) << what;
            }
        }
    }
}

// Velocity carries a bump of its y component along x by v dt, on both velocity voxel sizes, and
// leaves the uniform x component as it is.
TEST(PyroAdvect, VelocityAdvectsItself)
{
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", velocity scale " + std::to_string(velocityScale);
            SparseTileField field(kVoxelSize, kOrigin, velocityScale);
            field.addScalarField("density", 0.f);
            field.setVelocityBackground(SparseTileVec3f { 1.5f, 0.f, 0.f });
            field.setActiveTiles(tileBox(0, 4, 0, 2, 0, 2));
            fillVelocity(field, [](int a, const SparseTileVec3d& p) {
                return (a == 0) ? 1.5 : (a == 1) ? 0.05 * gaussian(p, kBlobCentre, kBlobSigma)
                                                 : 0.;
            });
            const Moments before = velocityMoments(field, 1);

            PyroAdvectSettings settings;
            settings.velocityUsesFieldSettings = false;
            settings.fields.scheme = PyroAdvectionScheme::eSemiLagrangian;
            settings.velocity = settingsFor(scheme).fields;
            pyroAdvectVelocity(field, kStep, settings);

            const double h = field.velocityVoxelSize();
            expectShift(before, velocityMoments(field, 1), { 1.5 * kStep, 0., 0. }, 0.5 * h, what);
            const Moments x = velocityMoments(field, 0);
            EXPECT_NEAR(x.minimum, 1.5, 1e-4) << what;
            EXPECT_NEAR(x.maximum, 1.5, 1e-4) << what;
            const Moments z = velocityMoments(field, 2);
            EXPECT_NEAR(z.minimum, 0., 1e-6) << what;
            EXPECT_NEAR(z.maximum, 0., 1e-6) << what;
        }
    }
}

namespace {

// A swirl around the blob's x axis plus a drift along x, so the velocity varies within the tiles.
double
swirl(int a,
      const SparseTileVec3d& p)
{
    const double dy = p[1] - kBlobCentre[1];
    const double dz = p[2] - kBlobCentre[2];

    return (a == 0) ? 0.8 : (a == 1) ? -0.3 * dz
                                     : 0.3 * dy;
}

std::vector<std::vector<float>>
copyVelocity(const SparseTileField& field)
{
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    std::vector<std::vector<float>> planes;
    for (int a = 0; a < 3; ++a) {
        planes.emplace_back(field.velocityData(a), field.velocityData(a) + cells);
    }

    return planes;
}

PyroVelocityArrays
arraysOf(const std::vector<std::vector<float>>& planes)
{
    return { planes[0].data(), planes[1].data(), planes[2].data() };
}

void
expectSameData(const SparseTileField& got,
               const SparseTileField& expected,
               const std::string& what)
{
    const std::size_t cells = expected.tileCount() * kSparseTileVoxels;
    for (std::size_t i = 0; i < cells; ++i) {
        ASSERT_EQ(got.scalarData(0)[i], expected.scalarData(0)[i]) << what << ", density at " << i;
    }
    for (std::size_t i = 0; i < 3 * cells; ++i) {
        ASSERT_EQ(got.vectorData(0)[i], expected.vectorData(0)[i]) << what << ", colour at " << i;
    }
    const std::size_t faces = expected.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < faces; ++i) {
            ASSERT_EQ(got.velocityData(a)[i], expected.velocityData(a)[i]) << what << ", velocity " << a << " at " << i;
        }
    }
}

} // namespace

// A carrier equal to the field's own velocity gives exactly the self-advected result.
TEST(PyroAdvect, OwnVelocityAsCarrierMatchesSelfAdvection)
{
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", velocity scale " + std::to_string(velocityScale);
            SparseTileField self(kVoxelSize, kOrigin, velocityScale);
            makeBlobField(self);
            fillVelocity(self, swirl);
            SparseTileField carried = self;
            const std::vector<std::vector<float>> carrier = copyVelocity(self);

            PyroAdvectSettings settings = settingsFor(scheme);
            settings.extraFields = { "colour" };
            pyroAdvectFields(self, kStep, settings, pyroAdvectFieldNames(settings));
            pyroAdvectVelocity(self, kStep, settings);
            pyroAdvectFields(carried, kStep, settings, pyroAdvectFieldNames(settings), arraysOf(carrier));
            pyroAdvectVelocity(carried, kStep, settings, arraysOf(carrier));
            expectSameData(carried, self, what);
        }
    }
}

// A uniform carrier moves the fields and the velocity's own bump while the field's velocity is
// zero, which on its own would move nothing.
TEST(PyroAdvect, CarrierMovesFieldsAndVelocity)
{
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", velocity scale " + std::to_string(velocityScale);
            SparseTileField field(kVoxelSize, kOrigin, velocityScale);
            makeBlobField(field);
            field.setVelocityBackground(SparseTileVec3f { 0.f, 0.f, 0.f });
            fillVelocity(field, [](int a, const SparseTileVec3d& p) { return (a == 1) ? 0.05 * gaussian(p, kBlobCentre, kBlobSigma) : 0.; });
            const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
            const std::vector<std::vector<float>> carrier = { std::vector<float>(faces, static_cast<float>(kVelocity[0])),
                                                              std::vector<float>(faces, static_cast<float>(kVelocity[1])),
                                                              std::vector<float>(faces, static_cast<float>(kVelocity[2])) };
            const Moments density = scalarMoments(field, 0);
            const Moments bump = velocityMoments(field, 1);

            PyroAdvectSettings settings = settingsFor(scheme);
            pyroAdvectFields(field, kStep, settings, { "density" }, arraysOf(carrier));
            pyroAdvectVelocity(field, kStep, settings, arraysOf(carrier));

            const SparseTileVec3d shift { kVelocity[0] * kStep, kVelocity[1] * kStep, kVelocity[2] * kStep };
            expectShift(density, scalarMoments(field, 0), shift, 0.5 * kVoxelSize, what + ", density");
            expectShift(bump, velocityMoments(field, 1), shift, 0.5 * field.velocityVoxelSize(), what + ", velocity");
            for (int a : { 0, 2 }) {
                const Moments v = velocityMoments(field, a);
                EXPECT_EQ(v.minimum, 0.) << what << ", axis " << a;
                EXPECT_EQ(v.maximum, 0.) << what << ", axis " << a;
            }
        }
    }
}

// Batching changes how many fields share a trace, never the result; nor does the thread count.
TEST(PyroAdvect, ResultsIgnoreBatchSizeAndThreadCount)
{
    const auto run = [](bool limitBatch, int threads) {
        AppTLS::ThreadBudgetScope budget(threads);
        SparseTileField field(kVoxelSize, kOrigin, 2.);
        makeBlobField(field);
        const int temperature = field.addScalarField("temperature", 0.25f);
        fillScalar(field, temperature, [](const SparseTileVec3d& p) { return 0.25 + std::sin(p[0]) * std::cos(p[1] - p[2]); });
        fillVelocity(field, [](int a, const SparseTileVec3d& p) { return kVelocity[a] * (1. + 0.3 * std::sin(p[(a + 1) % 3])); });
        PyroAdvectSettings settings = settingsFor(PyroAdvectionScheme::eBFECC, PyroTraceMethod::eTraceRungeKutta3);
        settings.extraFields = { "colour" };
        settings.limitBatchSize = limitBatch;
        settings.maxBatchSize = 1;
        pyroAdvectFields(field, kStep, settings, pyroAdvectFieldNames(settings));
        pyroAdvectVelocity(field, kStep, settings);

        std::vector<float> all;
        for (int f = 0; f < field.scalarFieldCount(); ++f) {
            all.insert(all.end(), field.scalarData(f), field.scalarData(f) + field.tileCount() * kSparseTileVoxels);
        }
        all.insert(all.end(), field.vectorData(0), field.vectorData(0) + field.tileCount() * kSparseTileVoxels * 3);
        for (int a = 0; a < 3; ++a) {
            all.insert(all.end(), field.velocityData(a), field.velocityData(a) + field.velocityTileCount() * kSparseTileVoxels);
        }

        return all;
    };

    const std::vector<float> reference = run(false, 8);
    for (const auto& variant : { std::make_pair(true, 8), std::make_pair(false, 1), std::make_pair(true, 1) }) {
        const std::vector<float> got = run(variant.first, variant.second);
        ASSERT_EQ(got.size(), reference.size());
        std::size_t differences = 0;
        for (std::size_t i = 0; i < got.size(); ++i) {
            if (got[i] != reference[i]) {
                ++differences;
            }
        }
        EXPECT_EQ(differences, 0u) << "batch limit " << variant.first << ", " << variant.second << " threads";
    }
}

// Without a step limit a trace takes as many steps as the CFL condition asks; a non-finite
// velocity sample ends the traces that read it instead, leaving every value finite and the voxels
// whose traces stay clear of it as they are without it.
TEST(PyroAdvect, NonFiniteVelocityEndsTheTracesThatReadIt)
{
    const float bad[] = { std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() };
    const auto make = [](bool withBad, float value) {
        SparseTileField field(1., { 0., 0., 0. }, 1.);
        const int density = field.addScalarField("density", 0.f);
        field.setActiveTiles(tileBox(0, 2, 0, 2, 0, 2));
        fillScalar(field, density, [](const SparseTileVec3d& p) { return gaussian(p, { 8., 8., 8. }, 3.); });
        fillVelocity(field, [](int a, const SparseTileVec3d&) { return 0.4 + 0.1 * a; });
        if (withBad) {
            field.setVelocityValue(0, 4, 4, 4, value);
            field.setVelocityValue(2, 4, 5, 4, value);
        }

        return field;
    };
    for (float value : bad) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            for (PyroTraceMethod method : { PyroTraceMethod::eTraceForwardEuler, PyroTraceMethod::eTraceRungeKutta4 }) {
                const std::string what = schemeName(scheme) + ", " + traceName(method) + ", velocity " + std::to_string(value);
                PyroAdvectSettings settings = settingsFor(scheme, method);
                settings.limitSteps = false;
                SparseTileField clean = make(false, 0.f);
                SparseTileField field = make(true, value);
                const float start = field.scalarValue(0, 4, 4, 4);
                pyroAdvectFields(clean, 2., settings, { "density" });
                pyroAdvectFields(field, 2., settings, { "density" });
                pyroAdvectVelocity(field, 2., settings);

                const float* got = field.scalarData(0);
                const float* expected = clean.scalarData(0);
                std::size_t affected = 0;
                forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
                    ASSERT_TRUE(std::isfinite(got[at])) << what << ": voxel " << i << ", " << j << ", " << k;
                    if (std::max({ std::abs(i - 4), std::abs(j - 4), std::abs(k - 4) }) > 8) {
                        EXPECT_EQ(got[at], expected[at]) << what << ": voxel " << i << ", " << j << ", " << k;
                    } else if (got[at] != expected[at]) {
                        ++affected;
                    }
                });
                EXPECT_GT(affected, 0u) << what;
                if (scheme == PyroAdvectionScheme::eSemiLagrangian) {
                    EXPECT_EQ(field.scalarValue(0, 4, 4, 4), start) << what << ": the trace from a voxel whose velocity is not finite stays there";
                }
            }
        }
    }
}

// Without a step limit a huge but finite velocity sample still ends its traces once they could
// have crossed the domain, so the call returns promptly, every value stays finite and the voxels
// whose traces stay clear of the sample are as they are without it.
TEST(PyroAdvect, HugeFiniteVelocityEndsTracesAtTheDomain)
{
    const float huge = 1e30f;
    const auto make = [&](bool withHuge) {
        SparseTileField field(1., { 0., 0., 0. }, 1.);
        const int density = field.addScalarField("density", 0.f);
        field.setActiveTiles(tileBox(0, 2, 0, 2, 0, 2));
        fillScalar(field, density, [](const SparseTileVec3d& p) { return gaussian(p, { 8., 8., 8. }, 3.); });
        fillVelocity(field, [](int a, const SparseTileVec3d&) { return 0.4 + 0.1 * a; });
        if (withHuge) {
            field.setVelocityValue(0, 4, 4, 4, huge);
        }

        return field;
    };
    for (PyroAdvectionScheme scheme : kSchemes) {
        for (PyroTraceMethod method : { PyroTraceMethod::eTraceForwardEuler, PyroTraceMethod::eTraceRungeKutta4 }) {
            const std::string what = schemeName(scheme) + ", " + traceName(method);
            PyroAdvectSettings settings = settingsFor(scheme, method);
            settings.limitSteps = false;
            SparseTileField clean = make(false);
            SparseTileField field = make(true);
            pyroAdvectFields(clean, 2., settings, { "density" });
            const auto begin = std::chrono::steady_clock::now();
            pyroAdvectFields(field, 2., settings, { "density" });
            pyroAdvectVelocity(field, 2., settings);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
            EXPECT_LT(seconds, 30.) << what;

            const float* got = field.scalarData(0);
            const float* expected = clean.scalarData(0);
            std::size_t affected = 0;
            forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
                ASSERT_TRUE(std::isfinite(got[at])) << what << ": voxel " << i << ", " << j << ", " << k;
                if (std::max({ std::abs(i - 4), std::abs(j - 4), std::abs(k - 4) }) > 8) {
                    EXPECT_EQ(got[at], expected[at]) << what << ": voxel " << i << ", " << j << ", " << k;
                } else if (got[at] != expected[at]) {
                    ++affected;
                }
            });
            EXPECT_GT(affected, 0u) << what;
            for (int a = 0; a < 3; ++a) {
                const float* velocity = field.velocityData(a);
                for (std::size_t at = 0; at < field.velocityTileCount() * kSparseTileVoxels; ++at) {
                    ASSERT_TRUE(std::isfinite(velocity[at])) << what << ": velocity component " << a << " at " << at;
                }
            }
            if (scheme == PyroAdvectionScheme::eSemiLagrangian) {
                EXPECT_EQ(field.scalarValue(0, 4, 4, 4), 0.f) << what << ": the trace from the huge velocity leaves the domain for the background";
            }
        }
    }
}

TEST(PyroAdvect, FieldNames)
{
    PyroAdvectSettings settings;
    settings.extraFields = { "colour", "density", "vel", "", "colour", "heat" };
    const std::vector<std::string> expected { "density", "temperature", "flame", "colour", "heat" };
    EXPECT_EQ(pyroAdvectFieldNames(settings), expected);

    SparseTileField field(kVoxelSize, kOrigin, 1.);
    makeBlobField(field);
    EXPECT_NO_THROW(pyroAdvectFields(field, kStep, settings, { "missing", "density" }));
}

TEST(PyroAdvect, InvalidSettingsThrow)
{
    SparseTileField field(kVoxelSize, kOrigin, 1.);
    makeBlobField(field);
    const auto expectInvalid = [&](const PyroAdvectSettings& settings, double dt, const std::string& what) {
        EXPECT_THROW(pyroAdvectFields(field, dt, settings, { "density" }), std::invalid_argument) << what;
        EXPECT_THROW(pyroAdvectVelocity(field, dt, settings), std::invalid_argument) << what;
    };

    PyroAdvectSettings s;
    expectInvalid(s, std::numeric_limits<double>::quiet_NaN(), "NaN step");
    s.fields.blend = -0.1;
    expectInvalid(s, 1., "negative blend");
    s = PyroAdvectSettings();
    s.fields.cflCondition = 0.;
    expectInvalid(s, 1., "CFL 0");
    s.fields.useCfl = false;
    EXPECT_NO_THROW(pyroAdvectFields(field, 1., s, { "density" })) << "an unused CFL condition is not checked";
    s = PyroAdvectSettings();
    s.maxSteps = 0;
    expectInvalid(s, 1., "Max Steps 0");
    s = PyroAdvectSettings();
    s.maxBatchSize = 0;
    s.limitBatchSize = true;
    expectInvalid(s, 1., "Max Batch Size 0");
    s = PyroAdvectSettings();
    s.velocityUsesFieldSettings = false;
    s.velocity.cflCondition = std::numeric_limits<double>::infinity();
    expectInvalid(s, 1., "infinite velocity CFL");
}
