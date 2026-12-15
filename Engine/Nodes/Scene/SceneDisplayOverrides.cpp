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

#include "Engine/Nodes/Scene/SceneDisplayOverrides.h"

#include <unordered_set>

#ifdef emit
#define NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/tokens.h>
#ifdef NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#undef NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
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

HdContainerDataSourceHandle
buildMaterialData()
{
    const SdfPath& material = SceneDisplayOverride::getMaterialPath();
    const SdfPath surface = material.AppendChild(TfToken("surface"));
    const SdfPath reader = material.AppendChild(TfToken("displayColorReader"));

    const HdDataSourceBaseHandle readerResult = connection(reader, TfToken("result"));
    const HdDataSourceBaseHandle diffuseColor = HdRetainedSmallVectorDataSource::New(1, &readerResult);
    // An ior of 1 gives the metallic workflow no reflectance at all, so the surface shows its
    // displayColor without a highlight.
    const TfToken surfaceNames[] = { TfToken("roughness"), TfToken("metallic"), TfToken("useSpecularWorkflow"), TfToken("ior") };
    const HdDataSourceBaseHandle surfaceValues[] = { parameter(VtValue(1.f)), parameter(VtValue(0.f)), parameter(VtValue(0)), parameter(VtValue(1.f)) };
    const HdDataSourceBaseHandle surfaceNode = HdMaterialNodeSchema::Builder()
                                                   .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("UsdPreviewSurface")))
                                                   .SetParameters(HdRetainedContainerDataSource::New(4, surfaceNames, surfaceValues))
                                                   .SetInputConnections(HdRetainedContainerDataSource::New(TfToken("diffuseColor"), diffuseColor))
                                                   .Build();
    const HdDataSourceBaseHandle readerNode = HdMaterialNodeSchema::Builder()
                                                  .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("UsdPrimvarReader_float3")))
                                                  .SetParameters(HdRetainedContainerDataSource::New(TfToken("varname"), parameter(VtValue(HdTokens->displayColor))))
                                                  .Build();

    const TfToken& terminal = HdMaterialTerminalTokens->surface;
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(surface.GetToken(), surfaceNode, reader.GetToken(), readerNode))
                                               .SetTerminals(HdRetainedContainerDataSource::New(terminal, connection(surface, terminal)))
                                               .Build();
    const TfToken context = HdMaterialSchemaTokens->universalRenderContext;

    return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
}

const HdContainerDataSourceHandle&
privateBindings()
{
    static const HdContainerDataSourceHandle bindings = [] {
        const TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
        const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                                   .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(SceneDisplayOverride::getMaterialPath()))
                                                   .Build();

        return HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding);
    }();

    return bindings;
}
} // anon namespace

HdContainerDataSourceHandle
SceneDisplayOverride::applyTo(const HdContainerDataSourceHandle& primData) const
{
    const HdDataSourceBaseHandle primvar = HdPrimvarSchema::Builder()
                                               .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(displayColor))
                                               .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
                                               .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->color))
                                               .Build();

    // Set, not Overlay: an indexed value or indices the input authors must not show through.
    return HdContainerDataSourceEditor(primData)
        .Set(getDisplayColorLocator(), primvar)
        .Set(HdMaterialBindingsSchema::GetDefaultLocator(), privateBindings())
        .Finish();
}

HdContainerDataSourceHandle
SceneDisplayOverride::bindSubset(const HdContainerDataSourceHandle& subsetData)
{
    return HdContainerDataSourceEditor(subsetData)
        .Set(HdMaterialBindingsSchema::GetDefaultLocator(), privateBindings())
        .Finish();
}

const SdfPath&
SceneDisplayOverride::getRootPath()
{
    static const SdfPath path("/__NatronViewerOverrides");

    return path;
}

const SdfPath&
SceneDisplayOverride::getMaterialPath()
{
    static const SdfPath path = getRootPath().AppendChild(TfToken("surfaceColour"));

    return path;
}

const HdContainerDataSourceHandle&
SceneDisplayOverride::getMaterialData()
{
    static const HdContainerDataSourceHandle data = buildMaterialData();

    return data;
}

const HdDataSourceLocator&
SceneDisplayOverride::getDisplayColorLocator()
{
    static const HdDataSourceLocator locator = HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayColor);

    return locator;
}

const HdDataSourceLocatorSet&
SceneDisplayOverride::getDisplayColorLocators()
{
    static const HdDataSourceLocatorSet locators { getDisplayColorLocator() };

    return locators;
}

const HdDataSourceLocatorSet&
SceneDisplayOverride::getBindingLocators()
{
    static const HdDataSourceLocatorSet locators { HdMaterialBindingsSchema::GetDefaultLocator() };

    return locators;
}

const HdDataSourceLocatorSet&
SceneDisplayOverride::getGprimLocators()
{
    static const HdDataSourceLocatorSet locators { getDisplayColorLocator(), HdMaterialBindingsSchema::GetDefaultLocator() };

    return locators;
}

bool
SceneDisplayOverride::takesOverride(const TfToken& primType)
{
    // The implicit surfaces are named too, as the draw filter that applies overrides runs ahead of
    // the delegate's filters that turn them into meshes.
    static const std::unordered_set<TfToken, TfToken::HashFunctor> types = {
        HdPrimTypeTokens->mesh,
        HdPrimTypeTokens->tetMesh,
        HdPrimTypeTokens->basisCurves,
        HdPrimTypeTokens->nurbsCurves,
        HdPrimTypeTokens->nurbsPatch,
        HdPrimTypeTokens->points,
        HdPrimTypeTokens->capsule,
        HdPrimTypeTokens->cone,
        HdPrimTypeTokens->cube,
        HdPrimTypeTokens->cylinder,
        HdPrimTypeTokens->plane,
        HdPrimTypeTokens->sphere
    };

    return types.count(primType) != 0;
}

NATRON_NAMESPACE_EXIT
