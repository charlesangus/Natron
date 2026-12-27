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

#ifndef NATRON_TESTS_SCENE_MTLXPARITY_H
#define NATRON_TESTS_SCENE_MTLXPARITY_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

namespace MtlxParity {
/**
 * @brief What feeds one input of the node under test: a MaterialX value string, or a geometric
 * stream times `scale`. Streams are converted to the input's type when it differs.
 **/
struct Binding {
    enum Kind {
        eConstant,
        ePosition, // object-space position, vector3
        eTexcoord, // texcoord index 0, vector2
    };

    Kind kind = eConstant;
    std::string value;
    float scale = 1.f;
    float offset = 0.f; // added to every channel after the scale

    static Binding constant(const std::string& valueString);
    static Binding position(float scale = 1.f);
    static Binding texcoord(float scale = 1.f, float offset = 0.f);
};

/**
 * @brief The sample grid. Pixel (x, y), y counted from the bottom row, samples texcoord
 * uvMin + (uvMax - uvMin) * ((x + 0.5) / width, (y + 0.5) / height) and object-space position
 * (2 (x + 0.5) / width - 1, 2 (y + 0.5) / height - 1, 0), whatever the texcoord range.
 **/
struct Grid {
    int width = 64;
    int height = 64;
    float uvMin[2] = { 0.f, 0.f };
    float uvMax[2] = { 1.f, 1.f };
};

/**
 * @brief One atomic nodedef evaluated with fixed input bindings. `output` names the nodedef
 * output to read; empty reads its only output. Unbound inputs take the nodedef's defaults.
 **/
struct Case {
    std::string nodeDef;
    std::string output;
    std::map<std::string, Binding> inputs;
    Grid grid;
};

/**
 * @brief Float pixels, row-major from the bottom row, `channels` values per pixel.
 **/
struct Image {
    int width = 0;
    int height = 0;
    int channels = 0;
    std::vector<float> pixels;

    float at(int x,
             int y,
             int channel) const
    {
        return pixels[((std::size_t)y * (std::size_t)width + (std::size_t)x) * (std::size_t)channels + (std::size_t)channel];
    }
};

/**
 * @brief The largest difference and where it is. `ok` when it is within the tolerance; `error`
 * is set instead when either image is empty, the sizes differ or a side failed to render.
 **/
struct Comparison {
    bool ok = false;
    double maxAbsDiff = 0.;
    int x = 0;
    int y = 0;
    int channel = 0;
    float reference = 0.f;
    float candidate = 0.f;
    // Every channel of both images at (x, y), the first referenceChannels and candidateChannels of them valid.
    float referencePixel[4] = { 0.f, 0.f, 0.f, 0.f };
    float candidatePixel[4] = { 0.f, 0.f, 0.f, 0.f };
    int referenceChannels = 0;
    int candidateChannels = 0;
    // Pixels with a compared channel beyond the tolerance.
    int pixelsOver = 0;
    std::string error;
};

std::string describe(const Comparison& comparison);

/**
 * @brief Compares the first `channels` channels of each pixel; either image may carry more. `ok`
 * allows up to strayPixels pixels beyond the tolerance.
 **/
Comparison compareImages(const Image& reference,
                         const Image& candidate,
                         int channels,
                         double tolerance,
                         int strayPixels = 0);

/**
 * @brief The absolute tolerance a backend is held to per nodedef, `fallback` for the others.
 **/
struct Tolerances {
    double fallback = 1e-5;
    std::map<std::string, double> perNode;
    // For a renderer whose card emits nothing for a negative value: the reference is floored at 0, so
    // a node that goes negative is held to its result only where that result is not.
    bool negativeShownAsZero = false;
    // How many pixels of a nodedef may exceed its tolerance, for a shader that differs only along an
    // edge one or two pixels wide; the rest of the card is still held to the tolerance.
    std::map<std::string, int> strayPixels;

    double of(const std::string& nodeDef) const;
    int strayPixelsOf(const std::string& nodeDef) const;
};

/**
 * @brief MaterialX's own GLSL render of a case, in texture space on an offscreen GLX context it
 * makes on $DISPLAY. Uses no Natron renderer.
 **/
class ReferenceEvaluator {
public:
    /**
     * @brief Loads the MaterialX libraries on USD's MaterialX search path.
     **/
    ReferenceEvaluator();
    ~ReferenceEvaluator();

    ReferenceEvaluator(const ReferenceEvaluator&) = delete;
    ReferenceEvaluator& operator=(const ReferenceEvaluator&) = delete;

    /**
     * @brief Whether a GL context can be made, `error` saying why not. A missing X display is
     * reported here rather than at evaluate(), where MaterialX would exit the process.
     **/
    bool available(std::string* error);

    /**
     * @brief Renders `parityCase` into `out`, one channel per component of the output's type.
     * False with `error` set when the case is invalid or the render fails.
     **/
    bool evaluate(const Case& parityCase,
                  Image* out,
                  std::string* error);

    /**
     * @brief Writes `directory`/parity.mtlx, the case's node driving the emission of an unlit
     * surface in material /MaterialX/Materials/ParityMaterial, and `directory`/parity.usda, an
     * orthographic camera kParityCamera framing exactly a card over [-1, 1]^2 at z = 0 whose st
     * spans the grid's texcoord range, bound to that material. Rendered at the grid's size, the
     * card's pixels sample what evaluate() samples. Outputs other than color3 reach the emission
     * through MaterialX's convert nodes, so a backend sees at most three channels of them.
     **/
    bool writeCardScene(const Case& parityCase,
                        const std::string& directory,
                        std::string* usdaPath,
                        std::string* error);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

extern const char kParityCamera[];

/**
 * @brief Renders the case's card scene through USDRead -> USDRenderSettings -> USDRender, with
 * the Renderer menu set to `rendererId` (left at its default when empty), into an RGBA `out`.
 * The nodes are created in `app`'s project and left there.
 **/
bool renderCard(ReferenceEvaluator& evaluator,
                const AppInstancePtr& app,
                const Case& parityCase,
                const std::string& rendererId,
                Image* out,
                std::string* error);

/**
 * @brief Evaluates the case on both sides and compares the channels both carry, held to
 * `tolerances.of(parityCase.nodeDef)`, after flooring the reference when
 * `tolerances.negativeShownAsZero` is set.
 **/
Comparison compareThroughUSDRender(ReferenceEvaluator& evaluator,
                                   const AppInstancePtr& app,
                                   const Case& parityCase,
                                   const std::string& rendererId,
                                   const Tolerances& tolerances);
} // namespace MtlxParity

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_MTLXPARITY_H
