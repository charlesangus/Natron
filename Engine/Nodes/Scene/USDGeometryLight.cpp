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

#include "USDGeometryLight.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneLightAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDLightFilter.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

#include <pxr/usd/usdLux/meshLightAPI.h>
#include <pxr/usd/usdLux/volumeLightAPI.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_ENTER

namespace {
enum GeometryKindEnum {
    eGeometryKindMesh = 0,
    eGeometryKindVolume
};

// The paths of a warning line: up to 10, then how many more.
const int kListedPaths = 10;

QString
listPaths(const std::vector<PXR_NS::SdfPath>& paths)
{
    QStringList listed;
    for (std::size_t i = 0; (i < paths.size()) && (i < (std::size_t)kListedPaths); ++i) {
        listed += QString::fromStdString(paths[i].GetString());
    }
    QString text = listed.join(QString::fromLatin1(", "));
    if (paths.size() > (std::size_t)kListedPaths) {
        text += EffectInstance::tr(" (and %1 more)").arg((int)(paths.size() - kListedPaths));
    }

    return text;
}
} // anonymous namespace

USDGeometryLight::USDGeometryLight(NodePtr node)
    : NativeEffectBase(node)
    , _light(SceneLightKnobs::eKindGeometry)
{
}

USDGeometryLight::~USDGeometryLight()
{
}

const NodeSpec*
USDGeometryLight::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDGeometryLight::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobPagePtr shapingAndShadowPage = createKnob<KnobPage>(tr("Shaping And Shadow"));
    shapingAndShadowPage->setName(kUSDLightPageShapingAndShadow);

    _primPattern.create(this, page, kUSDGeometryLightParamPrimPattern, tr("Prim Pattern"),
                        tr("The meshes and volumes that become lights. Other prims the pattern matches are left as they are, "
                           "with a warning, and the meshes and volumes below them are not searched: match those themselves."));

    KnobChoicePtr materialSyncMode = createKnob<KnobChoice>(tr("Material Sync Mode"));
    materialSyncMode->setName(kUSDGeometryLightParamMaterialSyncMode);
    materialSyncMode->setHintToolTip(tr("How the light and the emission of the material bound to the geometry combine "
                                        "(light:materialSyncMode). The camera sees the material under the first two modes, "
                                        "and the light alone under No Material Response."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("materialGlowTintsLight", tr("Material Glow Tints Light").toStdString(),
                                       tr("The camera sees the material's glow as the material sets it. The light cast on the scene "
                                          "is the material's emission times Color, Intensity and Exposure, so a material that does "
                                          "not emit casts no light.")
                                           .toStdString()));
        options.push_back(ChoiceOption("independent", tr("Independent").toStdString(),
                                       tr("The camera sees the material's glow as the material sets it. The light cast on the scene "
                                          "is Color, Intensity and Exposure alone, whatever the material emits.")
                                           .toStdString()));
        options.push_back(ChoiceOption("noMaterialResponse", tr("No Material Response").toStdString(),
                                       tr("The material's emission is left out. The camera sees the geometry glow in Color at the "
                                          "light's brightness, and that is the light it casts on the scene.")
                                           .toStdString()));
        materialSyncMode->populateChoices(options);
    }
    materialSyncMode->setDefaultValue((int)eMaterialSyncModeMaterialGlowTintsLight);
    materialSyncMode->setAnimationEnabled(false);
    page->addKnob(materialSyncMode);
    _materialSyncMode = materialSyncMode;

    _light.createInputs(this, page);
    (void)_light.createColorTemperature(this, page);
    (void)_light.createContribution(this, page);
    _light.createShapingAndShadow(this, shapingAndShadowPage);
    _light.refreshVisibility();
}

bool
USDGeometryLight::knobChanged(KnobI* k,
                              ValueChangedReasonEnum reason,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    return _light.onKnobChanged(k, reason);
}

void
USDGeometryLight::onKnobsLoaded()
{
    _light.refreshVisibility();
}

std::string
USDGeometryLight::getMaterialSyncMode() const
{
    KnobChoicePtr materialSyncMode = _materialSyncMode.lock();
    const int mode = materialSyncMode ? materialSyncMode->getValue() : (int)eMaterialSyncModeMaterialGlowTintsLight;

    switch ((MaterialSyncModeEnum)mode) {
    case eMaterialSyncModeIndependent:
        return PXR_NS::UsdLuxTokens->independent.GetString();
    case eMaterialSyncModeNoMaterialResponse:
        return PXR_NS::UsdLuxTokens->noMaterialResponse.GetString();
    case eMaterialSyncModeMaterialGlowTintsLight:
        break;
    }

    return PXR_NS::UsdLuxTokens->materialGlowTintsLight.GetString();
}

StatusEnum
USDGeometryLight::renderScene(const SceneRenderActionArgs& args,
                              ScenePayload* outputScene,
                              std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    // Taken before any knob is read, so that values read across an edit are not memoized under
    // the edited key.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const std::string pattern = _primPattern.getExpression();
    const std::string filtersExpression = _light.filters.getExpression();
    const PXR_NS::TfToken materialSyncMode(getMaterialSyncMode());
    const std::string group = SceneLightAuthoring::getLightGroup(_light);

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneNodeAuthoring::PatternMatches found;
    std::vector<std::pair<PXR_NS::SdfPath, GeometryKindEnum>> lights;
    std::vector<PXR_NS::SdfPath> skipped;
    std::vector<PXR_NS::SdfPath> filters;
    std::string filterWarning;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (found.paths.empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning,
                                 SceneNodeAuthoring::describeNoMatch(pattern, found, tr("nothing is authored").toStdString()));

            return eStatusOK;
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        for (const PXR_NS::SdfPath& path : found.paths) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            // A plain path under an unloaded payload matches without a prim on this stage.
            if (!prim) {
                continue;
            }
            if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
                lights.emplace_back(path, eGeometryKindMesh);
            } else if (prim.IsA<PXR_NS::UsdVolVolume>()) {
                lights.emplace_back(path, eGeometryKindVolume);
            } else {
                skipped.push_back(path);
            }
        }
        if (!lights.empty() && !PrimSelector::isBlank(filtersExpression)) {
            std::string filterError;
            if (!SceneLightAuthoring::resolveLightFilters(_light, stage, false, &filters, &filterWarning, &filterError)) {
                *errorMessage = tr("Filters: %1").arg(QString::fromStdString(filterError)).toStdString();
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
        }
    }

    if (lights.empty()) {
        *outputScene = upstream;
    } else {
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        facts.appendU64(lights.size());
        for (const std::pair<PXR_NS::SdfPath, GeometryKindEnum>& light : lights) {
            facts.appendString(light.first.GetString());
            facts.appendU64((U64)light.second);
        }
        facts.appendU64(filters.size());
        for (const PXR_NS::SdfPath& filter : filters) {
            facts.appendString(filter.GetString());
        }

        SceneLayerMemo::AuthorFunc author = [this, lights, filters, materialSyncMode, group](const SceneLayerEdit& edit,
                                                                                             std::string* error) {
            PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
            if (!stage) {
                if (error->empty()) {
                    *error = tr("USD could not open the node's layer.").toStdString();
                }

                return false;
            }
            for (const std::pair<PXR_NS::SdfPath, GeometryKindEnum>& light : lights) {
                const PXR_NS::UsdPrim prim = stage->OverridePrim(light.first);
                bool applied = false;
                if (prim) {
                    applied = (light.second == eGeometryKindMesh) ? (bool)PXR_NS::UsdLuxMeshLightAPI::Apply(prim) : (bool)PXR_NS::UsdLuxVolumeLightAPI::Apply(prim);
                }
                // MeshLightAPI and VolumeLightAPI hold no attribute of their own; they apply LightAPI and override its fallbacks.
                applied = applied && PXR_NS::UsdLuxLightAPI(prim).CreateMaterialSyncModeAttr().Set(materialSyncMode);
                if (!applied) {
                    *error = tr("USD could not make %1 a light.").arg(QString::fromStdString(light.first.GetString())).toStdString();

                    return false;
                }
                if (!SceneLightAuthoring::authorLightInputs(_light, prim, edit, filters, true, error)) {
                    if (error->empty()) {
                        *error = tr("USD could not author the light inputs on %1.").arg(QString::fromStdString(light.first.GetString())).toStdString();
                    }

                    return false;
                }
                // Cycles groups the light of emissive geometry by this primvar, not by the light's input.
                if (!group.empty()) {
                    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(PXR_NS::TfToken(kUSDLightCyclesGeometryGroupPrimvar),
                                                                                                          PXR_NS::SdfValueTypeNames->String,
                                                                                                          PXR_NS::UsdGeomTokens->constant);
                    if (!primvar || !primvar.Set(group)) {
                        *error = tr("USD could not author %1 on %2.")
                                     .arg(QString::fromUtf8(kUSDLightCyclesGeometryGroupPrimvar))
                                     .arg(QString::fromStdString(light.first.GetString()))
                                     .toStdString();

                        return false;
                    }
                }
            }

            return true;
        };

        // Of the input, the layer reads only the metadata, which prims matched and which light filters Filters names.
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.valuesRead = true;
        reads.valuesReadUnder = layerKey;
        if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }

    QStringList warnings;
    const std::string referenceWarnings = SceneNodeAuthoring::describeReferenceWarnings(found);
    if (!referenceWarnings.empty()) {
        warnings += QString::fromStdString(referenceWarnings);
    }
    if (!skipped.empty()) {
        warnings += tr("Prim Pattern matches %n prim(s) that are neither a mesh nor a volume, so nothing is authored on them: %1.", "", (int)skipped.size())
                        .arg(listPaths(skipped));
    }
    if (!lights.empty()) {
        if (!filterWarning.empty()) {
            warnings += QString::fromStdString(filterWarning);
        }
        const std::string iesWarning = SceneLightAuthoring::describeUnresolvedIES(_light, true);
        if (!iesWarning.empty()) {
            warnings += QString::fromStdString(iesWarning);
        }
        if (!PrimSelector::isBlank(filtersExpression)) {
            for (const std::string& line : USDLightFilter::describeIgnoringRenderers(false)) {
                warnings += QString::fromStdString(line);
            }
        }
        const bool anyMesh = std::any_of(lights.begin(), lights.end(), [](const std::pair<PXR_NS::SdfPath, GeometryKindEnum>& light) { return light.second == eGeometryKindMesh; });
        const bool anyVolume = std::any_of(lights.begin(), lights.end(), [](const std::pair<PXR_NS::SdfPath, GeometryKindEnum>& light) { return light.second == eGeometryKindVolume; });
        std::string ignoring;
        if (anyMesh && anyVolume && (RenderDelegates::bundledWithout(&RenderDelegates::honoursMeshLights) == RenderDelegates::bundledWithout(&RenderDelegates::honoursVolumeLights))) {
            ignoring = RenderDelegates::describeIgnoring(&RenderDelegates::honoursMeshLights, tr("mesh and volume lights").toStdString());
        } else {
            if (anyMesh) {
                ignoring = RenderDelegates::describeIgnoring(&RenderDelegates::honoursMeshLights, tr("mesh lights").toStdString());
            }
            if (anyVolume) {
                const std::string volumeLine = RenderDelegates::describeIgnoring(&RenderDelegates::honoursVolumeLights, tr("volume lights").toStdString());
                if (!volumeLine.empty()) {
                    ignoring += (ignoring.empty() ? "" : "\n") + volumeLine;
                }
            }
        }
        if (!ignoring.empty()) {
            warnings += QString::fromStdString(ignoring);
        }
    }
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDGeometryLight::renderScene

NATRON_NAMESPACE_EXIT
