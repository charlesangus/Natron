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
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/Nodes/Scene/LiveTextureStore.h"

NATRON_NAMESPACE_USING

class LiveTextureStatsTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }
};

TEST_F(LiveTextureStatsTest, PrepareCountAndBytesFollowTheStore)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    store.clear();
    const LiveTextureStore::Stats before = store.getStats();

    store.prepare(LiveTextureSourceList(), 1.);
    store.prepare(LiveTextureSourceList(), 1.);
    EXPECT_EQ(before.prepareCount + 2, store.getStats().prepareCount);

    const std::shared_ptr<LiveTextureBuffer> first = LiveTextureBuffer::create(8, 8);
    const std::shared_ptr<LiveTextureBuffer> second = LiveTextureBuffer::create(8, 8);
    ASSERT_TRUE(bool(first));
    ASSERT_TRUE(bool(second));
    store.insert("natron://node/rgba?v=1", first);
    store.insert("natron://node/rgba?v=2", second);

    const LiveTextureStore::Stats after = store.getStats();
    EXPECT_EQ(first->getByteSize() + second->getByteSize(), after.bytes);
    EXPECT_EQ(std::size_t(2), after.versions);
    EXPECT_EQ(std::size_t(2), after.maxVersionsPerKey);

    store.clear();
    const LiveTextureStore::Stats cleared = store.getStats();
    EXPECT_EQ(std::size_t(0), cleared.bytes);
    EXPECT_EQ(std::size_t(0), cleared.versions);
    EXPECT_EQ(after.prepareCount, cleared.prepareCount);
}
