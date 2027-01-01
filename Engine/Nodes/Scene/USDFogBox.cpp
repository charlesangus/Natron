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

#include "USDFogBox.h"

#include <cfloat>
#include <string>

#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_ENTER

namespace {
// The box's twelve edges as point pairs, by corner index: bit 0 is x, bit 1 y, bit 2 z.
const int kBoxEdges[12][2] = {
    { 0, 1 },
    { 2, 3 },
    { 4, 5 },
    { 6, 7 },
    { 0, 2 },
    { 1, 3 },
    { 4, 6 },
    { 5, 7 },
    { 0, 4 },
    { 1, 5 },
    { 2, 6 },
    { 3, 7 },
};
} // anonymous namespace

USDFogBox::USDFogBox(NodePtr node)
    : NativeEffectBase(node)
{
}

USDFogBox::~USDFogBox()
{
}

const NodeSpec*
USDFogBox::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDFogBox::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "FogBox"));
}

void
USDFogBox::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "FogBox"),
                                        tr("The path of the volume prim the node authors. Its material and its guide box are "
                                           "authored under it."));

    const auto makeDouble = [this, &page](const QString& label,
                                          const char* name,
                                          const QString& toolTip,
                                          int dimension,
                                          double defaultValue,
                                          double minimum,
                                          double displayMinimum,
                                          double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label, dimension);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        for (int d = 0; d < dimension; ++d) {
            knob->setDefaultValue(defaultValue, d);
            knob->setMinimum(minimum, d);
            knob->setDisplayMinimum(displayMinimum, d);
            knob->setDisplayMaximum(displayMaximum, d);
        }
        page->addKnob(knob);

        return knob;
    };
    const auto makeColor = [this, &page](const QString& label,
                                         const char* name,
                                         const QString& toolTip,
                                         double defaultValue) {
        KnobColorPtr knob = createKnob<KnobColor>(label, 3);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        for (int d = 0; d < 3; ++d) {
            knob->setDefaultValue(defaultValue, d);
        }
        page->addKnob(knob);

        return knob;
    };

    _size = makeDouble(tr("Size"), kUSDFogBoxParamSize,
                       tr("The box's size along the X, Y and Z axes, in scene units. The haze fills the box and stops at "
                          "its faces."),
                       3, 1., 0., 0., 100.);
    _center = makeDouble(tr("Center"), kUSDFogBoxParamCenter,
                         tr("The box's centre in the prim's own space, before the transform."),
                         3, 0., -DBL_MAX, -10., 10.);
    _density = makeDouble(tr("Density"), kUSDFogBoxParamDensity,
                          tr("How thick the haze is: its extinction per scene unit. Light crossing d units of haze keeps "
                             "exp(-Density x d) of itself, so halving the box's depth needs twice the Density for the same look. "
                             "0 leaves only the emission."),
                          1, 1., 0., 0., 5.);
    _noiseAmplitude = makeDouble(tr("Noise Amplitude"), kUSDFogBoxParamNoiseAmplitude,
                                 tr("How much procedural noise breaks the haze up: the density is Density x max(0, 1 + "
                                    "Noise Amplitude x noise), the noise a smooth value mostly within about +-0.6. 0, the default, keeps the "
                                    "haze uniform, which renders fastest; at 1 the density varies roughly between 0.4x and "
                                    "1.6x Density, and higher values carve empty gaps in the haze."),
                                 1, 0., 0., 0., 2.);
    _noiseFrequency = makeDouble(tr("Noise Frequency"), kUSDFogBoxParamNoiseFrequency,
                                 tr("The noise's features per scene unit in the prim's own space, so the noise moves and "
                                    "scales with the box. Higher is finer."),
                                 1, 1., 0., 0., 10.);
    {
        KnobIntPtr octaves = createKnob<KnobInt>(tr("Noise Octaves"), 1);
        octaves->setName(kUSDFogBoxParamNoiseOctaves);
        octaves->setHintToolTip(tr("The noise's layers, each twice the frequency and half the amplitude of the last: more "
                                   "adds finer detail and costs more to render. From %1 to %2.")
                                    .arg(kFogBoxMinNoiseOctaves)
                                    .arg(kFogBoxMaxNoiseOctaves));
        octaves->setDefaultValue(1);
        octaves->setMinimum(kFogBoxMinNoiseOctaves);
        octaves->setMaximum(kFogBoxMaxNoiseOctaves);
        octaves->setDisplayMinimum(kFogBoxMinNoiseOctaves);
        octaves->setDisplayMaximum(kFogBoxMaxNoiseOctaves);
        page->addKnob(octaves);
        _noiseOctaves = octaves;
    }
    _noiseOffset = makeDouble(tr("Noise Offset"), kUSDFogBoxParamNoiseOffset,
                              tr("Shifts the noise through the box, in noise units. Animate it to make the haze drift."),
                              3, 0., -DBL_MAX, -10., 10.);
    _stepSize = makeDouble(tr("Step Size"), kUSDFogBoxParamStepSize,
                           tr("The distance between the renderer's samples through the haze, in world units, multiplied by the "
                              "render's Volume Step Rate. 0, the default, is the box's diagonal in world space / %1. A uniform "
                              "haze is exact at any step; smaller steps resolve the noise and the shadows cast into the haze "
                              "more finely, at more cost.")
                               .arg(kAutoStepDivisions),
                           1, 0., 0., 0., 1.);
    _color = makeColor(tr("Color"), kUSDFogBoxParamColor,
                       tr("The colour of the light the haze scatters, its albedo, in the project working space. Written to "
                          "the node's own volume material."),
                       0.8);
    _emissionStrength = makeDouble(tr("Emission Strength"), kUSDFogBoxParamEmissionStrength,
                                   tr("How much light the haze gives off by itself, scaled by its density, so it glows where it "
                                      "is thick. 0, the default, gives off none. Written to the node's own volume material."),
                                   1, 0., 0., 0., 10.);
    _emissionColor = makeColor(tr("Emission Color"), kUSDFogBoxParamEmissionColor,
                               tr("The colour of the light the haze gives off, in the project working space. Written to the "
                                  "node's own volume material."),
                               1.);

    _transform.create(this, page);

    _pivot = makeDouble(tr("Pivot"), kUSDFogBoxParamPivot,
                        tr("The point the rotation and scale are about, in the prim's own space."),
                        3, 0., -DBL_MAX, -10., 10.);
} // USDFogBox::initializeKnobs

bool
USDFogBox::authorLayer(const SceneLayerEdit& edit,
                       const std::string& shaderPath,
                       std::string* errorMessage) const
{
    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;

    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    const KnobDoublePtr size = _size.lock();
    const KnobDoublePtr center = _center.lock();
    const KnobDoublePtr density = _density.lock();
    const KnobDoublePtr noiseAmplitude = _noiseAmplitude.lock();
    const KnobDoublePtr noiseFrequency = _noiseFrequency.lock();
    const KnobIntPtr noiseOctaves = _noiseOctaves.lock();
    const KnobDoublePtr noiseOffset = _noiseOffset.lock();
    const KnobDoublePtr stepSize = _stepSize.lock();
    const KnobColorPtr color = _color.lock();
    const KnobDoublePtr emissionStrength = _emissionStrength.lock();
    const KnobColorPtr emissionColor = _emissionColor.lock();
    const KnobDoublePtr pivot = _pivot.lock();
    if (!size || !center || !density || !noiseAmplitude || !noiseFrequency || !noiseOctaves || !noiseOffset || !stepSize
        || !color || !emissionStrength || !emissionColor || !pivot) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }

    const QString pathString = QString::fromStdString(path.GetString());
    const PXR_NS::UsdVolVolume volume = PXR_NS::UsdVolVolume::Define(stage, path);
    if (!volume) {
        *errorMessage = tr("USD could not define a volume at %1.").arg(pathString).toStdString();

        return false;
    }

    const auto floatAt = [](const KnobDoublePtr& knob) {
        return [knob](double frame) { return (float)knob->getValueAtTime(frame, 0); };
    };
    const auto vec3At = [](const auto& knob) {
        return [knob](double frame) {
            return PXR_NS::GfVec3f((float)knob->getValueAtTime(frame, 0), (float)knob->getValueAtTime(frame, 1), (float)knob->getValueAtTime(frame, 2));
        };
    };
    const auto boxAt = [&size, &center](double frame, PXR_NS::GfVec3f* lo, PXR_NS::GfVec3f* hi) {
        for (int d = 0; d < 3; ++d) {
            const double half = 0.5 * size->getValueAtTime(frame, d);
            const double mid = center->getValueAtTime(frame, d);
            (*lo)[d] = (float)(mid - half);
            (*hi)[d] = (float)(mid + half);
        }
    };
    const auto extentAt = [&boxAt](double frame) {
        PXR_NS::VtVec3fArray extent(2);
        boxAt(frame, &extent[0], &extent[1]);

        return extent;
    };
    const bool boxAnimated = isAnimated(size) || isAnimated(center);

    bool authored = authorValue(volume.CreateExtentAttr(), edit, boxAnimated, extentAt);

    const PXR_NS::UsdGeomPrimvarsAPI primvars(volume.GetPrim());
    const auto createPrimvar = [&primvars](const char* name, const PXR_NS::SdfValueTypeName& type) {
        return primvars.CreatePrimvar(PXR_NS::TfToken(name), type, PXR_NS::UsdGeomTokens->constant).GetAttr();
    };
    authored = authored
        && authorValue(createPrimvar(kFogBoxPrimvarDensity, PXR_NS::SdfValueTypeNames->Float), edit, isAnimated(density), floatAt(density))
        && authorValue(createPrimvar(kFogBoxPrimvarNoiseAmplitude, PXR_NS::SdfValueTypeNames->Float), edit, isAnimated(noiseAmplitude), floatAt(noiseAmplitude))
        && authorValue(createPrimvar(kFogBoxPrimvarNoiseFrequency, PXR_NS::SdfValueTypeNames->Float), edit, isAnimated(noiseFrequency), floatAt(noiseFrequency))
        && authorValue(createPrimvar(kFogBoxPrimvarNoiseOctaves, PXR_NS::SdfValueTypeNames->Int), edit, isAnimated(noiseOctaves),
                       [&noiseOctaves](double frame) { return noiseOctaves->getValueAtTime(frame, 0); })
        && authorValue(createPrimvar(kFogBoxPrimvarNoiseOffset, PXR_NS::SdfValueTypeNames->Float3), edit, isAnimated(noiseOffset), vec3At(noiseOffset))
        && authorValue(createPrimvar(kFogBoxPrimvarStepSize, PXR_NS::SdfValueTypeNames->Float), edit, isAnimated(stepSize), floatAt(stepSize));
    if (!authored) {
        *errorMessage = tr("USD could not author the volume at %1.").arg(pathString).toStdString();

        return false;
    }

    const PXR_NS::UsdGeomXformOp op = volume.AddTransformOp();
    const auto transformAt = [this, &pivot](double frame) {
        return SceneNodeAuthoring::getTransformMatrixAt(_transform, pivot, frame);
    };
    if (!op || !authorValue(op.GetAttr(), edit, SceneNodeAuthoring::isTransformAnimated(_transform, pivot), transformAt)) {
        *errorMessage = tr("USD could not author the transform of %1.").arg(pathString).toStdString();

        return false;
    }

    // natronVolume.glslfx reads its grids through field readers, so the readers name the density
    // field a fog box does not have; a renderer that honours the fog primvars reads those instead.
    const PXR_NS::SdfPath materialPath = path.AppendChild(PXR_NS::TfToken(kUSDFogBoxMaterialName));
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, materialPath);
    PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(kUSDFogBoxShaderName)));
    const auto fieldReader = [&stage, &materialPath](const char* name) {
        PXR_NS::UsdShadeShader reader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(name)));
        const bool ok = reader && reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("HwFieldReader_float")))
            && reader.CreateInput(PXR_NS::TfToken("fieldname"), PXR_NS::SdfValueTypeNames->Token).Set(PXR_NS::TfToken("density"));

        return ok ? reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeOutput();
    };
    const auto connect = [&shader](const char* input, const PXR_NS::UsdShadeOutput& source) {
        const PXR_NS::UsdShadeInput in = shader.CreateInput(PXR_NS::TfToken(input), PXR_NS::SdfValueTypeNames->Float);

        return source && in && in.ConnectToSource(source);
    };
    const auto setColor = [&shader, &edit, &vec3At](const char* name, const KnobColorPtr& knob) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Color3f);

        return input && authorValue(input.GetAttr(), edit, isAnimated(knob), vec3At(knob));
    };
    const PXR_NS::UsdShadeInput materialDensity = shader ? shader.CreateInput(PXR_NS::TfToken("density"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
    const PXR_NS::UsdShadeInput strength = shader ? shader.CreateInput(PXR_NS::TfToken("emissionStrength"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
    const PXR_NS::UsdShadeOutput volumeOutput = shader ? shader.CreateOutput(PXR_NS::TfToken("volume"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
    authored = material && shader
        && shader.SetSourceAsset(PXR_NS::SdfAssetPath(shaderPath), PXR_NS::TfToken("glslfx"))
        && connect("densityField", fieldReader("DensityField"))
        && connect("emissionField", fieldReader("EmissionField"))
        && materialDensity && materialDensity.Set(1.f)
        && setColor(kUSDFogBoxParamColor, color)
        && strength && authorValue(strength.GetAttr(), edit, isAnimated(emissionStrength), floatAt(emissionStrength))
        && setColor(kUSDFogBoxParamEmissionColor, emissionColor)
        && volumeOutput && material.CreateVolumeOutput(PXR_NS::TfToken("glslfx")).ConnectToSource(volumeOutput);
    if (!authored) {
        *errorMessage = tr("USD could not author the volume material at %1.")
                            .arg(QString::fromStdString(materialPath.GetString()))
                            .toStdString();

        return false;
    }
    if (!SceneNodeAuthoring::authorMaterialBinding(volume.GetPrim(), materialPath.GetString(), errorMessage)) {
        return false;
    }

    const PXR_NS::SdfPath boundsPath = path.AppendChild(PXR_NS::TfToken(kUSDFogBoxBoundsName));
    const PXR_NS::UsdGeomBasisCurves bounds = PXR_NS::UsdGeomBasisCurves::Define(stage, boundsPath);
    const auto pointsAt = [&boxAt](double frame) {
        PXR_NS::GfVec3f lo, hi;
        boxAt(frame, &lo, &hi);
        PXR_NS::VtVec3fArray points;
        points.reserve(24);
        for (const int* edge : kBoxEdges) {
            for (int end = 0; end < 2; ++end) {
                const int corner = edge[end];
                points.push_back(PXR_NS::GfVec3f((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]));
            }
        }

        return points;
    };
    authored = bounds
        && bounds.CreateTypeAttr().Set(PXR_NS::UsdGeomTokens->linear)
        && bounds.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(12, 2))
        && bounds.CreatePurposeAttr().Set(PXR_NS::UsdGeomTokens->guide)
        && authorValue(bounds.CreatePointsAttr(), edit, boxAnimated, pointsAt)
        && authorValue(bounds.CreateExtentAttr(), edit, boxAnimated, extentAt);
    if (!authored) {
        *errorMessage = tr("USD could not author the guide box at %1.").arg(QString::fromStdString(boundsPath.GetString())).toStdString();

        return false;
    }

    return true;
} // USDFogBox::authorLayer

StatusEnum
USDFogBox::renderScene(const SceneRenderActionArgs& /*args*/,
                       ScenePayload* outputScene,
                       std::string* errorMessage)
{
    const std::string shaderPath = USDVolumeMaterial::getShaderPath();
    if (shaderPath.empty()) {
        *errorMessage = tr("The volume shader %1 is missing from this installation (Resources/usd/natronLiveTexture).")
                            .arg(QString::fromUtf8(kUSDVolumeMaterialShaderFile))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    ContentHasher facts;
    facts.appendString(shaderPath);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(ScenePayload(), reads, [this, &shaderPath](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, shaderPath, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDFogBox::renderScene

NATRON_NAMESPACE_EXIT
