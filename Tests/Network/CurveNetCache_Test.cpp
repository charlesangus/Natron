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

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetCache.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

namespace {

CurveNetSampleSetConstPtr
makeSet(std::size_t sampleCount,
        double value)
{
    std::shared_ptr<CurveNetSampleSet> set(new CurveNetSampleSet);
    CurveNetDescription d;
    d.name = "c";
    d.samples.assign(sampleCount, value);
    std::string error;
    EXPECT_TRUE(set->addCurve(std::move(d), &error)) << error;

    return set;
}

const std::size_t kSamples = 1000;

std::size_t
setBytes()
{
    return makeSet(kSamples, 0.)->byteSize();
}

} // namespace

TEST(CurveNetCache, HitReturnsSamePointer)
{
    CurveNetCache cache(10 * setBytes());
    const CurveNetSampleSetConstPtr a = makeSet(kSamples, 1.);
    const CurveNetSampleSetConstPtr b = makeSet(kSamples, 2.);
    cache.insert(1, a);
    cache.insert(2, b);

    EXPECT_TRUE(cache.lookup(1) == a);
    EXPECT_TRUE(cache.lookup(2) == b);
    EXPECT_TRUE(cache.lookup(3) == CurveNetSampleSetConstPtr());
    EXPECT_EQ(2u, cache.entryCount());
    EXPECT_EQ(a->byteSize() + b->byteSize(), cache.bytes());

    // Inserting under a used key replaces the set and its charge.
    const CurveNetSampleSetConstPtr c = makeSet(2 * kSamples, 3.);
    cache.insert(1, c);
    EXPECT_TRUE(cache.lookup(1) == c);
    EXPECT_EQ(2u, cache.entryCount());
    EXPECT_EQ(c->byteSize() + b->byteSize(), cache.bytes());

    cache.insert(4, CurveNetSampleSetConstPtr());
    EXPECT_EQ(2u, cache.entryCount());
}

TEST(CurveNetCache, EvictsOldestOverBudget)
{
    const std::size_t unit = setBytes();
    CurveNetCache cache(2 * unit + unit / 2);
    cache.insert(1, makeSet(kSamples, 1.));
    cache.insert(2, makeSet(kSamples, 2.));
    EXPECT_EQ(2u, cache.entryCount());

    cache.insert(3, makeSet(kSamples, 3.));
    EXPECT_EQ(2u, cache.entryCount());
    EXPECT_TRUE(cache.lookup(1) == CurveNetSampleSetConstPtr());
    EXPECT_FALSE(cache.lookup(2) == CurveNetSampleSetConstPtr());
    EXPECT_FALSE(cache.lookup(3) == CurveNetSampleSetConstPtr());

    // The lookup of 2 made 3 the older one.
    EXPECT_FALSE(cache.lookup(2) == CurveNetSampleSetConstPtr());
    cache.insert(4, makeSet(kSamples, 4.));
    EXPECT_TRUE(cache.lookup(3) == CurveNetSampleSetConstPtr());
    EXPECT_FALSE(cache.lookup(2) == CurveNetSampleSetConstPtr());
    EXPECT_FALSE(cache.lookup(4) == CurveNetSampleSetConstPtr());
    EXPECT_LE(cache.bytes(), cache.getBudget());

    // A smaller budget evicts at once, down to what fits.
    cache.setBudget(unit);
    EXPECT_EQ(1u, cache.entryCount());
    EXPECT_FALSE(cache.lookup(4) == CurveNetSampleSetConstPtr());
}

TEST(CurveNetCache, OversizeEntryKept)
{
    const std::size_t unit = setBytes();
    CurveNetCache cache(unit / 4);
    const CurveNetSampleSetConstPtr big = makeSet(kSamples, 1.);
    cache.insert(1, big);
    EXPECT_TRUE(cache.lookup(1) == big);
    EXPECT_GT(cache.bytes(), cache.getBudget());

    // The next insert evicts the older set, however large the newest is.
    const CurveNetSampleSetConstPtr bigger = makeSet(4 * kSamples, 2.);
    cache.insert(2, bigger);
    EXPECT_EQ(1u, cache.entryCount());
    EXPECT_TRUE(cache.lookup(1) == CurveNetSampleSetConstPtr());
    EXPECT_TRUE(cache.lookup(2) == bigger);

    // A zero budget still keeps the newest entry.
    CurveNetCache none(0);
    none.insert(1, big);
    EXPECT_TRUE(none.lookup(1) == big);
    EXPECT_EQ(1u, none.entryCount());
}

TEST(CurveNetCache, SharedSetChargedOnce)
{
    const std::size_t unit = setBytes();
    CurveNetCache cache(2 * unit);
    const CurveNetSampleSetConstPtr shared = makeSet(kSamples, 1.);
    cache.insert(1, shared);
    cache.insert(2, shared);
    cache.insert(2, shared);
    EXPECT_EQ(2u, cache.entryCount());
    EXPECT_EQ(unit, cache.bytes());

    // It stays charged until the last key holding it goes.
    cache.insert(1, makeSet(kSamples, 2.));
    EXPECT_TRUE(cache.lookup(2) == shared);
    EXPECT_EQ(2 * unit, cache.bytes());
    cache.insert(2, makeSet(kSamples, 3.));
    EXPECT_EQ(2 * unit, cache.bytes());

    cache.clear();
    EXPECT_EQ(0u, cache.bytes());
    cache.insert(1, shared);
    EXPECT_EQ(unit, cache.bytes());
}

TEST(CurveNetCache, HeldSetSurvivesEviction)
{
    const std::size_t unit = setBytes();
    CurveNetCache cache(unit + unit / 2);
    cache.insert(1, makeSet(kSamples, 5.));
    const CurveNetSampleSetConstPtr held = cache.lookup(1);
    ASSERT_FALSE(held == CurveNetSampleSetConstPtr());

    cache.insert(2, makeSet(kSamples, 6.));
    EXPECT_TRUE(cache.lookup(1) == CurveNetSampleSetConstPtr());
    EXPECT_EQ(1u, cache.entryCount());
    EXPECT_EQ(unit, cache.bytes());

    double value = 0.;
    EXPECT_TRUE(held->sample("c", 3., &value));
    EXPECT_EQ(5., value);

    cache.clear();
    EXPECT_EQ(0u, cache.entryCount());
    EXPECT_EQ(0u, cache.bytes());
    EXPECT_TRUE(held->sample("c", 3., &value));
    EXPECT_EQ(5., value);
}

TEST(CurveNetCache, ConcurrentLookupInsert)
{
    const std::size_t unit = setBytes();
    CurveNetCache cache(3 * unit);
    std::vector<CurveNetSampleSetConstPtr> sets;
    for (int i = 0; i < 8; ++i) {
        sets.push_back(makeSet(kSamples, (double)i));
    }

    std::atomic<int> wrong(0);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.push_back(std::thread([&cache, &sets, &wrong, unit, t]() {
            for (int n = 0; n < 5000; ++n) {
                const int k = (n * 7 + t) % 8;
                if (t % 2 == 0) {
                    cache.insert((U64)k, sets[k]);
                } else {
                    const CurveNetSampleSetConstPtr got = cache.lookup((U64)k);
                    if (got && got != sets[k]) {
                        ++wrong;
                    }
                }
                if (n % 500 == 0 && t == 3) {
                    cache.setBudget((n / 500) % 2 ? unit : 3 * unit);
                }
            }
        }));
    }
    for (std::size_t i = 0; i < threads.size(); ++i) {
        threads[i].join();
    }

    EXPECT_EQ(0, wrong.load());
    EXPECT_GE(cache.entryCount(), 1u);
    EXPECT_LE(cache.entryCount(), 3u);
    EXPECT_EQ(cache.entryCount() * unit, cache.bytes());
}

NATRON_NAMESPACE_EXIT
