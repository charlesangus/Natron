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

#include "ImageKernelCook.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

std::string
compileKey(const std::string& source,
           const std::vector<ImageKernelLayout>& layouts,
           const GeoKernelParameters& parameters)
{
    std::string key;
    for (const ImageKernelLayout& layout : layouts) {
        const std::string layers = layout.key();
        key += std::to_string(layers.size());
        key += ':';
        key += layers;
    }
    for (const auto& p : parameters) {
        key += '\n';
        key += p.first;
        key += ':';
        key += std::to_string(int(p.second.kind));
    }
    key += '\0';
    key += source;

    return key;
}

std::bitset<4>
colorNameBits(const std::string& name)
{
    return ImageLayerDesc::colorViewMask(name == "Cd" ? std::string(kNatronColorViewRGB) : name);
}

void
appendLayer(const ImageKernelLayout& layout,
            const std::string& name,
            std::list<ImageLayerDesc>* layers)
{
    ImageKernelLayerRef ref;
    std::string error;
    if (!layout.resolve(name, &ref, &error) || (ref.layer < 0)) {
        return;
    }
    const ImageLayerDesc& layer = layout.layers[std::size_t(ref.layer)];
    if (std::find(layers->begin(), layers->end(), layer) == layers->end()) {
        layers->push_back(layer);
    }
}

// Fills everything of compiled that follows from its program and layouts.
void
collectUses(ImageKernelCook::Compiled* compiled)
{
    const KernelProgram& program = *compiled->program;
    compiled->readsTime = imageKernelReadsTime(program);
    for (const KernelProgramBinding& binding : program.bindings) {
        const std::size_t input = std::size_t(binding.input);
        if ((binding.variable.kind != KernelVariableKind::eAttribute) || (input >= compiled->layouts.size())) {
            continue;
        }
        const ImageKernelLayout& layout = compiled->layouts[input];
        appendLayer(layout, binding.name, &compiled->inputs[input].layers);
        ImageKernelLayerRef ref;
        std::string error;
        if (!binding.written || !layout.resolve(binding.name, &ref, &error)) {
            continue;
        }
        if (ref.color) {
            compiled->writtenColor |= colorNameBits(binding.name);
        } else if (ref.layer >= 0) {
            compiled->writtenLayers.push_back(layout.layers[std::size_t(ref.layer)]);
        } else {
            const ImageLayerDesc& channels = ImageLayerDesc::mapNCompsToColorLayer(int(binding.registers.size()));
            compiled->writtenLayers.push_back(ImageLayerDesc(binding.name, channels.getChannels()));
        }
    }
    for (const KernelInstruction& instruction : program.instructions) {
        const std::optional<ImageKernelSample> sample = imageKernelSample(program, instruction);
        if (!sample || (std::size_t(sample->input) >= compiled->layouts.size())) {
            continue;
        }
        ImageKernelCook::InputUse& use = compiled->inputs[std::size_t(sample->input)];
        use.sampled = true;
        appendLayer(compiled->layouts[std::size_t(sample->input)], sample->layer, &use.layers);
        if (sample->filter) {
            use.filters.push_back(*sample->filter);
        }
    }
}

} // namespace

bool
ImageKernelCook::Compiled::writes(const ImageLayerDesc& plane) const
{
    if (plane.isColorLayer()) {
        return writtenColor.any();
    }

    return std::any_of(writtenLayers.begin(), writtenLayers.end(), [&plane](const ImageLayerDesc& layer) {
        return layer.getLayerID() == plane.getLayerID();
    });
}

ImageKernelCook::ImageKernelCook() = default;

std::string
ImageKernelCook::compileErrorText(const KernelCompileError& error)
{
    return "line " + std::to_string(error.line) + ", column " + std::to_string(error.column) + ": " + error.message;
}

std::shared_ptr<const ImageKernelCook::Compiled>
ImageKernelCook::compile(const KnobHolder* holder,
                         const std::string& source,
                         const std::vector<ImageKernelLayout>& layouts,
                         const GeoKernelParameters& parameters) const
{
    const std::string key = compileKey(source, layouts, parameters);
    {
        std::lock_guard<std::mutex> lock(_compiledLock);
        if (_compiled && (_compiledKey == key)) {
            return _compiled;
        }
    }

    std::shared_ptr<Compiled> compiled = std::make_shared<Compiled>();
    compiled->layouts = layouts;
    compiled->inputs.resize(layouts.size());
    if (!holder || geoWrangleCheckParameterNames(*holder, source, parameters, &compiled->error)) {
        const ImageKernelBinding binding(compiled->layouts, &parameters);
        std::shared_ptr<KernelProgram> program = std::make_shared<KernelProgram>();
        if (kernelCompile(source, binding, *program, compiled->error)) {
            compiled->program = std::move(program);
            collectUses(compiled.get());
        }
    }

    std::lock_guard<std::mutex> lock(_compiledLock);
    _compiledKey = key;
    _compiled = compiled;

    return compiled;
}

void
ImageKernelCook::Compiled::noteLoopOverrun(std::uint64_t hash,
                                           double time,
                                           ViewIdx view) const
{
    std::lock_guard<std::mutex> lock(gpuRejectionLock);
    const int viewIndex = (int)view;
    for (const LoopOverrun& known : loopOverruns) {
        if ((known.hash == hash) && (known.time == time) && (known.view == viewIndex)) {
            return;
        }
    }
    if (loopOverruns.size() >= kMaxLoopOverruns) {
        loopOverruns.erase(loopOverruns.begin());
    }
    loopOverruns.push_back(LoopOverrun { hash, time, viewIndex });
}

bool
ImageKernelCook::Compiled::loopOverran(std::uint64_t hash,
                                       double time,
                                       ViewIdx view) const
{
    std::lock_guard<std::mutex> lock(gpuRejectionLock);
    const int viewIndex = (int)view;

    return std::any_of(loopOverruns.begin(), loopOverruns.end(), [&](const LoopOverrun& known) {
        return (known.hash == hash) && (known.time == time) && (known.view == viewIndex);
    });
}

double
ImageKernelCook::windowGrowth(const Compiled& compiled,
                              int input,
                              double sampleRadius,
                              const Resampler::FilterSpec& filter,
                              double scale)
{
    if (!compiled.program || !(sampleRadius > 0.) || !compiled.inputs[std::size_t(input)].sampled) {
        return 0.;
    }
    double support = Resampler::filterRoIExpansion(filter);
    for (Resampler::FilterEnum named : compiled.inputs[std::size_t(input)].filters) {
        Resampler::FilterSpec spec = filter;
        spec.filter = named;
        support = std::max(support, (double)Resampler::filterRoIExpansion(spec));
    }

    return sampleRadius * scale + support;
}

void
ImageKernelCook::fillRunOptions(const EffectInstance& effect,
                                double time,
                                ViewIdx view,
                                const GeoKernelParameters& parameters,
                                ImageKernelRunOptions* options)
{
    const AppInstancePtr app = effect.getApp();
    options->frame = time;
    const double fps = app ? app->getProjectFrameRate() : 0.;
    options->time = fps > 0. ? time / fps : 0.;

    RectI format;
    if (const NodeMetadataConstPtr metadata = effect.getRenderMetadata(time, view)) {
        format = metadata->getOutputFormat();
    }
    if (format.isNull() && app) {
        Format projectFormat;
        app->getProject()->getProjectDefaultFormat(&projectFormat);
        format = projectFormat;
    }
    options->resolution = { double(format.width()), double(format.height()) };
    options->parameters = &parameters;
}

ImageKernelCook::Outcome
ImageKernelCook::run(const Compiled& compiled,
                     std::span<const ImageKernelSource> sources,
                     std::span<const ImageKernelTarget> targets,
                     ImageKernelRunOptions& options,
                     const RunContext& context) const
{
    // The kernel polls from pool threads, where the node's abort state is not visible: they read
    // the render's abort info, and the stop latched by the render thread, which also runs batches
    // and can ask nodeAborted.
    const AbortableRenderInfoPtr render = context.render;
    const std::function<bool()> nodeAborted = context.nodeAborted;
    const QThread* const renderThread = QThread::currentThread();
    std::atomic<bool> stopped { false };
    options.aborted = [render, nodeAborted, renderThread, &stopped]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool stop = (render && render->isAborted()) || (QThread::currentThread() == renderThread && nodeAborted && nodeAborted());
        if (stop) {
            stopped.store(true, std::memory_order_relaxed);
        }

        return stop;
    };
    const KernelRunResult result = imageKernelRun(*compiled.program, compiled.layouts, sources, targets, options);
    // The callback refers to this call's own state.
    options.aborted = nullptr;

    Outcome outcome;
    if (result.status == KernelRunStatus::eDone) {
        outcome.status = Status::eOk;
    } else if (result.status == KernelRunStatus::eAborted) {
        outcome.status = Status::eAborted;
    } else {
        outcome.error = result.error;
    }

    return outcome;
}

NATRON_NAMESPACE_EXIT
