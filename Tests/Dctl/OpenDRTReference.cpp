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

#include "OpenDRTReference.h"

#include <cmath>

namespace dctl {

std::vector<float3>
openDrtSamples()
{
    std::vector<float3> samples = syntheticSamples();
    const double purities[] = { 0.25, 0.5, 0.75, 1.0 };
    const int stops[] = { -6, -3, 0, 3, 6 };
    for (int h = 0; h < 36; ++h) {
        // A fully pure hexcone colour at value 1, so the ring crosses the primaries and
        // secondaries as well as the hues between them.
        const double sector = h * 10.0 / 60.0;
        const int i = static_cast<int>(std::floor(sector));
        const double f = sector - i;
        double hue[3] = { 0.0, 0.0, 0.0 };
        const auto setHue = [&hue](double r, double g, double b) {
            hue[0] = r;
            hue[1] = g;
            hue[2] = b;
        };
        switch (i) {
        case 0:
            setHue(1.0, f, 0.0);
            break;
        case 1:
            setHue(1.0 - f, 1.0, 0.0);
            break;
        case 2:
            setHue(0.0, 1.0, f);
            break;
        case 3:
            setHue(0.0, 1.0 - f, 1.0);
            break;
        case 4:
            setHue(f, 0.0, 1.0);
            break;
        default:
            setHue(1.0, 0.0, 1.0 - f);
            break;
        }
        for (double purity : purities) {
            for (int stop : stops) {
                const double exposure = 0.18 * std::ldexp(1.0, stop);
                float rgb[3];
                for (int c = 0; c < 3; ++c) {
                    rgb[c] = static_cast<float>(exposure * (1.0 - purity + purity * hue[c]));
                }
                samples.push_back(make_float3(rgb[0], rgb[1], rgb[2]));
            }
        }
    }
    return samples;
}

} // namespace dctl
