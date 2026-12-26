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

#ifndef Engine_Ai_Segmentation_h
#define Engine_Ai_Segmentation_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelPackage.h"
#include "Engine/Ai/Tensor.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One prompt of an interactive segmentation, in pixels of the encoded image: x to the right,
 * y down, pixel j covering [j - 0.5, j + 0.5).
 **/
struct SegmentationPoint {
    enum Label {
        eLabelNegative = 0,
        eLabelPositive = 1,
        // A box is sent as its two corners, which only SAM models understand.
        eLabelBoxTopLeft = 2,
        eLabelBoxBottomRight = 3,
    };

    float x = 0.f;
    float y = 0.f;
    int label = eLabelPositive;
};

// A box prompt, in the coordinates of SegmentationPoint.
struct SegmentationBox {
    float x1 = 0.f;
    float y1 = 0.f;
    float x2 = 0.f;
    float y2 = 0.f;
};

/**
 * @brief How large the image a segmentation runs on is, against the image the user works on: a
 * fraction of it, or its long edge capped at a number of pixels. Never larger than the image.
 **/
enum class SegmentationResolution {
    eFull = 0,
    eHalf,
    eQuarter,
    e1K,
    e2K,
    e4K,
};

/**
 * @brief What an encoding belongs to: the node and state of the image, its frame, the model and
 * the resolution the image was encoded at.
 **/
struct SegmentationKey {
    uint64_t imageHash = 0;
    double frame = 0.;
    std::string modelId;
    SegmentationResolution resolution = SegmentationResolution::eFull;

    bool operator==(const SegmentationKey& other) const
    {
        return (imageHash == other.imageHash) && (frame == other.frame) && (modelId == other.modelId) && (resolution == other.resolution);
    }
};

/**
 * @brief Moving between the image the user works on and the smaller one a segmentation runs on.
 * Pixel grids put pixel j's centre at j, as SegmentationPoint does.
 **/
namespace SegmentationScaling {
// The size width x height is segmented at under resolution: at least 1 x 1, at most the image.
void inferenceSize(int width, int height, SegmentationResolution resolution, int* outWidth, int* outHeight);

// A coordinate on a grid of srcSize pixels, on a grid of dstSize pixels spanning the same extent.
float mapCoordinate(float v, int srcSize, int dstSize);

/**
 * @brief Resamples interleaved float pixels, channels per pixel, onto dstWidth x dstHeight: an
 * area average along an axis that shrinks, bilinear along one that grows. Rows stay in order.
 **/
std::vector<float> resample(const float* src, int srcWidth, int srcHeight, int channels, int dstWidth, int dstHeight);

// Bilinear upsampling of a soft mask, so that its thresholded edge stays smooth.
std::vector<float> upsampleMask(const std::vector<float>& mask, int srcWidth, int srcHeight, int dstWidth, int dstHeight);
} // namespace SegmentationScaling

/**
 * @brief The constant half of SAM's prompt encoder, read from a package's prompt-encoder weights
 * file: little-endian, "NPEW", uint32 version (1), embedDim, numFrequencies, numLabels, then float32
 * gaussian, pointEmbeddings and notAPoint.
 **/
struct SamPromptWeights {
    int embedDim = 0;
    int numFrequencies = 0;
    int numLabels = 0;
    // The random Fourier matrix, [2][numFrequencies] row-major.
    std::vector<float> gaussian;
    // [numLabels][embedDim], one row per SegmentationPoint::Label.
    std::vector<float> pointEmbeddings;
    // [embedDim]
    std::vector<float> notAPoint;
};

/**
 * @brief The prompt tensors segmentation decoders take, computed on the host so that the decoders
 * see a fixed number of prompt slots. Every function throws AiError on bad input.
 **/
namespace SegmentationPrompts {
inline constexpr int kSamDefaultSlots = 32;
// Live not-a-point slots after the prompts, which the original decoders always saw.
inline constexpr int kSamNotAPointSlots = 2;
// What Segmenter::segment() may add to the user's prompts: two peak points and a box.
inline constexpr int kSamRefinementSlots = 4;
inline constexpr float kSamPaddingBias = -1e4f;
inline constexpr int kSamLabels = 4;
inline constexpr int kSegNextDefaultClickRadius = 5;

SamPromptWeights parseSamWeights(const std::vector<uint8_t>& bytes, const std::string& source);
SamPromptWeights readSamWeights(const std::string& path);

/**
 * @brief SAM's sparse_embeddings [1, slots, embedDim] and sparse_bias [1, slots] for points in
 * encoded-image pixels, which scale maps to the inputSize model input. The points fill the first
 * slots, then not-a-point slots follow; the points and the next kSamNotAPointSlots are live (bias
 * 0), the rest padding (bias kSamPaddingBias). Throws when the points do not fit.
 **/
void encodeSam(const std::vector<SegmentationPoint>& points,
               const SamPromptWeights& weights,
               int slots,
               int inputSize,
               float scale,
               Tensor* embeddings,
               Tensor* bias);

/**
 * @brief SegNext's click_maps [1, 2, size, size]: channel 0 is 1 within radius model pixels of a
 * positive point, channel 1 of a negative one, matching the float32 reference bit for bit.
 **/
Tensor segNextClickMaps(const std::vector<SegmentationPoint>& points, int size, int radius, float scale);

// What a SAM model refusing more than limit user prompt slots says.
std::string tooManyPromptsMessage(int limit);
} // namespace SegmentationPrompts

/**
 * @brief Click-to-segment with a two-graph model of darktable-ai's "mask" task (SegNext or SAM 2.1):
 * the heavy encoder runs once per image and its outputs are kept, then the light decoder turns each
 * set of prompts into a mask. Ported from darktable's src/common/ai/segmentation.c.
 *
 * The encoder runs on the device Preferences choose, the decoder always on the CPU, and on the encoder's engine and in its format. Every
 * method may be called from any thread; calls are serialised.
 **/
class Segmenter {
public:
    enum class Arch {
        // Multi-mask with predicted IoU, logit output, low-resolution mask feedback, box prompts.
        eSam,
        // One probability mask, full-resolution mask feedback, points only.
        eSegNext,
    };

    // How many encodings stay cached; past it the least recently used is dropped.
    static constexpr std::size_t kCacheCapacity = 4;

    // The two graphs of a model and the options each opens with.
    struct Graphs {
        std::string encoderPath;
        std::string decoderPath;
        AiSessionOptions encoderOptions;
        // The CPU.
        AiSessionOptions decoderOptions;
        /**
         * @brief The decoder's installed ONNX counterpart when decoderPath is an ncnn graph, opened
         * instead of it when the encoder finds no GPU and runs its own counterpart. Empty otherwise.
         **/
        std::string decoderOnnxPath;

        bool operator==(const Graphs& other) const;
        bool operator!=(const Graphs& other) const
        {
            return !(*this == other);
        }
    };

    /**
     * @brief The graphs among files, a model's files in the format InferenceSession::formatFor()
     * picked for entry, chosen by selectModelFiles(), each with the options
     * AiSessionOptions::forModel() gives it: the encoder's as the preferences
     * give them, and for the decoder the CPU. Throws AiError when either graph is missing.
     **/
    static Graphs route(const AiModelEntry& entry,
                        const std::vector<std::string>& files);

    /**
     * @brief Opens both graphs: the encoder with graphs.encoderOptions, then the decoder with
     * graphs.decoderOptions on the engine the encoder opened on, and from graphs.decoderOnnxPath
     * when the encoder fell back to its ONNX counterpart, so that both halves run in one format.
     * config gives the architecture ("sam2", "sam" or "segnext") and the input_size,
     * prev_mask_size, prompt_points, prompt_encoder (a SAM weights file beside the decoder) and
     * click_radius attributes. A null backend means InferenceBackend::forModel() for the encoder.
     * Throws AiError when a graph cannot be opened, or does not have the inputs and outputs of a
     * segmentation decoder taking host-encoded prompts, or the weights file is missing or
     * malformed, or the architecture is not a segmentation one, or the encoder fell back to ONNX
     * and the decoder has no ONNX counterpart.
     **/
    Segmenter(const Graphs& graphs,
              const ModelConfig& config,
              const std::shared_ptr<const InferenceBackend>& backend = std::shared_ptr<const InferenceBackend>());

    // As above, for a pair of one format with no counterparts, the decoder on the CPU.
    Segmenter(const std::string& encoderPath,
              const std::string& decoderPath,
              const ModelConfig& config,
              const AiSessionOptions& encoderOptions,
              const std::shared_ptr<const InferenceBackend>& backend = std::shared_ptr<const InferenceBackend>());

    ~Segmenter();

    Segmenter(const Segmenter&) = delete;
    Segmenter& operator=(const Segmenter&) = delete;

    // The architecture config.json names, or throws AiError.
    static Arch archFromConfig(const ModelConfig& config);

    /**
     * @brief How many prompt slots the user may fill, a box taking two, or 0 for no limit. Throws
     * AiError for an architecture that is not a segmentation one.
     **/
    static int userPromptLimit(const ModelConfig& config);

    /**
     * @brief The encoder and decoder graphs among a resolved package's files, found by file stem
     * (encoder.onnx, encoder.ncnn.param) whatever their order. Throws AiError when either is missing.
     **/
    static void selectModelFiles(const std::vector<std::string>& files,
                                 std::string* encoderPath,
                                 std::string* decoderPath);

    Arch arch() const
    {
        return _arch;
    }

    bool supportsBoxes() const
    {
        return _arch == Arch::eSam;
    }

    // The longest side the encoder sees.
    int inputSize() const
    {
        return _inputSize;
    }

    // The side of the square mask the decoder is fed back.
    int prevMaskSize() const
    {
        return _prevMaskDim;
    }

    // The sessions the graphs opened as, after any fallback to an ONNX counterpart or the CPU.
    std::shared_ptr<InferenceSession> encoderSession() const;
    std::shared_ptr<InferenceSession> decoderSession() const;

    // The graphs the segmenter was made from, before any fallback.
    const Graphs& graphs() const
    {
        return _graphs;
    }

    /**
     * @brief Makes key's encoding the current one, running the encoder on rgb8 (packed RGB, width x
     * height, top row first, display-referred sRGB) only when the cache does not hold it. Returns
     * whether the cache held it. A GPU encoder that runs out of memory hands over to the CPU, as
     * aiOpenCpuFallback() picks it, for this and every later encoding: the decoder follows it into
     * its format, and the encodings cached so far are dropped. Throws what InferenceSession::run()
     * throws.
     **/
    bool encode(const uint8_t* rgb8,
                int width,
                int height,
                const SegmentationKey& key,
                const AiAbortPredicate& abort = AiAbortPredicate());

    // Makes key's encoding current when cached, counting a hit. Returns whether it was.
    bool select(const SegmentationKey& key);

    bool isCached(const SegmentationKey& key) const;

    // Whether an encoding is current, and its key and size.
    bool hasEncoding() const;
    SegmentationKey currentKey() const;
    int encodedWidth() const;
    int encodedHeight() const;

    /**
     * @brief One decoder pass over the current encoding. Returns a probability mask, encodedWidth()
     * x encodedHeight(), top row first. The decoder is given the previous pass's mask, so successive
     * calls refine; resetRefinement() starts afresh. Boxes on a model without box support, more
     * prompts than userPromptLimit(), or no current encoding, throw AiError.
     **/
    std::vector<float> decode(const std::vector<SegmentationPoint>& points,
                              const std::vector<SegmentationBox>& boxes = std::vector<SegmentationBox>());

    /**
     * @brief The object mask the prompts select, as darktable's object tool computes it: up to
     * passes decoder passes, each after the first adding an interior point of the previous mask
     * (and, for SAM, its bounding box), stopping once the mask settles. Areas no positive prompt
     * falls in are cleared, unless none does, when the largest is kept. Starts from a fresh
     * refinement state. Throws AiError as decode() does.
     **/
    std::vector<float> segment(const std::vector<SegmentationPoint>& points,
                               const std::vector<SegmentationBox>& boxes,
                               float threshold,
                               int passes = 2);

    void resetRefinement();

    // Runs one throwaway decode so that the engine's first-run costs land on the calling thread.
    void warmUpDecoder();

    // Counters for tests and diagnostics.
    std::size_t encoderRuns() const;
    std::size_t cacheHits() const;

    /**
     * @brief Keeps the areas of mask above threshold that a positive point falls in, each area
     * with its soft edge down to a floor; the largest area when no positive point is in one.
     **/
    static void keepSeedAreas(std::vector<float>& mask,
                              int width,
                              int height,
                              float threshold,
                              const std::vector<SegmentationPoint>& points);

private:
    // Binds encoder, already open, to the decoder graphs and config call for.
    Segmenter(const std::shared_ptr<InferenceSession>& encoder,
              const Graphs& graphs,
              const ModelConfig& config);

    void fallBackToCpu(const std::shared_ptr<InferenceSession>& failed,
                       const std::string& failure,
                       const AiAbortPredicate& abort);

    struct Encoding {
        SegmentationKey key;
        // Encoder outputs by name.
        std::map<std::string, Tensor> outputs;
        int width = 0;
        int height = 0;
        // input size / longest side.
        float scale = 1.f;
        // The encoded image, the guide of the joint-bilateral mask upsampling.
        std::vector<uint8_t> rgb;
    };

    Tensor preprocess(const uint8_t* rgb8, int width, int height, float* scale) const;
    void makeCurrent(std::list<std::shared_ptr<Encoding>>::iterator it);
    std::vector<float> decodeLocked(const std::vector<SegmentationPoint>& points);
    void checkPromptCount(std::size_t count) const;

    const Arch _arch;
    const Graphs _graphs;
    const ModelConfig _config;
    std::shared_ptr<InferenceSession> _encoder;
    std::shared_ptr<InferenceSession> _decoder;
    int _inputSize = 1024;
    // Decoder input name fed by each encoder output name.
    std::vector<std::pair<std::string, std::string>> _routing;
    // Decoder prompt inputs, in positional order: SAM's embeddings and bias, or SegNext's click maps.
    std::string _embeddingsInput, _biasInput, _clickMapsInput, _maskInput, _hasMaskInput;
    int _prevMaskDim = 256;
    int _promptSlots = 0;
    // 0 for no limit.
    int _userPromptLimit = 0;
    SamPromptWeights _promptWeights;
    int _clickRadius = SegmentationPrompts::kSegNextDefaultClickRadius;

    mutable std::mutex _mutex;
    // Most recently used first.
    std::list<std::shared_ptr<Encoding>> _cache;
    std::shared_ptr<Encoding> _current;
    std::vector<float> _prevMask;
    bool _hasPrevMask = false;
    std::size_t _encoderRuns = 0;
    std::size_t _cacheHits = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_Segmentation_h
