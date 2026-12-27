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
#include "StormPrimvarClassFilter.h"

#include <array>
#include <cstddef>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/legacyDisplayStyleSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormPrimvarClassFilter {
namespace {
    // The plugInfo displayName of HdStormRendererPlugin, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";

    // Each primvar with a dirty bit of its own in Storm, by index into Seen.
    constexpr std::size_t kPrimvarCount = 2;

    const TfToken&
    primvarName(std::size_t i)
    {
        return (i == 0) ? HdTokens->normals : HdTokens->widths;
    }

    const HdDataSourceLocator&
    primvarLocator(std::size_t i)
    {
        static const std::array<HdDataSourceLocator, kPrimvarCount> locators { HdPrimvarsSchema::GetDefaultLocator().Append(primvarName(0)),
                                                                               HdPrimvarsSchema::GetDefaultLocator().Append(primvarName(1)) };

        return locators[i];
    }

    // Whether the primvar is there and, if so, its interpolation.
    struct Interpolation {
        bool present = false;
        TfToken token;

        bool operator==(const Interpolation& other) const
        {
            return (present == other.present) && (token == other.token);
        }
    };

    typedef std::array<std::optional<Interpolation>, kPrimvarCount> Seen;

    class PrimvarClassFilter;
    typedef TfRefPtr<PrimvarClassFilter> PrimvarClassFilterRefPtr;

    class PrimvarClassFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static PrimvarClassFilterRefPtr New(const HdSceneIndexBaseRefPtr& input)
        {
            return TfCreateRefPtr(new PrimvarClassFilter(input));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            return _GetInputSceneIndex()->GetPrim(path);
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            return _GetInputSceneIndex()->GetChildPrimPaths(path);
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (!_seen.empty()) {
                    for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
                        _seen.erase(entry.primPath);
                    }
                }
            }
            _SendPrimsAdded(entries);
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    std::map<SdfPath, Seen>::iterator it = _seen.lower_bound(entry.primPath);
                    while ((it != _seen.end()) && it->first.HasPrefix(entry.primPath)) {
                        it = _seen.erase(it);
                    }
                }
            }
            _SendPrimsRemoved(entries);
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            std::optional<HdSceneIndexObserver::DirtiedPrimEntries> widened;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    const HdSceneIndexObserver::DirtiedPrimEntry& entry = entries[i];
                    if (entry.dirtyLocators.Contains(HdPrimvarsSchema::GetDefaultLocator())) {
                        // Storm rebuilds every buffer of the prim, which leaves nothing seen to go by.
                        if (!_seen.empty()) {
                            _seen.erase(entry.primPath);
                        }
                        continue;
                    }
                    TfToken primType;
                    if (widens(entry, &primType)) {
                        if (!widened) {
                            widened.emplace(entries);
                        }
                        HdDataSourceLocatorSet& locators = (*widened)[i].dirtyLocators;
                        locators.insert(HdPrimvarsSchema::GetDefaultLocator());
                        const HdDataSourceLocator shader = geometricShaderLocator(primType);
                        if (!shader.IsEmpty()) {
                            locators.insert(shader);
                        }
                    }
                }
            }
            _SendPrimsDirtied(widened ? *widened : entries);
        }

    private:
        explicit PrimvarClassFilter(const HdSceneIndexBaseRefPtr& input)
            : HdSingleInputFilteringSceneIndexBase(input)
        {
            SetDisplayName("Natron: primvar interpolation changes rebuild the primvars");
        }

        /**
         * Notes what entry dirties of the primvars that have bits of their own and returns whether
         * any of them is not as last seen, with the prim's type in @p primType. Needs _mutex.
         **/
        bool widens(const HdSceneIndexObserver::DirtiedPrimEntry& entry,
                    TfToken* primType)
        {
            std::array<bool, kPrimvarCount> dirtied {};
            bool any = false;
            for (std::size_t i = 0; i < kPrimvarCount; ++i) {
                dirtied[i] = entry.dirtyLocators.Intersects(primvarLocator(i));
                any = any || dirtied[i];
            }
            if (!any) {
                return false;
            }
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(entry.primPath);
            *primType = prim.primType;
            const HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(prim.dataSource);
            Seen& seen = _seen[entry.primPath];
            bool changed = false;
            for (std::size_t i = 0; i < kPrimvarCount; ++i) {
                if (!dirtied[i]) {
                    continue;
                }
                Interpolation now;
                const HdPrimvarSchema primvar = primvars ? primvars.GetPrimvar(primvarName(i)) : HdPrimvarSchema(nullptr);
                if (primvar) {
                    now.present = true;
                    const HdTokenDataSourceHandle interpolation = primvar.GetInterpolation();
                    now.token = interpolation ? interpolation->GetTypedValue(0.f) : TfToken();
                }
                if (!seen[i] || !(*seen[i] == now)) {
                    changed = true;
                }
                seen[i] = now;
            }

            return changed;
        }

        std::mutex _mutex;
        // Ordered, so that everything below a removed prim is one range.
        std::map<SdfPath, Seen> _seen;
    };
} // anonymous namespace

void
registerForStorm()
{
    static std::once_flag once;
    std::call_once(once, []() {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kStormDisplayName,
            [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                return New(input);
            },
            HdContainerDataSourceHandle(),
            0,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input)
{
    return PrimvarClassFilter::New(input);
}

HdDataSourceLocator
geometricShaderLocator(const TfToken& primType)
{
    // HdStMesh::Sync and HdStBasisCurves::Sync pick the shader again only on these dirties; of
    // what each of them sets, these two re-read the least.
    if (primType == HdPrimTypeTokens->mesh) {
        return HdMeshSchema::GetDoubleSidedLocator();
    }
    if (primType == HdPrimTypeTokens->basisCurves) {
        return HdLegacyDisplayStyleSchema::GetRefineLevelLocator();
    }

    return HdDataSourceLocator::EmptyLocator();
}
} // namespace StormPrimvarClassFilter

NATRON_NAMESPACE_EXIT
