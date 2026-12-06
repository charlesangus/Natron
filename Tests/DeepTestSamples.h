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

#ifndef Tests_DeepTestSamples_h
#define Tests_DeepTestSamples_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/RectI.h"

namespace DeepTestSamples {

NATRON_NAMESPACE_USING

struct ReadSample {
    float z;
    float zback;
    std::map<std::string, float> values;

    float value(const std::string& name) const
    {
        const std::map<std::string, float>::const_iterator found = values.find(name);

        return (found == values.end()) ? 0.f : found->second;
    }
};

// The samples of (x, y) in storage order; none outside the image.
inline std::vector<ReadSample>
samplesAt(const DeepImage& image,
          int x,
          int y)
{
    std::vector<ReadSample> out;
    std::vector<std::string> names;
    std::vector<DeepSample> samples;

    if (!image.getBounds().contains(x, y) || !DeepFlatten::getSamplesAtPixel(image, x, y, &names, &samples)) {
        return out;
    }
    for (std::size_t s = 0; s < samples.size(); ++s) {
        ReadSample sample;
        sample.z = samples[s].z;
        sample.zback = samples[s].zback;
        for (std::size_t c = 0; c < names.size(); ++c) {
            sample.values[names[c]] = samples[s].channels[c];
        }
        out.push_back(sample);
    }

    return out;
}

} // namespace DeepTestSamples

#endif // Tests_DeepTestSamples_h
