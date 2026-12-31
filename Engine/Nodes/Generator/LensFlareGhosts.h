/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Engine_Nodes_Generator_LensFlareGhosts_h
#define Engine_Nodes_Generator_LensFlareGhosts_h

/*
 * The LensFlare ghost engine: light directions, ghost ray grids and the preprocessing that sizes
 * them. Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later,
 * v1.0.3 at 9ce30b0): flare/engine/tasks/common/disc.py, flare/engine/tasks/preprocess.py,
 * flare/engine/tasks/shaders/preprocess.comp and get_direction / get_transforms of
 * flare/engine/tasks/raytrace.py; this port is GPL-3.0-or-later.
 *
 * Lengths are mm in the prescription's frame (Engine/Optics/Trace.h): light travels +z and grids
 * lie on the front surface. Free of Engine, Qt and Python headers.
 */

#include "Global/Macros.h"

#include <array>
#include <climits>
#include <cstdint>
#include <functional>
#include <vector>

#include "Engine/Optics/Trace.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareGhosts {

struct Vec2 {
    double x = 0.;
    double y = 0.;
};

// A triangulated disc: vertex 0 at the centre, then ring r (0-based) of 6(r + 1) vertices at
// (r + 1) / divisions of the radius, counter-clockwise from +x. A grid of d divisions is the first
// vertexCount(d) vertices of any finer one, scaled.
class DiscMesh {
public:
    static constexpr std::int64_t vertexCount(int divisions) { return 1 + 3 * (std::int64_t)divisions * (divisions + 1); }
    static constexpr std::int64_t triangleCount(int divisions) { return 6 * (std::int64_t)divisions * divisions; }

    // Ring -1 is the centre vertex; point wraps around its ring.
    static int vertexIndex(int ring, int point);

    static std::vector<Vec2> vertices(double radius, int divisions);
    static std::vector<std::array<int, 3>> triangles(int divisions);
    // The triangles around each vertex, padded with -1.
    static std::vector<std::array<int, 6>> neighbours(int divisions);
    // The disc's area shared evenly among its triangles; they are not all the same size.
    static double triangleArea(double radius, int divisions);
};

// A rectangle in canonical coordinates.
struct FilmFormat {
    double x1 = 0.;
    double y1 = 0.;
    double x2 = 0.;
    double y2 = 0.;
};

// The unit direction of the light imaged at (x, y), canonical coordinates over format: the film
// spans sensorWidthMm across the format's width and the format's aspect vertically, and the angle
// goes through the focal length. An anamorphic lens images x through its x-z focal length,
// focalLengthXMm; 0 takes focalLengthMm for both. A light on the axis gives (0, 0, 1).
Optics::Vec3 lightDirection(double x,
                            double y,
                            const FilmFormat& format,
                            double sensorWidthMm,
                            double focalLengthMm,
                            double focalLengthXMm = 0.);

// The lens's x-z focal length when it is anamorphic and has one, otherwise focalLengthMm, its y-z
// focal length.
double focalLengthX(const Optics::Prescription& lens, double focalLengthMm);

// The unit vector of the light direction's azimuth on the film; (1, 0) for a light on the axis.
Vec2 lightAzimuth(const Optics::Vec3& direction);

constexpr int kPreprocessDivisions = 16;
// The most divisions a grid may have: the rasteriser indexes a mesh's 3 * 6d^2 triangle corners
// with int.
constexpr int kMaxDivisions = 10922;
static_assert(3 * DiscMesh::triangleCount(kMaxDivisions) <= INT_MAX);
static_assert(3 * DiscMesh::triangleCount(kMaxDivisions + 1) > INT_MAX);
// The middle of the traced 390 to 730 nm band.
constexpr double kPreprocessWavelengthNm = 560.;
// Ghosts whose mean triangle intensity is at most this are black.
constexpr double kBlackGhostIntensity = 1e-9;
// The preprocessing skips traced triangles smaller than this on the image plane, in mm².
constexpr double kMinPreprocessTriangleArea = 1e-6;
// How far past a clear aperture, as a fraction of its semi-diameter, a ray still counts as inside
// it. The initial grid's outer ring lies exactly on the front surface's rim, where rounding alone
// would put its rays either side of rrel = 1 (and differently on the CPU and the GPU); 1e-5 is
// tens of float ulps and a fifth of a micron on a 20 mm rim. lensflare_mesh.slang mirrors it.
constexpr double kClearApertureTolerance = 1e-5;

// Whether a ray of this TraceResult::rrel passed inside every clear aperture.
inline bool
insideClearApertures(double rrel)
{
    return rrel <= 1. + kClearApertureTolerance;
}

// One ghost's ray grid on the front surface: a DiscMesh of divisions rings and radius, its x axis
// turned to the light's azimuth and moved to centre.
struct GhostGrid {
    Optics::GhostPath path;
    // Index into Optics::enumerateGhosts() of the lens.
    int ghostIndex = 0;
    int divisions = kPreprocessDivisions;
    double radius = 0.;
    Vec2 centre;
    Vec2 axis { 1., 0. };
    // From the preprocessing trace: the mean triangle intensity and the squared coefficient of
    // variation of the triangle areas on the image plane.
    double meanIntensity = 0.;
    double areaVariation = 0.;
    // How the ghost's image moves on the sensor as the light turns, in mm per radian: { dx/du, dx/dv,
    // dy/du, dy/dv } for unit tangents u and v at right angles to the light's direction. A light of
    // angular radius r spreads the ghost over this map of a disc of radius r. 0 when no ray of the
    // ghost lands at the three directions measured.
    std::array<double, 4> sourceJacobian { 0., 0., 0., 0. };

    // Front-surface position of a point given in the grid's unrotated, uncentred frame.
    Vec2 position(const Vec2& local) const;
};

// The grid every ghost starts from: the whole front surface, centred on the axis.
GhostGrid initialGrid(const Optics::Prescription& lens,
                      const Optics::GhostPath& path,
                      int ghostIndex,
                      const Optics::Vec3& direction,
                      int divisions = kPreprocessDivisions);

struct GhostStats;

// The grid preprocessGhosts measures ghost ghostIndex with: the whole-surface grid, unless none of
// its triangles has a ray through the stop (GhostStats::hasStopTriangles). The beam of a lens with a
// small entrance pupil behind a large front element can then slip between its rings; the grid is
// laid over the beam's footprint on the front surface instead: the stretch of the light's meridional
// line whose rays are traced, inside every clear aperture and through the stop within 1 / fStop, and
// the beam's extent around that stretch's midpoint in every direction. For an anamorphic lens whose
// meridional stretch is missing or shorter than a ring spacing, the beam need not be centred on that
// line, so a coarse lattice over the whole front surface is scanned and the extent is measured from
// the middle of its largest lit patch instead. The grid keeps
// kPreprocessDivisions rings, with one ring spacing to spare around the footprint. The whole-surface
// grid stays when no footprint is found or when the footprint grid has no triangle through the stop
// either. stats, when given, receives the measurement of the returned grid at
// wavelengthIndex and fStop. reach, when given, is meridionalReach() for the same system, direction
// and wavelengthIndex; it only saves tracing rays that cannot pass, so the grid is the same without it.
GhostGrid initialGrid(const Optics::TraceSystem& system,
                      const Optics::GhostPath& path,
                      int ghostIndex,
                      const Optics::Vec3& direction,
                      int wavelengthIndex,
                      double fStop,
                      GhostStats* stats = nullptr,
                      const std::vector<int>* reach = nullptr);

// For each sample of initialGrid's meridional scan, then for an anamorphic lens each of its lattice
// samples, the last surface the light's ray reaches inside the clear apertures of it and of every
// surface before it, or -1 (also for lattice samples off the front surface). Every ghost's first leg is that
// sequential trace up to its first bounce, so a sample whose reach is below the bounce cannot pass;
// preprocessGhosts computes this once and shares it between ghosts.
std::vector<int> meridionalReach(const Optics::TraceSystem& system, const Optics::Vec3& direction, int wavelengthIndex);

// One ray per grid vertex, in DiscMesh order, travelling along direction.
std::vector<Optics::Ray> gridRays(const Optics::TraceSystem& system, const GhostGrid& grid, const Optics::Vec3& direction);

std::vector<Optics::TraceResult> traceGrid(const Optics::TraceSystem& system,
                                           const GhostGrid& grid,
                                           const Optics::Vec3& direction,
                                           int wavelengthIndex);

// The rays a grid is fitted to: traced, inside every clear aperture (insideClearApertures), and through the
// stop within 1 / fStop of its semi-diameter. The stop test is dropped when no ray passes it.
std::vector<char> raysInsideGhost(const std::vector<Optics::TraceResult>& rays, double fStop);

struct PreprocessSettings {
    double fStop = 2.8;
    // The fraction of the non-black ghosts dropped, the dimmest first.
    double cullPercentage = 0.5;
    int minDivisions = 16;
    int maxDivisions = 64;
    // Keeps only this ghost (an enumerateGhosts() index), however dim; -1 keeps by intensity.
    int isolateGhost = -1;
    // Off leaves every GhostGrid::sourceJacobian 0, which a light of no size never reads.
    bool measureSourceJacobian = true;
};

// A ghost's preprocessing trace of one grid at one wavelength.
struct GhostStats {
    // Whether any triangle with a ray inside the housing reached the image plane.
    bool hasTriangles = false;
    // Whether any of those triangles has a ray inside the housing that passes the stop within
    // 1 / fStop.
    bool hasStopTriangles = false;
    // Over those triangles: the mean of reflectance times grid area over traced area, and the mean
    // and population variance of the traced areas.
    double meanIntensity = 0.;
    double meanArea = 0.;
    double areaVariance = 0.;
    // The circle around the grid vertices whose rays are inside the ghost (raysInsideGhost), in the
    // grid's unrotated, uncentred frame and grown by one ring spacing.
    bool hasBounds = false;
    Vec2 boundsCentre;
    double boundsRadius = 0.;
};

GhostStats measureGhost(const Optics::TraceSystem& system,
                        const GhostGrid& grid,
                        const Optics::Vec3& direction,
                        int wavelengthIndex,
                        double fStop);

// The cull and division mapping of preprocessGhosts: grids[i] is ghost i's initial grid (the
// TraceSystem overload of initialGrid) and stats[i] its measurement.
std::vector<GhostGrid> selectGhosts(const std::vector<GhostGrid>& grids,
                                    const std::vector<GhostStats>& stats,
                                    const PreprocessSettings& settings);

// Traces every ghost's initial grid (the TraceSystem overload of initialGrid) at the system's
// wavelengthIndex, drops black, dim and fully vignetted ghosts, gives the rest divisions by how
// unevenly their triangles are stretched and fits their grids to the rays that reach the image.
// survivors is in enumerateGhosts() order. Ghosts run on up to maxThreads threads of the global pool;
// once aborted returns true the function returns false with survivors empty.
bool preprocessGhosts(const Optics::TraceSystem& system,
                      int wavelengthIndex,
                      const Optics::Vec3& direction,
                      const PreprocessSettings& settings,
                      int maxThreads,
                      const std::function<bool()>& aborted,
                      std::vector<GhostGrid>* survivors);

// GhostGrid::sourceJacobian of grid at the system's wavelengthIndex: the mean displacement of the
// image of the rays inside the ghost (raysInsideGhost) between direction and two directions turned
// by a small angle along u and v, over that angle.
std::array<double, 4> sourceJacobian(const Optics::TraceSystem& system,
                                     const GhostGrid& grid,
                                     const Optics::Vec3& direction,
                                     int wavelengthIndex,
                                     double fStop);

struct TriangleSettings {
    // The smallest traced triangle area, as a fraction of the area its grid triangle starts with.
    double minArea = 0.01;
    // Triangles whose quality (1 for an equilateral one) is below this fade out; 0 keeps every one.
    double minSliver = 0.1;
};

// The brightness of a triangle from the positions of its three traced rays: the grid triangle's
// area over the traced one (floored by minArea), times the sliver fade. 0 for a degenerate one.
double triangleIntensity(const Vec2& a, const Vec2& b, const Vec2& c, double originalArea, const TriangleSettings& settings);

// Whether a traced triangle is neither floored by minArea nor faded at all by minSliver, so that its
// winding tells which way the ghost's image lies at its corners.
bool triangleHealthy(const Vec2& a, const Vec2& b, const Vec2& c, double originalArea, const TriangleSettings& settings);

// The wavelengths GhostMesh::orientations has room for.
constexpr int kOrientationWavelengths = 16;

// One ghost at one wavelength, one entry per grid vertex.
struct GhostWavelengthMesh {
    // On the image plane, in the sensor's mm.
    std::vector<Vec2> position;
    // The mean intensity of the kept triangles around the vertex; 0 when it has none.
    std::vector<float> intensity;
    std::vector<float> reflectance;
    // TraceResult::rrel: above 1 an element vignetted the ray.
    std::vector<float> rrel;
    // Where the ray crossed the stop, in the stop's semi-diameters (+y up); sample an aperture mask
    // with it.
    std::vector<Vec2> stop;
};

// A ghost's triangles with their traced vertices at every wavelength of the system.
struct GhostMesh {
    int ghostIndex = 0;
    int divisions = 0;
    // Three grid vertex indices per kept triangle, in DiscMesh::triangles() order. Triangles with a
    // ray that misses or has no reflectance at any wavelength are not kept, nor those whose rays are
    // all outside the lens housing at every wavelength.
    std::vector<int> indices;
    // Per wavelength of the system.
    std::vector<GhostWavelengthMesh> wavelengths;
    // DiscMesh::triangleArea of the grid: the front-surface area, in mm squared, each triangle
    // carries the light of. 0 leaves every triangle shaded by its vertex intensities alone.
    double triangleArea = 0.;
    // GhostGrid::sourceJacobian.
    std::array<double, 4> sourceJacobian { 0., 0., 0., 0. };
    // The settings the triangles were weighed with.
    TriangleSettings triangleSettings;
    // Per grid vertex, empty for none known: bit 2w is set when a kept triangle healthy at wavelength
    // w (triangleHealthy) has the vertex as a corner and runs anticlockwise on the sensor, bit 2w + 1
    // when one runs clockwise, for the first kOrientationWavelengths wavelengths. A vertex with both
    // bits lies on a fold of the ghost's image.
    std::vector<std::uint32_t> orientations;
};

// rays[w] is the grid's trace at wavelength w, in DiscMesh vertex order.
GhostMesh buildGhostMesh(const GhostGrid& grid,
                         const std::vector<std::vector<Optics::TraceResult>>& rays,
                         const TriangleSettings& settings);

// Traces each grid at every wavelength of the system and builds its mesh. meshes has one entry per
// grid, empty (no indices) for a ghost without a kept triangle. Grids run on up to maxThreads
// threads of the global pool; once aborted returns true the function returns false with meshes
// empty.
bool traceGhostMeshes(const Optics::TraceSystem& system,
                      const std::vector<GhostGrid>& grids,
                      const Optics::Vec3& direction,
                      const TriangleSettings& settings,
                      int maxThreads,
                      const std::function<bool()>& aborted,
                      std::vector<GhostMesh>* meshes);

} // namespace LensFlareGhosts

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareGhosts_h
