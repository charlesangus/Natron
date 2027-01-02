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

#include "ScenePayloadImpl.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_set>

#include "Engine/ContentHasher.h"

NATRON_NAMESPACE_ENTER

namespace {
struct DrawRuleHash {
    std::size_t operator()(const SceneDrawRule* rule) const
    {
        const std::hash<std::string> hashString;
        std::size_t h = hashString(rule->pattern);
        const auto mix = [&h](std::size_t value) { h ^= value + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2); };
        mix((std::size_t)rule->state);
        mix((std::size_t)rule->levels);
        mix(hashString(rule->toKind));
        mix(hashString(rule->origin));
        for (const std::string& layer : rule->layers) {
            mix(hashString(layer));
        }

        return h;
    }
};

struct DrawRuleEqual {
    bool operator()(const SceneDrawRule* a,
                    const SceneDrawRule* b) const
    {
        return *a == *b;
    }
};
} // anonymous namespace

void
appendSceneDrawRules(const SceneDrawRules& rules,
                     SceneDrawRules* to)
{
    if (rules.empty()) {
        return;
    }
    if (to->empty()) {
        *to = rules;

        return;
    }
    // Reserved first, so the set's pointers into *to stay valid as it grows. Only the rules *to
    // held before are looked up: a repeat within rules stays, as of two rows the later one wins.
    to->reserve(to->size() + rules.size());
    std::unordered_set<const SceneDrawRule*, DrawRuleHash, DrawRuleEqual> held;
    held.reserve(to->size());
    for (const SceneDrawRule& rule : *to) {
        held.insert(&rule);
    }
    for (const SceneDrawRule& rule : rules) {
        if (held.find(&rule) == held.end()) {
            to->push_back(rule);
        }
    }
}

ScenePayload::ScenePayload()
    : _imp()
    , _drawRules()
    , _geometry()
    , _geometryBinding()
{
}

ScenePayload::ScenePayload(const std::shared_ptr<const ScenePayloadImpl>& imp)
    : _imp(imp)
    , _drawRules()
    , _geometry()
    , _geometryBinding()
{
}

ScenePayload::~ScenePayload()
{
}

bool
ScenePayload::isEmpty() const
{
    return (!_imp || (_imp->numLayers == 0)) && !_geometry && !_geometryBinding;
}

std::size_t
ScenePayload::getNumOpenRegions() const
{
    return _imp ? _imp->openRegions.size() : 0;
}

std::size_t
ScenePayload::getNumLayers() const
{
    return _imp ? _imp->numLayers : 0;
}

U64
ScenePayload::getStackHash() const
{
    return _imp ? _imp->stackHash : 0;
}

U64
ScenePayload::getContentHash() const
{
    return _imp ? _imp->contentHash : 0;
}

const SceneMetadata&
ScenePayload::getMetadata() const
{
    static const SceneMetadata fallback;

    return _imp ? _imp->metadata : fallback;
}

bool
ScenePayload::isSameStack(const ScenePayload& other) const
{
    if (_geometry != other._geometry) {
        return false;
    }
    if ((_geometryBinding != other._geometryBinding)
        && (!_geometryBinding || !other._geometryBinding || (_geometryBinding->hash != other._geometryBinding->hash))) {
        return false;
    }
    const ScenePayloadImpl* a = _imp.get();
    const ScenePayloadImpl* b = other._imp.get();
    const SceneLoadSet* configA = a ? a->stageConfig.get() : nullptr;
    const SceneLoadSet* configB = b ? b->stageConfig.get() : nullptr;
    if ((configA != configB) && (!configA || !configB || !(*configA == *configB))) {
        return false;
    }

    // Stacks that share a base share everything below it, so the walk stops at the first
    // common link rather than at the bottom.
    while (a != b) {
        if (!a || !b || (a->numLayers != b->numLayers) || (a->top.layer != b->top.layer)) {
            return false;
        }
        a = a->base.get();
        b = b->base.get();
    }

    return true;
}

bool
SceneLayerRegionSettings::isEmpty() const
{
    return savePath.empty() && !defaultPrim && !comment && !startTime && !endTime && !timeCodesPerSecond && !framesPerSecond
        && !upAxis && !metersPerUnit && !colorConfiguration && !colorManagementSystem && !renderSettingsPrimPath
        && customData.empty() && expressionVariables.empty();
}

void
SceneLayerRegionSettings::mergeFrom(const SceneLayerRegionSettings& stronger)
{
    if (!stronger.savePath.empty()) {
        savePath = stronger.savePath;
    }
    if (!stronger.node.empty()) {
        node = stronger.node;
    }
    const auto take = [](auto* field, const auto& other) {
        if (other) {
            *field = other;
        }
    };
    take(&defaultPrim, stronger.defaultPrim);
    take(&comment, stronger.comment);
    take(&startTime, stronger.startTime);
    take(&endTime, stronger.endTime);
    take(&timeCodesPerSecond, stronger.timeCodesPerSecond);
    take(&framesPerSecond, stronger.framesPerSecond);
    take(&upAxis, stronger.upAxis);
    take(&metersPerUnit, stronger.metersPerUnit);
    take(&colorConfiguration, stronger.colorConfiguration);
    take(&colorManagementSystem, stronger.colorManagementSystem);
    take(&renderSettingsPrimPath, stronger.renderSettingsPrimPath);
    const auto takeByName = [](std::vector<SceneLayerCustomDatum>* data, const std::vector<SceneLayerCustomDatum>& other) {
        for (const SceneLayerCustomDatum& datum : other) {
            std::vector<SceneLayerCustomDatum>::iterator found = std::find_if(data->begin(), data->end(), [&datum](const SceneLayerCustomDatum& d) {
                return d.name == datum.name;
            });
            if (found != data->end()) {
                *found = datum;
            } else {
                data->push_back(datum);
            }
        }
    };
    takeByName(&customData, stronger.customData);
    takeByName(&expressionVariables, stronger.expressionVariables);
}

U64
SceneLayerRegionSettings::hash() const
{
    ContentHasher h;

    h.appendString(savePath);
    h.appendString(node);
    const auto appendString = [&h](const std::optional<std::string>& field) {
        h.appendBool(bool(field));
        if (field) {
            h.appendString(*field);
        }
    };
    const auto appendDouble = [&h](const std::optional<double>& field) {
        h.appendBool(bool(field));
        if (field) {
            h.appendDouble(*field);
        }
    };
    appendString(defaultPrim);
    appendString(comment);
    appendDouble(startTime);
    appendDouble(endTime);
    appendDouble(timeCodesPerSecond);
    appendDouble(framesPerSecond);
    h.appendBool(bool(upAxis));
    if (upAxis) {
        h.appendI64((std::int64_t)*upAxis);
    }
    appendDouble(metersPerUnit);
    appendString(colorConfiguration);
    appendString(colorManagementSystem);
    appendString(renderSettingsPrimPath);
    for (const std::vector<SceneLayerCustomDatum>* data : { &customData, &expressionVariables }) {
        h.appendU64(data->size());
        for (const SceneLayerCustomDatum& datum : *data) {
            h.appendString(datum.name);
            h.appendString(datum.type);
            h.appendString(datum.text);
        }
    }

    return h.finalize();
}

const SceneDrawRules&
ScenePayload::getDrawRules() const
{
    static const SceneDrawRules none;

    return _drawRules ? *_drawRules : none;
}

ScenePayload
ScenePayload::withDrawRules(const SceneDrawRules& rules) const
{
    ScenePayload payload(_imp);

    payload._geometry = _geometry;
    payload._geometryBinding = _geometryBinding;
    if (!rules.empty()) {
        payload._drawRules = std::make_shared<const SceneDrawRules>(rules);
    }

    return payload;
}

ScenePayload
ScenePayload::withGeometry(const std::shared_ptr<GeoViewerLayer>& geometry) const
{
    ScenePayload payload(*this);

    payload._geometry = geometry;

    return payload;
}

ScenePayload
ScenePayload::withGeometryBinding(const std::shared_ptr<const GeoMaterialAssignment>& binding) const
{
    ScenePayload payload(*this);

    payload._geometryBinding = binding;

    return payload;
}

NATRON_NAMESPACE_EXIT
