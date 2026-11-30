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
#include "StormVolumeMaterialFilter.h"

#include <map>
#include <mutex>
#include <set>
#include <string>

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormVolumeMaterialFilter {
namespace {
    // The plugInfo displayName of HdStormRendererPlugin, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";

    class VolumeMaterialFilter;
    typedef TfRefPtr<VolumeMaterialFilter> VolumeMaterialFilterRefPtr;

    class VolumeMaterialFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static VolumeMaterialFilterRefPtr New(const HdSceneIndexBaseRefPtr& input)
        {
            return TfCreateRefPtr(new VolumeMaterialFilter(input));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            // Storm's own dependency forwarding rebinds a mesh whenever its material goes away or
            // comes back, so only the other prims a renewal would leave on the old material are noted.
            if (!prim.dataSource || (prim.primType == HdPrimTypeTokens->mesh)) {
                return prim;
            }
            const bool isVolume = (prim.primType == HdPrimTypeTokens->volume);
            std::set<SdfPath> materials;
            const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(prim.dataSource);
            if (bindings) {
                for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
                    const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
                    const SdfPath materialPath = material ? material->GetTypedValue(0.f) : SdfPath();
                    if (!materialPath.IsEmpty()) {
                        materials.insert(materialPath);
                    }
                }
            }
            // A prim that loses its last binding keeps its note, which costs no more than a needless
            // rebind; forgetting it would take the lock on every read of an unbound prim.
            if (isVolume || !materials.empty()) {
                track(path, isVolume, materials);
            }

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
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            SdfPathVector renewed;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
                    if (dirtyUsers(entry.primPath, &dirtied)) {
                        renewed.push_back(entry.primPath);
                    }
                }
            }
            if (renewed.empty()) {
                _SendPrimsAdded(entries);
            } else {
                // A USD resync of a material Storm already has, which is how a layer swapped by a
                // knob edit arrives, is an add of a prim the render index holds: Hydra marks that
                // HdStMaterial dirty instead of making a new one, and its volume parameters stay
                // stale as for any parameter edit.
                HdSceneIndexObserver::RemovedPrimEntries removed;
                HdSceneIndexObserver::AddedPrimEntries added(entries);
                renew(renewed, &removed, &added);
                _SendPrimsRemoved(removed);
                _SendPrimsAdded(added);
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                // Users under each entry are forgotten first, so that no dirty goes to a prim that is gone.
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _bindsTo.lower_bound(entry.primPath); (it != _bindsTo.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& material : it->second) {
                            forgetUser(material, it->first);
                        }
                        it = _bindsTo.erase(it);
                    }
                }
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, Users>::const_iterator it = _boundBy.lower_bound(entry.primPath); (it != _boundBy.end()) && it->first.HasPrefix(entry.primPath); ++it) {
                        dirtyUsers(it->first, &dirtied);
                    }
                }
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            _SendPrimsDirtied(entries);
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            SdfPathVector renewed;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_boundBy.empty()) {
                    return;
                }
                for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                    if (entry.dirtyLocators.Intersects(HdMaterialSchema::GetDefaultLocator()) && dirtyUsers(entry.primPath, &dirtied)) {
                        renewed.push_back(entry.primPath);
                    }
                }
            }
            if (dirtied.empty()) {
                return;
            }
            // HdStMaterial::Sync refreshes the parameters it hands to volumes only when its volume
            // source changes, so an edit of a parameter alone would rebuild each volume's shader
            // with the old values. A material prim made again starts from the edited ones.
            HdSceneIndexObserver::RemovedPrimEntries removed;
            HdSceneIndexObserver::AddedPrimEntries added;
            renew(renewed, &removed, &added);
            if (!removed.empty()) {
                _SendPrimsRemoved(removed);
                _SendPrimsAdded(added);
            }
            _SendPrimsDirtied(dirtied);
        }

    private:
        /**
         * Adds to removed each of materials the input has, and to added each of them with every
         * prim below it that added lacks, as a removal takes the prims below with it.
         **/
        void renew(const SdfPathVector& materials,
                   HdSceneIndexObserver::RemovedPrimEntries* removed,
                   HdSceneIndexObserver::AddedPrimEntries* added) const
        {
            std::set<SdfPath> adding;
            for (const HdSceneIndexObserver::AddedPrimEntry& entry : *added) {
                adding.insert(entry.primPath);
            }
            const HdSceneIndexBaseRefPtr& input = _GetInputSceneIndex();
            for (const SdfPath& material : materials) {
                const TfToken primType = input->GetPrim(material).primType;
                if (primType.IsEmpty()) {
                    continue;
                }
                removed->emplace_back(material);
                if (adding.insert(material).second) {
                    added->emplace_back(material, primType);
                }
                SdfPathVector below = input->GetChildPrimPaths(material);
                while (!below.empty()) {
                    const SdfPath path = below.back();
                    below.pop_back();
                    if (adding.insert(path).second) {
                        added->emplace_back(path, input->GetPrim(path).primType);
                    }
                    const SdfPathVector children = input->GetChildPrimPaths(path);
                    below.insert(below.end(), children.begin(), children.end());
                }
            }
        }

        explicit VolumeMaterialFilter(const HdSceneIndexBaseRefPtr& input)
            : HdSingleInputFilteringSceneIndexBase(input)
        {
            SetDisplayName("Natron: material edits reach volumes");
        }

        void track(const SdfPath& user,
                   bool isVolume,
                   const std::set<SdfPath>& materials) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            std::map<SdfPath, std::set<SdfPath>>::iterator previous = _bindsTo.find(user);
            if (previous != _bindsTo.end()) {
                if (previous->second == materials) {
                    return;
                }
                for (const SdfPath& material : previous->second) {
                    forgetUser(material, user);
                }
            }
            for (const SdfPath& material : materials) {
                Users& users = _boundBy[material];
                (isVolume ? users.volumes : users.others).insert(user);
            }
            if (materials.empty()) {
                if (previous != _bindsTo.end()) {
                    _bindsTo.erase(previous);
                }
            } else if (previous != _bindsTo.end()) {
                previous->second = materials;
            } else {
                _bindsTo.emplace(user, materials);
            }
        }

        // Needs _mutex.
        void forgetUser(const SdfPath& material,
                        const SdfPath& user) const
        {
            std::map<SdfPath, Users>::iterator users = _boundBy.find(material);
            if (users == _boundBy.end()) {
                return;
            }
            users->second.volumes.erase(user);
            users->second.others.erase(user);
            if (users->second.volumes.empty() && users->second.others.empty()) {
                _boundBy.erase(users);
            }
        }

        /**
         * Dirties the bindings of every noted user of material, if a volume is among them, and
         * returns whether it did. Needs _mutex.
         **/
        bool dirtyUsers(const SdfPath& material,
                        HdSceneIndexObserver::DirtiedPrimEntries* dirtied) const
        {
            std::map<SdfPath, Users>::const_iterator users = _boundBy.find(material);
            if ((users == _boundBy.end()) || users->second.volumes.empty()) {
                return false;
            }
            for (const SdfPath& volume : users->second.volumes) {
                dirtied->emplace_back(volume, HdMaterialBindingsSchema::GetDefaultLocator());
            }
            for (const SdfPath& other : users->second.others) {
                dirtied->emplace_back(other, HdMaterialBindingsSchema::GetDefaultLocator());
            }

            return true;
        }

        struct Users {
            std::set<SdfPath> volumes;
            std::set<SdfPath> others;
        };

        mutable std::mutex _mutex;
        // Ordered, so that everything below a removed prim is one range.
        mutable std::map<SdfPath, std::set<SdfPath>> _bindsTo;
        mutable std::map<SdfPath, Users> _boundBy;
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
    return VolumeMaterialFilter::New(input);
}
} // namespace StormVolumeMaterialFilter

NATRON_NAMESPACE_EXIT
