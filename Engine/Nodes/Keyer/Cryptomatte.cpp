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

#include "Cryptomatte.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/UndoRecorder.h"

#ifdef NATRON_HAVE_GPU
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

using CryptomatteSupport::LayerSet;

namespace {
constexpr InputSpec kCryptomatteInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

constexpr NodeSpec kCryptomatteNodeSpec = {
    .id = PLUGINID_NATRON_CRYPTOMATTE,
    .label = "Cryptomatte",
    .description = "Keys objects out of the Cryptomatte ID layers of the Source.\n"
                   "The objects are listed in Matte List by manifest name, by wildcard pattern over the manifest names, "
                   "or by ID as <0x...>. The matte is the sum of the coverages of a pixel's ranks whose ID is listed, "
                   "written to the Output Channel; the other channels are the Source's unless Matte Only or Preview Mode is on.",
    .grouping = PLUGIN_GROUP_KEYER,
    .majorVersion = PLUGIN_MAJOR_NATRON_CRYPTOMATTE,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/Cryptomatte.png",
    .inputs = kCryptomatteInputs,
};

constexpr ImagePipelineSpec kCryptomattePipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
    .layers = LayerPolicy::color(true, true, true, true),
    .op = OpKind::Custom,
};

enum OutputChannelEnum {
    eOutputChannelRed = 0,
    eOutputChannelGreen,
    eOutputChannelBlue,
    eOutputChannelAlpha
};

// The parameter block the kernel loads: its header, then the selected IDs, sorted, from uint
// index kCryptomatteGpuIdBase on.
struct CryptomatteGpuView {
    uint32_t offset = 0;
    uint32_t stride = 0;
    int32_t x1 = 0;
    int32_t y1 = 0;
    int32_t x2 = 0;
    int32_t y2 = 0;
    uint32_t comps = 0;
};

struct CryptomatteGpuParams {
    uint32_t flags = 0;
    uint32_t outputChannel = 0;
    uint32_t idCount = 0;
    uint32_t pad = 0;
    CryptomatteGpuView ranks[kCryptomatteGpuMaxRankLayers];
};

static_assert(sizeof(CryptomatteGpuView) == 7 * sizeof(uint32_t), "mirrors CmView in cryptomatte_keyer.slang");
static_assert(sizeof(CryptomatteGpuParams) == 32 * sizeof(uint32_t), "mirrors the parameter header of cryptomatte_keyer.slang");

const uint32_t kCryptomatteGpuIdBase = 32;
const uint32_t kCryptomatteGpuPreview = 1;
const uint32_t kCryptomatteGpuMatteOnly = 2;
const uint32_t kCryptomatteGpuPassThrough = 4;
const std::size_t kCryptomatteGpuMaxParamBytes = 65536;
// Covers the frames and views render threads key at once; each entry holds its metadata alive,
// manifests included, so the memo stays small.
const std::size_t kSetsMemoSize = 8;

bool
isPattern(const std::string& entry)
{
    return entry.find_first_of("*?") != std::string::npos;
}

std::string
trimmed(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();

    while ((begin < end) && std::isspace((unsigned char)text[begin])) {
        ++begin;
    }
    while ((end > begin) && std::isspace((unsigned char)text[end - 1])) {
        --end;
    }

    return text.substr(begin, end - begin);
}

// Whether layerID is a rank layer of the set named name: the name and two digits.
bool
rankNumberOf(const std::string& layerID,
             const std::string& name,
             int* number)
{
    if ((layerID.size() != name.size() + 2) || (layerID.compare(0, name.size(), name) != 0)) {
        return false;
    }
    const char tens = layerID[name.size()];
    const char units = layerID[name.size() + 1];
    if (!std::isdigit((unsigned char)tens) || !std::isdigit((unsigned char)units)) {
        return false;
    }
    *number = (tens - '0') * 10 + (units - '0');

    return true;
}

struct LockedRank {
    ImagePtr image;
    std::shared_ptr<Image::ReadAccess> access;
    RectI bounds;
    int comps = 0;
};

#ifdef NATRON_HAVE_GPU
bool
gpuFloatIndex(const GpuImageView& v,
              uint32_t* index)
{
    const uint64_t base = v.byteOffset / sizeof(float);
    const uint64_t rows = (uint64_t)std::max(0, v.bounds.height());

    if (base + rows * (uint64_t)v.rowStrideFloats > UINT32_MAX) {
        return false;
    }
    *index = (uint32_t)base;

    return true;
}

// A view without a buffer packs as empty bounds, which the kernel never reads.
bool
packGpuView(const GpuImageView& v,
            CryptomatteGpuView* out)
{
    *out = CryptomatteGpuView();
    if (!v.buffer || v.bounds.isNull()) {
        return true;
    }
    if (!gpuFloatIndex(v, &out->offset)) {
        return false;
    }
    out->stride = (uint32_t)v.rowStrideFloats;
    out->x1 = v.bounds.x1;
    out->y1 = v.bounds.y1;
    out->x2 = v.bounds.x2;
    out->y2 = v.bounds.y2;
    out->comps = (uint32_t)v.nComps;

    return true;
}
#endif // NATRON_HAVE_GPU
} // anonymous namespace

struct Cryptomatte::Resolved {
    bool hasSource = false;
    std::shared_ptr<const std::vector<LayerSet>> sets;
    const LayerSet* set = nullptr;
    std::vector<ImageLayerDesc> rankLayers;
    std::vector<std::uint32_t> ids;
    std::string error;
    std::string warning;
    bool matteOnly = false;
    bool previewMode = false;
    int outputChannel = eOutputChannelAlpha;
};

Cryptomatte::Cryptomatte(NodePtr node)
    : StagedImageEffect(node)
    , _layer()
    , _matteList()
    , _pick()
    , _remove()
    , _matteOnly()
    , _singleSelection()
    , _outputChannel()
    , _previewMode()
    , _setsMutex()
    , _setsMemo()
    , _messageMutex()
    , _postedMessage()
    , _picker(new DeepReadWorker)
    , _pickSerial(0)
    , _shownPickSerial(0)
{
    // IDs cannot be filtered: a downscaled rank would hold averages of IDs, which name nothing.
    setSupportsRenderScaleMaybe(eSupportsNo);
}

Cryptomatte::~Cryptomatte()
{
    _picker->shutdown();
}

const NodeSpec*
Cryptomatte::nodeSpec() const
{
    return staticNodeSpec<kCryptomatteNodeSpec>();
}

const ImagePipelineSpec&
Cryptomatte::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kCryptomattePipeline, kCryptomatteNodeSpec>();
}

std::string
Cryptomatte::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kCryptomatteInputSource:
        return tr("The image with the Cryptomatte layers and their metadata.").toStdString();
    case kCryptomatteInputMask:
        return tr("Limits the matte: outside the mask the output is the Source.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
Cryptomatte::addAcceptedComponents(int inputNb,
                                   std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
}

void
Cryptomatte::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    KnobChoicePtr layer = createKnob<KnobChoice>(tr("Layer").toStdString());
    layer->setName(kCryptomatteParamLayer);
    layer->setHintToolTip(tr("The Cryptomatte layer set to key from, one of those the Source's metadata describes.").toStdString());
    layer->setAnimationEnabled(false);
    page->addKnob(layer);
    _layer = layer;

    KnobStringPtr matteList = createKnob<KnobString>(tr("Matte List").toStdString());
    matteList->setName(kCryptomatteParamMatteList);
    matteList->setHintToolTip(tr("The objects to key, separated by commas: manifest names, patterns over the manifest names where * "
                                 "stands for any run of characters and ? for one character, or IDs written <0x...>. "
                                 "IDs key even when the layer set has no manifest.")
                                  .toStdString());
    matteList->setAnimationEnabled(false);
    page->addKnob(matteList);
    _matteList = matteList;

    const auto makePicker = [&](const char* name, const QString& label) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString(), 2);
        knob->setName(name);
        for (int d = 0; d < 2; ++d) {
            knob->setDefaultValue(0., d);
        }
        knob->disableSlider();
        knob->setPositionPicker(true);
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setHashExempt(true);
        page->addKnob(knob);

        return knob;
    };
    KnobDoublePtr pick = makePicker(kCryptomatteParamPick, tr("Pick"));
    pick->setHintToolTip(tr("Turn on the picker button and Ctrl+click an object in a viewer to add it to the Matte List. The object is "
                            "the one of highest coverage at that pixel in the selected layer set, whatever the viewer shows.")
                             .toStdString());
    _pick = pick;
    KnobDoublePtr remove = makePicker(kCryptomatteParamRemove, tr("Remove"));
    remove->setHintToolTip(tr("Turn on the picker button and Ctrl+click an object in a viewer to take it out of the Matte List. The "
                              "object is the one of highest coverage at that pixel in the selected layer set, whatever the viewer shows.")
                               .toStdString());
    _remove = remove;

    KnobBoolPtr matteOnly = createKnob<KnobBool>(tr("Matte Only").toStdString());
    matteOnly->setName(kCryptomatteParamMatteOnly);
    matteOnly->setHintToolTip(tr("Writes the matte to red, green and blue too, in place of the Source's colour.").toStdString());
    matteOnly->setDefaultValue(false);
    page->addKnob(matteOnly);
    _matteOnly = matteOnly;

    KnobBoolPtr single = createKnob<KnobBool>(tr("Single Selection").toStdString());
    single->setName(kCryptomatteParamSingleSelection);
    single->setHintToolTip(tr("A picked object replaces the Matte List instead of being added to it.").toStdString());
    single->setDefaultValue(false);
    single->setAnimationEnabled(false);
    page->addKnob(single);
    _singleSelection = single;

    KnobChoicePtr output = createKnob<KnobChoice>(tr("Output Channel").toStdString());
    output->setName(kCryptomatteParamOutputChannel);
    output->setHintToolTip(tr("The channel of the output the matte is written to.").toStdString());
    std::vector<ChoiceOption> channels;
    channels.push_back(ChoiceOption(kCryptomatteOutputChannelRed, tr("Red").toStdString(), std::string()));
    channels.push_back(ChoiceOption(kCryptomatteOutputChannelGreen, tr("Green").toStdString(), std::string()));
    channels.push_back(ChoiceOption(kCryptomatteOutputChannelBlue, tr("Blue").toStdString(), std::string()));
    channels.push_back(ChoiceOption(kCryptomatteOutputChannelAlpha, tr("Alpha").toStdString(), std::string()));
    output->populateChoices(channels);
    output->setDefaultValue((int)eOutputChannelAlpha);
    output->setAnimationEnabled(false);
    page->addKnob(output);
    _outputChannel = output;

    KnobBoolPtr preview = createKnob<KnobBool>(tr("Preview Mode").toStdString());
    preview->setName(kCryptomatteParamPreviewMode);
    preview->setHintToolTip(tr("Colours every object by its ID, blended by coverage, with the keyed objects highlighted in yellow. "
                               "The matte is still written to the Output Channel.")
                                .toStdString());
    preview->setDefaultValue(false);
    page->addKnob(preview);
    _previewMode = preview;

    addStageKnobs(page);
}

StatusEnum
Cryptomatte::getPreferredMetadataAt(double /*time*/,
                                    ViewIdx /*view*/,
                                    NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);

    return eStatusOK;
}

StatusEnum
Cryptomatte::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    EffectInstancePtr input = getInput(kCryptomatteInputSource);

    if (!input) {
        return eStatusReplyDefault;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) == eStatusFailed) ? eStatusFailed : eStatusOK;
}

bool
Cryptomatte::isOpIdentity(double /*time*/,
                          const RenderScale& /*scale*/,
                          const RectI& /*roi*/,
                          ViewIdx /*view*/)
{
    return false;
}

std::vector<std::string>
Cryptomatte::splitMatteList(const std::string& list)
{
    std::vector<std::string> entries;
    std::size_t start = 0;

    while (start <= list.size()) {
        std::size_t comma = list.find(',', start);
        if (comma == std::string::npos) {
            comma = list.size();
        }
        const std::string entry = trimmed(list.substr(start, comma - start));
        if (!entry.empty()) {
            entries.push_back(entry);
        }
        start = comma + 1;
    }

    return entries;
}

std::vector<std::uint32_t>
Cryptomatte::resolveMatteList(const std::string& list,
                              const LayerSet* set)
{
    std::vector<std::uint32_t> ids;

    for (const std::string& entry : splitMatteList(list)) {
        std::uint32_t id = 0;
        if (CryptomatteSupport::parseHashEntry(entry, &id)) {
            ids.push_back(id);
            continue;
        }
        if (!set) {
            continue;
        }
        if (isPattern(entry)) {
            for (const std::string& name : set->match(entry)) {
                if (set->hashOf(name, &id)) {
                    ids.push_back(id);
                }
            }
        } else if (set->hashOf(entry, &id)) {
            ids.push_back(id);
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    return ids;
}

std::string
Cryptomatte::editMatteList(const std::string& list,
                           const LayerSet* set,
                           std::uint32_t id,
                           bool remove,
                           bool single)
{
    if (id == 0) {
        return list;
    }
    std::vector<std::string> entries = splitMatteList(list);
    // A pattern is left alone: taking one object out of it would need the pattern rewritten.
    const auto names = [&](const std::string& entry) {
        std::uint32_t named = 0;
        if (CryptomatteSupport::parseHashEntry(entry, &named)) {
            return named == id;
        }

        return !isPattern(entry) && set && set->hashOf(entry, &named) && (named == id);
    };

    if (remove) {
        entries.erase(std::remove_if(entries.begin(), entries.end(), names), entries.end());
    } else {
        std::string entry;
        if (!set || !set->nameOf(id, &entry)) {
            entry = CryptomatteSupport::formatHashEntry(id);
        }
        if (single) {
            entries.assign(1, entry);
        } else if (std::none_of(entries.begin(), entries.end(), names)) {
            entries.push_back(entry);
        }
    }

    std::string result;
    for (const std::string& entry : entries) {
        if (!result.empty()) {
            result += ", ";
        }
        result += entry;
    }

    return result;
}

float
Cryptomatte::previewComponent(std::uint32_t id,
                              float scale)
{
    const std::uint32_t exponent = (id >> 23) & 0xFFu;

    if ((exponent == 0u) || (exponent == 0xFFu)) {
        return 0.f;
    }
    // The mantissa in [0.5, 1) that frexp() gives, built from the bits so the GPU gets the same.
    const float mantissa = std::bit_cast<float>((id & 0x007FFFFFu) | 0x3F000000u);
    const float x = mantissa * scale;

    return x - 0.25f * std::floor(x * 4.f);
}

std::shared_ptr<const std::vector<LayerSet>>
Cryptomatte::layerSetsAt(double time,
                         ViewIdx view) const
{
    const ImageMetadata metadata = getSourceMetadata(time, view);
    {
        std::lock_guard<std::mutex> lock(_setsMutex);
        for (std::size_t i = 0; i < _setsMemo.size(); ++i) {
            const std::vector<ImageMetadata>& storages = _setsMemo[i].storages;
            if (std::any_of(storages.begin(), storages.end(), [&metadata](const ImageMetadata& seen) { return seen.sharesStorageWith(metadata); })) {
                std::rotate(_setsMemo.begin(), _setsMemo.begin() + i, _setsMemo.begin() + i + 1);

                return _setsMemo.front().sets;
            }
        }
    }

    // Outside the lock: hashing, statting sidecars and parsing would otherwise serialise every
    // render thread.
    const U64 hash = metadata.hash();
    std::shared_ptr<const std::vector<LayerSet>> sets;
    {
        std::lock_guard<std::mutex> lock(_setsMutex);
        for (const SetsMemo& memo : _setsMemo) {
            if (memo.hash == hash) {
                sets = memo.sets;
                break;
            }
        }
    }
    if (!sets || !CryptomatteSupport::sidecarsCurrent(*sets)) {
        sets = std::make_shared<const std::vector<LayerSet>>(CryptomatteSupport::layerSetsOf(metadata));
    }

    std::lock_guard<std::mutex> lock(_setsMutex);
    std::vector<SetsMemo>::iterator found = std::find_if(_setsMemo.begin(), _setsMemo.end(), [hash](const SetsMemo& memo) { return memo.hash == hash; });
    if (found == _setsMemo.end()) {
        SetsMemo memo;
        memo.hash = hash;
        found = _setsMemo.insert(_setsMemo.begin(), std::move(memo));
    } else {
        std::rotate(_setsMemo.begin(), found, found + 1);
        found = _setsMemo.begin();
    }
    if (found->sets != sets) {
        // Parsed afresh: the storages seen with the stale sets would serve them unchecked.
        found->sets = sets;
        found->storages.clear();
    }
    std::vector<ImageMetadata>& storages = found->storages;
    if (std::none_of(storages.begin(), storages.end(), [&metadata](const ImageMetadata& seen) { return seen.sharesStorageWith(metadata); })) {
        storages.insert(storages.begin(), metadata);
    }
    if (storages.size() > kSetsMemoSize) {
        storages.resize(kSetsMemoSize);
    }
    if (_setsMemo.size() > kSetsMemoSize) {
        _setsMemo.resize(kSetsMemoSize);
    }

    return sets;
}

void
Cryptomatte::resolve(double time,
                     ViewIdx view,
                     Resolved* resolved) const
{
    *resolved = Resolved();

    if (KnobBoolPtr knob = _matteOnly.lock()) {
        resolved->matteOnly = knob->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr knob = _previewMode.lock()) {
        resolved->previewMode = knob->getValueAtTime(time, 0, view);
    }
    if (KnobChoicePtr knob = _outputChannel.lock()) {
        resolved->outputChannel = std::clamp(knob->getValue(), (int)eOutputChannelRed, (int)eOutputChannelAlpha);
    }
    if (!getInput(kCryptomatteInputSource)) {
        return;
    }
    resolved->hasSource = true;
    resolved->sets = layerSetsAt(time, view);
    const std::vector<LayerSet>& sets = *resolved->sets;
    if (sets.empty()) {
        resolved->error = tr("No Cryptomatte layers found in the Source's metadata.").toStdString();

        return;
    }

    KnobChoicePtr layerKnob = _layer.lock();
    const std::string chosen = layerKnob ? layerKnob->getActiveEntry().id : std::string();
    for (const LayerSet& set : sets) {
        if (set.name == chosen) {
            resolved->set = &set;
            break;
        }
    }
    if (!resolved->set) {
        if (!chosen.empty()) {
            resolved->error = tr("The Source has no Cryptomatte layer set named %1.").arg(QString::fromStdString(chosen)).toStdString();

            return;
        }
        resolved->set = &sets.front();
    }
    const LayerSet& set = *resolved->set;
    if (!set.isSupported()) {
        resolved->error = tr("The Cryptomatte layer set %1 uses the hash \"%2\" with the conversion \"%3\"; only MurmurHash3_32 with uint32_to_float32 is supported.")
                              .arg(QString::fromStdString(set.name), QString::fromStdString(set.hash), QString::fromStdString(set.conversion))
                              .toStdString();

        return;
    }

    std::list<ImageLayerDesc> present;
    // Listing the layers only reads the Source's layers.
    const_cast<Cryptomatte*>(this)->getPresentLayers(time, view, kCryptomatteInputSource, &present);
    std::vector<std::pair<int, ImageLayerDesc>> ranks;
    for (const ImageLayerDesc& layer : present) {
        int number = 0;
        if (!layer.isColorLayer() && (layer.getNumComponents() >= 2) && rankNumberOf(layer.getLayerID(), set.name, &number)) {
            ranks.push_back(std::make_pair(number, layer));
        }
    }
    std::sort(ranks.begin(), ranks.end(), [](const std::pair<int, ImageLayerDesc>& a, const std::pair<int, ImageLayerDesc>& b) { return a.first < b.first; });
    for (const std::pair<int, ImageLayerDesc>& rank : ranks) {
        resolved->rankLayers.push_back(rank.second);
    }
    if (resolved->rankLayers.empty()) {
        resolved->error = tr("The Source has no %1 layers: its metadata describes the layer set, but its layers %100, %101 and on are missing.")
                              .arg(QString::fromStdString(set.name))
                              .toStdString();

        return;
    }

    if (!set.manifestError.empty()) {
        resolved->warning = tr("Name matching is unavailable for %1: %2. Entries written <0x...> still key.")
                                .arg(QString::fromStdString(set.name), QString::fromStdString(set.manifestError))
                                .toStdString();
    }
    KnobStringPtr listKnob = _matteList.lock();
    const std::string list = listKnob ? listKnob->getValueAtTime(time, 0, view) : std::string();
    resolved->ids = resolveMatteList(list, &set);
} // Cryptomatte::resolve

void
Cryptomatte::postMessage(MessageTypeEnum type,
                         const std::string& text)
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    std::string previous;
    {
        std::lock_guard<std::mutex> lock(_messageMutex);
        previous = _postedMessage;
        _postedMessage = text;
    }
    // Compared with what the node shows, not only with what was posted: a render may have
    // cleared the node's message since.
    QString current;
    int currentType = 0;
    node->getPersistentMessage(&current, &currentType, false);
    if (!text.empty()) {
        if ((current != QString::fromStdString(text)) || (currentType != (int)type)) {
            node->setPersistentMessage(type, text);
        }

        return;
    }
    // Only our own message is taken back: anything posted since has replaced it.
    if (!previous.empty() && (current == QString::fromStdString(previous))) {
        node->clearPersistentMessage(false);
    }
}

void
Cryptomatte::refreshLayers()
{
    KnobChoicePtr layerKnob = _layer.lock();

    if (!layerKnob) {
        return;
    }
    const double time = getCurrentTime();
    if (!getInput(kCryptomatteInputSource)) {
        // Knobs load before inputs connect: an empty menu then would lose the saved choice.
        postMessage(eMessageTypeWarning, std::string());

        return;
    }
    const std::shared_ptr<const std::vector<LayerSet>> sets = layerSetsAt(time, ViewIdx(0));
    std::vector<ChoiceOption> options;
    for (const LayerSet& set : *sets) {
        options.push_back(ChoiceOption(set.name, set.name, std::string()));
    }
    const std::vector<ChoiceOption> current = layerKnob->getEntries_mt_safe();
    const bool same = std::equal(current.begin(), current.end(), options.begin(), options.end(),
                                 [](const ChoiceOption& a, const ChoiceOption& b) { return a.id == b.id; });
    if (!same) {
        // Pins the chosen name first, so the new menu restores it by name, not by position.
        (void)layerKnob->getActiveEntry();
        layerKnob->populateChoices(options);
    }

    Resolved resolved;
    resolve(time, ViewIdx(0), &resolved);
    if (!resolved.error.empty()) {
        postMessage(eMessageTypeError, resolved.error);
    } else {
        postMessage(eMessageTypeWarning, resolved.warning);
    }
}

void
Cryptomatte::applyPickedId(std::uint32_t id,
                           bool remove)
{
    Resolved resolved;

    resolve(getCurrentTime(), ViewIdx(0), &resolved);
    applyPickedIdIn(resolved.set, id, remove);
}

void
Cryptomatte::applyPickedIdIn(const LayerSet* set,
                             std::uint32_t id,
                             bool remove)
{
    KnobStringPtr listKnob = _matteList.lock();

    if (!listKnob) {
        return;
    }
    KnobBoolPtr singleKnob = _singleSelection.lock();
    const bool single = singleKnob && singleKnob->getValue();
    const std::string list = listKnob->getValue();
    const std::string edited = editMatteList(list, set, id, remove, single);
    if (edited != list) {
        recordKnobEdit(listKnob);
        (void)listKnob->setValue(edited);
    }
}

std::uint32_t
Cryptomatte::pickedRankId(const float* channels,
                          int nComps)
{
    std::uint32_t picked = 0;
    float best = 0.f;

    for (int c = 0; c + 1 < nComps; c += 2) {
        const std::uint32_t id = std::bit_cast<std::uint32_t>(channels[c]);
        const float coverage = channels[c + 1];
        if ((id != 0) && (coverage > best)) {
            picked = id;
            best = coverage;
        }
    }

    return picked;
}

bool
Cryptomatte::isPickPending() const
{
    return _shownPickSerial < _pickSerial;
}

bool
Cryptomatte::isPickChange(ValueChangedReasonEnum reason,
                          bool originatedFromMainThread) const
{
    if (!originatedFromMainThread) {
        return false;
    }
    if ((reason != eValueChangedReasonUserEdited) && (reason != eValueChangedReasonNatronGuiEdited) && (reason != eValueChangedReasonPluginEdited)) {
        return false;
    }
    AppInstancePtr app = getApp();
    if (!app) {
        return true;
    }
    const bool loading = app->getProject() && app->getProject()->isLoadingProject();
    UndoRecorderPtr recorder = app->getUndoRecorder();
    // An undo or redo restores the Matte List from its own record, so it must not pick again.
    const bool replaying = app->isReplayingUndo() || (recorder && recorder->isReplaying());

    return !loading && !replaying;
}

void
Cryptomatte::requestPick(double x,
                         double y,
                         double time,
                         bool remove)
{
    PickRequest request;

    request.serial = ++_pickSerial;
    request.x = x;
    request.y = y;
    request.time = time;
    request.view = ViewIdx(0);
    request.remove = remove;

    Resolved resolved;
    resolve(time, request.view, &resolved);
    if (!resolved.error.empty() || !resolved.set || resolved.rankLayers.empty()) {
        _picker->cancel(false);
        _shownPickSerial = request.serial;

        return;
    }
    request.setName = resolved.set->name;
    // The first rank layer holds ranks 0 and 1, the two of highest coverage.
    request.rankLayer = resolved.rankLayers.front();

    _picker->request(getNode(), [request](EffectInstance* effect, const AbortableRenderInfoPtr& abortInfo, DeepReadWorker::Delivery* deliver) {
        Cryptomatte* self = dynamic_cast<Cryptomatte*>(effect);
        if (!self) {
            return false;
        }
        std::uint32_t id = 0;
        const bool found = self->readPickedId(request, abortInfo, &id);
        if (abortInfo && abortInfo->isAborted()) {
            return false;
        }
        *deliver = [self, request, found, id]() {
            self->onPickRead(request, found, id);
        };

        return true;
    });
}

bool
Cryptomatte::readPickedId(const PickRequest& request,
                          const AbortableRenderInfoPtr& abortInfo,
                          std::uint32_t* id)
{
    if (!std::isfinite(request.x) || !std::isfinite(request.y)) {
        return false;
    }
    const EffectInstancePtr input = getInput(kCryptomatteInputSource);
    const EffectInstancePtr effective = input ? input->getNearestNonDisabled(request.time) : EffectInstancePtr();
    if (!effective) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effective->getRenderMetadata(request.time, request.view);
    double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    if (!(par > 0.)) {
        par = 1.;
    }
    const double px = std::floor(request.x / par);
    const double py = std::floor(request.y);
    if ((px < INT_MIN + 1.) || (px > INT_MAX - 1.) || (py < INT_MIN + 1.) || (py > INT_MAX - 1.)) {
        return false;
    }
    const RectI pixel((int)px, (int)py, (int)px + 1, (int)py + 1);
    RectI rendered;
    const ImagePtr image = renderNodeImage(effective->getNode(), request.time, request.view, 0, pixel, request.rankLayer, &rendered, abortInfo);
    if (!image || (abortInfo && abortInfo->isAborted())) {
        return false;
    }
    if ((image->getBitDepth() != eImageBitDepthFloat) || rendered.intersect(image->getBounds()).isNull()) {
        return false;
    }
    const int nComps = std::min((int)image->getComponentsCount(), 4);
    float channels[4] = { 0.f, 0.f, 0.f, 0.f };
    {
        Image::ReadAccess access(image.get());
        const float* values = reinterpret_cast<const float*>(access.pixelAt(pixel.x1, pixel.y1));
        if (!values) {
            return false;
        }
        std::copy(values, values + nComps, channels);
    }
    *id = pickedRankId(channels, nComps);

    return true;
} // Cryptomatte::readPickedId

void
Cryptomatte::onPickRead(const PickRequest& request,
                        bool found,
                        std::uint32_t id)
{
    if (request.serial != _pickSerial) {
        return;
    }
    _shownPickSerial = request.serial;
    if (!found || (id == 0)) {
        return;
    }
    // An ID names an object only within its own layer set.
    Resolved resolved;
    resolve(request.time, request.view, &resolved);
    if (!resolved.set || (resolved.set->name != request.setName)) {
        return;
    }
    UndoStepGuard step(getApp(), (request.remove ? tr("Remove") : tr("Pick")).toStdString());
    // Named through the manifest of the picked frame, which per-frame manifests can make differ
    // from the current frame's.
    applyPickedIdIn(resolved.set, id, request.remove);
}

void
Cryptomatte::quitBackgroundWork(bool blocking)
{
    StagedImageEffect::quitBackgroundWork(blocking);
    _picker->cancel(blocking);
    _shownPickSerial = _pickSerial;
}

bool
Cryptomatte::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec /*view*/,
                         double time,
                         bool originatedFromMainThread)
{
    KnobChoicePtr layerKnob = _layer.lock();

    if (layerKnob && (k == layerKnob.get())) {
        refreshLayers();

        return true;
    }
    KnobDoublePtr pick = _pick.lock();
    KnobDoublePtr remove = _remove.lock();
    const bool isPick = pick && (k == pick.get());
    const bool isRemove = remove && (k == remove.get());
    if (isPick || isRemove) {
        if (isPickChange(reason, originatedFromMainThread)) {
            const KnobDoublePtr& knob = isPick ? pick : remove;
            requestPick(knob->getValueAtTime(time, 0), knob->getValueAtTime(time, 1), time, isRemove);
        }

        return true;
    }

    return false;
}

void
Cryptomatte::onKnobsLoaded()
{
    refreshLayers();
}

void
Cryptomatte::onInputChanged(int inputNo)
{
    StagedImageEffect::onInputChanged(inputNo);
    refreshLayers();
}

void
Cryptomatte::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    StagedImageEffect::onCurrentFrameMetadataChanged(metadata);
    refreshLayers();
}

void
Cryptomatte::addInputLayersNeeded(double time,
                                  ViewIdx view,
                                  const std::list<ImageLayerDesc>& producedPlanes,
                                  EffectInstance::ComponentsNeededMap* comps)
{
    StagedImageEffect::addInputLayersNeeded(time, view, producedPlanes, comps);
    Resolved resolved;
    resolve(time, view, &resolved);
    std::list<ImageLayerDesc>& needed = (*comps)[kCryptomatteInputSource];
    for (const ImageLayerDesc& layer : resolved.rankLayers) {
        if (ImageLayerDesc::findEquivalentLayer(layer, needed.begin(), needed.end()) == needed.end()) {
            needed.push_back(layer);
        }
    }
}

StatusEnum
Cryptomatte::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    Resolved resolved;
    resolve(args.time, args.view, &resolved);
    if (!resolved.error.empty()) {
        postMessage(eMessageTypeError, resolved.error);

        return eStatusFailed;
    }
    postMessage(eMessageTypeWarning, resolved.warning);

    // The Source's region of definition: the GPU reads the rank layers cropped to it too.
    RectI sourceRect;
    EffectInstancePtr source = getInput(kCryptomatteInputSource);
    if (source) {
        const RenderScale inputScale = source->supportsRenderScale() ? args.mappedScale : RenderScale::identity;
        RectD rod;
        bool isProjectFormat = false;
        if (source->getRegionOfDefinition_public(source->getRenderHash(), args.time, inputScale, args.view, &rod, &isProjectFormat) == eStatusFailed) {
            return eStatusFailed;
        }
        sourceRect = rod.toPixelEnclosing(args.mappedScale, getRenderMetadata(args.time, args.view)->getPixelAspectRatio(kCryptomatteInputSource));
    }

    // Every rank layer is fetched before any is locked, and before runStagesCpu() fetches the
    // rest; the band threads only read through the locks taken here.
    std::vector<LockedRank> ranks(resolved.rankLayers.size());
    for (std::size_t i = 0; i < ranks.size(); ++i) {
        RectI roi;
        ranks[i].image = getImage(kCryptomatteInputSource, args.time, args.mappedScale, args.view, NULL, &resolved.rankLayers[i], false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        if (ranks[i].image && (ranks[i].image->getBitDepth() != eImageBitDepthFloat)) {
            return eStatusFailed;
        }
    }
    for (LockedRank& rank : ranks) {
        if (!rank.image) {
            continue;
        }
        rank.access = std::make_shared<Image::ReadAccess>(rank.image.get());
        rank.comps = (int)rank.image->getComponentsCount();
        rank.bounds = rank.image->getBounds().intersect(sourceRect);
    }

    const std::vector<std::uint32_t>& ids = resolved.ids;
    const bool preview = resolved.previewMode;
    const bool matteOnly = resolved.matteOnly;
    const int outputChannel = resolved.outputChannel;

    const auto keyRow = [&](const RowIO& io) {
        const int nComps = io.nComps;
        if (nComps != 4) {
            std::copy(io.src[0], io.src[0] + (std::size_t)io.width * nComps, io.dst);

            return;
        }
        for (int i = 0; i < io.width; ++i) {
            const int x = io.x0 + i;
            float matte = 0.f;
            float sumR = 0.f;
            float sumG = 0.f;
            float sumB = 0.f;
            for (const LockedRank& rank : ranks) {
                if (!rank.access || !rank.bounds.contains(x, io.y)) {
                    continue;
                }
                const float* pixel = reinterpret_cast<const float*>(rank.access->pixelAt(x, io.y));
                if (!pixel) {
                    continue;
                }
                const int pairs = std::min(2, rank.comps / 2);
                for (int p = 0; p < pairs; ++p) {
                    const std::uint32_t id = std::bit_cast<std::uint32_t>(pixel[2 * p]);
                    const float coverage = pixel[2 * p + 1];
                    if (std::binary_search(ids.begin(), ids.end(), id)) {
                        matte = matte + coverage;
                    }
                    if (preview) {
                        sumR = sumR + previewComponent(id, 1.f) * coverage;
                        sumG = sumG + previewComponent(id, 16.f) * coverage;
                        sumB = sumB + previewComponent(id, 64.f) * coverage;
                    }
                }
            }
            const float* src = io.src[0] + (std::size_t)i * 4;
            float* dst = io.dst + (std::size_t)i * 4;
            float out[4] = { src[0], src[1], src[2], src[3] };
            if (preview) {
                out[0] = matte + sumR;
                out[1] = matte + sumG;
                out[2] = sumB;
            } else if (matteOnly) {
                out[0] = matte;
                out[1] = matte;
                out[2] = matte;
            }
            out[outputChannel] = matte;
            for (int c = 0; c < 4; ++c) {
                dst[c] = out[c];
            }
        }
    };
    const auto copyRow = [](const RowIO& io) {
        std::copy(io.src[0], io.src[0] + (std::size_t)io.width * io.nComps, io.dst);
    };

    // The row cannot tell planes apart, so each plane runs on its own: the colour plane is keyed
    // and any other, a rank layer among them, is the Source's.
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        EffectInstance::RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(*it);
        const StatusEnum status = it->first.isColorLayer() ? runStagesCpu(*this, plan, planeArgs, StageRowFn(keyRow))
                                                           : runStagesCpu(*this, plan, planeArgs, StageRowFn(copyRow));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // Cryptomatte::renderOp

bool
Cryptomatte::canRenderOpOnGpu(const GpuQuery& query) const
{
    Resolved resolved;

    return resolveForGpu(query, &resolved);
}

bool
Cryptomatte::resolveForGpu(const GpuQuery& query,
                           Resolved* resolved) const
{
#ifdef NATRON_HAVE_GPU
    if ((query.bitDepth != eImageBitDepthFloat) || !canRunStagesGpu(resolveGpuPlan(query), query)) {
        return false;
    }
    if (!query.plane.isColorLayer()) {
        return true;
    }
    if (query.nComps != 4) {
        return false;
    }
    resolve(query.time, query.view, resolved);
    if (!resolved->error.empty() || (resolved->rankLayers.size() > kCryptomatteGpuMaxRankLayers)) {
        return false;
    }

    return sizeof(CryptomatteGpuParams) + resolved->ids.size() * sizeof(uint32_t) <= kCryptomatteGpuMaxParamBytes;
#else
    Q_UNUSED(query);
    Q_UNUSED(resolved);

    return false;
#endif
}

bool
Cryptomatte::getOpGpuInputLayer(int inputNb,
                                const ImageLayerDesc& plane,
                                double time,
                                ViewIdx view,
                                ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

bool
Cryptomatte::getGpuExtraInputLayers(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    std::vector<ImageLayerDesc>* layers) const
{
    if (!StagedImageEffect::getGpuExtraInputLayers(inputNb, plane, time, view, layers)) {
        return false;
    }
    if ((inputNb != kCryptomatteInputSource) || !plane.isColorLayer()) {
        return true;
    }
    Resolved resolved;
    resolve(time, view, &resolved);
    for (const ImageLayerDesc& layer : resolved.rankLayers) {
        if ((layer != plane) && (std::find(layers->begin(), layers->end(), layer) == layers->end())) {
            layers->push_back(layer);
        }
    }

    return true;
}

StatusEnum
Cryptomatte::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    Resolved resolved;
    if (!resolveForGpu(query, &resolved)) {
        return eStatusFailed;
    }

    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
    }

    CryptomatteGpuParams params;
    GpuImageView views[kCryptomatteGpuMaxRankLayers];
    std::vector<std::uint32_t> ids;
    if (query.plane.isColorLayer()) {
        ids = resolved.ids;
        params.flags = (resolved.previewMode ? kCryptomatteGpuPreview : 0u) | (resolved.matteOnly ? kCryptomatteGpuMatteOnly : 0u);
        params.outputChannel = (uint32_t)resolved.outputChannel;
        params.idCount = (uint32_t)ids.size();
        for (std::size_t i = 0; i < resolved.rankLayers.size(); ++i) {
            if (kCryptomatteInputSource >= (int)args.inputs.size()) {
                break;
            }
            // Cropped to the Source's region of definition, as renderOp() reads the ranks.
            GpuRenderArgs one = args;
            bool found = false;
            for (const GpuLayerInput& input : args.layerInputs) {
                if ((input.inputNb == kCryptomatteInputSource) && (input.layer == resolved.rankLayers[i])) {
                    one.inputs[kCryptomatteInputSource] = input.view;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return eStatusFailed;
            }
            if (!stageGpuInputView(*this, one, kCryptomatteInputSource, &views[i]) || !packGpuView(views[i], &params.ranks[i])) {
                return eStatusFailed;
            }
        }
    } else {
        params.flags = kCryptomatteGpuPassThrough;
    }

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::cryptomatte_keyer_wrapped;
    op.params.resize(sizeof(CryptomatteGpuParams) + ids.size() * sizeof(uint32_t));
    std::memcpy(op.params.data(), &params, sizeof(CryptomatteGpuParams));
    if (!ids.empty()) {
        std::memcpy(op.params.data() + sizeof(CryptomatteGpuParams), ids.data(), ids.size() * sizeof(uint32_t));
    }

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(views, kCryptomatteGpuMaxRankLayers));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // Cryptomatte::renderOpGpu

NATRON_NAMESPACE_EXIT
