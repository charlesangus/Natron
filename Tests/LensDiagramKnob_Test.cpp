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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "LensDiagramHostTestEffect.h"
#include "Serialization/ProjectBundleTestHelpers.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_USING

namespace {

Optics::LensDiagramData
petzvalData()
{
    Optics::LensDiagramData data;
    Optics::Prescription lens;
    if (!Optics::builtinLens("petzval100", &lens)) {
        return data;
    }
    data.system = std::make_shared<Optics::TraceSystem>(lens, Optics::GlassCatalogue::shared(), std::string(), 0.,
                                                        std::vector<double>(1, Optics::kWavelengthDNm));
    data.cornerHeight = 21.6;
    data.valid = true;

    return data;
}

} // namespace

class LensDiagramKnobTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    static KnobLensDiagramPtr diagramOf(const NodePtr& node)
    {
        EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

        return effect ? effect->getKnobByNameAndType<KnobLensDiagram>(kLensDiagramHostParamDiagram) : KnobLensDiagramPtr();
    }
};

TEST_F(LensDiagramKnobTest, TheKnobHasNoValueToAnimateOrSave)
{
    NodePtr node = createNode(QString::fromUtf8(kTestPluginIDLensDiagramHost));
    ASSERT_TRUE(bool(node));
    KnobLensDiagramPtr diagram = diagramOf(node);
    ASSERT_TRUE(bool(diagram));
    const KnobIPtr knob = diagram;

    EXPECT_EQ(std::string("LensDiagram"), knob->typeName());
    EXPECT_EQ(std::string("Lens Diagram"), knob->getLabel());
    EXPECT_FALSE(knob->canAnimate());
    EXPECT_FALSE(knob->supportsExpressions());
    EXPECT_FALSE(knob->getIsPersistent());
    EXPECT_FALSE(knob->getEvaluateOnChange());
    EXPECT_FALSE(knob->isRenderHashed());
    EXPECT_FALSE(knob->hasModificationsForSerialization());

    Serialization::KnobSerialization serialization;
    EXPECT_FALSE(knob->toSerialization(&serialization));
}

TEST_F(LensDiagramKnobTest, TheProviderIsReadAtTheTimeAsked)
{
    NodePtr node = createNode(QString::fromUtf8(kTestPluginIDLensDiagramHost));
    ASSERT_TRUE(bool(node));
    KnobLensDiagramPtr diagram = diagramOf(node);
    ASSERT_TRUE(bool(diagram));

    EXPECT_FALSE(diagram->hasDataProvider());
    EXPECT_FALSE(diagram->getData(1.).valid);

    double askedAt = -1.;
    diagram->setDataProvider([&askedAt](double time) {
        askedAt = time;
        Optics::LensDiagramData data = petzvalData();
        data.stopSemiDiameter = time;

        return data;
    });
    EXPECT_TRUE(diagram->hasDataProvider());
    const Optics::LensDiagramData data = diagram->getData(7.);
    EXPECT_EQ(7., askedAt);
    EXPECT_TRUE(data.valid);
    EXPECT_EQ(7., data.stopSemiDiameter);
    EXPECT_TRUE(data.system != nullptr);
}

TEST_F(LensDiagramKnobTest, ARefreshReachesTheListenersStillRegistered)
{
    NodePtr node = createNode(QString::fromUtf8(kTestPluginIDLensDiagramHost));
    ASSERT_TRUE(bool(node));
    KnobLensDiagramPtr diagram = diagramOf(node);
    ASSERT_TRUE(bool(diagram));

    int first = 0, second = 0;
    const int firstId = diagram->addRefreshListener([&first]() { ++first; });
    int secondId = -1;
    // A listener that removes itself on its first call.
    secondId = diagram->addRefreshListener([&second, &secondId, diagram]() {
        ++second;
        diagram->removeRefreshListener(secondId);
    });

    diagram->requestRefresh();
    diagram->requestRefresh();
    EXPECT_EQ(2, first);
    EXPECT_EQ(1, second);

    diagram->removeRefreshListener(firstId);
    diagram->requestRefresh();
    EXPECT_EQ(2, first);
}

TEST_F(LensDiagramKnobTest, SaveAndLoadWriteNoDiagram)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    NodePtr node = createNode(QString::fromUtf8(kTestPluginIDLensDiagramHost));
    ASSERT_TRUE(bool(node));
    KnobLensDiagramPtr diagram = diagramOf(node);
    ASSERT_TRUE(bool(diagram));
    diagram->setDataProvider([](double) {
        return petzvalData();
    });
    KnobDoublePtr focus = node->getEffectInstance()->getKnobByNameAndType<KnobDouble>(kLensDiagramHostParamFocus);
    ASSERT_TRUE(bool(focus));
    focus->setValue(2500., ViewSpec::all(), 0, true);
    const std::string nodeName = node->getScriptName();

    std::string yaml;
    Serialization::ProjectSerialization serialization;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("lensdiagram.ntpz"), &yaml, &serialization));

    EXPECT_EQ(std::string::npos, yaml.find(kLensDiagramHostParamDiagram)) << yaml;
    EXPECT_NE(std::string::npos, yaml.find(kLensDiagramHostParamFocus)) << yaml;
    bool foundNode = false;
    for (const Serialization::NodeSerializationPtr& saved : serialization.nodes.nodes) {
        if (!saved || (saved->scriptName != nodeName)) {
            continue;
        }
        foundNode = true;
        for (const Serialization::KnobSerialization& knob : saved->knobs) {
            EXPECT_NE(std::string(kLensDiagramHostParamDiagram), knob.name);
        }
    }
    EXPECT_TRUE(foundNode);

    diagram.reset();
    focus.reset();
    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("lensdiagram.ntpz")));

    NodePtr loaded = project->getNodeByName(nodeName);
    ASSERT_TRUE(bool(loaded));
    KnobLensDiagramPtr loadedDiagram = diagramOf(loaded);
    ASSERT_TRUE(bool(loadedDiagram));
    EXPECT_FALSE(loadedDiagram->hasDataProvider());
    EXPECT_FALSE(loadedDiagram->getData(1.).valid);
    KnobDoublePtr loadedFocus = loaded->getEffectInstance()->getKnobByNameAndType<KnobDouble>(kLensDiagramHostParamFocus);
    ASSERT_TRUE(bool(loadedFocus));
    EXPECT_EQ(2500., loadedFocus->getValue());
}
