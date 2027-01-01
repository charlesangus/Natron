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

#include "UtilityVolumeSources.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/FogBoxPrimvars.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeShadow.h"
#include "Engine/PoolParallelFor.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// The material the volume is drawn with: the natronVolume one bound to it, else the one the viewer binds it to.
UtilityVolumeMaterialDesc
volumeMaterialOf(const UtilityScene::Snapshot& snapshot,
                 const UtilityScene::Volume& volume)
{
    if (!volume.materialId.IsEmpty()) {
        const auto material = snapshot.materials.find(volume.materialId);

        if ((material != snapshot.materials.end()) && material->second && material->second->volume) {
            return *material->second->volume;
        }
    }

    std::vector<UtilityVolumeFieldInfo> fields;

    fields.reserve(volume.fields.size());
    for (const UtilityScene::VolumeField& binding : volume.fields) {
        UtilityVolumeFieldInfo info;
        const auto field = snapshot.fields.find(binding.fieldId);

        info.name = binding.name;
        if (field != snapshot.fields.end()) {
            info.dataType = field->second.fieldDataType;
        }
        fields.push_back(info);
    }

    UtilityVolumeMaterialDesc desc = utilityVolumeDefaultMaterial(fields);

    // A fog box binds no fields, so the default finds no density field and would scale the box's own density to
    // nothing; that density is what the unbound default's density of 1 stands for.
    if (volume.fog.present) {
        desc.density = 1.f;
    }

    return desc;
}

// What multiplies the emission strength in a channel: the colour, or with the ramp 1 as the ramp gives the colour.
float
emissionTint(const UtilityVolumeMaterialDesc& material,
             int channel)
{
    return material.useEmissionRamp ? 1.f : std::max(0.f, material.emissionColor[channel]);
}
} // anon namespace

bool
utilityVolumeUpdateSources(const UtilityScene::Snapshot& snapshot,
                           const KernelShadeBuffers& tables,
                           const std::atomic<bool>& stop,
                           int threads,
                           UtilityVolumeFrameSources* state,
                           bool buildShadows)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::VolumeGrids);

    state->sources.clear();
    state->lights.clear();
    state->shadowRequests.clear();
    if (snapshot.volumeInstances.empty()) {
        state->grids.clear();
        state->gridsRead = false;
        if (snapshot.volumeShadows && buildShadows) {
            snapshot.volumeShadows->retainOnly(std::set<UtilityVolumeShadowCache::Key>());
        }

        return true;
    }
    if (!snapshot.volumeGrids) {
        state->grids.clear();
        state->gridsRead = false;
    } else if (!state->gridsRead || state->gridsVersion != snapshot.version) {
        // A pass after the first reads nothing new, and the pool asks the files on disk only when the scene changed.
        // A fog box's density comes from its primvars, so its material's field readers name nothing to read.
        state->gridsRead = false;
        const UtilityVolumeGridPool::BindingFilter read = [&snapshot](const UtilityScene::Volume& volume, const TfToken& binding) {
            return !volume.fog.present && volumeMaterialOf(snapshot, volume).reads(binding);
        };

        if (!snapshot.volumeGrids->prepare(snapshot, 0, &stop, &state->grids, read)) {
            return false;
        }
        state->gridsRead = true;
        state->gridsVersion = snapshot.version;
    }

    std::vector<std::pair<TfToken, bool>> lightLinks;
    std::vector<std::string> lightNames;

    state->lights.assign(tables.lights, tables.lights + tables.lightCount);
    for (const auto& entry : snapshot.lights) {
        if (entry.second) {
            lightLinks.push_back(std::make_pair(entry.second->lightLink, entry.second->cameraSpace));
            lightNames.push_back(entry.first.GetString());
        }
    }
    if (lightLinks.size() != state->lights.size()) {
        lightLinks.assign(state->lights.size(), std::make_pair(TfToken(), false));
        lightNames.clear();
        for (std::size_t l = 0; l < state->lights.size(); ++l) {
            lightNames.push_back("#" + std::to_string(l));
        }
    }

    const UtilityVolumeParallelFor parallel = [threads](int count, const std::function<void(int)>& body) {
        parallelForOnGlobalPool(count, threads, body);
    };
    std::set<UtilityVolumeShadowCache::Key> shadowKeys;
    for (std::size_t l = 0; l < state->lights.size(); ++l) {
        if (lightLinks[l].second) {
            state->lights[l].kind[1] &= ~kKernelLightCastsShadows;
        }
    }
    for (const UtilityScene::VolumeInstance& instance : snapshot.volumeInstances) {
        if (stop.load(std::memory_order_relaxed)) {
            return false;
        }

        const auto volume = snapshot.volumes.find(instance.volume);

        if (volume == snapshot.volumes.end()) {
            continue;
        }

        const UtilityVolumeMaterialDesc material = volumeMaterialOf(snapshot, volume->second);
        const UtilityScene::VolumeFog& fog = volume->second.fog;
        UtilityVolumeSource source;

        source.shading.density = std::max(0.f, material.density);
        source.shading.anisotropy = material.anisotropy;
        for (int c = 0; c < 3; ++c) {
            source.shading.albedo[c] = std::max(0.f, material.color[c]);
            source.shading.absorption[c] = std::clamp(material.absorptionColor[c], 0.f, 1.f);
        }
        source.shading.emissionRamp = material.useEmissionRamp;
        if (material.useEmissionRamp) {
            source.shading.rampRange[0] = material.emissionRangeMin;
            source.shading.rampRange[1] = material.emissionRangeMax;
            for (int i = 0; i < 16; ++i) {
                for (int c = 0; c < 3; ++c) {
                    source.shading.ramp[i][c] = material.emissionRamp[i][c];
                }
            }
        }
        if (utilityVolumeAbsorbs(source.shading)) {
            for (int c = 0; c < 3; ++c) {
                const float albedo = std::min(1.f, source.shading.albedo[c]);

                source.shading.extinction[c] = albedo + (1.f - albedo) * (1.f - std::sqrt(source.shading.absorption[c]));
            }
        }
        if (fog.present) {
            const GfRange3d& extent = volume->second.extent;

            if (extent.IsEmpty()) {
                continue;
            }

            const float boxMin[3] = { static_cast<float>(extent.GetMin()[0]), static_cast<float>(extent.GetMin()[1]), static_cast<float>(extent.GetMin()[2]) };
            const float boxMax[3] = { static_cast<float>(extent.GetMax()[0]), static_cast<float>(extent.GetMax()[1]), static_cast<float>(extent.GetMax()[2]) };
            UtilityVolumeNoise noise;

            noise.amplitude = fog.noiseAmplitude;
            noise.frequency = fog.noiseFrequency;
            noise.octaves = fog.noiseOctaves;
            for (int c = 0; c < 3; ++c) {
                noise.offset[c] = fog.noiseOffset[c];
            }
            // The box's only field is its density, so whatever field the material's emission reads is that.
            for (int c = 0; c < 3; ++c) {
                source.shading.emission[c] = material.emits() ? material.emissionStrength * emissionTint(material, c) : 0.f;
            }
            if (!utilityVolumeFogSource(boxMin, boxMax, fog.density, noise, fog.stepSize, kFogBoxAutoStepDivisions, instance.transform.data(), &source)) {
                continue;
            }
        } else {
            const auto grids = state->grids.find(instance.volume);

            if (grids == state->grids.end() || !grids->second) {
                continue;
            }

            const UtilityVolumeGridConstPtr density = material.densityField.IsEmpty() ? UtilityVolumeGridConstPtr() : grids->second->find(material.densityField);
            const UtilityVolumeGridConstPtr emission = material.emits() ? grids->second->find(material.emissionField) : UtilityVolumeGridConstPtr();

            for (int c = 0; c < 3; ++c) {
                source.shading.emission[c] = emission ? material.emissionStrength * emissionTint(material, c) : 0.f;
            }
            if (density) {
                if (!utilityVolumeGridSource(density->nano, instance.transform.data(), &source)) {
                    continue;
                }
                // Without its grid the emission would be read as a constant over the whole volume.
                if (emission && !utilityVolumeAddEmissionGrid(emission->nano, instance.transform.data(), &source)) {
                    std::fill(std::begin(source.shading.emission), std::end(source.shading.emission), 0.f);
                }
            } else if (!emission || !utilityVolumeEmissionSource(emission->nano, instance.transform.data(), &source)) {
                continue;
            }
        }

        const TfTokenVector& categories = volume->second.categories;
        const auto inCategory = [&](const TfToken& category) {
            return category.IsEmpty() || std::find(categories.begin(), categories.end(), category) != categories.end()
                || std::find(instance.categories.begin(), instance.categories.end(), category) != instance.categories.end();
        };

        source.lit.resize(lightLinks.size());
        for (std::size_t l = 0; l < lightLinks.size(); ++l) {
            source.lit[l] = inCategory(lightLinks[l].first) ? 1u : 0u;
        }
        if ((source.grid || utilityVolumeIsNoisyBox(source)) && (snapshot.volumeShadows || !buildShadows)) {
            if (buildShadows) {
                source.shadows.resize(state->lights.size());
            }
            for (std::size_t l = 0; l < state->lights.size(); ++l) {
                const KernelLightRecord& light = state->lights[l];

                if (!source.lit[l] || light.kind[0] == static_cast<std::uint32_t>(UtilityLightDesc::eTypeDome) || (light.kind[1] & kKernelLightCastsShadows) == 0) {
                    continue;
                }

                UtilityVolumeShadowCache::Key key;

                key.volume = instance.volume;
                key.instance = instance.instanceIndex;
                key.light = lightNames[l];
                if (!buildShadows) {
                    UtilityVolumeShadowRequest request;

                    request.source = state->sources.size();
                    request.light = l;
                    request.key = key;
                    state->shadowRequests.push_back(request);
                    continue;
                }
                shadowKeys.insert(key);
                if (!snapshot.volumeShadows->acquire(key, source, light, parallel, &stop, &source.shadows[l])) {
                    return false;
                }
            }
        }
        source.primId = volume->second.primId;
        source.instanceId = instance.instanceIndex;
        source.crypto[0] = volume->second.cryptoObject;
        source.crypto[1] = volume->second.cryptoMaterial;
        source.crypto[2] = volume->second.cryptoAsset;
        state->sources.push_back(std::move(source));
    }
    if (snapshot.volumeShadows && buildShadows) {
        snapshot.volumeShadows->retainOnly(shadowKeys);
    }

    return true;
}

NATRON_NAMESPACE_EXIT
