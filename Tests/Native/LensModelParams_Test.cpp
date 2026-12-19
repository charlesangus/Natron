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

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

bool
sameBits(const void* a,
         const void* b,
         std::size_t size)
{
    return std::memcmp(a, b, size) == 0;
}

// True when every member of the two models holds the same bits.
bool
identicalModels(const LensModels::Model& a,
                const LensModels::Model& b)
{
    return a.valid == b.valid && a.type == b.type && a.core == b.core
        && sameBits(&a.toCore, &b.toCore, sizeof(LensModels::Affine))
        && sameBits(&a.fromCore, &b.fromCore, sizeof(LensModels::Affine))
        && sameBits(&a.toCoreInverse, &b.toCoreInverse, sizeof(LensModels::Affine))
        && sameBits(&a.fromCoreInverse, &b.fromCoreInverse, sizeof(LensModels::Affine))
        && sameBits(a.c, b.c, sizeof(a.c));
}

// A value inside the knob's display range that differs from its default.
double
testValue(const LensModelParams::ParamDef& def,
          int dimension)
{
    const double span = def.displayMax - def.displayMin;

    return def.defaultValue[dimension] + 0.02 * span * (1. + 0.5 * dimension);
}

} // namespace

class LensModelParamsTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "lensModelParams64x48", 1.));
    }
};

TEST_F(LensModelParamsTest, TableIsInParamOrderWithDistinctNames)
{
    std::map<std::string, int> names;
    for (int i = 0; i < LensModelParams::eParamCount; ++i) {
        const LensModelParams::ParamDef& def = LensModelParams::paramDef((LensModelParams::Param)i);
        EXPECT_EQ(i, (int)def.param);
        ASSERT_TRUE(def.name != nullptr);
        ASSERT_TRUE(def.label != nullptr);
        ASSERT_TRUE(def.hint != nullptr);
        EXPECT_TRUE(def.dimensions == 1 || def.dimensions == 2);
        EXPECT_NE(0u, def.models) << def.name;
        EXPECT_EQ(0, names[def.name]++) << def.name;
    }
}

TEST_F(LensModelParamsTest, ModelTokensRoundTrip)
{
    for (int i = 0; i < LensModelParams::kModelCount; ++i) {
        const LensModels::ModelType type = (LensModels::ModelType)i;
        const char* token = LensModelParams::modelToken(type);
        ASSERT_TRUE(token != nullptr);
        LensModels::ModelType back = LensModels::eModelNuke;
        ASSERT_TRUE(LensModelParams::modelFromToken(token, &back));
        EXPECT_EQ((int)type, (int)back);
        const LensModelParams::ModelOption& option = LensModelParams::modelOptions()[i];
        EXPECT_EQ(i, (int)option.type);
        EXPECT_STREQ(token, option.id);
        ASSERT_TRUE(option.label != nullptr);
        ASSERT_TRUE(option.hint != nullptr);
    }
    LensModels::ModelType unchanged = LensModels::eModelPanoTools;
    EXPECT_FALSE(LensModelParams::modelFromToken("noSuchModel", &unchanged));
    EXPECT_EQ((int)LensModels::eModelPanoTools, (int)unchanged);
    EXPECT_TRUE(LensModelParams::modelToken((LensModels::ModelType)LensModelParams::kModelCount) == nullptr);
}

// The shared function and a LensDistortion node, given the same values, build the same model.
TEST_F(LensModelParamsTest, SharedBuildMatchesTheNodeForEveryModel)
{
    resetProject();
    const LensModels::Frame frame = { 0., 0., kParitySourceWidth, kParitySourceHeight, 1. };

    for (int m = 0; m < LensModelParams::kModelCount; ++m) {
        const LensModels::ModelType type = (LensModels::ModelType)m;
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        ASSERT_TRUE(bool(source));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSDISTORTION), PLUGIN_MAJOR_NATRON_LENSDISTORTION);
        ASSERT_TRUE(bool(node));
        connectNodes(source, node, kLensDistortionInputSource, true);
        ASSERT_TRUE(setKnobValue(node, kLensDistortionParamModel, std::string(LensModelParams::modelToken(type))));

        std::map<int, std::vector<double>> values;
        for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
            if (!LensModelParams::paramUsedBy(def.param, type)) {
                continue;
            }
            std::vector<double> v;
            for (int d = 0; d < def.dimensions; ++d) {
                v.push_back(testValue(def, d));
            }
            ASSERT_TRUE(setKnobValues(node, def.name, v)) << def.name;
            values[(int)def.param] = v;
        }

        const LensModels::Model shared = LensModelParams::buildModel(type, frame, [&](LensModelParams::Param param, int dimension) {
            const std::map<int, std::vector<double>>::const_iterator it = values.find((int)param);

            return it != values.end() ? it->second[(std::size_t)dimension] : LensModelParams::paramDef(param).defaultValue[dimension];
        });

        LensDistortion* effect = dynamic_cast<LensDistortion*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
        const LensModels::Model fromNode = effect->modelAt(kTime, ViewIdx(0));

        EXPECT_EQ((int)type, (int)shared.type);
        EXPECT_TRUE(identicalModels(shared, fromNode)) << LensModelParams::modelToken(type);
    }
}
