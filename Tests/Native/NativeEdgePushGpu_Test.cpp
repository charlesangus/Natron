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

#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

GpuQuery
eligibleQuery()
{
    GpuQuery q;
    q.time = kTime;
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}

} // namespace

class NativeEdgePushGpuTest
    : public BaseTest {
protected:
    // A 64x48 project format, the parity source's size.
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeEdgePushGpu64x48", 1.));
    }
};

// The push-pull fill has no GPU recorder: every render falls back to the CPU, whatever the
// settings, the channels, the mask or the scale.
TEST_F(NativeEdgePushGpuTest, FallsBackToTheCpu)
{
    resetProject();
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);
    ASSERT_TRUE(bool(node));
    StagedImageEffect* effect = dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    std::vector<GpuQuery> queries;
    for (int nComps : { 1, 2, 3, 4 }) {
        GpuQuery q = eligibleQuery();
        q.nComps = nComps;
        queries.push_back(q);
    }
    {
        GpuQuery q = eligibleQuery();
        q.processChannels[3] = false;
        queries.push_back(q);
    }
    {
        GpuQuery q = eligibleQuery();
        q.hasMask = true;
        q.maskInPlane = true;
        q.mix = 0.5;
        queries.push_back(q);
    }
    {
        GpuQuery q = eligibleQuery();
        q.mappedScale = RenderScale::fromMipmapLevel(2);
        queries.push_back(q);
    }
    for (const char* extent : { kEdgeFillExtentSourceRoD, kEdgeFillExtentSourceRoDAndFormat }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(extent)));
        for (const char* matte : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(matte)));
            for (std::size_t i = 0; i < queries.size(); ++i) {
                EXPECT_FALSE(effect->canRenderOnGpu(queries[i])) << extent << ", " << matte << ", query " << i;
            }
        }
    }
}
