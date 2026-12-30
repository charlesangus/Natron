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

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "ContextTestEffects.h"
#include "CountingTestEffect.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ViewerProcessInput.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerProcess.h"

NATRON_NAMESPACE_USING

class ViewerProcessInputTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        CountingTestRegistry::reset();
        ContextTestRegistry::reset();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        ContextTestRegistry::reset();
        BaseTest::TearDown();
    }

    NodePtr createCounting(double value)
    {
        NodePtr node = createNode(QString::fromUtf8(kTestPluginIDCounting));
        KnobDouble* valueKnob = node ? dynamic_cast<KnobDouble*>(node->getKnobByName("value").get()) : 0;
        if (!valueKnob) {
            return NodePtr();
        }
        valueKnob->setValue(value);

        return node;
    }

    // A host pulling a ViewerProcessInput as a viewer pulls a process, naming source.
    bool buildGraph(double value,
                    NodePtr* source,
                    NodePtr* processInput,
                    NodePtr* host)
    {
        *source = createCounting(value);
        *processInput = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWERPROCESSINPUT));
        *host = createNode(QString::fromUtf8(kTestPluginIDViewerProcessHost));
        if (!*source || !*processInput || !*host || !(*host)->connectInput(*processInput, 0)) {
            return false;
        }
        setSource(*host, (*source)->getFullyQualifiedName());

        return true;
    }

    static void setSource(const NodePtr& host,
                          const std::string& name)
    {
        KnobString* knob = dynamic_cast<KnobString*>(host->getKnobByName("source").get());
        ASSERT_TRUE(bool(knob));
        knob->setValue(name);
    }

    static void setGain(const NodePtr& host,
                        double gain)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(host->getKnobByName("gain").get());
        ASSERT_TRUE(bool(knob));
        knob->setValue(gain);
    }

    // Renders node's RGBA through the scheduler and returns its first pixel's red, or -1.
    static float renderFirstPixel(const NodePtr& node)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const RectI roi(0, 0, kCountingTestSize, kCountingTestSize);
        if (!renderNodePlanesScheduled(node, 1., ViewIdx(0), 0 /*mipmapLevel*/, roi, true /*byPassCache*/, &planes, &error)) {
            ADD_FAILURE() << error;

            return -1.f;
        }
        if (planes.empty() || planes.front().pixels.empty()) {
            ADD_FAILURE() << "no pixels rendered";

            return -1.f;
        }

        return planes.front().pixels.front();
    }

    // The key node caches under in context: its hash with its context key folded in.
    static U64 keyUnder(const NodePtr& node,
                        const RenderContextPtr& context)
    {
        const U64 contextKey = restrictContextToNode(context, node, 0);

        return mixRenderContextKey(node->getEffectInstance()->getHash(), contextKey);
    }
};

TEST_F(ViewerProcessInputTest, IdentityProcessOutputsTheInput)
{
    NodePtr source, processInput, host;
    ASSERT_TRUE(buildGraph(3., &source, &processInput, &host));

    EXPECT_EQ(3.f, renderFirstPixel(host));
}

TEST_F(ViewerProcessInputTest, GainEntryScalesTheInput)
{
    NodePtr source, processInput, host;
    ASSERT_TRUE(buildGraph(3., &source, &processInput, &host));
    setGain(host, 2.);

    EXPECT_EQ(6.f, renderFirstPixel(host));
}

TEST_F(ViewerProcessInputTest, InputOrGainChangesTheKeyNotTheUpstreamHash)
{
    NodePtr source, processInput, host;
    ASSERT_TRUE(buildGraph(3., &source, &processInput, &host));
    const NodePtr other = createCounting(4.);
    ASSERT_TRUE(bool(other));

    const U64 sourceHash = source->getEffectInstance()->getHash();
    const RenderContextPtr base = ViewerProcess::buildRenderContext(RenderContextPtr(), source, sourceHash, false, 1.);
    const RenderContextPtr gained = ViewerProcess::buildRenderContext(RenderContextPtr(), source, sourceHash, true, 2.);
    const RenderContextPtr switched = ViewerProcess::buildRenderContext(RenderContextPtr(), other, other->getEffectInstance()->getHash(), false, 1.);
    const RenderContextPtr edited = ViewerProcess::buildRenderContext(RenderContextPtr(), source, sourceHash + 1, false, 1.);

    const U64 baseKey = keyUnder(processInput, base);
    EXPECT_NE(baseKey, keyUnder(processInput, gained));
    EXPECT_NE(baseKey, keyUnder(processInput, switched));
    EXPECT_NE(baseKey, keyUnder(processInput, edited));
    EXPECT_EQ(baseKey, keyUnder(processInput, ViewerProcess::buildRenderContext(RenderContextPtr(), source, sourceHash, false, 1.)));
    setGain(host, 2.);
    EXPECT_EQ(6.f, renderFirstPixel(host));
    setSource(host, other->getFullyQualifiedName());
    EXPECT_EQ(8.f, renderFirstPixel(host));
    EXPECT_EQ(sourceHash, source->getEffectInstance()->getHash());
    EXPECT_EQ(0U, restrictContextToNode(base, source, 0));
}

TEST_F(ViewerProcessInputTest, NoInputEntryOutputsBlackAndWarns)
{
    NodePtr source, processInput, host;
    ASSERT_TRUE(buildGraph(3., &source, &processInput, &host));
    setSource(host, std::string());

    EXPECT_EQ(0.f, renderFirstPixel(host));
    QString message;
    int type = -1;
    processInput->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(ViewerProcessInputTest, MessageClearsOnceAnInputIsNamed)
{
    NodePtr source, processInput, host;
    ASSERT_TRUE(buildGraph(3., &source, &processInput, &host));
    setSource(host, std::string());
    EXPECT_EQ(0.f, renderFirstPixel(host));

    setSource(host, source->getFullyQualifiedName());
    EXPECT_EQ(3.f, renderFirstPixel(host));
    QString message;
    int type = -1;
    processInput->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();
}
