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

#include <string>
#include <vector>

#include <QFile>
#include <QString>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetArea.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetBlend.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCamera.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCycle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDelete.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExpression.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFilter.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGeometry.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageSample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKeyed.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLayerMix.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLimit.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMath.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMerge.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetProject.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetRename.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetResample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShape.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShift.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSlope.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSpring.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetStretch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSwitch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrack.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrim.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWrangle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::KnobGroup;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobPage;
using NATRON_NAMESPACE::KnobSeparator;
using NATRON_NAMESPACE::KnobsVec;
using NATRON_NAMESPACE::NodePtr;

class CurveNetwork
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const char* pluginID)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    // Every knob the node declares and shows needs a hint and a **Label** entry in docs, when set.
    void expectKnobsDocumented(const char* pluginID,
                               const char* docs)
    {
        const NodePtr node = create(pluginID);
        ASSERT_TRUE(bool(node)) << pluginID;
        QString text;
        if (docs) {
            QFile file(QString::fromUtf8(":/Docs/Nodes/") + QString::fromUtf8(docs));
            ASSERT_TRUE(file.open(QIODevice::ReadOnly | QIODevice::Text)) << docs;
            text = QString::fromUtf8(file.readAll());
        }
        const KnobsVec knobs = node->getEffectInstance()->getKnobs_mt_safe();
        std::size_t checked = 0;
        for (const KnobIPtr& knob : knobs) {
            if (knob->getIsSecret() || !knob->isDeclaredByPlugin()) {
                continue;
            }
            if (dynamic_cast<KnobGroup*>(knob.get()) || dynamic_cast<KnobPage*>(knob.get()) || dynamic_cast<KnobSeparator*>(knob.get())) {
                continue;
            }
            const std::string& name = knob->getName();
            if ((name.rfind("NatronOfxParam", 0) == 0) || (name == "exportAsPyPlug")) {
                continue;
            }
            ++checked;
            EXPECT_FALSE(knob->getHintToolTip().empty()) << pluginID << ": " << name << " has no hint";
            if (docs) {
                const QString entry = QString::fromUtf8("**") + QString::fromUtf8(knob->getLabel().c_str()) + QString::fromUtf8("**");
                EXPECT_TRUE(text.contains(entry)) << pluginID << ": " << name << " has no " << entry.toStdString() << " entry in " << docs;
            }
        }
        if (docs && (std::string(pluginID) != PLUGINID_NATRON_CURVENETWORK)) {
            EXPECT_GT(checked, 0u) << pluginID;
        }
    }
};

TEST_F(CurveNetwork, EveryKnobHasHintAndDocEntry)
{
    expectKnobsDocumented(PLUGINID_CURVE_CONSTANT, "curve_Constant.md");
    expectKnobsDocumented(PLUGINID_CURVE_WAVE, "curve_Wave.md");
    expectKnobsDocumented(PLUGINID_CURVE_NOISE, "curve_Noise.md");
    expectKnobsDocumented(PLUGINID_CURVE_FETCH, "curve_Fetch.md");
    expectKnobsDocumented(PLUGINID_CURVE_IMAGE_SAMPLE, "curve_ImageSample.md");
    expectKnobsDocumented(PLUGINID_CURVE_SHAPE, "curve_Shape.md");
    expectKnobsDocumented(PLUGINID_CURVE_TRACK, "curve_Track.md");
    expectKnobsDocumented(PLUGINID_CURVE_CAMERA, "curve_Camera.md");
    expectKnobsDocumented(PLUGINID_CURVE_GEOMETRY, "curve_Geometry.md");
    expectKnobsDocumented(PLUGINID_CURVE_PROJECT, "curve_Project.md");
    expectKnobsDocumented(PLUGINID_CURVE_EXPORT, "curve_Export.md");
    expectKnobsDocumented(PLUGINID_CURVE_LIMIT, "curve_Limit.md");
    expectKnobsDocumented(PLUGINID_CURVE_SLOPE, "curve_Slope.md");
    expectKnobsDocumented(PLUGINID_CURVE_AREA, "curve_Area.md");
    expectKnobsDocumented(PLUGINID_CURVE_FILTER, "curve_Filter.md");
    expectKnobsDocumented(PLUGINID_CURVE_LAG, "curve_Lag.md");
    expectKnobsDocumented(PLUGINID_CURVE_SPRING, "curve_Spring.md");
    expectKnobsDocumented(PLUGINID_CURVE_SHIFT, "curve_Shift.md");
    expectKnobsDocumented(PLUGINID_CURVE_TRIM, "curve_Trim.md");
    expectKnobsDocumented(PLUGINID_CURVE_STRETCH, "curve_Stretch.md");
    expectKnobsDocumented(PLUGINID_CURVE_RESAMPLE, "curve_Resample.md");
    expectKnobsDocumented(PLUGINID_CURVE_CYCLE, "curve_Cycle.md");
    expectKnobsDocumented(PLUGINID_CURVE_RENAME, "curve_Rename.md");
    expectKnobsDocumented(PLUGINID_CURVE_DELETE, "curve_Delete.md");
    expectKnobsDocumented(PLUGINID_CURVE_SWITCH, "curve_Switch.md");
    expectKnobsDocumented(PLUGINID_CURVE_VIEWER, "curve_Viewer.md");
    expectKnobsDocumented(PLUGINID_CURVE_MERGE, "curve_Merge.md");
    expectKnobsDocumented(PLUGINID_CURVE_MATH, "curve_Math.md");
    expectKnobsDocumented(PLUGINID_CURVE_BLEND, "curve_Blend.md");
    expectKnobsDocumented(PLUGINID_CURVE_LAYERMIX, "curve_LayerMix.md");
    expectKnobsDocumented(PLUGINID_CURVE_KEYED, "curve_Keyed.md");
    expectKnobsDocumented(PLUGINID_CURVE_WRANGLE, "curve_Wrangle.md");
    expectKnobsDocumented(PLUGINID_CURVE_EXPRESSION, "curve_Expression.md");
    expectKnobsDocumented(PLUGINID_CURVE_KERNELGRAPH, "curve_KernelGraph.md");
    expectKnobsDocumented(PLUGINID_NATRON_CURVENETWORK, "CurveNetwork.md");
    expectKnobsDocumented(PLUGINID_CURVE_OUTPUT, nullptr);
}
