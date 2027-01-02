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

#include "Engine/Nodes/Filter/LensStages.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace Natron {
namespace LensTrace {

    namespace {

        double
        ratioPower(double ratio,
                   double amount)
        {
            return (ratio > 0. && std::isfinite(ratio)) ? std::pow(ratio, amount) : 1.;
        }

    } // namespace

    double
    LensStages::sample(const std::vector<double>& v,
                       double rhoMax,
                       double rho)
    {
        if (v.empty()) {
            return 1.;
        }
        const double f = std::clamp(rho / rhoMax, 0., 1.) * (v.size() - 1);
        const size_t i = std::min(v.size() - 2, (size_t)f);

        return v[i] + (f - i) * (v[i + 1] - v[i]);
    }

    LensStages::LensStages(const LensTable& table,
                           const LensStageAmounts& a)
    {
        const bool haveMaps = table.mapSize() >= 2;
        _warps = haveMaps && (a.distortion != 0. || a.breathingX != 0. || a.breathingY != 0. || a.lateralCA != 0.);
        _vignettes = haveMaps && a.vignetting != 0.;
        _coverage = std::isfinite(a.coverage) ? std::clamp(a.coverage, 0., 2.) : 1.;
        if (!haveMaps) {
            return;
        }
        const int n = table.mapSize();
        _rhoMax = table.mapRhoMax();

        // The maps are the pinhole image's radius over the sensor's, which at the centre is the lens's
        // focal length at the focus distance against the nominal one at infinity.
        const std::vector<double>& green = table.mapScale(1);
        const double breathing = green[0];
        _perAxis = table.perAxisMaps() && (table.mapScaleY(1).size() == green.size());
        _desqueeze = (a.desqueezed && table.squeeze() > 0. && std::isfinite(table.squeeze())) ? table.squeeze() : 1.;
        const std::vector<double>& greenY = _perAxis ? table.mapScaleY(1) : green;
        const double breathingY = greenY[0];
        _breathing[0] = ratioPower(breathing, a.breathingX);
        _breathing[1] = ratioPower(breathingY, a.breathingY);
        for (int c = 0; c < 3; ++c) {
            const std::vector<double>& sc = table.mapScale(c);
            _scale[c].resize(n);
            for (int i = 0; i < n; ++i) {
                _scale[c][i] = ratioPower(green[i] / breathing, a.distortion) * ratioPower(sc[i] / green[i], a.lateralCA);
            }
            if (_perAxis) {
                const std::vector<double>& scY = table.mapScaleY(c);
                _scaleY[c].resize(n);
                for (int i = 0; i < n; ++i) {
                    _scaleY[c][i] = ratioPower(greenY[i] / breathingY, a.distortion) * ratioPower(scY[i] / greenY[i], a.lateralCA);
                }
            } else {
                _scaleY[c] = _scale[c];
            }
        }

        _curve = table.mapIllum();
        if (a.vignettingMode == LensVignettingMode::Absolute) {
            for (double& g : _curve) {
                g *= table.mapExposure();
            }
        }
        // The filter's mean transmission over the rays of each field position, on a grid over the
        // positions the curve is read at, from the kernels' lookups there with the chief ray's slope
        // at each: it multiplies the curve, so the vignetting amount, the spread and the coverage act
        // on it as on the lens's own falloff. Relative mode holds the centre at the source exposure.
        const double shading = std::isfinite(a.frontFilterShading) ? std::clamp(a.frontFilterShading, 0., 1.) : 1.;
        if (_vignettes && (shading > 0.) && a.frontFilter.active() && (a.frontFilter.atStop || table.params().frontFootprint) && (_curve.size() == (size_t)n)) {
            std::unique_ptr<KernelLookup> lookup(new KernelLookup());
            const int g = kShadingSize;
            _shadingExtent = std::max(1., _coverage);
            std::vector<double> mean((size_t)g * g, 1.);
            for (int j = 0; j < g; ++j) {
                for (int i = 0; i < g; ++i) {
                    const double qx = _shadingExtent * (2. * i / (g - 1) - 1.);
                    const double qy = _shadingExtent * (2. * j / (g - 1) - 1.);
                    if (table.fieldGrid()) {
                        table.lookup(0., qx, qy, 1, lookup.get());
                    } else {
                        table.lookup(0., std::hypot(qx, qy), 1, lookup.get());
                    }
                    double slopeX = 0.;
                    double slopeY = 0.;
                    table.chiefSlope(qx, qy, &slopeX, &slopeY);
                    mean[(size_t)j * g + i] = BokehKernel::frontFilterMean(*lookup, a.frontFilter, qx, qy, slopeX, slopeY);
                }
            }
            const double centre = mean[(size_t)(g / 2) * g + g / 2];
            const double reference = (a.vignettingMode == LensVignettingMode::Relative) && (centre > 1e-9) ? centre : 1.;
            _shading.resize(mean.size());
            for (std::size_t k = 0; k < mean.size(); ++k) {
                _shading[k] = 1. + shading * (mean[k] / reference - 1.);
            }
        }
        _vignetting = a.vignetting;
        if (a.vignettingMode == LensVignettingMode::Absolute) {
            for (int c = 0; c < 3; ++c) {
                _tint[c] = std::isfinite(a.apertureTint[c]) ? std::max(0., a.apertureTint[c]) : 1.;
            }
        }
        _spread = std::max(0., a.vignettingSpread);

        // The frame's corner is at radius 1, so the maximum is over the quarter disc. The squared
        // displacement is linear in cos^2 at a given radius, so it peaks on an axis; there it is
        // r (b s(r) - 1), quadratic between knots, so it peaks at a knot, at r = 1, or where it turns.
        if (_warps) {
            std::vector<double> radii { 0., 1. };
            const double step = _rhoMax / (n - 1);
            for (int i = 0; (i < n) && (i * step < 1.); ++i) {
                radii.push_back(i * step);
            }
            for (int axis = 0; axis < 2; ++axis) {
                const double b = _breathing[axis];
                for (int c = 0; c < 3; ++c) {
                    const std::vector<double>& sc = axis == 0 ? _scale[c] : _scaleY[c];
                    for (int i = 0; i + 1 < n; ++i) {
                        const double r0 = i * step;
                        const double slope = (sc[i + 1] - sc[i]) / step;
                        const double base = sc[i] - slope * r0;
                        if (b * slope != 0.) {
                            const double turn = -(b * base - 1.) / (2. * b * slope);
                            if ((turn > r0) && (turn < r0 + step) && (turn < 1.)) {
                                radii.push_back(turn);
                            }
                        }
                    }
                }
            }
            for (int c = 0; c < 3; ++c) {
                for (double r : radii) {
                    const double sx = radialScale(c, r);
                    const double sy = radialScaleY(c, r);
                    _maxDisplacement = std::max({ _maxDisplacement, std::fabs(r * (_breathing[0] * sx - 1.)), std::fabs(r * (_breathing[1] * sy - 1.)) });
                }
            }
            // A desqueezed plate reads x's maps at a shorter radius, so the peak is no longer on an axis
            // and a knot sits at dq times its radius there.
            if (_desqueeze != 1.) {
                std::vector<double> scanned = radii;
                for (double r : radii) {
                    scanned.push_back(std::min(1., r * _desqueeze));
                }
                for (int c = 0; c < 3; ++c) {
                    for (double r : scanned) {
                        for (int k = 0; k <= 32; ++k) {
                            const double angle = 1.5707963267948966 * k / 32.;
                            double ox = 0., oy = 0.;
                            const double x = r * std::cos(angle), y = r * std::sin(angle);
                            sourceOffset(c, x, y, &ox, &oy);
                            _maxDisplacement = std::max(_maxDisplacement, std::hypot(ox - x, oy - y));
                        }
                    }
                }
            }
        }
    }

    double
    LensStages::radialScale(int channel,
                            double rho) const
    {
        return _warps ? sample(_scale[std::clamp(channel, 0, 2)], _rhoMax, rho) : 1.;
    }

    double
    LensStages::radialScaleY(int channel,
                             double rho) const
    {
        return _warps ? sample(_scaleY[std::clamp(channel, 0, 2)], _rhoMax, rho) : 1.;
    }

    void
    LensStages::sourceOffset(int channel,
                             double x,
                             double y,
                             double* sx,
                             double* sy) const
    {
        const double rho = fieldRadius(x, y);
        const double s = radialScale(channel, rho);
        *sx = x * _breathing[0] * s;
        *sy = y * _breathing[1] * (_perAxis ? radialScaleY(channel, rho) : s);
    }

    double
    LensStages::illumination(double rho,
                             int channel) const
    {
        if (!_vignettes) {
            return 1.;
        }
        // The curve is read further out than rho, so it falls off sooner, and agrees with it at the corner.
        const double r = std::min(std::max(1., _coverage), _coverage * std::max(0., rho));
        const double eff = _spread > 0. ? std::pow(r, 1. / (1. + _spread)) : r;

        const double gain = 1. + _vignetting * (sample(_curve, _rhoMax, eff) - 1.);

        return ((channel >= 0) && (channel < 3)) ? gain * tintGain(channel) : gain;
    }

    double
    LensStages::illuminationAt(double x,
                               double y,
                               int channel) const
    {
        if (!_vignettes || _shading.empty()) {
            return illumination(fieldRadius(x, y), channel);
        }
        const double px = x / _desqueeze;
        const double rho = std::hypot(px, y);
        const double r = std::min(std::max(1., _coverage), _coverage * rho);
        const double eff = _spread > 0. ? std::pow(r, 1. / (1. + _spread)) : r;
        const double toEff = rho > 0. ? eff / rho : 0.;

        const double gain = 1. + _vignetting * (sample(_curve, _rhoMax, eff) * shadingAt(px * toEff, y * toEff) - 1.);

        return ((channel >= 0) && (channel < 3)) ? gain * tintGain(channel) : gain;
    }

    double
    LensStages::shadingAt(double qx,
                          double qy) const
    {
        const int g = kShadingSize;
        const double fx = std::clamp(0.5 * (qx / _shadingExtent + 1.), 0., 1.) * (g - 1);
        const double fy = std::clamp(0.5 * (qy / _shadingExtent + 1.), 0., 1.) * (g - 1);
        const int i = std::min(g - 2, (int)fx);
        const int j = std::min(g - 2, (int)fy);
        const double tx = fx - i;
        const double ty = fy - j;
        const double* row0 = &_shading[(size_t)j * g + i];
        const double* row1 = row0 + g;
        const double bottom = row0[0] + tx * (row0[1] - row0[0]);
        const double top = row1[0] + tx * (row1[1] - row1[0]);

        return bottom + ty * (top - bottom);
    }

    double
    LensStages::tintGain(int channel) const
    {
        return ((channel >= 0) && (channel < 3)) ? 1. + _vignetting * (_tint[channel] - 1.) : 1.;
    }

    std::vector<double>
    LensStages::illuminationKnots() const
    {
        std::vector<double> knots(_curve.size());
        for (std::size_t i = 0; i < _curve.size(); ++i) {
            knots[i] = 1. + _vignetting * (_curve[i] - 1.);
        }

        return knots;
    }

} // namespace LensTrace
} // namespace Natron
