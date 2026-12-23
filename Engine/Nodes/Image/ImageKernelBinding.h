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

#ifndef Engine_Nodes_Image_ImageKernelBinding_h
#define Engine_Nodes_Image_ImageKernelBinding_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Global/EdgeMode.h"

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelRunner.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"

NATRON_NAMESPACE_ENTER

/** @brief The layer a name stands for in an ImageKernelLayout. */
struct ImageKernelLayerRef {
    // Index into ImageKernelLayout::layers, or -1 when the input has no such layer.
    std::int32_t layer = -1;
    // The components the name holds, 0 for a missing layer that is not a colour name.
    int components = 0;
    bool color = false;
    // The layer's channel holding each of the first four components, -1 for one that reads zero.
    std::array<int, 4> channels { -1, -1, -1, -1 };
};

/**
 * @brief The layers of one input. The colour layer, if any, comes as its storage plane.
 **/
struct ImageKernelLayout {
    std::vector<ImageLayerDesc> layers;

    /**
     * @brief Finds the layer name stands for. rgba, rgb, Cd (the same as rgb), alpha and xy are
     * always the colour layer's channels, xy only of a colour layer holding just those. Any other
     * name is matched exactly first, then against the layer names with each character an
     * identifier cannot hold read as '_'. Returns false, with error set, when several layers match
     * that way; a missing layer is not an error.
     **/
    bool resolve(std::string_view name, ImageKernelLayerRef* ref, std::string* error) const;

    /** @brief Equal for layouts a program compiles the same against. */
    std::string key() const;
};

/** @brief What KernelVariable::id holds for a builtin of ImageKernelBinding. */
enum class ImageKernelBuiltin : std::int32_t {
    eP,
    eIx,
    eIy,
    eRes,
    eFrame,
    eTime,
};

/**
 * @brief Exposes the pixels of a node's inputs to the kernel language, for a run over the pixels
 * of a window. layouts holds one entry per input of the node, empty for an unconnected one.
 *
 * Positions are in full-resolution pixels whatever the render scale, so a proxy render and a full
 * one agree: @P (vector) is the pixel's centre, with z 0, @ix @iy (int) its floor, and @res
 * (vector2) the size of the full-resolution format. @Frame and @Time are floats. These builtins
 * hide a layer of the same name, which sample() still reads.
 *
 * @name is the layer of input 0 that name resolves to (ImageKernelLayout::resolve()), a float,
 * vector2, vector or vector4 by its channel count: @rgba is a vector4, @Cd and @rgb its rgb.
 * A channel or layer the input lacks reads zero, and writing a missing layer asks for it to be
 * created with the written type's channels. Two colour names sharing channels cannot both be used
 * when either is written. @opinputN_name reads the same pixel of input N, and is read-only.
 *
 * sample(input[, "layer"], P[, "filter"]) is a vector4: the layer, rgba by default, read at the
 * full-resolution position P, its first channels in order and zero for those it lacks. The
 * filter is one of the Resampler::filterOptions() IDs, the run's own by default. See
 * ImageKernelRunOptions::sampleRadius for how far from the pixel it reads.
 *
 * Parameter readers: ch chf chi chv chs chramp, as GeoKernelBinding has them.
 **/
class ImageKernelBinding : public KernelBinding {
public:
    /** @brief layouts and parameters, when given, must outlive the binding. */
    explicit ImageKernelBinding(std::span<const ImageKernelLayout> layouts,
                                const GeoKernelParameters* parameters = nullptr);

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override;
    std::optional<KernelType> attributeType(std::string_view name, std::int32_t input) const override;
    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override;
    std::string checkAttributes(const KernelAttributeRequest& request,
                                std::span<const KernelAttributeRequest> bound) const override;
    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override;
    std::string checkLiteralArgument(const KernelFunctionSignature& function,
                                     std::size_t argument,
                                     const KernelLiteral& value) const override;
    std::string checkCall(const KernelFunctionSignature& function,
                          std::span<const KernelLiteral> arguments) const override;

private:
    std::span<const ImageKernelLayout> _layouts;
    const GeoKernelParameters* _parameters;
};

/** @brief The literal arguments of one sample() call. */
struct ImageKernelSample {
    std::int32_t input = 0;
    std::string layer;
    // Nothing for the run's own filter.
    std::optional<Resampler::FilterEnum> filter;
    // The operand of the call's arguments holding P.x, followed by P.y and P.z.
    std::size_t position = 0;
};

/**
 * @brief The sample() call instruction makes in a program compiled against ImageKernelBinding, or
 * nothing when it is any other instruction.
 **/
std::optional<ImageKernelSample> imageKernelSample(const KernelProgram& program,
                                                   const KernelInstruction& instruction);

/** @brief Whether a program compiled against ImageKernelBinding reads @Frame or @Time. */
bool imageKernelReadsTime(const KernelProgram& program);

/**
 * @brief Limits *position, along one axis, to within radius of centre, all in full-resolution
 * pixels. False when the read is black: the position is not finite, or lies further out under
 * EdgeMode::Black. Under EdgeMode::Stretch it moves to the nearest allowed position.
 **/
bool imageKernelLimitPosition(double centre, double radius, EdgeMode edgeMode, double* position);

/** @brief The pixels of one input, at the render scale. */
struct ImageKernelSource {
    // One per layer of the input's layout; a missing source reads as zero.
    std::vector<Resampler::SourceImage> images;
    EdgeMode edgeMode = EdgeMode::Black;
};

/**
 * @brief A buffer receiving a layer of the output over at least the run's window, laid out as a
 * Resampler::SourceImage of layer's channels.
 **/
struct ImageKernelTarget {
    // The colour storage plane, a layer of input 0, or a layer named as the program writes it.
    ImageLayerDesc layer;
    float* data = nullptr;
    RectI bounds;
    std::size_t rowStride = 0;
};

struct ImageKernelRunOptions {
    // The pixels to compute, at scale.
    RectI window;
    RenderScale scale;
    /*
     * How far from the pixel, along each axis and in full-resolution pixels, sample() may read.
     * A position further out follows the input's edge mode: black for Black, the nearest allowed
     * position for Stretch. At 0 the only position allowed is the pixel's own, which reads
     * unfiltered, so the run needs no more of its inputs than the window; otherwise it needs the
     * radius plus Resampler::filterRoIExpansion() around it. The limit is per pixel so that results
     * do not depend on how the frame is tiled.
     */
    double sampleRadius = 0.;
    // sample()'s filter when the call names none. A call naming one takes only its parameters.
    Resampler::FilterSpec filter;
    // The full-resolution format's size, for @res.
    std::array<double, 2> resolution { 0., 0. };
    double frame = 0.;
    double time = 0.;
    // 0 uses the current thread budget.
    int threads = 0;
    std::function<bool()> aborted;
    // What the ch functions read; must outlive the run.
    const GeoKernelParameters* parameters = nullptr;
};

/**
 * @brief Runs a program compiled against ImageKernelBinding(layouts) once per pixel of the window,
 * in parallel over its rows. sources goes with layouts, one entry per input. Channels of a target
 * the program does not write copy the same layer of input 0. What the program writes to a layer
 * or channel no target holds is dropped. Targets must not overlap the sources.
 **/
KernelRunResult imageKernelRun(const KernelProgram& program,
                               std::span<const ImageKernelLayout> layouts,
                               std::span<const ImageKernelSource> sources,
                               std::span<const ImageKernelTarget> targets,
                               const ImageKernelRunOptions& options);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Image_ImageKernelBinding_h
