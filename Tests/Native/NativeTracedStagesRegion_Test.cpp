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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "NativeParity.h"
#include "RegionIndependenceSupport.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Defocus.h"
#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kLens = "Classic Designs/petzval100";

// A format far smaller than the region source's frame, so most of the frame lies many field radii out.
const int kFormatWidth = 32;
const int kFormatHeight = 24;

} // namespace

class TracedStagesRegionTest
    : public RegionIndependenceTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        RegionIndependenceTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kFormatWidth, kFormatHeight, "tracedStagesRegion32x24", 1.));
        // Fails harmlessly when another test opened the database first, from the same archive.
        Optics::LensDatabase::setSharedArchivePath(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz");
    }

    // A traced Defocus of source at size whose stages warp the image as far as the knobs allow.
    NodePtr makeWarpingDefocus(const NodePtr& source,
                               double size)
    {
        NodePtr defocus = createAfter(PLUGINID_NATRON_DEFOCUS, source, kDefocusInputSource);

        if (defocus) {
            EXPECT_TRUE(setKnobValues(defocus, kDefocusParamSize, { size }));
            EXPECT_TRUE(setKnobValue(defocus, "lensModel", std::string("database")));
            EXPECT_TRUE(setKnobValue(defocus, "lens", std::string(kLens)));
            EXPECT_TRUE(setKnobValue(defocus, kDefocusParamLensQuality, std::string(kDefocusParamLensQualityDraft)));
            EXPECT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 0.5 }));
            EXPECT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
            EXPECT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 2., 2. }));
            EXPECT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
        }

        return defocus;
    }
};

// Past the format the warp keeps growing with the field radius; the pass holds it to the halo it
// asked for, so windows of an overscanned frame match the whole frame.
TEST_F(TracedStagesRegionTest, OverscanIsRegionIndependent)
{
    const RegionIndependenceOptions options;
    {
        const NodePtr source = createRegionSource(RectI(options.originX, options.originY, options.originX + options.width, options.originY + options.height), false);
        const NodePtr probe = source ? makeWarpingDefocus(source, 0.) : NodePtr();
        ASSERT_TRUE(bool(probe));
        const Defocus* effect = dynamic_cast<const Defocus*>(probe->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
        const DefocusParams params = effect->getParams(kTime, ViewIdx(0));
        ASSERT_TRUE(params.traced.enabled);

        Optics::LensDatabase db(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz");
        Optics::GlassCatalogue catalogue;
        Optics::Prescription prescription;
        std::string error;
        ASSERT_TRUE(catalogue.load(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json", &error)) << error;
        ASSERT_TRUE(db.prescription(kLens, &prescription, &error)) << error;
        LensTrace::LensTableParams tableParams = params.traced.table;
        tableParams.spotMeshes = false;
        const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(prescription, catalogue, tableParams, &error);
        ASSERT_TRUE(bool(table)) << error;
        const LensTrace::LensStages stages(*table, params.traced.stages);
        ASSERT_TRUE(stages.warps());

        const TracedStageGeometry g(RectI(0, 0, kFormatWidth, kFormatHeight), 1., RenderScale());
        int haloX = 0;
        int haloY = 0;
        tracedStageHalo(params.traced, &stages, g, &haloX, &haloY);
        const double fx = (options.originX + options.width - g.centreX) / g.halfDiagonal;
        const double fy = (options.originY + options.height - g.centreY) / g.halfDiagonal;
        double ox = 0.;
        double oy = 0.;
        stages.sourceOffset(1, fx, fy, &ox, &oy);
        const double reach = std::min(std::hypot(ox - fx, oy - fy), 0.5) * g.halfDiagonal;
        EXPECT_GT(reach, (double)std::max(haloX, haloY)) << "the frame's corner would read past the halo, or the check proves nothing";
        destroyChain(probe, source);
    }

    for (double size : { 0., 3. }) {
        SCOPED_TRACE(size);
        const MakeNode make = [this, size](const NodePtr& source) {
            return makeWarpingDefocus(source, size);
        };
        expectRegionIndependent(make, options);
    }
}
