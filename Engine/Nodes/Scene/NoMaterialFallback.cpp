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
#include "NoMaterialFallback.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/CyclesAovs.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace NoMaterialFallback {
namespace {
    // The plugInfo displayNames of the delegates, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";
    const char kMoonRayDisplayName[] = "Moonray";

    // Not under StormVolumeDefaultMaterial's scope, whose children that filter alone answers.
    const SdfPath&
    getScopePath()
    {
        static const SdfPath path("/__NatronSurfaceDefaults");

        return path;
    }

    // Implicit shapes are matched before they become meshes: this filter may sit upstream of a
    // delegate's implicit-surface conversion, which keeps the prim's bindings when it converts.
    bool
    takesFallback(const TfToken& primType)
    {
        return (primType == HdPrimTypeTokens->mesh) || (primType == HdPrimTypeTokens->basisCurves) || (primType == HdPrimTypeTokens->points)
            || (primType == HdPrimTypeTokens->nurbsPatch) || (primType == HdPrimTypeTokens->nurbsCurves) || (primType == HdPrimTypeTokens->cube)
            || (primType == HdPrimTypeTokens->sphere) || (primType == HdPrimTypeTokens->cylinder) || (primType == HdPrimTypeTokens->cone)
            || (primType == HdPrimTypeTokens->capsule) || (primType == HdPrimTypeTokens->plane);
    }

    HdDataSourceBaseHandle
    parameter(const VtValue& value)
    {
        return HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedSampledDataSource::New(value)).Build();
    }

    HdDataSourceBaseHandle
    connection(const SdfPath& node,
               const TfToken& output)
    {
        return HdMaterialConnectionSchema::Builder()
            .SetUpstreamNodePath(HdRetainedTypedSampledDataSource<TfToken>::New(node.GetToken()))
            .SetUpstreamNodeOutputName(HdRetainedTypedSampledDataSource<TfToken>::New(output))
            .Build();
    }

    HdDataSourceBaseHandle
    primvarReader(const char* identifier,
                  const TfToken& varname,
                  const VtValue& fallback)
    {
        const TfToken names[] = { TfToken("varname"), TfToken("fallback") };
        const HdDataSourceBaseHandle values[] = { parameter(VtValue(varname)), parameter(fallback) };

        return HdMaterialNodeSchema::Builder()
            .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(identifier)))
            .SetParameters(HdRetainedContainerDataSource::New(2, names, values))
            .Build();
    }

    // Nodes are keyed by their full path, as the connections and the surface terminal name them.
    // A reader of a missing primvar yields black in Cycles whatever its fallback says, so prims
    // without displayColor get a constant diffuseColor instead of a reader.
    HdContainerDataSourceHandle
    buildMaterial(const SdfPath& material,
                  bool readsColor,
                  bool readsOpacity)
    {
        const SdfPath surface = material.AppendChild(TfToken("surface"));
        const SdfPath colorReader = material.AppendChild(TfToken(kDisplayColorReader));
        const SdfPath opacityReader = material.AppendChild(TfToken(kDisplayOpacityReader));
        const TfToken result("result");

        const HdDataSourceBaseHandle color = connection(colorReader, result);
        const HdDataSourceBaseHandle opacity = connection(opacityReader, result);
        std::vector<TfToken> inputNames;
        std::vector<HdDataSourceBaseHandle> inputs;
        std::vector<TfToken> nodeNames { surface.GetToken() };
        std::vector<HdDataSourceBaseHandle> nodes;
        if (readsColor) {
            inputNames.push_back(TfToken("diffuseColor"));
            inputs.push_back(HdRetainedSmallVectorDataSource::New(1, &color));
            nodeNames.push_back(colorReader.GetToken());
            nodes.push_back(primvarReader("UsdPrimvarReader_float3", HdTokens->displayColor, VtValue(GfVec3f(kDiffuseGrey))));
        }
        if (readsOpacity) {
            inputNames.push_back(TfToken("opacity"));
            inputs.push_back(HdRetainedSmallVectorDataSource::New(1, &opacity));
            nodeNames.push_back(opacityReader.GetToken());
            nodes.push_back(primvarReader("UsdPrimvarReader_float", HdTokens->displayOpacity, VtValue(1.f)));
        }
        HdContainerDataSourceHandle parameters = HdRetainedContainerDataSource::New();
        if (!readsColor) {
            const TfToken diffuse("diffuseColor");
            const HdDataSourceBaseHandle value = parameter(VtValue(GfVec3f(kDiffuseGrey)));
            parameters = HdRetainedContainerDataSource::New(1, &diffuse, &value);
        }
        const HdDataSourceBaseHandle surfaceNode = HdMaterialNodeSchema::Builder()
                                                       .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("UsdPreviewSurface")))
                                                       .SetParameters(parameters)
                                                       .SetInputConnections(HdRetainedContainerDataSource::New(inputNames.size(), inputNames.data(), inputs.data()))
                                                       .Build();

        nodes.insert(nodes.begin(), surfaceNode);
        const TfToken terminal("surface");
        const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                                   .SetNodes(HdRetainedContainerDataSource::New(nodeNames.size(), nodeNames.data(), nodes.data()))
                                                   .SetTerminals(HdRetainedContainerDataSource::New(terminal, connection(surface, terminal)))
                                                   .Build();
        const TfToken context = HdMaterialSchemaTokens->universalRenderContext;

        return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
    }

    HdContainerDataSourceHandle
    buildBindings(const SdfPath& material)
    {
        // Both the purpose the delegates draw with and the one they resolve to it from, as binding
        // resolution may come before or after this filter.
        const TfToken purposes[] = { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview };
        const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                                   .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material))
                                                   .Build();
        const HdDataSourceBaseHandle bindings[] = { binding, binding };

        return HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(), HdMaterialBindingsSchema::BuildRetained(2, purposes, bindings));
    }

    bool
    hasBinding(const HdContainerDataSourceHandle& primSource)
    {
        const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(primSource);
        if (!bindings) {
            return false;
        }
        for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
            const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
            if (material && !material->GetTypedValue(0.f).IsEmpty()) {
                return true;
            }
        }

        return false;
    }

    bool
    hasDisplayOpacity(const HdContainerDataSourceHandle& primSource)
    {
        return bool(HdPrimvarsSchema::GetFromParent(primSource).GetPrimvar(HdTokens->displayOpacity));
    }

    bool
    hasDisplayColor(const HdContainerDataSourceHandle& primSource)
    {
        return bool(HdPrimvarsSchema::GetFromParent(primSource).GetPrimvar(HdTokens->displayColor));
    }

    // As Storm's HdStIsInstancePrimvarExistentAndValid, which its fallback surface follows.
    bool
    hasInstancePrimvar(const HdContainerDataSourceHandle& instancerSource,
                       const TfToken& name)
    {
        const HdPrimvarSchema primvar = HdPrimvarsSchema::GetFromParent(instancerSource).GetPrimvar(name);
        const HdTokenDataSourceHandle interpolation = primvar.GetInterpolation();
        const HdSampledDataSourceHandle value = primvar.GetPrimvarValue();

        return interpolation && (interpolation->GetTypedValue(0.f) == HdPrimvarSchemaTokens->instance) && value && !value->GetValue(0.f).IsEmpty();
    }

    bool
    isFallbackMaterial(const SdfPath& path)
    {
        return (path == getMaterialPath()) || (path == getOpacityMaterialPath()) || (path == getColorMaterialPath()) || (path == getColorOpacityMaterialPath());
    }

    class FallbackFilter;
    typedef TfRefPtr<FallbackFilter> FallbackFilterRefPtr;

    class FallbackFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static FallbackFilterRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                        bool readsInstancerPrimvars)
        {
            return TfCreateRefPtr(new FallbackFilter(input, readsInstancerPrimvars));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            if (path == getMaterialPath()) {
                return { HdPrimTypeTokens->material, _material };
            }
            if (path == getOpacityMaterialPath()) {
                return { HdPrimTypeTokens->material, _opacityMaterial };
            }
            if (path == getColorMaterialPath()) {
                return { HdPrimTypeTokens->material, _colorMaterial };
            }
            if (path == getColorOpacityMaterialPath()) {
                return { HdPrimTypeTokens->material, _colorOpacityMaterial };
            }
            if (path == getScopePath()) {
                return { TfToken(), HdRetainedContainerDataSource::New() };
            }
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if (!takesFallback(prim.primType) || !prim.dataSource || hasBinding(prim.dataSource)) {
                return prim;
            }
            bool color = hasDisplayColor(prim.dataSource);
            bool opacity = hasDisplayOpacity(prim.dataSource);
            if (_readsInstancerPrimvars) {
                addInstancerPrimvars(path, prim.dataSource, &color, &opacity);
            }
            const HdContainerDataSourceHandle& bindings = color ? (opacity ? _colorOpacityBindings : _colorBindings) : (opacity ? _opacityBindings : _bindings);
            prim.dataSource = HdOverlayContainerDataSource::New(bindings, prim.dataSource);

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            if (isFallbackMaterial(path)) {
                return SdfPathVector();
            }
            if (path == getScopePath()) {
                return SdfPathVector { getMaterialPath(), getOpacityMaterialPath(), getColorMaterialPath(), getColorOpacityMaterialPath() };
            }
            SdfPathVector children = _GetInputSceneIndex()->GetChildPrimPaths(path);
            if (path.IsAbsoluteRootPath() && (std::find(children.begin(), children.end(), getScopePath()) == children.end())) {
                children.push_back(getScopePath());
            }

            return children;
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            bool announce = false;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (!_announced) {
                    for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
                        if (takesFallback(entry.primType)) {
                            _announced = true;
                            announce = true;
                            break;
                        }
                    }
                }
            }
            if (!announce) {
                _SendPrimsAdded(entries);

                return;
            }
            // After the rprims, so that a filter pruning unbound materials sees them bound first.
            HdSceneIndexObserver::AddedPrimEntries added(entries);
            added.emplace_back(getScopePath(), TfToken());
            added.emplace_back(getMaterialPath(), HdPrimTypeTokens->material);
            added.emplace_back(getOpacityMaterialPath(), HdPrimTypeTokens->material);
            added.emplace_back(getColorMaterialPath(), HdPrimTypeTokens->material);
            added.emplace_back(getColorOpacityMaterialPath(), HdPrimTypeTokens->material);
            _SendPrimsAdded(added);
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    if (getScopePath().HasPrefix(entry.primPath)) {
                        _announced = false;
                    }
                    for (std::map<SdfPath, SdfPathSet>::iterator it = _dependents.lower_bound(entry.primPath); (it != _dependents.end()) && it->first.HasPrefix(entry.primPath);) {
                        it = _dependents.erase(it);
                    }
                }
            }
            _SendPrimsRemoved(entries);
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            // A bound prim keeps its binding whatever its primvars do, so only prims shown the
            // fallback have their materialBindings dirtied with the primvars that pick the variant.
            // A binding dirty widens whatever the prim shows now: a prim that has just gained a
            // binding no longer looks fallback-bound, yet its overlaid fallback binding must go.
            static const HdDataSourceLocator& kBindings = HdMaterialBindingsSchema::GetDefaultLocator();
            static const HdDataSourceLocatorSet kInstancerDependencies = { HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity),
                                                                           HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayColor),
                                                                           HdInstancedBySchema::GetDefaultLocator() };
            std::vector<std::size_t> widened;
            HdSceneIndexObserver::DirtiedPrimEntries dependents;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                const HdSceneIndexObserver::DirtiedPrimEntry& entry = entries[i];
                if (!entry.dirtyLocators.Intersects(_dependencies)) {
                    continue;
                }
                if (!entry.dirtyLocators.Contains(kBindings) && (entry.dirtyLocators.Intersects(kBindings) || showsFallback(entry.primPath))) {
                    widened.push_back(i);
                }
                if (_readsInstancerPrimvars && entry.dirtyLocators.Intersects(kInstancerDependencies)) {
                    for (const SdfPath& dependent : dependentsOf(entry.primPath)) {
                        if (showsFallback(dependent)) {
                            dependents.emplace_back(dependent, HdDataSourceLocatorSet { kBindings });
                        }
                    }
                }
            }
            if (widened.empty() && dependents.empty()) {
                _SendPrimsDirtied(entries);

                return;
            }
            HdSceneIndexObserver::DirtiedPrimEntries forwarded(entries);
            for (const std::size_t i : widened) {
                forwarded[i].dirtyLocators.insert(kBindings);
            }
            forwarded.insert(forwarded.end(), dependents.begin(), dependents.end());
            _SendPrimsDirtied(forwarded);
        }

    private:
        FallbackFilter(const HdSceneIndexBaseRefPtr& input,
                       bool readsInstancerPrimvars)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _readsInstancerPrimvars(readsInstancerPrimvars)
            , _material(buildMaterial(getMaterialPath(), false, false))
            , _opacityMaterial(buildMaterial(getOpacityMaterialPath(), false, true))
            , _colorMaterial(buildMaterial(getColorMaterialPath(), true, false))
            , _colorOpacityMaterial(buildMaterial(getColorOpacityMaterialPath(), true, true))
            , _bindings(buildBindings(getMaterialPath()))
            , _opacityBindings(buildBindings(getOpacityMaterialPath()))
            , _colorBindings(buildBindings(getColorMaterialPath()))
            , _colorOpacityBindings(buildBindings(getColorOpacityMaterialPath()))
        {
            SetDisplayName("Natron: fallback material for unbound geometry");
            _dependencies.insert(HdMaterialBindingsSchema::GetDefaultLocator());
            _dependencies.insert(HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity));
            _dependencies.insert(HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayColor));
            if (_readsInstancerPrimvars) {
                _dependencies.insert(HdInstancedBySchema::GetDefaultLocator());
            }
        }

        bool showsFallback(const SdfPath& path) const
        {
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);

            return takesFallback(prim.primType) && prim.dataSource && !hasBinding(prim.dataSource);
        }

        // Walks every instancer above the prim, nested ones included, and records the prim as
        // depending on each so that their primvar dirties reach it.
        void addInstancerPrimvars(const SdfPath& path,
                                  const HdContainerDataSourceHandle& primSource,
                                  bool* color,
                                  bool* opacity) const
        {
            std::vector<HdContainerDataSourceHandle> pending { primSource };
            SdfPathSet instancers;
            while (!pending.empty()) {
                const HdContainerDataSourceHandle source = pending.back();
                pending.pop_back();
                const HdPathArrayDataSourceHandle paths = HdInstancedBySchema::GetFromParent(source).GetPaths();
                if (!paths) {
                    continue;
                }
                for (const SdfPath& instancer : paths->GetTypedValue(0.f)) {
                    if (!instancers.insert(instancer).second) {
                        continue;
                    }
                    const HdSceneIndexPrim instancerPrim = _GetInputSceneIndex()->GetPrim(instancer);
                    if (!instancerPrim.dataSource) {
                        continue;
                    }
                    *color = *color || hasInstancePrimvar(instancerPrim.dataSource, HdTokens->displayColor);
                    *opacity = *opacity || hasInstancePrimvar(instancerPrim.dataSource, HdTokens->displayOpacity);
                    pending.push_back(instancerPrim.dataSource);
                }
            }
            if (instancers.empty()) {
                return;
            }
            std::lock_guard<std::mutex> lock(_mutex);
            for (const SdfPath& instancer : instancers) {
                _dependents[instancer].insert(path);
            }
        }

        SdfPathVector dependentsOf(const SdfPath& instancer) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            const std::map<SdfPath, SdfPathSet>::const_iterator found = _dependents.find(instancer);

            return (found == _dependents.end()) ? SdfPathVector() : SdfPathVector(found->second.begin(), found->second.end());
        }

        const bool _readsInstancerPrimvars;
        HdDataSourceLocatorSet _dependencies;

        const HdContainerDataSourceHandle _material;
        const HdContainerDataSourceHandle _opacityMaterial;
        const HdContainerDataSourceHandle _colorMaterial;
        const HdContainerDataSourceHandle _colorOpacityMaterial;
        const HdContainerDataSourceHandle _bindings;
        const HdContainerDataSourceHandle _opacityBindings;
        const HdContainerDataSourceHandle _colorBindings;
        const HdContainerDataSourceHandle _colorOpacityBindings;
        mutable std::mutex _mutex;
        bool _announced = false;
        // Instanced prims shown the fallback, keyed by each instancer above them.
        mutable std::map<SdfPath, SdfPathSet> _dependents;
    };
} // anonymous namespace

const SdfPath&
getMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("NoMaterial"));

    return path;
}

const SdfPath&
getOpacityMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("NoMaterialOpacity"));

    return path;
}

const SdfPath&
getColorMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("NoMaterialColor"));

    return path;
}

const SdfPath&
getColorOpacityMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("NoMaterialColorOpacity"));

    return path;
}

void
registerForRenderers()
{
    static std::once_flag once;
    std::call_once(once, []() {
        // Only Storm is known to resolve a primvar reader against instance primvars; hdCycles
        // drops them, so its readers would shade black.
        const std::pair<const char*, bool> renderers[] = { { kStormDisplayName, true }, { kRenderDelegateCyclesDisplayName, false }, { kMoonRayDisplayName, false } };
        for (const std::pair<const char*, bool>& renderer : renderers) {
            const bool readsInstancerPrimvars = renderer.second;
            HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
                renderer.first,
                [readsInstancerPrimvars](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                    return New(input, readsInstancerPrimvars);
                },
                HdContainerDataSourceHandle(),
                0,
                HdSceneIndexPluginRegistry::InsertionOrderAtStart);
        }
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input,
    bool readsInstancerPrimvars)
{
    return FallbackFilter::New(input, readsInstancerPrimvars);
}
} // namespace NoMaterialFallback

NATRON_NAMESPACE_EXIT
