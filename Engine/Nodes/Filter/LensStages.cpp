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
        _breathing[0] = ratioPower(breathing, a.breathingX);
        _breathing[1] = ratioPower(breathing, a.breathingY);
        for (int c = 0; c < 3; ++c) {
            const std::vector<double>& sc = table.mapScale(c);
            _scale[c].resize(n);
            for (int i = 0; i < n; ++i) {
                _scale[c][i] = ratioPower(green[i] / breathing, a.distortion) * ratioPower(sc[i] / green[i], a.lateralCA);
            }
        }

        _curve = table.mapIllum();
        if (a.vignettingMode == LensVignettingMode::Absolute) {
            for (double& g : _curve) {
                g *= table.mapExposure();
            }
        }
        _vignetting = a.vignetting;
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
            for (int c = 0; c < 3; ++c) {
                const std::vector<double>& sc = _scale[c];
                for (int i = 0; i + 1 < n; ++i) {
                    const double r0 = i * step;
                    const double slope = (sc[i + 1] - sc[i]) / step;
                    const double base = sc[i] - slope * r0;
                    for (double b : _breathing) {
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
                    const double s = radialScale(c, r);
                    _maxDisplacement = std::max({ _maxDisplacement, std::fabs(r * (_breathing[0] * s - 1.)), std::fabs(r * (_breathing[1] * s - 1.)) });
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

    void
    LensStages::sourceOffset(int channel,
                             double x,
                             double y,
                             double* sx,
                             double* sy) const
    {
        const double s = radialScale(channel, std::hypot(x, y));
        *sx = x * _breathing[0] * s;
        *sy = y * _breathing[1] * s;
    }

    double
    LensStages::illumination(double rho) const
    {
        if (!_vignettes) {
            return 1.;
        }
        // The curve is read further out than rho, so it falls off sooner, and agrees with it at the corner.
        const double r = std::min(std::max(1., _coverage), _coverage * std::max(0., rho));
        const double eff = _spread > 0. ? std::pow(r, 1. / (1. + _spread)) : r;

        return 1. + _vignetting * (sample(_curve, _rhoMax, eff) - 1.);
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
