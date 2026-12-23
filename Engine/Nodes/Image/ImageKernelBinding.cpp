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

#include "ImageKernelBinding.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <utility>

#include "Engine/Nodes/Image/EdgeSample.h"

NATRON_NAMESPACE_ENTER

namespace {

using B = KernelBaseType;
using Resampler::SourceImage;

const std::map<std::string_view, std::pair<ImageKernelBuiltin, B>>&
builtinTable()
{
    static const std::map<std::string_view, std::pair<ImageKernelBuiltin, B>> table = {
        { "P", { ImageKernelBuiltin::eP, B::eVector } },
        { "ix", { ImageKernelBuiltin::eIx, B::eInt } },
        { "iy", { ImageKernelBuiltin::eIy, B::eInt } },
        { "res", { ImageKernelBuiltin::eRes, B::eVector2 } },
        { "Frame", { ImageKernelBuiltin::eFrame, B::eFloat } },
        { "Time", { ImageKernelBuiltin::eTime, B::eFloat } },
    };
    return table;
}

enum class Fn : std::uint8_t {
    eSample,
    eParameter,
};

struct FnEntry {
    KernelFunctionSignature signature;
    Fn fn;
    // The parameters holding sample()'s layer and filter, -1 when the call leaves them out.
    int layer = -1;
    int filter = -1;
};

std::vector<FnEntry>
buildFunctionTable()
{
    std::vector<FnEntry> table;
    const auto add = [&](const char* name, Fn fn, KernelType result, std::vector<KernelParameter> params, int layer = -1, int filter = -1) {
        FnEntry e;
        e.signature.name = name;
        e.signature.result = result;
        e.signature.params = std::move(params);
        // Ids must be unique per signature: the front end merges calls whose id, name and result match.
        e.signature.id = std::int32_t(table.size());
        e.fn = fn;
        e.layer = layer;
        e.filter = filter;
        table.push_back(std::move(e));
    };
    const KernelType f(B::eFloat);
    const KernelType v4(B::eVector4);
    const KernelParameter input { KernelType(B::eInt), true };
    const KernelParameter text { KernelType(B::eString), true };
    const KernelParameter position { KernelType(B::eVector), false };

    add("sample", Fn::eSample, v4, { input, position });
    add("sample", Fn::eSample, v4, { input, position, text }, -1, 2);
    add("sample", Fn::eSample, v4, { input, text, position }, 1);
    add("sample", Fn::eSample, v4, { input, text, position, text }, 1, 3);
    add("ch", Fn::eParameter, f, { text });
    add("chf", Fn::eParameter, f, { text });
    add("chi", Fn::eParameter, KernelType(B::eInt), { text });
    add("chv", Fn::eParameter, KernelType(B::eVector), { text });
    add("chs", Fn::eParameter, KernelType(B::eString), { text });
    add("chramp", Fn::eParameter, f, { text, KernelParameter { f, false } });
    return table;
}

const std::vector<FnEntry>&
functionTable()
{
    static const std::vector<FnEntry> table = buildFunctionTable();
    return table;
}

const FnEntry*
findFunction(const KernelFunctionSignature& signature)
{
    const std::vector<FnEntry>& table = functionTable();
    if (signature.id < 0 || std::size_t(signature.id) >= table.size()) {
        return nullptr;
    }
    const FnEntry& entry = table[std::size_t(signature.id)];
    return entry.signature.name == signature.name ? &entry : nullptr;
}

std::string
displayName(const std::string& name, std::int32_t input)
{
    return input == 0 ? "@" + name : "@opinput" + std::to_string(input) + "_" + name;
}

std::string
inputError(std::int64_t input, std::size_t count)
{
    if (input >= 0 && std::size_t(input) < count) {
        return std::string();
    }
    return "there is no input " + std::to_string(input) + "; the last one is " + std::to_string(std::int64_t(count) - 1);
}

// A name for a run of the colour bits R 0, G 1, B 2, A 3.
struct ColorName {
    const char* name;
    int firstBit;
    int components;
};

const ColorName*
findColorName(std::string_view name)
{
    static const ColorName table[] = {
        { kNatronColorViewRGBA, 0, 4 },
        { kNatronColorViewRGB, 0, 3 },
        { "Cd", 0, 3 },
        { kNatronColorViewAlpha, 3, 1 },
        { kNatronColorViewXY, 0, 2 },
    };
    for (const ColorName& c : table) {
        if (name == c.name) {
            return &c;
        }
    }
    return nullptr;
}

std::array<int, 4>
colorChannels(const ColorName& name, int storageComponents)
{
    const std::string& view = ImageLayerDesc::colorViewForNComps(storageComponents).getLayerID();
    std::array<int, 4> channels { -1, -1, -1, -1 };
    for (int c = 0; c < name.components; ++c) {
        channels[std::size_t(c)] = ImageLayerDesc::colorViewChannelIndex(view, name.firstBit + c);
    }
    return channels;
}

// layer as an identifier: a character of several UTF-8 bytes counts as one.
std::string
identifierName(const std::string& layer)
{
    std::string out;
    for (const char ch : layer) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if ((c & 0xC0) == 0x80) {
            continue;
        }
        const bool valid = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        out += valid ? ch : '_';
    }
    return out;
}

B
typeForComponents(int components)
{
    switch (components) {
    case 1:
        return B::eFloat;
    case 2:
        return B::eVector2;
    case 3:
        return B::eVector;
    case 4:
        return B::eVector4;
    default:
        return B::eVoid;
    }
}

std::optional<Resampler::FilterEnum>
findFilter(const std::string& id)
{
    const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
    for (std::size_t i = 0; i < filters.size(); ++i) {
        if (id == filters[i].id) {
            return Resampler::FilterEnum(i);
        }
    }
    return std::nullopt;
}

const SourceImage*
sourceImage(const ImageKernelSource& source, std::int32_t layer)
{
    if (layer < 0 || std::size_t(layer) >= source.images.size()) {
        return nullptr;
    }
    const SourceImage& image = source.images[std::size_t(layer)];
    return image.isValid() ? &image : nullptr;
}

// One channel of a layer as the run reads it; no image reads as zero.
struct ChannelReader {
    const SourceImage* image = nullptr;
    int channel = -1;
    EdgeMode edgeMode = EdgeMode::Black;

    void readRow(int x, int y, int count, float* out) const
    {
        int row = 0;
        if (!image || channel < 0 || !EdgeSample::coord(y, image->bounds.y1, image->bounds.y2, edgeMode, &row)) {
            std::fill(out, out + count, 0.f);
            return;
        }
        const RectI& b = image->bounds;
        const std::ptrdiff_t step = image->nComps;
        const float* first = image->pixel(b.x1, row) + channel;
        const float* last = first + std::ptrdiff_t(b.width() - 1) * step;
        const bool stretch = edgeMode == EdgeMode::Stretch;
        const int from = std::clamp(b.x1 - x, 0, count);
        const int to = std::clamp(b.x2 - x, from, count);
        std::fill(out, out + from, stretch ? *first : 0.f);
        for (int i = from; i < to; ++i) {
            out[i] = first[std::ptrdiff_t(x + i - b.x1) * step];
        }
        std::fill(out + to, out + count, stretch ? *last : 0.f);
    }
};

struct Slot {
    const KernelProgramBinding* binding = nullptr;
    bool builtin = false;
    ImageKernelBuiltin builtinId = ImageKernelBuiltin::eP;
    std::array<ChannelReader, 4> readers;
};

struct Store {
    std::int32_t reg = 0;
    std::size_t target = 0;
    int channel = 0;
};

struct Copy {
    ChannelReader reader;
    std::size_t target = 0;
    int channel = 0;
};

struct CallSite {
    const GeoKernelParameter* parameter = nullptr;
    bool sample = false;
    const SourceImage* image = nullptr;
    std::array<int, 4> channels { -1, -1, -1, -1 };
    EdgeMode edgeMode = EdgeMode::Black;
    Resampler::FilterSpec filter;
    std::size_t position = 0;
};

class ImageRun;

class ImageWorker : public KernelRunWorker {
public:
    explicit ImageWorker(const ImageRun& run);

    std::size_t beginItem(std::size_t item) override;
    void gather(std::size_t first, int laneCount, KernelRegisters& registers) override;
    void scatter(std::size_t first, int laneCount, const KernelRegisters& registers) override;
    void endItem(std::size_t /*item*/) override { }
    void call(const KernelCall& call) override;

private:
    void gatherBuiltin(const Slot& slot, int laneCount, KernelRegisters& registers) const;
    void sample(const KernelCall& call, const CallSite& site) const;

    const ImageRun& _run;
    int _x = 0;
    int _y = 0;
};

class ImageRun : public KernelRunContext {
public:
    ImageRun(const KernelProgram& program,
             std::span<const ImageKernelLayout> layouts,
             std::span<const ImageKernelSource> sources,
             std::span<const ImageKernelTarget> targets,
             const ImageKernelRunOptions& options);

    std::size_t itemCount() const override
    {
        const RectI& w = _options.window;
        return w.x2 > w.x1 && w.y2 > w.y1 ? std::size_t(w.y2 - w.y1) : 0;
    }

    std::unique_ptr<KernelRunWorker> createWorker() override
    {
        return std::make_unique<ImageWorker>(*this);
    }

private:
    friend class ImageWorker;

    void checkBuffers() const;
    ImageKernelLayerRef resolve(std::int32_t input, const std::string& name) const;
    ChannelReader reader(std::int32_t input, const ImageKernelLayerRef& ref, int component) const;
    void prepareSlot(const KernelProgramBinding& binding);
    void prepareStores(const KernelProgramBinding& binding);
    void prepareCopies();
    void prepareCall(std::uint32_t instruction, const KernelInstruction& in);

    // The centre of render pixel v along an axis, in full-resolution pixels.
    double centre(int v) const
    {
        return (v + 0.5) / _scale;
    }

    float* targetPixel(std::size_t target, int x, int y) const
    {
        const ImageKernelTarget& t = _targets[target];
        return t.data + std::size_t(y - t.bounds.y1) * t.rowStride
            + std::size_t(x - t.bounds.x1) * std::size_t(t.layer.getNumComponents());
    }

    const KernelProgram& _program;
    std::span<const ImageKernelLayout> _layouts;
    std::span<const ImageKernelSource> _sources;
    std::span<const ImageKernelTarget> _targets;
    const ImageKernelRunOptions& _options;
    double _scale;
    double _radius;
    std::vector<Slot> _slots;
    std::vector<Store> _stores;
    std::vector<Copy> _copies;
    std::vector<CallSite> _calls;
};

ImageRun::ImageRun(const KernelProgram& program,
                   std::span<const ImageKernelLayout> layouts,
                   std::span<const ImageKernelSource> sources,
                   std::span<const ImageKernelTarget> targets,
                   const ImageKernelRunOptions& options)
    : _program(program)
    , _layouts(layouts)
    , _sources(sources)
    , _targets(targets)
    , _options(options)
    , _scale(options.scale.toOfxPointD().x)
    , _radius(options.sampleRadius > 0. ? options.sampleRadius : 0.)
{
    checkBuffers();
    for (const KernelProgramBinding& b : program.bindings) {
        prepareSlot(b);
        if (b.written) {
            prepareStores(b);
        }
    }
    prepareCopies();
    _calls.resize(program.instructions.size());
    for (std::uint32_t k = 0; k < program.instructions.size(); ++k) {
        prepareCall(k, program.instructions[k]);
    }
}

void
ImageRun::checkBuffers() const
{
    if (_layouts.empty() || _sources.size() != _layouts.size()) {
        throw KernelRunError("image kernel: every input needs its layout and its pixels");
    }
    for (std::size_t i = 0; i < _sources.size(); ++i) {
        const std::vector<ImageLayerDesc>& layers = _layouts[i].layers;
        for (std::size_t k = 0; k < layers.size(); ++k) {
            const SourceImage* image = sourceImage(_sources[i], std::int32_t(k));
            if (image && image->nComps != layers[k].getNumComponents()) {
                throw KernelRunError("image kernel: the pixels of layer '" + layers[k].getLayerID() + "' of input "
                                     + std::to_string(i) + " do not have its channels");
            }
        }
    }
    const RectI& w = _options.window;
    for (const ImageKernelTarget& t : _targets) {
        const RectI& b = t.bounds;
        if (!t.data || t.layer.getNumComponents() < 1 || w.x1 < b.x1 || w.y1 < b.y1 || w.x2 > b.x2 || w.y2 > b.y2) {
            throw KernelRunError("image kernel: the output of layer '" + t.layer.getLayerID() + "' does not cover the window");
        }
    }
}

ImageKernelLayerRef
ImageRun::resolve(std::int32_t input, const std::string& name) const
{
    const std::string noInput = inputError(input, _layouts.size());
    if (!noInput.empty()) {
        throw KernelRunError(noInput);
    }
    ImageKernelLayerRef ref;
    std::string error;
    if (!_layouts[std::size_t(input)].resolve(name, &ref, &error)) {
        throw KernelRunError(error);
    }
    return ref;
}

ChannelReader
ImageRun::reader(std::int32_t input, const ImageKernelLayerRef& ref, int component) const
{
    const ImageKernelSource& source = _sources[std::size_t(input)];
    ChannelReader r;
    r.image = sourceImage(source, ref.layer);
    r.channel = ref.channels[std::size_t(component)];
    r.edgeMode = source.edgeMode;
    return r;
}

void
ImageRun::prepareSlot(const KernelProgramBinding& b)
{
    Slot slot;
    slot.binding = &b;
    if (b.variable.kind == KernelVariableKind::eBuiltin) {
        slot.builtin = true;
        slot.builtinId = ImageKernelBuiltin(b.variable.id);
        _slots.push_back(slot);
        return;
    }
    const ImageKernelLayerRef ref = resolve(b.input, b.name);
    const int components = int(b.registers.size());
    if (b.type.array || typeForComponents(components) != b.type.base || (ref.components != 0 && ref.components != components)) {
        throw KernelRunError("the layer '" + displayName(b.name, b.input) + "' does not have the channels the kernel was compiled for");
    }
    for (int c = 0; c < components; ++c) {
        slot.readers[std::size_t(c)] = reader(b.input, ref, c);
    }
    _slots.push_back(slot);
}

void
ImageRun::prepareStores(const KernelProgramBinding& b)
{
    if (b.input != 0) {
        throw KernelRunError("'" + displayName(b.name, b.input) + "' is read-only");
    }
    const ImageKernelLayerRef ref = resolve(0, b.name);
    const ColorName* color = findColorName(b.name);
    const std::string id = ref.layer >= 0 ? _layouts[0].layers[std::size_t(ref.layer)].getLayerID() : b.name;
    for (std::size_t t = 0; t < _targets.size(); ++t) {
        const ImageLayerDesc& layer = _targets[t].layer;
        std::array<int, 4> channels { 0, 1, 2, 3 };
        if (color) {
            if (!layer.isColorLayer()) {
                continue;
            }
            channels = colorChannels(*color, layer.getNumComponents());
        } else {
            if (layer.isColorLayer() || layer.getLayerID() != id) {
                continue;
            }
            if (layer.getNumComponents() != int(b.registers.size())) {
                throw KernelRunError("the output of layer '" + id + "' does not have the channels '" + displayName(b.name, 0) + "' writes");
            }
        }
        for (std::size_t c = 0; c < b.registers.size(); ++c) {
            if (channels[c] >= 0) {
                _stores.push_back({ b.registers[c], t, channels[c] });
            }
        }
    }
}

void
ImageRun::prepareCopies()
{
    for (std::size_t t = 0; t < _targets.size(); ++t) {
        const ImageLayerDesc& layer = _targets[t].layer;
        const std::vector<ImageLayerDesc>& layers = _layouts[0].layers;
        const int count = layer.getNumComponents();
        for (int channel = 0; channel < count; ++channel) {
            const bool stored = std::any_of(_stores.begin(), _stores.end(), [&](const Store& s) { return s.target == t && s.channel == channel; });
            if (stored) {
                continue;
            }
            Copy copy;
            copy.target = t;
            copy.channel = channel;
            copy.reader.edgeMode = _sources[0].edgeMode;
            for (std::size_t k = 0; k < layers.size(); ++k) {
                const int sourceCount = layers[k].getNumComponents();
                if (layer.isColorLayer() && layers[k].isColorLayer()) {
                    const std::string& targetView = ImageLayerDesc::colorViewForNComps(count).getLayerID();
                    const std::string& sourceView = ImageLayerDesc::colorViewForNComps(sourceCount).getLayerID();
                    copy.reader.channel = ImageLayerDesc::colorViewChannelIndex(sourceView, ImageLayerDesc::colorViewChannelBit(targetView, channel));
                } else if (!layer.isColorLayer() && layers[k].getLayerID() == layer.getLayerID()) {
                    copy.reader.channel = channel < sourceCount ? channel : -1;
                } else {
                    continue;
                }
                copy.reader.image = sourceImage(_sources[0], std::int32_t(k));
                break;
            }
            _copies.push_back(copy);
        }
    }
}

void
ImageRun::prepareCall(std::uint32_t instruction, const KernelInstruction& in)
{
    if (in.op != KernelOp::eCall) {
        return;
    }
    const KernelProgramFunction& function = _program.functions.at(std::size_t(in.imm));
    if (function.provider != KernelFunctionProvider::eBinding) {
        return;
    }
    const std::string& name = function.signature.name;
    const FnEntry* entry = findFunction(function.signature);
    if (!entry) {
        throw KernelRunError("'" + name + "' is not an image function");
    }
    CallSite& site = _calls[instruction];
    if (entry->fn == Fn::eParameter) {
        const std::string* parameter = kernelConstantString(_program, _program.operands.at(in.operandBegin + std::size_t(in.b)));
        if (!parameter) {
            throw KernelRunError("'" + name + "' needs a literal name");
        }
        const std::string error = geoKernelParameterError(_options.parameters, name, *parameter);
        if (!error.empty()) {
            throw KernelRunError(error);
        }
        site.parameter = &_options.parameters->find(*parameter)->second;
        return;
    }
    const std::optional<ImageKernelSample> sample = imageKernelSample(_program, in);
    if (!sample) {
        throw KernelRunError("'" + name + "' needs a literal input, layer and filter");
    }
    const ImageKernelLayerRef ref = resolve(sample->input, sample->layer);
    const ImageKernelSource& source = _sources[std::size_t(sample->input)];
    site.sample = true;
    site.image = sourceImage(source, ref.layer);
    if (site.image && site.image->nComps > 4) {
        throw KernelRunError("the layer '" + sample->layer + "' has more channels than '" + name + "' reads");
    }
    site.channels = ref.channels;
    site.edgeMode = source.edgeMode;
    site.filter = _options.filter;
    if (sample->filter) {
        site.filter.filter = *sample->filter;
    }
    site.position = sample->position;
}

ImageWorker::ImageWorker(const ImageRun& run)
    : _run(run)
{
}

std::size_t
ImageWorker::beginItem(std::size_t item)
{
    const RectI& w = _run._options.window;
    _y = w.y1 + int(item);
    const int width = w.x2 - w.x1;
    float row[kKernelLaneCount];
    for (const Copy& copy : _run._copies) {
        const std::size_t step = std::size_t(_run._targets[copy.target].layer.getNumComponents());
        for (int first = 0; first < width; first += kKernelLaneCount) {
            const int n = std::min(kKernelLaneCount, width - first);
            copy.reader.readRow(w.x1 + first, _y, n, row);
            float* out = _run.targetPixel(copy.target, w.x1 + first, _y) + copy.channel;
            for (int i = 0; i < n; ++i) {
                out[std::size_t(i) * step] = row[i];
            }
        }
    }
    return std::size_t(width);
}

void
ImageWorker::gather(std::size_t first, int laneCount, KernelRegisters& registers)
{
    _x = _run._options.window.x1 + int(first);
    for (const Slot& slot : _run._slots) {
        const KernelProgramBinding& b = *slot.binding;
        if (!b.needsGather) {
            continue;
        }
        if (slot.builtin) {
            gatherBuiltin(slot, laneCount, registers);
            continue;
        }
        for (std::size_t c = 0; c < b.registers.size(); ++c) {
            slot.readers[c].readRow(_x, _y, laneCount, registers.f(b.registers[c]));
        }
    }
}

void
ImageWorker::gatherBuiltin(const Slot& slot, int laneCount, KernelRegisters& registers) const
{
    const std::vector<std::int32_t>& regs = slot.binding->registers;
    const auto fill = [&](std::size_t component, double value) {
        float* out = registers.f(regs[component]);
        std::fill(out, out + laneCount, float(value));
    };
    switch (slot.builtinId) {
    case ImageKernelBuiltin::eP: {
        float* x = registers.f(regs[0]);
        for (int l = 0; l < laneCount; ++l) {
            x[l] = float(_run.centre(_x + l));
        }
        fill(1, _run.centre(_y));
        fill(2, 0.);
        break;
    }
    case ImageKernelBuiltin::eIx: {
        std::int32_t* x = registers.i(regs[0]);
        for (int l = 0; l < laneCount; ++l) {
            x[l] = std::int32_t(std::floor(_run.centre(_x + l)));
        }
        break;
    }
    case ImageKernelBuiltin::eIy: {
        std::int32_t* y = registers.i(regs[0]);
        std::fill(y, y + laneCount, std::int32_t(std::floor(_run.centre(_y))));
        break;
    }
    case ImageKernelBuiltin::eRes:
        fill(0, _run._options.resolution[0]);
        fill(1, _run._options.resolution[1]);
        break;
    case ImageKernelBuiltin::eFrame:
        fill(0, _run._options.frame);
        break;
    case ImageKernelBuiltin::eTime:
        fill(0, _run._options.time);
        break;
    }
}

void
ImageWorker::scatter(std::size_t first, int laneCount, const KernelRegisters& registers)
{
    const int x = _run._options.window.x1 + int(first);
    for (const Store& store : _run._stores) {
        const std::size_t step = std::size_t(_run._targets[store.target].layer.getNumComponents());
        const float* in = registers.f(store.reg);
        float* out = _run.targetPixel(store.target, x, _y) + store.channel;
        for (int l = 0; l < laneCount; ++l) {
            out[std::size_t(l) * step] = in[l];
        }
    }
}

void
ImageWorker::call(const KernelCall& call)
{
    const CallSite& site = _run._calls[call.instruction];
    if (site.parameter) {
        geoKernelReadParameter(call, *site.parameter);
    } else if (site.sample) {
        sample(call, site);
    } else {
        throw KernelRunError("'" + call.function.signature.name + "' was not prepared");
    }
}

void
ImageWorker::sample(const KernelCall& call, const CallSite& site) const
{
    const float* px = call.registers.f(call.arguments[site.position].reg);
    const float* py = call.registers.f(call.arguments[site.position + 1].reg);
    float* out[4];
    for (std::size_t c = 0; c < 4; ++c) {
        out[c] = call.registers.f(call.results[c].reg);
    }
    const double radius = _run._radius;
    const double cy = _run.centre(_y);
    for (int l = 0; l < call.laneCount; ++l) {
        if (!call.mask[l]) {
            continue;
        }
        float pixel[4] = { 0.f, 0.f, 0.f, 0.f };
        double x = px[l];
        double y = py[l];
        if (site.image && imageKernelLimitPosition(_run.centre(_x + l), radius, site.edgeMode, &x)
            && imageKernelLimitPosition(cy, radius, site.edgeMode, &y)) {
            if (radius > 0.) {
                Resampler::interpolate(site.filter, false, x * _run._scale, y * _run._scale, *site.image, site.edgeMode, pixel);
            } else {
                int sx = 0;
                int sy = 0;
                if (EdgeSample::pixel(_x + l, _y, site.image->bounds, site.edgeMode, &sx, &sy)) {
                    std::copy_n(site.image->pixel(sx, sy), site.image->nComps, pixel);
                }
            }
        }
        for (std::size_t c = 0; c < 4; ++c) {
            out[c][l] = site.channels[c] >= 0 ? pixel[site.channels[c]] : 0.f;
        }
    }
}

} // namespace

bool
ImageKernelLayout::resolve(std::string_view name, ImageKernelLayerRef* ref, std::string* error) const
{
    *ref = ImageKernelLayerRef();
    if (const ColorName* color = findColorName(name)) {
        ref->color = true;
        ref->components = color->components;
        for (std::size_t k = 0; k < layers.size(); ++k) {
            if (!layers[k].isColorLayer()) {
                continue;
            }
            const int count = layers[k].getNumComponents();
            // An image presents the xy view only when it holds nothing else.
            if (name != kNatronColorViewXY || count == 2) {
                ref->layer = std::int32_t(k);
                ref->channels = colorChannels(*color, count);
            }
            break;
        }
        return true;
    }
    const auto found = [&](std::size_t k) {
        ref->layer = std::int32_t(k);
        ref->components = layers[k].getNumComponents();
        for (int c = 0; c < std::min(ref->components, 4); ++c) {
            ref->channels[std::size_t(c)] = c;
        }
    };
    for (std::size_t k = 0; k < layers.size(); ++k) {
        if (!layers[k].isColorLayer() && layers[k].getLayerID() == name) {
            found(k);
            return true;
        }
    }
    for (std::size_t k = 0; k < layers.size(); ++k) {
        if (layers[k].isColorLayer() || identifierName(layers[k].getLayerID()) != name) {
            continue;
        }
        if (ref->layer >= 0) {
            *error = "'" + std::string(name) + "' could be the layer '" + layers[std::size_t(ref->layer)].getLayerID() + "' or '"
                + layers[k].getLayerID() + "'";
            return false;
        }
        found(k);
    }
    return true;
}

std::string
ImageKernelLayout::key() const
{
    std::string key;
    for (const ImageLayerDesc& layer : layers) {
        const std::string& id = layer.getLayerID();
        key += std::to_string(id.size()) + ":" + id + ":" + std::to_string(layer.getNumComponents()) + "\n";
    }
    return key;
}

ImageKernelBinding::ImageKernelBinding(std::span<const ImageKernelLayout> layouts,
                                       const GeoKernelParameters* parameters)
    : _layouts(layouts)
    , _parameters(parameters)
{
}

std::optional<KernelVariable>
ImageKernelBinding::builtinVariable(std::string_view name) const
{
    const auto& table = builtinTable();
    const auto it = table.find(name);
    if (it == table.end()) {
        return std::nullopt;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eBuiltin;
    v.id = std::int32_t(it->second.first);
    v.type = KernelType(it->second.second);
    v.readOnly = true;
    return v;
}

std::optional<KernelType>
ImageKernelBinding::attributeType(std::string_view name, std::int32_t input) const
{
    ImageKernelLayerRef ref;
    std::string error;
    if (!inputError(input, _layouts.size()).empty() || !_layouts[std::size_t(input)].resolve(name, &ref, &error)) {
        return std::nullopt;
    }
    const B type = typeForComponents(ref.components);
    if (type != B::eVoid) {
        return KernelType(type);
    }
    // The language's own types for these names are ones no layer can have.
    if (ref.layer < 0 && (name == "id" || name == "name" || name == "instance")) {
        return KernelType(B::eFloat);
    }
    return std::nullopt;
}

KernelBindResult
ImageKernelBinding::bindAttribute(const KernelAttributeRequest& request) const
{
    KernelBindResult result;
    const std::string shown = displayName(request.name, request.input);
    if (request.name.empty()) {
        result.error = "a layer needs a name";
        return result;
    }
    result.error = inputError(request.input, _layouts.size());
    if (!result.error.empty()) {
        return result;
    }
    const ImageKernelLayout& layout = _layouts[std::size_t(request.input)];
    ImageKernelLayerRef ref;
    if (!layout.resolve(request.name, &ref, &result.error)) {
        return result;
    }
    const KernelType type = request.type;
    if (ref.layer >= 0 || ref.color) {
        const B held = typeForComponents(ref.components);
        if (held == B::eVoid) {
            result.error = "the layer '" + layout.layers[std::size_t(ref.layer)].getLayerID() + "' has " + std::to_string(ref.components)
                + " channels, and the kernel reads layers of one to four";
            return result;
        }
        if (type != KernelType(held)) {
            result.error = "'" + shown + "' is a " + kernelBaseTypeName(held) + " and cannot be used as " + kernelTypeName(type);
            return result;
        }
    } else if (type.array || !(type.base == B::eFloat || kernelIsVector(type.base))) {
        result.error = "'" + shown + "' cannot be " + kernelTypeName(type) + ": layers hold float, vector2, vector or vector4 values";
        return result;
    }
    if (request.write && ref.color && ref.layer < 0
        && std::any_of(layout.layers.begin(), layout.layers.end(), [](const ImageLayerDesc& l) { return l.isColorLayer(); })) {
        result.error = "'" + shown + "' cannot be written: the color layer has other channels; write @rgba instead";
        return result;
    }
    KernelVariable v;
    v.kind = KernelVariableKind::eAttribute;
    v.id = ref.layer;
    v.type = type;
    v.readOnly = request.input != 0;
    result.variable = v;
    return result;
}

std::string
ImageKernelBinding::checkAttributes(const KernelAttributeRequest& request,
                                    std::span<const KernelAttributeRequest> bound) const
{
    const ColorName* color = request.input == 0 ? findColorName(request.name) : nullptr;
    if (!color) {
        return std::string();
    }
    for (const KernelAttributeRequest& other : bound) {
        const ColorName* before = other.input == 0 ? findColorName(other.name) : nullptr;
        if (!before || !(request.write || other.write)) {
            continue;
        }
        if (color->firstBit < before->firstBit + before->components && before->firstBit < color->firstBit + color->components) {
            return "'@" + request.name + "' and '@" + other.name
                + "' share channels, so they cannot both be used when one is written; use only one of them";
        }
    }
    return std::string();
}

void
ImageKernelBinding::functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const
{
    for (const FnEntry& e : functionTable()) {
        if (e.signature.name == name) {
            overloads.push_back(e.signature);
        }
    }
}

std::string
ImageKernelBinding::checkLiteralArgument(const KernelFunctionSignature& function,
                                         std::size_t argument,
                                         const KernelLiteral& value) const
{
    const FnEntry* entry = findFunction(function);
    if (!entry) {
        return std::string();
    }
    if (entry->fn == Fn::eParameter) {
        return argument == 0 ? geoKernelParameterError(_parameters, function.name, value.text) : std::string();
    }
    if (argument == 0) {
        return value.type == B::eInt ? inputError(value.intValue, _layouts.size()) : "the input must be a whole number";
    }
    if (int(argument) == entry->layer && value.text.empty()) {
        return "a layer needs a name";
    }
    if (int(argument) == entry->filter && !findFilter(value.text)) {
        std::string names;
        for (const Resampler::ChoiceOption& option : Resampler::filterOptions()) {
            names += names.empty() ? "" : ", ";
            names += option.id;
        }
        return "unknown filter '" + value.text + "'; the filters are " + names;
    }
    return std::string();
}

std::string
ImageKernelBinding::checkCall(const KernelFunctionSignature& function,
                              std::span<const KernelLiteral> arguments) const
{
    const FnEntry* entry = findFunction(function);
    if (!entry || entry->fn != Fn::eSample || entry->layer < 0) {
        return std::string();
    }
    ImageKernelLayerRef ref;
    std::string error;
    const ImageKernelLayout& layout = _layouts[std::size_t(arguments[0].intValue)];
    if (layout.resolve(arguments[std::size_t(entry->layer)].text, &ref, &error) && ref.components > 4) {
        error = "the layer '" + layout.layers[std::size_t(ref.layer)].getLayerID() + "' has " + std::to_string(ref.components)
            + " channels, and the kernel reads layers of one to four";
    }
    return error;
}

std::optional<ImageKernelSample>
imageKernelSample(const KernelProgram& program, const KernelInstruction& instruction)
{
    if (instruction.op != KernelOp::eCall) {
        return std::nullopt;
    }
    const KernelProgramFunction& function = program.functions.at(std::size_t(instruction.imm));
    const FnEntry* entry = function.provider == KernelFunctionProvider::eBinding ? findFunction(function.signature) : nullptr;
    if (!entry || entry->fn != Fn::eSample) {
        return std::nullopt;
    }
    // Every parameter before the position is one operand, and the position is three.
    const std::size_t position = entry->layer >= 0 ? 2 : 1;
    const std::size_t arguments = instruction.operandBegin + std::size_t(instruction.b);
    ImageKernelSample sample;
    sample.position = position;
    const std::optional<std::int32_t> input = kernelConstantInt(program, program.operands.at(arguments));
    if (!input) {
        return std::nullopt;
    }
    sample.input = *input;
    sample.layer = kNatronColorViewRGBA;
    if (entry->layer >= 0) {
        const std::string* layer = kernelConstantString(program, program.operands.at(arguments + 1));
        if (!layer) {
            return std::nullopt;
        }
        sample.layer = *layer;
    }
    if (entry->filter >= 0) {
        const std::string* id = kernelConstantString(program, program.operands.at(arguments + position + 3));
        sample.filter = id ? findFilter(*id) : std::nullopt;
        if (!sample.filter) {
            return std::nullopt;
        }
    }
    return sample;
}

bool
imageKernelReadsTime(const KernelProgram& program)
{
    return std::any_of(program.bindings.begin(), program.bindings.end(), [](const KernelProgramBinding& b) {
        return b.variable.kind == KernelVariableKind::eBuiltin
            && (ImageKernelBuiltin(b.variable.id) == ImageKernelBuiltin::eFrame || ImageKernelBuiltin(b.variable.id) == ImageKernelBuiltin::eTime);
    });
}

bool
imageKernelLimitPosition(double centre, double radius, EdgeMode edgeMode, double* position)
{
    // Positions are floats, whose rounding would otherwise turn a read at exactly the radius black.
    constexpr double kSlack = 1. / 256.;

    if (!std::isfinite(*position)) {
        return false;
    }
    if (edgeMode == EdgeMode::Black && std::fabs(*position - centre) > radius + kSlack) {
        return false;
    }
    *position = std::clamp(*position, centre - radius, centre + radius);
    return true;
}

KernelRunResult
imageKernelRun(const KernelProgram& program,
               std::span<const ImageKernelLayout> layouts,
               std::span<const ImageKernelSource> sources,
               std::span<const ImageKernelTarget> targets,
               const ImageKernelRunOptions& options)
{
    try {
        ImageRun run(program, layouts, sources, targets, options);
        KernelRunOptions runOptions;
        runOptions.threads = options.threads;
        runOptions.aborted = options.aborted;
        return kernelRun(program, run, runOptions);
    } catch (const std::exception& e) {
        KernelRunResult result;
        result.status = KernelRunStatus::eFailed;
        result.error = e.what();
        return result;
    }
}

NATRON_NAMESPACE_EXIT
