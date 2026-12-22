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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QLatin1String>
#include <QThread>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"
#include "Engine/Nodes/Network/Channel/ChannelCookContext.h"
#include "Engine/Nodes/Network/Channel/ChannelGenerator.h"
#include "Engine/Nodes/Network/Channel/ChannelSampleSet.h"

NATRON_NAMESPACE_USING

namespace {

// The global pool with this many threads, until the end of the scope.
class PoolThreads {
public:
    explicit PoolThreads(int count)
        : _previous(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(count);
    }

    ~PoolThreads()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_previous);
    }

private:
    const int _previous;
};

// Keeps one thread of the global pool busy until the end of the scope.
class PoolBlocker {
public:
    PoolBlocker()
        : _open(std::make_shared<std::atomic<bool>>(false))
        , _started(std::make_shared<std::atomic<bool>>(false))
    {
        const std::shared_ptr<std::atomic<bool>> open = _open;
        const std::shared_ptr<std::atomic<bool>> started = _started;
        QThreadPool::globalInstance()->start([open, started]() {
            *started = true;
            while (!*open) {
                QThread::msleep(1);
            }
        });
        while (!*_started) {
            QThread::msleep(1);
        }
    }

    ~PoolBlocker()
    {
        *_open = true;
        QThreadPool::globalInstance()->waitForDone();
    }

private:
    const std::shared_ptr<std::atomic<bool>> _open;
    const std::shared_ptr<std::atomic<bool>> _started;
};

int
allPoolThreads()
{
    return std::max(2, QThread::idealThreadCount());
}

ChannelCookSettings
settingsFor(std::size_t sampleCount)
{
    ChannelCookSettings settings;

    settings.startFrame = 1.;
    settings.endFrame = static_cast<double>(sampleCount);
    settings.sampleCount = sampleCount;

    return settings;
}

std::vector<std::string>
namesFor(std::size_t count)
{
    std::vector<std::string> names;

    for (std::size_t c = 0; c < count; ++c) {
        names.push_back("c" + std::to_string(c + 1));
    }

    return names;
}

// Different in every channel and sample, and far from round numbers, so that any change of order
// or of rounding shows.
bool
fillUneven(std::size_t channel,
           std::vector<double>* samples)
{
    for (std::size_t i = 0; i < samples->size(); ++i) {
        (*samples)[i] = std::sin(0.37 * static_cast<double>(channel) + 0.011 * static_cast<double>(i)) * std::exp(-1e-5 * static_cast<double>(i));
    }

    return true;
}

ChannelSampleSetConstPtr
unevenInput()
{
    std::shared_ptr<ChannelSampleSet> set = std::make_shared<ChannelSampleSet>();

    for (const std::string& name : { std::string("c2"), std::string("passed") }) {
        ChannelDescription description;
        description.name = name;
        description.startFrame = 1.;
        for (int i = 0; i < 700; ++i) {
            description.samples.push_back(std::cos(0.013 * i));
        }
        std::string error;
        EXPECT_TRUE(set->addChannel(std::move(description), &error)) << error;
    }

    return set;
}

} // namespace

TEST(ChannelGenerator, CookRunsOnTheCallerAndGlobalPoolThreads)
{
    const PoolThreads threads(allPoolThreads());
    const QThread* const caller = QThread::currentThread();
    const ChannelCookContext context(settingsFor(20000));
    std::mutex mutex;
    std::vector<std::string> foreign;

    const ChannelGenerator::FillChannel fill = [&](std::size_t channel, std::vector<double>* samples, std::string*) {
        QThread* const thread = QThread::currentThread();
        if ((thread != caller) && (thread->objectName() != QLatin1String("Thread (pooled)"))) {
            std::lock_guard<std::mutex> lock(mutex);
            foreign.push_back(thread->objectName().toStdString());
        }

        return fillUneven(channel, samples);
    };
    ChannelSampleSet out;
    std::string error;

    ASSERT_TRUE(ChannelGenerator::cookChannels(context, namesFor(24), fill, &out, &error)) << error;
    EXPECT_EQ(24u, out.channelCount());
    EXPECT_TRUE(foreign.empty()) << foreign.size() << " channels were filled on a thread of no pool";
}

TEST(ChannelGenerator, ThreadCountIsAtMostTheChannelsAndThePoolBudget)
{
    {
        const PoolThreads threads(allPoolThreads() + 2);
        const int budget = std::max(1, appPTR->getNCPUsAvailableForEffect());
        const int count = ChannelGenerator::cookThreadCount(1000);
        EXPECT_GE(count, 1);
        EXPECT_LE(count, budget);
        EXPECT_EQ(std::min(3, budget), ChannelGenerator::cookThreadCount(3));
        EXPECT_EQ(1, ChannelGenerator::cookThreadCount(1));
    }
    {
        const PoolThreads threads(1);
        EXPECT_EQ(1, ChannelGenerator::cookThreadCount(1000));
    }
}

// A cook is started on a pool thread, which gives its slot back while it cooks: a one-thread pool
// still cooks on two threads.
TEST(ChannelGenerator, CookOnTheOnlyPoolThreadAlsoUsesAnother)
{
    const int expected = 2;
    const PoolThreads threads(1);
    const ChannelCookContext context(settingsFor(3000));
    std::mutex mutex;
    std::set<const QThread*> seen;
    std::atomic<int> entered(0);
    std::atomic<bool> met(false);

    const ChannelGenerator::FillChannel fill = [&](std::size_t channel, std::vector<double>* samples, std::string*) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            seen.insert(QThread::currentThread());
        }
        // Holds the first channels until a second thread takes one, so the first cannot take them all.
        ++entered;
        for (int waited = 0; !met.load() && (waited < 2000); ++waited) {
            if (entered.load() >= expected) {
                met.store(true);
            } else {
                QThread::msleep(1);
            }
        }
        met.store(true);

        return fillUneven(channel, samples);
    };
    std::atomic<int> poolCount(0);
    std::atomic<bool> cooked(false);
    ChannelSampleSet out;
    std::string error;

    QThreadPool::globalInstance()->start([&]() {
        poolCount.store(ChannelGenerator::cookThreadCount(8));
        cooked.store(ChannelGenerator::cookChannels(context, namesFor(8), fill, &out, &error));
    });
    QThreadPool::globalInstance()->waitForDone();

    EXPECT_TRUE(cooked.load()) << error;
    EXPECT_EQ(8u, out.channelCount());
    EXPECT_EQ(expected, poolCount.load());
    EXPECT_EQ(static_cast<std::size_t>(expected), seen.size());
    EXPECT_EQ(0, QThreadPool::globalInstance()->activeThreadCount());
    EXPECT_EQ(1, QThreadPool::globalInstance()->maxThreadCount());
}

TEST(ChannelGenerator, SameSamplesWithOneAndAllPoolThreads)
{
    const ChannelCookContext context(settingsFor(5000), { unevenInput() });
    std::vector<std::string> names = namesFor(17);
    const ChannelGenerator::FillChannel fill = [](std::size_t channel, std::vector<double>* samples, std::string*) {
        return fillUneven(channel, samples);
    };
    ChannelSampleSet one;
    ChannelSampleSet all;
    std::string error;
    {
        const PoolThreads threads(1);
        ASSERT_TRUE(ChannelGenerator::cookChannels(context, names, fill, &one, &error)) << error;
    }
    {
        const PoolThreads threads(allPoolThreads());
        ASSERT_TRUE(ChannelGenerator::cookChannels(context, names, fill, &all, &error)) << error;
    }

    ASSERT_EQ(18u, one.channelCount());
    ASSERT_EQ(one.channelCount(), all.channelCount());
    for (std::size_t c = 0; c < one.channelCount(); ++c) {
        EXPECT_EQ(one.channel(c).name(), all.channel(c).name());
        EXPECT_EQ(one.channel(c).samples(), all.channel(c).samples()) << one.channel(c).name();
    }
}

TEST(ChannelGenerator, CancelSeenWithinOneIntervalOnThePool)
{
    const PoolThreads threads(allPoolThreads());
    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    const ChannelCookContext context(settingsFor(200000), {}, cancelled);
    const std::size_t cancelAt = 3 * kChannelCookCancelInterval + 100;
    std::atomic<std::size_t> mostAfterCancel(0);

    const ChannelGenerator::FillChannel fill = [&](std::size_t channel, std::vector<double>* samples, std::string*) {
        std::size_t afterCancel = 0;
        bool finished = true;
        for (std::size_t i = 0; i < samples->size(); ++i) {
            if ((i % kChannelCookCancelInterval == 0) && context.isCancelled()) {
                finished = false;
                break;
            }
            if ((channel == 0) && (i == cancelAt)) {
                cancelled->store(true);
            }
            if (cancelled->load()) {
                ++afterCancel;
            }
            (*samples)[i] = static_cast<double>(i);
        }
        std::size_t most = mostAfterCancel;
        while ((afterCancel > most) && !mostAfterCancel.compare_exchange_weak(most, afterCancel)) {
        }

        return finished;
    };
    ChannelSampleSet out;
    std::string error;

    EXPECT_FALSE(ChannelGenerator::cookChannels(context, namesFor(16), fill, &out, &error));
    EXPECT_EQ(0u, out.channelCount());
    EXPECT_LE(mostAfterCancel.load(), (std::size_t)kChannelCookCancelInterval);
}

// The calling thread takes channels like any helper, so a cook started on the only pool thread
// cannot wait for a helper that never starts.
TEST(ChannelGenerator, CompletesWithEveryPoolThreadBusy)
{
    const PoolThreads threads(1);
    const PoolBlocker blocker;
    const ChannelCookContext context(settingsFor(3000));
    const ChannelGenerator::FillChannel fill = [](std::size_t channel, std::vector<double>* samples, std::string*) {
        return fillUneven(channel, samples);
    };
    ChannelSampleSet out;
    std::string error;

    ASSERT_TRUE(ChannelGenerator::cookChannels(context, namesFor(8), fill, &out, &error)) << error;
    EXPECT_EQ(8u, out.channelCount());
}
