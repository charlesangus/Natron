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

#include "ImageKernelGpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelRunner.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/Resampler.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "kernelimage_glsl.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

// The bindings the target declares; 1 and 2 are the generator's.
constexpr std::uint32_t kDestinationBinding = 0;
constexpr std::uint32_t kUniformBinding = 1;
constexpr std::uint32_t kStatusBinding = 2;
constexpr std::uint32_t kFrameBinding = 3;
constexpr std::uint32_t kFirstViewBinding = 4;

// Keeps the storage buffers of one shader within what desktop drivers allow a stage.
constexpr std::size_t kMaxViews = 12;

// Stands in a sample() call for the run's own filter.
constexpr const char* kRunFilter = "frame.filtering.x";

bool
holdsPlane(const ImageLayerDesc& layer,
           const ImageLayerDesc& plane)
{
    return (layer.isColorLayer() && plane.isColorLayer()) || (!layer.isColorLayer() && !plane.isColorLayer() && (layer.getLayerID() == plane.getLayerID()));
}

// The channel of target that component of the attribute name goes to, -1 when target does not hold
// it. ref is what name resolves to in the layout of input 0.
int
storedChannel(const ImageKernelLayout& layout,
              const std::string& name,
              const ImageKernelLayerRef& ref,
              const ImageLayerDesc& target,
              int component)
{
    if (ref.color != target.isColorLayer()) {
        return -1;
    }
    if (!ref.color) {
        const std::string& id = (ref.layer >= 0) ? layout.layers[(std::size_t)ref.layer].getLayerID() : name;

        return ((target.getLayerID() == id) && (component < target.getNumComponents())) ? component : -1;
    }
    // Resolved against a layout holding target alone, a colour name gives target's own channels.
    ImageKernelLayout own;
    own.layers.push_back(target);
    ImageKernelLayerRef inTarget;
    std::string error;

    return own.resolve(name, &inTarget, &error) ? inTarget.channels[(std::size_t)component] : -1;
}

// The channel of source that holds channel of target, both holding the same plane, or -1.
int
copiedChannel(const ImageLayerDesc& source,
              const ImageLayerDesc& target,
              int channel)
{
    if (!target.isColorLayer()) {
        return (channel < source.getNumComponents()) ? channel : -1;
    }
    const std::string& sourceView = ImageLayerDesc::colorViewForNComps(source.getNumComponents()).getLayerID();
    const std::string& targetView = ImageLayerDesc::colorViewForNComps(target.getNumComponents()).getLayerID();

    return ImageLayerDesc::colorViewChannelIndex(sourceView, ImageLayerDesc::colorViewChannelBit(targetView, channel));
}

/**
 * Reads and writes pixels of image views. The placement of the views, the window and the run's
 * settings come from the buffer "frame", so the source does not change with them.
 */
class ImageGpuTarget : public KernelGpuTarget {
public:
    ImageGpuTarget(const ImageKernelCook::Compiled& compiled,
                   const KernelProgram& program,
                   const ImageLayerDesc& target,
                   const std::vector<ImageKernelGpuPlan::View>& views)
        : _compiled(compiled)
        , _target(target)
        , _views(views)
    {
        for (const KernelInstruction& instruction : program.instructions) {
            _samples = _samples || imageKernelSample(program, instruction);
        }
        std::array<bool, 4> stored { false, false, false, false };
        for (const KernelProgramBinding& binding : program.bindings) {
            for (std::size_t c = 0; binding.written && (c < binding.registers.size()); ++c) {
                const int channel = channelOf(binding, (int)c);
                if (channel >= 0) {
                    stored[(std::size_t)channel] = true;
                }
            }
        }
        for (int channel = 0; channel < target.getNumComponents(); ++channel) {
            if (!stored[(std::size_t)channel]) {
                _copied.push_back(channel);
            }
        }
    }

    KernelGpuForm bindingForm(const KernelProgramBinding& binding,
                              std::string* why) const override
    {
        if (binding.variable.kind == KernelVariableKind::eBuiltin) {
            switch (ImageKernelBuiltin(binding.variable.id)) {
            case ImageKernelBuiltin::eRes:
            case ImageKernelBuiltin::eFrame:
            case ImageKernelBuiltin::eTime:
                return KernelGpuForm::eUniform;
            case ImageKernelBuiltin::eP:
            case ImageKernelBuiltin::eIx:
            case ImageKernelBuiltin::eIy:
                return KernelGpuForm::ePerElement;
            }
        }
        if (binding.type.array || (binding.type.base == KernelBaseType::eString)) {
            if (why) {
                *why = kernelTypeName(binding.type) + " values run on the CPU";
            }

            return KernelGpuForm::eUnsupported;
        }

        return KernelGpuForm::ePerElement;
    }

    KernelGpuForm functionForm(const KernelProgramFunction& function) const override
    {
        if (function.provider != KernelFunctionProvider::eBinding) {
            return KernelGpuForm::eUnsupported;
        }
        const std::string& name = function.signature.name;
        if (name == "sample") {
            return KernelGpuForm::ePerElement;
        }

        return ((name == "ch") || (name == "chf") || (name == "chi") || (name == "chv")) ? KernelGpuForm::eUniform : KernelGpuForm::eUnsupported;
    }

    std::string bufferDeclarations() const override
    {
        std::string s = "layout(std430, set = 0, binding = " + std::to_string(kDestinationBinding) + ") buffer Destination { float v[]; } dst;\n"
            + "struct View { ivec4 bounds; uvec4 place; };\n"
            + "layout(std430, set = 0, binding = " + std::to_string(kFrameBinding) + ") readonly buffer Frame {\n"
                                                                                     "ivec4 window;\nuvec4 dstPlace;\nvec4 positions;\nvec4 cubic;\nuvec4 filtering;\nView views[];\n} frame;\n";
        for (std::size_t k = 0; k < _views.size(); ++k) {
            const std::string n = std::to_string(k);
            s += "layout(std430, set = 0, binding = " + std::to_string(kFirstViewBinding + k) + ") readonly buffer Source" + n + " { float v[]; } src" + n + ";\n";
        }

        return s;
    }

    std::string helperFunctions() const override
    {
        // One return per helper: lavapipe crashes on early ones once they are inlined.
        std::string s = "float viewWord(uint slot, uint index)\n{\nfloat v = 0.0;\nswitch (slot) {\n";
        for (std::size_t k = 0; k < _views.size(); ++k) {
            const std::string n = std::to_string(k);
            s += "case " + n + "u:\nv = src" + n + ".v[index];\nbreak;\n";
        }
        s += "default:\nbreak;\n}\nreturn v;\n}\n";
        s += R"GLSL(
float viewPixel(uint slot, ivec4 bounds, uvec4 place, ivec2 pixel, uint channel)
{
    ivec2 at = place.w == 0u ? max(min(pixel, bounds.zw - 1), bounds.xy) : pixel;
    float v = 0.0;
    if (place.z > channel && all(greaterThanEqual(at, bounds.xy)) && all(lessThan(at, bounds.zw))) {
        uvec2 cell = uvec2(at - bounds.xy);
        v = viewWord(slot, place.x + cell.y * place.y + cell.x * place.z + channel);
    }
    return v;
}
)GLSL";
#ifdef NATRON_HAVE_GPU
        if (_samples) {
            s += kernelimage_glsl;
            s += R"GLSL(
float kImageWord(uint index)
{
    return viewWord(kImageSlot, index);
}

float limitedPosition(int pixel, float position, uint edgeMode)
{
    precise float at = kImageLimit((float(pixel) + 0.5) / frame.positions.x, frame.positions.y, edgeMode, position);
    bool finite = (floatBitsToUint(at) & 0x7F800000u) != 0x7F800000u;
    precise float result = at;
    if (frame.positions.y > 0.0) {
        result = at * frame.positions.x;
    } else if (finite) {
        result = float(pixel) + 0.5;
    }
    return result;
}

vec4 viewSample(uint slot, ivec4 bounds, uvec4 place, ivec2 pixel, float x, float y, uint filterIndex)
{
    float sx = limitedPosition(pixel.x, x, place.w);
    float sy = limitedPosition(pixel.y, y, place.w);
    uint used = frame.positions.y > 0.0 ? filterIndex : 0u;
    return kImageSample(slot, bounds, place.x, place.y, place.z, sx, sy, used, int(frame.filtering.y), frame.cubic.x, frame.cubic.y, place.w);
}
)GLSL";
        }
#endif

        return s;
    }

    std::string mainHead() const override
    {
        std::string s = "uint e = push.first + gl_GlobalInvocationID.x;\nif (e >= push.count) {\nreturn;\n}\n"
                        "uvec2 cell = uvec2(e % uint(frame.window.z), e / uint(frame.window.z));\n"
                        "ivec2 pixel = frame.window.xy + ivec2(cell);\n"
                        "uint place = frame.dstPlace.x + cell.y * frame.dstPlace.y + cell.x * frame.dstPlace.z;\n";
        const std::vector<ImageLayerDesc>& layers = _compiled.layouts[0].layers;
        for (int channel : _copied) {
            std::string value = "0.0";
            for (std::size_t k = 0; k < layers.size(); ++k) {
                if (holdsPlane(layers[k], _target)) {
                    value = pixelText(0, (std::int32_t)k, copiedChannel(layers[k], _target, channel));
                    break;
                }
            }
            s += "dst.v[place + " + std::to_string(channel) + "u] = " + value + ";\n";
        }

        return s;
    }

    std::string loadValue(std::size_t /*index*/,
                          const KernelGpuColumn& column,
                          const KernelProgramBinding& binding) const override
    {
        if (binding.variable.kind == KernelVariableKind::eBuiltin) {
            const auto centre = [](const char* axis) {
                return "((float(pixel." + std::string(axis) + ") + 0.5) / frame.positions.x)";
            };
            switch (ImageKernelBuiltin(binding.variable.id)) {
            case ImageKernelBuiltin::eIx:
                return "int(floor(" + centre("x") + "))";
            case ImageKernelBuiltin::eIy:
                return "int(floor(" + centre("y") + "))";
            case ImageKernelBuiltin::eP:
                return (column.component == 0) ? centre("x") : ((column.component == 1) ? centre("y") : std::string("0.0"));
            default:
                return "0.0";
            }
        }
        const ImageKernelLayerRef ref = resolve(binding.input, binding.name);

        return pixelText(binding.input, ref.layer, (column.component < ref.channels.size()) ? ref.channels[column.component] : -1);
    }

    std::string storeStatement(std::size_t /*index*/,
                               const KernelGpuColumn& column,
                               const KernelProgramBinding& binding,
                               const std::string& value) const override
    {
        const int channel = channelOf(binding, (int)column.component);

        return (channel >= 0) ? "dst.v[place + " + std::to_string(channel) + "u] = " + value + ";\n" : std::string();
    }

    bool callText(const KernelGpuCall& call,
                  std::string& out,
                  std::string* why) const override
    {
        const std::optional<ImageKernelSample> sample = imageKernelSample(call.program, call.instruction);
        if (!sample || (call.results.size() != 4) || (call.arguments.size() < sample->position + 2)) {
            if (why) {
                *why = "needs a literal input, layer and filter";
            }

            return false;
        }
        const ImageKernelLayerRef ref = resolve(sample->input, sample->layer);
        const int view = viewOf(sample->input, ref.layer);
        if (view >= 0) {
            out += "vec4 sampled = viewSample(" + viewArguments(view) + ", pixel, " + call.arguments[sample->position].name + ", " + call.arguments[sample->position + 1].name + ", "
                + (sample->filter ? std::to_string((int)*sample->filter) + "u" : std::string(kRunFilter)) + ");\n";
        }
        for (std::size_t c = 0; c < 4; ++c) {
            const int channel = ref.channels[c];
            out += call.results[c] + " = " + (((view >= 0) && (channel >= 0)) ? "sampled[" + std::to_string(channel) + "]" : std::string("0.0")) + ";\n";
        }

        return true;
    }

private:
    ImageKernelLayerRef resolve(std::int32_t input,
                                const std::string& name) const
    {
        ImageKernelLayerRef ref;
        std::string error;
        if ((input < 0) || ((std::size_t)input >= _compiled.layouts.size()) || !_compiled.layouts[(std::size_t)input].resolve(name, &ref, &error)) {
            return ImageKernelLayerRef();
        }

        return ref;
    }

    int channelOf(const KernelProgramBinding& binding,
                  int component) const
    {
        if ((binding.variable.kind != KernelVariableKind::eAttribute) || (binding.input != 0) || (component >= 4)) {
            return -1;
        }

        return storedChannel(_compiled.layouts[0], binding.name, resolve(0, binding.name), _target, component);
    }

    int viewOf(std::int32_t input,
               std::int32_t layer) const
    {
        for (std::size_t k = 0; k < _views.size(); ++k) {
            if ((layer >= 0) && (_views[k].input == input) && (_views[k].index == (std::size_t)layer)) {
                return (int)k;
            }
        }

        return -1;
    }

    static std::string viewArguments(int view)
    {
        const std::string n = std::to_string(view);

        return n + "u, frame.views[" + n + "].bounds, frame.views[" + n + "].place";
    }

    std::string pixelText(std::int32_t input,
                          std::int32_t layer,
                          int channel) const
    {
        const int view = viewOf(input, layer);

        return ((view >= 0) && (channel >= 0)) ? "viewPixel(" + viewArguments(view) + ", pixel, " + std::to_string(channel) + "u)" : std::string("0.0");
    }

    const ImageKernelCook::Compiled& _compiled;
    ImageLayerDesc _target;
    const std::vector<ImageKernelGpuPlan::View>& _views;
    // The channels of the target the program does not write.
    std::vector<int> _copied;
    bool _samples = false;
};

std::shared_ptr<const ImageKernelGpuPlan>
makePlan(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
         const ImageLayerDesc& target)
{
    std::shared_ptr<ImageKernelGpuPlan> plan = std::make_shared<ImageKernelGpuPlan>();
    plan->compiled = compiled;
    plan->target = target;
    const auto refuse = [&plan](const std::string& reason, const std::string& name) {
        plan->cpuOnlyReason = reason;
        plan->cpuOnlyName = name;

        return plan;
    };
    if ((target.getNumComponents() < 1) || (target.getNumComponents() > 4)) {
        return refuse("the layer '" + target.getLayerID() + "' does not have 1 to 4 channels", target.getLayerID());
    }
    const bool writes = compiled->writes(target);
    plan->program = writes ? compiled->program : std::make_shared<const KernelProgram>();
    for (const KernelProgramBinding& binding : plan->program->bindings) {
        ImageKernelLayerRef ref;
        std::string error;
        if (binding.written && !target.isColorLayer() && compiled->layouts[0].resolve(binding.name, &ref, &error)
            && (storedChannel(compiled->layouts[0], binding.name, ref, target, 0) == 0) && ((int)binding.registers.size() != target.getNumComponents())) {
            return refuse("the layer '" + target.getLayerID() + "' does not have the channels the snippet writes", binding.name);
        }
    }
    for (std::size_t i = 0; i < compiled->layouts.size(); ++i) {
        const std::vector<ImageLayerDesc>& layers = compiled->layouts[i].layers;
        for (const ImageLayerDesc& layer : imageKernelGpuLayers(*compiled, (int)i, target)) {
            if ((layer.getNumComponents() < 1) || (layer.getNumComponents() > 4)) {
                return refuse("the layer '" + layer.getLayerID() + "' does not have 1 to 4 channels", layer.getLayerID());
            }
            plan->views.push_back({ (int)i, (std::size_t)(std::find(layers.begin(), layers.end(), layer) - layers.begin()), layer });
        }
    }
    if (plan->views.size() > kMaxViews) {
        return refuse("it reads more than " + std::to_string(kMaxViews) + " layers", std::string());
    }
    plan->loops = imageKernelLoops(*plan->program);
    plan->kernel = kernelGpuPlan(*plan->program, ImageGpuTarget(*compiled, *plan->program, target, plan->views));

    return refuse(plan->kernel.cpuOnlyReason, plan->kernel.cpuOnlyName);
}

#ifdef NATRON_HAVE_GPU

// The values of a run in the buffer "frame", followed by one FrameView per view. Mirrors
// ImageGpuTarget::bufferDeclarations().
struct FrameValues {
    // The first pixel, then the size, of the window.
    std::array<std::int32_t, 4> window;
    // The first float, the row stride and the pixel stride of the destination, in floats.
    std::array<std::uint32_t, 4> destination;
    // Render pixels per full-resolution pixel, and the sample radius in full-resolution pixels.
    std::array<float, 4> positions;
    // The B and C of a cubic filter.
    std::array<float, 4> cubic;
    // The run's filter and the lobes of a windowed one.
    std::array<std::uint32_t, 4> filtering;
};
static_assert(sizeof(FrameValues) == 80);

struct FrameView {
    std::array<std::int32_t, 4> bounds;
    // The first float, the row stride, the components and the edge mode, 0 to stretch and 1 for black.
    std::array<std::uint32_t, 4> place;
};
static_assert(sizeof(FrameView) == 32);

bool
viewPlace(const GpuImageView& view,
          std::array<std::uint32_t, 4>* place)
{
    const std::uint64_t first = view.byteOffset / sizeof(float);
    const std::uint64_t end = first + (std::uint64_t)std::max(view.rowStrideFloats, 0) * (std::uint64_t)std::max(view.bounds.height(), 0);
    if (end > (std::uint64_t)std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    (*place)[0] = (std::uint32_t)first;
    (*place)[1] = (std::uint32_t)view.rowStrideFloats;
    (*place)[2] = (std::uint32_t)view.nComps;

    return true;
}

std::uint32_t
registerWord(const KernelRegisters& registers,
             const KernelOperand& operand)
{
    if (operand.bank == KernelBank::eInt) {
        return (std::uint32_t)registers.i(operand.reg)[0];
    }
    std::uint32_t word = 0;
    std::memcpy(&word, registers.f(operand.reg), sizeof word);

    return word;
}

// The words of the plan's uniforms. Throws KernelRunError when a parameter cannot be read.
std::vector<std::uint32_t>
uniformWords(const ImageKernelGpuPlan& plan,
             const ImageKernelRunOptions& options)
{
    const KernelProgram& program = *plan.program;
    std::vector<std::uint32_t> words;
    KernelRegisters registers(program);
    const std::int32_t mask = 1;
    for (const KernelGpuUniform& uniform : plan.kernel.uniforms) {
        if (uniform.binding >= 0) {
            double value = 0.;
            switch (ImageKernelBuiltin(program.bindings[(std::size_t)uniform.binding].variable.id)) {
            case ImageKernelBuiltin::eRes:
                value = options.resolution[uniform.result];
                break;
            case ImageKernelBuiltin::eFrame:
                value = options.frame;
                break;
            case ImageKernelBuiltin::eTime:
                value = options.time;
                break;
            default:
                break;
            }
            registers.f(uniform.operand.reg)[0] = (float)value;
            words.push_back(registerWord(registers, uniform.operand));
            continue;
        }
        const KernelInstruction& in = program.instructions[(std::size_t)uniform.instruction];
        const std::span<const KernelOperand> operands(program.operands.data() + in.operandBegin, in.operandCount);
        const std::size_t resultCount = (std::size_t)std::max(in.b, 0);
        const KernelProgramFunction& function = program.functions[(std::size_t)in.imm];
        const std::string* name = (operands.size() > resultCount) ? kernelConstantString(program, operands[resultCount]) : nullptr;
        const std::string error = name ? geoKernelParameterError(options.parameters, function.signature.name, *name) : std::string("a parameter needs a literal name");
        if (!error.empty()) {
            throw KernelRunError(error);
        }
        const KernelCall call { program, (std::uint32_t)uniform.instruction, function, registers, &mask, 1, operands.subspan(0, resultCount), operands.subspan(resultCount) };
        geoKernelReadParameter(call, options.parameters->find(*name)->second);
        words.push_back(registerWord(registers, uniform.operand));
    }

    return words;
}

// The least backward jumps a pixel may take; bands shrink until it can.
constexpr std::uint64_t kMinJumpBudget = 4096;

// The backward jumps a band may take in all, in batchWork() units: a jump costs a few
// instructions, so this keeps a band of runaway loops well inside the submit timeout.
constexpr std::uint64_t kJumpsPerBatchWork = 4;

struct Banding {
    // Pixels per dispatch, whole rows when more than one row fits.
    std::uint64_t pixels = kKernelGpuGroupSize;
    std::uint64_t pixelWork = 1;
    std::uint32_t jumpBudget = kKernelGpuJumpBudget;
};

Banding
banding(const ImageKernelGpuPlan& plan,
        const ImageKernelRunOptions& options,
        std::uint64_t batchWork)
{
    Banding b;
    std::uint64_t reads = 0;
    for (const KernelInstruction& instruction : plan.program->instructions) {
        if (const std::optional<ImageKernelSample> sample = imageKernelSample(*plan.program, instruction)) {
            Resampler::FilterSpec filter = options.filter;
            filter.filter = sample->filter.value_or(filter.filter);
            const double taps = (options.sampleRadius > 0.) ? std::ceil(2. * Resampler::filterRoIExpansion(filter)) + 1. : 1.;
            reads += (std::uint64_t)(taps * taps);
        }
    }
    b.pixelWork = geoKernelGpuElementWork(*plan.program, plan.kernel) + reads;
    std::uint64_t n = std::max<std::uint64_t>(batchWork / b.pixelWork, 1);
    // Every jump may repeat all the reads. A test may lift the limit on a batch altogether.
    const std::uint64_t jumps = std::min<std::uint64_t>(batchWork, std::uint64_t(1) << 48) * kJumpsPerBatchWork / std::max<std::uint64_t>(reads, 1);
    if (plan.loops) {
        n = std::min<std::uint64_t>(n, std::max<std::uint64_t>(jumps / kMinJumpBudget, 1));
    }
    n = std::min<std::uint64_t>(n, std::uint64_t(65535) * kKernelGpuGroupSize);
    n = std::max<std::uint64_t>(n - n % kKernelGpuGroupSize, kKernelGpuGroupSize);
    const std::uint64_t width = (std::uint64_t)options.window.width();
    b.pixels = (n > width) ? n - n % width : n;
    if (plan.loops) {
        b.jumpBudget = (std::uint32_t)std::clamp<std::uint64_t>(jumps / n, kMinJumpBudget, kKernelGpuJumpBudget);
    }

    return b;
}

bool
uploadWords(gpu::GpuRecordContext& context,
            std::span<const std::byte> bytes,
            gpu::GpuBuffer** buffer)
{
    return context.scratch(bytes.size(), *buffer) && *buffer && context.updateBuffer(**buffer, 0, bytes);
}

#endif // NATRON_HAVE_GPU

} // namespace

std::vector<ImageLayerDesc>
imageKernelGpuLayers(const ImageKernelCook::Compiled& compiled,
                     int input,
                     const ImageLayerDesc& plane)
{
    std::vector<ImageLayerDesc> layers;
    if ((input < 0) || ((std::size_t)input >= compiled.layouts.size())) {
        return layers;
    }
    if (input == 0) {
        const std::vector<ImageLayerDesc>& present = compiled.layouts[0].layers;
        const auto found = std::find_if(present.begin(), present.end(), [&plane](const ImageLayerDesc& layer) { return holdsPlane(layer, plane); });
        if (found != present.end()) {
            layers.push_back(*found);
        }
    }
    if (compiled.writes(plane)) {
        for (const ImageLayerDesc& layer : compiled.inputs[(std::size_t)input].layers) {
            if (std::find(layers.begin(), layers.end(), layer) == layers.end()) {
                layers.push_back(layer);
            }
        }
    }

    return layers;
}

bool
imageKernelLoops(const KernelProgram& program)
{
    for (std::size_t k = 0; k < program.instructions.size(); ++k) {
        const KernelInstruction& in = program.instructions[k];
        if (((in.op == KernelOp::eJump) || (in.op == KernelOp::eJumpIfNone)) && (in.imm >= 0) && ((std::size_t)in.imm <= k)) {
            return true;
        }
    }

    return false;
}

std::shared_ptr<const ImageKernelGpuPlan>
ImageKernelGpuPlans::plan(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                          const ImageLayerDesc& target) const
{
    const auto find = [&]() -> std::shared_ptr<const ImageKernelGpuPlan> {
        for (const std::shared_ptr<const ImageKernelGpuPlan>& plan : _plans) {
            if ((plan->compiled == compiled) && (plan->target == target)) {
                return plan;
            }
        }

        return nullptr;
    };
    {
        std::lock_guard<std::mutex> lock(_lock);
        if (const std::shared_ptr<const ImageKernelGpuPlan> known = find()) {
            return known;
        }
    }
    const std::shared_ptr<const ImageKernelGpuPlan> made = makePlan(compiled, target);

    std::lock_guard<std::mutex> lock(_lock);
    if (const std::shared_ptr<const ImageKernelGpuPlan> known = find()) {
        return known;
    }
    _plans.erase(std::remove_if(_plans.begin(), _plans.end(), [&compiled](const std::shared_ptr<const ImageKernelGpuPlan>& plan) { return plan->compiled != compiled; }), _plans.end());
    _plans.push_back(made);

    return made;
}

namespace {
std::mutex gSourceLock;
std::function<std::string(const std::string&)> gSourceReplacement;
} // namespace

std::string
imageKernelGpuSource(const ImageKernelGpuPlan& plan)
{
    std::function<std::string(const std::string&)> replace;
    {
        std::lock_guard<std::mutex> lock(gSourceLock);
        replace = gSourceReplacement;
    }

    return replace ? replace(plan.kernel.source) : plan.kernel.source;
}

void
setImageKernelGpuSourceForTests(std::function<std::string(const std::string&)> replace)
{
    std::lock_guard<std::mutex> lock(gSourceLock);
    gSourceReplacement = std::move(replace);
}

StatusEnum
recordImageKernelGpu(const ImageKernelGpuPlan& plan,
                     const GpuRenderArgs& args,
                     const ImageKernelRunOptions& options,
                     const ImageKernelGpuInputs& inputs,
                     const GpuImageView& destination,
                     std::function<void()> onOverrun)
{
#ifdef NATRON_HAVE_GPU
    const RectI& window = options.window;
    const int nComps = plan.target.getNumComponents();
    if (!plan.runsOnGpu() || window.isNull() || (inputs.views.size() != plan.views.size()) || !PassExec::isUsableGpuView(destination, nComps) || !destination.bounds.contains(window)) {
        return eStatusFailed;
    }
    const std::uint64_t count = (std::uint64_t)window.width() * (std::uint64_t)window.height();
    if (count > (std::uint64_t)std::numeric_limits<std::uint32_t>::max() - std::uint64_t(65536) * kKernelGpuGroupSize) {
        return eStatusFailed;
    }

    FrameValues values {};
    values.window = { window.x1, window.y1, window.width(), window.height() };
    if (!viewPlace(PassExec::cropGpuView(destination, window), &values.destination)) {
        return eStatusFailed;
    }
    values.positions = { (float)options.scale.toOfxPointD().x, (float)std::max(0., options.sampleRadius), 0.f, 0.f };
    values.cubic = { (float)options.filter.B, (float)options.filter.C, 0.f, 0.f };
    values.filtering = { (std::uint32_t)options.filter.filter, (std::uint32_t)options.filter.lobes, 0u, 0u };
    std::vector<std::byte> frameBytes(sizeof(FrameValues) + std::max<std::size_t>(plan.views.size(), 1) * sizeof(FrameView));
    std::memcpy(frameBytes.data(), &values, sizeof values);
    for (std::size_t k = 0; k < plan.views.size(); ++k) {
        const GpuImageView& view = inputs.views[k];
        FrameView packed {};
        if (view.buffer && !view.bounds.isNull()) {
            if (!PassExec::isUsableGpuView(view, plan.views[k].layer.getNumComponents()) || !viewPlace(view, &packed.place)) {
                return eStatusFailed;
            }
            packed.bounds = { view.bounds.x1, view.bounds.y1, view.bounds.x2, view.bounds.y2 };
        }
        packed.place[3] = (inputs.edgeModes[(std::size_t)plan.views[k].input] == EdgeMode::Black) ? 1u : 0u;
        std::memcpy(frameBytes.data() + sizeof values + k * sizeof packed, &packed, sizeof packed);
    }

    std::vector<std::uint32_t> uniforms;
    try {
        uniforms = uniformWords(plan, options);
    } catch (const KernelRunError&) {
        return eStatusFailed;
    }
    uniforms.resize(std::max<std::size_t>(uniforms.size(), 1), 0u);

    gpu::GpuRecordContext& context = args.context;
    std::shared_ptr<gpu::GpuKernel> kernel;
    if (!context.runtimeKernel(imageKernelGpuSource(plan), gpu::ShaderStage::Compute, "main", kernel) || !kernel) {
        return eStatusFailed;
    }
    gpu::GpuBuffer* frame = nullptr;
    gpu::GpuBuffer* uniform = nullptr;
    gpu::GpuBuffer* status = nullptr;
    if (!uploadWords(context, frameBytes, &frame) || !uploadWords(context, std::as_bytes(std::span(uniforms)), &uniform) || !context.scratch(sizeof(std::uint32_t), status) || !status
        || !context.fillBuffer(*status, sizeof(std::uint32_t), 0u)) {
        return eStatusFailed;
    }

    std::vector<gpu::GpuBinding> bindings;
    for (const gpu::GpuKernelBinding& declared : kernel->bindings()) {
        const gpu::GpuBuffer* buffer = nullptr;
        switch (declared.binding) {
        case kDestinationBinding:
            buffer = destination.buffer;
            break;
        case kUniformBinding:
            buffer = uniform;
            break;
        case kStatusBinding:
            buffer = status;
            break;
        case kFrameBinding:
            buffer = frame;
            break;
        default:
            if (declared.binding - kFirstViewBinding < inputs.views.size()) {
                buffer = inputs.views[declared.binding - kFirstViewBinding].buffer;
            }
            // The shader reads nothing of a view with no components.
            buffer = buffer ? buffer : frame;
            break;
        }
        bindings.push_back(gpu::GpuBinding::storage(declared.binding, *buffer));
    }

    const Banding bands = banding(plan, options, context.batchWork());
    for (std::uint64_t first = 0; first < count; first += bands.pixels) {
        const std::uint64_t pixels = std::min(bands.pixels, count - first);
        const std::array<std::uint32_t, 4> push { (std::uint32_t)first, (std::uint32_t)(first + pixels), (std::uint32_t)count, bands.jumpBudget };
        static_assert(sizeof(push) == kKernelGpuPushBytes);
        if (!context.dispatchBindings(kernel, bindings, std::as_bytes(std::span(push)), { (std::uint32_t)pixels, 1, 1 })) {
            return eStatusFailed;
        }
        context.computeBarrier();
        if (!context.chargeWork(pixels * bands.pixelWork)) {
            return eStatusFailed;
        }
    }

    if (plan.loops && !args.rejectResultIfSet(*status, 1, "a loop of the snippet ran past the GPU iteration budget", std::move(onOverrun))) {
        return eStatusFailed;
    }

    return eStatusOK;
#else
    (void)plan;
    (void)args;
    (void)options;
    (void)inputs;
    (void)destination;
    (void)onOverrun;

    return eStatusFailed;
#endif
} // recordImageKernelGpu

NATRON_NAMESPACE_EXIT
