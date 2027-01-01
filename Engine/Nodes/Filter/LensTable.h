/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

/*
 * Bokeh tables for real camera lenses, ported from Niik-l's LensTrace (niikl/RB-2.6
 * Engine/Dev/PostFX/LensTrace.{h,cpp}, GPL-2.0-or-later). Prescriptions, paraxial focusing,
 * catalogue dispersion and the ray-surface intersections come from Engine/Optics instead of
 * LensTrace's own copies.
 *
 * A prescription is ray traced sequentially and baked into a table: for each signed relative
 * defocus, normalised field radius and colour channel, the bokeh kernel as
 *   - a 2x2 map from aperture-stop coordinates to the sensor, relative to the thin-lens blur
 *     radius (real blur size, astigmatic stretch, near/far orientation),
 *   - the outline of the part of the stop the other elements' rims leave (the mechanical cat-eye),
 *     traced as a polar curve in stop coordinates,
 *   - a shift of the kernel's centre (coma) and a radial brightness profile (spherical
 *     aberration),
 * with each channel traced at its own wavelength (axial colour). Field maps at the focus distance
 * hold distortion, breathing, lateral colour and relative illumination.
 *
 * A lens that is not rotationally symmetric (cylindrical surfaces) can't be described by the field
 * radius alone, so its table bakes a 2D grid over the field position (x, y) in one quadrant
 * instead; the lens's mirror symmetry in x and y gives the other three. Each entry's kernel is in
 * its own field direction's frame like the radial table's.
 *
 * Coordinates are mm on the optical axis z, with light travelling towards +z. Stop coordinates
 * have the stop radius as unit, x tangential (towards the frame edge) and y sagittal.
 */

#ifndef Engine_Nodes_Filter_LensTable_h
#define Engine_Nodes_Filter_LensTable_h

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/PupilTerms.h"

namespace Natron {

namespace Optics {
    struct DeltaChief;
    class TraceSystem;
}

namespace LensTrace {

    // The part of the stop that the rays through every rim but the stop's own reach, as a polar
    // outline about a centre (cx, cy): the ray through stop point (cx + r cos t, cy +- r sin t),
    // 0 <= t <= pi, passes every rim for r below radius(t, lower), lower selecting the side of the
    // centre's horizontal. The two sides are equal for a mirror symmetric bundle and differ for an
    // off-axis anamorphic one. A traced outline's centre lies on the x axis; a lookup turned off its
    // entries' frames moves it off. Traced out to
    // kReach stop radii from the stop's centre, so the cut reaches past the stop's edge for clip
    // feathering and blends smoothly where a rim comes into the stop; past it, the circle of that
    // radius. A default outline cuts nothing.
    struct RimOutline {
        static constexpr int kSamples = 65;
        static constexpr double kReach = 1.5;

        double cx = 0.;
        double cy = 0.;
        // False when no rim reaches within kReach; r then holds that circle.
        bool cuts = false;
        // radius(pi i / (kSamples - 1)).
        float r[kSamples];
        // The same for the side of the x axis below it, y < 0.
        float rLow[kSamples];

        RimOutline()
        {
            std::fill(r, r + kSamples, (float)kReach);
            std::fill(rLow, rLow + kSamples, (float)kReach);
        }

        // Linear between the samples; t in [0, pi].
        double radius(double t,
                      bool lower = false) const
        {
            const double f = std::clamp(t, 0., kPi) * ((kSamples - 1) / kPi);
            const int i = std::min(kSamples - 2, (int)f);
            const float* s = lower ? rLow : r;

            return s[i] + (f - i) * (s[i + 1] - s[i]);
        }

        void mirror()
        {
            std::swap_ranges(r, r + kSamples, rLow);
            cy = -cy;
        }

        // radius() over the whole turn, t in [-pi, pi]: negative t reads the lower side.
        double around(double t) const { return t < 0. ? radius(-t, true) : radius(t); }

        // radius() less the distance from the centre, along the stop point's own direction: positive
        // inside, in stop radii.
        double edge(double x,
                    double y) const
        {
            const double dx = x - cx, dy = std::fabs(y - cy);

            return radius(std::atan2(dy, dx), y < cy) - std::sqrt(dx * dx + dy * dy);
        }

        // The smallest radius: every point nearer the centre is inside.
        double inner() const { return std::min(*std::min_element(r, r + kSamples), *std::min_element(rLow, rLow + kSamples)); }

        double outer() const { return std::max(*std::max_element(r, r + kSamples), *std::max_element(rLow, rLow + kSamples)); }

        // Largest rate of change of radius() with t.
        double slope() const
        {
            double m = 0.;
            for (int i = 0; i + 1 < kSamples; ++i) {
                m = std::max(m, (double)std::max(std::fabs(r[i + 1] - r[i]), std::fabs(rLow[i + 1] - rLow[i])));
            }

            return m * ((kSamples - 1) / kPi);
        }

    private:
        static constexpr double kPi = 3.14159265358979323846;
    };

    struct TracedKernel {
        static const int kRings = 8;
        // The most annuli a table's profile may hold, for a lens with fine zonal ripple.
        static const int kMaxRings = 32;
        // Vertices per side of a spot mesh, by LensTableQuality.
        static constexpr int kMeshDraft = 25;
        static constexpr int kMeshHigh = 41;
        static constexpr int kMeshMax = kMeshHigh;

        // The map (x', y') = a (x, y) from stop coordinates, relative to the thin-lens signed blur
        // radius, so a caller multiplies by the radius it computed from depth.
        double a[4] = { 1., 0., 0., 1. };
        // Centre offset, tangential (x) and sagittal (y), relative like a.
        double shiftX = 0.;
        double shiftY = 0.;
        // Centre of the clipped, profiled outline, in stop coordinates.
        double centroidX = 0.;
        double centroidY = 0.;
        // What the other rims cut out of the stop.
        RimOutline rim;
        // Light passed, relative to the unvignetted stop.
        double energy = 1.;
        // False when the fit failed: a plain thin-lens disc.
        bool valid = false;
        // Every ray the rims let through misses the stop: the field position gets no light, and the
        // fields above hold no fit.
        bool dark = false;
        // Density in the table's profileRings() equal-width annuli of the outline, mean 1 over its
        // area; the unused annuli hold 1.
        double density[kMaxRings];

        TracedKernel() { std::fill(density, density + kMaxRings, 1.); }
        // The same profile as nested copies of the outline: scales and weights.
        std::vector<double> ringScale, ringWeight;
        // Area IoU of the outline above with the traced spot of the same stop and rim outline; 1 when
        // not measured.
        double agreement = 1.;
        // Where rays reach the stop: the traced spot as a mesh over the stop, n = the table's
        // meshSize() vertices a side. Vertex (i, j) is the stop point (-1 + 2 i / (n - 1),
        // -1 + 2 j / (n - 1)) and holds its ray's sensor hit relative to the chief ray (mm, x then y),
        // row j after row j - 1. A vertex outside the stop or the rim outline holds the value that
        // makes its edges from inside vertices pass through the traced crossings of the nearer of
        // the two, so the spot's edge lands where its rays do. NaN where no ray reaches, or the
        // vertex's cells all lie outside the stop.
        std::vector<float> mesh;
        // Where each mesh vertex's ray crosses the first surface, in that surface's semi-diameters (x
        // then y, laid out like mesh and missing exactly where it is): the footprint a front filter is
        // read at. Empty unless the table was built with LensTableParams::frontFootprint.
        std::vector<float> footprint;
        // How far each mesh vertex's landing moves, in mm, for each mm the sensor plane moves along the
        // axis (x then y, laid out like mesh and missing exactly where it is, and in the same
        // frame): the ray's direction at the sensor. A pupil phase image shifts the plane by its own
        // amount at each stop point, so the landings move by that much times this. Empty unless the
        // table was built with a phase.
        std::vector<float> slope;
    };

    // Continues a spot mesh past its own cut, one ring of vertices at a time, each the mean of its
    // neighbours' linear extrapolations. Its light is cut away here, but lookup() blends the entry
    // with neighbours whose cut lies further out; were these vertices missing, the blend would
    // take the neighbour's vertex alone and fold the spot along a staircase of cells. Only
    // vertices within two of one inside an outline in lit are set, so the far stop stays missing
    // and the kernel's window doesn't grow with it.
    // feet, the mesh's footprint, grows with it. For the bake and its tests.
    void extendMesh(std::vector<float>* mesh,
                    int meshN,
                    const RimOutline& own,
                    const std::vector<const RimOutline*>& lit,
                    std::vector<float>* feet = nullptr);

    // Area IoU, on a 64 x 64 grid over both, of where the stop inside the rim outline lands through
    // the outline's map at thin-lens radius rThin and through the mesh. Both are drawn by the same
    // stop samples, so their edges are rasterised alike. *draws is false when the mesh holds none
    // of the stop. Where it misses part of the stop no ray reaches, so that part stays dark. For the
    // bake and its tests.
    double meshAgreement(const TracedKernel& k,
                         double rThin,
                         const std::vector<float>& mesh,
                         int meshN,
                         bool* draws);

    // A spot mesh's reach in mm from the chief ray:
    // within it, at every lens character, the kernel keeps all but the fraction tail of the light
    // through the round stop inside k's rim outline, which at character ch cuts stop point s where
    // it cuts ch s. Below full character the kernel's halo is (1 - ch) r plus the reach times
    // (1 - (1 - ch) / sqrt(2)), r the thin-lens radius (BokehKernel::tracedExtent()), and a stop
    // point lands within (1 - ch) r + ch |m| of the centre, m its mesh offset in thin-lens radii at
    // infinity, so at ch the halo cuts only points whose |m| passes the reach times
    // (1 - (1 - ch) / sqrt(2)) / ch, whatever r. The cut leaves the least light at ch = 1, so the
    // tail is counted against that. The kernel splats the same stop points through the same
    // cells, so outlying vertices that carry no light leave the reach alone.
    // For the bake and its tests.
    double meshEnergyReach(const TracedKernel& k,
                           int n,
                           double tail);

    // The rays of an axial point that get through the open stop, traced once: where they leave the lens
    // doesn't depend on the sensor, so the spot at any sensor plane is a projection of them.
    // For the bake and its tests.
    struct AxialSpot {
        struct Ray {
            double x, y, z, dx, dy, dz;
        };
        std::vector<Ray> rays;

        // From (0, 0, objectZ) through a square of half side halfWidth in the plane at pupilZ; an
        // objectZ of -infinity sends that square's rays parallel to the axis.
        AxialSpot(const Optics::TraceSystem& system,
                  int wavelength,
                  double objectZ,
                  double pupilZ,
                  double halfWidth);

        // The mean squared distance from the axis at sensorZ; infinite with too few rays.
        double meanSquare(double sensorZ) const;
    };

    // Everything interpolated between the 4 nearest table entries, with no allocation, for per-sample
    // use. ringScale and ringWeight point into ringS and ringW.
    struct KernelLookup {
        double a[4];
        double shiftX;
        double shiftY;
        double centroidX;
        double centroidY;
        double energy;
        RimOutline rim;
        int nRings;
        const double* ringScale;
        const double* ringWeight;
        double ringS[TracedKernel::kMaxRings], ringW[TracedKernel::kMaxRings];
        // Whether the dark entries (TracedKernel::dark) outweigh the rest: the kernel passes no
        // light, and the fields here are the other entries' blend.
        bool dark = false;
        // Whether mesh holds the spot; when false it is left unset and the fields above draw it.
        bool useMesh = false;
        // Vertices a side of mesh.
        int meshSize = 0;
        // As TracedKernel::mesh, in thin-lens radii at infinity rather than mm, so a caller
        // multiplies by the radius at infinity it computed; it holds the lens's own blur at focus,
        // where the thin-lens radius is 0. Only the first 2 meshSize^2 values are set.
        float mesh[2 * TracedKernel::kMeshMax * TracedKernel::kMeshMax];
        // Whether footprint holds the blended TracedKernel::footprint of the entries: where a stop
        // point's ray crosses the front element, vertex for vertex with mesh. Only then are the first
        // 2 meshSize^2 values set.
        bool useFootprint = false;
        float footprint[2 * TracedKernel::kMeshMax * TracedKernel::kMeshMax];
        // Whether slope holds the blended TracedKernel::slope of the entries, vertex for vertex with
        // mesh, once the table's pupil phase has moved the mesh by it.
        bool useSlope = false;
        float slope[2 * TracedKernel::kMeshMax * TracedKernel::kMeshMax];
    };

    // How finely a table samples the traced spots. Draft takes less memory and builds faster.
    enum class LensTableQuality {
        // kMeshDraft spot meshes, field rows every 0.1 to 0.15.
        Draft,
        // kMeshHigh spot meshes, and denser field rows where the spot changes fastest.
        High,
    };

    // The farthest focus distance a table is built at, in mm: a focus at infinity would make the
    // thin-lens radius at infinity, which every kernel is relative to, 0.
    constexpr double kFarthestFocusMm = 1e6;
    // The largest relative defocus a virtual focus's table bakes, nearest the camera: its u axis runs
    // from just past 1, at infinity, to this.
    constexpr double kVirtualFocusReach = 5.;

    struct LensTableParams {
        // The prescription is scaled to this focal length.
        double focalLengthMm = 50.;
        double fNumber = 2.8;
        // From the entrance pupil. Not read when filmbackOffsetMm is set.
        double focusDistanceMm = 5000.;
        // Focuses by the sensor instead: its travel in mm past the best focus for infinity. Negative
        // racks past infinity, to a virtual focus that no depth is sharp at. 0 is the table focused
        // at kFarthestFocusMm, as focusedParams() gives; NaN focuses at focusDistanceMm.
        double filmbackOffsetMm = std::numeric_limits<double>::quiet_NaN();
        // Optical centre to the frame corner on the sensor.
        double fieldRadiusMm = 21.6;
        // The table bakes field radii up to max(1, fieldCoverage), 1 being the frame corner.
        double fieldCoverage = 1.;
        double wavelengthNm[3] = { 610., 550., 465. };
        // False traces the green wavelength only and uses it for every channel.
        bool colour = true;
        std::string glassVendor = "Schott";
        double abbeOffset = 0.;
        // False traces aspheres as spheres of their vertex curvature.
        bool useAspheric = true;
        LensTableQuality quality = LensTableQuality::High;
        // False keeps no spot meshes, every entry drawn by its outline.
        bool spotMeshes = true;
        // Also keeps, per spot mesh vertex, where its ray crosses the front element (a front filter
        // reads it there). Off bakes and stores exactly what it did without.
        bool frontFootprint = false;
        // Bakes the 2D field grid even for a rotationally symmetric lens.
        bool fieldGrid = false;
        // Creative aberrations: the sensor plane each ray lands on is shifted by the terms' deltaZ.
        // Terms at 0 bake the same table as without. A colour offset needs per-channel tables, so
        // it builds them even when colour is false.
        // The terms' phase image is not traced: build() bakes the table without it, with each mesh
        // vertex's slope, and a lookup moves the mesh by the image as the cell's field direction turns
        // it (see LensTable::lookupAtAngle). A table of other terms gets it from withLookupTerms().
        Optics::PupilTerms terms;
        // Also keeps, per spot mesh vertex, the ray's direction at the sensor (TracedKernel::slope),
        // which a phase image needs. build() sets it with spotMeshes and an active terms.phase; set it
        // to bake the slopes for a phase that withLookupTerms() gives later.
        bool phaseSlopes = false;
        // For tests: traces the ray grids and the aimed rays in double precision, which a table's
        // single-precision ones are measured against.
        bool doubleGrids = false;
        // How far over a spot mesh solved vertices start their missing neighbours, a vertex a pass. The
        // passes past the first few only solve vertices outside the light; for tests to lower.
        int meshPasses = 40;
        // For tests: bakes only every so many of the defocuses, for a table too slow to compare whole.
        int defocusStride = 1;
        // The sensor's limit (see LensSensorLimit) for these params, when already known, so that a
        // build does not trace it again: every Filmback Offset below it builds at it. NaN traces it
        // when the offset needs it, and minus infinity holds the sensor at the inside bound alone.
        // Not part of a table's key, since it follows from the rest.
        double sensorLimitMm = std::numeric_limits<double>::quiet_NaN();
    };

    // p with its focus in the one form a build and a cache key read: a Filmback Offset of 0 is the
    // focus distance kFarthestFocusMm, and a non-finite one is unset.
    LensTableParams focusedParams(const LensTableParams& p);

    // How near a lens, scaled to a table's focal length, focuses: paraxial, at the green wavelength
    // like a build's focus. Distances are in mm from the entrance pupil, offsets are the sensor's
    // travel past the paraxial focus for infinity.
    struct LensFocusReach {
        double pupilToFrontFocusMm = 0.;
        // Unit magnification: Newton's equation puts the object a focal length in front of the front
        // focal point and the sensor a focal length behind the infinity focus. Never nearer than
        // twice the focal length, the thin lens's own unit magnification, since the kernels are
        // looked up by the thin lens's relative defocus.
        double closestFocusMm = 0.;
        // The Filmback Offset that focuses at closestFocusMm.
        double largestOffsetMm = 0.;
        // The Filmback Offset that puts the sensor where it just clears the last surface, rim
        // included.
        double smallestOffsetMm = 0.;
        // z of the paraxial focus for infinity and of the nearest valid sensor plane, from the first
        // vertex. For a front anamorphic group these and smallestOffsetMm are measured with the group
        // focused for infinity, or at its design spacing when that does not solve.
        double backFocusZ = 0.;
        double clearZ = 0.;
        // The traced limit a Filmback Offset is held at (LensSensorLimit::limitMm), when known; NaN
        // otherwise, where smallestOffsetMm stands in. LensTable::focusReach() leaves it NaN.
        double sensorLimitMm = std::numeric_limits<double>::quiet_NaN();

        // The focus distance Newton's equation gives for offsetMm: +infinity at 0, negative past
        // infinity.
        double focusDistanceForOffsetMm(double offsetMm,
                                        double focalLengthMm) const;
    };

    // What a build moved its focus to, to bring it within the lens's reach.
    struct LensFocusClamp {
        // The focus was nearer than the lens focuses: by distance, or by a Filmback Offset too large.
        bool nearFocus = false;
        // The Filmback Offset put the sensor inside the lens.
        bool sensorInside = false;
        // The front anamorphic group's air gap reached the end of its travel before the x-z and
        // y-z images of the focus met, so they stay apart.
        bool frontGroupLimit = false;
        // The focus the table is built at, in mm from the entrance pupil: the closest focus when
        // nearFocus, and by a Filmback Offset the one the reached offset gives.
        double focusDistanceMm = std::numeric_limits<double>::quiet_NaN();
        // The Filmback Offset the table is built at, when it focuses by one.
        double filmbackOffsetMm = std::numeric_limits<double>::quiet_NaN();

        bool clamped() const { return nearFocus || sensorInside || frontGroupLimit; }
    };

    // How near the lens a Filmback Offset can bring the sensor: every offset below limitMm builds at
    // limitMm, as sensorInside, so the focus a build reaches never jumps as the offset moves.
    struct LensSensorLimit {
        // Offsets below this put the sensor inside the lens, rim included, measured from the best
        // focus for infinity.
        double insideBelowMm = std::numeric_limits<double>::quiet_NaN();
        // The traced limit, at or above insideBelowMm: the offset nearest the lens at which the first
        // and last defocus rows trace, on the axis and at the corner of the coverage.
        double limitMm = std::numeric_limits<double>::quiet_NaN();
        // Entries traced to find limitMm.
        int traces = 0;
    };

    // The bulk of a build's tracing, for a tracer other than the build's own threads (the GPU's, see
    // gpu::makeLensEntries): one task an entry, each its coarse grid over the front element, its fine
    // grid over the window whose rays reach the stop, and what the entry's kernel is made from. The
    // build solves every task's chief ray first. The lens is the build's, scaled to the focal length and stopped down; z is along
    // the axis from the first vertex, in mm.
    struct LensGridJob {
        enum class SurfaceKind {
            Plane,
            Sphere,
            EvenAsphere,
            OddAsphere,
            // Curved in y z only, and in x z only.
            CylinderX,
            CylinderY,
            Biconic,
            Toroidal,
        };
        // Optics::Surface's values, which each kind reads as Optics::TraceSystem does.
        struct Surface {
            SurfaceKind kind = SurfaceKind::Plane;
            bool stop = false;
            double vertexZ = 0.;
            double centreZ = 0.;
            double curvature = 0.;
            double conic = 0.;
            double semiDiameter = 0.;
            double curvatureX = 0.;
            double conicX = 0.;
            double rotationRadius = 0.;
            std::vector<double> coefficients;
        };
        static Surface fromOptics(const Optics::Surface& s,
                                  const Optics::SurfaceLayout& layout);
        struct Task {
            int wavelength = 0;
            // Signed relative defocus: the object point sits at focusDistance / (1 - u) from the
            // entrance pupil.
            double u = 0.;
            // Where its chief ray lands on the sensor; 0 is on the axis.
            double heightMm = 0.;
            bool grid = false;
            // The field direction: rays are traced in a frame turned by (cosine, sine) from the
            // lens's, so that the height lies along its x axis.
            double cosine = 1.;
            double sine = 0.;
            // False when the bundle is not mirror symmetric about the frame's x axis (an anamorphic
            // lens off its axes): every row of the grids is traced.
            bool symmetric = true;
            // A radial table's task: its kernels keep the spot's shift along the field direction only,
            // so the sagittal part is left out of the mesh agreement too.
            bool radial = false;
            // Whether the build found a chief ray, and where it starts (objectX, objectY), crosses the
            // front vertex plane and lands on the sensor. The tracer takes it as it is, and does not
            // search again for one that was not found.
            bool chiefFound = false;
            double objectX = 0.;
            double objectY = 0.;
            double frontX = 0.;
            double frontY = 0.;
            double chiefX = 0.;
            double chiefY = 0.;
            // How many rays that search traced: none where the same field position's ray had been given up at
            // two other defocuses. Tracers ignore it.
            int chiefRays = 0;
            // The chief ray as single-precision rays are traced from it; null when there is none, or
            // when the lens has a surface they cannot follow and the task needs double precision.
            std::shared_ptr<const Optics::DeltaChief> base;
            // Whether the pupil terms shift this task's sensor plane.
            bool pupil = false;
            // The colour channel whose pupil terms apply: 0 red, 1 green, 2 blue. It is not the
            // wavelength, which is 0 for every channel of a table that is not in colour.
            int channel = 1;
        };
        std::vector<Surface> surfaces;
        int wavelengths = 1;
        // [surface * wavelengths + wavelength]: the medium after each surface.
        std::vector<double> ior;
        double imagePlaneZ = 0.;
        double sensorZ = 0.;
        double stopRadius = 1.;
        double entrancePupilZ = 0.;
        double focusDistanceMm = 0.;
        double frontSemiDiameter = 0.;
        // The pupil terms, and the field radius in mm that a task's height divides by to give the
        // field position in frame corners they take.
        Optics::PupilTerms terms;
        double fieldRadiusMm = 1.;
        // The coarse grid's rays that cross the stop within reach stop radii set the fine window.
        double reach = 1.;
        // Rays a side of both grids.
        int grid = 0;
        // Annuli of the kernels' radial profile, at most TracedKernel::kMaxRings.
        int rings = 0;
        // Vertices a side of the spot meshes, 0 for a table without, and LensTableParams::meshPasses.
        int meshN = 0;
        int meshPasses = 0;
        // Whether the meshes' vertices come with the rays' slopes and front-element footprints.
        bool slopes = false;
        bool footprints = false;
        // How a colour channel's tasks lie: defocus after defocus, each fieldPositions in the order they take
        // their neighbours' light in where they have none; on a square fieldSide a side, or with that 0 along
        // the radius. fieldPositions is 0 for tasks in no such order.
        int fieldPositions = 0;
        int fieldSide = 0;
        // The share of an extended mesh's light that its reach leaves out.
        double reachTail = 0.;
        std::vector<Task> tasks;
    };

    // The chief ray of an anamorphic lens's task, off or on its axes, searched for from the axis with no
    // other defocus's ray to start from: what the build's own search has to match. For the bake's tests.
    bool chiefRayFromAxis(const Optics::TraceSystem& system,
                          const LensGridJob& job,
                          LensGridJob::Task* task);

    // What an entry's kernel is fitted from, measured over its fine grid's rays that cross the stop.
    struct LensGridFit {
        // The rays, and those of them that pass every rim.
        int inside = 0, lit = 0;
        // The least-squares affine map from stop crossing (stop radii) to landing from the chief ray's
        // (mm) over the rays that pass: landing = map (row by row) crossing + offset. All 0 without one.
        double map[4] = { 0., 0., 0., 0. };
        double offset[2] = { 0., 0. };
        // The radius in the map's frame 98% of the passing rays land inside, from 1 to 1.6.
        double tail = 1.;
        // Rays an annulus of tail / rings: crossing the stop there, those that pass, and those landing
        // there in the map's frame.
        double crossing[TracedKernel::kMaxRings] = {};
        double passing[TracedKernel::kMaxRings] = {};
        double landing[TracedKernel::kMaxRings] = {};
    };

    class LensGridMeshes;

    // One task's result.
    struct LensGridPoint {
        // 0 traced, 1 no chief ray reaches the height, 2 no ray of the coarse grid reaches the stop,
        // 4 left to the build.
        int status = 1;
        double objectX = 0.;
        double objectY = 0.;
        double chiefX = 0.;
        double chiefY = 0.;
        // The fine grid's centre and half extents on the front vertex plane.
        double centreX = 0.;
        double centreY = 0.;
        double halfX = 0.;
        double halfY = 0.;
        // Whether the rays were measured, and the kernel's outline and mesh searched out wherever the
        // measurements allow a fit.
        bool fitted = false;
        LensGridFit fit;
        RimOutline rim;
        // TracedKernel's, over job.meshN squared vertices; all empty where no kernel can be fitted.
        std::vector<float> mesh, slope, footprint;
        // Whether the mesh is extended as extendMesh() does it, with reachMm meshEnergyReach() at job.reachTail.
        // The build does so for the others: those next to light, in defocus or field, that it makes itself. A
        // task without a chief ray may hold its neighbour's mesh, extended or not as the task is finished.
        bool finished = false;
        float reachMm = 0.f;
        double agreement = 1.;
        // Whether the mesh holds any of the stop.
        bool draws = false;
        // Rays that the outline's and the mesh's searches took.
        int aimedRays = 0;
        // Set while mesh, slope and footprint are still packed. Unpacking a whole table takes longer than reading
        // it back, so the build does it on its pool's threads.
        std::shared_ptr<const LensGridMeshes> packed;
        uint32_t packedAt = 0;

        void unpack();
    };

    // The meshes of a tracer's points as the tracer packed them, safe to unpack from several threads.
    class LensGridMeshes {
    public:
        virtual ~LensGridMeshes() = default;

        // Fills the mesh, slope and footprint of the point that has at as its packedAt.
        virtual void unpack(uint32_t at,
                            LensGridPoint* pt) const
            = 0;
    };

    // Traces job into one point a task; false when it could not, and the build traces on its own.
    // cancelled may be polled between batches.
    using LensGridTracer = std::function<bool(const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled)>;

    // How a lookup places a table's lobes, beside the field position it is given.
    struct LobeLookup {
        // The field radius Lobes Face Center reads, 1 at the frame corner, which a lookup's radius
        // is not when the table covers more than the frame; negative takes the lookup's own radius.
        double frameRadius = -1.;
        // Whether the caller turns the kernel half a turn about its centre after the lookup: the
        // lobes are placed half a turn from their angle, so that they end at it.
        bool halfTurn = false;
    };

    // The words of LensTable::gpuLayout(), which Engine/Gpu/Kernels/zdefocus_traced.slang mirrors.
    // Every value is a 32-bit word, a float by its bits, and every offset is in words from the
    // layout's first. The layout holds the plain table and, with lobes, the two lobe tables, each as a
    // block, and the lookup terms that act on all of them.
    namespace LensTableGpu {
        constexpr uint32_t kMagic = 0x4C544731u;
        constexpr uint32_t kNone = 0xFFFFFFFFu;
        // The longest u, field radius or field axis, and the largest lobe count, the device's lookup
        // loops over: the loops have fixed bounds.
        constexpr uint32_t kMaxAxis = 64;
        constexpr uint32_t kMaxLobeCount = 16;

        // The header.
        constexpr uint32_t kHdrMagic = 0;
        constexpr uint32_t kHdrFlags = 1;
        // The plain, cosine and sine lobe tables' blocks; the lobe tables' are kNone without lobes.
        constexpr uint32_t kHdrPlain = 2;
        constexpr uint32_t kHdrCos = 3;
        constexpr uint32_t kHdrSin = 4;
        constexpr uint32_t kHdrLobeCount = 5;
        // cos and sin of lobeCount times lobeAngle.
        constexpr uint32_t kHdrLobeX = 6;
        constexpr uint32_t kHdrLobeY = 7;
        constexpr uint32_t kHdrPhaseStrength = 8;
        constexpr uint32_t kHdrPhaseSize = 9;
        constexpr uint32_t kHdrPhaseMean = 10;
        constexpr uint32_t kHdrPhaseWidth = 11;
        constexpr uint32_t kHdrPhaseHeight = 12;
        constexpr uint32_t kHdrPhaseImage = 13;
        constexpr uint32_t kHdrRInf = 14;
        constexpr uint32_t kHdrWords = 15;
        constexpr uint32_t kHeaderWords = 16;

        constexpr uint32_t kFlagGrid = 1;
        constexpr uint32_t kFlagLobes = 2;
        constexpr uint32_t kFlagFaceCenter = 4;
        // The pupil phase image moves the meshes: it is active and the thin-lens radius is positive.
        constexpr uint32_t kFlagPhase = 8;

        // A block: one table's axes and entries.
        constexpr uint32_t kBlkU = 0;
        constexpr uint32_t kBlkAxis = 1;
        constexpr uint32_t kBlkPerU = 2;
        constexpr uint32_t kBlkRings = 3;
        constexpr uint32_t kBlkMeshN = 4;
        constexpr uint32_t kBlkRInf = 5;
        constexpr uint32_t kBlkUOffset = 6;
        // The field radii of a radial table, the field axis of a 2D one.
        constexpr uint32_t kBlkAxisOffset = 7;
        constexpr uint32_t kBlkEntries = 8;
        // A radial table's, per channel and u row, the last field radius index whose entry passes
        // light, as an int, -1 for none.
        constexpr uint32_t kBlkLastLit = 9;
        // Whether a radial table's field radii reach past the frame corner.
        constexpr uint32_t kBlkBeyond = 10;
        // A 2D table's, per grid position y * axis + x, the cosine and sine of its direction.
        constexpr uint32_t kBlkDirections = 11;
        constexpr uint32_t kBlkGrid = 12;
        constexpr uint32_t kBlockWords = 16;

        // An entry, in the order of LensTable's [channel][u][field] entries.
        constexpr uint32_t kEntA = 0;
        constexpr uint32_t kEntShift = 4;
        constexpr uint32_t kEntCentroid = 5;
        constexpr uint32_t kEntEnergy = 6;
        constexpr uint32_t kEntRimCx = 7;
        constexpr uint32_t kEntRimCuts = 8;
        // Where the entry's mesh, footprint and slope start, 2 meshN^2 floats each, or kNone.
        constexpr uint32_t kEntMesh = 9;
        constexpr uint32_t kEntFootprint = 10;
        constexpr uint32_t kEntSlope = 11;
        constexpr uint32_t kEntShiftY = 12;
        constexpr uint32_t kEntCentroidY = 13;
        constexpr uint32_t kEntDensity = 14;
        constexpr uint32_t kEntRimR = kEntDensity + TracedKernel::kMaxRings;
        constexpr uint32_t kEntRimRLow = kEntRimR + RimOutline::kSamples;
        constexpr uint32_t kEntryWords = kEntRimRLow + RimOutline::kSamples;
    } // namespace LensTableGpu

    struct LensTableGpuLayout {
        // Empty when the table exceeds what the device's lookup holds.
        std::vector<uint32_t> words;
        // Of the words: equal layouts upload once.
        uint64_t hash = 0;
    };

    class LensTable {
    public:
        // Null with *error set when the lens cannot be focused or traced, or cancelled() returned
        // true. cancelled is polled from the worker threads. gridTracer, when
        // given, traces the sampling grids and gives what the kernels are made from: their fits,
        // outlines and spot meshes, and the meshes' agreement, extension and reach. The build makes
        // whatever it leaves out, and everything when it returns false.
        static std::shared_ptr<const LensTable> build(const Optics::Prescription& lens,
                                                      const Optics::GlassCatalogue& catalogue,
                                                      const LensTableParams& p,
                                                      std::string* error,
                                                      const std::function<bool()>& cancelled = {},
                                                      const LensGridTracer& gridTracer = {});

        // The lens build() traces, scaled to the focal length with the stop at the f-number, and
        // its best-focus sensor plane, z from the first vertex in mm. Computed as build() computes
        // it, so a drawing of the lens agrees with the render.
        struct LensFocus {
            Optics::Prescription lens;
            double sensorZ = 0.;
            LensFocusClamp clamp;
        };
        // False with *error set when build() would fail before its sensor plane.
        static bool focus(const Optics::Prescription& lens,
                          const Optics::GlassCatalogue& catalogue,
                          const LensTableParams& p,
                          LensFocus* out,
                          std::string* error);

        // How near lens focuses at p's focal length, wavelengths, glass and aspheres, as build()
        // focuses it; false with *error set when it has no paraxial focus, or when p focuses by a
        // Filmback Offset and its front anamorphic group has no focus for infinity.
        static bool focusReach(const Optics::Prescription& lens,
                               const Optics::GlassCatalogue& catalogue,
                               const LensTableParams& p,
                               LensFocusReach* out,
                               std::string* error);

        // Whether a build at p would leave its front anamorphic group at the end of its travel
        // (LensFocusClamp::frontGroupLimit), by the paraxial solve alone, taking p's focus as within
        // the lens's reach. False with *error set when the lens has no paraxial focus.
        static bool frontGroupLimited(const Optics::Prescription& lens,
                                      const Optics::GlassCatalogue& catalogue,
                                      const LensTableParams& p,
                                      bool* limited,
                                      std::string* error);

        // The sensor's limit for p, whatever its Filmback Offset and sensorLimitMm, always
        // traced; false with *error set when build() would fail before its sensor plane, or when
        // cancelled() stops the trace.
        static bool sensorLimit(const Optics::Prescription& lens,
                                const Optics::GlassCatalogue& catalogue,
                                const LensTableParams& p,
                                LensSensorLimit* out,
                                std::string* error,
                                const std::function<bool()>& cancelled = {});

        // Whether the entries the sensor's limit probes trace at p's negative Filmback Offset, taken
        // as it is, less the probes that fail next to infinity's focus. For tests.
        static bool holdProbesTraceForTests(const Optics::Prescription& lens,
                                            const Optics::GlassCatalogue& catalogue,
                                            const LensTableParams& p,
                                            std::string* error);

        // Kernel for a signed relative defocus u = (thin-lens radius) / (thin-lens radius at
        // infinity), normalised field radius rho (1 = frame corner) and channel (0 R, 1 G, 2 B).
        // Interpolated in u and rho except the rim outline, profile, agreement and mesh, which come
        // from the nearest entry. u never interpolates across focus. Every entry whose rays reach
        // the stop keeps a spot mesh. A table with lobes gives its kernels without them, as does
        // tracePoint(): only the lookups add them.
        void kernel(double u, double rho, int channel, TracedKernel* out) const;
        // Like kernel(), but the absolute kernel is interpolated through focus, the profile blends,
        // and the rim outlines blend radially, centre and radius at each angle, so a cut moves and
        // fades in across the table. Where any of the 4 entries has a spot mesh, the meshes blend
        // too, also through focus, an entry without one taking its outline's.
        void lookup(double u, double rho, int channel, KernelLookup* out) const;

        // The same at field position (x, y), normalised like rho, in the frame of its own direction
        // from the centre (x towards the frame edge), as the radial lookups are. A radial table
        // looks up the radius; a 2D table folds the position into its quadrant and mirrors the
        // kernel back.
        void kernel(double u, double x, double y, int channel, TracedKernel* out) const;
        void lookup(double u, double x, double y, int channel, KernelLookup* out, const LobeLookup& lobes = LobeLookup()) const;

        // lookup() for a cell whose direction from the frame centre is fieldAngle (radians, +x
        // towards the frame edge, +y up). A table with lobes holds them fixed in the sensor's frame,
        // so its kernels turn with the cell's direction: they come from the field direction's own
        // frame like every lookup, and the lobes are placed in that frame here. The radial lookup
        // above leaves the lobes at fieldAngle 0. The same for a 2D table at (rho cos, rho sin).
        // The lobes are the spot's mesh, footprint, map, shift and centroid: the spot of the lobe
        // pattern at angle 0 and at a quarter period, less the plain spot, times the pattern's
        // weights (Optics::PupilTerms::lobeWeights), added to the plain spot. Where a lookup has no
        // mesh only the map and the shift carry them, which hold little of a pattern of 3 lobes or
        // more. A table with a pupil phase image moves each mesh vertex by the image at its stop
        // point, read in the sensor's frame, the same way; every lookup of such a table does so, at
        // the field direction the lookup gives.
        void lookupAtAngle(double u, double rho, int channel, double fieldAngle, KernelLookup* out, const LobeLookup& lobes = LobeLookup()) const;

        // The bake for params whose terms differ from baked's only in lobeAngle, lobesFaceCenter
        // and, for a table with phaseSlopes, the phase image, which act at lookup only: baked itself
        // when they match, else a table sharing its kernels, serial and lobe tables, whose params()
        // hold the given terms. The serial does not tell such views apart. Null for a null baked.
        static std::shared_ptr<const LensTable> withLookupTerms(const std::shared_ptr<const LensTable>& baked, const Optics::PupilTerms& terms);
        // A table built at the sensor's limit, as asked for by an offset below it: the same kernels,
        // its focusClamp() marking the sensor held.
        static std::shared_ptr<const LensTable> withSensorHeld(const std::shared_ptr<const LensTable>& atLimit);

        // For tests: one table with every term traced into it, the lobes at lobeAngle in each field
        // direction's own frame as the radial lookups leave them. No lobe tables. The phase image is
        // traced too with tracePhase, read in the field direction's frame, else dropped.
        static std::shared_ptr<const LensTable> buildTraced(const Optics::Prescription& lens,
                                                            const Optics::GlassCatalogue& catalogue,
                                                            const LensTableParams& p,
                                                            std::string* error,
                                                            bool tracePhase = false);
        // A table with lobes: the pattern at angle 0 (0) or at a quarter period (1), else null.
        const LensTable* lobePattern(int i) const { return (i == 0 ? _lobeCos : _lobeSin).get(); }

        // Whether the lens is not rotationally symmetric, and so gets a 2D field table.
        static bool anamorphic(const Optics::Prescription& lens);
        // Whether this table is the 2D grid: fieldAxis() in both x and y rather than rhoAxis().
        bool fieldGrid() const { return _fieldGrid; }
        const std::vector<double>& fieldAxis() const { return _field; }
        // The lens's paraxial squeeze (see Optics::squeeze), 1 for a rotationally symmetric lens.
        double squeeze() const { return _squeeze; }

        // Reference PSF: traces a grid x grid bundle from the object point at (u, rho) and returns
        // where the rays that pass every aperture land on the sensor, relative to the chief ray (mm,
        // x tangential). False outside the image circle.
        bool tracePoint(double u, double rho, int channel, int grid, std::vector<double>* hx, std::vector<double>* hy) const;

        // Memory the spot meshes take.
        size_t meshBytes() const { return _meshBytes; }
        int meshEntries() const { return _meshEntries; }
        // Vertices a side of every spot mesh, from params()' quality.
        int meshSize() const { return _meshN; }

        // The light a kernel may leave out past reach(): a kernel cut there keeps all but this
        // fraction of the light its lookup() draws through a round stop, at any lens character.
        static constexpr double kReachTail = 1e-4;

        // How far from its centre any lookup() puts all but kReachTail of its light, through its map
        // and shift or its spot mesh. A spot mesh's outlying vertices carry next to none of it, so
        // its own extent is no bound. absMax() is in thin-lens radii at infinity, for u within the
        // table; relEnd() is relative to the thin-lens radius, for u past its ends, where lookups
        // hold the relative kernel.
        double absMax() const { return _absMax; }
        double relEnd() const { return _relEnd; }
        // How far a lookup() at u puts all but kReachTail of its light from the kernel's centre, drawn
        // at thin-lens radius radius and radius at infinity radiusAtInfinity in one unit.
        double reach(double u,
                     double radius,
                     double radiusAtInfinity) const;
        // As reach(), of a lookup() at the field's centre alone: the on-axis kernel, which the
        // entries towards and past the frame's corners may outreach many times over.
        double axialReach(double u,
                          double radius,
                          double radiusAtInfinity) const;
        // Unique to this table among all built in the process, unlike its address.
        uint64_t serial() const { return _serial; }

        // Everything lookup() and lookupAtAngle() read, the lobe tables and the lookup terms
        // included, laid out as LensTableGpu says; built on the first call. Its hash, unlike
        // serial(), tells withLookupTerms()' views apart.
        const LensTableGpuLayout& gpuLayout() const;

        // Field maps at the focus distance, sampled uniformly over the normalised field radius
        // 0..mapRhoMax() with mapSize() samples:
        // - mapScale(c): where a point at field radius rho on the sensor comes from in the pinhole
        //   image of the same focal length, as a ratio of radii, per channel. Holds distortion, focus
        //   breathing (the ratio at the centre) and lateral colour.
        // - mapIllum(): relative illumination, 1 at the centre.
        // Empty when the lens could not be traced across the field.
        int mapSize() const { return (int)_mapIllum.size(); }
        double mapRhoMax() const { return _mapRhoMax; }
        const std::vector<double>& mapScale(int channel) const { return _mapScale[std::clamp(channel, 0, 2)]; }
        // The 2D table's same maps along the y axis, where mapScale() is along x: they image with the
        // lens's y focal length. Empty for a radial table, whose one curve serves both axes.
        const std::vector<double>& mapScaleY(int channel) const { return _mapScaleY[std::clamp(channel, 0, 2)]; }
        bool perAxisMaps() const { return !_mapScaleY[1].empty(); }
        // The chief ray's transverse slope in object space, at the focus distance, for a lookup at
        // field position (x, y) in field radii (a radial lookup's rho along its direction), from the
        // green map: where the object point sits over how far it is. The pinhole's x and y over the
        // focal length when the maps are empty.
        void chiefSlope(double x, double y, double* slopeX, double* slopeY) const;
        const std::vector<double>& mapIllum() const { return _mapIllum; }
        // The light the centre passes at the table's f-number, as a fraction of what the lens's widest
        // stop passes from the same point: mapIllum() is relative to the centre, this is what
        // stopping down takes away. 1 when the field maps are empty.
        double mapExposure() const { return _mapExposure; }

        // Clamped to the lens's widest stop.
        double effectiveFNumber() const { return _fNumber; }
        double widestFNumber() const { return _widestF; }
        // Last vertex to the best-focus image plane.
        double backFocusMm() const { return _bfd; }
        // The best-focus image plane, z from the first vertex of the scaled lens in mm.
        double sensorZ() const { return _sensorZ; }
        // Set when params()' focus is out of the lens's reach and the table is built at the
        // nearest focus it reaches instead.
        const LensFocusClamp& focusClamp() const { return _focusClamp; }
        // The thin-lens blur radius on the sensor of a point at infinity, from params()' f-number.
        // Signed as u: negative for a virtual focus, where infinity is on the near side of it.
        double thinLensRadiusAtInfinityMm() const { return _rInfMm; }
        bool chromatic() const { return _chromatic; }
        // Annuli in every kernel's density profile: TracedKernel::kRings, more when zonal ripple's
        // rings are finer than that many can hold.
        int profileRings() const { return _rings; }
        const LensTableParams& params() const { return _p; }
        // u = r / thinLensRadiusAtInfinityMm(), r the signed thin-lens radius: (-inf, 1) for a real
        // focus, past 1 for a virtual one.
        const std::vector<double>& uAxis() const { return _u; }
        const std::vector<double>& rhoAxis() const { return _rho; }
        // Entries that could not be traced; they hold the outermost traced field position, or a
        // thin-lens disc. Dark entries are not among them.
        int failedEntries() const { return _failChief + _failSample + _failFit; }
        int failedChief() const { return _failChief; }
        int failedSample() const { return _failSample; }
        int failedFit() const { return _failFit; }
        // Failed entries whose field position lies within rho field radii of the centre.
        int failedEntriesWithin(double rho) const;
        // Entries where the rims block every ray that would reach the stop, within rho field radii of
        // the centre.
        int darkEntriesWithin(double rho) const;
        // Dark entries inside the centred rectangle of the given half sizes in mm on the sensor.
        int darkEntriesInFrame(double halfWidthMm, double halfHeightMm) const;
        // Whether build()'s gridTracer traced the sampling grids, rather than the build itself.
        bool gridsFromTracer() const { return _gridsFromTracer; }
        // How many entries the gridTracer traced, how many it failed that the build then traced for
        // itself, and how many of those the build could trace. Entries it left to the build are in none
        // of them, and the lobe pattern tables have their own.
        int pointsFromTracer() const { return _tracerPoints; }
        int pointsRetried() const { return _retriedPoints; }
        int pointsMissed() const { return _missedPoints; }

    private:
        friend struct LensTableBuilder;

        static std::shared_ptr<LensTable> buildTable(const Optics::Prescription& lens,
                                                     const Optics::GlassCatalogue& catalogue,
                                                     const LensTableParams& p,
                                                     std::string* error,
                                                     const std::function<bool()>& cancelled,
                                                     const LensGridTracer& gridTracer);
        // build() for params without a phase image: the plain table, or with lobes it and the lobe tables.
        static std::shared_ptr<LensTable> buildWithLobes(const Optics::Prescription& lens,
                                                         const Optics::GlassCatalogue& catalogue,
                                                         const LensTableParams& p,
                                                         std::string* error,
                                                         const std::function<bool()>& cancelled,
                                                         const LensGridTracer& gridTracer);
        // absMax() and relEnd() of the table without its phase image, plus the most the image can
        // move a landing. Only for a table built with phaseSlopes.
        void widenReachForPhase();
        // The lookups of this table alone, without the lobes.
        void lookupPlain(double u, double rho, int channel, KernelLookup* out) const;
        // The same on the 2D grid. With lobeW, the lobes' weights (wc, ws) in the lookup's own frame,
        // each entry gets its lobes in its own frame before it is turned into the lookup's and
        // blended, so the entries' patterns agree in the sensor's frame.
        void lookupPlain(double u, double x, double y, int channel, KernelLookup* out, const double* lobeW = nullptr) const;
        // The weights (wc, ws) of the lobe patterns for a lookup at field direction fieldAngle and
        // radius rho, in that direction's frame.
        void lobeWeightsAt(double rho, double fieldAngle, const LobeLookup& lobes, double* w) const;
        // Moves the mesh of a lookup at field direction fieldAngle by the pupil phase image.
        void addPhase(double fieldAngle, const LobeLookup& lobes, KernelLookup* out) const;
        // Adds the lobes at weights (wc, ws) to a plain lookup, given the same lookup from the two
        // lobe tables: the lobe terms are linear in the sensor plane's shift, so a lobe pattern at
        // any orientation is the plain spot plus wc times the cosine pattern's offset from it and ws
        // times the sine pattern's.
        static void addLobes(double wc, double ws, const KernelLookup& cosine, const KernelLookup& sine, KernelLookup* out);
        // Set when the params' terms have lobes: tables built with the lobe pattern at angle 0 and at
        // a quarter of a period, in the field direction's frame, and every other term as the plain
        // table. The plain table's own bake has no lobes.
        std::shared_ptr<const LensTable> _lobeCos, _lobeSin;

        // Appends this table's block to words; false when an axis is longer than
        // LensTableGpu::kMaxAxis.
        bool appendGpuBlock(std::vector<uint32_t>* words) const;
        struct GpuLayoutCache {
            std::once_flag once;
            LensTableGpuLayout layout;
        };
        // Not shared with a copy whose lookup terms differ: withLookupTerms() gives each view its own.
        std::shared_ptr<GpuLayoutCache> _gpuLayout = std::make_shared<GpuLayoutCache>();

        LensTableParams _p;
        double _fNumber = 2.8, _widestF = 1., _bfd = 0., _sensorZ = 0., _rInfMm = 0.;
        LensFocusClamp _focusClamp;
        bool _chromatic = false;
        int _rings = TracedKernel::kRings;
        int _failChief = 0, _failSample = 0, _failFit = 0;
        // Per entry, laid out as _k.
        std::vector<uint8_t> _entryFailed, _entryDark;
        int countEntries(const std::vector<uint8_t>& flags, const std::function<bool(double, double)>& inside) const;
        bool _gridsFromTracer = false;
        int _tracerPoints = 0, _retriedPoints = 0, _missedPoints = 0;
        double _absMax = 0., _relEnd = 0.;
        // With phaseSlopes: the reach before the phase image widens it, and the largest slope component.
        double _plainAbsMax = 0., _plainRelEnd = 0., _slopeMax = 0.;
        // Per u row, the most any entry of the row reaches, as absMax() is of all of them, and the
        // most its map and shift alone do. _plainRowReach is _rowReach before the phase image.
        std::vector<double> _rowReach, _rowMapReach, _plainRowReach;
        // As the above, of the entries at the field's centre alone.
        double _axialAbsMax = 0., _axialRelEnd = 0., _plainAxialAbsMax = 0., _plainAxialRelEnd = 0.;
        std::vector<double> _rowAxialReach, _rowAxialMapReach, _plainRowAxialReach;
        uint64_t _serial = 0;
        size_t _meshBytes = 0;
        int _meshEntries = 0;
        int _meshN = TracedKernel::kMeshHigh;
        // (channel, u, image position x and y mm, grid, reach in stop radii, PointRays*) -> 0, or
        // 1 / 2 when the chief ray or the sampling fails. The rays are in the frame of the
        // position's direction.
        std::function<int(int, double, double, double, int, double, void*)> _sampler;
        std::vector<double> _u, _rho;
        // [channel][u][rho], or for a 2D table [channel][u][y][x] over _field; shared by
        // withLookupTerms()' tables.
        std::shared_ptr<std::vector<TracedKernel>> _k = std::make_shared<std::vector<TracedKernel>>();
        bool _fieldGrid = false;
        std::vector<double> _field;
        size_t _perU = 0;
        double _squeeze = 1.;
        double _mapRhoMax = 1.;
        std::vector<double> _mapScale[3], _mapScaleY[3], _mapIllum;
        double _mapExposure = 1.;

        // rho beyond the frame corner held at the last field radius, over the two u rows iu and iu + 1,
        // whose kernel passes light; rho when none does or when rho is within the corner.
        double withinImageCircle(int channel, int iu, double rho) const;

        const TracedKernel& at(int ch, int iu, int ir) const { return (*_k)[((size_t)ch * _u.size() + iu) * _perU + ir]; }
        const TracedKernel& at(int ch, int iu, int ix, int iy) const { return at(ch, iu, iy * (int)_field.size() + ix); }

        // Blends n entries with weights w; row[j] is entry j's u row, iu or iu + 1.
        void blendKernel(int n, const TracedKernel* const* k, const double* w, TracedKernel* out) const;
        void blendLookup(double u, int n, const TracedKernel* const* k, const double* w, const int* row, KernelLookup* out) const;
    };

} // namespace LensTrace
} // namespace Natron

#endif // Engine_Nodes_Filter_LensTable_h
