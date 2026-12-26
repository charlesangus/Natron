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

/*
 * Ported from darktable master (commit fee19b421fdb), src/common/ai/segmentation.c, and the mask
 * refinement of src/develop/masks/object.c (_keep_seed_components, _find_peak_point,
 * _compute_bbox, _mask_iou). darktable is distributed under the GNU GPL, version 3 or (at your
 * option) any later version; this file is therefore GPL-3.0-or-later.
 *
 *     This file is part of darktable,
 *     Copyright (C) 2026 darktable developers.
 *
 *     darktable is free software: you can redistribute it and/or modify
 *     it under the terms of the GNU General Public License as published by
 *     the Free Software Foundation, either version 3 of the License, or
 *     (at your option) any later version.
 *
 *     darktable is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU General Public License for more details.
 *
 *     You should have received a copy of the GNU General Public License
 *     along with darktable.  If not, see <http://www.gnu.org/licenses/>.
 */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Segmentation.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numbers>
#include <set>

#include <QtCore/QByteArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include "Engine/Ai/TiledInference.h"

NATRON_NAMESPACE_ENTER

namespace {

const int kDefaultInputSize = 1024;

// ImageNet normalisation, which SAM expects outside the graph; SegNext bakes it in.
const float kImageMean[3] = { 123.675f, 116.28f, 103.53f };
const float kImageStd[3] = { 58.395f, 57.12f, 57.375f };

// Areas keep their soft edge down to this probability.
const float kAreaFloor = 0.05f;

int
attributeInt(const ModelConfig& config,
             const char* name,
             int fallback)
{
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(config.attributesJson));

    if (!document.isObject()) {
        return fallback;
    }
    const int value = document.object().value(QString::fromLatin1(name)).toInt(0);

    return (value > 0) ? value : fallback;
}

std::string
attributeString(const ModelConfig& config,
                const char* name,
                const std::string& fallback)
{
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(config.attributesJson));

    if (!document.isObject()) {
        return fallback;
    }
    const QString value = document.object().value(QString::fromLatin1(name)).toString();

    return value.isEmpty() ? fallback : value.toStdString();
}

int
samUserPromptLimit(int slots)
{
    return slots - SegmentationPrompts::kSamNotAPointSlots - SegmentationPrompts::kSamRefinementSlots;
}

int
checkedSamUserPromptLimit(const ModelConfig& config)
{
    const int slots = attributeInt(config, "prompt_points", SegmentationPrompts::kSamDefaultSlots);
    const int limit = samUserPromptLimit(slots);
    if (limit < 1) {
        throw AiError("The model " + config.id + " has " + std::to_string(slots) + " prompt points, too few to segment with.");
    }

    return limit;
}

uint32_t
readLittleEndian32(const std::vector<uint8_t>& bytes,
                   std::size_t offset)
{
    return (uint32_t)bytes[offset] | ((uint32_t)bytes[offset + 1] << 8) | ((uint32_t)bytes[offset + 2] << 16)
        | ((uint32_t)bytes[offset + 3] << 24);
}

void
readFloats(const std::vector<uint8_t>& bytes,
           std::size_t offset,
           std::size_t count,
           std::vector<float>* out)
{
    out->resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const uint32_t bits = readLittleEndian32(bytes, offset + i * 4);
        std::memcpy(&(*out)[i], &bits, sizeof(float));
    }
}

// ncnn graphs whose Input layers carry no sizes, as pnnx writes them, report every input fully dynamic.
bool
declaresShape(const std::vector<int64_t>& shape)
{
    return std::any_of(shape.begin(), shape.end(), [](int64_t dim) { return dim > 0; });
}

std::shared_ptr<InferenceSession>
openSession(const std::string& path,
            const AiSessionOptions& options,
            const std::shared_ptr<const InferenceBackend>& backend)
{
    return backend ? InferenceSession::open(path, options, backend) : InferenceSession::open(path, options);
}

// The encoder of graphs, or the CPU session an earlier out-of-memory handed its runs to.
std::shared_ptr<InferenceSession>
openEncoder(const Segmenter::Graphs& graphs,
            const std::shared_ptr<const InferenceBackend>& backend)
{
    std::shared_ptr<InferenceSession> encoder = openSession(graphs.encoderPath, graphs.encoderOptions, backend);

    if (std::shared_ptr<InferenceSession> cpu = encoder->cpuFallback()) {
        return cpu;
    }

    return encoder;
}

// The decoder is light enough that a GPU costs more than it saves.
AiSessionOptions
decoderOptionsFrom(const AiSessionOptions& options)
{
    return options.cpuModelOptions();
}

Segmenter::Graphs
unroutedGraphs(const std::string& encoderPath,
               const std::string& decoderPath,
               const AiSessionOptions& encoderOptions)
{
    Segmenter::Graphs graphs;

    graphs.encoderPath = encoderPath;
    graphs.decoderPath = decoderPath;
    graphs.encoderOptions = encoderOptions;
    graphs.decoderOptions = decoderOptionsFrom(encoderOptions);

    return graphs;
}

inline int
luma709(const uint8_t* p)
{
    return (54 * p[0] + 183 * p[1] + 19 * p[2]) >> 8;
}

inline float
bilinear4(float v00,
          float v01,
          float v10,
          float v11,
          float fx,
          float fy)
{
    return v00 * (1.f - fx) * (1.f - fy) + v01 * fx * (1.f - fy) + v10 * (1.f - fx) * fy + v11 * fx * fy;
}

/*
 * Crops the valid (unpadded) part of a decoder mask and upsamples it to the encoded image, sampling
 * on pixel centres. With a guide of the destination's size, the upsampling is joint-bilateral on
 * the guide's luma, so the soft edge follows the image's.
 */
void
cropResizeMask(const float* src,
               int srcW,
               int srcH,
               float* dst,
               int dstW,
               int dstH,
               float scale,
               bool applySigmoid,
               const uint8_t* guide,
               int guideW,
               int guideH,
               float sigmaRange)
{
    const int validW = std::max(1, std::min((int)(dstW * scale + 0.5f), srcW));
    const int validH = std::max(1, std::min((int)(dstH * scale + 0.5f), srcH));
    const bool jointBilateral = guide && (sigmaRange > 1e-4f) && (guideW == dstW) && (guideH == dstH);

    float rangeLut[256];
    if (jointBilateral) {
        const float inv2Sigma2 = 1.f / (2.f * sigmaRange * sigmaRange);
        for (int i = 0; i < 256; ++i) {
            const float d = (float)i / 255.f;
            rangeLut[i] = std::exp(-d * d * inv2Sigma2);
        }
    }
    const float invScale = (scale > 1e-6f) ? 1.f / scale : 0.f;

    for (int y = 0; y < dstH; ++y) {
        // The clamp keeps fy >= 0 and makes the cast a floor.
        const float sy = std::max(((float)y + 0.5f) * scale - 0.5f, 0.f);
        const int y0 = std::min((int)sy, validH - 1);
        const int y1 = std::min(y0 + 1, validH - 1);
        const float fy = sy - (float)y0;

        for (int x = 0; x < dstW; ++x) {
            const float sx = std::max(((float)x + 0.5f) * scale - 0.5f, 0.f);
            const int x0 = std::min((int)sx, validW - 1);
            const int x1 = std::min(x0 + 1, validW - 1);
            const float fx = sx - (float)x0;

            const float v00 = src[y0 * srcW + x0];
            const float v01 = src[y0 * srcW + x1];
            const float v10 = src[y1 * srcW + x0];
            const float v11 = src[y1 * srcW + x1];

            float value;
            if (!jointBilateral) {
                value = bilinear4(v00, v01, v10, v11, fx, fy);
            } else {
                const int lumaRef = luma709(&guide[((size_t)y * guideW + x) * 3]);
                // The guide pixels the four mask samples come from: the inverse of the mapping above.
                const int gx0 = std::min(std::max((int)(((float)x0 + 0.5f) * invScale - 0.5f + 0.5f), 0), guideW - 1);
                const int gx1 = std::min(std::max((int)(((float)x1 + 0.5f) * invScale - 0.5f + 0.5f), 0), guideW - 1);
                const int gy0 = std::min(std::max((int)(((float)y0 + 0.5f) * invScale - 0.5f + 0.5f), 0), guideH - 1);
                const int gy1 = std::min(std::max((int)(((float)y1 + 0.5f) * invScale - 0.5f + 0.5f), 0), guideH - 1);

                const float r00 = rangeLut[std::abs(lumaRef - luma709(&guide[((size_t)gy0 * guideW + gx0) * 3]))];
                const float r01 = rangeLut[std::abs(lumaRef - luma709(&guide[((size_t)gy0 * guideW + gx1) * 3]))];
                const float r10 = rangeLut[std::abs(lumaRef - luma709(&guide[((size_t)gy1 * guideW + gx0) * 3]))];
                const float r11 = rangeLut[std::abs(lumaRef - luma709(&guide[((size_t)gy1 * guideW + gx1) * 3]))];

                const float w00 = (1.f - fx) * (1.f - fy) * r00;
                const float w01 = fx * (1.f - fy) * r01;
                const float w10 = (1.f - fx) * fy * r10;
                const float w11 = fx * fy * r11;
                const float wsum = w00 + w01 + w10 + w11;

                value = (wsum > 1e-6f) ? (v00 * w00 + v01 * w01 + v10 * w10 + v11 * w11) / wsum
                                       : bilinear4(v00, v01, v10, v11, fx, fy);
            }
            if (applySigmoid) {
                value = 1.f / (1.f + std::exp(-value));
            }
            dst[(size_t)y * dstW + x] = value;
        }
    }
} // cropResizeMask

// Bilinear resampling of a whole plane onto another grid, on pixel centres.
void
resamplePlane(const float* src,
              int srcW,
              int srcH,
              float* dst,
              int dstW,
              int dstH)
{
    if ((srcW == dstW) && (srcH == dstH)) {
        std::memcpy(dst, src, sizeof(float) * (size_t)dstW * dstH);

        return;
    }
    const float sxScale = (float)srcW / (float)dstW;
    const float syScale = (float)srcH / (float)dstH;
    for (int y = 0; y < dstH; ++y) {
        const float sy = std::min(std::max(((float)y + 0.5f) * syScale - 0.5f, 0.f), (float)(srcH - 1));
        const int y0 = (int)sy;
        const int y1 = std::min(y0 + 1, srcH - 1);
        for (int x = 0; x < dstW; ++x) {
            const float sx = std::min(std::max(((float)x + 0.5f) * sxScale - 0.5f, 0.f), (float)(srcW - 1));
            const int x0 = (int)sx;
            const int x1 = std::min(x0 + 1, srcW - 1);
            dst[(size_t)y * dstW + x] = bilinear4(src[y0 * srcW + x0], src[y0 * srcW + x1],
                                                  src[y1 * srcW + x0], src[y1 * srcW + x1],
                                                  sx - (float)x0, sy - (float)y0);
        }
    }
}

float
maskIou(const std::vector<float>& a,
        const std::vector<float>& b,
        float threshold)
{
    std::size_t intersection = 0, unionCount = 0;
    const std::size_t n = std::min(a.size(), b.size());

    for (std::size_t i = 0; i < n; ++i) {
        const bool inA = a[i] > threshold;
        const bool inB = b[i] > threshold;
        intersection += (inA && inB) ? 1 : 0;
        unionCount += (inA || inB) ? 1 : 0;
    }

    return unionCount ? (float)intersection / (float)unionCount : 0.f;
}

/*
 * The deepest interior pixel of mask > threshold, away from the positive points. darktable uses an
 * exact Euclidean distance transform; a 3-4 chamfer is close enough to pick an interior point.
 */
bool
findPeakPoint(const std::vector<float>& mask,
              int w,
              int h,
              float threshold,
              const std::vector<SegmentationPoint>& exclude,
              float minSeparation,
              SegmentationPoint* out)
{
    const float kFar = 1e9f;
    std::vector<float> dist((size_t)w * h);

    for (std::size_t i = 0; i < dist.size(); ++i) {
        dist[i] = (mask[i] > threshold) ? kFar : 0.f;
    }
    // Outside the image counts as background.
    auto at = [&](int x, int y) {
        return ((x < 0) || (y < 0) || (x >= w) || (y >= h)) ? 0.f : dist[(size_t)y * w + x];
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float& d = dist[(size_t)y * w + x];
            if (d == 0.f) {
                continue;
            }
            d = std::min({ d, at(x - 1, y) + 1.f, at(x, y - 1) + 1.f, at(x - 1, y - 1) + 1.4142f, at(x + 1, y - 1) + 1.4142f });
        }
    }
    for (int y = h - 1; y >= 0; --y) {
        for (int x = w - 1; x >= 0; --x) {
            float& d = dist[(size_t)y * w + x];
            if (d == 0.f) {
                continue;
            }
            d = std::min({ d, at(x + 1, y) + 1.f, at(x, y + 1) + 1.f, at(x + 1, y + 1) + 1.4142f, at(x - 1, y + 1) + 1.4142f });
        }
    }

    const float minSeparationSq = minSeparation * minSeparation;
    for (const SegmentationPoint& p : exclude) {
        if (p.label != SegmentationPoint::eLabelPositive) {
            continue;
        }
        const int x0 = std::max(0, (int)(p.x - minSeparation));
        const int x1 = std::min(w - 1, (int)(p.x + minSeparation));
        const int y0 = std::max(0, (int)(p.y - minSeparation));
        const int y1 = std::min(h - 1, (int)(p.y + minSeparation));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float dx = (float)x - p.x;
                const float dy = (float)y - p.y;
                if (dx * dx + dy * dy < minSeparationSq) {
                    dist[(size_t)y * w + x] = 0.f;
                }
            }
        }
    }

    // Shallower peaks than this say nothing the mask does not.
    float best = 4.f;
    std::size_t bestIndex = (std::size_t)-1;
    for (std::size_t i = 0; i < dist.size(); ++i) {
        if (dist[i] > best) {
            best = dist[i];
            bestIndex = i;
        }
    }
    if (bestIndex == (std::size_t)-1) {
        return false;
    }
    out->x = (float)(bestIndex % (std::size_t)w);
    out->y = (float)(bestIndex / (std::size_t)w);
    out->label = SegmentationPoint::eLabelPositive;

    return true;
} // findPeakPoint

bool
computeBox(const std::vector<float>& mask,
           int w,
           int h,
           float threshold,
           float padding,
           SegmentationPoint* topLeft,
           SegmentationPoint* bottomRight)
{
    int minX = INT_MAX, minY = INT_MAX, maxX = INT_MIN, maxY = INT_MIN;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (mask[(size_t)y * w + x] > threshold) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (maxX == INT_MIN) {
        return false;
    }
    const int padX = (int)((maxX - minX) * padding) + 1;
    const int padY = (int)((maxY - minY) * padding) + 1;
    topLeft->x = (float)std::min(std::max(minX - padX, 0), w - 1);
    topLeft->y = (float)std::min(std::max(minY - padY, 0), h - 1);
    topLeft->label = SegmentationPoint::eLabelBoxTopLeft;
    bottomRight->x = (float)std::min(std::max(maxX + padX, 0), w - 1);
    bottomRight->y = (float)std::min(std::max(maxY + padY, 0), h - 1);
    bottomRight->label = SegmentationPoint::eLabelBoxBottomRight;

    return true;
}

void
appendBoxes(const std::vector<SegmentationBox>& boxes,
            std::vector<SegmentationPoint>* points)
{
    for (const SegmentationBox& b : boxes) {
        SegmentationPoint tl, br;
        tl.x = std::min(b.x1, b.x2);
        tl.y = std::min(b.y1, b.y2);
        tl.label = SegmentationPoint::eLabelBoxTopLeft;
        br.x = std::max(b.x1, b.x2);
        br.y = std::max(b.y1, b.y2);
        br.label = SegmentationPoint::eLabelBoxBottomRight;
        points->push_back(tl);
        points->push_back(br);
    }
}

// For each destination pixel along one axis, the first source pixel it reads and their weights.
struct AxisTaps {
    std::vector<int> first;
    std::vector<int> count;
    std::vector<float> weights;
    std::vector<std::size_t> offset;
};

AxisTaps
axisTaps(int srcN,
         int dstN)
{
    AxisTaps taps;
    taps.first.resize(dstN);
    taps.count.resize(dstN);
    taps.offset.resize(dstN);
    const double ratio = (double)srcN / (double)dstN;

    for (int i = 0; i < dstN; ++i) {
        taps.offset[i] = taps.weights.size();
        if (ratio > 1.) {
            // Area average over the source span the destination pixel covers.
            const double a = i * ratio;
            const double b = std::min((double)srcN, (i + 1) * ratio);
            const int j0 = std::max(0, (int)std::floor(a));
            const int j1 = std::min(srcN - 1, (int)std::ceil(b) - 1);
            taps.first[i] = j0;
            taps.count[i] = j1 - j0 + 1;
            double sum = 0.;
            for (int j = j0; j <= j1; ++j) {
                const double w = std::min(b, (double)(j + 1)) - std::max(a, (double)j);
                taps.weights.push_back((float)std::max(0., w));
                sum += std::max(0., w);
            }
            for (int k = 0; k < taps.count[i]; ++k) {
                taps.weights[taps.offset[i] + k] = (float)(taps.weights[taps.offset[i] + k] / sum);
            }
        } else {
            const double s = std::min((double)srcN - 1., std::max(0., (i + 0.5) * ratio - 0.5));
            const int j0 = (int)s;
            const int j1 = std::min(j0 + 1, srcN - 1);
            const float t = (float)(s - j0);
            taps.first[i] = j0;
            taps.count[i] = (j1 > j0) ? 2 : 1;
            taps.weights.push_back((j1 > j0) ? 1.f - t : 1.f);
            if (j1 > j0) {
                taps.weights.push_back(t);
            }
        }
    }

    return taps;
}

} // namespace

void
SegmentationScaling::inferenceSize(int width,
                                   int height,
                                   SegmentationResolution resolution,
                                   int* outWidth,
                                   int* outHeight)
{
    width = std::max(1, width);
    height = std::max(1, height);
    double scale = 1.;
    int longEdge = 0;
    switch (resolution) {
    case SegmentationResolution::eFull:
        break;
    case SegmentationResolution::eHalf:
        scale = 0.5;
        break;
    case SegmentationResolution::eQuarter:
        scale = 0.25;
        break;
    case SegmentationResolution::e1K:
        longEdge = 1024;
        break;
    case SegmentationResolution::e2K:
        longEdge = 2048;
        break;
    case SegmentationResolution::e4K:
        longEdge = 4096;
        break;
    }
    if (longEdge > 0) {
        scale = std::min(1., (double)longEdge / (double)std::max(width, height));
    }
    if (scale >= 1.) {
        *outWidth = width;
        *outHeight = height;

        return;
    }
    *outWidth = std::min(width, std::max(1, (int)std::lround(width * scale)));
    *outHeight = std::min(height, std::max(1, (int)std::lround(height * scale)));
}

float
SegmentationScaling::mapCoordinate(float v,
                                   int srcSize,
                                   int dstSize)
{
    if ((srcSize == dstSize) || (srcSize <= 0)) {
        return v;
    }

    return (v + 0.5f) * (float)dstSize / (float)srcSize - 0.5f;
}

std::vector<float>
SegmentationScaling::resample(const float* src,
                              int srcWidth,
                              int srcHeight,
                              int channels,
                              int dstWidth,
                              int dstHeight)
{
    const std::size_t srcCount = (std::size_t)srcWidth * srcHeight * channels;

    if ((srcWidth == dstWidth) && (srcHeight == dstHeight)) {
        return std::vector<float>(src, src + srcCount);
    }
    const AxisTaps xTaps = axisTaps(srcWidth, dstWidth);
    const AxisTaps yTaps = axisTaps(srcHeight, dstHeight);

    // Rows first, so that the vertical pass reads rows already narrowed.
    std::vector<float> rows((std::size_t)dstWidth * srcHeight * channels, 0.f);
    for (int y = 0; y < srcHeight; ++y) {
        const float* srow = src + (std::size_t)y * srcWidth * channels;
        float* drow = &rows[(std::size_t)y * dstWidth * channels];
        for (int x = 0; x < dstWidth; ++x) {
            const float* w = &xTaps.weights[xTaps.offset[x]];
            float* d = drow + (std::size_t)x * channels;
            for (int k = 0; k < xTaps.count[x]; ++k) {
                const float* s = srow + (std::size_t)(xTaps.first[x] + k) * channels;
                for (int c = 0; c < channels; ++c) {
                    d[c] += s[c] * w[k];
                }
            }
        }
    }

    std::vector<float> out((std::size_t)dstWidth * dstHeight * channels, 0.f);
    const std::size_t rowSize = (std::size_t)dstWidth * channels;
    for (int y = 0; y < dstHeight; ++y) {
        const float* w = &yTaps.weights[yTaps.offset[y]];
        float* drow = &out[(std::size_t)y * rowSize];
        for (int k = 0; k < yTaps.count[y]; ++k) {
            const float* srow = &rows[(std::size_t)(yTaps.first[y] + k) * rowSize];
            for (std::size_t i = 0; i < rowSize; ++i) {
                drow[i] += srow[i] * w[k];
            }
        }
    }

    return out;
} // SegmentationScaling::resample

std::vector<float>
SegmentationScaling::upsampleMask(const std::vector<float>& mask,
                                  int srcWidth,
                                  int srcHeight,
                                  int dstWidth,
                                  int dstHeight)
{
    if ((srcWidth == dstWidth) && (srcHeight == dstHeight)) {
        return mask;
    }
    if ((srcWidth <= 0) || (srcHeight <= 0) || (mask.size() != (std::size_t)srcWidth * srcHeight)) {
        return std::vector<float>();
    }
    std::vector<float> out((std::size_t)dstWidth * dstHeight);
    resamplePlane(mask.data(), srcWidth, srcHeight, out.data(), dstWidth, dstHeight);

    return out;
}

/*
 * Engine/CMakeLists.txt builds this file with -ffp-contract=off: the prompt encodings below must
 * equal their float32 reference bit for bit, and a fused multiply-add would round differently.
 */

SamPromptWeights
SegmentationPrompts::parseSamWeights(const std::vector<uint8_t>& bytes,
                                     const std::string& source)
{
    const std::size_t headerSize = 20;

    if ((bytes.size() < headerSize) || (std::memcmp(bytes.data(), "NPEW", 4) != 0)) {
        throw AiError(source + " is not a prompt-encoder weights file.");
    }
    const uint32_t version = readLittleEndian32(bytes, 4);
    if (version != 1) {
        throw AiError(source + " is a prompt-encoder weights file of version " + std::to_string(version) + ", which this build cannot read.");
    }
    const uint32_t dim = readLittleEndian32(bytes, 8);
    const uint32_t freqs = readLittleEndian32(bytes, 12);
    const uint32_t labels = readLittleEndian32(bytes, 16);
    const uint32_t maxDim = 1u << 16;
    if ((dim == 0) || (dim > maxDim) || (freqs == 0) || ((uint64_t)freqs * 2 != dim) || (labels != (uint32_t)kSamLabels)) {
        throw AiError(source + " has the dimensions embed_dim " + std::to_string(dim) + ", num_freqs " + std::to_string(freqs)
                      + ", num_labels " + std::to_string(labels) + ", where embed_dim = 2 x num_freqs and "
                      + std::to_string(kSamLabels) + " labels were expected.");
    }
    const std::size_t gaussianCount = (std::size_t)2 * freqs;
    const std::size_t embeddingsCount = (std::size_t)labels * dim;
    const std::size_t expected = headerSize + (gaussianCount + embeddingsCount + dim) * 4;
    if (bytes.size() < expected) {
        throw AiError(source + " is cut short: " + std::to_string(bytes.size()) + " bytes where " + std::to_string(expected) + " were expected.");
    }
    if (bytes.size() > expected) {
        throw AiError(source + " has " + std::to_string(bytes.size()) + " bytes where " + std::to_string(expected) + " were expected.");
    }

    SamPromptWeights weights;
    weights.embedDim = (int)dim;
    weights.numFrequencies = (int)freqs;
    weights.numLabels = (int)labels;
    readFloats(bytes, headerSize, gaussianCount, &weights.gaussian);
    readFloats(bytes, headerSize + gaussianCount * 4, embeddingsCount, &weights.pointEmbeddings);
    readFloats(bytes, headerSize + (gaussianCount + embeddingsCount) * 4, dim, &weights.notAPoint);

    return weights;
} // SegmentationPrompts::parseSamWeights

SamPromptWeights
SegmentationPrompts::readSamWeights(const std::string& path)
{
    std::ifstream in(std::filesystem::path(path), std::ios::binary);

    if (!in) {
        throw AiError("The prompt-encoder weights file " + path + " is missing or cannot be read: reinstall the model.");
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        throw AiError("The prompt-encoder weights file " + path + " cannot be read.");
    }

    return parseSamWeights(bytes, path);
}

void
SegmentationPrompts::encodeSam(const std::vector<SegmentationPoint>& points,
                               const SamPromptWeights& weights,
                               int slots,
                               int inputSize,
                               float scale,
                               Tensor* embeddings,
                               Tensor* bias)
{
    const int dim = weights.embedDim;
    const int freqs = weights.numFrequencies;

    if ((dim <= 0) || (dim != 2 * freqs) || (weights.gaussian.size() != (std::size_t)2 * freqs)
        || (weights.pointEmbeddings.size() != (std::size_t)weights.numLabels * dim) || (weights.notAPoint.size() != (std::size_t)dim)) {
        throw AiError("The SAM prompt-encoder weights are inconsistent.");
    }
    if (inputSize <= 0) {
        throw AiError("The SAM prompt encoder needs a positive input size.");
    }
    const std::size_t live = points.size() + kSamNotAPointSlots;
    if ((slots <= 0) || (live > (std::size_t)slots)) {
        throw AiError(std::to_string(points.size()) + " prompt points need " + std::to_string(live) + " slots, and the model has "
                      + std::to_string(std::max(slots, 0)) + ".");
    }

    *embeddings = Tensor(std::vector<int64_t> { 1, slots, dim });
    *bias = Tensor(std::vector<int64_t> { 1, slots });
    float* emb = embeddings->data();
    float* b = bias->data();
    for (int s = 0; s < slots; ++s) {
        std::copy(weights.notAPoint.begin(), weights.notAPoint.end(), emb + (std::size_t)s * dim);
        b[s] = ((std::size_t)s < live) ? 0.f : kSamPaddingBias;
    }

    const float twoPi = (float)(2.0 * std::numbers::pi);
    const float size = (float)inputSize;
    const float* g0 = weights.gaussian.data();
    const float* g1 = g0 + freqs;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const SegmentationPoint& p = points[i];
        if ((p.label < 0) || (p.label >= weights.numLabels)) {
            throw AiError("The prompt label " + std::to_string(p.label) + " is not one a SAM model knows.");
        }
        float ux = p.x * scale + 0.5f;
        float uy = p.y * scale + 0.5f;
        ux = 2.f * (ux / size) - 1.f;
        uy = 2.f * (uy / size) - 1.f;
        const float* labelEmbedding = weights.pointEmbeddings.data() + (std::size_t)p.label * dim;
        float* out = emb + i * dim;
        for (int f = 0; f < freqs; ++f) {
            const float angle = (ux * g0[f] + uy * g1[f]) * twoPi;
            out[f] = std::sin(angle) + labelEmbedding[f];
            out[freqs + f] = std::cos(angle) + labelEmbedding[freqs + f];
        }
    }
} // SegmentationPrompts::encodeSam

Tensor
SegmentationPrompts::segNextClickMaps(const std::vector<SegmentationPoint>& points,
                                      int size,
                                      int radius,
                                      float scale)
{
    if ((size <= 0) || (radius < 0)) {
        throw AiError("SegNext click maps need a positive size and a non-negative radius.");
    }
    Tensor maps(std::vector<int64_t> { 1, 2, size, size });
    const std::size_t plane = (std::size_t)size * size;
    const float limit = (float)(radius * radius);

    for (const SegmentationPoint& p : points) {
        if ((p.label != SegmentationPoint::eLabelPositive) && (p.label != SegmentationPoint::eLabelNegative)) {
            continue;
        }
        float* out = maps.data() + ((p.label == SegmentationPoint::eLabelPositive) ? 0 : plane);
        const float x = p.x * scale;
        const float y = p.y * scale;
        for (int row = 0; row < size; ++row) {
            const float dy = (float)row - y;
            const float dy2 = dy * dy;
            // Rounding is monotonic, so adding dx * dx >= 0 never brings such a row back under the limit.
            if (!(dy2 <= limit)) {
                continue;
            }
            float* line = out + (std::size_t)row * size;
            for (int col = 0; col < size; ++col) {
                const float dx = (float)col - x;
                const float d2 = dy2 + dx * dx;
                if (d2 <= limit) {
                    line[col] = 1.f;
                }
            }
        }
    }

    return maps;
} // SegmentationPrompts::segNextClickMaps

std::string
SegmentationPrompts::tooManyPromptsMessage(int limit)
{
    return "This model takes at most " + std::to_string(limit) + " prompt points, a box counting as two: remove a prompt or clear.";
}

Segmenter::Arch
Segmenter::archFromConfig(const ModelConfig& config)
{
    if ((config.arch == "sam2") || (config.arch == "sam")) {
        return Arch::eSam;
    }
    if (config.arch == "segnext") {
        return Arch::eSegNext;
    }
    throw AiError("The model " + config.id + " has the architecture \"" + config.arch + "\", which is not a segmentation one.");
}

Segmenter::Segmenter(const std::string& encoderPath,
                     const std::string& decoderPath,
                     const ModelConfig& config,
                     const AiSessionOptions& encoderOptions,
                     const std::shared_ptr<const InferenceBackend>& backend)
    : Segmenter(unroutedGraphs(encoderPath, decoderPath, encoderOptions), config, backend)
{
}

Segmenter::Graphs
Segmenter::route(const AiModelEntry& entry,
                 const std::vector<std::string>& files)
{
    Graphs graphs;

    selectModelFiles(files, &graphs.encoderPath, &graphs.decoderPath);
    graphs.encoderOptions = AiSessionOptions::forModel(entry, graphs.encoderPath);
    const AiSessionOptions decoder = AiSessionOptions::forModel(entry, graphs.decoderPath);
    graphs.decoderOptions = decoderOptionsFrom(decoder);
    graphs.decoderOnnxPath = decoder.cpuModelPath;

    return graphs;
}

bool
Segmenter::Graphs::operator==(const Graphs& other) const
{
    const auto sameOptions = [](const AiSessionOptions& a, const AiSessionOptions& b) {
        return !(a < b) && !(b < a);
    };

    return (encoderPath == other.encoderPath) && (decoderPath == other.decoderPath) && sameOptions(encoderOptions, other.encoderOptions)
        && sameOptions(decoderOptions, other.decoderOptions) && (decoderOnnxPath == other.decoderOnnxPath);
}

Segmenter::Segmenter(const Graphs& graphs,
                     const ModelConfig& config,
                     const std::shared_ptr<const InferenceBackend>& backend)
    : Segmenter(openEncoder(graphs, backend), graphs, config)
{
}

Segmenter::Segmenter(const std::shared_ptr<InferenceSession>& encoder,
                     const Graphs& graphs,
                     const ModelConfig& config)
    : _arch(archFromConfig(config))
    , _graphs(graphs)
    , _config(config)
    , _encoder(encoder)
{
    _inputSize = attributeInt(config, "input_size", kDefaultInputSize);
    const std::string& encoderPath = _encoder->modelPath();

    std::string decoderPath = graphs.decoderPath;
    if (isNcnnParamFile(decoderPath) && !isNcnnParamFile(_encoder->modelPath())) {
        if (graphs.decoderOnnxPath.empty()) {
            throw AiError("The encoder runs its ONNX counterpart " + _encoder->modelPath() + " for want of a GPU, but the decoder "
                          + decoderPath + " has no ONNX counterpart installed to run beside it.");
        }
        decoderPath = graphs.decoderOnnxPath;
    }
    _decoder = openSession(decoderPath, graphs.decoderOptions, _encoder->backend());

    const std::vector<AiTensorInfo>& encOutputs = _encoder->outputs();
    const std::vector<AiTensorInfo>& decInputs = _decoder->inputs();
    const std::vector<AiTensorInfo>& decOutputs = _decoder->outputs();
    const std::size_t nEnc = encOutputs.size();
    const bool sam = (_arch == Arch::eSam);
    const std::size_t nPrompt = sam ? 4 : 2;
    if ((_encoder->inputs().size() != 1) || (nEnc == 0)) {
        throw AiError(encoderPath + " is not a segmentation encoder: it must take one image and return at least one tensor.");
    }
    for (const AiTensorInfo& input : decInputs) {
        if ((input.name == "point_coords") || (input.name == "point_labels")) {
            throw AiError(decoderPath + " takes point coordinates and labels, which this version of Natron no longer feeds: "
                                        "reinstall the model to get its decoder with host-encoded prompts.");
        }
    }
    if (decInputs.size() != nEnc + nPrompt) {
        throw AiError(decoderPath + " takes " + std::to_string(decInputs.size()) + " inputs where its encoder's "
                      + std::to_string(nEnc) + " outputs and " + std::to_string(nPrompt) + " prompt tensors were expected.");
    }
    if (decOutputs.size() < (sam ? 2u : 1u)) {
        throw AiError(decoderPath + " has too few outputs for its architecture.");
    }

    // Encoder outputs may come in another order than the decoder takes them, and under longer
    // names ("image_embeddings" for "image_embed"): exact matches first, then substrings.
    std::vector<bool> used(nEnc, false);
    for (std::size_t di = 0; di < nEnc; ++di) {
        const std::string& decName = decInputs[di].name;
        int best = -1;
        for (std::size_t ei = 0; ei < nEnc; ++ei) {
            if (used[ei]) {
                continue;
            }
            const std::string& encName = encOutputs[ei].name;
            if (encName == decName) {
                best = (int)ei;
                break;
            }
            if ((best < 0) && ((encName.find(decName) != std::string::npos) || (decName.find(encName) != std::string::npos))) {
                best = (int)ei;
            }
        }
        if (best < 0) {
            best = (int)di;
        }
        used[best] = true;
        _routing.push_back(std::make_pair(encOutputs[best].name, decName));
    }
    const std::size_t maskIndex = nEnc + (sam ? 2 : 1);
    _maskInput = decInputs[maskIndex].name;
    if (sam) {
        const AiTensorInfo& embeddings = decInputs[nEnc];
        const AiTensorInfo& bias = decInputs[nEnc + 1];
        _embeddingsInput = embeddings.name;
        _biasInput = bias.name;
        _hasMaskInput = decInputs[nEnc + 3].name;
        _promptSlots = attributeInt(config, "prompt_points", SegmentationPrompts::kSamDefaultSlots);
        _userPromptLimit = checkedSamUserPromptLimit(config);
        const std::string weightsName = attributeString(config, "prompt_encoder", "prompt_encoder.bin");
        if (weightsName.empty() || (std::filesystem::path(weightsName).filename() != std::filesystem::path(weightsName))) {
            throw AiError("The model " + config.id + " names its prompt-encoder weights \"" + weightsName
                          + "\", which is not a file name beside the decoder.");
        }
        _promptWeights = SegmentationPrompts::readSamWeights((std::filesystem::path(decoderPath).parent_path() / weightsName).string());
        if (declaresShape(embeddings.shape) && ((embeddings.shape.size() != 3) || (embeddings.shape[1] != _promptSlots) || (embeddings.shape[2] != _promptWeights.embedDim))) {
            throw AiError(decoderPath + " takes " + embeddings.name + " shaped " + Tensor::shapeString(embeddings.shape) + " where [1, "
                          + std::to_string(_promptSlots) + ", " + std::to_string(_promptWeights.embedDim)
                          + "] was expected from prompt_points and the prompt-encoder weights.");
        }
        if (declaresShape(bias.shape) && ((bias.shape.size() != 2) || (bias.shape[1] != _promptSlots))) {
            throw AiError(decoderPath + " takes " + bias.name + " shaped " + Tensor::shapeString(bias.shape) + " where [1, "
                          + std::to_string(_promptSlots) + "] was expected.");
        }
    } else {
        const AiTensorInfo& clickMaps = decInputs[nEnc];
        _clickMapsInput = clickMaps.name;
        _clickRadius = attributeInt(config, "click_radius", SegmentationPrompts::kSegNextDefaultClickRadius);
        const std::vector<int64_t>& shape = clickMaps.shape;
        if (declaresShape(shape) && ((shape.size() != 4) || (shape[1] != 2) || ((shape[2] > 0) && (shape[2] != _inputSize)) || ((shape[3] > 0) && (shape[3] != _inputSize)))) {
            throw AiError(decoderPath + " takes " + clickMaps.name + " shaped " + Tensor::shapeString(shape) + " where [1, 2, "
                          + std::to_string(_inputSize) + ", " + std::to_string(_inputSize) + "] was expected.");
        }
    }

    // The mask feedback grid: what the decoder declares it takes, else what darktable infers.
    const std::vector<int64_t>& maskShape = decInputs[maskIndex].shape;
    if ((maskShape.size() == 4) && (maskShape[2] > 0)) {
        _prevMaskDim = (int)maskShape[2];
    } else if (sam) {
        // SAM's low-resolution mask grid is a quarter of its input size.
        _prevMaskDim = attributeInt(config, "prev_mask_size", _inputSize / 4);
        if ((decOutputs.size() >= 3) && (decOutputs[2].shape.size() == 4) && (decOutputs[2].shape[2] > 0)) {
            _prevMaskDim = (int)decOutputs[2].shape[2];
        }
    } else {
        const std::vector<int64_t>& outShape = decOutputs[0].shape;
        _prevMaskDim = ((outShape.size() == 4) && (outShape[2] > 0)) ? (int)outShape[2] : _inputSize;
    }
    _prevMask.assign((size_t)_prevMaskDim * _prevMaskDim, 0.f);
}

Segmenter::~Segmenter()
{
}

std::shared_ptr<InferenceSession>
Segmenter::encoderSession() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _encoder;
}

std::shared_ptr<InferenceSession>
Segmenter::decoderSession() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _decoder;
}

void
Segmenter::fallBackToCpu(const std::shared_ptr<InferenceSession>& failed,
                         const std::string& failure,
                         const AiAbortPredicate& abort)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_encoder != failed) {
            return;
        }
    }
    // Built aside, so that a failure leaves this segmenter as it was.
    Segmenter rebound(aiOpenCpuFallback(*failed, failure, abort), _graphs, _config);

    std::lock_guard<std::mutex> lock(_mutex);
    if (_encoder != failed) {
        return;
    }
    _encoder = rebound._encoder;
    _decoder = rebound._decoder;
    _routing = std::move(rebound._routing);
    _embeddingsInput = std::move(rebound._embeddingsInput);
    _biasInput = std::move(rebound._biasInput);
    _clickMapsInput = std::move(rebound._clickMapsInput);
    _maskInput = std::move(rebound._maskInput);
    _hasMaskInput = std::move(rebound._hasMaskInput);
    _prevMaskDim = rebound._prevMaskDim;
    _promptSlots = rebound._promptSlots;
    _userPromptLimit = rebound._userPromptLimit;
    _promptWeights = std::move(rebound._promptWeights);
    _clickRadius = rebound._clickRadius;
    _prevMask = std::move(rebound._prevMask);
    _hasPrevMask = false;
    // Their tensors come from the other format's encoder, which the new decoder may name otherwise.
    _cache.clear();
    _current.reset();
}

Tensor
Segmenter::preprocess(const uint8_t* rgb8,
                      int width,
                      int height,
                      float* outScale) const
{
    const int target = _inputSize;
    const float scale = (float)target / (float)std::max(width, height);
    const int newW = std::min((int)(width * scale + 0.5f), target);
    const int newH = std::min((int)(height * scale + 0.5f), target);
    const bool normalize = (_arch == Arch::eSam);

    *outScale = scale;
    // Zero padding right and below the image, which sits top-left.
    Tensor output = Tensor::image(1, 3, target, target);
    float* out = output.data();
    const std::size_t plane = (std::size_t)target * target;

    for (int y = 0; y < newH; ++y) {
        // Pixel-centre sampling: y / scale would shift the image by 0.5 / scale - 0.5 source pixels,
        // which the encoder bakes into the mask.
        const float srcY = std::max(((float)y + 0.5f) / scale - 0.5f, 0.f);
        const int y0 = std::min((int)srcY, height - 1);
        const int y1 = (y0 + 1 < height) ? y0 + 1 : y0;
        const float fy = srcY - (float)y0;
        for (int x = 0; x < newW; ++x) {
            const float srcX = std::max(((float)x + 0.5f) / scale - 0.5f, 0.f);
            const int x0 = std::min((int)srcX, width - 1);
            const int x1 = (x0 + 1 < width) ? x0 + 1 : x0;
            const float fx = srcX - (float)x0;
            for (int c = 0; c < 3; ++c) {
                const float value = bilinear4(rgb8[((size_t)y0 * width + x0) * 3 + c], rgb8[((size_t)y0 * width + x1) * 3 + c],
                                              rgb8[((size_t)y1 * width + x0) * 3 + c], rgb8[((size_t)y1 * width + x1) * 3 + c],
                                              fx, fy);
                out[c * plane + (size_t)y * target + x] = normalize ? (value - kImageMean[c]) / kImageStd[c] : value / 255.f;
            }
        }
    }

    return output;
}

bool
Segmenter::encode(const uint8_t* rgb8,
                  int width,
                  int height,
                  const SegmentationKey& key,
                  const AiAbortPredicate& abort)
{
    if (!rgb8 || (width <= 0) || (height <= 0)) {
        throw AiError("Segmenter::encode: empty image");
    }
    if (select(key)) {
        return true;
    }

    // The encoder runs unlocked: it can take seconds, and decodes of the current encoding may go on.
    std::shared_ptr<Encoding> encoding = std::make_shared<Encoding>();
    encoding->key = key;
    encoding->width = width;
    encoding->height = height;
    encoding->rgb.assign(rgb8, rgb8 + (size_t)width * height * 3);
    for (;;) {
        std::shared_ptr<InferenceSession> encoder;
        std::vector<std::pair<std::string, std::string>> routing;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            encoder = _encoder;
            routing = _routing;
        }
        std::map<std::string, Tensor> inputs;
        inputs[encoder->inputs()[0].name] = preprocess(rgb8, width, height, &encoding->scale);
        try {
            encoding->outputs = encoder->run(inputs, abort);
        } catch (const AiOutOfMemory& e) {
            if (!encoder->isGpu()) {
                throw;
            }
            fallBackToCpu(encoder, e.what(), abort);
            continue;
        }
        for (const std::pair<std::string, std::string>& route : routing) {
            if (encoding->outputs.find(route.first) == encoding->outputs.end()) {
                throw AiError("The segmentation encoder did not return " + route.first + ".");
            }
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (_encoder != encoder) {
            // Another encode fell back meanwhile, and the decoder no longer takes these outputs.
            continue;
        }
        ++_encoderRuns;
        for (std::list<std::shared_ptr<Encoding>>::iterator it = _cache.begin(); it != _cache.end(); ++it) {
            if ((*it)->key == key) {
                _cache.erase(it);
                break;
            }
        }
        _cache.push_front(encoding);
        while (_cache.size() > kCacheCapacity) {
            _cache.pop_back();
        }
        makeCurrent(_cache.begin());

        return false;
    }
} // Segmenter::encode

void
Segmenter::makeCurrent(std::list<std::shared_ptr<Encoding>>::iterator it)
{
    std::shared_ptr<Encoding> encoding = *it;

    if (it != _cache.begin()) {
        _cache.erase(it);
        _cache.push_front(encoding);
    }
    if (_current != encoding) {
        _current = encoding;
        _hasPrevMask = false;
        std::fill(_prevMask.begin(), _prevMask.end(), 0.f);
    }
}

bool
Segmenter::select(const SegmentationKey& key)
{
    std::lock_guard<std::mutex> lock(_mutex);

    for (std::list<std::shared_ptr<Encoding>>::iterator it = _cache.begin(); it != _cache.end(); ++it) {
        if ((*it)->key == key) {
            ++_cacheHits;
            makeCurrent(it);

            return true;
        }
    }

    return false;
}

bool
Segmenter::isCached(const SegmentationKey& key) const
{
    std::lock_guard<std::mutex> lock(_mutex);

    for (const std::shared_ptr<Encoding>& encoding : _cache) {
        if (encoding->key == key) {
            return true;
        }
    }

    return false;
}

bool
Segmenter::hasEncoding() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return bool(_current);
}

SegmentationKey
Segmenter::currentKey() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _current ? _current->key : SegmentationKey();
}

int
Segmenter::encodedWidth() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _current ? _current->width : 0;
}

int
Segmenter::encodedHeight() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _current ? _current->height : 0;
}

std::size_t
Segmenter::encoderRuns() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _encoderRuns;
}

std::size_t
Segmenter::cacheHits() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _cacheHits;
}

void
Segmenter::resetRefinement()
{
    std::lock_guard<std::mutex> lock(_mutex);

    _hasPrevMask = false;
    std::fill(_prevMask.begin(), _prevMask.end(), 0.f);
}

std::vector<float>
Segmenter::decode(const std::vector<SegmentationPoint>& points,
                  const std::vector<SegmentationBox>& boxes)
{
    if (!boxes.empty() && !supportsBoxes()) {
        throw AiError("This model does not take box prompts: use a SAM 2.1 model.");
    }
    std::vector<SegmentationPoint> all = points;
    appendBoxes(boxes, &all);
    checkPromptCount(all.size());

    std::lock_guard<std::mutex> lock(_mutex);

    return decodeLocked(all);
}

int
Segmenter::userPromptLimit(const ModelConfig& config)
{
    if (archFromConfig(config) != Arch::eSam) {
        return 0;
    }

    return checkedSamUserPromptLimit(config);
}

void
Segmenter::selectModelFiles(const std::vector<std::string>& files,
                            std::string* encoderPath,
                            std::string* decoderPath)
{
    encoderPath->clear();
    decoderPath->clear();
    for (const std::string& file : files) {
        const std::filesystem::path path(file);
        const std::string extension = path.extension().string();
        if ((extension != ".onnx") && (extension != ".param")) {
            continue;
        }
        const std::string name = path.filename().string();
        const std::string stem = name.substr(0, name.find('.'));
        if (stem == "encoder") {
            *encoderPath = file;
        } else if (stem == "decoder") {
            *decoderPath = file;
        }
    }
    if (encoderPath->empty() || decoderPath->empty()) {
        throw AiError(std::string("The model package lacks its ") + (encoderPath->empty() ? "encoder" : "decoder") + " graph.");
    }
}

void
Segmenter::checkPromptCount(std::size_t count) const
{
    if ((_userPromptLimit > 0) && (count > (std::size_t)_userPromptLimit)) {
        throw AiError(SegmentationPrompts::tooManyPromptsMessage(_userPromptLimit));
    }
}

std::vector<float>
Segmenter::decodeLocked(const std::vector<SegmentationPoint>& points)
{
    if (!_current) {
        throw AiError("Segmenter::decode: no image is encoded");
    }
    if (points.empty()) {
        throw AiError("Segmenter::decode: no prompts");
    }
    const Encoding& enc = *_current;
    const bool sam = (_arch == Arch::eSam);

    std::map<std::string, Tensor> inputs;
    for (const std::pair<std::string, std::string>& route : _routing) {
        inputs[route.second] = enc.outputs.at(route.first);
    }
    if (sam) {
        Tensor embeddings, bias;
        SegmentationPrompts::encodeSam(points, _promptWeights, _promptSlots, _inputSize, enc.scale, &embeddings, &bias);
        inputs[_embeddingsInput] = std::move(embeddings);
        inputs[_biasInput] = std::move(bias);
    } else {
        inputs[_clickMapsInput] = SegmentationPrompts::segNextClickMaps(points, _inputSize, _clickRadius, enc.scale);
    }
    inputs[_maskInput] = Tensor(std::vector<int64_t> { 1, 1, _prevMaskDim, _prevMaskDim }, _prevMask);
    if (sam) {
        inputs[_hasMaskInput] = Tensor(std::vector<int64_t> { 1 }, std::vector<float> { _hasPrevMask ? 1.f : 0.f });
    }

    std::map<std::string, Tensor> outputs = _decoder->run(inputs);
    const std::vector<AiTensorInfo>& outInfo = _decoder->outputs();
    const Tensor& masks = outputs.at(outInfo[0].name);
    if ((masks.rank() != 4) || (masks.dim(1) < 1)) {
        throw AiError("The segmentation decoder returned a mask shaped " + Tensor::shapeString(masks.shape()) + ".");
    }
    const int nMasks = (int)masks.dim(1);
    const int decH = (int)masks.dim(2);
    const int decW = (int)masks.dim(3);
    const std::size_t perMask = (std::size_t)decH * decW;

    int best = 0;
    if (sam) {
        const Tensor& iou = outputs.at(outInfo[1].name);
        const int n = std::min(nMasks, (int)iou.size());
        for (int m = 1; m < n; ++m) {
            if (iou.data()[m] > iou.data()[best]) {
                best = m;
            }
        }
        // The low-resolution logits feed the next pass; a 256x256 decoder has none, and its masks
        // already are at that resolution.
        if (outInfo.size() >= 3) {
            const Tensor& lowRes = outputs.at(outInfo[2].name);
            if ((lowRes.rank() == 4) && (lowRes.dim(1) > best)) {
                const int lh = (int)lowRes.dim(2), lw = (int)lowRes.dim(3);
                resamplePlane(lowRes.data() + (size_t)best * lh * lw, lw, lh, _prevMask.data(), _prevMaskDim, _prevMaskDim);
            }
        } else {
            resamplePlane(masks.data() + best * perMask, decW, decH, _prevMask.data(), _prevMaskDim, _prevMaskDim);
        }
    } else {
        resamplePlane(masks.data(), decW, decH, _prevMask.data(), _prevMaskDim, _prevMaskDim);
    }
    _hasPrevMask = true;

    std::vector<float> result((size_t)enc.width * enc.height);
    const float maskScale = enc.scale * (float)decH / (float)_inputSize;
    // SegNext returns probabilities, SAM logits.
    cropResizeMask(masks.data() + best * perMask, decW, decH,
                   result.data(), enc.width, enc.height,
                   maskScale, sam,
                   enc.rgb.empty() ? nullptr : enc.rgb.data(), enc.width, enc.height,
                   0.1f);

    return result;
} // Segmenter::decodeLocked

std::vector<float>
Segmenter::segment(const std::vector<SegmentationPoint>& points,
                   const std::vector<SegmentationBox>& boxes,
                   float threshold,
                   int passes)
{
    if (!boxes.empty() && !supportsBoxes()) {
        throw AiError("This model does not take box prompts: use a SAM 2.1 model.");
    }
    std::vector<SegmentationPoint> prompts = points;
    appendBoxes(boxes, &prompts);
    checkPromptCount(prompts.size());

    std::lock_guard<std::mutex> lock(_mutex);
    if (!_current) {
        throw AiError("Segmenter::segment: no image is encoded");
    }
    _hasPrevMask = false;
    std::fill(_prevMask.begin(), _prevMask.end(), 0.f);

    const int w = _current->width;
    const int h = _current->height;
    std::vector<SegmentationPoint> all = prompts;
    std::vector<float> mask;
    bool boxAdded = !boxes.empty();
    passes = std::max(1, std::min(passes, 3));

    for (int pass = 0; pass < passes; ++pass) {
        std::vector<float> next = decodeLocked(all);
        const bool settled = !mask.empty() && (maskIou(mask, next, threshold) > 0.99f);
        mask.swap(next);
        if (settled || (pass + 1 >= passes)) {
            break;
        }
        bool added = false;
        SegmentationPoint peak;
        if (findPeakPoint(mask, w, h, threshold, all, 8.f, &peak)) {
            all.push_back(peak);
            added = true;
        }
        if (supportsBoxes() && !boxAdded) {
            SegmentationPoint tl, br;
            if (computeBox(mask, w, h, threshold, 0.05f, &tl, &br)) {
                all.push_back(tl);
                all.push_back(br);
                boxAdded = true;
                added = true;
            }
        }
        if (!added) {
            break;
        }
    }
    keepSeedAreas(mask, w, h, threshold, prompts);

    return mask;
} // Segmenter::segment

void
Segmenter::warmUpDecoder()
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (!_current) {
        return;
    }
    const std::vector<float> savedMask = _prevMask;
    const bool savedHas = _hasPrevMask;
    SegmentationPoint origin;
    try {
        (void)decodeLocked(std::vector<SegmentationPoint>(1, origin));
    } catch (const AiError& e) {
        InferenceSession::logWarning(std::string("Segmentation decoder warm-up failed: ") + e.what());
    }
    _prevMask = savedMask;
    _hasPrevMask = savedHas;
}

void
Segmenter::keepSeedAreas(std::vector<float>& mask,
                         int w,
                         int h,
                         float threshold,
                         const std::vector<SegmentationPoint>& points)
{
    const std::size_t npix = (std::size_t)w * h;

    if ((mask.size() != npix) || (npix == 0)) {
        return;
    }
    // 0: unassigned; positive: area label.
    std::vector<int> labels(npix, 0);
    std::vector<std::size_t> stack;
    stack.reserve(1024);
    int nLabels = 0;
    int bestLabel = 0;
    std::size_t bestArea = 0;

    for (std::size_t i = 0; i < npix; ++i) {
        if ((mask[i] <= threshold) || (labels[i] != 0)) {
            continue;
        }
        const int label = ++nLabels;
        std::size_t area = 0;
        labels[i] = label;
        stack.push_back(i);
        while (!stack.empty()) {
            const std::size_t p = stack.back();
            stack.pop_back();
            ++area;
            const int px = (int)(p % w), py = (int)(p / w);
            const std::size_t neighbours[4] = { p - w, p + w, p - 1, p + 1 };
            const bool valid[4] = { py > 0, py < h - 1, px > 0, px < w - 1 };
            for (int k = 0; k < 4; ++k) {
                if (valid[k] && (labels[neighbours[k]] == 0) && (mask[neighbours[k]] > threshold)) {
                    labels[neighbours[k]] = label;
                    stack.push_back(neighbours[k]);
                }
            }
        }
        if (area > bestArea) {
            bestArea = area;
            bestLabel = label;
        }
    }
    if (!bestLabel) {
        return;
    }

    // Soft edges grow from every core at once, breadth first, so an edge pixel goes to the nearest
    // core and growth never merges two areas.
    std::vector<std::size_t> queue;
    queue.reserve(npix / 4 + 1);
    for (std::size_t i = 0; i < npix; ++i) {
        if (labels[i] > 0) {
            queue.push_back(i);
        }
    }
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::size_t p = queue[head];
        const int label = labels[p];
        const int px = (int)(p % w), py = (int)(p / w);
        const std::size_t neighbours[4] = { p - w, p + w, p - 1, p + 1 };
        const bool valid[4] = { py > 0, py < h - 1, px > 0, px < w - 1 };
        for (int k = 0; k < 4; ++k) {
            if (valid[k] && (labels[neighbours[k]] == 0) && (mask[neighbours[k]] > kAreaFloor)) {
                labels[neighbours[k]] = label;
                queue.push_back(neighbours[k]);
            }
        }
    }

    std::set<int> kept;
    for (const SegmentationPoint& p : points) {
        if (p.label != SegmentationPoint::eLabelPositive) {
            continue;
        }
        const int sx = std::min(std::max((int)std::lrint(p.x), 0), w - 1);
        const int sy = std::min(std::max((int)std::lrint(p.y), 0), h - 1);
        const int label = labels[(size_t)sy * w + sx];
        if (label > 0) {
            kept.insert(label);
        }
    }
    if (kept.empty()) {
        kept.insert(bestLabel);
    }
    for (std::size_t i = 0; i < npix; ++i) {
        if (!kept.count(labels[i])) {
            mask[i] = 0.f;
        }
    }
} // Segmenter::keepSeedAreas

NATRON_NAMESPACE_EXIT
