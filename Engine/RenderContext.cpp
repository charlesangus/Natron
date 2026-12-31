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

#include "RenderContext.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <string>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

namespace {

std::atomic<U64>&
renderContextReadsGeneration()
{
    // Starts above 0 so that a memo stamped 0 is never current.
    static std::atomic<U64> generation(1);

    return generation;
}

std::atomic<bool> g_nonEmptyContextBuilt(false);

U64
doubleBits(double value)
{
    U64 bits;
    std::memcpy(&bits, &value, sizeof(bits));

    return bits;
}

struct ValueHasher {
    ContentHasher* h;

    void operator()(bool v) const { h->appendBool(v); }
    void operator()(std::int64_t v) const { h->appendI64(v); }
    void operator()(double v) const { h->appendU64(doubleBits(v)); }
    void operator()(const std::string& v) const { h->appendString(v); }

    void operator()(const std::vector<double>& v) const
    {
        h->appendU64(v.size());
        for (double d : v) {
            h->appendU64(doubleBits(d));
        }
    }

    void operator()(const std::vector<std::int64_t>& v) const
    {
        h->appendU64(v.size());
        for (std::int64_t i : v) {
            h->appendI64(i);
        }
    }

    void operator()(const std::vector<std::string>& v) const
    {
        h->appendU64(v.size());
        for (const std::string& s : v) {
            h->appendString(s);
        }
    }

    void operator()(const RenderContextBinding& v) const
    {
        if (ContentHasher::isSalted(v.identity)) {
            ContentHasher::noteSalted();
        }
        h->appendU64(v.identity);
    }
};

struct ValueEquals {
    bool operator()(double a,
                    double b) const
    {
        return doubleBits(a) == doubleBits(b);
    }

    bool operator()(const std::vector<double>& a,
                    const std::vector<double>& b) const
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (doubleBits(a[i]) != doubleBits(b[i])) {
                return false;
            }
        }

        return true;
    }

    bool operator()(const RenderContextBinding& a,
                    const RenderContextBinding& b) const
    {
        return a.identity == b.identity;
    }

    template <typename T>
    bool operator()(const T& a,
                    const T& b) const
    {
        return a == b;
    }

    template <typename T, typename U>
    bool operator()(const T&,
                    const U&) const
    {
        return false;
    }
};

} // namespace

RenderContextName
RenderContextName::plain(const std::string& name)
{
    return RenderContextName(std::string(), name);
}

RenderContextName
RenderContextName::loop(const std::string& name)
{
    return RenderContextName("loop", name);
}

RenderContextName
RenderContextName::loops(const std::string& loopName,
                         const std::string& name)
{
    return RenderContextName("loops." + loopName, name);
}

RenderContextName
RenderContextName::loopFold(const std::string& name)
{
    return RenderContextName("loopFold", name);
}

bool
renderContextHasLoopVariables(const RenderContextPtr& context)
{
    if (!context) {
        return false;
    }
    for (const RenderContext::Entry& entry : context->entries()) {
        const std::string& ns = entry.first.ns;
        if ((ns == "loop") || (ns == "loopFold") || (ns.compare(0, 6, "loops.") == 0)) {
            return true;
        }
    }

    return false;
}

RenderContextName
RenderContextName::choiceLabels(const std::string& name)
{
    return RenderContextName("choiceLabels", name);
}

RenderContextName
RenderContextName::udimTile()
{
    return RenderContextName("udim", "tile");
}

RenderContextName
RenderContextName::fileStamps()
{
    return RenderContextName("fileStamps", std::string());
}

RenderContextName
RenderContextName::overriddenFileStamps()
{
    return RenderContextName("overriddenFileStamps", std::string());
}

RenderContextName
RenderContextName::oneUse(const std::string& owner,
                          const std::string& name)
{
    return RenderContextName("oneUse." + owner, name);
}

RenderContextName
RenderContextName::viewerDisplay()
{
    return RenderContextName("viewer", "display");
}

RenderContextName
RenderContextName::viewerProcess(const std::string& name)
{
    return RenderContextName("viewerProcess", name);
}

bool
RenderContextName::isOneUse() const
{
    return ns.compare(0, 7, "oneUse.") == 0;
}

bool
renderContextHasOneUseVariables(const RenderContextPtr& context)
{
    if (!context) {
        return false;
    }
    for (const RenderContext::Entry& entry : context->entries()) {
        if (entry.first.isOneUse()) {
            return true;
        }
    }

    return false;
}

namespace {
U64
bindingIdentity(const KnobIPtr& knob,
                const std::string& name,
                const RenderContextPtr& captured)
{
    ContentHasher::SaltScope salt;
    ContentHasher h;
    U64 contentHash = 0;
    std::string owner;
    if (knob) {
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knob.get());
        if (helper) {
            helper->getMemoizedValueContext(0, &contentHash);
        } else {
            contentHash = knob->getContentHash();
        }
        // Knobs with equal curves or expressions are still different variables.
        const EffectInstance* effect = dynamic_cast<const EffectInstance*>(knob->getHolder());
        const NodePtr node = effect ? effect->getNode() : NodePtr();
        owner = (node ? node->getFullyQualifiedName() : std::string()) + '.' + knob->getName();
    }
    h.appendString(owner);
    h.appendU64(contentHash);
    h.appendString(name);
    const U64 capturedHash = captured->hash();
    if (ContentHasher::isSalted(capturedHash)) {
        ContentHasher::noteSalted();
    }
    h.appendU64(capturedHash);

    return ContentHasher::withSaltFlag(h.finalize(), salt.salted());
}
} // anonymous namespace

RenderContextBinding
RenderContextBinding::create(const KnobIPtr& knob,
                             const std::string& name,
                             const RenderContextPtr& captured)
{
    RenderContextBinding binding;
    binding.knob = knob;
    binding.captured = captured ? captured : RenderContext::empty();
    binding.identity = bindingIdentity(knob, name, binding.captured);

    return binding;
}

RenderContextBindingsSnapshot::RenderContextBindingsSnapshot(const RenderContextPtr& context)
{
    collect(context);
    if (!_bound.empty()) {
        _context = context;
    }
}

void
RenderContextBindingsSnapshot::collect(const RenderContextPtr& context)
{
    if (!context) {
        return;
    }
    for (const RenderContext::Entry& entry : context->entries()) {
        const RenderContextBinding* binding = std::get_if<RenderContextBinding>(&entry.second);
        if (!binding) {
            continue;
        }
        Bound bound;
        bound.binding = binding;
        bound.name = entry.first.name;
        const KnobIPtr knob = binding->knob.lock();
        const EffectInstance* effect = knob ? dynamic_cast<const EffectInstance*>(knob->getHolder()) : 0;
        bound.node = effect ? effect->getNode() : NodePtr();
        bound.marks = bound.node ? bound.node->getHashMarkCount() : 0;
        _bound.push_back(bound);
        // The bound knob's value reads the captured context's bindings live in turn.
        collect(binding->captured);
    }
}

bool
RenderContextBindingsSnapshot::identitiesCurrent() const
{
    for (const Bound& bound : _bound) {
        const KnobIPtr knob = bound.binding->knob.lock();
        if (!knob || (bindingIdentity(knob, bound.name, bound.binding->captured) != bound.binding->identity)) {
            return false;
        }
    }

    return true;
}

bool
RenderContextBindingsSnapshot::marksUnmoved() const
{
    for (const Bound& bound : _bound) {
        if (bound.node && (bound.node->getHashMarkCount() != bound.marks)) {
            return false;
        }
    }

    return true;
}

bool
RenderContextBindingsSnapshot::isCurrent() const
{
    if (_bound.empty()) {
        return true;
    }

    return identitiesCurrent() && KnobContentWrite::noneInFlight() && marksUnmoved();
}

bool
renderContextValuesEqual(const RenderContextValue& a,
                         const RenderContextValue& b)
{
    return std::visit(ValueEquals(), a, b);
}

RenderContextReadSet
RenderContextReadSet::all()
{
    RenderContextReadSet reads;

    reads.setReadsAll();

    return reads;
}

void
RenderContextReadSet::add(const RenderContextName& name)
{
    if (_readsAll) {
        return;
    }
    std::vector<RenderContextName>::iterator it = std::lower_bound(_names.begin(), _names.end(), name);
    if ((it == _names.end()) || (*it != name)) {
        _names.insert(it, name);
    }
}

void
RenderContextReadSet::merge(const RenderContextReadSet& other)
{
    if (_readsAll) {
        return;
    }
    if (other._readsAll) {
        setReadsAll();

        return;
    }
    if (other._names.empty()) {
        return;
    }
    if (_names.empty()) {
        _names = other._names;

        return;
    }
    std::vector<RenderContextName> merged;
    merged.reserve(_names.size() + other._names.size());
    std::set_union(_names.begin(), _names.end(), other._names.begin(), other._names.end(), std::back_inserter(merged));
    _names.swap(merged);
}

void
RenderContextReadSet::setReadsAll()
{
    _readsAll = true;
    _names.clear();
}

bool
RenderContextReadSet::contains(const RenderContextName& name) const
{
    return _readsAll || std::binary_search(_names.begin(), _names.end(), name);
}

namespace {
std::mutex g_viewerDisplayReadersMutex;
std::map<std::string, int> g_viewerDisplayReaders;
std::atomic<U64> g_viewerDisplayState { 0 };

// Called with g_viewerDisplayReadersMutex held.
void
updateViewerDisplayState()
{
    if (g_viewerDisplayReaders.empty()) {
        g_viewerDisplayState = 0;

        return;
    }
    ContentHasher h;
    for (std::map<std::string, int>::const_iterator it = g_viewerDisplayReaders.begin(); it != g_viewerDisplayReaders.end(); ++it) {
        h.appendString(it->first);
        h.appendI64(it->second);
    }
    const U64 state = h.finalize();
    g_viewerDisplayState = state ? state : 1;
}
} // anonymous namespace

void
addViewerDisplayReader(const std::string& id)
{
    std::lock_guard<std::mutex> lock(g_viewerDisplayReadersMutex);
    ++g_viewerDisplayReaders[id];
    updateViewerDisplayState();
}

void
removeViewerDisplayReader(const std::string& id)
{
    std::lock_guard<std::mutex> lock(g_viewerDisplayReadersMutex);
    std::map<std::string, int>::iterator it = g_viewerDisplayReaders.find(id);
    if (it == g_viewerDisplayReaders.end()) {
        return;
    }
    if (--it->second <= 0) {
        g_viewerDisplayReaders.erase(it);
    }
    updateViewerDisplayState();
}

bool
viewerDisplayHasReaders()
{
    return g_viewerDisplayState.load() != 0;
}

U64
getViewerDisplayState()
{
    return g_viewerDisplayState.load();
}

RenderContextPtr
withViewerDisplay(const RenderContextPtr& context)
{
    return RenderContext::Builder(context).set(RenderContextName::viewerDisplay(), RenderContextValue((std::int64_t)getViewerDisplayState())).build();
}

bool
renderContextsInUse()
{
    return g_nonEmptyContextBuilt.load(std::memory_order_relaxed);
}

U64
getRenderContextReadsGeneration()
{
    return renderContextReadsGeneration().load();
}

void
invalidateRenderContextReads()
{
    renderContextReadsGeneration().fetch_add(1);
}

RenderContext::Builder::Builder(const RenderContextPtr& base)
{
    if (base) {
        for (const Entry& entry : base->entries()) {
            _entries.insert(entry);
        }
    }
}

RenderContext::Builder&
RenderContext::Builder::set(const RenderContextName& name,
                            const RenderContextValue& value)
{
    _entries[name] = value;

    return *this;
}

RenderContext::Builder&
RenderContext::Builder::erase(const RenderContextName& name)
{
    _entries.erase(name);

    return *this;
}

RenderContextPtr
RenderContext::Builder::build() const
{
    if (_entries.empty()) {
        return RenderContext::empty();
    }
    std::vector<Entry> sorted(_entries.begin(), _entries.end());

    return RenderContext::create(std::move(sorted));
}

RenderContext::RenderContext(std::vector<Entry>&& sortedEntries)
    : _entries(std::move(sortedEntries))
    , _hash(0)
{
    if (_entries.empty()) {
        return;
    }
    g_nonEmptyContextBuilt.store(true, std::memory_order_relaxed);
    ContentHasher::SaltScope salt;
    ContentHasher h;
    h.appendU64(_entries.size());
    ValueHasher valueHasher = { &h };
    for (const Entry& entry : _entries) {
        h.appendString(entry.first.ns);
        h.appendString(entry.first.name);
        h.appendU64(entry.second.index());
        std::visit(valueHasher, entry.second);
    }
    _hash = ContentHasher::withSaltFlag(h.finalize(), salt.salted());
}

RenderContextPtr
RenderContext::create(std::vector<Entry>&& sortedEntries)
{
    return RenderContextPtr(new RenderContext(std::move(sortedEntries)));
}

RenderContextPtr
RenderContext::empty()
{
    static const RenderContextPtr emptyContext = create(std::vector<Entry>());

    return emptyContext;
}

RenderContextPtr
RenderContext::overlay(const RenderContextPtr& other) const
{
    if (!other || other->isEmpty()) {
        return shared_from_this();
    }
    if (isEmpty()) {
        return other;
    }
    std::vector<Entry> merged;
    merged.reserve(_entries.size() + other->_entries.size());
    std::vector<Entry>::const_iterator mine = _entries.begin();
    std::vector<Entry>::const_iterator theirs = other->_entries.begin();
    while ((mine != _entries.end()) || (theirs != other->_entries.end())) {
        if (theirs == other->_entries.end()) {
            merged.push_back(*mine++);
        } else if ((mine == _entries.end()) || (theirs->first < mine->first)) {
            merged.push_back(*theirs++);
        } else if (mine->first < theirs->first) {
            merged.push_back(*mine++);
        } else {
            merged.push_back(*theirs++);
            ++mine;
        }
    }

    return create(std::move(merged));
}

RenderContextPtr
RenderContext::restrictTo(const RenderContextReadSet& reads) const
{
    if (reads.readsAll()) {
        return shared_from_this();
    }
    if (isEmpty() || reads.empty()) {
        return empty();
    }
    const auto isRead = [&reads](const Entry& entry) { return reads.contains(entry.first); };
    const std::size_t numKept = (std::size_t)std::count_if(_entries.begin(), _entries.end(), isRead);
    if (numKept == _entries.size()) {
        return shared_from_this();
    }
    if (numKept == 0) {
        return empty();
    }
    std::vector<Entry> kept;
    kept.reserve(numKept);
    std::copy_if(_entries.begin(), _entries.end(), std::back_inserter(kept), isRead);

    return create(std::move(kept));
}

const RenderContextValue*
RenderContext::find(const RenderContextName& name) const
{
    std::vector<Entry>::const_iterator it = std::lower_bound(_entries.begin(), _entries.end(), name,
                                                             [](const Entry& entry, const RenderContextName& wanted) { return entry.first < wanted; });
    if ((it == _entries.end()) || (it->first != name)) {
        return 0;
    }

    return &it->second;
}

bool
RenderContext::operator==(const RenderContext& other) const
{
    if ((_hash != other._hash) || (_entries.size() != other._entries.size())) {
        return false;
    }
    for (std::size_t i = 0; i < _entries.size(); ++i) {
        if ((_entries[i].first != other._entries[i].first) || !renderContextValuesEqual(_entries[i].second, other._entries[i].second)) {
            return false;
        }
    }

    return true;
}

U64
mixRenderContextKey(U64 hash,
                    U64 contextKey)
{
    if (contextKey == 0) {
        return hash;
    }
    ContentHasher h;
    h.appendU64(hash);
    h.appendU64(contextKey);

    return ContentHasher::withSaltFlag(h.finalize(), ContentHasher::isSalted(hash) || ContentHasher::isSalted(contextKey));
}

NATRON_NAMESPACE_EXIT
