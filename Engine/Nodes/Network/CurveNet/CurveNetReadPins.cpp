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

#include "CurveNetReadPins.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/ThreadPool.h"

NATRON_NAMESPACE_ENTER

namespace {

const CurveNetReadPins::PinConstPtr&
emptyPin()
{
    static const CurveNetReadPins::PinConstPtr pin = std::make_shared<const CurveNetReadPins::Pin>();

    return pin;
}

bool
onMainThread()
{
    const QCoreApplication* const app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

// Short enough that an aborted render returns promptly, long enough not to spin.
const std::chrono::milliseconds kAbortPollInterval(5);

// Shared by every node, so that a pin made again for a node nobody read meanwhile never repeats
// the serial, and so the content hash, of one it replaced.
U64
nextSerial()
{
    static std::atomic<U64> last { 0 };

    return ++last;
}

CurveNetReadPins::PinConstPtr
freshEmptyPin()
{
    std::shared_ptr<CurveNetReadPins::Pin> pin = std::make_shared<CurveNetReadPins::Pin>();
    pin->serial = nextSerial();

    return pin;
}

} // namespace

struct CurveNetReadPins::Entry {
    struct ReaderRecord {
        U64 id = 0;
        std::weak_ptr<Reader> reader;
        CurveNetDemand demand;
    };

    NodeWPtr node;
    std::unique_ptr<CurveNetCookScheduler::Subscription> subscription;
    std::atomic<std::shared_ptr<const Pin>> pin;

    // Main thread.
    std::vector<ReaderRecord> readers;
    CurveNetDemand demand;

    Entry()
        : pin(freshEmptyPin())
    {
    }

    CurveNetDemand unitedDemand() const
    {
        CurveNetDemand united;
        for (const ReaderRecord& record : readers) {
            united = united.united(record.demand);
        }

        return united;
    }
};

struct CurveNetReadPins::Implementation {
    typedef std::shared_ptr<Entry> EntryPtr;

    CurveNetCookScheduler* const scheduler;

    // Guards the map alone, for pin() on other threads; only the main thread changes it.
    mutable std::mutex mutex;
    std::map<NodeWPtr, EntryPtr, std::owner_less<NodeWPtr>> entries;

    U64 lastId = 0;

    // A pin changed or the pins close: waitFor() looks again.
    mutable std::mutex waitMutex;
    mutable std::condition_variable changed;
    U64 generation = 0;
    bool closed = false;

    explicit Implementation(CurveNetCookScheduler* scheduler_)
        : scheduler(scheduler_)
    {
    }

    EntryPtr find(const NodePtr& node) const
    {
        if (!node) {
            return EntryPtr();
        }
        std::lock_guard<std::mutex> lock(mutex);
        const std::map<NodeWPtr, EntryPtr, std::owner_less<NodeWPtr>>::const_iterator found = entries.find(NodeWPtr(node));

        return (found == entries.end()) ? EntryPtr() : found->second;
    }

    U64 currentGeneration() const
    {
        std::lock_guard<std::mutex> lock(waitMutex);

        return generation;
    }

    void wake()
    {
        {
            std::lock_guard<std::mutex> lock(waitMutex);
            ++generation;
        }
        changed.notify_all();
    }

    // Returns whether the set changed, which is what readers are told about.
    bool update(Entry& entry)
    {
        if (!entry.subscription) {
            return false;
        }
        const CurveNetCookScheduler::Published published = entry.subscription->published();
        const PinConstPtr current = entry.pin.load();
        std::shared_ptr<Pin> next = std::make_shared<Pin>(*current);
        bool newSet = false;
        bool changedError = false;

        if (published.set && ((published.set != current->set) || (published.hash != current->cookHash))) {
            next->set = published.set;
            next->cookHash = published.hash;
            next->serial = nextSerial();
            newSet = true;
        }
        // A failure is kept while the node cooks again: it stands for its own hash only.
        if (!published.error.empty()) {
            if ((published.error != current->error) || (published.errorHash != current->errorHash)) {
                next->error = published.error;
                next->errorHash = published.errorHash;
                changedError = true;
            }
        } else if (!current->error.empty() && !published.cooking) {
            next->error.clear();
            next->errorHash = 0;
            changedError = true;
        }
        const std::string cancelError = published.cancelled ? "The cook of " + published.cancelledNode + " was cancelled" : std::string();
        const U64 cancelledHash = published.cancelled ? published.cancelledHash : 0;
        if ((cancelError != current->cancelError) || (cancelledHash != current->cancelledHash)) {
            next->cancelError = cancelError;
            next->cancelledHash = cancelledHash;
            changedError = true;
        }
        if (!newSet && !changedError) {
            return false;
        }
        entry.pin.store(std::shared_ptr<const Pin>(std::move(next)));
        wake();

        return newSet;
    }

    void tellReaders(const EntryPtr& entry)
    {
        std::vector<ReaderPtr> readers;
        readers.reserve(entry->readers.size());
        for (const Entry::ReaderRecord& record : entry->readers) {
            if (ReaderPtr reader = record.reader.lock()) {
                readers.push_back(std::move(reader));
            }
        }
        // A reader may acquire or release handles, this one's included.
        for (const ReaderPtr& reader : readers) {
            if (*reader) {
                (*reader)();
            }
        }
    }

    void onPublished(const std::weak_ptr<Entry>& weakEntry)
    {
        const EntryPtr entry = weakEntry.lock();
        if (entry && update(*entry)) {
            tellReaders(entry);
        }
    }

    void release(const EntryPtr& entry,
                 U64 id)
    {
        std::vector<Entry::ReaderRecord>& readers = entry->readers;
        readers.erase(std::remove_if(readers.begin(), readers.end(), [id](const Entry::ReaderRecord& record) { return record.id == id; }), readers.end());
        if (!readers.empty()) {
            const CurveNetDemand demand = entry->unitedDemand();
            if ((demand != entry->demand) && entry->subscription) {
                entry->demand = demand;
                entry->subscription->setExtraDemand(demand);
            }

            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (std::map<NodeWPtr, EntryPtr, std::owner_less<NodeWPtr>>::iterator it = entries.begin(); it != entries.end(); ++it) {
                if (it->second == entry) {
                    entries.erase(it);
                    break;
                }
            }
        }
        // Destroying the subscription may call back, so it is done with the map left consistent.
        std::unique_ptr<CurveNetCookScheduler::Subscription> subscription = std::move(entry->subscription);
        subscription.reset();
        wake();
    }
};

CurveNetReadPins::Handle::Handle(const std::shared_ptr<Implementation>& pins,
                                 const std::shared_ptr<Entry>& entry,
                                 U64 id)
    : _pins(pins)
    , _entry(entry)
    , _id(id)
{
}

CurveNetReadPins::Handle::~Handle()
{
    const std::shared_ptr<Implementation> pins = _pins.lock();
    const std::shared_ptr<Entry> entry = _entry.lock();

    if (pins && entry) {
        pins->release(entry, _id);
    }
}

CurveNetReadPins::CurveNetReadPins(CurveNetCookScheduler* scheduler)
    : _imp(std::make_shared<Implementation>(scheduler))
{
}

CurveNetReadPins::~CurveNetReadPins()
{
    std::map<NodeWPtr, Implementation::EntryPtr, std::owner_less<NodeWPtr>> entries;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        entries.swap(_imp->entries);
    }
    for (std::pair<const NodeWPtr, Implementation::EntryPtr>& entry : entries) {
        entry.second->subscription.reset();
    }
    {
        std::lock_guard<std::mutex> lock(_imp->waitMutex);
        _imp->closed = true;
        ++_imp->generation;
    }
    _imp->changed.notify_all();
}

std::unique_ptr<CurveNetReadPins::Handle>
CurveNetReadPins::acquire(const NodePtr& node,
                          const ReaderPtr& reader,
                          const CurveNetDemand& extraDemand)
{
    if (!node || !_imp->scheduler) {
        return std::unique_ptr<Handle>();
    }
    Implementation::EntryPtr entry = _imp->find(node);
    const bool created = !entry;
    if (created) {
        entry = std::make_shared<Entry>();
        entry->node = node;
    }
    Entry::ReaderRecord record;
    record.id = ++_imp->lastId;
    record.reader = reader;
    record.demand = extraDemand;
    entry->readers.push_back(record);
    const CurveNetDemand demand = entry->unitedDemand();

    if (created) {
        entry->demand = demand;
        {
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->entries[NodeWPtr(node)] = entry;
        }
        const std::weak_ptr<Implementation> weakPins = _imp;
        const std::weak_ptr<Entry> weakEntry = entry;
        entry->subscription = _imp->scheduler->subscribe(node, [weakPins, weakEntry]() {
            if (const std::shared_ptr<Implementation> pins = weakPins.lock()) {
                pins->onPublished(weakEntry);
            } }, demand);
        // A set already cooked for the node's state is pinned at once, without telling anyone.
        (void)_imp->update(*entry);
    } else if ((demand != entry->demand) && entry->subscription) {
        entry->demand = demand;
        entry->subscription->setExtraDemand(demand);
    }

    return std::unique_ptr<Handle>(new Handle(_imp, entry, record.id));
}

CurveNetReadPins::PinConstPtr
CurveNetReadPins::pin(const NodePtr& node) const
{
    const Implementation::EntryPtr entry = _imp->find(node);

    return entry ? PinConstPtr(entry->pin.load()) : emptyPin();
}

std::vector<NodePtr>
CurveNetReadPins::readNodes() const
{
    std::vector<NodePtr> nodes;
    std::lock_guard<std::mutex> lock(_imp->mutex);
    nodes.reserve(_imp->entries.size());
    for (const std::pair<const NodeWPtr, Implementation::EntryPtr>& entry : _imp->entries) {
        if (const NodePtr node = entry.second->node.lock()) {
            nodes.push_back(node);
        }
    }

    return nodes;
}

CurveNetReadPins::WaitResult
CurveNetReadPins::waitFor(const NodePtr& node,
                          U64 hash,
                          const std::function<bool()>& isAborted,
                          std::string* error) const
{
    return waitUntilCooked(node, [hash]() { return hash; }, isAborted, error);
}

CurveNetReadPins::WaitResult
CurveNetReadPins::waitUntilCooked(const NodePtr& node,
                                  const std::function<U64()>& hashNow,
                                  const std::function<bool()>& isAborted,
                                  std::string* error) const
{
    // Kept alive should the pins be destroyed meanwhile.
    const std::shared_ptr<Implementation> imp = _imp;
    const bool mainThread = onMainThread();

    for (;;) {
        const U64 generation = imp->currentGeneration();
        const Implementation::EntryPtr entry = imp->find(node);
        if (!entry) {
            return WaitResult::eUnread;
        }
        const U64 hash = hashNow();
        const PinConstPtr current = entry->pin.load();
        if (current->set && (current->cookHash == hash)) {
            return WaitResult::eReady;
        }
        if (!current->error.empty() && (current->errorHash == hash)) {
            if (error) {
                *error = current->error;
            }

            return WaitResult::eFailed;
        }
        if (!current->cancelError.empty() && (current->cancelledHash == hash)) {
            if (error) {
                *error = current->cancelError;
            }

            return WaitResult::eCancelled;
        }
        if (mainThread || (isAborted && isAborted())) {
            return WaitResult::eAborted;
        }
        std::unique_lock<std::mutex> lock(imp->waitMutex);
        if (imp->closed) {
            return WaitResult::eUnread;
        }
        (void)imp->changed.wait_for(lock, kAbortPollInterval, [&]() { return imp->closed || (imp->generation != generation); });
    }
}

CurveNetReadPins::PinConstPtr
CurveNetReadPins::pinForRender(const NodePtr& node) const
{
    AbortableThread* const thread = dynamic_cast<AbortableThread*>(QThread::currentThread());
    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr root;
    if (!node || !thread || !thread->getAbortInfo(&userInteraction, &abortInfo, &root) || !abortInfo) {
        return PinConstPtr();
    }
    const PinConstPtr now = pin(node);
    if (now->set && (now->cookHash == node->getContentHash())) {
        return now;
    }

    WaitResult result;
    {
        // A cook may evaluate Python expressions.
        const PythonUnlockedWhileWaiting unlocked;
        // The hash is read again each time: after an edit meanwhile the one read first is never
        // cooked, and only the abort would end the wait.
        result = waitUntilCooked(node, [&node]() { return node->getContentHash(); }, [&abortInfo]() { return abortInfo->isAborted(); });
    }
    switch (result) {
    case WaitResult::eReady:
        return pin(node);
    case WaitResult::eFailed:
    case WaitResult::eCancelled:
        abortInfo->setAborted();
        break;
    case WaitResult::eAborted:
    case WaitResult::eUnread:
        break;
    }

    return PinConstPtr();
}

NATRON_NAMESPACE_EXIT
