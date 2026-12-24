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

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QString>

#include "Engine/StandardPaths.h"

#ifdef emit
#define NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/sdf/assetPath.h>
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

HdDataSourceBaseHandle
tokenParameter(const char* value)
{
    return parameter(VtValue(TfToken(value)));
}

HdDataSourceBaseHandle
nodeData(const char* identifier,
         const HdContainerDataSourceHandle& parameters,
         const HdContainerDataSourceHandle& inputs)
{
    return HdMaterialNodeSchema::Builder()
        .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(identifier)))
        .SetParameters(parameters)
        .SetInputConnections(inputs)
        .Build();
}

// A UsdPreviewSurface, its diffuseColor read from output of node. Nodes are keyed by their full
// path, as the connections and the surface terminal name them.
HdDataSourceBaseHandle
surfaceNode(const SdfPath& node,
            const TfToken& output)
{
    const HdDataSourceBaseHandle result = connection(node, output);
    const HdDataSourceBaseHandle diffuseColor = HdRetainedSmallVectorDataSource::New(1, &result);
    // An ior of 1 gives the metallic workflow no reflectance at all, so the surface shows its
    // colour without a highlight.
    const TfToken names[] = { TfToken("roughness"), TfToken("metallic"), TfToken("useSpecularWorkflow"), TfToken("ior") };
    const HdDataSourceBaseHandle values[] = { parameter(VtValue(1.f)), parameter(VtValue(0.f)), parameter(VtValue(0)), parameter(VtValue(1.f)) };

    return nodeData("UsdPreviewSurface", HdRetainedContainerDataSource::New(4, names, values), HdRetainedContainerDataSource::New(TfToken("diffuseColor"), diffuseColor));
}

HdContainerDataSourceHandle
materialData(const SdfPath& material,
             std::size_t count,
             const TfToken* names,
             const HdDataSourceBaseHandle* nodes)
{
    const SdfPath surface = material.AppendChild(TfToken("surface"));
    const TfToken& terminal = HdMaterialTerminalTokens->surface;
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(count, names, nodes))
                                               .SetTerminals(HdRetainedContainerDataSource::New(terminal, connection(surface, terminal)))
                                               .Build();
    const TfToken context = HdMaterialSchemaTokens->universalRenderContext;

    return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
}

HdContainerDataSourceHandle
buildMaterialData()
{
    const SdfPath& material = SceneDisplayOverride::getMaterialPath();
    const SdfPath reader = material.AppendChild(TfToken("displayColorReader"));
    const TfToken names[] = { material.AppendChild(TfToken("surface")).GetToken(), reader.GetToken() };
    const HdDataSourceBaseHandle nodes[] = {
        surfaceNode(reader, TfToken("result")),
        nodeData("UsdPrimvarReader_float3", HdRetainedContainerDataSource::New(TfToken("varname"), parameter(VtValue(HdTokens->displayColor))), HdContainerDataSourceHandle())
    };

    return materialData(material, 2, names, nodes);
}

const TfToken&
checkerPrimvarName()
{
    static const TfToken name("natronViewerCheckerUV");

    return name;
}

// Eight squares a side, so that a uv tile holds 8x8 of them under the repeat wrap.
std::string
writeCheckerImage()
{
    QString directory = StandardPaths::writableLocation(StandardPaths::eStandardLocationCache);
    if (directory.isEmpty() || !QDir().mkpath(directory)) {
        directory = QDir::tempPath();
    }
    const QDir dir(directory);
    const std::string path = QDir::cleanPath(dir.absoluteFilePath(QString::fromUtf8("NatronViewerChecker-1.png"))).toStdString();
    // Written under a name of this process's own and renamed over, so that another process
    // reading the image never sees half of it. Hio picks the writer by the extension.
    const std::string partial = QDir::cleanPath(dir.absoluteFilePath(QString::fromUtf8("NatronViewerChecker-1.%1.png").arg(QCoreApplication::applicationPid()))).toStdString();

    const int size = 256;
    const int square = size / 8;
    const unsigned char dark = 128;
    const unsigned char light = 204;
    std::vector<unsigned char> bytes(std::size_t(size) * size * 4);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            unsigned char* texel = &bytes[(std::size_t(y) * size + x) * 4];
            const unsigned char value = (((x / square) + (y / square)) % 2 == 0) ? dark : light;
            texel[0] = value;
            texel[1] = value;
            texel[2] = value;
            texel[3] = 255;
        }
    }
    HioImage::StorageSpec spec;
    spec.width = size;
    spec.height = size;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();
    const HioImageSharedPtr image = HioImage::OpenForWriting(partial);
    if (!image || !image->Write(spec) || (std::rename(partial.c_str(), path.c_str()) != 0)) {
        std::remove(partial.c_str());
    }

    return path;
}

HdContainerDataSourceHandle
buildCheckerMaterialData()
{
    const std::string file = writeCheckerImage();
    const SdfPath& material = SceneDisplayOverride::getCheckerMaterialPath();
    const SdfPath texture = material.AppendChild(TfToken("checker"));
    const SdfPath reader = material.AppendChild(TfToken("uvReader"));

    const TfToken textureNames[] = { TfToken("file"), TfToken("wrapS"), TfToken("wrapT"), TfToken("fallback") };
    const HdDataSourceBaseHandle textureValues[] = {
        HdMaterialNodeParameterSchema::Builder()
            .SetValue(HdRetainedSampledDataSource::New(VtValue(SdfAssetPath(file, file))))
            .SetColorSpace(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("sRGB")))
            .Build(),
        tokenParameter("repeat"),
        tokenParameter("repeat"),
        // An image that could not be written shows as an even grey rather than black.
        parameter(VtValue(GfVec4f(0.35f, 0.35f, 0.35f, 1.f)))
    };
    const HdDataSourceBaseHandle st = connection(reader, TfToken("result"));
    const TfToken names[] = { material.AppendChild(TfToken("surface")).GetToken(), texture.GetToken(), reader.GetToken() };
    const HdDataSourceBaseHandle nodes[] = {
        surfaceNode(texture, TfToken("rgb")),
        nodeData("UsdUVTexture", HdRetainedContainerDataSource::New(4, textureNames, textureValues), HdRetainedContainerDataSource::New(TfToken("st"), HdRetainedSmallVectorDataSource::New(1, &st))),
        nodeData("UsdPrimvarReader_float2", HdRetainedContainerDataSource::New(TfToken("varname"), parameter(VtValue(checkerPrimvarName()))), HdContainerDataSourceHandle())
    };

    return materialData(material, 3, names, nodes);
}

HdContainerDataSourceHandle
bindingsTo(const SdfPath& material)
{
    const TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                               .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material))
                                               .Build();

    return HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding);
}

const HdContainerDataSourceHandle&
checkerBindings()
{
    static const HdContainerDataSourceHandle bindings = bindingsTo(SceneDisplayOverride::getCheckerMaterialPath());

    return bindings;
}

const HdContainerDataSourceHandle&
privateBindings()
{
    static const HdContainerDataSourceHandle bindings = bindingsTo(SceneDisplayOverride::getMaterialPath());

    return bindings;
}

std::size_t
intSum(const HdIntArrayDataSourceHandle& source)
{
    std::size_t sum = 0;
    if (source) {
        const VtIntArray counts = source->GetTypedValue(0.f);
        for (int count : counts) {
            sum += std::size_t(std::max(count, 0));
        }
    }

    return sum;
}

// How many values a primvar of this interpolation needs on the prim, or -1 when the prim does not
// say. Counted the way the delegates size their buffers: a mesh's vertex count from the indices its
// faces use, a curve's from its vertex counts.
std::ptrdiff_t
neededValueCount(const TfToken& primType,
                 const HdContainerDataSourceHandle& primData,
                 const TfToken& interpolation)
{
    if (interpolation == HdPrimvarSchemaTokens->constant) {
        return 1;
    }
    const bool mesh = (primType == HdPrimTypeTokens->mesh);
    const bool curves = (primType == HdPrimTypeTokens->basisCurves);
    if (mesh) {
        const HdMeshTopologySchema topology = HdMeshSchema::GetFromParent(primData).GetTopology();
        if (interpolation == HdPrimvarSchemaTokens->uniform) {
            const HdIntArrayDataSourceHandle counts = topology.GetFaceVertexCounts();

            return counts ? std::ptrdiff_t(counts->GetTypedValue(0.f).size()) : -1;
        }
        if (interpolation == HdPrimvarSchemaTokens->faceVarying) {
            return topology.GetFaceVertexCounts() ? std::ptrdiff_t(intSum(topology.GetFaceVertexCounts())) : -1;
        }
        if (interpolation == HdPrimvarSchemaTokens->vertex || interpolation == HdPrimvarSchemaTokens->varying) {
            const HdIntArrayDataSourceHandle indices = topology.GetFaceVertexIndices();
            if (!indices) {
                return -1;
            }
            int last = -1;
            const VtIntArray values = indices->GetTypedValue(0.f);
            for (int index : values) {
                last = std::max(last, index);
            }

            return std::ptrdiff_t(last) + 1;
        }

        return -1;
    }
    if (curves) {
        const HdIntArrayDataSourceHandle counts = HdBasisCurvesSchema::GetFromParent(primData).GetTopology().GetCurveVertexCounts();
        if (!counts) {
            return -1;
        }
        if (interpolation == HdPrimvarSchemaTokens->uniform) {
            return std::ptrdiff_t(counts->GetTypedValue(0.f).size());
        }
        if (interpolation == HdPrimvarSchemaTokens->vertex) {
            return std::ptrdiff_t(intSum(counts));
        }

        return -1;
    }
    if ((primType == HdPrimTypeTokens->points) && (interpolation == HdPrimvarSchemaTokens->vertex)) {
        const HdSampledDataSourceHandle points = HdPrimvarsSchema::GetFromParent(primData).GetPrimvar(HdTokens->points).GetPrimvarValue();

        return points ? std::ptrdiff_t(points->GetValue(0.f).GetArraySize()) : -1;
    }

    return -1;
}

// The displayColor primvar of an overridden gprim. Cycles copies a primvar by the primvar's own
// length into a buffer sized from the geometry, so an override painted for other topology than the
// prim now has would overrun the heap there; such an override gives way to the prim's own primvar.
// The check waits until a delegate reads the primvar, as the prim's data is rebuilt on every
// GetPrim() and the topology can be costly to pull.
class CheckedDisplayColorDataSource : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(CheckedDisplayColorDataSource);

    TfTokenVector GetNames() override
    {
        const HdContainerDataSourceHandle chosen = choose();

        return chosen ? chosen->GetNames() : TfTokenVector();
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        const HdContainerDataSourceHandle chosen = choose();

        return chosen ? chosen->Get(name) : HdDataSourceBaseHandle();
    }

private:
    CheckedDisplayColorDataSource(const HdContainerDataSourceHandle& primvar,
                                  std::size_t valueCount,
                                  const TfToken& interpolation,
                                  const TfToken& primType,
                                  const HdContainerDataSourceHandle& primData)
        : _primvar(primvar)
        , _valueCount(valueCount)
        , _interpolation(interpolation)
        , _primType(primType)
        , _primData(primData)
    {
    }

    HdContainerDataSourceHandle choose()
    {
        std::call_once(_checked, [this] {
            // A prim that does not say how many values it needs cannot be overrun, so only a known mismatch rejects.
            const std::ptrdiff_t needed = neededValueCount(_primType, _primData, _interpolation);
            _fits = (needed < 0) || (needed == std::ptrdiff_t(_valueCount));
            if (!_fits) {
                _fallback = HdContainerDataSource::Cast(HdContainerDataSource::Get(_primData, SceneDisplayOverride::getDisplayColorLocator()));
                if (!fallbackFits()) {
                    _fallback.reset();
                }
            }
            _primData.reset();
        });

        return _fits ? _primvar : _fallback;
    }

    // The prim's own primvar is checked the same way, against its own interpolation: the private
    // material reads displayColor whichever primvar is chosen, so a delegate copies it even where the
    // input's material never asked for it.
    bool fallbackFits() const
    {
        if (!_fallback) {
            return true;
        }
        const HdPrimvarSchema schema(_fallback);
        const HdSampledDataSourceHandle value = schema.GetPrimvarValue();
        if (!value) {
            return true;
        }
        const HdTokenDataSourceHandle interpolation = schema.GetInterpolation();
        if (!interpolation) {
            return true;
        }
        const std::ptrdiff_t needed = neededValueCount(_primType, _primData, interpolation->GetTypedValue(0.f));

        return (needed < 0) || (needed == std::ptrdiff_t(value->GetValue(0.f).GetArraySize()));
    }

    const HdContainerDataSourceHandle _primvar;
    const std::size_t _valueCount;
    const TfToken _interpolation;
    const TfToken _primType;
    HdContainerDataSourceHandle _primData;
    HdContainerDataSourceHandle _fallback;
    bool _fits = false;
    std::once_flag _checked;
};

template <class Vec>
VtVec2fArray
firstTwo(const VtArray<Vec>& values)
{
    VtVec2fArray result(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        result[i] = GfVec2f(float(values[i][0]), float(values[i][1]));
    }

    return result;
}

// Storm declares the checker's primvar reader as reading a float2, and refuses to compile the
// gprim's shader when the primvar it reads has another type; uv attributes often carry three
// components or doubles, so the copy hands Storm their first two components as floats.
VtValue
asTexCoord2f(const VtValue& value)
{
    if (value.IsHolding<VtVec2fArray>()) {
        return value;
    }
    if (value.IsHolding<VtVec3fArray>()) {
        return VtValue(firstTwo(value.UncheckedGet<VtVec3fArray>()));
    }
    if (value.IsHolding<VtVec2dArray>()) {
        return VtValue(firstTwo(value.UncheckedGet<VtVec2dArray>()));
    }
    if (value.IsHolding<VtVec3dArray>()) {
        return VtValue(firstTwo(value.UncheckedGet<VtVec3dArray>()));
    }
    if (value.IsHolding<VtVec2hArray>()) {
        return VtValue(firstTwo(value.UncheckedGet<VtVec2hArray>()));
    }
    if (value.IsHolding<VtVec3hArray>()) {
        return VtValue(firstTwo(value.UncheckedGet<VtVec3hArray>()));
    }
    if (value.IsHolding<GfVec2f>()) {
        return value;
    }
    if (value.IsHolding<GfVec3f>()) {
        const GfVec3f& v = value.UncheckedGet<GfVec3f>();

        return VtValue(GfVec2f(v[0], v[1]));
    }
    if (value.IsHolding<GfVec2d>()) {
        return VtValue(GfVec2f(value.UncheckedGet<GfVec2d>()));
    }
    if (value.IsHolding<GfVec3d>()) {
        const GfVec3d& v = value.UncheckedGet<GfVec3d>();

        return VtValue(GfVec2f(float(v[0]), float(v[1])));
    }

    // Any other type would break the shader too, so the reader's fallback shows instead.
    return VtValue();
}

class TexCoord2fValueDataSource : public HdSampledDataSource {
public:
    HD_DECLARE_DATASOURCE(TexCoord2fValueDataSource);

    VtValue GetValue(Time shutterOffset) override
    {
        return asTexCoord2f(_input->GetValue(shutterOffset));
    }

    bool GetContributingSampleTimesForInterval(Time startTime,
                                               Time endTime,
                                               std::vector<Time>* outSampleTimes) override
    {
        return _input->GetContributingSampleTimesForInterval(startTime, endTime, outSampleTimes);
    }

private:
    explicit TexCoord2fValueDataSource(const HdSampledDataSourceHandle& input)
        : _input(input)
    {
    }

    const HdSampledDataSourceHandle _input;
};

// The input's primvar with its values, indexed or not, read as float2 texture coordinates.
class TexCoord2fPrimvarDataSource : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(TexCoord2fPrimvarDataSource);

    TfTokenVector GetNames() override
    {
        return _input->GetNames();
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        const HdDataSourceBaseHandle child = _input->Get(name);
        if ((name == HdPrimvarSchemaTokens->primvarValue) || (name == HdPrimvarSchemaTokens->indexedPrimvarValue)) {
            const HdSampledDataSourceHandle value = HdSampledDataSource::Cast(child);

            return value ? TexCoord2fValueDataSource::New(value) : HdDataSourceBaseHandle();
        }
        if (name == HdPrimvarSchemaTokens->role) {
            return HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->textureCoordinate);
        }

        return child;
    }

private:
    explicit TexCoord2fPrimvarDataSource(const HdContainerDataSourceHandle& input)
        : _input(input)
    {
    }

    const HdContainerDataSourceHandle _input;
};
} // anon namespace

HdContainerDataSourceHandle
SceneDisplayOverride::applyTo(const TfToken& primType,
                              const HdContainerDataSourceHandle& primData) const
{
    if (isChecker()) {
        // The copy is the input's primvar whole, indices and interpolation with it, read when the
        // delegate reads it.
        const HdContainerDataSourceHandle input = HdContainerDataSource::Cast(HdContainerDataSource::Get(primData, HdPrimvarsSchema::GetDefaultLocator().Append(checkerPrimvar)));
        const HdDataSourceBaseHandle coordinates = input ? TexCoord2fPrimvarDataSource::New(input) : HdDataSourceBaseHandle();

        return HdContainerDataSourceEditor(primData)
            .Set(getCheckerPrimvarLocator(), coordinates)
            .Set(HdMaterialBindingsSchema::GetDefaultLocator(), checkerBindings())
            .Finish();
    }
    const HdContainerDataSourceHandle primvar = HdPrimvarSchema::Builder()
                                                    .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(displayColor))
                                                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
                                                    .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->color))
                                                    .Build();

    // Set, not Overlay: an indexed value or indices the input authors must not show through.
    return HdContainerDataSourceEditor(primData)
        .Set(getDisplayColorLocator(), CheckedDisplayColorDataSource::New(primvar, displayColor.size(), interpolation, primType, primData))
        .Set(HdMaterialBindingsSchema::GetDefaultLocator(), privateBindings())
        .Finish();
}

HdContainerDataSourceHandle
SceneDisplayOverride::bindSubset(const HdContainerDataSourceHandle& subsetData) const
{
    return HdContainerDataSourceEditor(subsetData)
        .Set(HdMaterialBindingsSchema::GetDefaultLocator(), isChecker() ? checkerBindings() : privateBindings())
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

const SdfPath&
SceneDisplayOverride::getCheckerMaterialPath()
{
    static const SdfPath path = getRootPath().AppendChild(TfToken("uvChecker"));

    return path;
}

const HdContainerDataSourceHandle&
SceneDisplayOverride::getCheckerMaterialData()
{
    static const HdContainerDataSourceHandle data = buildCheckerMaterialData();

    return data;
}

const HdDataSourceLocator&
SceneDisplayOverride::getCheckerPrimvarLocator()
{
    static const HdDataSourceLocator locator = HdPrimvarsSchema::GetDefaultLocator().Append(checkerPrimvarName());

    return locator;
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
    static const HdDataSourceLocatorSet locators { getDisplayColorLocator(), getCheckerPrimvarLocator(), HdMaterialBindingsSchema::GetDefaultLocator() };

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

bool
SceneDisplayOverrides::hasChecker() const
{
    return std::any_of(begin(), end(), [](const value_type& entry) { return entry.second.isChecker(); });
}

NATRON_NAMESPACE_EXIT
