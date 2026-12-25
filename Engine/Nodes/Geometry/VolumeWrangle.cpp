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

#include "VolumeWrangle.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include <QString>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {

// Bounds the compiled programs kept for Bind Each To Density, one per distinct layout.
constexpr std::size_t kMaxCompiled = 16;

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
}

std::string
compileKey(const std::string& snippet,
           const GeoVolumeKernelLayout& layout,
           const GeoKernelParameters& parameters)
{
    std::string key = layout.key();
    for (const auto& p : parameters) {
        key += '\n';
        key += p.first;
        key += ':';
        key += std::to_string(int(p.second.kind));
    }
    key += '\0';
    key += snippet;

    return key;
}

std::string
compileErrorText(const KernelCompileError& error)
{
    return "line " + std::to_string(error.line) + ", column " + std::to_string(error.column) + ": " + error.message;
}

// Binds every name, writable or not, so that only the snippet decides what compiles.
GeoVolumeKernelLayout
permissiveLayout()
{
    GeoVolumeKernelLayout layout;
    layout.createMissing = true;
    layout.writable = "*";

    return layout;
}

std::string
joined(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& line : lines) {
        if (!out.empty()) {
            out += '\n';
        }
        out += line;
    }

    return out;
}

} // namespace

VolumeWrangle::VolumeWrangle(NodePtr node)
    : NativeEffectBase(node)
    , _cookError(this, [this]() { return captureCompile(); })
{
}

VolumeWrangle::~VolumeWrangle()
{
}

const NodeSpec*
VolumeWrangle::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VolumeWrangle::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVolumeWrangleParamGroup,
                              tr("The VDB primitives the snippet binds, by name: space-separated globs, ^ in front of one "
                                 "to leave out what it matches. * or blank binds every one. A VDB without a name binds "
                                 "as density. VDBs left out pass through, and the snippet reads them as missing.")
                                  .toStdString(),
                              "*");

    _bindEachToDensity = geoAddBoolKnob(this, page, tr("Bind Each To Density").toStdString(), kVolumeWrangleParamBindEachToDensity,
                                        tr("Run the snippet once per bound VDB, over that VDB's active voxels, with only it "
                                           "bound, as @density, whatever its name. Use it to apply one snippet to many grids.")
                                            .toStdString(),
                                        false);

    KnobStringPtr snippet = createKnob<KnobString>(tr("Snippet").toStdString());
    snippet->setName(kVolumeWrangleParamSnippet);
    snippet->setAsKernelCode("volume");
    snippet->setHintToolTip(tr("The geometry kernel language code to run once per voxel. @name reads and writes the bound "
                               "grid with that name at the voxel; @P is the voxel's centre and @ix @iy @iz its index. An "
                               "empty snippet passes the input through.")
                                .toStdString());
    snippet->setAnimationEnabled(false);
    page->addKnob(snippet);
    _snippet = snippet;

    _gridsToWrite = geoAddStringKnob(this, page, tr("Grids To Write").toStdString(), kVolumeWrangleParamGridsToWrite,
                                     tr("The bound grids the snippet may write, by name, as for Group. Writing any other "
                                        "grid is an error; reading is always allowed.")
                                         .toStdString(),
                                     "*");

    _createMissingGrids = geoAddBoolKnob(this, page, tr("Create Missing Grids").toStdString(), kVolumeWrangleParamCreateMissingGrids,
                                         tr("When the snippet writes @name and no bound VDB has that name, create it: a float, "
                                            "int or vector grid by the type the snippet gives it, on the voxels of the grid it "
                                            "iterates over, starting at zero. When off, such a write is an error naming the grid.")
                                             .toStdString(),
                                         false);

    _iterateOver = geoAddStringKnob(this, page, tr("Iterate Over").toStdString(), kVolumeWrangleParamIterateOver,
                                    tr("The bound grids, by name, whose active voxels together the snippet runs over. "
                                       "Blank runs over the active voxels of the grids the snippet writes, or of every "
                                       "bound grid when it writes none that exists. The grids it runs over or writes must "
                                       "share their voxels. Ignored with Bind Each To Density.")
                                        .toStdString(),
                                    std::string());

    std::vector<ChoiceOption> activations;
    activations.push_back(ChoiceOption("none", tr("None").toStdString(),
                                       tr("Leave the active voxels of written grids as they were: a voxel the run visits "
                                          "that is inactive in a written grid keeps its value.")
                                           .toStdString()));
    activations.push_back(ChoiceOption("byValue", tr("By Value").toStdString(),
                                       tr("Write every voxel the run visits, and make it active unless its new value is "
                                          "the grid's background value.")
                                           .toStdString()));
    _activate = geoAddChoiceKnob(this, page, tr("Activate").toStdString(), kVolumeWrangleParamActivate,
                                 tr("How writing changes which voxels of the written grids are active.").toStdString(),
                                 activations, 0);

    _signedFloodFill = geoAddBoolKnob(this, page, tr("Signed Flood Fill").toStdString(), kVolumeWrangleParamSignedFloodFill,
                                      tr("After the run, set the inactive voxels of written signed distance fields to "
                                         "plus or minus their background by which side of the surface they lie on.")
                                          .toStdString(),
                                      false);

    KnobButtonPtr createParameters = createKnob<KnobButton>(tr("Create Parameters").toStdString());
    createParameters->setName(kVolumeWrangleParamCreateParameters);
    createParameters->setHintToolTip(tr("Add a user parameter for each name the snippet reads with ch, chf, chi, chv, chs "
                                        "or chramp that the node does not have yet: a float for ch and chf, an integer "
                                        "for chi, a 3D float for chv, a string for chs and a curve for chramp.")
                                         .toStdString());
    page->addKnob(createParameters);
    _createParameters = createParameters;
}

bool
VolumeWrangle::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    if (k && (k == _createParameters.lock().get())) {
        createParameters();

        return true;
    }
    _editGeneration.fetch_add(1, std::memory_order_relaxed);
    if (k && (k == _snippet.lock().get())) {
        invalidateRenderContextReads();
    }

    return false;
}

RenderContextReadSet
VolumeWrangle::getExtraContextReads() const
{
    RenderContextReadSet reads;
    KnobStringPtr snippet = _snippet.lock();

    // A text match rather than a compile: it may read loop.dt when it does not, never the reverse.
    if (snippet && (snippet->getValue().find("TimeInc") != std::string::npos)) {
        reads.add(RenderContextName::loop("dt"));
    }

    return reads;
}

std::vector<std::string>
VolumeWrangle::createParameters()
{
    KnobStringPtr snippet = _snippet.lock();

    return snippet ? geoWrangleCreateParameters(*this, snippet->getValue()) : std::vector<std::string>();
}

GeoVolumeKernelSelection
VolumeWrangle::selection() const
{
    GeoVolumeKernelSelection s;
    KnobStringPtr group = _group.lock();
    KnobBoolPtr bindEach = _bindEachToDensity.lock();
    KnobStringPtr gridsToWrite = _gridsToWrite.lock();
    KnobBoolPtr createMissing = _createMissingGrids.lock();
    s.group = group ? group->getValue() : std::string("*");
    s.bindEachToDensity = bindEach && bindEach->getValue();
    s.writable = gridsToWrite ? gridsToWrite->getValue() : std::string("*");
    s.createMissing = createMissing && createMissing->getValue();

    return s;
}

std::shared_ptr<const VolumeWrangle::Compiled>
VolumeWrangle::compile(const std::string& snippet,
                       const GeoVolumeKernelLayout& layout,
                       const GeoKernelParameters& parameters) const
{
    const std::string key = compileKey(snippet, layout, parameters);
    {
        std::lock_guard<std::mutex> lock(_compiledLock);
        for (const auto& entry : _compiled) {
            if (entry.first == key) {
                return entry.second;
            }
        }
    }

    std::shared_ptr<Compiled> compiled = std::make_shared<Compiled>();
    if (geoWrangleCheckParameterNames(*this, snippet, parameters, &compiled->error)) {
        const GeoVolumeKernelBinding binding(layout, &parameters);
        std::shared_ptr<KernelProgram> program = std::make_shared<KernelProgram>();
        if (kernelCompile(snippet, binding, *program, compiled->error)) {
            compiled->program = std::move(program);
        }
    }

    std::lock_guard<std::mutex> lock(_compiledLock);
    if (_compiled.size() >= kMaxCompiled) {
        _compiled.erase(_compiled.begin());
    }
    _compiled.emplace_back(key, compiled);

    return compiled;
}

bool
VolumeWrangle::diagnoseKernelSource(const std::string& source,
                                    KernelCompileError& error) const
{
    std::vector<GeoVolumeKernelLayout> layouts;
    {
        std::lock_guard<std::mutex> lock(_cookedLayoutsLock);
        layouts = _cookedLayouts;
    }
    // A cook that bound no grids runs nothing, which would hide every error.
    if (layouts.empty()) {
        layouts.push_back(permissiveLayout());
    }
    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, getCurrentTime(), ViewIdx(0));
    if (!geoWrangleCheckParameterNames(*this, source, parameters, &error)) {
        return false;
    }
    for (const GeoVolumeKernelLayout& layout : layouts) {
        const GeoVolumeKernelBinding binding(layout, &parameters);
        KernelProgram program;
        if (!kernelCompile(source, binding, program, error)) {
            return false;
        }
    }

    return true;
}

std::vector<KernelInputAttribute>
VolumeWrangle::kernelInputAttributes(int input) const
{
    if (input < 0 || input >= int(_cookedGrids.size())) {
        return std::vector<KernelInputAttribute>();
    }
    std::lock_guard<std::mutex> lock(_cookedLayoutsLock);

    return _cookedGrids[std::size_t(input)];
}

std::vector<std::string>
VolumeWrangle::kernelParameterNames() const
{
    std::vector<std::string> names;
    for (const auto& entry : geoWrangleReadParameters(*this, getCurrentTime(), ViewIdx(0))) {
        names.push_back(entry.first);
    }

    return names;
}

Route
VolumeWrangle::route(double time,
                     ViewIdx /*view*/)
{
    KnobStringPtr snippet = _snippet.lock();
    if (snippet && !isBlank(snippet->getValue())) {
        return Route::none();
    }
    // renderGeometry(), which clears a compile error once the snippet compiles, does not run.
    _cookError.forget();
    clearPersistentMessage(false);

    return Route::input(0, time);
}

StatusEnum
VolumeWrangle::getPreferredMetadataAt(double time,
                                      ViewIdx view,
                                      NodeMetadata& metadata)
{
    KnobStringPtr snippet = _snippet.lock();
    if (!snippet) {
        return eStatusOK;
    }
    const std::string source = snippet->getValue();
    if (isBlank(source)) {
        return eStatusOK;
    }
    // @Frame and @Time change the output every frame with nothing animated. The input's grids
    // are not known here; a layout binding every name compiles whatever the snippet reads.
    const GeoVolumeKernelLayout layout = permissiveLayout();
    const std::shared_ptr<const Compiled> compiled = compile(source, layout, geoWrangleReadParameters(*this, time, view));
    if (compiled->program && geoVolumeKernelReadsTime(*compiled->program)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

StatusEnum
VolumeWrangle::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    KnobStringPtr snippetKnob = _snippet.lock();
    KnobStringPtr iterateOverKnob = _iterateOver.lock();
    KnobChoicePtr activateKnob = _activate.lock();
    KnobBoolPtr signedFloodFillKnob = _signedFloodFill.lock();
    const std::string snippet = snippetKnob ? snippetKnob->getValue() : std::string();
    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, args.time, args.view);

    const GeoDetailConstPtr source = args.getInputDetail(0);
    const GeoDetailConstPtr second = args.getInputDetail(1);
    const GeoDetail empty;
    const std::array<const GeoDetail*, 2> inputs = { source ? source.get() : &empty, second.get() };

    std::vector<std::string> notes;
    const std::vector<GeoVolumeKernelLayout> layouts = geoVolumeKernelLayouts(*inputs[0], selection(), &notes);
    std::array<std::vector<KernelInputAttribute>, 2> grids;
    {
        const auto addGrids = [](const std::vector<GeoVolumeKernelLayout>& runs, std::vector<KernelInputAttribute>* out) {
            for (const GeoVolumeKernelLayout& run : runs) {
                for (const GeoVolumeKernelGrid& grid : run.grids) {
                    if (grid.type != KernelBaseType::eVoid) {
                        out->push_back({ grid.name, KernelType(grid.type), KernelAttributeClass::eGrid });
                    }
                }
            }
        };
        addGrids(layouts, &grids[0]);
        if (second) {
            addGrids(geoVolumeKernelLayouts(*second, GeoVolumeKernelSelection()), &grids[1]);
        }
    }
    {
        std::lock_guard<std::mutex> lock(_cookedLayoutsLock);
        _cookedLayouts = layouts;
        _cookedGrids = std::move(grids);
    }

    GeoVolumeKernelRunOptions options;
    options.frame = args.time;
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    options.time = fps > 0. ? args.time / fps : 0.;
    {
        // loop.dt is the frames a geometry solver substep covers; outside one a step is a frame.
        double frames = 1.;
        const RenderContextPtr context = getCurrentRenderContext();
        const RenderContextValue* dt = context ? context->find(RenderContextName::loop("dt")) : NULL;
        if (const double* value = dt ? std::get_if<double>(dt) : NULL) {
            frames = *value;
        }
        options.timeInc = fps > 0. ? frames / fps : 0.;
    }
    options.parameters = &parameters;
    options.iterateOver = iterateOverKnob ? iterateOverKnob->getValue() : std::string();
    options.activation = activateKnob && activateKnob->getValue() == 1 ? eGeoVolumeActivationByValue : eGeoVolumeActivationNone;
    options.signedFloodFill = signedFloodFillKnob && signedFloodFillKnob->getValue();
    // The kernel polls from pool threads, where this node's abort state is not visible: they read
    // the render's abort info, and the stop latched by the render thread, which also runs batches
    // and can ask aborted(). An edit stops the run even when none of those exist.
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    const QThread* const renderThread = QThread::currentThread();
    const std::uint64_t generation = _editGeneration.load(std::memory_order_relaxed);
    std::atomic<bool> stopped { false };
    options.aborted = [this, render, renderThread, generation, &stopped]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool stop = _editGeneration.load(std::memory_order_relaxed) != generation || (render && render->isAborted())
            || (QThread::currentThread() == renderThread && aborted());
        if (stop) {
            stopped.store(true, std::memory_order_relaxed);
        }

        return stop;
    };

    GeoDetailBuilder builder(*inputs[0]);
    for (const GeoVolumeKernelLayout& layout : layouts) {
        const std::shared_ptr<const Compiled> compiled = compile(snippet, layout, parameters);
        if (!compiled->program) {
            const std::string message = compileErrorText(compiled->error);
            _cookError.post(message, true, getContextFreeRenderHash());
            *errorMessage = message;

            return eStatusFailed;
        }
        const KernelRunResult result = geoVolumeKernelRunLayout(*compiled->program, layout, std::span<const GeoDetail* const>(inputs), builder, options);
        if (result.status == KernelRunStatus::eAborted) {
            return eStatusFailed;
        }
        if (result.status == KernelRunStatus::eFailed) {
            _cookError.post(result.error, false, getContextFreeRenderHash());
            *errorMessage = result.error;

            return eStatusFailed;
        }
    }

    _cookError.forget();
    if (notes.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, joined(notes));
    }
    *outputDetail = std::make_shared<const GeoDetail>(builder.finish());

    return eStatusOK;
}

GeoWrangleCookError::Compile
VolumeWrangle::captureCompile() const
{
    KnobStringPtr snippetKnob = _snippet.lock();
    const std::string snippet = snippetKnob ? snippetKnob->getValue() : std::string();
    if (isBlank(snippet)) {
        return [](std::string* /*message*/) { return true; };
    }
    std::vector<GeoVolumeKernelLayout> layouts;
    {
        std::lock_guard<std::mutex> lock(_cookedLayoutsLock);
        layouts = _cookedLayouts;
    }
    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, getCurrentTime(), ViewIdx(0));
    KernelCompileError error;
    if (!layouts.empty() && !geoWrangleCheckParameterNames(*this, snippet, parameters, &error)) {
        const std::string text = compileErrorText(error);

        return [text](std::string* message) {
            *message = text;

            return false;
        };
    }

    return [snippet, layouts, parameters](std::string* message) {
        for (const GeoVolumeKernelLayout& layout : layouts) {
            const GeoVolumeKernelBinding binding(layout, &parameters);
            KernelProgram program;
            KernelCompileError compileError;
            if (!kernelCompile(snippet, binding, program, compileError)) {
                *message = compileErrorText(compileError);

                return false;
            }
        }

        return true;
    };
}

void
VolumeWrangle::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    _cookError.onNodeHashChanged();
}

NATRON_NAMESPACE_EXIT
