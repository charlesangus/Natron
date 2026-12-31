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

#include "GeoMaskBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kBuiltinPrefix = "builtin/";
const char* const kUserPrefix = "user/";
constexpr double kTinyScale = 1e-12;

double
safeScale(double s)
{
    if (!std::isfinite(s)) {
        return 1.;
    }
    if (std::abs(s) < kTinyScale) {
        return s < 0. ? -kTinyScale : kTinyScale;
    }

    return s;
}

bool
startsWith(const std::string& s,
           const char* prefix)
{
    return s.rfind(prefix, 0) == 0;
}

template <typename KNOB, typename T>
T
layerValue(const NativeKnobRepeat& repeat,
           int block,
           const char* stem,
           T fallback,
           double time,
           ViewSpec view,
           int dimension = 0)
{
    if (const std::shared_ptr<KNOB> knob = repeat.getKnob<KNOB>(block, stem)) {
        return knob->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

/**
 * @brief Loading a preset, undone and redone as one step: the layers and the Preset menu from
 * before and after it.
 **/
class GeoMaskPresetCommand
    : public UndoCommand {
public:
    GeoMaskPresetCommand(const NodePtr& node,
                         const NativeKnobRepeat::State& before,
                         const std::string& beforeId,
                         const NativeKnobRepeat::State& after,
                         const std::string& afterId,
                         const std::string& text)
        : UndoCommand(text)
        , _node(node)
        , _before(before)
        , _beforeId(beforeId)
        , _after(after)
        , _afterId(afterId)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_after, _afterId);
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_before, _beforeId);
    }

private:
    void apply(const NativeKnobRepeat::State& state,
               const std::string& id)
    {
        const NodePtr node = _node.lock();
        GeoMaskBuilder* effect = node ? dynamic_cast<GeoMaskBuilder*>(node->getEffectInstance().get()) : nullptr;
        if (effect) {
            effect->restorePresetState(state, id);
        }
    }

    NodeWPtr _node;
    NativeKnobRepeat::State _before;
    std::string _beforeId;
    NativeKnobRepeat::State _after;
    std::string _afterId;
};
} // anonymous namespace

double
geoMaskBuilderValue(const GeoMaskBuilderParams& params,
                    const std::array<double, 3>& position)
{
    std::array<double, 3> base;
    for (std::size_t c = 0; c < 3; ++c) {
        base[c] = position[c] / safeScale(params.scale[c]) - params.offset[c];
    }
    double value = 0.;
    for (std::size_t i = 0; i < params.layers.size(); ++i) {
        const GeoMaskBuilderLayer& layer = params.layers[i];
        if (!layer.enable) {
            continue;
        }
        std::array<double, 3> q;
        for (std::size_t c = 0; c < 3; ++c) {
            q[c] = base[c] / safeScale(layer.scale[c]) + (double)i * kGeoMaskBuilderLayerOffset;
        }
        double n = geoMaskNoise(layer.noiseType, q, layer.roughness);
        if (layer.remap) {
            n = layer.remap(n);
        }
        value = geoMaskCombine(layer.operation, value, n);
    }

    return value;
}

GeoMaskBuilder::GeoMaskBuilder(NodePtr node)
    : NativeEffectBase(node)
    , _noises(noiseSpec())
    , _presetMessage(ePresetMessageNone)
    , _editingPreset(false)
    , _loading(false)
{
}

GeoMaskBuilder::~GeoMaskBuilder()
{
}

const NodeSpec*
GeoMaskBuilder::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

RepeatedBlockSpec
GeoMaskBuilder::noiseSpec()
{
    using Type = RepeatedKnobSpec::Type;
    RepeatedBlockSpec spec;
    spec.countName = kGeoMaskBuilderParamNoiseCount;
    spec.countLabel = tr("Noise Count").toStdString();
    spec.countHint = tr("How many noise layers build the mask, each with its own controls. They combine in order, starting from 0.").toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 32;
    spec.groupStem = kGeoMaskBuilderNoiseGroup;
    spec.groupLabel = tr("Noise").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec enable;
    enable.type = Type::Bool;
    enable.stem = kGeoMaskBuilderNoiseEnable;
    enable.label = tr("Enable").toStdString();
    enable.hint = tr("Turns this layer off without deleting its settings; the other layers keep their noise.").toStdString();
    enable.defaults = { 1. };
    enable.animates = false;
    spec.knobs.push_back(enable);

    RepeatedKnobSpec type;
    type.type = Type::Choice;
    type.stem = kGeoMaskBuilderNoiseType;
    type.label = tr("Noise Type").toStdString();
    type.hint = tr("The noise this layer samples, each from 0 to 1.").toStdString();
    type.choices = {
        ChoiceOption("perlin", tr("Perlin").toStdString(), tr("Smooth fractal noise over five octaves.").toStdString()),
        ChoiceOption("alligator", tr("Alligator").toStdString(), tr("Bumps around random points, dark where neighbouring bumps meet, over five octaves.").toStdString()),
        ChoiceOption("worley", tr("Worley").toStdString(), tr("The distance to the nearest random point, in a single octave.").toStdString()),
    };
    type.defaults = { 0. };
    type.animates = false;
    spec.knobs.push_back(type);

    RepeatedKnobSpec operation;
    operation.type = Type::Choice;
    operation.stem = kGeoMaskBuilderNoiseOperation;
    operation.label = tr("Operation").toStdString();
    operation.hint = tr("How this layer combines with the layers before it.").toStdString();
    operation.choices = geoMaskOperationOptions();
    operation.defaults = { 0. };
    operation.animates = false;
    spec.knobs.push_back(operation);

    RepeatedKnobSpec scale;
    scale.type = Type::Double;
    scale.stem = kGeoMaskBuilderNoiseScale;
    scale.label = tr("Scale").toStdString();
    scale.hint = tr("The size of this layer's noise features along each axis, on top of the node's Scale.").toStdString();
    scale.dimension = 3;
    scale.defaults = { 1. };
    scale.displayMinimum = 0.;
    scale.displayMaximum = 10.;
    spec.knobs.push_back(scale);

    RepeatedKnobSpec roughness;
    roughness.type = Type::Double;
    roughness.stem = kGeoMaskBuilderNoiseRoughness;
    roughness.label = tr("Roughness").toStdString();
    roughness.hint = tr("How strongly each finer octave adds to the one before. Worley has a single octave and ignores it.").toStdString();
    roughness.defaults = { 0.5 };
    roughness.displayMinimum = 0.;
    roughness.displayMaximum = 1.;
    spec.knobs.push_back(roughness);

    RepeatedKnobSpec remap;
    remap.type = Type::Parametric;
    remap.stem = kGeoMaskBuilderNoiseRemap;
    remap.label = tr("Remap").toStdString();
    remap.hint = tr("This layer's value for each noise value from 0 to 1.").toStdString();
    remap.configure = [](const KnobIPtr& knob, int /*block*/) {
        geoMaskSetupRamp(std::dynamic_pointer_cast<KnobParametric>(knob));
    };
    spec.knobs.push_back(remap);

    return spec;
}

void
GeoMaskBuilder::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    geoMaskDeclareGroup(&_group, this, page);
    _scale = geoOpsAddDoubleKnob(this, page, tr("Scale"), kGeoMaskBuilderParamScale,
                                 tr("The size of the noise features along each axis. Positions are divided by it."),
                                 3, 1., 0., 10.);
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kGeoMaskBuilderParamOffset,
                                  tr("Moves the noise, in scaled units: the noise is sampled at position / Scale - Offset."),
                                  3, 0., -10., 10.);

    geoOpsAddSeparator(this, page, "presetSeparator", tr("Presets"));
    KnobChoicePtr preset = AppManager::createKnob<KnobChoice>(this, tr("Preset").toStdString());
    preset->setName(kGeoMaskBuilderParamPreset);
    preset->setHintToolTip(tr("Replaces the noise layers with a saved set. Custom is any other set; editing a layer selects it.").toStdString());
    preset->setAnimationEnabled(false);
    preset->setEvaluateOnChange(false);
    preset->populateChoices({ ChoiceOption(kGeoMaskBuilderPresetCustom, tr("Custom").toStdString(), tr("The layers as set.").toStdString()) });
    preset->setDefaultValue(0);
    page->addKnob(preset);
    _preset = preset;

    KnobStringPtr presetName = geoOpsAddStringKnob(this, page, tr("Preset Name"), kGeoMaskBuilderParamPresetName,
                                                   tr("The name Save Preset stores the layers under. A built-in preset's name cannot be used."),
                                                   std::string());
    presetName->setAnimationEnabled(false);
    presetName->setEvaluateOnChange(false);
    _presetName = presetName;

    const auto button = [&](const QString& label, const char* name, const QString& hint, bool newLine) {
        KnobButtonPtr b = AppManager::createKnob<KnobButton>(this, label.toStdString());
        b->setName(name);
        b->setHintToolTip(hint.toStdString());
        b->setEvaluateOnChange(false);
        if (!newLine) {
            b->setAddNewLine(false);
        }
        page->addKnob(b);

        return b;
    };
    _savePreset = button(tr("Save Preset"), kGeoMaskBuilderParamSavePreset,
                         tr("Stores the layers, disabled ones included, as a user preset named Preset Name, replacing a user preset of that name. Animated values are stored as they are at the current frame."), false);
    _deletePreset = button(tr("Delete Preset"), kGeoMaskBuilderParamDeletePreset,
                           tr("Removes the selected user preset. Built-in presets cannot be deleted."), false);
    _reloadPresets = button(tr("Reload Presets"), kGeoMaskBuilderParamReloadPresets,
                            tr("Reads the user preset file again, for presets saved by another node or session."), true);

    _noises.create(this, page);
    _output.declare(this, page);

    reloadPresets();
    updateEnabled();
}

void
GeoMaskBuilder::updateEnabled()
{
    _output.updateEnabled();
}

std::string
GeoMaskBuilder::selectedPresetId() const
{
    const KnobChoicePtr preset = _preset.lock();

    return preset ? preset->getActiveEntry().id : std::string(kGeoMaskBuilderPresetCustom);
}

void
GeoMaskBuilder::selectPresetId(const std::string& id)
{
    const KnobChoicePtr preset = _preset.lock();
    if (!preset || (preset->getActiveEntry().id == id)) {
        return;
    }
    const bool was = _editingPreset;
    _editingPreset = true;
    const std::vector<ChoiceOption> entries = preset->getEntries_mt_safe();
    const auto it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& o) { return o.id == id; });
    preset->setValue(it == entries.end() ? 0 : (int)(it - entries.begin()));
    _editingPreset = was;
}

const GeoMaskPreset*
GeoMaskBuilder::findPreset(const std::string& id) const
{
    const std::vector<GeoMaskPreset>* list = nullptr;
    std::string name;
    if (startsWith(id, kBuiltinPrefix)) {
        list = &geoMaskBuiltinPresets();
        name = id.substr(std::string(kBuiltinPrefix).size());
    } else if (startsWith(id, kUserPrefix)) {
        list = &_userPresets;
        name = id.substr(std::string(kUserPrefix).size());
    } else {
        return nullptr;
    }
    const auto it = std::find_if(list->begin(), list->end(), [&name](const GeoMaskPreset& p) { return p.name == name; });

    return it == list->end() ? nullptr : &*it;
}

void
GeoMaskBuilder::reloadPresets()
{
    std::vector<GeoMaskPreset> user;
    std::string error;
    if (geoMaskReadUserPresets(geoMaskUserPresetPath(), &user, &error)) {
        if (_presetMessage == ePresetMessageRead) {
            clearPersistentMessage(false);
            _presetMessage = ePresetMessageNone;
        }
    } else {
        user.clear();
        setPersistentMessage(eMessageTypeWarning, tr("The user presets could not be read: %1").arg(QString::fromStdString(error)).toStdString());
        _presetMessage = ePresetMessageRead;
    }
    user.erase(std::remove_if(user.begin(), user.end(), [](const GeoMaskPreset& p) { return geoMaskIsBuiltinPreset(p.name); }), user.end());
    _userPresets = user;

    const KnobChoicePtr preset = _preset.lock();
    if (!preset) {
        return;
    }
    const std::string keep = selectedPresetId();
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption(kGeoMaskBuilderPresetCustom, tr("Custom").toStdString(), tr("The layers as set.").toStdString()));
    for (const GeoMaskPreset& p : geoMaskBuiltinPresets()) {
        options.push_back(ChoiceOption(kBuiltinPrefix + p.name, p.name, tr("A built-in preset.").toStdString()));
    }
    for (const GeoMaskPreset& p : _userPresets) {
        options.push_back(ChoiceOption(kUserPrefix + p.name, p.name, tr("A user preset.").toStdString()));
    }
    const bool was = _editingPreset;
    _editingPreset = true;
    preset->populateChoices(options);
    _editingPreset = was;
    selectPresetId(findPreset(keep) ? keep : std::string(kGeoMaskBuilderPresetCustom));
}

void
GeoMaskBuilder::applyLayers(const std::vector<GeoMaskPresetLayer>& layers)
{
    NativeKnobRepeat::State count;
    count.count = (int)layers.size();
    _noises.applyState(count);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const int block = (int)i + 1;
        const GeoMaskPresetLayer& layer = layers[i];
        if (const KnobBoolPtr k = _noises.getKnob<KnobBool>(block, kGeoMaskBuilderNoiseEnable)) {
            k->setValue(layer.enable);
        }
        if (const KnobChoicePtr k = _noises.getKnob<KnobChoice>(block, kGeoMaskBuilderNoiseType)) {
            k->setValue(layer.noiseType);
        }
        if (const KnobChoicePtr k = _noises.getKnob<KnobChoice>(block, kGeoMaskBuilderNoiseOperation)) {
            k->setValue(layer.operation);
        }
        if (const KnobDoublePtr k = _noises.getKnob<KnobDouble>(block, kGeoMaskBuilderNoiseScale)) {
            for (int c = 0; c < 3; ++c) {
                k->setValue(layer.scale[(std::size_t)c], ViewSpec::all(), c);
            }
        }
        if (const KnobDoublePtr k = _noises.getKnob<KnobDouble>(block, kGeoMaskBuilderNoiseRoughness)) {
            k->setValue(layer.roughness);
        }
        if (const KnobParametricPtr k = _noises.getKnob<KnobParametric>(block, kGeoMaskBuilderNoiseRemap)) {
            StatusEnum stat = k->deleteAllControlPoints(eValueChangedReasonPluginEdited, 0);
            for (std::size_t p = 0; p < layer.keys.size() && p < layer.values.size(); ++p) {
                stat = k->addControlPoint(eValueChangedReasonPluginEdited, 0, layer.keys[p], layer.values[p], eKeyframeTypeLinear);
            }
            Q_UNUSED(stat);
        }
    }
}

void
GeoMaskBuilder::applySelectedPreset()
{
    const std::string id = selectedPresetId();
    const GeoMaskPreset* preset = findPreset(id);
    if (!preset) {
        _lastPresetId = id;

        return;
    }
    const AppInstancePtr app = getApp();
    const UndoRecorderPtr recorder = app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
    const NativeKnobRepeat::State before = _noises.captureState();
    const std::vector<GeoMaskPresetLayer> layers = preset->layers;
    const std::string name = preset->name;
    {
        UndoSuppressGuard suppress(app);
        const bool was = _editingPreset;
        _editingPreset = true;
        applyLayers(layers);
        _editingPreset = was;
    }
    const NodePtr node = getNode();
    if (recorder && node) {
        UndoTouched touched;
        touched.nodes.push_back(node);
        recorder->record(std::make_shared<GeoMaskPresetCommand>(node, before, _lastPresetId, _noises.captureState(), id,
                                                                tr("Load Preset %1").arg(QString::fromStdString(name)).toStdString()),
                         touched);
    }
    _lastPresetId = id;
}

void
GeoMaskBuilder::restorePresetState(const NativeKnobRepeat::State& layers,
                                   const std::string& presetId)
{
    const bool was = _editingPreset;
    _editingPreset = true;
    _noises.applyState(layers);
    selectPresetId(presetId);
    _editingPreset = was;
    _lastPresetId = presetId;
}

void
GeoMaskBuilder::selectCustom()
{
    if (_editingPreset || _loading) {
        return;
    }
    const AppInstancePtr app = getApp();
    if (app && app->isReplayingUndo()) {
        return;
    }
    selectPresetId(kGeoMaskBuilderPresetCustom);
    _lastPresetId = kGeoMaskBuilderPresetCustom;
}

void
GeoMaskBuilder::savePreset()
{
    const KnobStringPtr nameKnob = _presetName.lock();
    const std::string name = nameKnob ? QString::fromStdString(nameKnob->getValue()).trimmed().toStdString() : std::string();
    if (name.empty()) {
        presetWarning(tr("Enter a Preset Name to save the layers under.").toStdString());

        return;
    }
    if (geoMaskIsBuiltinPreset(name)) {
        presetWarning(tr("%1 is a built-in preset and cannot be overwritten; choose another Preset Name.").arg(QString::fromStdString(name)).toStdString());

        return;
    }
    const QString path = geoMaskUserPresetPath();
    std::vector<GeoMaskPreset> user;
    std::string error;
    if (!geoMaskReadUserPresets(path, &user, &error)) {
        presetWarning(tr("The preset was not saved, so as not to overwrite a file that could not be read: %1").arg(QString::fromStdString(error)).toStdString());

        return;
    }
    GeoMaskPreset preset;
    preset.name = name;
    const double time = getCurrentTime();
    const ViewIdx view(0);
    const int count = _noises.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        GeoMaskPresetLayer layer;
        layer.enable = layerValue<KnobBool, bool>(_noises, block, kGeoMaskBuilderNoiseEnable, true, time, view);
        layer.noiseType = std::clamp(layerValue<KnobChoice, int>(_noises, block, kGeoMaskBuilderNoiseType, 0, time, view), 0, (int)eGeoMaskNoiseWorley);
        layer.operation = (int)geoMaskOperationFromIndex(layerValue<KnobChoice, int>(_noises, block, kGeoMaskBuilderNoiseOperation, 0, time, view));
        for (int c = 0; c < 3; ++c) {
            layer.scale[(std::size_t)c] = layerValue<KnobDouble, double>(_noises, block, kGeoMaskBuilderNoiseScale, 1., time, view, c);
        }
        layer.roughness = layerValue<KnobDouble, double>(_noises, block, kGeoMaskBuilderNoiseRoughness, 0.5, time, view);
        if (const KnobParametricPtr k = _noises.getKnob<KnobParametric>(block, kGeoMaskBuilderNoiseRemap)) {
            int n = 0;
            if (k->getNControlPoints(0, &n) == eStatusOK) {
                layer.keys.clear();
                layer.values.clear();
                for (int p = 0; p < n; ++p) {
                    double key = 0.;
                    double value = 0.;
                    if (k->getNthControlPoint(0, p, &key, &value) == eStatusOK) {
                        layer.keys.push_back(key);
                        layer.values.push_back(value);
                    }
                }
            }
            if (layer.keys.empty()) {
                layer.keys = { 0., 1. };
                layer.values = { 0., 1. };
            }
        }
        preset.layers.push_back(layer);
    }
    const auto it = std::find_if(user.begin(), user.end(), [&name](const GeoMaskPreset& p) { return p.name == name; });
    if (it != user.end()) {
        *it = preset;
    } else {
        user.push_back(preset);
    }
    if (!geoMaskWriteUserPresets(path, user, &error)) {
        presetWarning(tr("The preset could not be saved: %1").arg(QString::fromStdString(error)).toStdString());

        return;
    }
    clearPresetWarning();
    reloadPresets();
    selectPresetId(kUserPrefix + name);
    _lastPresetId = selectedPresetId();
}

void
GeoMaskBuilder::deletePreset()
{
    const std::string id = selectedPresetId();
    if (!startsWith(id, kUserPrefix)) {
        presetWarning(startsWith(id, kBuiltinPrefix) ? tr("Built-in presets cannot be deleted.").toStdString() : tr("Select a user preset to delete.").toStdString());

        return;
    }
    const std::string name = id.substr(std::string(kUserPrefix).size());
    const QString path = geoMaskUserPresetPath();
    std::vector<GeoMaskPreset> user;
    std::string error;
    if (!geoMaskReadUserPresets(path, &user, &error)) {
        presetWarning(tr("The preset was not deleted, so as not to overwrite a file that could not be read: %1").arg(QString::fromStdString(error)).toStdString());

        return;
    }
    user.erase(std::remove_if(user.begin(), user.end(), [&name](const GeoMaskPreset& p) { return p.name == name; }), user.end());
    if (!geoMaskWriteUserPresets(path, user, &error)) {
        presetWarning(tr("The preset could not be deleted: %1").arg(QString::fromStdString(error)).toStdString());

        return;
    }
    clearPresetWarning();
    selectPresetId(kGeoMaskBuilderPresetCustom);
    _lastPresetId = kGeoMaskBuilderPresetCustom;
    reloadPresets();
}

void
GeoMaskBuilder::presetWarning(const std::string& text)
{
    setPersistentMessage(eMessageTypeWarning, text);
    _presetMessage = ePresetMessageAction;
}

void
GeoMaskBuilder::clearPresetWarning()
{
    if (_presetMessage == ePresetMessageAction) {
        clearPersistentMessage(false);
        _presetMessage = ePresetMessageNone;
    }
}

void
GeoMaskBuilder::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _loading = true;
    _noises.onKnobsAboutToBeLoaded(serialization);
}

void
GeoMaskBuilder::onKnobsLoaded()
{
    _noises.onKnobsLoaded();
    _loading = false;
    _lastPresetId = selectedPresetId();
    updateEnabled();
}

bool
GeoMaskBuilder::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    if (_noises.onKnobChanged(k)) {
        selectCustom();

        return true;
    }
    if (_noises.blockOfKnob(k) > 0) {
        if (reason != eValueChangedReasonTimeChanged) {
            selectCustom();
        }

        return true;
    }
    const KnobStringPtr presetName = _presetName.lock();
    if (presetName && (k == presetName.get())) {
        clearPresetWarning();

        return true;
    }
    const KnobChoicePtr preset = _preset.lock();
    if (preset && (k == preset.get())) {
        clearPresetWarning();
        const AppInstancePtr app = getApp();
        if (!_editingPreset && !_loading && (reason != eValueChangedReasonTimeChanged) && !(app && app->isReplayingUndo())) {
            applySelectedPreset();
        }

        return true;
    }
    const auto is = [k](const KnobButtonWPtr& weak) {
        const KnobButtonPtr b = weak.lock();

        return b && (k == b.get());
    };
    if (is(_savePreset)) {
        savePreset();

        return true;
    }
    if (is(_deletePreset)) {
        deletePreset();

        return true;
    }
    if (is(_reloadPresets)) {
        reloadPresets();

        return true;
    }
    if (_output.isToggle(k)) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoMaskBuilderParams
GeoMaskBuilder::readParams(double time,
                           ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoMaskBuilderParams p;
    for (int c = 0; c < 3; ++c) {
        p.scale[(std::size_t)c] = valueAt<KnobDouble, double>(_scale, 1., time, view, c);
        p.offset[(std::size_t)c] = valueAt<KnobDouble, double>(_offset, 0., time, view, c);
    }
    const int count = _noises.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        GeoMaskBuilderLayer layer;
        layer.enable = layerValue<KnobBool, bool>(_noises, block, kGeoMaskBuilderNoiseEnable, true, time, view);
        layer.noiseType = (GeoMaskNoiseTypeEnum)std::clamp(layerValue<KnobChoice, int>(_noises, block, kGeoMaskBuilderNoiseType, 0, time, view), (int)eGeoMaskNoisePerlin, (int)eGeoMaskNoiseWorley);
        layer.operation = geoMaskOperationFromIndex(layerValue<KnobChoice, int>(_noises, block, kGeoMaskBuilderNoiseOperation, 0, time, view));
        for (int c = 0; c < 3; ++c) {
            layer.scale[(std::size_t)c] = layerValue<KnobDouble, double>(_noises, block, kGeoMaskBuilderNoiseScale, 1., time, view, c);
        }
        layer.roughness = layerValue<KnobDouble, double>(_noises, block, kGeoMaskBuilderNoiseRoughness, 0.5, time, view);
        layer.remap = geoMaskRampOf(_noises.getKnob<KnobParametric>(block, kGeoMaskBuilderNoiseRemap));
        p.layers.push_back(std::move(layer));
    }

    return p;
}

StatusEnum
GeoMaskBuilder::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoMaskBuilderParams params = readParams(args.time, args.view);
    const GeoMaskOutputParams output = _output.read(args.time, args.view);
    const double time = args.time;
    const ViewIdx view = args.view;

    return renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* error) {
        const GeoDetail& detail = builder.detail();
        GeoElementMask points;
        if (!geoMaskSelectPoints(_group, detail, time, view, &points, error)) {
            return eStatusFailed;
        }
        std::vector<double> values(detail.elementOffsetSize(eGeoAttribClassPoint), 0.);
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            const std::size_t o = (std::size_t)offset;
            if ((o < values.size()) && ((o >= points.size()) || points[o])) {
                values[o] = geoMaskBuilderValue(params, detail.pointPosition(offset));
            }
        });

        return geoMaskApply(builder, points, values, output, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

void
GeoMaskBuilder::setMaskDisplayActive(bool active)
{
    if (_display.setActive(active) && getApp()) {
        getApp()->renderAllViewers(true);
    }
}

bool
GeoMaskBuilder::isMaskDisplayActive() const
{
    return _display.isActive();
}

U64
GeoMaskBuilder::getViewerDisplayRevision() const
{
    return _display.revision();
}

GeoDetailConstPtr
GeoMaskBuilder::getViewerDisplayDetail(const GeoDetailConstPtr& output) const
{
    const KnobStringPtr attribute = _output.attributeKnob();

    return _display.displayDetail(output, attribute ? attribute->getValue() : std::string(kGeoMaskDefaultAttribute));
}

NATRON_NAMESPACE_EXIT
