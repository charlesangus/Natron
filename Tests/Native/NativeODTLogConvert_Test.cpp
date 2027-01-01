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

#include <cmath>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/ODTLogConvert.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

} // namespace

class NativeODTLogConvertTest
    : public BaseTest {
protected:
    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));

        return source;
    }

    NodePtr makeNode(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTLOGCONVERT), PLUGIN_MAJOR_NATRON_ODTLOGCONVERT);

        EXPECT_TRUE(isNative(node));
        if (node && source) {
            connectNodes(source, node, 0, true);
        }

        return node;
    }

    bool renderRgba(const NodePtr& node,
                    const RectI& window,
                    RenderedPlane* plane)
    {
        std::list<ImageLayerDesc> layers(1, ImageLayerDesc::mapNCompsToColorLayer(4));
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error);

        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }
};

TEST_F(NativeODTLogConvertTest, KnobNamesLabelsAndDefaults)
{
    NodePtr node = makeNode(NodePtr());
    ASSERT_TRUE(bool(node));

    KnobChoicePtr curve = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kODTLogConvertParamCurve));
    ASSERT_TRUE(bool(curve));
    EXPECT_EQ(std::string("Curve"), curve->getLabel());
    EXPECT_EQ(static_cast<int>(CameraColour::Curve::ACEScc), curve->getDefaultValue(0));
    EXPECT_FALSE(curve->isAnimationEnabled());
    const std::vector<ChoiceOption> entries = curve->getEntries_mt_safe();
    ASSERT_EQ(static_cast<std::size_t>(CameraColour::kCurveCount), entries.size());
    for (int i = 0; i < CameraColour::kCurveCount; ++i) {
        const CameraColour::CurveInfo& info = CameraColour::curveInfo(static_cast<CameraColour::Curve>(i));
        EXPECT_EQ(std::string(info.id), entries[i].id) << i;
        EXPECT_EQ(std::string(info.label), entries[i].label) << i;
        EXPECT_EQ(std::string(info.source), entries[i].tooltip) << i;
    }

    KnobBoolPtr invert = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kODTLogConvertParamInvert));
    ASSERT_TRUE(bool(invert));
    EXPECT_EQ(std::string("Invert"), invert->getLabel());
    EXPECT_FALSE(invert->getDefaultValue(0));
    EXPECT_FALSE(invert->isAnimationEnabled());
    EXPECT_NE(std::string::npos, invert->getHintToolTip().find("encodes"));
    EXPECT_NE(std::string::npos, invert->getHintToolTip().find("decodes"));
}

// The rendered RGB is the library's curve applied to each channel of the source, for every curve
// both ways, and alpha is the source's.
TEST_F(NativeODTLogConvertTest, RenderEqualsTheLibraryPerCurve)
{
    NodePtr source = makeSource();
    NodePtr node = makeNode(source);
    ASSERT_TRUE(bool(source) && bool(node));
    const RectI window = paritySourceWindow(source, kTime, 0);

    for (int c = 0; c < CameraColour::kCurveCount; ++c) {
        const CameraColour::Curve curve = static_cast<CameraColour::Curve>(c);
        for (int decode = 0; decode < 2; ++decode) {
            ASSERT_TRUE(setKnobValues(node, kODTLogConvertParamCurve, std::vector<double>(1, c)));
            ASSERT_TRUE(setKnobValues(node, kODTLogConvertParamInvert, std::vector<double>(1, decode)));
            const std::string label = std::string(CameraColour::curveInfo(curve).id) + (decode ? " decode" : " encode");
            const CameraColour::CurveFn fn = decode ? CameraColour::decoder(curve) : CameraColour::encoder(curve);
            RenderedPlane plane;
            ASSERT_TRUE(renderRgba(node, window, &plane)) << label;
            ASSERT_EQ(4u, plane.channels.size());
            for (int y = window.y1; y < window.y2; ++y) {
                for (int x = window.x1; x < window.x2; ++x) {
                    const float* got = &plane.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
                    for (int k = 0; k < 3; ++k) {
                        const float want = fn(paritySourceColorValue(k, x, y, kTime));
                        ASSERT_TRUE(ParityTolerance::arithmetic().accepts(want, got[k])) << label << " at " << x << "," << y << " c=" << k << ": want " << want << ", got " << got[k];
                    }
                    ASSERT_EQ(paritySourceColorValue(3, x, y, kTime), got[3]) << label << " at " << x << "," << y;
                }
            }
        }
    }
}

TEST_F(NativeODTLogConvertTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_ODTLOGCONVERT, PLUGIN_MAJOR_NATRON_ODTLOGCONVERT, "ODT LogConvert");
}
