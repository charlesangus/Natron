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

#ifndef Tests_Network_CurveNetOperatorTestFixture_h
#define Tests_Network_CurveNetOperatorTestFixture_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

namespace CurveNetOperatorTest {
inline NATRON_NAMESPACE::CurveNetDescription
makeCurve(const std::string& name,
          const std::vector<double>& samples,
          double sampleRate = 24.,
          double startFrame = 0.)
{
    NATRON_NAMESPACE::CurveNetDescription description;
    description.name = name;
    description.startFrame = startFrame;
    description.sampleRate = sampleRate;
    description.fps = 24.;
    description.samples = samples;

    return description;
}

inline std::shared_ptr<NATRON_NAMESPACE::CurveNetSampleSet>
makeSet(std::vector<NATRON_NAMESPACE::CurveNetDescription> curves)
{
    std::shared_ptr<NATRON_NAMESPACE::CurveNetSampleSet> set = std::make_shared<NATRON_NAMESPACE::CurveNetSampleSet>();
    for (NATRON_NAMESPACE::CurveNetDescription& curve : curves) {
        std::string error;
        EXPECT_TRUE(set->addCurve(std::move(curve), &error)) << error;
    }

    return set;
}

inline std::vector<std::string>
namesOf(const NATRON_NAMESPACE::CurveNetSampleSet& set)
{
    std::vector<std::string> names;
    for (std::size_t c = 0; c < set.curveCount(); ++c) {
        names.push_back(set.curve(c).name());
    }

    return names;
}

/**
 * @brief A test of one curve operator node: SetUp creates the node of pluginId(), with the
 * project at 24 frames per second.
 **/
class Fixture
    : public NATRON_NAMESPACE::BaseTest {
protected:
    virtual const char* pluginId() const = 0;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        NATRON_NAMESPACE::KnobDouble* frameRate = dynamic_cast<NATRON_NAMESPACE::KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(pluginId(), getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(node != nullptr);
        effect = dynamic_cast<NATRON_NAMESPACE::CurveNetNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        effect = nullptr;
        node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void setNumber(const std::string& name,
                   double value,
                   int dimension = 0)
    {
        NATRON_NAMESPACE::KnobDouble* knob = dynamic_cast<NATRON_NAMESPACE::KnobDouble*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value, NATRON_NAMESPACE::ViewSpec::all(), dimension);
    }

    void setInt(const std::string& name,
                int value)
    {
        NATRON_NAMESPACE::KnobInt* knob = dynamic_cast<NATRON_NAMESPACE::KnobInt*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setChoice(const std::string& name,
                   int value)
    {
        NATRON_NAMESPACE::KnobChoice* knob = dynamic_cast<NATRON_NAMESPACE::KnobChoice*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setSwitch(const std::string& name,
                   bool value)
    {
        NATRON_NAMESPACE::KnobBool* knob = dynamic_cast<NATRON_NAMESPACE::KnobBool*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setText(const std::string& name,
                 const std::string& value)
    {
        NATRON_NAMESPACE::KnobString* knob = dynamic_cast<NATRON_NAMESPACE::KnobString*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    // Shows the hidden input port, so that it takes the next input number.
    void showPort(const std::string& port)
    {
        NATRON_NAMESPACE::NetworkNode* network = dynamic_cast<NATRON_NAMESPACE::NetworkNode*>(effect);
        ASSERT_TRUE(network != nullptr);
        EXPECT_TRUE(network->showPort(port)) << port;
    }

    // Cooks with inputs in input-number order, collecting the warnings in warnings.
    bool cook(const std::vector<NATRON_NAMESPACE::CurveNetSampleSetConstPtr>& inputs,
              NATRON_NAMESPACE::CurveNetSampleSet* out,
              std::string* error)
    {
        NATRON_NAMESPACE::CurveNetCookSettings settings;
        if (!effect->resolveCookSettings(&settings, error)) {
            return false;
        }
        warnings.clear();
        const std::function<void(const std::string&)> warn = [this](const std::string& text) {
            std::lock_guard<std::mutex> lock(warningsMutex);
            warnings.push_back(text);
        };

        return effect->cook(NATRON_NAMESPACE::CurveNetCookContext(settings, inputs, nullptr, nullptr, warn), out, error);
    }

    // cook(), failing the test on an error.
    void cookOk(const std::vector<NATRON_NAMESPACE::CurveNetSampleSetConstPtr>& inputs,
                NATRON_NAMESPACE::CurveNetSampleSet* out)
    {
        std::string error;
        const bool cooked = cook(inputs, out, &error);
        EXPECT_TRUE(cooked) << error;
    }

    // cook() that must fail; returns its error.
    std::string cookError(const std::vector<NATRON_NAMESPACE::CurveNetSampleSetConstPtr>& inputs)
    {
        NATRON_NAMESPACE::CurveNetSampleSet out;
        std::string error;
        EXPECT_FALSE(cook(inputs, &out, &error));
        EXPECT_FALSE(error.empty());

        return error;
    }

    NATRON_NAMESPACE::NodePtr node;
    NATRON_NAMESPACE::CurveNetNode* effect = nullptr;
    std::mutex warningsMutex;
    std::vector<std::string> warnings;
};
} // namespace CurveNetOperatorTest

#endif // Tests_Network_CurveNetOperatorTestFixture_h
