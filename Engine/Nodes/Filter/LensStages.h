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
 * The image-space stages of a traced lens, built from the field maps of a LensTable: distortion,
 * focus breathing and lateral colour as one source-position map per colour channel, and relative
 * illumination as a gain on colour. Each amount scales its effect from none (0) to the real lens (1),
 * geometrically for the ratios and linearly for the gain.
 *
 * A 2D table has a map per axis: the source x follows the x axis's maps and the source y the y
 * axis's, each read at the position's field radius.
 *
 * Positions are in units of the frame's corner radius from the optical centre (the table's field
 * radius rho, 1 = corner), x to the right and y up.
 */

#ifndef Engine_Nodes_Filter_LensStages_h
#define Engine_Nodes_Filter_LensStages_h

#include <algorithm>
#include <cmath>
#include <vector>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensTable.h"

namespace Natron {
namespace LensTrace {

    enum class LensVignettingMode {
        // The physical falloff with the centre held at the source exposure.
        Relative,
        // The traced light loss, including what the iris and the other rims mask and what stopping
        // down takes away.
        Absolute,
    };

    struct LensStageAmounts {
        // 0..1
        double distortion = 0.;
        // Per axis, -1..2: 1 is the real lens, negative inverts.
        double breathingX = 0., breathingY = 0.;
        // 0..1
        double lateralCA = 0.;
        // 0..1
        double vignetting = 0.;
        // 0..4: pulls the falloff towards the centre, the corner value unchanged.
        double vignettingSpread = 0.;
        LensVignettingMode vignettingMode = LensVignettingMode::Relative;
        // 0..2: multiplies a pixel's field radius before the vignetting reads it, as the traced lens's kernels are.
        double coverage = 1.;
        // The plate is already desqueezed by the table's squeeze (see LensTable::squeeze()): field
        // positions are read along x that much closer to the centre, as on the lens's sensor.
        bool desqueezed = false;
        // The aperture map's mean transmission per colour channel, which Absolute vignetting takes from
        // the light along with the traced loss; 1 for an open aperture.
        double apertureTint[3] = { 1., 1., 1. };
        // A filter in front of the lens. In the physical vignetting modes the mean of its transmission
        // over each field position's rays joins the illumination, scaled by frontFilterShading: 1 the
        // full falloff, 0 the filter's shape alone. Needs a table built with
        // LensTableParams::frontFootprint unless the filter sits at the stop.
        BokehFrontFilter frontFilter;
        double frontFilterShading = 1.;
    };

    class LensStages {
    public:
        // Every stage is a no-op when the table's field maps are empty.
        LensStages(const LensTable& table,
                   const LensStageAmounts& amounts);

        // No stage changes the image, so a caller skips the resampling pass.
        bool isIdentity() const { return !warps() && !vignettes(); }
        bool warps() const { return _warps; }
        bool vignettes() const { return _vignettes; }

        // Where output position (x, y) takes its colour from, for channel 0 R, 1 G, 2 B.
        void sourceOffset(int channel,
                          double x,
                          double y,
                          double* sx,
                          double* sy) const;
        // Source radius over output radius from distortion and lateral colour, at output field radius rho.
        double radialScale(int channel,
                           double rho) const;
        // Source radius over output radius along y where it differs from radialScale()'s along x, which is
        // the case for a table with per-axis maps.
        double radialScaleY(int channel,
                            double rho) const;
        // The field radius of output position (x, y) that the maps and illumination() read.
        double fieldRadius(double x,
                           double y) const
        {
            return std::hypot(x / _desqueeze, y);
        }
        bool perAxis() const { return _perAxis; }
        // The factor field positions are shortened along x by, 1 unless the plate is desqueezed.
        double desqueeze() const { return _desqueeze; }
        // Factors of the source offset along x and y from breathing.
        double breathingScaleX() const { return _breathing[0]; }
        double breathingScaleY() const { return _breathing[1]; }
        // Colour gain at a pixel's field radius rho, read at the coverage's multiple of it, without the
        // front filter's shading. channel, 0 red, 1 green, 2 blue, also takes the aperture's tint; any
        // other channel does not.
        double illumination(double rho,
                            int channel = -1) const;
        // illumination() at output position (x, y), with the front filter's shading there: a filter
        // that is not round-symmetric shades each side of the frame differently.
        double illuminationAt(double x,
                              double y,
                              int channel = -1) const;
        // The factor illumination() applies for a colour channel's aperture tint, whatever the radius.
        double tintGain(int channel) const;
        // The farthest any source position lies from its output position, over the frame. Past the
        // frame the displacement keeps growing, so the stages' pass holds it to this.
        double maxDisplacement() const { return _maxDisplacement; }

        // What radialScale() and illumination() interpolate, for a device that samples them the same
        // way: values at knots evenly spaced over field radius 0 .. rhoMax(), empty without the maps.
        double rhoMax() const { return _rhoMax; }
        const std::vector<double>& scaleKnots(int channel) const { return _scale[std::clamp(channel, 0, 2)]; }
        // The y axis's knots; the same as scaleKnots() without per-axis maps.
        const std::vector<double>& scaleKnotsY(int channel) const { return _scaleY[std::clamp(channel, 0, 2)]; }
        std::vector<double> illuminationKnots() const;
        // illumination() reads the knots at r^(1 / (1 + vignettingSpread())), r being min(max(1, coverage), coverage * rho).
        double vignettingSpread() const { return _spread; }
        double coverage() const { return _coverage; }
        // The vignetting amount that illuminationKnots() carry.
        double vignettingAmount() const { return _vignetting; }
        // The front filter's shading, which illuminationAt() multiplies the curve by before the
        // vignetting amount scales it: kShadingSize x kShadingSize values, rows along y, over
        // -shadingExtent() .. shadingExtent() in both axes of the position the curve is read at, the
        // output position's direction (x divided by desqueeze()) at the radius the curve is read at.
        // Empty without a front filter that shades.
        static const int kShadingSize = 33;
        const std::vector<double>& shadingKnots() const { return _shading; }
        double shadingExtent() const { return _shadingExtent; }

    private:
        static double sample(const std::vector<double>& v,
                             double rhoMax,
                             double rho);
        double shadingAt(double qx,
                         double qy) const;

        bool _warps = false, _vignettes = false;
        double _rhoMax = 1.;
        double _breathing[2] = { 1., 1. };
        std::vector<double> _scale[3], _scaleY[3];
        bool _perAxis = false;
        double _desqueeze = 1.;
        std::vector<double> _curve;
        std::vector<double> _shading;
        double _shadingExtent = 1.;
        double _vignetting = 0., _spread = 0., _coverage = 1.;
        double _tint[3] = { 1., 1., 1. };
        double _maxDisplacement = 0.;
    };

} // namespace LensTrace
} // namespace Natron

#endif // Engine_Nodes_Filter_LensStages_h
