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

#include "MtlxSceneIndex.h"

#include "MtlxTranslationTimings.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifdef emit
#define NATRON_MTLXSCENEINDEX_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#ifdef NATRON_MTLXSCENEINDEX_CPP_RESTORE_EMIT
#undef NATRON_MTLXSCENEINDEX_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

const TfToken&
mtlxContext()
{
    static const TfToken token("mtlx");
    return token;
}

struct BackendRegistry {
    std::mutex mutex;
    std::map<std::string, MtlxBackendFactory> factories;
    std::set<std::string> registered;
};

BackendRegistry&
backendRegistry()
{
    static BackendRegistry registry;
    return registry;
}

struct InstanceRegistry {
    std::mutex mutex;
    // The raw pointer identifies the index without dereferencing the weak pointer, which may
    // already read as expired while the index is being destroyed.
    std::map<std::string, std::pair<const MtlxSceneIndex*, MtlxSceneIndexPtr>> byId;
};

InstanceRegistry&
instanceRegistry()
{
    static InstanceRegistry registry;
    return registry;
}

thread_local MtlxSceneIndex::EngineScope* activeScope = nullptr;

bool
hasName(const TfTokenVector& names,
        const TfToken& name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

// HdDataSourceMaterialNetworkInterface deletes by overlaying a block data source, which Get() hides
// but GetNames() still lists. Renderers walking the node and terminal names then meet a name with
// no data, or an authored name that is not a valid prim name, and fail on it.
HdContainerDataSourceHandle
withoutDeletedEntries(const HdContainerDataSourceHandle& container)
{
    if (!container) {
        return container;
    }
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> values;
    for (const TfToken& name : container->GetNames()) {
        HdDataSourceBaseHandle child = container->Get(name);
        if (!child || HdBlockDataSource::Cast(child)) {
            continue;
        }
        if (const HdContainerDataSourceHandle nested = HdContainerDataSource::Cast(child)) {
            child = withoutDeletedEntries(nested);
        }
        names.push_back(name);
        values.push_back(child);
    }
    return HdRetainedContainerDataSource::New(names.size(), names.data(), values.data());
}

// The material network interface of this USD version cannot set config, so the backend's terminal
// config goes in as an overlay under the network, which keeps any key the material authors.
HdContainerDataSourceHandle
withDefaultConfig(const HdContainerDataSourceHandle& network,
                  const std::map<std::string, PXR_NS::VtValue>& defaults)
{
    if (!network || defaults.empty()) {
        return network;
    }
    const HdContainerDataSourceHandle authored = HdContainerDataSource::Cast(network->Get(HdMaterialNetworkSchemaTokens->config));
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> values;
    for (const auto& entry : defaults) {
        const TfToken key(entry.first);
        if (authored && hasName(authored->GetNames(), key)) {
            continue;
        }
        names.push_back(key);
        values.push_back(HdRetainedSampledDataSource::New(entry.second));
    }
    if (names.empty()) {
        return network;
    }
    const HdContainerDataSourceHandle config = HdRetainedContainerDataSource::New(names.size(), names.data(), values.data());
    const TfToken configName = HdMaterialNetworkSchemaTokens->config;
    const HdContainerDataSourceHandle added = HdRetainedContainerDataSource::New(configName, config);
    return HdOverlayContainerDataSource::New(network, added);
}
} // anon namespace

struct MtlxSceneIndexState {
    struct Entry {
        Entry(std::string key, double atFrame)
            : colourKey(std::move(key))
            , frame(atFrame)
        {
        }

        const std::string colourKey;
        const double frame;
        std::atomic<bool> timeDependent { false };
        std::once_flag once;
        std::atomic<bool> ready { false };
        HdContainerDataSourceHandle network;
        MtlxMaterialReport report;
    };

    std::shared_ptr<const MtlxBackend> backend;
    const MtlxLibrary* library = nullptr;
    TfToken context;
    HdDataSourceLocator mtlxLocator;
    HdDataSourceLocator contextLocator;
    std::atomic<std::uint64_t> translations { 0 };

    mutable std::mutex mutex;
    std::shared_ptr<const MtlxColour> colour;
    double frame = 1.0;
    std::shared_ptr<MtlxDiagnosticsSink> sink;
    std::unordered_map<SdfPath, std::shared_ptr<Entry>, SdfPath::Hash> entries;

    HdContainerDataSourceHandle translated(const SdfPath& path,
                                           const HdContainerDataSourceHandle& mtlx,
                                           const HdContainerDataSourceHandle& prim)
    {
        std::shared_ptr<Entry> entry;
        std::shared_ptr<const MtlxColour> entryColour;
        {
            std::lock_guard<std::mutex> lock(mutex);
            entryColour = colour;
            const std::string key = entryColour ? entryColour->cacheKey() : std::string();
            std::shared_ptr<Entry>& slot = entries[path];
            // Only a translation that read the frame goes stale with it.
            if (!slot || (slot->colourKey != key) || (slot->timeDependent.load(std::memory_order_acquire) && (slot->frame != frame))) {
                slot = std::make_shared<Entry>(key, frame);
            }
            entry = slot;
        }
        bool ran = false;
        std::call_once(entry->once, [&]() {
            translate(*entry, path, mtlx, prim, entryColour);
            ran = true;
        });
        if (ran) {
            // The sink is told under the lock that changes the entries, so its calls land in the
            // same order as the entry changes. The sink's own mutex is a leaf lock.
            std::lock_guard<std::mutex> lock(mutex);
            const auto current = entries.find(path);
            if (sink && (current != entries.end()) && (current->second == entry)) {
                sink->translated(entry->report);
            }
        }

        return entry->network;
    }

    void translate(Entry& entry,
                   const SdfPath& path,
                   const HdContainerDataSourceHandle& mtlx,
                   const HdContainerDataSourceHandle& prim,
                   const std::shared_ptr<const MtlxColour>& withColour)
    {
        const MtlxTranslator translator(*backend, library ? *library : MtlxLibrary::standard(), withColour);
        const MtlxFrameScope frameScope(entry.frame);
        MtlxTranslation translation;
        try {
            std::optional<HdDataSourceMaterialNetworkInterface> network;
            {
                const MtlxScopedStageTimer timer(MtlxTranslationStage::NetworkInterface);
                network.emplace(path, mtlx, prim);
            }
            translation = translator.translateInPlace(&*network);
            const MtlxScopedStageTimer timer(MtlxTranslationStage::FinishNetwork);
            entry.network = withoutDeletedEntries(withDefaultConfig(
                network->Finish(), translator.renderedNetwork(translation).defaultConfig));
        } catch (...) {
            translation = MtlxTranslation();
            translation.untranslatable.push_back(MtlxUntranslatable { MtlxUntranslatable::Reason::BadGraph, path.GetString(), std::string(), failureText() });
            entry.network = fallbackNetwork(path, mtlx, prim);
        }
        // A material with no terminal renders the fallback too, and must say so like any other.
        if (!translation.translated() && translation.untranslatable.empty()) {
            translation.untranslatable.push_back(MtlxUntranslatable { MtlxUntranslatable::Reason::BadGraph, path.GetString(), std::string(), "no terminal the renderer can take" });
        }
        entry.report.material = path;
        entry.report.untranslatable = std::move(translation.untranslatable);
        entry.report.approximations = std::move(translation.approximations);
        ++translations;
        entry.timeDependent.store(frameScope.timeDependent(), std::memory_order_release);
        entry.ready.store(true, std::memory_order_release);
    }

    static std::string failureText()
    {
        try {
            throw;
        } catch (const std::exception& e) {
            return e.what();
        } catch (...) {
            return "unknown error";
        }
    }

    // The fallback write itself can throw, and call_once would then run the translation again on
    // every Get; serving no network at all leaves the renderer's own default material, as the
    // backend that cannot produce a fallback has nothing magenta to offer.
    HdContainerDataSourceHandle fallbackNetwork(const SdfPath& path,
                                                const HdContainerDataSourceHandle& mtlx,
                                                const HdContainerDataSourceHandle& prim) const
    {
        try {
            HdDataSourceMaterialNetworkInterface fallback(path, mtlx, prim);
            MtlxTranslator::write(backend->fallbackFor(MtlxTranslator::authoredTerminals(&fallback)), &fallback);

            return withoutDeletedEntries(fallback.Finish());
        } catch (...) {
            return HdContainerDataSourceHandle();
        }
    }

    // What the sink has for a material that stops producing a report must go with its entry, whatever
    // took the entry: a re-translation reports again. The caller holds the mutex.
    void forgetLocked(const SdfPath& path) const
    {
        if (sink) {
            sink->removed(path);
        }
    }

    void evict(const std::vector<SdfPath>& paths)
    {
        if (paths.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        for (const SdfPath& path : paths) {
            if (entries.erase(path) != 0) {
                forgetLocked(path);
            }
        }
    }

    void evictAtOrBelow(const std::unordered_set<SdfPath, SdfPath::Hash>& roots)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = entries.begin(); it != entries.end();) {
            bool below = false;
            for (SdfPath p = it->first; !p.IsEmpty() && !below; p = p.GetParentPath()) {
                below = (roots.count(p) != 0);
            }
            if (below) {
                forgetLocked(it->first);
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool empty() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return entries.empty();
    }
};

namespace {

class MaterialContainer
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(MaterialContainer);

    TfTokenVector GetNames() override
    {
        TfTokenVector names = _input->GetNames();
        if (hasName(names, mtlxContext()) && !hasName(names, _state->context)) {
            names.push_back(_state->context);
        }

        return names;
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        if (name != _state->context) {
            return _input->Get(name);
        }
        if (HdDataSourceBaseHandle native = _input->Get(name)) {
            return native;
        }
        const HdContainerDataSourceHandle mtlx = HdContainerDataSource::Cast(_input->Get(mtlxContext()));
        if (!mtlx) {
            return HdDataSourceBaseHandle();
        }

        return _state->translated(_path, mtlx, _prim);
    }

private:
    MaterialContainer(const std::shared_ptr<MtlxSceneIndexState>& state,
                      const SdfPath& path,
                      const HdContainerDataSourceHandle& input,
                      const HdContainerDataSourceHandle& prim)
        : _state(state)
        , _path(path)
        , _input(input)
        , _prim(prim)
    {
    }

    std::shared_ptr<MtlxSceneIndexState> _state;
    SdfPath _path;
    HdContainerDataSourceHandle _input;
    HdContainerDataSourceHandle _prim;
};

class PrimContainer
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(PrimContainer);

    TfTokenVector GetNames() override
    {
        return _input->GetNames();
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        HdDataSourceBaseHandle result = _input->Get(name);
        if (name != HdMaterialSchemaTokens->material) {
            return result;
        }
        const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(result);
        if (!material) {
            return result;
        }

        return MaterialContainer::New(_state, _path, material, _input);
    }

private:
    PrimContainer(const std::shared_ptr<MtlxSceneIndexState>& state,
                  const SdfPath& path,
                  const HdContainerDataSourceHandle& input)
        : _state(state)
        , _path(path)
        , _input(input)
    {
    }

    std::shared_ptr<MtlxSceneIndexState> _state;
    SdfPath _path;
    HdContainerDataSourceHandle _input;
};
} // anon namespace

void
MtlxSceneIndex::registerBackend(const std::string& rendererDisplayName,
                                MtlxBackendFactory factory)
{
    BackendRegistry& registry = backendRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.factories[rendererDisplayName] = std::move(factory);
}

std::vector<std::string>
MtlxSceneIndex::registeredRenderers()
{
    BackendRegistry& registry = backendRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    std::vector<std::string> renderers;
    for (const auto& factory : registry.factories) {
        renderers.push_back(factory.first);
    }
    return renderers;
}

std::shared_ptr<const MtlxBackend>
MtlxSceneIndex::makeBackend(const std::string& rendererDisplayName)
{
    MtlxBackendFactory factory;
    {
        BackendRegistry& registry = backendRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        const auto it = registry.factories.find(rendererDisplayName);
        if (it == registry.factories.end()) {
            return nullptr;
        }
        factory = it->second;
    }

    return factory ? factory() : nullptr;
}

void
MtlxSceneIndex::registerForRenderers()
{
    std::vector<std::string> renderers;
    {
        BackendRegistry& registry = backendRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        for (const auto& factory : registry.factories) {
            if (registry.registered.insert(factory.first).second) {
                renderers.push_back(factory.first);
            }
        }
    }
    for (const std::string& renderer : renderers) {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            renderer,
            [renderer](const std::string& renderInstanceId, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                std::shared_ptr<const MtlxBackend> backend = makeBackend(renderer);
                if (!backend) {
                    return input;
                }
                EngineScope* const scope = activeScope;
                if (!scope) {
                    TF_WARN("MaterialX scene index '%s' built outside an EngineScope: colours are not converted and its diagnostics are not collected", renderInstanceId.c_str());
                }
                const MtlxSceneIndexRefPtr index = New(input, std::move(backend), scope ? scope->_colour : nullptr, renderInstanceId);
                if (scope) {
                    scope->_instanceIds.push_back(renderInstanceId);
                }

                return index;
            },
            HdContainerDataSourceHandle(),
            0,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    }
}

MtlxSceneIndex::EngineScope::EngineScope(std::shared_ptr<const MtlxColour> colour)
    : _previous(activeScope)
    , _colour(std::move(colour))
{
    activeScope = this;
}

MtlxSceneIndex::EngineScope::~EngineScope()
{
    activeScope = _previous;
}

MtlxSceneIndexPtr
MtlxSceneIndex::find(const std::string& renderInstanceId)
{
    InstanceRegistry& registry = instanceRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.byId.find(renderInstanceId);

    return (it != registry.byId.end()) ? it->second.second : MtlxSceneIndexPtr();
}

MtlxSceneIndexRefPtr
MtlxSceneIndex::New(const HdSceneIndexBaseRefPtr& input,
                    std::shared_ptr<const MtlxBackend> backend,
                    std::shared_ptr<const MtlxColour> colour,
                    const std::string& renderInstanceId,
                    const MtlxLibrary* library)
{
    std::shared_ptr<MtlxSceneIndexState> state = std::make_shared<MtlxSceneIndexState>();
    state->context = TfToken(backend->context());
    state->mtlxLocator = HdMaterialSchema::GetDefaultLocator().Append(mtlxContext());
    state->contextLocator = HdMaterialSchema::GetDefaultLocator().Append(state->context);
    state->backend = std::move(backend);
    state->library = library;
    state->colour = std::move(colour);

    const MtlxSceneIndexRefPtr index = TfCreateRefPtr(new MtlxSceneIndex(input, std::move(state), renderInstanceId));
    if (!renderInstanceId.empty()) {
        InstanceRegistry& registry = instanceRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.byId[renderInstanceId] = std::make_pair(get_pointer(index), MtlxSceneIndexPtr(index));
    }

    return index;
}

MtlxSceneIndex::MtlxSceneIndex(const HdSceneIndexBaseRefPtr& input,
                               std::shared_ptr<MtlxSceneIndexState> state,
                               const std::string& renderInstanceId)
    : HdSingleInputFilteringSceneIndexBase(input)
    , _state(std::move(state))
    , _renderInstanceId(renderInstanceId)
{
}

MtlxSceneIndex::~MtlxSceneIndex()
{
    if (_renderInstanceId.empty()) {
        return;
    }
    InstanceRegistry& registry = instanceRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.byId.find(_renderInstanceId);
    if ((it != registry.byId.end()) && (it->second.first == this)) {
        registry.byId.erase(it);
    }
}

HdSceneIndexPrim
MtlxSceneIndex::GetPrim(const SdfPath& primPath) const
{
    HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(primPath);
    if ((prim.primType != HdPrimTypeTokens->material) || !prim.dataSource) {
        return prim;
    }
    prim.dataSource = PrimContainer::New(_state, primPath, prim.dataSource);

    return prim;
}

SdfPathVector
MtlxSceneIndex::GetChildPrimPaths(const SdfPath& primPath) const
{
    return _GetInputSceneIndex()->GetChildPrimPaths(primPath);
}

const MtlxBackend&
MtlxSceneIndex::backend() const
{
    return *_state->backend;
}

std::shared_ptr<const MtlxColour>
MtlxSceneIndex::colour() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    return _state->colour;
}

void
MtlxSceneIndex::setColour(std::shared_ptr<const MtlxColour> colour)
{
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        const std::string before = _state->colour ? _state->colour->cacheKey() : std::string();
        const std::string after = colour ? colour->cacheKey() : std::string();
        _state->colour = std::move(colour);
        if (before == after) {
            return;
        }
        for (const auto& entry : _state->entries) {
            dirtied.emplace_back(entry.first, HdDataSourceLocatorSet(_state->contextLocator));
            _state->forgetLocked(entry.first);
        }
        _state->entries.clear();
    }
    if (!dirtied.empty()) {
        _SendPrimsDirtied(dirtied);
    }
}

double
MtlxSceneIndex::frame() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    return _state->frame;
}

void
MtlxSceneIndex::setFrame(double frame)
{
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        if (_state->frame == frame) {
            return;
        }
        _state->frame = frame;
        for (auto it = _state->entries.begin(); it != _state->entries.end();) {
            const MtlxSceneIndexState::Entry& entry = *it->second;
            if (entry.timeDependent.load(std::memory_order_acquire) && (entry.frame != frame)) {
                dirtied.emplace_back(it->first, HdDataSourceLocatorSet(_state->contextLocator));
                _state->forgetLocked(it->first);
                it = _state->entries.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!dirtied.empty()) {
        _SendPrimsDirtied(dirtied);
    }
}

void
MtlxSceneIndex::setDiagnosticsSink(std::shared_ptr<MtlxDiagnosticsSink> sink)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->sink = std::move(sink);
}

std::vector<MtlxMaterialReport>
MtlxSceneIndex::reports() const
{
    std::vector<MtlxMaterialReport> result;
    std::lock_guard<std::mutex> lock(_state->mutex);
    for (const auto& entry : _state->entries) {
        if (entry.second->ready.load(std::memory_order_acquire)) {
            result.push_back(entry.second->report);
        }
    }

    return result;
}

std::uint64_t
MtlxSceneIndex::translationCount() const
{
    return _state->translations.load();
}

void
MtlxSceneIndex::_PrimsAdded(const HdSceneIndexBase& /*sender*/,
                            const HdSceneIndexObserver::AddedPrimEntries& entries)
{
    if (!_state->empty()) {
        std::vector<SdfPath> stale;
        stale.reserve(entries.size());
        for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
            stale.push_back(entry.primPath);
        }
        _state->evict(stale);
    }
    _SendPrimsAdded(entries);
}

void
MtlxSceneIndex::_PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                              const HdSceneIndexObserver::RemovedPrimEntries& entries)
{
    if (!_state->empty()) {
        std::unordered_set<SdfPath, SdfPath::Hash> roots;
        for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
            roots.insert(entry.primPath);
        }
        _state->evictAtOrBelow(roots);
    }
    _SendPrimsRemoved(entries);
}

void
MtlxSceneIndex::_PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                              const HdSceneIndexObserver::DirtiedPrimEntries& entries)
{
    std::vector<SdfPath> stale;
    std::optional<HdSceneIndexObserver::DirtiedPrimEntries> extended;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const HdDataSourceLocatorSet& locators = entries[i].dirtyLocators;
        const bool mtlx = locators.Intersects(_state->mtlxLocator);
        if (mtlx || locators.Intersects(_state->contextLocator)) {
            stale.push_back(entries[i].primPath);
        }
        if (mtlx && !locators.Contains(_state->contextLocator)) {
            if (!extended) {
                extended = entries;
            }
            (*extended)[i].dirtyLocators.insert(_state->contextLocator);
        }
    }
    _state->evict(stale);
    _SendPrimsDirtied(extended ? *extended : entries);
}

NATRON_NAMESPACE_EXIT
