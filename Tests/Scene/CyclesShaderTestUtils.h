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

#ifndef NATRON_TESTS_SCENE_CYCLESSHADERTESTUTILS_H
#define NATRON_TESTS_SCENE_CYCLESSHADERTESTUTILS_H

// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <map>
#include <string>

#include <pxr/base/vt/value.h>

#include "CyclesTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/Nodes/Scene/CyclesAovs.h"

NATRON_NAMESPACE_ENTER

namespace CyclesShaderTestUtils {
// A tilted grid of 48 x 48 quads, 4 x 4 units, with st running 0..1 along x and y, seen from /Cam
// at (0, 0, 10) under a distant light; the grid spans pixels 8..40 across a 48 pixel frame.
const char* const kPlaneFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-shaders.usda";
// A closed 3 x 3 x 3 box at the origin, turned to show three faces, under the same camera and light.
const char* const kBoxFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-shaders-box.usda";
using ShaderRenderTestUtils::DelegateWarnings;
using ShaderRenderTestUtils::kBox;
using ShaderRenderTestUtils::kCamera;
using ShaderRenderTestUtils::kMaterialPath;
using ShaderRenderTestUtils::kPlane;
using ShaderRenderTestUtils::kSamples;
using ShaderRenderTestUtils::kSize;
using ShaderRenderTestUtils::meanDifference;
using ShaderRenderTestUtils::pixelAt;

typedef ShaderRenderTestUtils::ShaderRender CyclesRender;

class CyclesShaderTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    CyclesShaderTest()
        : ShaderRenderTest(kRenderDelegateCyclesId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return CyclesTestUtils::fixedSampling(kSamples);
    }
};
} // namespace CyclesShaderTestUtils

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_CYCLESSHADERTESTUTILS_H
