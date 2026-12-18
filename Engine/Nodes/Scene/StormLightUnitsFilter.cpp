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

#include "StormLightUnitsFilter.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/sceneIndexPrimView.h>
#include <pxr/imaging/hd/tokens.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormLightUnitsFilter {
namespace {
    // The plugInfo displayName of HdStormRendererPlugin, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";

    // Measured against UsdLux on a normalized sphere at two radii: Storm's level is this much over.
    const float kNormalizedSphereScale = 0.25f;

    const HdDataSourceLocator&
    intensityLocator()
    {
        static const HdDataSourceLocator locator(HdLightSchemaTokens->light, HdLightTokens->intensity);

        return locator;
    }

    const HdDataSourceLocator&
    normalizeLocator()
    {
        static const HdDataSourceLocator locator(HdLightSchemaTokens->light, HdLightTokens->normalize);

        return locator;
    }

    const HdDataSourceLocator&
    radiusLocator()
    {
        static const HdDataSourceLocator locator(HdLightSchemaTokens->light, HdLightTokens->radius);

        return locator;
    }

    // Reads normalize whenever it is asked, so the scale follows the stage without the prim being
    // read again.
    class ScaledIntensityDataSource
        : public HdSampledDataSource {
    public:
        HD_DECLARE_DATASOURCE(ScaledIntensityDataSource);

        VtValue GetValue(Time shutterOffset) override
        {
            const VtValue intensity = _intensity->GetValue(shutterOffset);
            if (!intensity.IsHolding<float>() || !_normalize || !_matchLightLevels->load()) {
                return intensity;
            }
            if (!_normalize->GetValue(shutterOffset).GetWithDefault<bool>(false)) {
                return intensity;
            }

            return VtValue(intensity.UncheckedGet<float>() * kNormalizedSphereScale);
        }

        bool GetContributingSampleTimesForInterval(Time startTime,
                                                   Time endTime,
                                                   std::vector<Time>* outSampleTimes) override
        {
            return _intensity->GetContributingSampleTimesForInterval(startTime, endTime, outSampleTimes);
        }

    private:
        ScaledIntensityDataSource(const HdSampledDataSourceHandle& intensity,
                                  const HdSampledDataSourceHandle& normalize,
                                  const std::shared_ptr<const std::atomic<bool>>& matchLightLevels)
            : _intensity(intensity)
            , _normalize(normalize)
            , _matchLightLevels(matchLightLevels)
        {
        }

        HdSampledDataSourceHandle _intensity;
        HdSampledDataSourceHandle _normalize;
        std::shared_ptr<const std::atomic<bool>> _matchLightLevels;
    };

    class LightUnitsFilter;
    typedef TfRefPtr<LightUnitsFilter> LightUnitsFilterRefPtr;

    class LightUnitsFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static LightUnitsFilterRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                          bool matchLightLevels)
        {
            return TfCreateRefPtr(new LightUnitsFilter(input, matchLightLevels));
        }

        void setMatchLightLevels(bool matchLightLevels)
        {
            if (_matchLightLevels->exchange(matchLightLevels) == matchLightLevels) {
                return;
            }
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            for (const SdfPath& path : HdSceneIndexPrimView(_GetInputSceneIndex())) {
                if (_GetInputSceneIndex()->GetPrim(path).primType == HdPrimTypeTokens->sphereLight) {
                    dirtied.emplace_back(path, intensityLocator());
                }
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if (!prim.dataSource || (prim.primType != HdPrimTypeTokens->sphereLight)) {
                return prim;
            }
            const HdContainerDataSourceHandle light = HdLightSchema::GetFromParent(prim.dataSource).GetContainer();
            if (!light) {
                return prim;
            }
            const HdSampledDataSourceHandle intensity = HdSampledDataSource::Cast(light->Get(HdLightTokens->intensity));
            if (!intensity) {
                return prim;
            }
            HdContainerDataSourceEditor editor(prim.dataSource);
            editor.Set(intensityLocator(), ScaledIntensityDataSource::New(intensity, HdSampledDataSource::Cast(light->Get(HdLightTokens->normalize)), _matchLightLevels));
            prim.dataSource = editor.Finish();

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            return _GetInputSceneIndex()->GetChildPrimPaths(path);
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            _SendPrimsAdded(entries);
        }

        void
        _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
        }

        void
        _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            HdSceneIndexObserver::DirtiedPrimEntries forwarded;
            for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                if (entry.dirtyLocators.Intersects(intensityLocator())) {
                    continue;
                }
                if (entry.dirtyLocators.Intersects(normalizeLocator()) || entry.dirtyLocators.Intersects(radiusLocator())) {
                    if (_GetInputSceneIndex()->GetPrim(entry.primPath).primType != HdPrimTypeTokens->sphereLight) {
                        continue;
                    }
                    forwarded.emplace_back(entry.primPath, intensityLocator());
                }
            }
            if (forwarded.empty()) {
                _SendPrimsDirtied(entries);

                return;
            }
            HdSceneIndexObserver::DirtiedPrimEntries all = entries;
            all.insert(all.end(), forwarded.begin(), forwarded.end());
            _SendPrimsDirtied(all);
        }

    private:
        LightUnitsFilter(const HdSceneIndexBaseRefPtr& input,
                         bool matchLightLevels)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _matchLightLevels(std::make_shared<std::atomic<bool>>(matchLightLevels))
        {
        }

        // Shared with the intensity data sources handed out, which may outlive a GetPrim().
        std::shared_ptr<std::atomic<bool>> _matchLightLevels;
    };

    typedef TfWeakPtr<LightUnitsFilter> LightUnitsFilterPtr;

    thread_local EngineScope* activeScope = nullptr;

    std::mutex boundMutex;
    std::unordered_map<const void*, LightUnitsFilterPtr> bound;
} // anonymous namespace

EngineScope::EngineScope(bool matchLightLevels)
    : _previous(activeScope)
    , _matchLightLevels(matchLightLevels)
{
    activeScope = this;
}

EngineScope::~EngineScope()
{
    activeScope = _previous;
}

bool
EngineScope::getMatchLightLevels() const
{
    return _matchLightLevels;
}

void
EngineScope::setFilter(const HdSceneIndexBaseRefPtr& filter)
{
    _filter = filter;
}

void
EngineScope::bind(const void* engine)
{
    LightUnitsFilter* filter = dynamic_cast<LightUnitsFilter*>(get_pointer(_filter));
    std::lock_guard<std::mutex> lock(boundMutex);
    // An engine's address can come back for another; the entries of engines gone are dropped here.
    for (auto it = bound.begin(); it != bound.end();) {
        if (get_pointer(it->second)) {
            ++it;
        } else {
            it = bound.erase(it);
        }
    }
    if (filter) {
        bound[engine] = LightUnitsFilterPtr(filter);
    } else {
        bound.erase(engine);
    }
}

void
setMatchLightLevels(const void* engine,
                    bool matchLightLevels)
{
    LightUnitsFilter* filter = nullptr;
    {
        std::lock_guard<std::mutex> lock(boundMutex);
        const auto found = bound.find(engine);
        if (found != bound.end()) {
            filter = get_pointer(found->second);
        }
    }
    // The engine, which owns the filter, is its caller's and outlives the call.
    if (filter) {
        filter->setMatchLightLevels(matchLightLevels);
    }
}

const TfToken&
matchLightLevelsKey()
{
    static const TfToken key("natron:matchLightLevels");

    return key;
}

bool
matchLightLevels(const std::map<std::string, VtValue>& settings)
{
    const auto found = settings.find(matchLightLevelsKey().GetString());
    if (found == settings.end() || !found->second.IsHolding<bool>()) {
        return true;
    }

    return found->second.UncheckedGet<bool>();
}

void
registerForStorm()
{
    static std::once_flag once;
    std::call_once(once, []() {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kStormDisplayName,
            [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                if (!activeScope) {
                    return New(input);
                }
                const HdSceneIndexBaseRefPtr filter = New(input, activeScope->getMatchLightLevels());
                activeScope->setFilter(filter);

                return filter;
            },
            HdContainerDataSourceHandle(),
            0,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input,
    bool matchLightLevels)
{
    return LightUnitsFilter::New(input, matchLightLevels);
}
} // namespace StormLightUnitsFilter

NATRON_NAMESPACE_EXIT
