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

#ifndef NATRON_TESTS_SCENE_GEOMETRYSETTINGSRENDERTESTUTILS_H
#define NATRON_TESTS_SCENE_GEOMETRYSETTINGSRENDERTESTUTILS_H

// Helpers for the render checks of USDRenderGeometrySettings on scene-geometry-settings.usda.
// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <algorithm>
#include <cmath>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/camera.h>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/USDRenderGeometrySettings.h"

namespace GeometrySettingsRenderTestUtils {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-geometry-settings.usda";
const char* const kCamera = "/World/Cam";
const char* const kBall = "/World/Ball";
const char* const kGround = "/World/Ground";
const int kWidth = 320;
const int kHeight = 180;

// Pixel bounds, inclusive, with rows counted from the bottom as the renders read them.
struct Region {
    int x0 = 0;
    int y0 = 0;
    int x1 = -1;
    int y1 = -1;
};

inline std::ostream&
operator<<(std::ostream& out,
           const Region& region)
{
    return out << "x " << region.x0 << ".." << region.x1 << ", rows from the bottom " << region.y0 << ".." << region.y1;
}

// The pixels the world-space box lo..hi covers through the fixture's camera; false after a gtest failure.
inline bool
projectedRegion(const PXR_NS::GfVec3d& lo,
                const PXR_NS::GfVec3d& hi,
                Region* out)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(std::string(kFixture));
    if (!stage) {
        ADD_FAILURE() << "cannot open " << kFixture;

        return false;
    }
    const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath(kCamera)));
    if (!camera) {
        ADD_FAILURE() << kFixture << " has no camera " << kCamera;

        return false;
    }
    const PXR_NS::GfFrustum frustum = camera.GetCamera(PXR_NS::UsdTimeCode::Default()).GetFrustum();
    const PXR_NS::GfMatrix4d worldToNdc = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    double minX = kWidth, minY = kHeight, maxX = -1., maxY = -1.;
    for (int corner = 0; corner < 8; ++corner) {
        const PXR_NS::GfVec3d world((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
        const PXR_NS::GfVec3d ndc = worldToNdc.Transform(world);
        const double x = (ndc[0] * 0.5 + 0.5) * kWidth;
        const double y = (ndc[1] * 0.5 + 0.5) * kHeight;
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }
    out->x0 = std::max(0, (int)std::floor(minX));
    out->x1 = std::min(kWidth - 1, (int)std::ceil(maxX));
    out->y0 = std::max(0, (int)std::floor(minY));
    out->y1 = std::min(kHeight - 1, (int)std::ceil(maxY));
    if ((out->x1 - out->x0 < 4) || (out->y1 - out->y0 < 4)) {
        ADD_FAILURE() << "the box projects to almost nothing in the frame: " << *out;

        return false;
    }

    return true;
}

// A box well inside the ball, so its pixels are all ball.
inline bool
ballRegion(Region* out)
{
    return projectedRegion(PXR_NS::GfVec3d(-0.4, 0.6, -0.4), PXR_NS::GfVec3d(0.4, 1.4, 0.4), out);
}

// Ground to the right of the ball, in the umbra of its shadow from the key light and clear of the
// ball itself from the camera.
inline bool
shadowRegion(Region* out)
{
    return projectedRegion(PXR_NS::GfVec3d(1., 0., -0.4), PXR_NS::GfVec3d(2.2, 0.01, 0.4), out);
}

// Ground at the front left, lit by the key light and far from the ball.
inline bool
openGroundRegion(Region* out)
{
    return projectedRegion(PXR_NS::GfVec3d(-3.5, 0., 1.), PXR_NS::GfVec3d(-2., 0.01, 3.), out);
}

// The mean over region of the channels first..last of a frame with channels values per pixel.
inline double
regionChannelMean(const std::vector<float>& pixels,
                  int channels,
                  const Region& region,
                  int first,
                  int last)
{
    if (pixels.size() != (std::size_t)kWidth * (std::size_t)kHeight * (std::size_t)channels) {
        ADD_FAILURE() << "a frame has " << pixels.size() << " values, not " << channels << " per pixel";

        return -1.;
    }
    double sum = 0.;
    std::size_t count = 0;
    for (int y = region.y0; y <= region.y1; ++y) {
        for (int x = region.x0; x <= region.x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * (std::size_t)channels;
            for (int c = first; c <= last; ++c) {
                sum += pixels[at + (std::size_t)c];
                ++count;
            }
        }
    }

    return count ? sum / (double)count : -1.;
}

// The mean of the colour channels of an RGBA frame over region.
inline double
regionMean(const std::vector<float>& rgba,
           const Region& region)
{
    return regionChannelMean(rgba, 4, region, 0, 2);
}

inline double
regionGreen(const std::vector<float>& rgba,
            const Region& region)
{
    return regionChannelMean(rgba, 4, region, 1, 1);
}

inline double
regionAlpha(const std::vector<float>& rgba,
            const Region& region)
{
    return regionChannelMean(rgba, 4, region, 3, 3);
}

// The mean absolute difference of the colour channels of two RGBA frames over region.
inline double
regionDifference(const std::vector<float>& a,
                 const std::vector<float>& b,
                 const Region& region)
{
    if ((a.size() != b.size()) || a.empty()) {
        return -1.;
    }
    double sum = 0.;
    std::size_t count = 0;
    for (int y = region.y0; y <= region.y1; ++y) {
        for (int x = region.x0; x <= region.x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 3; ++c) {
                sum += std::fabs(a[at + c] - b[at + c]);
                ++count;
            }
        }
    }

    return count ? sum / (double)count : -1.;
}

// One knob of a USDRenderGeometrySettings set away from its default on the prims pattern matches.
struct Edit {
    std::string pattern;
    std::string knob;
    double value;
};

// The knobs the render checks set; each is unauthored on a node before it takes its edit.
inline const std::vector<std::string>&
editedKnobs()
{
    static const std::vector<std::string> names = { "camera", "shadow", "diffuse", kUSDRenderGeometrySettingsParamHoldout,
                                                    "shadowCatcher", "causticsCaster", "causticsReceiver", "motionBlur", "doubleSided" };

    return names;
}

// Leaves node authoring only edit, or nothing when edit is null; false after a gtest failure.
inline bool
applyEdit(const NATRON_NAMESPACE::NodePtr& node,
          const Edit* edit)
{
    NATRON_NAMESPACE_USING
    for (const std::string& name : editedKnobs()) {
        KnobBool* authored = dynamic_cast<KnobBool*>(node->getKnobByName(name + "Authored").get());
        if (!authored) {
            ADD_FAILURE() << "USDRenderGeometrySettings has no " << name << "Authored toggle";

            return false;
        }
        authored->setValue(false);
    }
    if (!edit) {
        return true;
    }
    KnobString* pattern = dynamic_cast<KnobString*>(node->getKnobByName(kUSDRenderGeometrySettingsParamPrimPattern).get());
    if (!pattern) {
        ADD_FAILURE() << "USDRenderGeometrySettings has no prim pattern knob";

        return false;
    }
    pattern->setValue(edit->pattern);
    const KnobIPtr value = node->getKnobByName(edit->knob);
    if (KnobBool* toggle = dynamic_cast<KnobBool*>(value.get())) {
        toggle->setValue(edit->value != 0.);
    } else if (KnobChoice* choice = dynamic_cast<KnobChoice*>(value.get())) {
        choice->setValue((int)edit->value);
    } else if (KnobInt* integer = dynamic_cast<KnobInt*>(value.get())) {
        integer->setValue((int)edit->value);
    } else if (KnobDouble* real = dynamic_cast<KnobDouble*>(value.get())) {
        real->setValue(edit->value);
    } else {
        ADD_FAILURE() << "USDRenderGeometrySettings has no value knob " << edit->knob;

        return false;
    }
    KnobBool* authored = dynamic_cast<KnobBool*>(node->getKnobByName(edit->knob + "Authored").get());
    if (!authored) {
        ADD_FAILURE() << "USDRenderGeometrySettings has no " << edit->knob << "Authored toggle";

        return false;
    }
    authored->setValue(true);

    return true;
}

// The usda of a layer over fixture with world added inside /World.
inline std::string
layerText(const std::string& world,
          const char* fixture = kFixture)
{
    return std::string("#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n    subLayers = [@") + fixture + "@]\n)\n\n"
        + "over \"World\"\n{\n" + world + "}\n";
}
} // namespace GeometrySettingsRenderTestUtils

#endif // NATRON_TESTS_SCENE_GEOMETRYSETTINGSRENDERTESTUTILS_H
