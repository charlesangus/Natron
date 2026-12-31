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

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoItem.h"

#include "Serialization/RotoSerialization.h"
#include "Serialization/Yaml/BlobSink.h"
#include "Serialization/Yaml/RotoYaml.h"

NATRON_NAMESPACE_USING

class RotoShapeNaming
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
        _context = _node->getRotoContext();
        ASSERT_NE(_context, nullptr);
    }

    void TearDown() OVERRIDE
    {
        _context.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    static std::string addBezier(const RotoContextPtr& context)
    {
        BezierPtr shape = context->makeBezier(0., 0., kRotoBezierBaseName, context->getTimelineCurrentTime(), false);

        return shape ? shape->getScriptName() : std::string();
    }

    void remove(const std::string& name)
    {
        RotoItemPtr item = _context->getItemByName(name);
        ASSERT_NE(item, nullptr) << name;
        _context->removeItem(item);
        EXPECT_EQ(nullptr, _context->getItemByName(name)) << name;
    }

    NodePtr _node;
    RotoContextPtr _context;
};

TEST_F(RotoShapeNaming, DeletedNumbersAreReusedLowestFirst)
{
    EXPECT_EQ("Bezier1", addBezier(_context));
    EXPECT_EQ("Bezier2", addBezier(_context));
    EXPECT_EQ("Bezier3", addBezier(_context));

    remove("Bezier2");
    EXPECT_EQ("Bezier2", addBezier(_context));

    remove("Bezier1");
    EXPECT_EQ("Bezier1", addBezier(_context));
    EXPECT_EQ("Bezier4", addBezier(_context));

    remove("Bezier3");
    remove("Bezier2");
    EXPECT_EQ("Bezier2", addBezier(_context));
    EXPECT_EQ("Bezier3", addBezier(_context));
    EXPECT_EQ("Bezier5", addBezier(_context));
}

TEST_F(RotoShapeNaming, ANameTakenByARenameIsSkipped)
{
    EXPECT_EQ("Bezier1", addBezier(_context));
    EXPECT_EQ("Bezier2", addBezier(_context));
    BezierPtr square = _context->makeSquare(0., 0., 30., _context->getTimelineCurrentTime());
    ASSERT_NE(square, nullptr);
    const std::string squareName = square->getScriptName();

    ASSERT_TRUE(square->setScriptName("Bezier3"));
    EXPECT_EQ(square, _context->getItemByName("Bezier3"));
    EXPECT_EQ(nullptr, _context->getItemByName(squareName));
    EXPECT_EQ("Bezier4", addBezier(_context));

    // Renaming a generated name away frees its number.
    RotoItemPtr first = _context->getItemByName("Bezier1");
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(first->setScriptName("Outline"));
    EXPECT_EQ(first, _context->getItemByName("Outline"));
    EXPECT_EQ("Bezier1", addBezier(_context));
    EXPECT_EQ("Bezier5", addBezier(_context));
}

TEST_F(RotoShapeNaming, NamesContinueAfterASaveAndLoad)
{
    EXPECT_EQ("Bezier1", addBezier(_context));
    EXPECT_EQ("Bezier2", addBezier(_context));
    EXPECT_EQ("Bezier3", addBezier(_context));
    remove("Bezier2");

    Serialization::RotoContextSerialization saved;
    _context->toSerialization(&saved);
    Serialization::MemoryBlobStore blobs;
    const std::string savedYaml = Serialization::encodeRotoYaml(saved, "Roto1", blobs);
    const Serialization::RotoContextSerialization loaded = Serialization::decodeRotoYaml(savedYaml, blobs);

    NodePtr restoredNode = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_NE(restoredNode, nullptr);
    RotoContextPtr restored = restoredNode->getRotoContext();
    ASSERT_NE(restored, nullptr);
    restored->fromSerialization(loaded);

    EXPECT_NE(nullptr, restored->getItemByName("Bezier1"));
    EXPECT_EQ(nullptr, restored->getItemByName("Bezier2"));
    EXPECT_NE(nullptr, restored->getItemByName("Bezier3"));
    EXPECT_EQ("Bezier2", addBezier(restored));
    EXPECT_EQ("Bezier4", addBezier(restored));
}
