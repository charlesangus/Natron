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
#include <mutex>
#include <string>

#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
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

    bool
    takesFallback(const TfToken& primType)
    {
        return (primType == HdPrimTypeTokens->mesh) || (primType == HdPrimTypeTokens->basisCurves) || (primType == HdPrimTypeTokens->points)
            || (primType == HdPrimTypeTokens->nurbsPatch) || (primType == HdPrimTypeTokens->nurbsCurves);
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
    HdContainerDataSourceHandle
    buildMaterial(const SdfPath& material,
                  bool readsOpacity)
    {
        const SdfPath surface = material.AppendChild(TfToken("surface"));
        const SdfPath colorReader = material.AppendChild(TfToken("displayColorReader"));
        const SdfPath opacityReader = material.AppendChild(TfToken("displayOpacityReader"));
        const TfToken result("result");

        const HdDataSourceBaseHandle color = connection(colorReader, result);
        const HdDataSourceBaseHandle opacity = connection(opacityReader, result);
        const TfToken inputNames[] = { TfToken("diffuseColor"), TfToken("opacity") };
        const HdDataSourceBaseHandle inputs[] = { HdRetainedSmallVectorDataSource::New(1, &color), HdRetainedSmallVectorDataSource::New(1, &opacity) };
        const HdDataSourceBaseHandle surfaceNode = HdMaterialNodeSchema::Builder()
                                                       .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("UsdPreviewSurface")))
                                                       .SetParameters(HdRetainedContainerDataSource::New())
                                                       .SetInputConnections(HdRetainedContainerDataSource::New(readsOpacity ? 2 : 1, inputNames, inputs))
                                                       .Build();

        const TfToken nodeNames[] = { surface.GetToken(), colorReader.GetToken(), opacityReader.GetToken() };
        const HdDataSourceBaseHandle nodes[] = {
            surfaceNode,
            primvarReader("UsdPrimvarReader_float3", HdTokens->displayColor, VtValue(GfVec3f(kDiffuseGrey))),
            primvarReader("UsdPrimvarReader_float", HdTokens->displayOpacity, VtValue(1.f)),
        };
        const TfToken terminal("surface");
        const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                                   .SetNodes(HdRetainedContainerDataSource::New(readsOpacity ? 3 : 2, nodeNames, nodes))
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

    class FallbackFilter;
    typedef TfRefPtr<FallbackFilter> FallbackFilterRefPtr;

    class FallbackFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static FallbackFilterRefPtr New(const HdSceneIndexBaseRefPtr& input)
        {
            return TfCreateRefPtr(new FallbackFilter(input));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            if (path == getMaterialPath()) {
                return { HdPrimTypeTokens->material, _material };
            }
            if (path == getOpacityMaterialPath()) {
                return { HdPrimTypeTokens->material, _opacityMaterial };
            }
            if (path == getScopePath()) {
                return { TfToken(), HdRetainedContainerDataSource::New() };
            }
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if (!takesFallback(prim.primType) || !prim.dataSource || hasBinding(prim.dataSource)) {
                return prim;
            }
            prim.dataSource = HdOverlayContainerDataSource::New(hasDisplayOpacity(prim.dataSource) ? _opacityBindings : _bindings, prim.dataSource);

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            if ((path == getMaterialPath()) || (path == getOpacityMaterialPath())) {
                return SdfPathVector();
            }
            if (path == getScopePath()) {
                return SdfPathVector { getMaterialPath(), getOpacityMaterialPath() };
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
                }
            }
            _SendPrimsRemoved(entries);
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            // Whether the fallback binding is overlaid, and which, follows any purpose's binding
            // and displayOpacity, so a dirty of either dirties all of materialBindings.
            static const HdDataSourceLocatorSet kDependencies = { HdMaterialBindingsSchema::GetDefaultLocator(), HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity) };
            static const HdDataSourceLocator& kBindings = HdMaterialBindingsSchema::GetDefaultLocator();
            bool widened = false;
            for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                if (entry.dirtyLocators.Intersects(kDependencies) && !entry.dirtyLocators.Contains(kBindings)) {
                    widened = true;
                    break;
                }
            }
            if (!widened) {
                _SendPrimsDirtied(entries);

                return;
            }
            HdSceneIndexObserver::DirtiedPrimEntries forwarded(entries);
            for (HdSceneIndexObserver::DirtiedPrimEntry& entry : forwarded) {
                if (entry.dirtyLocators.Intersects(kDependencies)) {
                    entry.dirtyLocators.insert(kBindings);
                }
            }
            _SendPrimsDirtied(forwarded);
        }

    private:
        explicit FallbackFilter(const HdSceneIndexBaseRefPtr& input)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _material(buildMaterial(getMaterialPath(), false))
            , _opacityMaterial(buildMaterial(getOpacityMaterialPath(), true))
            , _bindings(buildBindings(getMaterialPath()))
            , _opacityBindings(buildBindings(getOpacityMaterialPath()))
        {
            SetDisplayName("Natron: fallback material for unbound geometry");
        }

        const HdContainerDataSourceHandle _material;
        const HdContainerDataSourceHandle _opacityMaterial;
        const HdContainerDataSourceHandle _bindings;
        const HdContainerDataSourceHandle _opacityBindings;
        mutable std::mutex _mutex;
        bool _announced = false;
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

void
registerForRenderers()
{
    static std::once_flag once;
    std::call_once(once, []() {
        for (const char* renderer : { kStormDisplayName, kRenderDelegateCyclesDisplayName, kMoonRayDisplayName }) {
            HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
                renderer,
                [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                    return New(input);
                },
                HdContainerDataSourceHandle(),
                0,
                HdSceneIndexPluginRegistry::InsertionOrderAtStart);
        }
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input)
{
    return FallbackFilter::New(input);
}
} // namespace NoMaterialFallback

NATRON_NAMESPACE_EXIT
