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

#include "USDMaterialSettings.h"

#include <algorithm>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
const U64 kMaterialFilterKey = 0x4d41544c534554ULL;

bool
isMaterial(const PXR_NS::UsdPrim& prim)
{
    return prim.IsA<PXR_NS::UsdShadeMaterial>();
}

struct Config {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName type;
    PXR_NS::VtValue value;
};

// Cycles settings take the types ShaderOutput authors them with, so hdCycles reads both alike.
bool
readConfig(const MaterialSetting& setting,
           const KnobIPtr& knob,
           Config* config)
{
    config->name = PXR_NS::TfToken("config:" + setting.configKey);
    switch (setting.type) {
    case MaterialSettingType::Bool: {
        const KnobBoolPtr k = std::dynamic_pointer_cast<KnobBool>(knob);
        if (!k) {
            return false;
        }
        config->type = PXR_NS::SdfValueTypeNames->Bool;
        config->value = PXR_NS::VtValue(k->getValue());

        return true;
    }
    case MaterialSettingType::Int: {
        const KnobIntPtr k = std::dynamic_pointer_cast<KnobInt>(knob);
        if (!k) {
            return false;
        }
        config->type = PXR_NS::SdfValueTypeNames->Int;
        config->value = PXR_NS::VtValue(k->getValue());

        return true;
    }
    case MaterialSettingType::Float: {
        const KnobDoublePtr k = std::dynamic_pointer_cast<KnobDouble>(knob);
        if (!k) {
            return false;
        }
        config->type = PXR_NS::SdfValueTypeNames->Float;
        config->value = PXR_NS::VtValue((float)k->getValue());

        return true;
    }
    case MaterialSettingType::String: {
        const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob);
        if (!k) {
            return false;
        }
        config->type = PXR_NS::SdfValueTypeNames->String;
        config->value = PXR_NS::VtValue(k->getValue());

        return true;
    }
    case MaterialSettingType::Enum: {
        const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob);
        if (!k || setting.choices.empty()) {
            return false;
        }
        const int index = std::max(0, std::min((int)setting.choices.size() - 1, k->getValue()));
        const MaterialSettingChoice& chosen = setting.choices[index];
        if (setting.renderer == kShaderTargetCycles) {
            config->type = PXR_NS::SdfValueTypeNames->Token;
            config->value = PXR_NS::VtValue(PXR_NS::TfToken(chosen.name));
        } else {
            config->type = PXR_NS::SdfValueTypeNames->Int;
            config->value = PXR_NS::VtValue(chosen.value);
        }

        return true;
    }
    }

    return false;
} // readConfig

// The MaterialX Cycles translation gives a displacement terminal the true method when the material
// sets none, so leaving the setting off does not fall back to the table's Bump for those materials.
std::string
hintOf(const MaterialSetting& setting)
{
    if (setting.configKey == "cycles:displacement_method") {
        static const std::string unauthored = " With the toggle off, a material translated from MaterialX uses True "
                                              "unless it sets a method of its own, and any other material uses Bump.";

        return setting.hint + unauthored;
    }

    return setting.hint;
}

KnobIPtr
createValueKnob(NativeEffectBase* effect,
                const MaterialSetting& setting)
{
    const QString label = QString::fromStdString(setting.label);
    KnobIPtr ret;

    switch (setting.type) {
    case MaterialSettingType::Bool: {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(effect, label);
        k->setDefaultValue(setting.defaultValue != 0.);
        ret = k;
        break;
    }
    case MaterialSettingType::Int: {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(effect, label);
        k->setDefaultValue((int)setting.defaultValue);
        if (setting.hasMinimum) {
            k->setMinimum((int)setting.minimum);
        }
        if (setting.hasDisplayMinimum) {
            k->setDisplayMinimum((int)setting.displayMinimum);
        }
        if (setting.hasDisplayMaximum) {
            k->setDisplayMaximum((int)setting.displayMaximum);
        }
        ret = k;
        break;
    }
    case MaterialSettingType::Float: {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(effect, label);
        k->setDefaultValue(setting.defaultValue);
        if (setting.hasMinimum) {
            k->setMinimum(setting.minimum);
        }
        if (setting.hasDisplayMinimum) {
            k->setDisplayMinimum(setting.displayMinimum);
        }
        if (setting.hasDisplayMaximum) {
            k->setDisplayMaximum(setting.displayMaximum);
        }
        ret = k;
        break;
    }
    case MaterialSettingType::String: {
        KnobStringPtr k = AppManager::createKnob<KnobString>(effect, label);
        k->setDefaultValue(setting.defaultText);
        ret = k;
        break;
    }
    case MaterialSettingType::Enum: {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(effect, label);
        std::vector<ChoiceOption> options;
        for (const MaterialSettingChoice& choice : setting.choices) {
            options.push_back(ChoiceOption(choice.name, choice.label, ""));
        }
        k->populateChoices(options);
        k->setDefaultValue(setting.defaultChoice);
        ret = k;
        break;
    }
    }
    if (ret) {
        ret->setName(setting.scriptName);
        ret->setHintToolTip(hintOf(setting));
        // USD imaging reads a material's config at the default time only.
        ret->setAnimationEnabled(false);
    }

    return ret;
} // createValueKnob
} // anonymous namespace

USDMaterialSettings::USDMaterialSettings(NodePtr node)
    : NativeEffectBase(node)
{
}

USDMaterialSettings::~USDMaterialSettings()
{
}

const NodeSpec*
USDMaterialSettings::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDMaterialSettings::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _materialPattern.create(this, page, kUSDMaterialSettingsParamMaterialPattern, tr("Material Pattern"),
                            tr("The materials the settings apply to. Prims the pattern matches that are not materials "
                               "are left out."));

    createGroup(page, kUSDMaterialSettingsParamMoonRay, tr("MoonRay"),
                tr("Settings MoonRay reads from the material. On a layer, mix or switch material they reach every "
                   "material underneath."),
                MaterialSettings::moonray());
    createGroup(page, kUSDMaterialSettingsParamCycles, tr("Cycles"),
                tr("Settings Cycles reads from the material."),
                MaterialSettings::cycles());
}

void
USDMaterialSettings::createGroup(const KnobPagePtr& page,
                                 const char* name,
                                 const QString& label,
                                 const QString& hint,
                                 const std::vector<MaterialSetting>& settings)
{
    KnobGroupPtr group = createKnob<KnobGroup>(label);
    group->setName(name);
    group->setHintToolTip(hint);
    group->setDefaultValue(true);
    page->addKnob(group);

    for (const MaterialSetting& setting : settings) {
        KnobIPtr value = createValueKnob(this, setting);
        if (!value) {
            continue;
        }
        KnobBoolPtr authored = _authored.add(this, page, value);
        // add() puts the pair on the page; the group takes them over in the same order.
        group->addKnob(authored);
        group->addKnob(value);
        Entry entry;
        entry.setting = &setting;
        entry.value = value;
        _entries.push_back(entry);
    }
}

bool
USDMaterialSettings::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum reason,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    return _authored.onKnobChanged(k, reason);
}

StatusEnum
USDMaterialSettings::renderScene(const SceneRenderActionArgs& args,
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

    const std::string pattern = _materialPattern.getExpression();
    std::vector<Config> configs;
    for (const Entry& entry : _entries) {
        const KnobIPtr value = entry.value.lock();
        const KnobBoolPtr authored = value ? _authored.getCompanion(value.get()) : KnobBoolPtr();
        Config config;
        if (authored && authored->getValue() && readConfig(*entry.setting, value, &config)) {
            configs.push_back(config);
        }
    }

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern) || configs.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneNodeAuthoring::PatternMatches found;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, kMaterialFilterKey, isMaterial, &lease, &found, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (found.paths.empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning,
                                 SceneNodeAuthoring::describeNoMaterialMatch(this, upstream, args.context, &lease, pattern, found,
                                                                             tr("no material matched, so the scene is passed through unchanged").toStdString()));

            return eStatusOK;
        }
    }

    const std::vector<PXR_NS::SdfPath> materials = found.paths;
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(materials.size());
    for (const PXR_NS::SdfPath& path : materials) {
        facts.appendString(path.GetString());
    }
    SceneLayerMemo::AuthorFunc author = [materials, configs](const SceneLayerEdit& edit,
                                                             std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const PXR_NS::SdfPath& path : materials) {
            const PXR_NS::UsdPrim prim = stage->OverridePrim(path);
            for (const Config& config : configs) {
                const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(config.name, config.type) : PXR_NS::UsdAttribute();
                if (!attribute || !attribute.Set(config.value)) {
                    *error = tr("USD could not author %1 on %2.")
                                 .arg(QString::fromStdString(config.name.GetString()))
                                 .arg(QString::fromStdString(path.GetString()))
                                 .toStdString();

                    return false;
                }
            }
        }

        return true;
    };

    // Of the input, the layer reads only the metadata and which materials matched.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = false;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDMaterialSettings::renderScene

NATRON_NAMESPACE_EXIT
